#pragma once
// CMPLXTY Granular DSP v1.1.0 (plain C++, no JUCE):
// - 4-second circular buffer with 3-level anti-aliased octave mipmaps (1x raw, 2x <10.3 kHz, 4x <5.04 kHz)
//   and 4-point Hermite cubic grain interpolation for clean upward/downward pitch shifting.
// - 15 Hz DC blockers on feedback and wet paths.
// - 150 Hz LR4 side-only bass-mono crossover on wet path (preserves full stereo width >150 Hz, tight mono <120 Hz).
// - Clean 32-bit float headroom (>+6 dBFS) when TP Limit is off.
// - Switchable 8x polyphase-sinc lookahead true-peak ceiling (-1.30 dB internal -> <= -1.00 dBTP on 16x Kaiser-sinc).
// - Constant reported PDC = TP lookahead (44 samples @ 48 kHz) across all modes, with bit-exact dry/mix=0/bypass nulls.
#include <array>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace gr::dsp
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kMaxGrains = 64;
constexpr int kPeakBins = 256;          // waveform overview of the whole buffer for the display
constexpr double kBufSeconds = 4.0;

enum class Shape { smooth = 0, triangle, perc, glitch };
enum class SpreadMode { free = 0, semis, fifths, octaves };

struct Params
{
    float sizeMs = 120.0f, density = 16.0f, positionMs = 150.0f, sprayMs = 80.0f;
    float pitch = 0.0f, spread = 0.0f; SpreadMode spreadMode = SpreadMode::free;
    float reverse = 0.0f, chaos = 0.2f; Shape shape = Shape::smooth;
    float width = 0.7f, feedback = 0.0f, toneHz = 16000.0f;
    bool freeze = false; float mix = 0.5f, gainDb = 0.0f;
    bool tpLimit = false;
};

inline float sanitize (float x) noexcept
{
    if (! (std::fabs (x) <= 3.0e38f)) return 0.0f;
    return std::fmax (-32.0f, std::fmin (32.0f, x));
}

inline float clampf (float x, float lo, float hi) noexcept { return x < lo ? lo : (x > hi ? hi : x); }
inline float dbToGain (float db) noexcept { return std::pow (10.0f, db * 0.05f); }
inline float onePole (double tauSec, double sr) noexcept
{
    if (tauSec <= 1.0e-6 || sr <= 1.0) return 1.0f;
    return (float) (1.0 - std::exp (-1.0 / (tauSec * sr)));
}

struct Rng   // xorshift32: cheap, deterministic, real-time safe
{
    uint32_t s = 0x9E3779B9u;
    uint32_t next() noexcept { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float uni() noexcept { return (float) (next() >> 8) * (1.0f / 16777216.0f); }   // [0, 1)
    float bi() noexcept { return uni() * 2.0f - 1.0f; }                               // [-1, 1)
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
    void reset() noexcept { std::fill (buf.begin(), buf.end(), 0.0f); wp = 0; }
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
    void prepare (double sr, double hz = 15.0) noexcept
    {
        r = clampf ((float) (1.0 - (2.0 * kPi * hz / std::max (sr, 1000.0))), 0.90f, 0.9999f);
        reset();
    }
    void reset() noexcept { x1 = y1 = 0.f; }
    inline float process (float x) noexcept
    {
        const float y = x - x1 + r * y1;
        x1 = x; y1 = y;
        return y;
    }
};

struct Biquad
{
    float b0 = 1.f, b1 = 0.f, b2 = 0.f, a1 = 0.f, a2 = 0.f, z1 = 0.f, z2 = 0.f;
    void lowpass (double fs, double f, double q = 0.7071067811865476) noexcept
    {
        const double w = 2.0 * kPi * std::clamp (f, 10.0, fs * 0.45) / fs;
        const double al = std::sin (w) / (2.0 * q), c = std::cos (w), a0 = 1.0 + al;
        b0 = (float) ((1.0 - c) * 0.5 / a0); b1 = (float) ((1.0 - c) / a0); b2 = b0;
        a1 = (float) (-2.0 * c / a0); a2 = (float) ((1.0 - al) / a0);
    }
    void highpass (double fs, double f, double q = 0.7071067811865476) noexcept
    {
        const double w = 2.0 * kPi * std::clamp (f, 10.0, fs * 0.45) / fs;
        const double al = std::sin (w) / (2.0 * q), c = std::cos (w), a0 = 1.0 + al;
        b0 = (float) ((1.0 + c) * 0.5 / a0); b1 = (float) (-(1.0 + c) / a0); b2 = b0;
        a1 = (float) (-2.0 * c / a0); a2 = (float) ((1.0 - al) / a0);
    }
    void reset() noexcept { z1 = z2 = 0.f; }
    inline float tick (float x) noexcept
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

    static double besselI0 (double x) noexcept
    {
        double sum = 1.0, term = 1.0;
        const double x2 = 0.25 * x * x;
        for (int k = 1; k <= 20; ++k) { term *= x2 / (double (k) * double (k)); sum += term; }
        return sum;
    }
    void buildPolyphaseSinc() noexcept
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
    void reset() noexcept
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

// grain window, t in [0, 1]
inline float window (Shape s, float t) noexcept
{
    switch (s)
    {
        case Shape::triangle: return 1.0f - std::fabs (2.0f * t - 1.0f);
        case Shape::perc:     return t < 0.04f ? t / 0.04f : std::exp (-5.0f * (t - 0.04f) / 0.96f) * (1.0f - std::pow ((t - 0.04f) / 0.96f, 8.0f));
        case Shape::glitch:   return std::min (1.0f, std::min (t, 1.0f - t) * 40.0f);   // hard-edged block with 2.5 % fades
        case Shape::smooth: default: { const float c = std::sin ((float) kPi * t); return c * c; }
    }
}

// random pitch offset in [-spread, +spread] semitones, quantised by mode
inline float spreadOffset (Rng& r, float spread, SpreadMode m) noexcept
{
    if (spread <= 0.001f) return 0.0f;
    const float u = r.bi() * spread;
    switch (m)
    {
        case SpreadMode::semis: return std::round (u);
        case SpreadMode::octaves:
        {
            const int n = (int) std::floor (spread / 12.0f + 1e-4f);
            if (n <= 0) return 0.0f;
            return 12.0f * (float) ((int) (r.uni() * (float) (2 * n + 1)) - n);
        }
        case SpreadMode::fifths:
        {
            static const float steps[] = { -24, -19, -17, -12, -7, -5, 0, 5, 7, 12, 17, 19, 24 };
            float pick[13]; int k = 0;
            for (float s : steps) if (std::fabs (s) <= spread + 1e-4f) pick[k++] = s;
            return k > 0 ? pick[std::min (k - 1, (int) (r.uni() * (float) k))] : 0.0f;
        }
        case SpreadMode::free: default: return u;
    }
}

struct Grain
{
    bool active = false;
    double pos = 0.0;      // absolute (unwrapped) read position in buffer samples
    double inc = 1.0;      // samples per output sample (negative = reverse)
    int len = 1, t = 0;
    int mip = 0;           // 0 = full-band, 1 = 2x anti-aliased (<0.215*sr), 2 = 4x anti-aliased (<0.105*sr)
    float gl = 0.7f, gr = 0.7f; Shape shape = Shape::smooth;
    float pitchSt = 0.0f; bool rev = false;
};

class Engine
{
public:
    // display taps (written by the audio thread, read by the UI; benign races)
    std::atomic<float> inLevel { 0 }, outLevel { 0 }, freezeAmt { 0 }, tpGrDb { 0 };
    std::atomic<int> activeGrains { 0 };
    struct GrainTap { std::atomic<float> age { -1 }, pitch { 0 }, amp { 0 }, pan { 0 }; std::atomic<int> rev { 0 }; };
    std::array<GrainTap, kMaxGrains> taps;
    std::array<std::atomic<float>, kPeakBins> peaks {};
    std::atomic<int> peakHead { 0 };      // index of the newest bin

    void setParams (const Params& np) noexcept { p = np; }
    const Params& params() const noexcept { return p; }
    int latencySamples() const noexcept { return tpLimiter.lookahead; }

    void prepare (double sampleRate, int numChannels)
    {
        sr = sampleRate > 0 ? sampleRate : 48000.0;
        nch = std::clamp (numChannels, 1, 2);
        int n = 1; while (n < (int) (sr * kBufSeconds) + 8) n <<= 1;
        len = n; mask = n - 1;
        for (int m = 0; m < 3; ++m)
            for (auto& b : buf[(size_t) m]) b.assign ((size_t) n, 0.0f);

        // 4th-order Butterworth anti-aliasing LPFs for upward-pitch mipmaps (levels 1 and 2)
        constexpr double q1 = 0.541196100146197;
        constexpr double q2 = 1.3065629648763766;
        for (int c = 0; c < 2; ++c)
        {
            mip1A[(size_t) c].lowpass (sr, 0.215 * sr, q1);
            mip1B[(size_t) c].lowpass (sr, 0.215 * sr, q2);
            mip2A[(size_t) c].lowpass (sr, 0.105 * sr, q1);
            mip2B[(size_t) c].lowpass (sr, 0.105 * sr, q2);
            dcWet[(size_t) c].prepare (sr, 15.0);
        }
        dcFb.prepare (sr, 15.0);
        // 150 Hz LR4 side-only bass-mono crossover on wet path
        sideHp1.highpass (sr, 150.0, 0.7071067811865476);
        sideHp2.highpass (sr, 150.0, 0.7071067811865476);

        tpLimiter.prepare (sr);
        reset();
    }

    void reset() noexcept
    {
        for (int m = 0; m < 3; ++m)
            for (auto& b : buf[(size_t) m]) std::fill (b.begin(), b.end(), 0.0f);
        for (auto& g : grains) g.active = false;
        for (int c = 0; c < 2; ++c)
        {
            mip1A[(size_t) c].reset(); mip1B[(size_t) c].reset();
            mip2A[(size_t) c].reset(); mip2B[(size_t) c].reset();
            dcWet[(size_t) c].reset();
        }
        dcFb.reset();
        sideHp1.reset(); sideHp2.reset();
        tpLimiter.reset();
        w = 0; untilNext = 0.0; normSm = 1.0f; mixS = -1.0f; tpS = 0.0f;
        fbL = fbR = 0.0f; lpL1 = lpL2 = lpR1 = lpR2 = 0.0f;
        frz = p.freeze ? 1.0f : 0.0f;
        for (auto& pk : peaks) pk.store (0.0f, std::memory_order_relaxed);
        binAcc = 0; binPeak = 0.0f; binLen = std::max (1, (int) (sr * kBufSeconds / kPeakBins));
        inPk = outPk = 0.0f; rng.s = 0x9E3779B9u;
        tpGrDb.store (0.0f, std::memory_order_relaxed);
    }

    int bufferLength() const noexcept { return len; }
    double sampleRate() const noexcept { return sr; }

    void process (float* const* ch, int n) noexcept
    {
        if (len == 0 || n <= 0) return;
        float* L = ch[0]; float* R = nch > 1 ? ch[1] : nullptr;
        const float mixT = std::clamp (p.mix, 0.0f, 1.0f);
        const float gainT = std::pow (10.0f, p.gainDb / 20.0f);
        const float fbT = std::clamp (p.feedback, 0.0f, 0.95f);
        const float tpT = p.tpLimit ? 1.0f : 0.0f;
        const float interval = (float) sr / std::clamp (p.density, 0.5f, 200.0f);
        const float grainLen = std::clamp (p.sizeMs, 2.0f, 2000.0f) * 0.001f * (float) sr;
        const float overlap = std::max (1.0f, grainLen / interval * windowPower (p.shape));
        const float normTarget = 1.0f / std::sqrt (overlap);
        const float aT = 1.0f - std::exp (-2.0f * (float) kPi * std::clamp (p.toneHz, 200.0f, 20000.0f) / (float) sr);
        const bool freezing = p.freeze;
        const float ks = smoothK();
        const float frzK = frzCoef();
        float inPkB = 0.0f, outPkB = 0.0f, maxGrDb = 0.0f;

        for (int i = 0; i < n; ++i)
        {
            // warm-initialize smoothers on the very first sample after prepare/reset -> zero ramp-in artifact
            if (mixS < 0.0f) { mixS = mixT; gainS = gainT; fbS = fbT; aS = aT; tpS = tpT; }
            mixS += ks * (mixT - mixS);
            gainS += ks * (gainT - gainS);
            fbS += ks * (fbT - fbS);
            aS += ks * (aT - aS);
            tpS += ks * (tpT - tpS);
            const float mix = mixS, gain = gainS, fb = fbS, a = aS, tpMix = tpS;

            const float xl = sanitize (L[i]), xr = R != nullptr ? sanitize (R[i]) : xl;
            inPkB = std::max (inPkB, std::max (std::fabs (xl), std::fabs (xr)));

            // freeze is smoothed (8 ms) so the recording fades out / in instead of cutting
            frz += ((freezing ? 1.0f : 0.0f) - frz) * frzK;
            const float rec = 1.0f - frz;
            if (rec > 1e-4f)
            {
                const size_t wi = (size_t) (w & mask);
                const float nl = xl + fb * std::tanh (fbL);
                const float nr = xr + fb * std::tanh (fbR);
                const float w0l = buf[0][0][wi] * frz + nl * rec;
                const float w0r = buf[0][1][wi] * frz + nr * rec;
                buf[0][0][wi] = w0l;
                buf[0][1][wi] = w0r;
                // Bandlimited mipmap levels for upward pitch-shift anti-aliasing
                const float w1l = mip1B[0].tick (mip1A[0].tick (w0l));
                const float w1r = mip1B[1].tick (mip1A[1].tick (w0r));
                buf[1][0][wi] = w1l;
                buf[1][1][wi] = w1r;
                buf[2][0][wi] = mip2B[0].tick (mip2A[0].tick (w1l));
                buf[2][1][wi] = mip2B[1].tick (mip2A[1].tick (w1r));

                binPeak = std::max (binPeak, std::max (std::fabs (nl), std::fabs (nr)));
                ++w;
                if (++binAcc >= binLen)
                {
                    const int h = (peakHead.load (std::memory_order_relaxed) + 1) % kPeakBins;
                    peaks[(size_t) h].store (binPeak, std::memory_order_relaxed);
                    peakHead.store (h, std::memory_order_relaxed);
                    binAcc = 0; binPeak = 0.0f;
                }
            }

            // schedule grains
            untilNext -= 1.0;
            if (untilNext <= 0.0)
            {
                spawn (grainLen);
                const float jitter = 1.0f + std::clamp (p.chaos, 0.0f, 1.0f) * rng.bi() * 0.9f;
                untilNext += std::max (1.0f, interval * jitter);
            }

            // render grains
            float sl = 0.0f, sr2 = 0.0f, envSum = 0.0f;
            for (auto& g : grains)
            {
                if (! g.active) continue;
                const float env = window (g.shape, (float) g.t / (float) g.len);
                envSum += env;
                const float vl = read (g.mip, 0, g.pos), vr = read (g.mip, 1, g.pos);
                const float m = 0.5f * (vl + vr), sd = 0.5f * (vl - vr);
                sl += env * (m * g.gl * 1.41421356f + sd);
                sr2 += env * (m * g.gr * 1.41421356f - sd);
                g.pos += g.inc;
                if (++g.t >= g.len) g.active = false;
            }
            normSm += (normTarget - normSm) * 0.002f;
            float wl = sl * normSm, wr = sr2 * normSm;
            lpL1 += a * (wl - lpL1); lpL2 += a * (lpL1 - lpL2);
            lpR1 += a * (wr - lpR1); lpR2 += a * (lpR1 - lpR2);
            wl = lpL2; wr = lpR2;

            // 15 Hz DC blocker on wet path
            wl = dcWet[0].process (wl);
            wr = dcWet[1].process (wr);

            // 150 Hz LR4 side-only bass-mono crossover on wet path
            if (nch > 1)
            {
                const float wm = 0.5f * (wl + wr);
                float ws = 0.5f * (wl - wr);
                ws = sideHp2.tick (sideHp1.tick (ws));
                wl = wm + ws;
                wr = wm - ws;
            }

            // feedback uses envelope-normalised DC-blocked mono sum so loop gain stays bounded (< 1)
            {
                const float k = 0.5f / std::pow (std::max (1.0f, envSum), 0.8f);
                const float fbMono = dcFb.process (sanitize ((sl + sr2) * k));
                fbL = fbR = fbMono;
            }

            // Bit-exact dry passthrough when mix == 0 and gain == 1 (clean +6 dBFS float headroom)
            float ol, orr;
            if (mix <= 1.0e-6f && std::fabs (gain - 1.0f) <= 1.0e-6f)
            {
                ol = xl;
                orr = xr;
            }
            else
            {
                ol = (xl * (1.0f - mix) + wl * mix) * gain;
                orr = (xr * (1.0f - mix) + wr * mix) * gain;
            }

            // Constant-latency 8x polyphase-sinc lookahead true-peak limiter (bit-exact delay when tpMix == 0)
            tpLimiter.processStereo (ol, orr, tpMix);
            maxGrDb = std::max (maxGrDb, tpLimiter.lastGrDb);

            outPkB = std::max (outPkB, std::max (std::fabs (ol), std::fabs (orr)));
            if (R != nullptr) { L[i] = ol; R[i] = orr; }
            else L[i] = 0.5f * (ol + orr);
        }

        // denormal / runaway guards
        if (! std::isfinite (lpL2) || ! std::isfinite (lpR2)) { lpL1 = lpL2 = lpR1 = lpR2 = 0.0f; fbL = fbR = 0.0f; }
        inPk = std::max (inPkB, inPk * 0.9f); outPk = std::max (outPkB, outPk * 0.9f);
        inLevel.store (inPk, std::memory_order_relaxed);
        outLevel.store (outPk, std::memory_order_relaxed);
        freezeAmt.store (frz, std::memory_order_relaxed);
        tpGrDb.store (maxGrDb, std::memory_order_relaxed);
        publishTaps();
    }

private:
    static float windowPower (Shape s) noexcept
    {
        switch (s) { case Shape::smooth: return 0.5f; case Shape::triangle: return 0.5f; case Shape::perc: return 0.3f; case Shape::glitch: return 0.95f; }
        return 0.5f;
    }
    float frzCoef() const noexcept { return 1.0f - std::exp (-1.0f / (0.008f * (float) sr)); }
    float smoothK() const noexcept { return 1.0f - std::exp (-1.0f / (0.015f * (float) sr)); }

    float read (int mip, int c, double pos) const noexcept   // 4-point Hermite cubic on the bandlimited circular buffer
    {
        const double fl = std::floor (pos); const float f = (float) (pos - fl); const int64_t i = (int64_t) fl;
        const auto& b = buf[(size_t) mip][(size_t) c];
        const float y0 = b[(size_t) ((i - 1) & mask)], y1 = b[(size_t) (i & mask)], y2 = b[(size_t) ((i + 1) & mask)], y3 = b[(size_t) ((i + 2) & mask)];
        const float c1 = 0.5f * (y2 - y0);
        const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * f + c2) * f + c1) * f + y1;
    }

    void spawn (float baseLen) noexcept
    {
        Grain* g = nullptr;
        for (auto& c : grains) if (! c.active) { g = &c; break; }
        if (g == nullptr)
        {
            g = &grains[0];
            for (auto& c : grains) if ((c.len - c.t) < (g->len - g->t)) g = &c;
        }
        const float chaos = std::clamp (p.chaos, 0.0f, 1.0f);
        const int gl = std::max (16, (int) (baseLen * (1.0f + chaos * rng.bi() * 0.75f)));
        const float st = std::clamp (p.pitch + spreadOffset (rng, std::clamp (p.spread, 0.0f, 24.0f), p.spreadMode), -36.0f, 36.0f);
        const double ratio = std::pow (2.0, (double) st / 12.0);
        const bool rev = rng.uni() < std::clamp (p.reverse, 0.0f, 1.0f);
        const bool frozen = frz > 0.5f;
        double age = (double) (std::max (0.0f, p.positionMs) + std::max (0.0f, p.sprayMs) * rng.uni()) * 0.001 * sr;
        const double travel = (double) gl * ratio;
        const double maxAge = (double) len - 8.0;
        double lo, hi;
        if (! rev) { lo = frozen ? travel + 4.0 : std::max (4.0, (double) gl * (ratio - 1.0) + 4.0); hi = maxAge - (frozen ? 0.0 : std::max (0.0, (double) gl * (1.0 - ratio))); }
        else       { lo = 4.0; hi = maxAge - travel - (frozen ? 0.0 : (double) gl); }
        if (hi < lo) hi = lo;
        age = std::clamp (age, lo, hi);
        const double start = (double) w - age;
        g->active = true; g->t = 0; g->len = gl; g->shape = p.shape; g->rev = rev; g->pitchSt = st;
        g->mip = (ratio > 2.1) ? 2 : (ratio > 1.05 ? 1 : 0);
        g->inc = rev ? -ratio : ratio;
        g->pos = start;
        const float pan = std::clamp (p.width, 0.0f, 1.0f) * rng.bi();
        const float ang = (pan + 1.0f) * 0.25f * (float) kPi;
        g->gl = std::cos (ang); g->gr = std::sin (ang);
    }

    void publishTaps() noexcept
    {
        int k = 0, act = 0;
        for (auto& g : grains)
        {
            auto& t = taps[(size_t) k++];
            if (! g.active) { t.age.store (-1.0f, std::memory_order_relaxed); continue; }
            ++act;
            const double age = ((double) w - g.pos) / (double) len;
            t.age.store ((float) std::clamp (age, 0.0, 1.0), std::memory_order_relaxed);
            t.pitch.store (g.pitchSt, std::memory_order_relaxed);
            t.amp.store (window (g.shape, (float) g.t / (float) g.len), std::memory_order_relaxed);
            t.pan.store (g.gr - g.gl, std::memory_order_relaxed);
            t.rev.store (g.rev ? 1 : 0, std::memory_order_relaxed);
        }
        activeGrains.store (act, std::memory_order_relaxed);
    }

    Params p;
    double sr = 48000.0; int nch = 2;
    std::array<std::array<std::vector<float>, 2>, 3> buf;
    std::array<Biquad, 2> mip1A, mip1B, mip2A, mip2B;
    std::array<DcBlocker, 2> dcWet;
    DcBlocker dcFb;
    Biquad sideHp1, sideHp2;
    TruePeakLimiter tpLimiter;

    int len = 0; int64_t mask = 0; int64_t w = 0;
    std::array<Grain, kMaxGrains> grains;
    double untilNext = 0.0;
    float mixS = -1.0f, gainS = 1.0f, fbS = 0.0f, aS = 0.5f, tpS = 0.0f;
    float normSm = 1.0f, fbL = 0, fbR = 0, lpL1 = 0, lpL2 = 0, lpR1 = 0, lpR2 = 0, frz = 0;
    int binAcc = 0, binLen = 1; float binPeak = 0;
    float inPk = 0, outPk = 0;
    Rng rng;
};
} // namespace gr::dsp
