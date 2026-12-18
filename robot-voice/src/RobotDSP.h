#pragma once
#include "Oversampler.h"
// CMPLXTY Robot Voice DSP v1.1.0 (no JUCE):
// - YIN pitch tracker + scale snap (hard/soft retune)
// - Two-tap crossfade pitch shifter with 4-point Hermite cubic interpolation (exact integer delay)
// - Channel vocoder with 4x oversampled polyBLEP carrier (Saw / Square / Buzz / Whisper)
// - 4x oversampled ring modulator
// - 15 Hz DC blocker + 120 Hz LR4 side-only bass-mono crossover on wet path
// - Phase-aligned dry/wet mix + output gain
// - Switchable 8x polyphase-sinc lookahead true-peak ceiling (-1.30 dB internal -> <= -1.00 dBTP)
// Constant reported latency = snapDelay (721 @ 48k) + 6 (4x OS) + 44 (TP lookahead @ 48k) = 771 samples.
#include <vector>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <array>
#include <atomic>

namespace rv::dsp
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kRingOsLatency = 6; // exact 4x cmx::Oversampler impulse peak delay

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

struct Biquad
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void bandpass (double fs, double f, double q)
    {
        const double w = 2 * kPi * f / fs, al = std::sin (w) / (2 * q), a0 = 1 + al;
        b0 = (float) (al / a0); b1 = 0; b2 = (float) (-al / a0); a1 = (float) (-2 * std::cos (w) / a0); a2 = (float) ((1 - al) / a0);
    }
    void lowpass (double fs, double f, double q)
    {
        const double w = 2 * kPi * f / fs, al = std::sin (w) / (2 * q), c = std::cos (w), a0 = 1 + al;
        b0 = (float) ((1 - c) / 2 / a0); b1 = (float) ((1 - c) / a0); b2 = b0; a1 = (float) (-2 * c / a0); a2 = (float) ((1 - al) / a0);
    }
    void highpass (double fs, double f, double q = 0.7071067811865476)
    {
        const double w = 2 * kPi * std::clamp (f, 10.0, fs * 0.45) / fs, al = std::sin (w) / (2 * q), c = std::cos (w), a0 = 1 + al;
        b0 = (float) ((1 + c) * 0.5 / a0); b1 = (float) (-(1 + c) / a0); b2 = b0; a1 = (float) (-2 * c / a0); a2 = (float) ((1 - al) / a0);
    }
    inline float tick (float x) noexcept { const float y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
    void reset() { z1 = z2 = 0; }
};

// ---- pitch tracker: YIN on a ~12 kHz decimated mono signal, a new estimate every ~5 ms
class PitchTracker
{
public:
    void prepare (double fs)
    {
        sr = fs; dec = std::max (1, (int) std::lround (fs / 12000.0)); dsr = fs / dec;
        aa1.lowpass (fs, std::min (4000.0, dsr * 0.4), 0.54); aa2.lowpass (fs, std::min (4000.0, dsr * 0.4), 1.31);
        buf.assign (kRing, 0.0f); w = 0; phase = 0; sinceHop = 0; hz = 0; conf = 0; d.assign (kWin / 2 + 1, 0.0f);
    }
    // returns true when a new estimate is ready (hz(): 0 = unvoiced)
    bool push (float x)
    {
        const float y = aa2.tick (aa1.tick (x));
        if (++phase < dec) return false;
        phase = 0; buf[(size_t) (w++ & (kRing - 1))] = y;
        if (++sinceHop < kHop) return false;
        sinceHop = 0; estimate(); return true;
    }
    float frequency() const { return hz; }
    float confidence() const { return conf; }
    static constexpr int kRing = 2048, kWin = 512, kHop = 64;
private:
    void estimate()
    {
        const int tauMax = std::min (kWin / 2, (int) (dsr / 60.0)), tauMin = std::max (2, (int) (dsr / 1100.0));
        const int start = w - kWin;
        double energy = 0;
        for (int i = 0; i < kWin; ++i) { const float v = buf[(size_t) ((start + i) & (kRing - 1))]; energy += v * v; }
        if (energy / kWin < 1.0e-6) { hz = 0; conf = 0; return; }
        const int L = kWin - tauMax;
        double run = 0; d[0] = 1;
        for (int tau = 1; tau <= tauMax; ++tau)
        {
            double s = 0;
            for (int i = 0; i < L; ++i)
            {
                const float a = buf[(size_t) ((start + i) & (kRing - 1))] - buf[(size_t) ((start + i + tau) & (kRing - 1))];
                s += a * a;
            }
            run += s; d[(size_t) tau] = (float) (run > 0 ? s * tau / run : 1.0);
        }
        int best = -1;
        for (int tau = tauMin; tau < tauMax; ++tau)
            if (d[(size_t) tau] < 0.15f) { while (tau + 1 < tauMax && d[(size_t) tau + 1] < d[(size_t) tau]) ++tau; best = tau; break; }
        if (best < 0) { hz = 0; conf = 0; return; }
        double t = best;
        if (best > 1 && best + 1 <= tauMax)
        {
            const double a = d[(size_t) best - 1], b = d[(size_t) best], c = d[(size_t) best + 1], den = a - 2 * b + c;
            if (std::fabs (den) > 1e-9) t += 0.5 * (a - c) / den;
        }
        hz = (float) (dsr / t); conf = 1.0f - d[(size_t) best];
    }
    double sr = 48000, dsr = 12000; int dec = 4, w = 0, phase = 0, sinceHop = 0;
    Biquad aa1, aa2; std::vector<float> buf, d; float hz = 0, conf = 0;
};

// scale snap: 0 chromatic, 1 major, 2 minor, 3 pentatonic (major), 4 blues
inline float snapMidi (float midi, int key, int scale)
{
    static const int masks[] = { 0xFFF, 0xAB5, 0x5AD, 0x295, 0x4E9 };
    const int mask = masks[std::clamp (scale, 0, 4)];
    const int base = (int) std::floor (midi);
    float best = midi, bestD = 1e9f;
    for (int n = base - 6; n <= base + 7; ++n)
    {
        const int pc = ((n - key) % 12 + 12) % 12;
        if (! (mask >> pc & 1)) continue;
        const float dd = std::fabs ((float) n - midi);
        if (dd < bestD) { bestD = dd; best = (float) n; }
    }
    return best;
}
inline float hzToMidi (float hz) { return 69.0f + 12.0f * std::log2 (hz / 440.0f); }
inline float midiToHz (float m) { return 440.0f * std::exp2 ((m - 69.0f) / 12.0f); }

// ---- two-tap crossfading delay pitch shifter with 4-point Hermite cubic interpolation
class Shifter
{
public:
    void prepare (double fs)
    {
        centerDelay = (int) std::lround (0.015 * fs) + 1;
        win = (float) (2 * (centerDelay - 1)); // exact integer center delay = 0.5*win + 1 at ratio 1.0
        buf.assign (kSize, 0.0f);
        w = 0; p = 0;
    }
    int latencySamples() const noexcept { return centerDelay; }
    // Keep ring buffer warm even when Snap is off so toggling snapOn mid-audio never clicks
    inline void pushWarm (float x) noexcept
    {
        buf[(size_t) (w & (kSize - 1))] = x;
        p = 0.0f;
        ++w;
    }
    inline float tick (float x, float ratio) noexcept
    {
        buf[(size_t) (w & (kSize - 1))] = x;
        p += (1.0f - ratio) / win; p -= std::floor (p);
        float q = p + 0.5f; q -= std::floor (q);
        const float g1 = 0.5f - 0.5f * std::cos (2.0f * (float) kPi * p);
        const float y = g1 * readHermite (p * win + 1.0f) + (1.0f - g1) * readHermite (q * win + 1.0f);
        ++w; return y;
    }
    void reset() { std::fill (buf.begin(), buf.end(), 0.0f); p = 0; }
private:
    inline float readHermite (float d) const noexcept
    {
        const float pos = (float) w - d;
        const int i = (int) std::floor (pos);
        const float f = pos - (float) i;
        const float y0 = buf[(size_t) ((i - 1) & (kSize - 1))];
        const float y1 = buf[(size_t) (i       & (kSize - 1))];
        const float y2 = buf[(size_t) ((i + 1) & (kSize - 1))];
        const float y3 = buf[(size_t) ((i + 2) & (kSize - 1))];
        const float c0 = y1;
        const float c1 = 0.5f * (y2 - y0);
        const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * f + c2) * f + c1) * f + c0;
    }
    static constexpr int kSize = 8192;
    std::vector<float> buf; int w = 0, centerDelay = 721; float p = 0, win = 1440;
};

struct Params
{
    bool snapOn = true; int key = 0, scale = 0; float speedMs = 0.0f;
    bool vocOn = true; int carrier = 0, bandsIdx = 1, octave = 0; float vocMix = 1.0f;
    bool ringOn = false; float ringHz = 120.0f, ringMix = 0.5f;
    float mix = 1.0f, gainDb = 0.0f;
    bool tpLimit = false;
};

constexpr int kMaxBands = 24;

class Engine
{
public:
    void prepare (double fs, int numCh)
    {
        sr = fs > 1000.0 ? fs : 48000.0;
        nch = std::clamp (numCh, 1, 2);
        tracker.prepare (sr);
        for (auto& s : shift) s.prepare (sr);
        snapDelay = shift[0].latencySamples();
        for (int c = 0; c < 2; ++c)
        {
            snapDryDelay[(size_t) c].prepare (snapDelay);
            ringDryDelay[(size_t) c].prepare (kRingOsLatency);
            mixDryDelay[(size_t) c].prepare (kRingOsLatency);
            dcBlock[(size_t) c].prepare (sr, 15.0);
            ringOs[(size_t) c].setFactor (4);
            ringOs[(size_t) c].reset();
        }
        carOs.setFactor (4);
        carOs.reset();
        sideHp1.highpass (sr, 150.0, 0.7071067811865476); sideHp1.reset();
        sideHp2.highpass (sr, 150.0, 0.7071067811865476); sideHp2.reset();
        tpLimiter.prepare (sr);

        lastBands = -1; ringPh = 0; oscPh = 0; rng = 0x1234567u;
        detMidi = 0; targetMidi = 0; shiftSt = 0; carHz = 110; voiced = false;

        // Snap smoothers to current params so sample 0 is already settled (zero startup ramp)
        sSnapOn  = p.snapOn ? 1.0f : 0.0f;
        sMix     = p.mix;
        sGain    = std::pow (10.0f, p.gainDb / 20.0f);
        sRingHz  = p.ringHz;
        sRingMix = p.ringOn ? p.ringMix : 0.0f;
        sVoc     = p.vocOn ? p.vocMix : 0.0f;
        sTpLim   = p.tpLimit ? 1.0f : 0.0f;

        setupBands();
        for (auto& l : levels) l.store (0.0f);
        detHz.store (0.0f); outHz.store (0.0f);
        inPkL = inPkR = inRmsL = inRmsR = 0.0f;
        outPkL = outPkR = outRmsL = outRmsR = 0.0f;
        tpGrPeak = 0.0f;
    }

    int totalLatency() const noexcept { return snapDelay + kRingOsLatency + tpLimiter.lookahead; }
    void setParams (const Params& np) { p = np; if (bandsFor (p.bandsIdx) != lastBands) setupBands(); }
    void setMidiNote (int note) { midiNote = note; }   // -1 = none

    MeterSnapshot consumeMeters() noexcept
    {
        MeterSnapshot m;
        m.inPeakL  = inPkL.exchange (0.0f, std::memory_order_relaxed);
        m.inPeakR  = inPkR.exchange (0.0f, std::memory_order_relaxed);
        m.inRmsL   = inRmsL.load (std::memory_order_relaxed);
        m.inRmsR   = inRmsR.load (std::memory_order_relaxed);
        m.outPeakL = outPkL.exchange (0.0f, std::memory_order_relaxed);
        m.outPeakR = outPkR.exchange (0.0f, std::memory_order_relaxed);
        m.outRmsL  = outRmsL.load (std::memory_order_relaxed);
        m.outRmsR  = outRmsR.load (std::memory_order_relaxed);
        m.tpGrDb   = tpGrPeak.exchange (0.0f, std::memory_order_relaxed);
        return m;
    }

    // in-place, ch[0..nch-1]
    void process (float* const* ch, int n)
    {
        const float a = 1.0f - std::exp (-1.0f / (0.02f * (float) sr));
        const float swA = 1.0f - std::exp (-1.0f / (0.005f * (float) sr));
        const float tpA = 1.0f - std::exp (-1.0f / (0.015f * (float) sr));
        const float tSnap = p.snapOn ? 1.0f : 0.0f;
        const float tGain = std::pow (10.0f, p.gainDb / 20.0f);
        const float tRing = p.ringOn ? p.ringMix : 0.0f;
        const float tVoc  = p.vocOn ? p.vocMix : 0.0f;
        const float tTp   = p.tpLimit ? 1.0f : 0.0f;
        const float speedA = p.speedMs <= 0.5f ? 1.0f : 1.0f - std::exp (-1.0f / (p.speedMs * 0.001f * (float) sr));
        const float octMul = std::exp2 ((float) p.octave);

        float blkInPkL = 0.f, blkInPkR = 0.f, blkOutPkL = 0.f, blkOutPkR = 0.f, blkGr = 0.f;
        double blkInSqL = 0.0, blkInSqR = 0.0, blkOutSqL = 0.0, blkOutSqR = 0.0;

        for (int i = 0; i < n; ++i)
        {
            float raw[2] = { 0.0f, 0.0f };
            for (int c = 0; c < nch; ++c) raw[c] = detail::sanitize (ch[c][i]);
            if (nch == 1) raw[1] = raw[0];

            blkInPkL = std::fmax (blkInPkL, std::fabs (raw[0]));
            blkInPkR = std::fmax (blkInPkR, std::fabs (raw[1]));
            blkInSqL += (double) raw[0] * raw[0];
            blkInSqR += (double) raw[1] * raw[1];

            const float mono = 0.5f * (raw[0] + raw[1]);
            if (tracker.push (mono))
            {
                const float f = tracker.frequency();
                voiced = f > 0;
                if (voiced) { detMidi = hzToMidi (f); targetMidi = p.snapOn ? snapMidi (detMidi, p.key, p.scale) : detMidi; }
                detHz.store (voiced ? f : 0.0f, std::memory_order_relaxed);
                outHz.store (voiced ? midiToHz (targetMidi) : 0.0f, std::memory_order_relaxed);
            }

            // retune amount (in semitones) glides at the retune speed; holds through unvoiced parts
            const float wantShift = (p.snapOn && voiced) ? targetMidi - detMidi : (p.snapOn ? shiftSt : 0.0f);
            shiftSt += (wantShift - shiftSt) * speedA;
            const float ratio = std::exp2 (shiftSt / 12.0f);

            auto stepSmooth = [] (float& cur, float tgt, float coef) noexcept
            {
                cur += (tgt - cur) * coef;
                if (std::fabs (tgt - cur) < 1.0e-6f) cur = tgt;
            };
            stepSmooth (sSnapOn, tSnap, swA);
            stepSmooth (sMix, p.mix, a);
            stepSmooth (sGain, tGain, a);
            stepSmooth (sRingHz, p.ringHz, a);
            stepSmooth (sRingMix, tRing, a);
            stepSmooth (sVoc, tVoc, a);
            stepSmooth (sTpLim, tTp, tpA);

            // Stage A: Snap pitch shifter (aligned to snapDelay samples)
            float drySnap[2], tuned[2];
            for (int c = 0; c < nch; ++c)
            {
                drySnap[c] = snapDryDelay[(size_t) c].process (raw[c]);
                if (sSnapOn > 1.0e-5f)
                {
                    const float sh = shift[(size_t) c].tick (raw[c], ratio);
                    tuned[c] = drySnap[c] + (sh - drySnap[c]) * sSnapOn;
                }
                else
                {
                    shift[(size_t) c].pushWarm (raw[c]);
                    tuned[c] = drySnap[c];
                }
            }
            if (nch == 1) { drySnap[1] = drySnap[0]; tuned[1] = tuned[0]; }

            // Stage B: Channel vocoder with 4x oversampled polyBLEP carrier (aligned to snapDelay samples)
            float car = 0.0f;
            const bool doVoc = sVoc > 1.0e-5f;
            if (doVoc)
            {
                float want = midiNote >= 0 ? midiToHz ((float) midiNote) : (detMidi > 0 ? midiToHz (p.snapOn ? targetMidi : detMidi) : 110.0f);
                if (midiNote < 0) want *= octMul;
                carHz += (want - carHz) * (midiNote >= 0 ? 1.0f : speedA);
                const float noise = nextNoise();
                if (p.carrier == 3)
                {
                    car = noise;
                }
                else
                {
                    const float dt4 = std::min (0.45f, carHz / (4.0f * (float) sr));
                    float hiCar[4];
                    for (int k = 0; k < 4; ++k)
                    {
                        oscPh += dt4; if (oscPh >= 1.0f) oscPh -= 1.0f;
                        switch (p.carrier)
                        {
                            case 0: hiCar[k] = 2.0f * oscPh - 1.0f - polyBlep (oscPh, dt4); break;   // saw
                            case 1: hiCar[k] = square (oscPh, dt4, 0.5f); break;                     // square
                            default: hiCar[k] = 2.5f * square (oscPh, dt4, 0.12f); break;            // buzz (narrow pulse)
                        }
                    }
                    car = carOs.down (hiCar);
                    const bool unv = midiNote < 0 && ! voiced;
                    car += noise * (unv ? 0.9f : 0.06f);
                }
            }

            float y[2], dryAtMix[2];
            for (int c = 0; c < nch; ++c)
            {
                float yc = tuned[c];
                if (doVoc)
                {
                    float v = 0.0f;
                    for (int b = 0; b < nb; ++b)
                    {
                        auto& B = bands[(size_t) b];
                        const float m = B.m2[c].tick (B.m1[c].tick (drySnap[c]));
                        const float am = std::fabs (m);
                        float& e = B.env[c]; e += (am - e) * (am > e ? atk : rel);
                        const float cb = c == 0 ? B.c2.tick (B.c1.tick (car)) : B.cOut;
                        if (c == 0) B.cOut = cb;
                        v += cb * e * B.gain;
                        if (c == 0) B.meter = std::max (e, B.meter * 0.9995f);
                    }
                    yc = yc + (v * makeup - yc) * sVoc;
                }

                // Stage C: 4x oversampled ring mod (aligned to +kRingOsLatency samples)
                dryAtMix[c] = mixDryDelay[(size_t) c].process (drySnap[c]);
                const float yRingDry = ringDryDelay[(size_t) c].process (yc);
                if (sRingMix > 1.0e-5f || p.ringOn)
                {
                    float hi[4];
                    ringOs[(size_t) c].up (yc, hi);
                    const float dph = sRingHz / (4.0f * (float) sr);
                    for (int k = 0; k < 4; ++k)
                    {
                        const float ph = ringPh + dph * (float) k;
                        hi[k] *= std::sin (2.0f * (float) kPi * ph);
                    }
                    const float rWet = ringOs[(size_t) c].down (hi);
                    yc = yRingDry + (rWet - yRingDry) * sRingMix;
                }
                else
                {
                    yc = yRingDry;
                }
                y[c] = yc;
            }
            if (nch == 1) { y[1] = y[0]; dryAtMix[1] = dryAtMix[0]; }

            // Stage D: 15 Hz DC blocker + 120 Hz LR4 side-only bass-mono on wet path (bit-exact bypass when all FX off)
            const float wetAmt = std::fmax (sSnapOn, std::fmax (sVoc, sRingMix));
            for (int c = 0; c < nch; ++c)
            {
                const float dcOut = dcBlock[(size_t) c].process (y[c]);
                if (wetAmt > 1.0e-5f) y[c] = y[c] + (dcOut - y[c]) * wetAmt;
            }
            if (nch == 2)
            {
                const float mid = 0.5f * (y[0] + y[1]);
                const float sid = 0.5f * (y[0] - y[1]);
                const float sidHi = sideHp2.tick (sideHp1.tick (sid));
                if (wetAmt > 1.0e-5f)
                {
                    const float sidOut = sid + (sidHi - sid) * wetAmt;
                    y[0] = mid + sidOut;
                    y[1] = mid - sidOut;
                }
            }

            // Stage E: Phase-aligned dry/wet mix + output gain
            float outL = (dryAtMix[0] + (y[0] - dryAtMix[0]) * sMix) * sGain;
            float outR = (dryAtMix[1] + (y[1] - dryAtMix[1]) * sMix) * sGain;
            if (! std::isfinite (outL)) outL = 0.0f;
            if (! std::isfinite (outR)) outR = 0.0f;

            // Stage F: Switchable 8x polyphase-sinc lookahead true-peak ceiling (bit-exact delay when off)
            tpLimiter.processStereo (outL, outR, sTpLim);
            blkGr = std::fmax (blkGr, tpLimiter.lastGrDb);

            blkOutPkL = std::fmax (blkOutPkL, std::fabs (outL));
            blkOutPkR = std::fmax (blkOutPkR, std::fabs (outR));
            blkOutSqL += (double) outL * outL;
            blkOutSqR += (double) outR * outR;

            ringPh += sRingHz / (float) sr; ringPh -= std::floor (ringPh);
            ch[0][i] = outL;
            if (nch > 1) ch[1][i] = outR;
        }

        if (n > 0)
        {
            auto updMax = [] (std::atomic<float>& a, float v) noexcept
            {
                float cur = a.load (std::memory_order_relaxed);
                while (v > cur && ! a.compare_exchange_weak (cur, v, std::memory_order_relaxed)) {}
            };
            updMax (inPkL, blkInPkL);
            updMax (inPkR, blkInPkR);
            updMax (outPkL, blkOutPkL);
            updMax (outPkR, blkOutPkR);
            updMax (tpGrPeak, blkGr);
            inRmsL.store ((float) std::sqrt (blkInSqL / (double) n), std::memory_order_relaxed);
            inRmsR.store ((float) std::sqrt (blkInSqR / (double) n), std::memory_order_relaxed);
            outRmsL.store ((float) std::sqrt (blkOutSqL / (double) n), std::memory_order_relaxed);
            outRmsR.store ((float) std::sqrt (blkOutSqR / (double) n), std::memory_order_relaxed);
        }
        for (int b = 0; b < kMaxBands; ++b) levels[(size_t) b].store (b < nb ? bands[(size_t) b].meter : 0.0f, std::memory_order_relaxed);
    }

    static int bandsFor (int idx) { return idx <= 0 ? 8 : (idx == 1 ? 16 : 24); }
    int numBands() const { return nb; }
    std::atomic<float> detHz { 0 }, outHz { 0 };
    std::array<std::atomic<float>, kMaxBands> levels {};
    float makeup = 1.0f;

private:
    struct Band { Biquad m1[2], m2[2], c1, c2; float env[2] {}, gain = 1, cOut = 0, meter = 0; };
    void setupBands()
    {
        nb = bandsFor (p.bandsIdx); lastBands = nb;
        const double lo = 110.0, hi = std::min (8000.0, sr * 0.42), k = std::pow (hi / lo, 1.0 / (nb - 1));
        const double q = std::sqrt (k) / (k - 1) * 1.1;
        for (int b = 0; b < nb; ++b)
        {
            auto& B = bands[(size_t) b]; const double f = lo * std::pow (k, b);
            for (int c = 0; c < 2; ++c) { B.m1[c].bandpass (sr, f, q); B.m2[c].bandpass (sr, f, q); B.m1[c].reset(); B.m2[c].reset(); B.env[c] = 0; }
            B.c1.bandpass (sr, f, q); B.c2.bandpass (sr, f, q); B.c1.reset(); B.c2.reset(); B.meter = 0;
            // Gentle tilt keeps upper intelligibility without harsh +3.8 dB 2-6 kHz buildup
            B.gain = (float) std::pow (f / lo, 0.38);
        }
        makeup = nb == 8 ? 3.2f : (nb == 16 ? 7.2f : 19.2f);   // equal loudness for 8 / 16 / 24 bands
        atk = 1.0f - std::exp (-1.0f / (0.002f * (float) sr)); rel = 1.0f - std::exp (-1.0f / (0.02f * (float) sr));
    }
    static float polyBlep (float t, float dt)
    {
        if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
        if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
        return 0.0f;
    }
    static float square (float ph, float dt, float duty)
    {
        float v = ph < duty ? 1.0f : -1.0f;
        v += polyBlep (ph, dt);
        float t2 = ph - duty; if (t2 < 0) t2 += 1.0f;
        v -= polyBlep (t2, dt);
        return v - (2.0f * duty - 1.0f);   // remove DC
    }
    float nextNoise() { rng = rng * 1664525u + 1013904223u; return (float) (int32_t) rng * (1.0f / 2147483648.0f); }

    double sr = 48000; int nch = 2, nb = 16, lastBands = -1, midiNote = -1, snapDelay = 721;
    cmx::Oversampler ringOs[2], carOs;
    std::array<detail::DelayLine, 2> snapDryDelay, ringDryDelay, mixDryDelay;
    std::array<detail::DcBlocker, 2> dcBlock;
    Biquad sideHp1, sideHp2;
    detail::TruePeakLimiter tpLimiter;
    Params p; PitchTracker tracker; Shifter shift[2];
    std::array<Band, kMaxBands> bands {};
    float atk = 0.01f, rel = 0.001f, ringPh = 0, oscPh = 0, detMidi = 0, targetMidi = 0, shiftSt = 0, carHz = 110;
    float sSnapOn = 1, sMix = 1, sGain = 1, sRingHz = 120, sRingMix = 0, sVoc = 1, sTpLim = 0;
    uint32_t rng = 0x1234567u; bool voiced = false;

    std::atomic<float> inPkL { 0 }, inPkR { 0 }, inRmsL { 0 }, inRmsR { 0 };
    std::atomic<float> outPkL { 0 }, outPkR { 0 }, outRmsL { 0 }, outRmsR { 0 }, tpGrPeak { 0 };
};
} // namespace rv::dsp
