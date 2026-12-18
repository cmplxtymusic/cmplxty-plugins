// Glitch Crusher DSP core (v1.2.0) - plain C++17, no JUCE dependency.
// Signal flow (per channel):
//   in -> matched dry delay (6 smp) / matched dry OS path
//      -> 8x elliptic polyphase OS: [sub-safe pre-shelf -> tanh drive -> SR hold -> bit quantizer]
//      -> 15 Hz DC blocker -> 120 Hz LR4 bass-mono (wet) -> tempo-synced stutter/glitch
//      -> TPT SVF filter (LP/HP/off) -> dry/wet mix -> output gain
//      -> switchable 8x polyphase-sinc lookahead true-peak limiter (-1.30 dB internal -> <= -1.0 dBTP)
// Constant reported latency = 6 + tpLimiter.lookahead (50 samples @ 48 kHz) across all modes.
// All buffers are allocated in prepare(); process() never allocates.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#include "Oversampler.h"

namespace gc
{
constexpr int kMaxChannels = 8;
constexpr int kScopeSize = 256;
constexpr int kOsLatency = 6; // exact 8x cmx::Oversampler impulse peak delay

struct Params
{
    float bits        = 8.0f;   // 1..16 (fractional allowed, smoothed)
    float downsample  = 1.0f;   // 1..64 hold factor. 1 = bits only.
    float drive       = 0.2f;   // 0..1
    float glitchProb  = 0.25f;  // 0..1 probability a grid slice becomes a stutter repeat
    int   glitchRate  = 2;      // 0:1/4  1:1/8  2:1/16  3:1/32
    int   reverseMode = 0;      // 0 forward, 1 reverse, 2 random per glitch
    int   filterType  = 0;      // 0 off, 1 lowpass, 2 highpass
    float cutoffHz    = 8000.f; // 20..20000
    float resonance   = 0.7f;   // Q, 0.5..10
    float mix         = 1.0f;   // 0..1
    float outGainDb   = 0.0f;   // -24..+12
    bool  crushOn     = true;   // CRUSH = drive + downsample + bit depth
    bool  glitchOn    = true;   // GLITCH = tempo-synced stutter
    bool  filterOn    = true;   // FILTER (also needs filterType != 0)
    int   oversample  = 8;      // 1, 2, 4 or 8
    bool  tpLimit     = false;  // 8x polyphase-sinc lookahead true-peak ceiling (-1.0 dBTP)
};

struct Transport
{
    double bpm        = 120.0;
    double ppq        = 0.0;
    bool   hasPpq     = false;
};

struct MeterSnapshot
{
    float inPeakL = 0.f, inPeakR = 0.f, inRmsL = 0.f, inRmsR = 0.f;
    float outPeakL = 0.f, outPeakR = 0.f, outRmsL = 0.f, outRmsR = 0.f;
    float tpGrDb = 0.f;
    bool  glitchActive = false;
};

namespace detail
{
inline constexpr double kPiD = 3.14159265358979323846;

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
    float next() noexcept { cur += (target - cur) * coef; return cur; }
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
    void setDelay (int d) noexcept { delay = std::max (0, std::min (d, cap - 1)); }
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
        r = clampf ((float) (1.0 - (2.0 * kPiD * hz / std::max (sr, 1000.0))), 0.90f, 0.9999f);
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
        const double w0 = 2.0 * kPiD * clampf ((float) fc, 10.f, (float) (sr * 0.45)) / sr;
        const double c = std::cos (w0), s = std::sin (w0), alpha = s / (2.0 * q), a0 = 1.0 + alpha;
        b0 = (float) ((1.0 + c) * 0.5 / a0); b1 = (float) (-(1.0 + c) / a0); b2 = b0;
        a1 = (float) ((-2.0 * c) / a0); a2 = (float) ((1.0 - alpha) / a0);
    }
    void setLowShelf (double sr, double fc, double gainDb, double slope = 0.707)
    {
        const double A = std::pow (10.0, gainDb / 40.0);
        const double w0 = 2.0 * kPiD * clampf ((float) fc, 10.f, (float) (sr * 0.45)) / sr;
        const double c = std::cos (w0), s = std::sin (w0);
        const double alpha = s / 2.0 * std::sqrt ((A + 1.0 / A) * (1.0 / slope - 1.0) + 2.0);
        const double twoSqrtAAlpha = 2.0 * std::sqrt (A) * alpha;
        const double a0 = (A + 1.0) + (A - 1.0) * c + twoSqrtAAlpha;
        b0 = (float) ((A * ((A + 1.0) - (A - 1.0) * c + twoSqrtAAlpha)) / a0);
        b1 = (float) ((2.0 * A * ((A - 1.0) - (A + 1.0) * c)) / a0);
        b2 = (float) ((A * ((A + 1.0) - (A - 1.0) * c - twoSqrtAAlpha)) / a0);
        a1 = (float) ((-2.0 * ((A - 1.0) + (A + 1.0) * c)) / a0);
        a2 = (float) (((A + 1.0) + (A - 1.0) * c - twoSqrtAAlpha) / a0);
    }
    inline float process (float x) noexcept
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// 8x Oversampled Lookahead True-Peak Safety Limiter (strictly <= -1.0 dBTP on 16x Kaiser-sinc).
// Constant latency = lookahead even when OFF (bit-exact dry delay when limMix == 0).
struct TruePeakLimiter
{
    static constexpr int kPhases = 8;
    static constexpr int kTaps = 16;

    float fir[kPhases][kTaps] {};
    float hist[kMaxChannels][kTaps] {};
    int histIdx = 0;

    std::array<DelayLine, kMaxChannels> audioDelay;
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
                const double sinc = (std::fabs (t) < 1.0e-9) ? 1.0 : std::sin (kPiD * t) / (kPiD * t);
                fir[p][k] = (float) (sinc * win);
                sum += fir[p][k];
            }
            if (std::fabs (sum) > 1.0e-9)
                for (int k = 0; k < kTaps; ++k) fir[p][k] = (float) (fir[p][k] / sum);
        }
    }
    void prepare (double sr, int numChannels)
    {
        buildPolyphaseSinc();
        lookahead = std::max (24, (int) std::lround (0.000917 * sr));
        holdLen = std::max (12, lookahead - 6);
        avgLen = std::max (12, lookahead - 8);
        for (int c = 0; c < std::min (numChannels, kMaxChannels); ++c) audioDelay[(size_t) c].prepare (lookahead);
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
    inline void processFrame (float* frame, int ch, float limMix) noexcept
    {
        float del[kMaxChannels] {};
        float tp = 0.f;
        for (int c = 0; c < ch; ++c)
        {
            del[c] = audioDelay[(size_t) c].process (frame[c]);
            hist[c][histIdx] = frame[c];
            tp = std::fmax (tp, std::fabs (frame[c]));
        }
        if (limMix > 1.0e-5f)
        {
            for (int p = 0; p < kPhases; ++p)
            {
                for (int c = 0; c < ch; ++c)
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
            for (int c = 0; c < ch; ++c) frame[c] = del[c];
            lastGrDb = 0.0f;
            return;
        }
        const float gFinal = 1.0f + limMix * (gSmooth - 1.0f);
        for (int c = 0; c < ch; ++c)
        {
            float y = del[c] * gFinal;
            // hard safety clamp only when limMix >= 0.999 to guarantee strict <= -1.0 dBTP
            if (limMix >= 0.999f)
            {
                const float hardCap = safeCeiling * 1.015f;
                y = clampf (y, -hardCap, hardCap);
            }
            frame[c] = y;
        }
        lastGrDb = (gFinal < 0.9999f) ? (-20.0f * std::log10 (std::fmax (gFinal, 1.0e-6f))) : 0.0f;
    }
};
} // namespace detail

class Engine
{
public:
    void prepare (double sampleRate, int /*maxBlockSize*/, int numChannels)
    {
        sr = sampleRate > 1000.0 ? sampleRate : 44100.0;
        nch = std::max (1, std::min (numChannels, kMaxChannels));
        const float coef = detail::onePole (0.020, sr);
        for (auto* s : { &sBits, &sDown, &sDrive, &sCut, &sRes, &sMix, &sGain })
            s->coef = coef;
        const float swCoef = detail::onePole (0.005, sr);
        sCrushOn.coef = sFiltOn.coef = sTpLim.coef = swCoef;

        capacity = (int) (2.2 * sr) + 8;
        for (int c = 0; c < nch; ++c)
        {
            rec[(size_t) c].assign ((size_t) capacity, 0.0f);
            frozen[(size_t) c].assign ((size_t) capacity, 0.0f);
            dryDelay[(size_t) c].prepare (kOsLatency);
            wetPad[(size_t) c].prepare (kOsLatency);
            dryOsPad[(size_t) c].prepare (kOsLatency);
            dcBlock[(size_t) c].prepare (sr, 15.0);
            preShelf[(size_t) c].setLowShelf (sr, 100.0, -3.0);
            postShelf[(size_t) c].setLowShelf (sr, 100.0, +3.0);
        }
        sideHp1.setHighpass (sr, 120.0);
        sideHp2.setHighpass (sr, 120.0);

        fadeLen = std::max (8, (int) (0.0015 * sr));
        gateCoef = detail::onePole (0.002, sr);
        meterAtk = detail::onePole (0.003, sr);
        meterRel = detail::onePole (0.140, sr);
        rmsCoef  = detail::onePole (0.050, sr);

        osFactor = 8;
        for (int c = 0; c < kMaxChannels; ++c)
        {
            os[(size_t) c].setFactor (8);
            dryOs[(size_t) c].setFactor (8);
        }
        updateOsPadding (8);

        tpLimiter.prepare (sr, nch);
        totalLatency = kOsLatency + tpLimiter.lookahead;

        reset();
        snapSmoothers();
    }

    int getLatencySamples() const noexcept { return totalLatency; }

    void reset()
    {
        for (int c = 0; c < nch; ++c)
        {
            std::fill (rec[(size_t) c].begin(), rec[(size_t) c].end(), 0.0f);
            std::fill (frozen[(size_t) c].begin(), frozen[(size_t) c].end(), 0.0f);
            held[(size_t) c] = 0.f; ic1[(size_t) c] = ic2[(size_t) c] = 0.f;
            os[(size_t) c].reset();
            dryOs[(size_t) c].reset();
            dryDelay[(size_t) c].reset();
            wetPad[(size_t) c].reset();
            dryOsPad[(size_t) c].reset();
            dcBlock[(size_t) c].reset();
            preShelf[(size_t) c].reset();
            postShelf[(size_t) c].reset();
        }
        sideHp1.reset(); sideHp2.reset();
        tpLimiter.reset();
        writePos = 0; holdCnt = 1.0e9f; glitching = false; reversed = false;
        frozenLen = 1; playPos = 0; gate = 0.f; lastSliceIdx = INT64_MIN; freePpq = 0.0;
        rng = 0x9E3779B97F4A7C15ull; slicesSeen = glitchSlices = 0;
        inPeakL = inPeakR = inRmsL = inRmsR = 0.f;
        outPeakL = outPeakR = outRmsL = outRmsR = 0.f;
        tpGrDb = 0.f;
        scopeDry.fill (0.f); scopeOut.fill (0.f); scopePos = 0; scopeDecim = 0;
    }

    void setParams (const Params& p)
    {
        params = p;
        sBits.set (detail::clampf (p.bits, 1.0f, 16.0f));
        sDown.set (detail::clampf (p.downsample, 1.0f, 64.0f));
        sDrive.set (detail::clampf (p.drive, 0.f, 1.f));
        sCut.set (std::log (detail::clampf (p.cutoffHz, 20.f, 20000.f)));
        sRes.set (detail::clampf (p.resonance, 0.5f, 10.f));
        sMix.set (detail::clampf (p.mix, 0.f, 1.f));
        sGain.set (std::pow (10.0f, detail::clampf (p.outGainDb, -24.f, 12.f) / 20.0f));
        sCrushOn.set (p.crushOn ? 1.0f : 0.0f);
        sFiltOn.set (p.filterOn && p.filterType != 0 ? 1.0f : 0.0f);
        sTpLim.set (p.tpLimit ? 1.0f : 0.0f);
        const int f = p.oversample >= 8 ? 8 : p.oversample >= 4 ? 4 : p.oversample >= 2 ? 2 : 1;
        if (f != osFactor)
        {
            osFactor = f;
            for (int c = 0; c < kMaxChannels; ++c)
            {
                os[(size_t) c].setFactor (f);
                dryOs[(size_t) c].setFactor (f);
            }
            updateOsPadding (f);
            holdCnt = 1.0e9f;
        }
    }

    void snapSmoothers()
    {
        for (auto* s : { &sBits, &sDown, &sDrive, &sCut, &sRes, &sMix, &sGain, &sCrushOn, &sFiltOn, &sTpLim })
            s->snap (s->target);
    }

    void process (float* const* io, int numChannels, int numSamples, const Transport& tp) noexcept
    {
        const int ch = std::min (numChannels, nch);
        const int N = (int) glitchDiv (params.glitchRate);
        const double bpm = std::fmax (30.0, std::fmin (300.0, tp.bpm > 0 ? tp.bpm : 120.0));
        const double beatsPerStep = 4.0 / (double) N;
        const double ppqPerSample = bpm / 60.0 / sr;
        const int sliceSamples = std::max (16, std::min (capacity - 8, (int) std::lround (beatsPerStep * 60.0 / bpm * sr)));
        const float prob = params.glitchOn ? detail::clampf (params.glitchProb, 0.f, 1.f) : 0.0f;
        double ppq = tp.hasPpq ? tp.ppq : freePpq;

        for (int i = 0; i < numSamples; ++i)
        {
            const float bits = sBits.next(), down = sDown.next(), drv = sDrive.next();
            const float cutL = sCut.next(), q = sRes.next(), mix = sMix.next(), gain = sGain.next();
            const float crushAmt = sCrushOn.next(), filtAmt = sFiltOn.next(), tpLimAmt = sTpLim.next();
            const bool filtActive = filtAmt > 1.0e-4f || sFiltOn.target > 0.5f;
            const bool crushActive = crushAmt > 1.0e-5f || sCrushOn.target > 0.5f;

            // --- slice grid (tempo sync) ---
            const auto sliceIdx = (int64_t) std::floor (ppq / beatsPerStep);
            if (sliceIdx != lastSliceIdx)
            {
                const bool first = (lastSliceIdx == INT64_MIN);
                lastSliceIdx = sliceIdx;
                if (! first) onSliceBoundary (prob, sliceSamples, ch);
            }
            ppq += ppqPerSample;

            // --- crusher params ---
            const int F = osFactor;
            const float downHi = (down <= 1.0001f) ? 1.0f : down * (float) F;
            const float qAmt = detail::clampf ((16.0f - bits) / 0.05f, 0.0f, 1.0f);
            const float step = 2.0f / std::exp2 (bits);
            const float invStep = 1.0f / step;
            const float lim = 1.0f - 0.5f * step;
            const float g = 1.0f + 19.0f * drv;
            const float invTanhG = 1.0f / std::tanh (g);

            // --- filter coefficients (TPT SVF) ---
            const float fc = std::fmin (std::exp (cutL), 0.45f * (float) sr);
            const float gg = std::tan (3.14159265358979f * fc / (float) sr);
            const float k = 1.0f / q;
            const float a1 = 1.0f / (1.0f + gg * (gg + k));
            const float a2 = gg * a1, a3 = gg * a2;

            // --- glitch gate ---
            gate += ((glitching ? 1.0f : 0.0f) - gate) * gateCoef;
            float env = 1.0f;
            {
                const int e = std::min (playPos, frozenLen - 1 - playPos);
                env = e >= fadeLen ? 1.0f : (float) e / (float) fadeLen;
            }
            const int rp = reversed ? (frozenLen - 1 - playPos) : playPos;

            float rawIn[kMaxChannels] {}, dryExact[kMaxChannels] {}, dryAligned[kMaxChannels] {};
            float hi[kMaxChannels][16] {}, hiDry[kMaxChannels][16] {};

            for (int c = 0; c < ch; ++c)
            {
                const float x = detail::sanitize (io[c][i]);
                rawIn[c] = x;
                dryExact[c] = dryDelay[(size_t) c].process (x);
                if (crushActive)
                {
                    // Gentle complementary sub-safe pre-shelf scaled by drive
                    const float pre = preShelf[(size_t) c].process (x);
                    const float xForDrive = x + drv * (pre - x);
                    os[(size_t) c].up (xForDrive, hi[c]);
                    dryOs[(size_t) c].up (x, hiDry[c]);
                }
            }

            if (crushActive)
            {
                for (int s = 0; s < F; ++s)
                {
                    holdCnt += 1.0f;
                    const bool resample = holdCnt >= downHi;
                    if (resample) { holdCnt -= downHi; if (holdCnt >= downHi) holdCnt = 0.f; }
                    for (int c = 0; c < ch; ++c)
                    {
                        float x = hi[c][s];
                        if (drv > 1.0e-4f) x = x + drv * (std::tanh (g * x) * invTanhG - x);
                        if (resample) held[(size_t) c] = x;
                        float y = (downHi <= 1.0001f) ? x : held[(size_t) c];
                        if (qAmt > 1.0e-4f)
                        {
                            float qy = std::fabs (y) < 1.0e-9f ? 0.0f : std::copysign ((std::floor (std::fabs (y) * invStep) + 0.5f) * step, y);
                            qy = std::fmax (-lim, std::fmin (lim, qy));
                            y = y + qAmt * (qy - y);
                        }
                        hi[c][s] = y;
                    }
                }
            }

            float wet[kMaxChannels] {};
            const float alignAmt = crushAmt * detail::clampf (mix * 20.0f, 0.0f, 1.0f);
            for (int c = 0; c < ch; ++c)
            {
                if (crushActive)
                {
                    float y = wetPad[(size_t) c].process (os[(size_t) c].down (hi[c]));
                    const float post = postShelf[(size_t) c].process (y);
                    y = y + drv * (post - y);
                    y = dcBlock[(size_t) c].process (y);

                    const float dOs = dryOsPad[(size_t) c].process (dryOs[(size_t) c].down (hiDry[c]));
                    dryAligned[c] = dryExact[c] + alignAmt * (dOs - dryExact[c]);
                    wet[c] = dryAligned[c] + crushAmt * (y - dryAligned[c]);
                }
                else
                {
                    dryAligned[c] = dryExact[c];
                    wet[c] = dryExact[c];
                }
            }

            // 120 Hz LR4 bass-mono on crushed wet stereo signal (only when crush is active)
            if (ch >= 2 && crushAmt > 1.0e-5f)
            {
                const float mid = 0.5f * (wet[0] + wet[1]);
                const float side = 0.5f * (wet[0] - wet[1]);
                const float sideHi = sideHp2.process (sideHp1.process (side));
                const float sOut = side + crushAmt * (sideHi - side);
                wet[0] = mid + sOut;
                wet[1] = mid - sOut;
            }

            float frame[kMaxChannels] {};
            for (int c = 0; c < ch; ++c)
            {
                float y = wet[c];
                rec[(size_t) c][(size_t) writePos] = y;
                if (gate > 1.0e-4f)
                {
                    const float gl = frozen[(size_t) c][(size_t) rp] * env;
                    y += gate * (gl - y);
                }
                if (filtActive && params.filterType != 0)
                {
                    const float v3 = y - ic2[(size_t) c];
                    const float v1 = a1 * ic1[(size_t) c] + a2 * v3;
                    const float v2 = ic2[(size_t) c] + a2 * ic1[(size_t) c] + a3 * v3;
                    ic1[(size_t) c] = 2.0f * v1 - ic1[(size_t) c];
                    ic2[(size_t) c] = 2.0f * v2 - ic2[(size_t) c];
                    const float f = params.filterType == 1 ? v2 : (y - k * v1 - v2);
                    y = filtAmt >= 1.0f ? f : y + filtAmt * (f - y);
                    if (! (std::fabs (ic1[(size_t) c]) < 1.0e6f && std::fabs (ic2[(size_t) c]) < 1.0e6f))
                        ic1[(size_t) c] = ic2[(size_t) c] = 0.f;
                }
                else { ic1[(size_t) c] = ic2[(size_t) c] = 0.f; }

                const float dryM = (mix <= 1.0e-6f) ? dryExact[c] : dryAligned[c];
                frame[c] = ((1.0f - mix) * dryM + mix * y) * gain;
            }

            // Switchable 8x lookahead true-peak ceiling (constant lookahead latency even when off)
            tpLimiter.processFrame (frame, ch, tpLimAmt);

            for (int c = 0; c < ch; ++c)
                io[c][i] = detail::sanitize (frame[c]);

            // Update live meters & dual-trace scope
            updateMeters (rawIn[0], ch > 1 ? rawIn[1] : rawIn[0],
                          io[0][i], ch > 1 ? io[1][i] : io[0][i],
                          dryExact[0]);

            if (++writePos >= capacity) writePos = 0;
            if (++playPos >= frozenLen) playPos = 0;
        }
        if (! tp.hasPpq) freePpq = ppq;
    }

    MeterSnapshot getMeters() const noexcept
    {
        return { inPeakL, inPeakR, std::sqrt (std::fmax (0.f, inRmsL)), std::sqrt (std::fmax (0.f, inRmsR)),
                 outPeakL, outPeakR, std::sqrt (std::fmax (0.f, outRmsL)), std::sqrt (std::fmax (0.f, outRmsR)),
                 tpGrDb, glitching };
    }

    // diagnostics (for tests)
    int64_t slicesSeen = 0, glitchSlices = 0;
    int sliceLengthSamples (double bpm, int rate) const
    {
        return (int) std::lround ((4.0 / glitchDiv (rate)) * 60.0 / bpm * sr);
    }

    // live dual-trace scope ring (read by UI timer)
    std::array<float, kScopeSize> scopeDry {}, scopeOut {};
    int scopePos = 0;

private:
    void updateOsPadding (int f) noexcept
    {
        // Impulse peak offsets of cmx::Oversampler: 1x=0, 2x=5, 4x=6, 8x=6
        const int osDel = (f >= 4) ? 6 : (f == 2 ? 5 : 0);
        const int pad = std::max (0, kOsLatency - osDel);
        for (int c = 0; c < nch; ++c)
        {
            wetPad[(size_t) c].setDelay (pad);
            dryOsPad[(size_t) c].setDelay (pad);
        }
    }

    inline void updateMeters (float iL, float iR, float oL, float oR, float dL) noexcept
    {
        const float aiL = std::fabs (iL), aiR = std::fabs (iR);
        const float aoL = std::fabs (oL), aoR = std::fabs (oR);
        inPeakL  += (aiL - inPeakL)  * (aiL > inPeakL  ? meterAtk : meterRel);
        inPeakR  += (aiR - inPeakR)  * (aiR > inPeakR  ? meterAtk : meterRel);
        outPeakL += (aoL - outPeakL) * (aoL > outPeakL ? meterAtk : meterRel);
        outPeakR += (aoR - outPeakR) * (aoR > outPeakR ? meterAtk : meterRel);
        inRmsL   += (iL * iL - inRmsL)   * rmsCoef;
        inRmsR   += (iR * iR - inRmsR)   * rmsCoef;
        outRmsL  += (oL * oL - outRmsL)  * rmsCoef;
        outRmsR  += (oR * oR - outRmsR)  * rmsCoef;
        tpGrDb   += (tpLimiter.lastGrDb - tpGrDb) * (tpLimiter.lastGrDb > tpGrDb ? meterAtk : meterRel);
        if (++scopeDecim >= 4)
        {
            scopeDecim = 0;
            scopeDry[(size_t) scopePos] = dL;
            scopeOut[(size_t) scopePos] = oL;
            if (++scopePos >= kScopeSize) scopePos = 0;
        }
    }

    static int glitchDiv (int rate) noexcept
    {
        static const int d[4] = { 4, 8, 16, 32 };
        return d[std::max (0, std::min (3, rate))];
    }
    float rand01() noexcept
    {
        rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
        return (float) ((rng >> 40) & 0xFFFFFF) / 16777216.0f;
    }
    void onSliceBoundary (float prob, int sliceSamples, int ch) noexcept
    {
        ++slicesSeen;
        const bool hit = prob > 0.f && rand01() < prob;
        if (! hit) { glitching = false; return; }
        ++glitchSlices;
        if (glitching && frozenLen == sliceSamples) return;
        frozenLen = sliceSamples;
        for (int c = 0; c < ch; ++c)
        {
            auto& r = rec[(size_t) c]; auto& f = frozen[(size_t) c];
            int src = writePos - sliceSamples; if (src < 0) src += capacity;
            for (int n = 0; n < sliceSamples; ++n)
            {
                f[(size_t) n] = r[(size_t) src];
                if (++src >= capacity) src = 0;
            }
        }
        playPos = 0; glitching = true;
        reversed = params.reverseMode == 1 || (params.reverseMode == 2 && rand01() < 0.5f);
    }

    Params params;
    double sr = 44100.0;
    int nch = 2, capacity = 0, writePos = 0, frozenLen = 1, playPos = 0, fadeLen = 64;
    int totalLatency = 50;
    bool glitching = false, reversed = false;
    float holdCnt = 1.0e9f, gate = 0.f, gateCoef = 0.01f;
    float meterAtk = 0.1f, meterRel = 0.01f, rmsCoef = 0.01f;
    float inPeakL = 0.f, inPeakR = 0.f, inRmsL = 0.f, inRmsR = 0.f;
    float outPeakL = 0.f, outPeakR = 0.f, outRmsL = 0.f, outRmsR = 0.f;
    float tpGrDb = 0.f;
    int scopeDecim = 0;
    int64_t lastSliceIdx = INT64_MIN;
    double freePpq = 0.0;
    uint64_t rng = 0x9E3779B97F4A7C15ull;
    detail::Smooth sBits, sDown, sDrive, sCut, sRes, sMix, sGain, sCrushOn, sFiltOn, sTpLim;
    std::array<std::vector<float>, kMaxChannels> rec, frozen;
    std::array<float, kMaxChannels> held {}, ic1 {}, ic2 {};
    std::array<cmx::Oversampler, kMaxChannels> os {}, dryOs {};
    std::array<detail::DelayLine, kMaxChannels> dryDelay {}, wetPad {}, dryOsPad {};
    std::array<detail::DcBlocker, kMaxChannels> dcBlock {};
    std::array<detail::Biquad, kMaxChannels> preShelf {}, postShelf {};
    detail::Biquad sideHp1 {}, sideHp2 {};
    detail::TruePeakLimiter tpLimiter;
    int osFactor = 8;
};
} // namespace gc
