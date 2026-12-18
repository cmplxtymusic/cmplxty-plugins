#pragma once
// CMPLXTY Neon FX DSP v1.1.0 (plain C++17, no JUCE).
// Chain: 16x OS drive (Soft/Hard/Fold ADAA + 16x OS Crush) -> 15 Hz DC blocker -> K-weighted auto-gain
//     -> filter (LP / HP / BP / formant, tempo LFO) -> 120 Hz LR4 bass-mono (wet) -> trance gate
//     -> stutter -> tape stop -> click-free bipolar DJ filter -> phase-matched dry/wet mix -> output
//     -> switchable 8x polyphase-sinc lookahead true-peak ceiling (-1.30 dB internal -> <= -1.0 dBTP).
// Constant reported latency = 7 (16x OS) + 44 (TP lookahead @ 48k) = 51 samples across all modes.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#include "Oversampler.h"

namespace cw::dsp
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kOsLatency = 7;     // exact 16x cmx::Oversampler impulse peak delay
constexpr int kScopeSize = 256;

// note lengths in beats (quarter notes)
inline double lenBeats (int i)      { static const double v[] = { 2.0, 1.0, 0.5, 0.25, 0.125, 2.0 / 3.0, 1.0 / 3.0, 1.0 / 6.0 }; return v[std::clamp (i, 0, 7)]; }
inline double gateBeats (int i)     { static const double v[] = { 0.5, 0.25, 0.125, 1.0 / 3.0, 1.0 / 6.0 }; return v[std::clamp (i, 0, 4)]; }
inline double lfoBeats (int i)      { static const double v[] = { 16.0, 8.0, 4.0, 2.0, 1.0, 0.5, 0.25 }; return v[std::clamp (i, 0, 6)]; }
constexpr int kPatterns = 8;
inline const char* gatePattern (int i)
{
    static const char* p[kPatterns] = { "1111111111111111", "1010101010101010", "0101010101010101", "1011011010110110",
                                        "1110111011101110", "1001001010010010", "1000100010101111", "1111111011101010" };
    return p[std::clamp (i, 0, kPatterns - 1)];
}
constexpr float kGateDuty = 0.72f;

struct Params
{
    bool drOn = false; float drDb = 12.0f; int drMode = 0; float drTone = 12000.0f; // Soft, Hard, Fold, Crush
    bool flOn = false; int flMode = 0; float flCut = 1200.0f, flReso = 0.3f, flVowel = 0.0f; int flLfoRate = 2; float flLfoDepth = 0.0f;
    bool gtOn = false; int gtRate = 1, gtPattern = 3; float gtDepth = 1.0f, gtSmooth = 4.0f;
    bool stOn = false; int stLen = 3; float stGate = 1.0f, stDecay = 0.0f;
    bool tsOn = false; float tsStop = 800.0f, tsStart = 300.0f;
    float dj = 0.0f, intensity = 0.0f, mix = 1.0f, outDb = 0.0f;
    bool autoGain = true;
    bool tpLimit = false;
};

struct Transport { double bpm = 120.0; double ppq = 0.0; bool playing = false; };

struct MeterSnapshot
{
    float inPeakL = 0.f, inPeakR = 0.f, inRmsL = 0.f, inRmsR = 0.f;
    float outPeakL = 0.f, outPeakR = 0.f, outRmsL = 0.f, outRmsR = 0.f;
    float tpGrDb = 0.f;
};

namespace detail
{
inline float clampf (float x, float lo, float hi) noexcept { return x < lo ? lo : (x > hi ? hi : x); }
inline float dbToGain (float db) noexcept { return std::pow (10.0f, db * 0.05f); }
inline float onePole (double tauSec, double sr) noexcept
{
    if (tauSec <= 1.0e-6 || sr <= 1.0) return 1.0f;
    return (float) (1.0 - std::exp (-1.0 / (tauSec * sr)));
}
inline float sanitize (float x) noexcept
{
    if (! (std::fabs (x) <= 3.0e38f)) return 0.0f;
    return std::fmax (-32.0f, std::fmin (32.0f, x));
}

struct Smooth
{
    float cur = 0.f, target = 0.f, coef = 1.f;
    void set (float v) noexcept { target = v; }
    void snap (float v) noexcept { cur = target = v; }
    float next() noexcept
    {
        cur += (target - cur) * coef;
        if (std::fabs (target - cur) < 1.0e-6f) cur = target;
        return cur;
    }
};

struct DelayLine
{
    std::vector<float> buf;
    int cap = 16, wp = 0, delay = 0;

    void prepare (int maxDelay)
    {
        delay = std::max (0, maxDelay);
        cap = std::max (delay + 8, 16);
        buf.assign ((size_t) cap, 0.0f);
        wp = 0;
    }
    void reset() { std::fill (buf.begin(), buf.end(), 0.0f); wp = 0; }
    inline float process (float x) noexcept
    {
        if (delay <= 0) return x;
        buf[(size_t) wp] = x;
        int rp = wp - delay;
        if (rp < 0) rp += cap;
        const float y = buf[(size_t) rp];
        if (++wp >= cap) wp = 0;
        return y;
    }
};

struct DcBlocker
{
    float r = 0.998f, x1 = 0.f, y1 = 0.f;
    void prepare (double sr, double hz = 15.0)
    {
        r = clampf ((float) (1.0 - (2.0 * kPi * hz / std::max (sr, 1000.0))), 0.90f, 0.9999f);
        reset();
    }
    void reset() { x1 = y1 = 0.f; }
    inline float process (float x) noexcept
    {
        const float y = x - x1 + r * y1;
        x1 = x; y1 = y;
        return y;
    }
};

struct Biquad
{
    float b0 = 1.f, b1 = 0.f, b2 = 0.f, a1 = 0.f, a2 = 0.f;
    float z1 = 0.f, z2 = 0.f;
    void reset() { z1 = z2 = 0.f; }
    void setHighpass (double sr, double fc, double q = 0.7071067811865476)
    {
        const double w0 = 2.0 * kPi * clampf ((float) fc, 10.f, (float) (sr * 0.45)) / sr;
        const double c = std::cos (w0), s = std::sin (w0), alpha = s / (2.0 * q), a0 = 1.0 + alpha;
        b0 = (float) ((1.0 + c) * 0.5 / a0); b1 = (float) (-(1.0 + c) / a0); b2 = b0;
        a1 = (float) ((-2.0 * c) / a0); a2 = (float) ((1.0 - alpha) / a0);
    }
    void setHighShelf (double sr, double fc, double gainDb, double q = 0.7071067811865476)
    {
        const double A = std::pow (10.0, gainDb / 40.0);
        const double w0 = 2.0 * kPi * clampf ((float) fc, 10.f, (float) (sr * 0.45)) / sr;
        const double c = std::cos (w0), s = std::sin (w0);
        const double alpha = s / (2.0 * q);
        const double twoSqrtAAlpha = 2.0 * std::sqrt (A) * alpha;
        const double a0 = (A + 1.0) - (A - 1.0) * c + twoSqrtAAlpha;
        b0 = (float) ((A * ((A + 1.0) + (A - 1.0) * c + twoSqrtAAlpha)) / a0);
        b1 = (float) ((-2.0 * A * ((A - 1.0) + (A + 1.0) * c)) / a0);
        b2 = (float) ((A * ((A + 1.0) + (A - 1.0) * c - twoSqrtAAlpha)) / a0);
        a1 = (float) ((2.0 * ((A - 1.0) - (A + 1.0) * c)) / a0);
        a2 = (float) (((A + 1.0) - (A - 1.0) * c - twoSqrtAAlpha) / a0);
    }
    inline float process (float x) noexcept
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// ITU-R BS.1770 K-weighting approximation (4 dB high-shelf @ 1500 Hz + 38 Hz HPF)
struct KWeight
{
    Biquad shelf, hp;
    void prepare (double sr)
    {
        shelf.setHighShelf (sr, 1500.0, 4.0, 0.7071067811865476);
        hp.setHighpass (sr, 38.0, 0.5);
        reset();
    }
    void reset() { shelf.reset(); hp.reset(); }
    inline float process (float x) noexcept { return hp.process (shelf.process (x)); }
};

// 8x Oversampled Lookahead True-Peak Safety Limiter (strictly <= -1.0 dBTP on 16x Kaiser-sinc).
// Constant latency = lookahead even when OFF (bit-exact dry delay when limMix == 0).
struct TruePeakLimiter
{
    static constexpr int kPhases = 8;
    static constexpr int kTaps = 16;

    float fir[kPhases][kTaps] {};
    float hist[2][kTaps] {};
    int histIdx = 0;

    std::array<DelayLine, 2> audioDelay;
    std::vector<float> holdRing, avgRing;
    int holdLen = 38, avgLen = 36, lookahead = 44;
    int holdIdx = 0, avgIdx = 0;
    double avgSum = 36.0;
    float gRel = 1.f, relCoef = 0.001f;
    float safeCeiling = 0.860994f; // -1.30 dB
    float lastGrDb = 0.f;

    static double besselI0 (double x)
    {
        double sum = 1.0, term = 1.0;
        const double x2 = 0.25 * x * x;
        for (int k = 1; k <= 20; ++k) { term *= x2 / (double (k) * double (k)); sum += term; }
        return sum;
    }
    void buildPolyphaseSinc()
    {
        const double beta = 6.5, denom = besselI0 (beta), half = 0.5 * double (kTaps - 1);
        for (int p = 0; p < kPhases; ++p)
        {
            const double frac = double (p) / double (kPhases);
            double sum = 0.0;
            for (int k = 0; k < kTaps; ++k)
            {
                const double t = double (k) - (half + frac);
                const double u = t / (half + 1.0);
                const double win = (std::fabs (u) < 1.0) ? besselI0 (beta * std::sqrt (1.0 - u * u)) / denom : 0.0;
                const double sinc = (std::fabs (t) < 1.0e-9) ? 1.0 : std::sin (kPi * t) / (kPi * t);
                fir[p][k] = (float) (sinc * win);
                sum += fir[p][k];
            }
            if (std::fabs (sum) > 1.0e-9)
                for (int k = 0; k < kTaps; ++k) fir[p][k] = (float) (fir[p][k] / sum);
        }
    }
    void prepare (double sr)
    {
        buildPolyphaseSinc();
        lookahead = std::max (24, (int) std::lround (0.000917 * sr));
        holdLen = std::max (12, lookahead - 6);
        avgLen = std::max (12, lookahead - 8);
        for (int c = 0; c < 2; ++c) audioDelay[(size_t) c].prepare (lookahead);
        holdRing.assign ((size_t) holdLen, 1.f);
        avgRing.assign ((size_t) avgLen, 1.f);
        relCoef = onePole (0.065, sr);
        safeCeiling = dbToGain (-1.30f);
        reset();
    }
    void reset()
    {
        std::memset (hist, 0, sizeof (hist));
        histIdx = 0;
        for (auto& d : audioDelay) d.reset();
        std::fill (holdRing.begin(), holdRing.end(), 1.f);
        std::fill (avgRing.begin(), avgRing.end(), 1.f);
        holdIdx = 0; avgIdx = 0; avgSum = double (avgLen);
        gRel = 1.f; lastGrDb = 0.f;
    }
    inline void processStereo (float& L, float& R, float limMix) noexcept
    {
        float in[2] = { L, R };
        float del[2];
        float tp = 0.f;
        for (int c = 0; c < 2; ++c)
        {
            del[c] = audioDelay[(size_t) c].process (in[c]);
            hist[c][histIdx] = in[c];
            tp = std::fmax (tp, std::fabs (in[c]));
        }
        if (limMix > 1.0e-5f)
        {
            for (int p = 0; p < kPhases; ++p)
            {
                for (int c = 0; c < 2; ++c)
                {
                    float y = 0.f;
                    int idx = histIdx;
                    for (int k = 0; k < kTaps; ++k)
                    {
                        y += fir[p][k] * hist[c][idx];
                        if (--idx < 0) idx = kTaps - 1;
                    }
                    tp = std::fmax (tp, std::fabs (y));
                }
            }
        }
        if (++histIdx >= kTaps) histIdx = 0;

        const float gInst = (limMix > 1.0e-5f && tp > safeCeiling) ? (safeCeiling / tp) : 1.0f;
        holdRing[(size_t) holdIdx] = gInst;
        if (++holdIdx >= holdLen) holdIdx = 0;
        float gMin = 1.0f;
        for (int i = 0; i < holdLen; ++i)
            if (holdRing[(size_t) i] < gMin) gMin = holdRing[(size_t) i];

        if (gMin < gRel) gRel = gMin;
        else gRel += (gMin - gRel) * relCoef;

        avgSum -= avgRing[(size_t) avgIdx];
        avgRing[(size_t) avgIdx] = gRel;
        avgSum += gRel;
        if (++avgIdx >= avgLen) avgIdx = 0;
        const float gSmooth = clampf ((float) (avgSum / double (avgLen)), 0.001f, 1.0f);

        if (limMix <= 1.0e-5f)
        {
            L = del[0]; R = del[1];
            lastGrDb = 0.0f;
            return;
        }
        const float gFinal = 1.0f + limMix * (gSmooth - 1.0f);
        for (int c = 0; c < 2; ++c)
        {
            float y = del[c] * gFinal;
            if (limMix >= 0.999f)
            {
                const float hardCap = safeCeiling * 1.015f;
                y = clampf (y, -hardCap, hardCap);
            }
            del[c] = y;
        }
        L = del[0]; R = del[1];
        lastGrDb = (gFinal < 0.9999f) ? (-20.0f * std::log10 (std::fmax (gFinal, 1.0e-6f))) : 0.0f;
    }
};
} // namespace detail

// Cytomic / Simper trapezoidal SVF: stable under fast modulation
struct Svf
{
    float ic1 = 0, ic2 = 0, a1 = 0, a2 = 0, a3 = 0, k = 1;
    void set (double fc, double sr, double q)
    {
        fc = std::clamp (fc, 10.0, sr * 0.45);
        const double g = std::tan (kPi * fc / sr); k = (float) (1.0 / q);
        a1 = (float) (1.0 / (1.0 + g * (g + k))); a2 = (float) g * a1; a3 = (float) g * a2;
    }
    inline void tick (float v0, float& lp, float& bp, float& hp) noexcept
    {
        const float v3 = v0 - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2 * v1 - ic1; ic2 = 2 * v2 - ic2;
        lp = v2; bp = v1; hp = v0 - k * v1 - v2;
    }
    void reset() { ic1 = ic2 = 0; }
};

inline float mixf (float a, float b, float t) noexcept { return t >= 1.0f ? b : t <= 0.0f ? a : a + t * (b - a); }

struct OnePole { float a = 0, z = 0; void set (double ms, double sr) { a = ms <= 0 ? 0.0f : (float) std::exp (-1.0 / (ms * 0.001 * sr)); } float tick (float x) { z = x + a * (z - x); return z; } };

class Engine
{
public:
    void prepare (double sampleRate)
    {
        sr = sampleRate > 1000.0 ? sampleRate : 48000.0;
        stBuf[0].assign ((size_t) (sr * 8.5) + 8, 0.0f); stBuf[1] = stBuf[0];
        tsBuf[0].assign ((size_t) (sr * 12.0) + 8, 0.0f); tsBuf[1] = tsBuf[0];

        const float paramCoef = detail::onePole (0.020, sr);
        for (auto* s : { &sDrDb, &sDrToneLog, &sFlCutLog, &sFlReso, &sFlVowel, &sGtDepth, &sIntensity, &sMix, &sOutG, &sDj })
            s->coef = paramCoef;
        const float swCoef = detail::onePole (0.005, sr);
        for (auto* s : { &sDrOn, &sFlOn, &sGtOn, &sAutoGain, &sTpLim })
            s->coef = swCoef;

        for (auto& c : ch)
        {
            c.dryDelay.prepare (kOsLatency);
            c.dcBlock.prepare (sr, 15.0);
            c.kwPre.prepare (sr);
            c.kwPost.prepare (sr);
        }
        sideHp1.setHighpass (sr, 120.0);
        sideHp2.setHighpass (sr, 120.0);
        tpLimiter.prepare (sr);
        totalLatency = kOsLatency + tpLimiter.lookahead;

        agEnvCoef = detail::onePole (0.120, sr);
        agGainCoef = detail::onePole (0.050, sr);
        meterAtk = detail::onePole (0.003, sr);
        meterRel = detail::onePole (0.140, sr);
        rmsCoef  = detail::onePole (0.050, sr);

        reset();
        snapSmoothers();
    }

    int getLatencySamples() const noexcept { return totalLatency; }

    void reset()
    {
        for (auto& c : ch)
        {
            c.f.reset(); c.djLp.reset(); c.djHp.reset();
            for (auto& fm : c.fm) fm.reset();
            c.tone = 0.f; c.held = 0.f; c.holdN = 0; c.xp = 0.0;
            c.os.setFactor (16); c.dryOs.setFactor (16);
            c.dryDelay.reset(); c.dcBlock.reset();
            c.kwPre.reset(); c.kwPost.reset();
            c.djLp.set (20000.0, sr, 0.9);
            c.djHp.set (20.0, sr, 0.9);
        }
        sideHp1.reset(); sideHp2.reset();
        tpLimiter.reset();
        for (auto& b : stBuf) std::fill (b.begin(), b.end(), 0.0f);
        for (auto& b : tsBuf) std::fill (b.begin(), b.end(), 0.0f);
        gate = 1.f; stState = 0; stPos = 0; stX = 0.f; stGain = 1.f;
        speed = 1.0; lag = 0.0; tsW = 0; tsX = 0.f; prevTs = false; prevSt = false;
        ppqOwn = 0.0; lfoNow = 0.f; tapeSpeed = 1.f; gateStep = 0;
        agPrePow = 1.0e-4; agPostPow = 1.0e-4; agGain = 1.0f;
        inPeakL = inPeakR = inRmsL = inRmsR = 0.f;
        outPeakL = outPeakR = outRmsL = outRmsR = 0.f;
        tpGrDb = 0.f;
        scopeDry.fill (0.f); scopeOut.fill (0.f); scopePos = 0; scopeDecim = 0;
        snapSmoothers();
    }

    void setParams (const Params& p)
    {
        P = p;
        sDrOn.set (p.drOn ? 1.0f : 0.0f);
        sFlOn.set (p.flOn ? 1.0f : 0.0f);
        sGtOn.set (p.gtOn ? 1.0f : 0.0f);
        sAutoGain.set (p.autoGain ? 1.0f : 0.0f);
        sTpLim.set (p.tpLimit ? 1.0f : 0.0f);
        sDrDb.set (detail::clampf (p.drDb, 0.0f, 36.0f));
        sDrToneLog.set (std::log2 (detail::clampf (p.drTone, 200.0f, 20000.0f)));
        sFlCutLog.set (std::log2 (detail::clampf (p.flCut, 20.0f, 20000.0f)));
        sFlReso.set (detail::clampf (p.flReso, 0.0f, 1.0f));
        sFlVowel.set (detail::clampf (p.flVowel, 0.0f, 1.0f));
        sGtDepth.set (detail::clampf (p.gtDepth, 0.0f, 1.0f));
        sIntensity.set (detail::clampf (p.intensity, 0.0f, 1.0f));
        sMix.set (detail::clampf (p.mix, 0.0f, 1.0f));
        sOutG.set (detail::dbToGain (detail::clampf (p.outDb, -24.0f, 12.0f)));
        sDj.set (std::fabs (p.dj) < 0.005f ? 0.0f : detail::clampf (p.dj, -1.0f, 1.0f));
    }

    void snapSmoothers()
    {
        for (auto* s : { &sDrOn, &sFlOn, &sGtOn, &sAutoGain, &sTpLim,
                         &sDrDb, &sDrToneLog, &sFlCutLog, &sFlReso, &sFlVowel,
                         &sGtDepth, &sIntensity, &sMix, &sOutG, &sDj })
            s->snap (s->target);
        const float driveDb = sDrDb.cur + 18.0f * sIntensity.cur;
        const float g = detail::dbToGain (driveDb);
        agGain = (float) std::pow ((double) g, -0.45);
    }

    const Params& params() const { return P; }

    MeterSnapshot getMeters() const noexcept
    {
        MeterSnapshot m;
        m.inPeakL = inPeakL; m.inPeakR = inPeakR; m.inRmsL = std::sqrt (std::fmax (0.f, inRmsL)); m.inRmsR = std::sqrt (std::fmax (0.f, inRmsR));
        m.outPeakL = outPeakL; m.outPeakR = outPeakR; m.outRmsL = std::sqrt (std::fmax (0.f, outRmsL)); m.outRmsR = std::sqrt (std::fmax (0.f, outRmsR));
        m.tpGrDb = tpGrDb;
        return m;
    }

    void copyScope (float* dryDst, float* wetDst) const noexcept
    {
        const int pos = scopePos;
        for (int i = 0; i < kScopeSize; ++i)
        {
            const int idx = (pos + i) & (kScopeSize - 1);
            dryDst[i] = scopeDry[(size_t) idx];
            wetDst[i] = scopeOut[(size_t) idx];
        }
    }

    // in place, L / R may be the same buffer for mono
    void render (float* L, float* R, int n, const Transport& t)
    {
        const double bpm = t.bpm > 20 && t.bpm < 999 ? t.bpm : 120.0;
        double ppq = t.playing ? t.ppq : ppqOwn;
        const double dppq = bpm / 60.0 / sr;

        OnePole gs; gs.set (std::max (0.5f, P.gtSmooth), sr);
        const char* pat = gatePattern (P.gtPattern);
        const double stepB = gateBeats (P.gtRate);
        const double lfoP = lfoBeats (P.flLfoRate);

        // stutter engage / release
        if (P.stOn && ! prevSt) { stState = 1; stPos = 0; stGain = 1.f; stLen = std::clamp ((int) (lenBeats (P.stLen) * 60.0 / bpm * sr), 64, (int) stBuf[0].size() - 4); }
        if (! P.stOn && prevSt && stState == 1) stState = 0;
        prevSt = P.stOn;
        const int fadeN = std::max (16, (int) (sr * 0.0015));

        float blkPeak = 0.f;
        for (int i = 0; i < n; ++i)
        {
            const float inL = detail::sanitize (L[i]);
            const float inR = detail::sanitize (R[i]);

            // Input meters
            const float aInL = std::fabs (inL), aInR = std::fabs (inR);
            inPeakL += (aInL - inPeakL) * (aInL > inPeakL ? meterAtk : meterRel);
            inPeakR += (aInR - inPeakR) * (aInR > inPeakR ? meterAtk : meterRel);
            inRmsL  += (inL * inL - inRmsL) * rmsCoef;
            inRmsR  += (inR * inR - inRmsR) * rmsCoef;

            const float eDr = sDrOn.next();
            const float eFl = sFlOn.next();
            const float eGt = sGtOn.next();
            const float eAg = sAutoGain.next();
            const float eTp = sTpLim.next();
            const float m = sIntensity.next();
            const float drDbBase = sDrDb.next();
            const float drToneHz = std::pow (2.0f, sDrToneLog.next());
            const float flCutLog = sFlCutLog.next();
            const float flReso = sFlReso.next();
            const float flVowel = sFlVowel.next();
            const float gtDepthBase = sGtDepth.next();
            const float mx = sMix.next();
            const float outG = sOutG.next();
            const float djS = sDj.next();

            const float dryDel[2] = { ch[0].dryDelay.process (inL), ch[1].dryDelay.process (inR) };
            float dryAligned[2] = { dryDel[0], dryDel[1] };
            float x[2] = { dryDel[0], dryDel[1] };

            const bool drActive = (eDr > 1.0e-5f || sDrOn.target > 0.5f);
            // ---- 1. Drive (16x OS for all 4 modes: Soft/Hard/Fold ADAA + 16x OS Crush)
            if (drActive)
            {
                const float driveDb = drDbBase + 18.0f * m;
                const float g = detail::dbToGain (driveDb);
                const float comp = (float) std::pow ((double) g, -0.35);
                const double toneA = drToneHz >= 19500.0f ? 0.0 : std::exp (-2.0 * kPi * std::clamp ((double) drToneHz, 200.0, sr * 0.45) / sr);
                const float bits = detail::clampf (16.0f - 11.0f * (drDbBase / 36.0f), 5.0f, 16.0f);
                const float qStep = std::pow (2.0f, bits - 1.0f);
                const int hold16 = std::clamp (1 + (int) std::lround ((drDbBase / 36.0f) * 15.0f), 1, 16);

                float drvRaw[2];
                const float rawIn[2] = { inL, inR };
                for (int c = 0; c < 2; ++c)
                {
                    auto& s = ch[(size_t) c];
                    const float dOs = runDryOs (s.dryOs, rawIn[c]);
                    dryAligned[c] = mixf (dryDel[c], dOs, eDr);

                    float y = (P.drMode == 3)
                        ? shapeCrush (s, rawIn[c], qStep, hold16)
                        : shape (s, rawIn[c], g, P.drMode) * comp;
                    drvRaw[c] = s.dcBlock.process (y);
                }

                // K-weighted auto-gain tracks dryAligned vs pre-tone waveshaper output
                const float kPreL  = ch[0].kwPre.process (dryAligned[0]);
                const float kPreR  = ch[1].kwPre.process (dryAligned[1]);
                const float kPostL = ch[0].kwPost.process (drvRaw[0]);
                const float kPostR = ch[1].kwPost.process (drvRaw[1]);
                const double pPre  = 0.5 * ((double) kPreL * kPreL + (double) kPreR * kPreR);
                const double pPost = 0.5 * ((double) kPostL * kPostL + (double) kPostR * kPostR);
                agPrePow  += (pPre  - agPrePow)  * agEnvCoef;
                agPostPow += (pPost - agPostPow) * agEnvCoef;
                if (agPrePow > 1.0e-9 && agPostPow > 1.0e-9)
                {
                    const float tgt = detail::clampf ((float) std::sqrt ((agPrePow + 1.0e-8) / (agPostPow + 1.0e-8)), 0.125f, 4.0f);
                    agGain += (tgt - agGain) * agGainCoef;
                }
                const float agMult = mixf (1.0f, agGain, eAg);
                for (int c = 0; c < 2; ++c)
                {
                    auto& s = ch[(size_t) c];
                    const float yt = drvRaw[c] * agMult;
                    s.tone = (float) (yt + toneA * (s.tone - yt));
                    x[c] = mixf (dryAligned[c], s.tone, eDr);
                }
            }

            // ---- 2. Filter (per-sample smooth coefficients when active, warm state)
            const double lfo = std::sin (2.0 * kPi * ppq / lfoP);
            lfoNow = (float) lfo;
            if (eFl > 1.0e-5f || sFlOn.target > 0.5f)
            {
                const float reso = std::min (0.97f, flReso + (0.95f - flReso) * m * 0.5f);
                const double q0 = 0.5 + 9.5 * reso * reso;
                if (P.flMode == 3)
                {
                    const float vt = detail::clampf (flVowel + P.flLfoDepth * (float) lfo * 0.5f, 0.0f, 1.0f);
                    static const float F[5][3] = { { 730, 1090, 2440 }, { 530, 1840, 2480 }, { 270, 2290, 3010 }, { 570, 840, 2410 }, { 300, 870, 2240 } };
                    const float pos = vt * 4.0f; const int a = std::min (3, (int) pos); const float fr = pos - (float) a;
                    for (int k = 0; k < 3; ++k)
                    {
                        const double f = F[a][k] + fr * (F[a + 1][k] - F[a][k]);
                        for (auto& s : ch) s.fm[(size_t) k].set (f, sr, 4.0 + q0 * 1.5);
                    }
                }
                else
                {
                    const double ct = (double) flCutLog + 4.0 * (double) P.flLfoDepth * lfo;
                    const double fc = std::clamp (std::pow (2.0, ct), 20.0, sr * 0.45);
                    for (auto& s : ch) s.f.set (fc, sr, q0);
                }
                for (int c = 0; c < 2; ++c)
                {
                    auto& s = ch[(size_t) c]; float lp, bp, hp, y;
                    if (P.flMode == 3)
                    {
                        y = 0.f; static const float gk[3] = { 1.0f, 0.6f, 0.35f };
                        for (int k = 0; k < 3; ++k) { s.fm[(size_t) k].tick (x[c], lp, bp, hp); y += gk[k] * bp * s.fm[(size_t) k].k; }
                        y *= 0.9f;
                    }
                    else { s.f.tick (x[c], lp, bp, hp); y = P.flMode == 1 ? hp : P.flMode == 2 ? bp * s.f.k : lp; }
                    x[c] = mixf (x[c], y, eFl);
                }
            }
            else
            {
                // Keep filter warm at current cutoff so toggling flOn never clicks
                float lp, bp, hp;
                for (int c = 0; c < 2; ++c) ch[(size_t) c].f.tick (x[c], lp, bp, hp);
            }

            // ---- 3. 120 Hz LR4 bass-mono on wet path (prevents nonlinear stereo sub spread)
            {
                const float mid = 0.5f * (x[0] + x[1]);
                const float sid = 0.5f * (x[0] - x[1]);
                const float sidHi = sideHp2.process (sideHp1.process (sid));
                const float monoAmt = std::fmax (eDr, eFl);
                if (monoAmt > 1.0e-5f)
                {
                    const float sidOut = mixf (sid, sidHi, monoAmt);
                    x[0] = mid + sidOut;
                    x[1] = mid - sidOut;
                }
            }

            // ---- 4. Trance gate
            {
                const float depth = gtDepthBase + (1.0f - gtDepthBase) * m;
                const double sp = ppq / stepB; const double fl = std::floor (sp);
                const int step = (int) (((long long) fl) & 15);
                const bool on = pat[step] == '1' && (sp - fl) < kGateDuty;
                gateStep = step;
                const float t2 = on ? 1.0f : 1.0f - depth;
                gate = t2 + gs.a * (gate - t2);
                const float gg = 1.0f + eGt * (gate - 1.0f);
                x[0] *= gg; x[1] *= gg;
            }

            // ---- 5. Stutter
            {
                float st[2] = { x[0], x[1] };
                if (stState == 1)
                {
                    stBuf[0][(size_t) stPos] = x[0]; stBuf[1][(size_t) stPos] = x[1];
                    if (++stPos >= stLen) { stState = 2; stPos = 0; stGain = 1.0f - P.stDecay; }
                }
                else if (stState == 2)
                {
                    const int audible = std::max (fadeN * 2, (int) (stLen * std::clamp (P.stGate, 0.05f, 1.0f)));
                    float w = 0.f;
                    if (stPos < audible) w = std::min ({ 1.0f, (float) (stPos + 1) / (float) fadeN, (float) (audible - stPos) / (float) fadeN });
                    st[0] = stBuf[0][(size_t) stPos] * w * stGain; st[1] = stBuf[1][(size_t) stPos] * w * stGain;
                    if (++stPos >= stLen) { stPos = 0; stGain *= 1.0f - P.stDecay; }
                    if (! P.stOn) stState = 3;
                }
                const float tgt = stState == 2 ? 1.0f : 0.0f;
                stX = tgt > stX ? std::min (tgt, stX + 1.0f / (float) fadeN) : std::max (tgt, stX - 1.0f / (float) fadeN);
                if (stState == 3) { if (stX <= 0.0f) stState = 0; else { st[0] = stBuf[0][(size_t) stPos] * stGain; st[1] = stBuf[1][(size_t) stPos] * stGain; if (++stPos >= stLen) stPos = 0; } }
                x[0] = mixf (x[0], st[0], stX); x[1] = mixf (x[1], st[1], stX);
            }

            // ---- 6. Tape stop
            {
                const int N = (int) tsBuf[0].size();
                tsBuf[0][(size_t) tsW] = x[0]; tsBuf[1][(size_t) tsW] = x[1];
                if (P.tsOn) speed = std::max (0.0, speed - 1.0 / (std::max (10.0f, P.tsStop) * 0.001 * sr));
                else if (speed < 1.0) speed = P.tsStart <= 0.5f ? 1.0 : std::min (1.0, speed + 1.0 / (P.tsStart * 0.001 * sr));
                lag += 1.0 - speed;
                if (lag > N * 0.9) lag = N * 0.9;
                const bool active = lag > 0.0 || speed < 1.0;
                if (active)
                {
                    double rp = tsW - lag; while (rp < 0) rp += N;
                    const int i0 = (int) rp; const float fr = (float) (rp - i0);
                    const float lvl = (float) std::min (1.0, speed * 3.0);
                    float y[2];
                    for (int c = 0; c < 2; ++c)
                    {
                        const auto& b = tsBuf[(size_t) c];
                        const float xm1 = b[(size_t) ((i0 - 1 + N) % N)], x0 = b[(size_t) i0], x1 = b[(size_t) ((i0 + 1) % N)], x2 = b[(size_t) ((i0 + 2) % N)];
                        const float c1 = 0.5f * (x1 - xm1), c2 = xm1 - 2.5f * x0 + 2 * x1 - 0.5f * x2, c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
                        y[c] = (((c3 * fr + c2) * fr + c1) * fr + x0) * lvl;
                    }
                    if (speed >= 1.0) { tsX -= 1.0f / (float) (fadeN * 6); if (tsX <= 0.f) { tsX = 0.f; lag = 0.0; } }
                    else tsX = 1.0f;
                    x[0] = mixf (x[0], y[0], tsX); x[1] = mixf (x[1], y[1], tsX);
                }
                else tsX = 0.f;
                if (++tsW >= N) tsW = 0;
                tapeSpeed = (float) speed;
            }

            // ---- 7. Click-free bipolar DJ filter (separate warm LP & HP SVFs with smooth zero-crossing)
            const float djLpAmt = detail::clampf (-djS / 0.04f, 0.0f, 1.0f);
            const float djHpAmt = detail::clampf ( djS / 0.04f, 0.0f, 1.0f);
            {
                const double fLp = djS < 0.0f ? 20000.0 * std::pow (2.0, 8.5 * (double) djS) : 20000.0;
                const double fHp = djS > 0.0f ? 20.0 * std::pow (2.0, 9.5 * (double) djS) : 20.0;
                if (djLpAmt > 0.0f || djHpAmt > 0.0f)
                {
                    for (auto& s : ch)
                    {
                        s.djLp.set (fLp, sr, 0.9);
                        s.djHp.set (fHp, sr, 0.9);
                    }
                }
                for (int c = 0; c < 2; ++c)
                {
                    float lp, bp, hp, lp2, bp2, hp2;
                    ch[(size_t) c].djLp.tick (x[c], lp, bp, hp);
                    ch[(size_t) c].djHp.tick (x[c], lp2, bp2, hp2);
                    if (djLpAmt > 0.0f) x[c] = mixf (x[c], lp, djLpAmt);
                    else if (djHpAmt > 0.0f) x[c] = mixf (x[c], hp2, djHpAmt);
                }
            }

            // ---- 8. Dry/Wet Mix + Output Gain (bit-exact dryDel when neutral or mix == 0)
            const bool wetActive = drActive || (eFl > 1.0e-5f) || (eGt > 1.0e-5f) || (stX > 1.0e-5f) || (tsX > 1.0e-5f) || (djLpAmt > 0.0f) || (djHpAmt > 0.0f);
            float oL, oR;
            if (! wetActive || mx <= 1.0e-6f)
            {
                oL = dryDel[0] * outG;
                oR = dryDel[1] * outG;
            }
            else
            {
                oL = mixf (dryAligned[0], x[0], mx) * outG;
                oR = mixf (dryAligned[1], x[1], mx) * outG;
            }

            // ---- 9. Switchable 8x Polyphase-Sinc Lookahead True-Peak Ceiling (constant 44-sample latency)
            tpLimiter.processStereo (oL, oR, eTp);
            oL = detail::sanitize (oL);
            oR = detail::sanitize (oR);
            L[i] = oL;
            R[i] = oR;

            // Output meters & scope
            const float aOutL = std::fabs (oL), aOutR = std::fabs (oR);
            blkPeak = std::fmax (blkPeak, std::fmax (aOutL, aOutR));
            outPeakL += (aOutL - outPeakL) * (aOutL > outPeakL ? meterAtk : meterRel);
            outPeakR += (aOutR - outPeakR) * (aOutR > outPeakR ? meterAtk : meterRel);
            outRmsL  += (oL * oL - outRmsL) * rmsCoef;
            outRmsR  += (oR * oR - outRmsR) * rmsCoef;
            tpGrDb   += (tpLimiter.lastGrDb - tpGrDb) * (tpLimiter.lastGrDb > tpGrDb ? meterAtk : meterRel);

            if ((++scopeDecim & 3) == 0)
            {
                scopeDry[(size_t) scopePos] = 0.5f * (dryDel[0] + dryDel[1]);
                scopeOut[(size_t) scopePos] = 0.5f * (oL + oR);
                scopePos = (scopePos + 1) & (kScopeSize - 1);
            }
            ppq += dppq;
        }
        ppqOwn = ppq;
        outPeak.store (blkPeak, std::memory_order_relaxed);
        stutterOn.store (stState == 2 || stState == 3, std::memory_order_relaxed);
        stutterCapturing.store (stState == 1, std::memory_order_relaxed);
        speedNow.store (tapeSpeed, std::memory_order_relaxed);
        stepNow.store (gateStep, std::memory_order_relaxed);
        gateNow.store (gate, std::memory_order_relaxed);
        lfoOut.store (lfoNow, std::memory_order_relaxed);
    }

    // for the display / tests
    std::atomic<float> outPeak { 0 }, speedNow { 1 }, gateNow { 1 }, lfoOut { 0 };
    std::atomic<int> stepNow { 0 };
    std::atomic<bool> stutterOn { false }, stutterCapturing { false };
    double currentLag() const { return lag; }

private:
    static inline float runDryOs (cmx::Oversampler& os, float in) noexcept
    {
        float hi[16];
        os.up (in, hi);
        return os.down (hi);
    }

    // Soft (tanh), Hard (clip) and Fold (sine) drive, 16x polyphase-IIR oversampled + 1st-order ADAA
    template <class C>
    static float shape (C& s, float in, float g, int mode) noexcept
    {
        float hi[16]; s.os.up (in, hi);
        const int F = s.os.factor();
        for (int k = 0; k < F; ++k)
        {
            double v = (double) hi[k] * g;
            if (mode == 2) v = std::clamp (v, -64.0, 64.0);
            const double d = v - s.xp;
            double y;
            if (std::abs (d) < 1.0e-6) y = nl (0.5 * (v + s.xp), mode);
            else y = (ad (v, mode) - ad (s.xp, mode)) / d;
            s.xp = v; hi[k] = (float) y;
        }
        return s.os.down (hi);
    }

    // 16x oversampled bitcrush + sample-and-hold (clean ultrasonic anti-aliasing, exact 7-sample OS delay, L=R symmetric)
    template <class C>
    static float shapeCrush (C& s, float in, float qStep, int hold16) noexcept
    {
        float hi[16]; s.os.up (in, hi);
        const int F = s.os.factor();
        for (int k = 0; k < F; ++k)
        {
            if (++s.holdN >= hold16)
            {
                s.holdN = 0;
                const float v = std::tanh ((double) hi[k]); // soft-bounded, no harsh wrap
                s.held = std::round (v * qStep) / qStep;
            }
            hi[k] = s.held;
        }
        return s.os.down (hi);
    }

    static double nl (double u, int mode) noexcept { return mode == 1 ? std::clamp (u, -1.0, 1.0) : mode == 2 ? std::sin (u * kPi * 0.5) : std::tanh (u); }
    static double ad (double u, int mode) noexcept
    {
        const double a = std::abs (u);
        if (mode == 1) return a < 1.0 ? 0.5 * u * u : a - 0.5;
        if (mode == 2) return -std::cos (u * kPi * 0.5) * (2.0 / kPi);
        return a + std::log1p (std::exp (-2.0 * a)) - 0.6931471805599453;
    }

    struct Chan
    {
        Svf f, djLp, djHp;
        std::array<Svf, 3> fm;
        float tone = 0.f, held = 0.f;
        int holdN = 0;
        cmx::Oversampler os, dryOs;
        detail::DelayLine dryDelay;
        detail::DcBlocker dcBlock;
        detail::KWeight kwPre, kwPost;
        double xp = 0.0;
    };

    Params P;
    double sr = 48000.0;
    int totalLatency = 51;
    std::array<Chan, 2> ch;
    detail::Biquad sideHp1, sideHp2;
    detail::TruePeakLimiter tpLimiter;

    detail::Smooth sDrOn, sFlOn, sGtOn, sAutoGain, sTpLim;
    detail::Smooth sDrDb, sDrToneLog, sFlCutLog, sFlReso, sFlVowel, sGtDepth, sIntensity, sMix, sOutG, sDj;

    std::array<std::vector<float>, 2> stBuf, tsBuf;
    float gate = 1.f, stX = 0.f, stGain = 1.f, tsX = 0.f, lfoNow = 0.f, tapeSpeed = 1.f;
    int stState = 0, stPos = 0, stLen = 64, tsW = 0, gateStep = 0;
    double speed = 1.0, lag = 0.0, ppqOwn = 0.0;
    bool prevTs = false, prevSt = false;

    double agPrePow = 1.0e-4, agPostPow = 1.0e-4;
    float agEnvCoef = 0.001f, agGainCoef = 0.001f, agGain = 1.0f;

    float meterAtk = 0.01f, meterRel = 0.001f, rmsCoef = 0.001f;
    float inPeakL = 0.f, inPeakR = 0.f, inRmsL = 0.f, inRmsR = 0.f;
    float outPeakL = 0.f, outPeakR = 0.f, outRmsL = 0.f, outRmsR = 0.f;
    float tpGrDb = 0.f;

    std::array<float, kScopeSize> scopeDry {}, scopeOut {};
    int scopePos = 0, scopeDecim = 0;
};
} // namespace cw::dsp
