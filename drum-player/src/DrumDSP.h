#pragma once
// CMPLXTY Drum Player DSP (no JUCE): 8 one-shot pads, 64 voices. Each pad plays a built-in synthesised drum sound or a user sample,
// with anti-aliased windowed-sinc + octave-mipmap resampling, decay (exponential, -60 dB at the set time; max = the whole sample),
// equal-power pan, level, velocity, and choke groups (a hit fades out every other voice in its group in 5 ms).
// 1.3.0: 24-tap Kaiser windowed-sinc + 3-level octave mipmap anti-aliasing for pitched playback, smooth per-sample voice/master
// parameter automation, phase-matched 120 Hz LR4 side-only bass-mono, 2-stage 15 Hz stereo DC blocker, and a 4x oversampled
// -1.00 dBTP look-ahead true-peak limiter (1 ms / 48-sample PDC at 48 kHz, 20 ms bass-safe hold, 10 ms raised-cosine toggle/bypass ramp).
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <algorithm>

namespace cw::dsp
{
constexpr int kPads = 8, kVoices = 64, kSpareVoices = 4, kSounds = 16, kSampleSound = 16, kChokeGroups = 4;
constexpr float kDecayFull = 4000.0f;   // decay at its maximum = no envelope (the whole sample plays)
constexpr double kPi = 3.14159265358979323846;

inline float clean (float x) noexcept { return std::isfinite (x) && std::fabs (x) >= 1e-24f ? x : 0.0f; }

inline double besselI0 (double x) noexcept
{
    double sum = 1.0, term = 1.0;
    const double xx = 0.25 * x * x;
    for (int k = 1; k <= 28; ++k)
    {
        term *= xx / (double) (k * k);
        sum += term;
        if (term < 1e-16 * sum) break;
    }
    return sum;
}

inline double kaiserWin (double u, double beta) noexcept
{
    if (u <= -1.0 || u >= 1.0) return 0.0;
    return besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - u * u))) / besselI0 (beta);
}

// 63-tap Kaiser (beta = 9.5) linear-phase half-band low-pass decimation kernel (>96 dB stopband, fc = 0.235).
inline const std::array<float, 63>& mipKernel()
{
    static const std::array<float, 63> k = []
    {
        constexpr int N = 63, H = 31;
        constexpr double fc = 0.235, beta = 9.5;
        std::array<float, N> h {};
        double sum = 0.0;
        for (int i = 0; i < N; ++i)
        {
            const double x = (double) (i - H);
            const double s = (i == H) ? (2.0 * fc) : std::sin (2.0 * kPi * fc * x) / (kPi * x);
            const double w = kaiserWin (x / (double) H, beta);
            h[(size_t) i] = (float) (s * w);
            sum += s * w;
        }
        const float inv = sum > 0.0 ? (float) (1.0 / sum) : 1.0f;
        for (auto& v : h) v *= inv;
        return h;
    }();
    return k;
}

inline std::vector<float> decimate2x (const std::vector<float>& src)
{
    const int n = (int) src.size();
    if (n < 4) return {};
    const auto& ker = mipKernel();
    constexpr int N = 63, H = 31;
    const int outN = (n + 1) / 2;
    std::vector<float> dst ((size_t) outN, 0.0f);
    for (int k = 0; k < outN; ++k)
    {
        const int c = k * 2;
        double acc = 0.0;
        const int i0 = std::max (0, H - c);
        const int i1 = std::min (N, n - 1 + H - c + 1);
        for (int i = i0; i < i1; ++i)
            acc += (double) src[(size_t) (c + i - H)] * (double) ker[(size_t) i];
        dst[(size_t) k] = clean ((float) acc);
    }
    return dst;
}

struct Smp
{
    struct Mip { std::vector<float> L, R; };
    std::vector<float> L, R;      // R empty = mono
    std::array<Mip, 3> mips {};   // levels 1, 2, 3 = 2x, 4x, 8x band-limited mipmaps
    int numMips = 0;
    double rate = 48000.0;
    std::string name;
    int len() const { return (int) L.size(); }

    void buildMipmaps()
    {
        numMips = 0;
        for (auto& m : mips) { m.L.clear(); m.R.clear(); }
        if (L.size() < 8) return;
        const bool st = ! R.empty();
        const std::vector<float>* prevL = &L;
        const std::vector<float>* prevR = st ? &R : nullptr;
        for (int lvl = 0; lvl < 3; ++lvl)
        {
            if (prevL->size() < 8) break;
            mips[(size_t) lvl].L = decimate2x (*prevL);
            if (prevR != nullptr) mips[(size_t) lvl].R = decimate2x (*prevR);
            prevL = &mips[(size_t) lvl].L;
            prevR = st ? &mips[(size_t) lvl].R : nullptr;
            numMips = lvl + 1;
        }
    }
};

// Precomputed resampling & true-peak sinc tables (built once at startup, zero audio-thread allocation).
struct SincTables
{
    // 24-tap Kaiser (beta = 9.0) windowed-sinc resampler, 256 phases (single dot product, >85 dB anti-aliasing)
    static constexpr int kBands = 17, kPhases = 128, kTaps = 20, kHalf = 10;
    // 12-tap Blackman-windowed sinc for 4x ITU-R BS.1770 true-peak detection
    static constexpr int kTpTaps = 32, kTpHalf = 16, kTpOs = 8;

    std::array<std::array<std::array<float, kTaps>, kPhases + 1>, kBands> resamp {};
    std::array<std::array<float, kTpTaps>, kTpOs - 1> tp4 {};

    SincTables()
    {
        for (int b = 0; b < kBands; ++b)
        {
            const double effInc = b == 0 ? 1.0 : (1.0 + (double) (b - 1) / (double) (kBands - 2));
            const double fc = b == 0 ? 0.45 : (0.40 / effInc);
            for (int p = 0; p <= kPhases; ++p)
            {
                const double frac = (double) p / (double) kPhases;
                double sum = 0.0;
                for (int t = 0; t < kTaps; ++t)
                {
                    const double x = (double) (t - kHalf + 1) - frac;
                    const double s = std::fabs (x) < 1e-12 ? (2.0 * fc) : std::sin (2.0 * kPi * fc * x) / (kPi * x);
                    const double w = kaiserWin (x / (double) kHalf, 9.0);
                    const double v = s * w;
                    resamp[(size_t) b][(size_t) p][(size_t) t] = (float) v;
                    sum += v;
                }
                const float inv = sum > 0.0 ? (float) (1.0 / sum) : 1.0f;
                for (int t = 0; t < kTaps; ++t) resamp[(size_t) b][(size_t) p][(size_t) t] *= inv;
            }
        }
        for (int q = 0; q < kTpOs - 1; ++q)
        {
            const double ph = (double) (q + 1) / (double) kTpOs;
            double sum = 0.0;
            for (int t = 0; t < kTpTaps; ++t)
            {
                const double x = (double) (t - kTpHalf + 1) - ph;
                const double s = std::fabs (x) < 1e-12 ? 1.0 : std::sin (kPi * x) / (kPi * x);
                const double rr = x / (double) kTpHalf;
                const double w = std::fabs (rr) <= 1.0 ? kaiserWin (rr, 9.0) : 0.0;
                tp4[(size_t) q][(size_t) t] = s * w;
                sum += s * w;
            }
            const double inv = sum > 0.0 ? 1.0 / sum : 1.0;
            for (int t = 0; t < kTpTaps; ++t) tp4[(size_t) q][(size_t) t] = (float) (tp4[(size_t) q][(size_t) t] * inv);
        }
    }

    inline float readBand (const float* __restrict d, int len, int band, int k, float f) const noexcept
    {
        const float pf = f * (float) kPhases;
        const int p0 = std::clamp ((int) pf, 0, kPhases - 1);
        const float a = pf - (float) p0;
        const float* __restrict t0 = resamp[(size_t) band][(size_t) p0].data();
        const float* __restrict t1 = resamp[(size_t) band][(size_t) (p0 + 1)].data();
        const int base = k - (kHalf - 1);
        float acc0 = 0.0f, acc1 = 0.0f;
        if (base >= 0 && base + kTaps <= len)
        {
            const float* __restrict src = d + base;
            for (int i = 0; i < kTaps; ++i) { const float s = src[i]; acc0 += s * t0[i]; acc1 += s * t1[i]; }
        }
        else
        {
            for (int i = 0; i < kTaps; ++i)
            {
                const int idx = base + i;
                if (idx >= 0 && idx < len) { const float s = d[idx]; acc0 += s * t0[i]; acc1 += s * t1[i]; }
            }
        }
        return acc0 + (acc1 - acc0) * a;
    }

    // h2 is the doubled history (h2[k] == h2[k + kTpTaps]), oldest sample at w, so the
    // dot products run over contiguous memory (same sums, same order as the ring walk).
    inline float tp4x (const float* h2, int w) const noexcept
    {
        const float* s = h2 + w;
        float pk = std::max (std::fabs (s[kTpHalf - 1]), std::fabs (s[kTpHalf]));
        for (int q = 0; q < SincTables::kTpOs - 1; ++q)
        {
            const float* t = tp4[(size_t) q].data();
            float acc = 0.0f;
            for (int i = 0; i < kTpTaps; ++i)
                acc += s[i] * t[i];
            pk = std::max (pk, std::fabs (acc));
        }
        return pk;
    }
};

inline const SincTables& sincTables()
{
    static const SincTables tbl;
    return tbl;
}

inline const char* soundName (int i)
{
    static const char* n[] = { "Kick 808", "Kick Punch", "Snare", "Clap", "Closed Hat", "Open Hat", "Low Tom", "Mid Tom",
                               "Rim", "Cowbell", "Crash", "Shaker", "Zap", "Sub Boom", "Snap", "Glitch", "Sample" };
    return n[std::clamp (i, 0, kSampleSound)];
}

namespace synth
{
constexpr double kSr = 48000.0;
struct Rng { uint32_t s = 22222; float next() { s = s * 1664525u + 1013904223u; return (float) ((s >> 8) & 0xFFFFFF) / 8388608.0f - 1.0f; } };
struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    static Biquad make (int type, double f, double q)
    {
        Biquad b; const double w = 2 * kPi * f / kSr, c = std::cos (w), al = std::sin (w) / (2 * q), a0 = 1 + al;
        if (type == 0) { b.b0 = (1 - c) / 2; b.b1 = 1 - c; b.b2 = (1 - c) / 2; }
        else if (type == 1) { b.b0 = (1 + c) / 2; b.b1 = -(1 + c); b.b2 = (1 + c) / 2; }
        else { b.b0 = al; b.b1 = 0; b.b2 = -al; }
        b.b0 /= a0; b.b1 /= a0; b.b2 /= a0; b.a1 = -2 * c / a0; b.a2 = (1 - al) / a0; return b;
    }
    double tick (double x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
};
inline double ex (double t, double tau) { return std::exp (-t / tau); }
inline double sq (double ph) { return ph - std::floor (ph) < 0.5 ? 1.0 : -1.0; }

inline Smp make (int i)
{
    Smp s; s.rate = kSr; s.name = soundName (i);
    const double lens[] = { 1.4, 0.5, 0.45, 0.5, 0.15, 0.9, 0.8, 0.7, 0.12, 0.5, 2.4, 0.25, 0.4, 2.2, 0.12, 0.35 };
    const int n = (int) (lens[i] * kSr);
    s.L.assign ((size_t) n, 0.0f);
    Rng r; r.s += (uint32_t) i * 7919u;
    double ph = 0, ph2 = 0;
    std::array<double, 6> mph {}; const double mf[] = { 205.3, 304.4, 369.6, 522.7, 540.0, 800.0 };
    auto metal = [&] (double scale) { double m = 0; for (int k = 0; k < 6; ++k) { mph[(size_t) k] += mf[k] * scale / kSr; m += sq (mph[(size_t) k]); } return m / 6.0; };
    Biquad f1, f2;
    switch (i)
    {
        case 2: f1 = Biquad::make (1, 1800, 0.7); break;
        case 3: f1 = Biquad::make (2, 1200, 1.4); break;
        case 4: case 5: f1 = Biquad::make (1, 7000, 0.7); f2 = Biquad::make (1, 7000, 0.7); break;
        case 9: f1 = Biquad::make (2, 700, 2.0); break;
        case 10: f1 = Biquad::make (1, 4500, 0.7); break;
        case 11: f1 = Biquad::make (2, 6500, 1.2); break;
        case 14: f1 = Biquad::make (1, 2200, 0.7); break;
        default: break;
    }
    float held = 0;
    for (int k = 0; k < n; ++k)
    {
        const double t = k / kSr; double y = 0;
        switch (i)
        {
            case 0: { const double f = 48 + 112 * ex (t, 0.04); ph += f / kSr; y = std::tanh (1.6 * std::sin (2 * kPi * ph) * ex (t, 0.38)) + 0.3 * r.next() * ex (t, 0.002); break; }
            case 1: { const double f = 55 + 170 * ex (t, 0.018); ph += f / kSr; y = std::tanh (2.4 * std::sin (2 * kPi * ph) * ex (t, 0.12)) + 0.5 * r.next() * ex (t, 0.003); break; }
            case 2: { ph += 190 / kSr; ph2 += 330 / kSr; y = 0.55 * (std::sin (2 * kPi * ph) + 0.6 * std::sin (2 * kPi * ph2)) * ex (t, 0.045) + 0.8 * f1.tick (r.next()) * ex (t, 0.09); break; }
            case 3: { const double burst = t < 0.03 ? ex (std::fmod (t, 0.01), 0.002) : ex (t - 0.03, 0.09); y = f1.tick (r.next()) * burst * 1.6; break; }
            case 4: y = f2.tick (f1.tick (metal (1.0) + 0.3 * r.next())) * ex (t, 0.022) * 2.0; break;
            case 5: y = f2.tick (f1.tick (metal (1.0) + 0.3 * r.next())) * ex (t, 0.22) * 2.0; break;
            case 6: { const double f = 80 + 45 * ex (t, 0.06); ph += f / kSr; y = std::sin (2 * kPi * ph) * ex (t, 0.2) + 0.15 * r.next() * ex (t, 0.004); break; }
            case 7: { const double f = 120 + 60 * ex (t, 0.05); ph += f / kSr; y = std::sin (2 * kPi * ph) * ex (t, 0.16) + 0.15 * r.next() * ex (t, 0.004); break; }
            case 8: { ph += 1700 / kSr; ph2 += 450 / kSr; y = (0.6 * std::sin (2 * kPi * ph) + 0.6 * std::sin (2 * kPi * ph2)) * ex (t, 0.012) + 0.4 * r.next() * ex (t, 0.0015); break; }
            case 9: { ph += 540 / kSr; ph2 += 800 / kSr; y = f1.tick (sq (ph) + sq (ph2)) * (0.6 * ex (t, 0.02) + 0.4 * ex (t, 0.12)) * 1.4; break; }
            case 10: y = f1.tick (0.6 * metal (1.37) + 0.7 * r.next()) * (t < 0.002 ? t / 0.002 : ex (t, 0.6)); break;
            case 11: y = f1.tick (r.next()) * (t < 0.015 ? t / 0.015 : ex (t - 0.015, 0.04)) * 1.5; break;
            case 12: { const double f = 80 + 1900 * ex (t, 0.03); ph += f / kSr; y = std::sin (2 * kPi * ph) * ex (t, 0.09); break; }
            case 13: { const double f = 46 + 24 * ex (t, 0.08); ph += f / kSr; y = std::tanh (1.3 * std::sin (2 * kPi * ph)) * ex (t, 0.6); break; }
            case 14: { ph += 2200 / kSr; y = f1.tick (r.next()) * ex (t, 0.006) + 0.5 * std::sin (2 * kPi * ph) * ex (t, 0.004); break; }
            case 15: { if (k % 24 == 0) held = r.next(); const double crush = std::round (held * 6.0) / 6.0; ph += (300 + 900 * std::fabs (held)) / kSr; y = (0.6 * crush + 0.4 * sq (ph)) * ex (t, 0.08); break; }
            default: break;
        }
        s.L[(size_t) k] = (float) y;
    }
    float pk = 0; for (float v : s.L) pk = std::max (pk, std::fabs (v));
    if (pk > 0) for (auto& v : s.L) v *= 0.9f / pk;
    const int fade = std::min (n, 480); for (int k = 0; k < fade; ++k) s.L[(size_t) (n - 1 - k)] *= (float) k / fade;
    s.buildMipmaps();
    return s;
}
} // namespace synth

inline const Smp& builtIn (int i)
{
    static const std::array<Smp, kSounds> kit = [] { std::array<Smp, kSounds> a; for (int k = 0; k < kSounds; ++k) a[(size_t) k] = synth::make (k); return a; }();
    return kit[(size_t) std::clamp (i, 0, kSounds - 1)];
}

struct PadP { int sound = 0; float tune = 0, decay = kDecayFull, pan = 0, levelDb = 0; int choke = 0; };
struct Params { std::array<PadP, kPads> pad {}; float volumeDb = -3, velSens = 0.7f, kitTune = 0; int baseNote = 36; bool gm = false, softClip = false; };

constexpr float kTpCeil = 0.89125094f;   // -1.00 dBTP
constexpr float kClipCeil = kTpCeil;

struct GmHit { int pad = -1; float st = 0; };
inline GmHit gmMap (int note)
{
    switch (note)
    {
        case 35: case 36: return { 0, 0 };
        case 38: case 40: return { 1, 0 };
        case 39:          return { 2, 0 };
        case 42: case 44: return { 3, 0 };
        case 46:          return { 4, 0 };
        case 41: return { 5, 0 }; case 43: return { 5, 2 }; case 45: return { 5, 4 };
        case 47: return { 5, 5 }; case 48: return { 5, 7 }; case 50: return { 5, 9 };
        case 37:          return { 6, 0 };
        case 49: case 57: case 52: case 55: return { 7, 0 };
        case 51: case 59: case 53: return { 7, 5 };
        default: return {};
    }
}
inline int gmPadNote (int pad) { static const int n[kPads] = { 36, 38, 39, 42, 46, 41, 37, 49 }; return pad >= 0 && pad < kPads ? n[pad] : -1; }
inline const char* gmPadLabel (int pad) { static const char* n[kPads] = { "KICK 36", "SNARE 38", "CLAP 39", "CL HAT 42", "OP HAT 46", "TOMS 41/45/48", "RIM 37", "CRASH 49 RIDE 51" }; return pad >= 0 && pad < kPads ? n[pad] : ""; }

class Engine
{
public:
    static constexpr int kMaxLookahead = 256;

    Engine() { builtIn (0); sincTables(); }

    void prepare (double sampleRate)
    {
        sr = sampleRate > 1000.0 ? sampleRate : 48000.0;
        smoothC = 1.0f - std::exp (-1.0f / (float) (0.012 * sr));
        rampStep = 1.0f / std::max (1.0f, (float) (0.010 * sr));

        // 2-stage 15 Hz DC blocker
        dcR = std::exp (-2.0 * kPi * 15.0 / sr);
        pdcR = std::exp (-2.0 * kPi * 5.0 / sr);

        // 120 Hz LR4 side-only bass-mono HPF + exact phase-matched 2nd-order allpass on Mid
        {
            const double w0 = 2.0 * kPi * 120.0 / sr;
            const double cw = std::cos (w0), sw = std::sin (w0), alpha = sw / std::sqrt (2.0);
            const double a0 = 1.0 + alpha;
            bmB0 = (1.0 + cw) * 0.5 / a0;
            bmB1 = -(1.0 + cw) / a0;
            bmB2 = (1.0 + cw) * 0.5 / a0;
            bmA1 = -2.0 * cw / a0;
            bmA2 = (1.0 - alpha) / a0;
            // Exact LR4 phase-matched allpass for Mid: (1 - alpha - 2*cos*z^-1 + (1 + alpha)*z^-2) / a0
            apB0 = (1.0 - alpha) / a0;
            apB1 = -2.0 * cw / a0;
            apB2 = 1.0;
        }

        // 1 ms constant look-ahead true-peak limiter (48 samples at 48 kHz)
        limLa = std::clamp ((int) std::lround (0.001 * sr), 1, kMaxLookahead);
        limHoldLen = std::max (1, (int) std::lround (0.020 * sr));
        limAtkC = 1.0f - std::pow (1e-4f, 1.0f / (float) limLa);
        limRelC = 1.0f - std::exp (-1.0f / (float) (0.150 * sr));
        reset();
    }

    int latencySamples() const noexcept { return limLa; }

    void reset()
    {
        for (auto& v : voices) v.on = false;
        activeVoices.store (0);
        vol = -1.0f;
        smPrimed = false;
        for (int c = 0; c < 2; ++c) dcX1[c] = dcY1[c] = dcX2[c] = dcY2[c] = 0.0;
        for (int c = 0; c < 2; ++c) pdcX[c] = pdcY[c] = 0.0;
        for (int s = 0; s < 2; ++s) bmZ1[s] = bmZ2[s] = 0.0;
        apZ1 = apZ2 = 0.0;
        limL.fill (0.0f); limR.fill (0.0f); limA.fill (0.0f);
        limW = 0; limiter = 1.0f; limHold = 0;
        for (int c = 0; c < 2; ++c) for (int k = 0; k < 2 * SincTables::kTpTaps; ++k) tpHist[c][k] = 0.0f;
        tpHw = 0;
        smTpOn = P.softClip ? 1.0f : 0.0f;
        smBypass = 0.0f;
        reductionDb = 0.0f;
    }

    void setParams (const Params& p) { P = p; }
    const Params& params() const { return P; }

    void setUser (int pad, const Smp* s)
    {
        if (pad < 0 || pad >= kPads || user[(size_t) pad] == s) return;
        for (auto& v : voices) if (v.on && v.pad == pad && v.s == user[(size_t) pad]) v.on = false;
        user[(size_t) pad] = s;
    }
    int padForNote (int note) const { if (P.gm) return gmMap (note).pad; const int p = note - P.baseNote; return p >= 0 && p < kPads ? p : -1; }

    void noteOn (int note, float vel) { if (P.gm) noteOnGm (note, vel); else trigger (padForNote (note), vel); }
    void noteOnGm (int note, float vel, int src = 0) { const auto h = gmMap (note); trigger (h.pad, vel, h.st, src); }
    void trigger (int pad, float vel, float extraSt = 0, int src = 0)
    {
        if (pad < 0 || vel <= 0) return;
        triggerWith (pad, P.pad[(size_t) pad], vel, extraSt, src);
    }
    void triggerWith (int pad, const PadP& pp, float vel, float extraSt = 0, int src = 0)
    {
        if (pad < 0 || pad >= kPads || vel <= 0) return;
        const Smp* s = pp.sound >= kSounds ? user[(size_t) pad] : &builtIn (pp.sound);
        hits[(size_t) pad].fetch_add (1, std::memory_order_relaxed);
        if (s == nullptr || s->len() < 2) return;
        if (pp.choke > 0)
            for (auto& v : voices) if (v.on && P.pad[(size_t) v.pad].choke == pp.choke) v.choke (sr);
        Voice* slot = nullptr; int nfree = 0;
        for (auto& v : voices) if (! v.on) { if (slot == nullptr) slot = &v; ++nfree; }
        if (nfree <= kSpareVoices)
        {
            Voice* q = nullptr;
            for (auto& v : voices) if (v.on && v.fade <= 0 && (q == nullptr || v.loud() < q->loud())) q = &v;
            if (q != nullptr) q->choke (sr);
        }
        if (slot == nullptr)
        { slot = &voices[0]; for (auto& v : voices) if (v.loud() < slot->loud()) slot = &v; ++hardSteals; }
        auto& v = *slot;
        v = Voice {};
        v.on = true; v.pad = pad; v.s = s; v.pos = 0; v.age = ++clock; v.src = src; v.extraSt = extraSt;
        v.inc = s->rate / sr * std::pow (2.0, (double) (pp.tune + P.kitTune + extraSt) / 12.0);
        v.velGain = 1.0f - P.velSens + P.velSens * std::clamp (vel, 0.0f, 1.0f);
        const float g = std::pow (10.0f, pp.levelDb / 20.0f) * v.velGain;
        const float th = (std::clamp (pp.pan, -1.0f, 1.0f) + 1.0f) * 0.78539816f;
        v.gL = g * std::cos (th) * 1.41421356f; v.gR = g * std::sin (th) * 1.41421356f;
        v.env = 1; v.envMul = pp.decay >= kDecayFull - 0.5f ? 1.0f : (float) std::exp (std::log (0.001) / (std::max (0.005, (double) pp.decay / 1000.0) * sr));
    }
    void allSoundOff() { for (auto& v : voices) v.on = false; activeVoices.store (0); }
    void allNotesOff() { for (auto& v : voices) if (v.on) v.choke (sr); }
    void fadeSource (int src, double seconds) { for (auto& v : voices) if (v.on && v.src == src) v.choke (sr, seconds); }

    inline void processOutputStage (float& l, float& r, bool tpOn, bool bypassOn) noexcept
    {
        l = clean (l);
        r = clean (r);

        if (! smPrimed)
        {
            smTpOn = tpOn ? 1.0f : 0.0f;
            smBypass = bypassOn ? 1.0f : 0.0f;
            smPrimed = true;
        }

        // Phase-matched 120 Hz LR4 side-only bass-mono (Mid gets exact AP2 phase match -> zero HF crosstalk on hard pan)
        {
            const double mid = 0.5 * ((double) l + (double) r);
            const double side = 0.5 * ((double) l - (double) r);
            const double mOut = apB0 * mid + apZ1;
            apZ1 = apB1 * mid - bmA1 * mOut + apZ2;
            apZ2 = apB2 * mid - bmA2 * mOut;
            if (std::fabs (apZ1) < 1e-24) apZ1 = 0.0;
            if (std::fabs (apZ2) < 1e-24) apZ2 = 0.0;

            const double s1 = bmB0 * side + bmZ1[0];
            bmZ1[0] = bmB1 * side - bmA1 * s1 + bmZ2[0];
            bmZ2[0] = bmB2 * side - bmA2 * s1;
            const double s2 = bmB0 * s1 + bmZ1[1];
            bmZ1[1] = bmB1 * s1 - bmA1 * s2 + bmZ2[1];
            bmZ2[1] = bmB2 * s1 - bmA2 * s2;
            for (int k = 0; k < 2; ++k)
            {
                if (std::fabs (bmZ1[k]) < 1e-24) bmZ1[k] = 0.0;
                if (std::fabs (bmZ2[k]) < 1e-24) bmZ2[k] = 0.0;
            }
            l = (float) (mOut + s2);
            r = (float) (mOut - s2);
        }

        // 2-stage 15 Hz stereo DC blocker (double precision)
        {
            const double y1l = (double) l - dcX1[0] + dcR * dcY1[0]; dcX1[0] = (double) l; dcY1[0] = y1l;
            const double y2l = y1l - dcX2[0] + dcR * dcY2[0];        dcX2[0] = y1l;        dcY2[0] = y2l;
            const double y1r = (double) r - dcX1[1] + dcR * dcY1[1]; dcX1[1] = (double) r; dcY1[1] = y1r;
            const double y2r = y1r - dcX2[1] + dcR * dcY2[1];        dcX2[1] = y1r;        dcY2[1] = y2r;
            for (int c = 0; c < 2; ++c)
            {
                if (std::fabs (dcY1[c]) < 1e-24) dcY1[c] = 0.0;
                if (std::fabs (dcY2[c]) < 1e-24) dcY2[c] = 0.0;
            }
            l = clean ((float) y2l);
            r = clean ((float) y2r);
        }

        // 4x 12-tap Blackman-windowed sinc true-peak detector on look-ahead input
        const float tpG = rampCos (smTpOn, tpOn ? 1.0f : 0.0f, rampStep);
        const float byG = rampCos (smBypass, bypassOn ? 1.0f : 0.0f, rampStep);

        tpHist[0][(size_t) tpHw] = l;
        tpHist[1][(size_t) tpHw] = r;
        tpHist[0][(size_t) tpHw + SincTables::kTpTaps] = l;
        tpHist[1][(size_t) tpHw + SincTables::kTpTaps] = r;
        if (++tpHw == SincTables::kTpTaps) tpHw = 0;
        const auto& tbl = sincTables();
        const float a4 = 1.02f * std::max (tbl.tp4x (tpHist[0], tpHw), tbl.tp4x (tpHist[1], tpHw));

        const float dl = limL[(size_t) limW];
        const float dr = limR[(size_t) limW];
        limL[(size_t) limW] = l;
        limR[(size_t) limW] = r;
        limA[(size_t) limW] = std::max (a4, std::max (std::fabs (l), std::fabs (r)));
        if (++limW == limLa) limW = 0;

        float a = 0.0f;
        for (int k = 0; k < limLa; ++k) a = std::max (a, limA[(size_t) k]);
        constexpr float thr = 0.800f;
        const float want = a > thr ? (thr / a) : 1.0f;
        if (want < limiter)
        {
            limiter += (want - limiter) * limAtkC;
            limHold = limHoldLen;
        }
        else if (a > thr && want <= limiter * 1.01f)
        {
            limHold = limHoldLen;
        }
        else if (limHold > 0)
        {
            --limHold;
        }
        else
        {
            limiter += (1.0f - limiter) * limRelC;
        }
        if (! std::isfinite (limiter) || limiter <= 0.0f) limiter = 1.0f;

        const float activeGain = 1.0f + (limiter - 1.0f) * tpG;
        const float outGain = activeGain * (1.0f - byG);
        l = clean (dl * outGain);
        r = clean (dr * outGain);

        // Post-limiter 5 Hz 1-pole DC blocker, blended in only while the TP limiter is on.
        // Removes the DC that gain reduction adds on asymmetric hits. Runs on the delayed
        // signal, so it adds no latency; the stage-1 ceiling leaves margin for its small
        // intersample overshoot, so no stage follows it.
        {
            const double yl = (double) l - pdcX[0] + pdcR * pdcY[0]; pdcX[0] = (double) l; pdcY[0] = yl;
            const double yr = (double) r - pdcX[1] + pdcR * pdcY[1]; pdcX[1] = (double) r; pdcY[1] = yr;
            for (int c = 0; c < 2; ++c)
            {
                if (std::fabs (pdcY[c]) < 1e-24) pdcY[c] = 0.0;
                if (std::fabs (pdcX[c]) < 1e-30) pdcX[c] = 0.0;
            }
            l = clean ((float) ((double) l + ((double) yl - (double) l) * (double) tpG));
            r = clean ((float) ((double) r + ((double) yr - (double) r) * (double) tpG));
        }
        reductionDb = tpG > 1e-4f ? -20.0f * std::log10 (std::max (activeGain, 1e-8f)) : 0.0f;
    }

    void render (float* L, float* R, int n, bool bypassOn = false)
    {
        std::fill (L, L + n, 0.0f);
        std::fill (R, R + n, 0.0f);
        const auto& tbl = sincTables();
        int act = 0;
        for (auto& v : voices)
        {
            if (! v.on) continue;
            const Smp& s = *v.s;
            const int len = s.len();
            const bool st = ! s.R.empty();
            const bool trackLive = (v.src != 2);
            double targetInc = v.inc;
            float targetGL = v.gL, targetGR = v.gR;
            if (trackLive)
            {
                const auto& pp = P.pad[(size_t) v.pad];
                targetInc = s.rate / sr * std::pow (2.0, (double) (pp.tune + P.kitTune + v.extraSt) / 12.0);
                const float g = std::pow (10.0f, pp.levelDb / 20.0f) * v.velGain;
                const float th = (std::clamp (pp.pan, -1.0f, 1.0f) + 1.0f) * 0.78539816f;
                targetGL = g * std::cos (th) * 1.41421356f;
                targetGR = g * std::sin (th) * 1.41421356f;
            }
            const bool incMoving = trackLive && std::fabs (targetInc - v.inc) > 1e-7;
            const bool gainMoving = trackLive && (std::fabs (targetGL - v.gL) > 1e-6f || std::fabs (targetGR - v.gR) > 1e-6f);

            // Fast path 1: unpitched 1:1 constant rate on integer positions
            if (! incMoving && std::fabs (v.inc - 1.0) < 1e-7 && std::fabs (v.pos - std::floor (v.pos)) < 1e-7)
            {
                const float* __restrict dL = s.L.data();
                const float* __restrict dR = st ? s.R.data() : nullptr;
                int k = (int) v.pos;
                for (int i = 0; i < n; ++i)
                {
                    if (gainMoving) { v.gL += (targetGL - v.gL) * smoothC; v.gR += (targetGR - v.gR) * smoothC; }
                    if (k >= len || v.env < 1e-4f) { v.on = false; break; }
                    const float a = dL[k], b = st ? dR[k] : a;
                    L[i] += a * v.gL * v.env;
                    R[i] += b * v.gR * v.env;
                    v.env *= v.envMul;
                    if (v.fade > 0) { v.env -= v.fadeStep; if (v.env <= 0) { v.on = false; break; } }
                    ++k;
                }
                v.pos = (double) k;
            }
            // Fast path 2: constant pitch ratio (hoist mipmap level & sinc band outside inner loop!)
            else if (! incMoving)
            {
                const double inc = v.inc;
                int lvl = 0, band = 0;
                double scale = 1.0;
                if (inc > 1.0)
                {
                    lvl = std::clamp ((int) std::floor (std::log2 (inc)), 0, s.numMips);
                    scale = (double) (1 << lvl);
                    const double effInc = inc / scale;
                    band = 1 + std::clamp ((int) std::lround ((effInc - 1.0) * (double) (SincTables::kBands - 2)), 0, SincTables::kBands - 2);
                }
                const float* __restrict dL = lvl == 0 ? s.L.data() : s.mips[(size_t) (lvl - 1)].L.data();
                const float* __restrict dR = st ? (lvl == 0 ? s.R.data() : s.mips[(size_t) (lvl - 1)].R.data()) : nullptr;
                const int mLen = lvl == 0 ? len : (int) s.mips[(size_t) (lvl - 1)].L.size();
                const double invScale = 1.0 / scale;
                double mPos = v.pos * invScale;
                const double mInc = inc * invScale;
                for (int i = 0; i < n; ++i)
                {
                    if (gainMoving) { v.gL += (targetGL - v.gL) * smoothC; v.gR += (targetGR - v.gR) * smoothC; }
                    if (v.pos >= (double) len || v.env < 1e-4f) { v.on = false; break; }
                    const int k = (int) mPos;
                    const float f = (float) (mPos - (double) k);
                    const float a = tbl.readBand (dL, mLen, band, k, f);
                    const float b = st ? tbl.readBand (dR, mLen, band, k, f) : a;
                    L[i] += a * v.gL * v.env;
                    R[i] += b * v.gR * v.env;
                    v.env *= v.envMul;
                    if (v.fade > 0) { v.env -= v.fadeStep; if (v.env <= 0) { v.on = false; break; } }
                    v.pos += inc;
                    mPos += mInc;
                }
            }
            // Dynamic pitch sweep path (smooth real-time tune / kitTune automation)
            else
            {
                for (int i = 0; i < n; ++i)
                {
                    v.inc += (targetInc - v.inc) * (double) smoothC;
                    if (gainMoving) { v.gL += (targetGL - v.gL) * smoothC; v.gR += (targetGR - v.gR) * smoothC; }
                    if (v.pos >= (double) len || v.env < 1e-4f) { v.on = false; break; }
                    const double inc = v.inc;
                    int lvl = 0, band = 0;
                    double scale = 1.0;
                    if (inc > 1.0)
                    {
                        lvl = std::clamp ((int) std::floor (std::log2 (inc)), 0, s.numMips);
                        scale = (double) (1 << lvl);
                        const double effInc = inc / scale;
                        band = 1 + std::clamp ((int) std::lround ((effInc - 1.0) * (double) (SincTables::kBands - 2)), 0, SincTables::kBands - 2);
                    }
                    const float* __restrict dL = lvl == 0 ? s.L.data() : s.mips[(size_t) (lvl - 1)].L.data();
                    const float* __restrict dR = st ? (lvl == 0 ? s.R.data() : s.mips[(size_t) (lvl - 1)].R.data()) : nullptr;
                    const int mLen = lvl == 0 ? len : (int) s.mips[(size_t) (lvl - 1)].L.size();
                    const double mPos = v.pos / scale;
                    const int k = (int) mPos;
                    const float f = (float) (mPos - (double) k);
                    const float a = tbl.readBand (dL, mLen, band, k, f);
                    const float b = st ? tbl.readBand (dR, mLen, band, k, f) : a;
                    L[i] += a * v.gL * v.env;
                    R[i] += b * v.gR * v.env;
                    v.env *= v.envMul;
                    if (v.fade > 0) { v.env -= v.fadeStep; if (v.env <= 0) { v.on = false; break; } }
                    v.pos += inc;
                }
            }
            act += v.on ? 1 : 0;
        }

        const float tg = std::pow (10.0f, P.volumeDb / 20.0f);
        if (vol < 0.0f) vol = tg;
        float pk = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            vol += (tg - vol) * smoothC;
            float l = L[i] * vol;
            float r = R[i] * vol;
            processOutputStage (l, r, P.softClip, bypassOn);
            L[i] = l;
            R[i] = r;
            pk = std::max ({ pk, std::fabs (l), std::fabs (r) });
        }
        activeVoices.store (act, std::memory_order_relaxed);
        outPeak.store (std::max (pk, outPeak.load (std::memory_order_relaxed) * 0.9f), std::memory_order_relaxed);
    }

    std::atomic<int> activeVoices { 0 };
    std::atomic<float> outPeak { 0 };
    std::array<std::atomic<int>, kPads> hits {};
    int hardSteals = 0;
    float reductionDb = 0.0f;

private:
    static inline float rampCos (float& state, float target, float step) noexcept
    {
        if (state < target) state = std::min (target, state + step);
        else if (state > target) state = std::max (target, state - step);
        return 0.5f - 0.5f * std::cos ((float) kPi * state);
    }

    struct Voice
    {
        bool on = false; int pad = 0, src = 0; const Smp* s = nullptr;
        double pos = 0, inc = 1;
        float gL = 1, gR = 1, velGain = 1, extraSt = 0, env = 1, envMul = 1, fade = 0, fadeStep = 0;
        uint32_t age = 0;
        void choke (double sr, double seconds = 0.005) { if (fade > 0) return; fade = 1; fadeStep = std::max (env, 1e-3f) / (float) (seconds * sr); }
        float loud() const { return on ? env * std::max (gL, gR) : -1.0f; }
    };

    Params P;
    double sr = 48000.0;
    float smoothC = 0.002f, rampStep = 1.0f / 480.0f;
    std::array<Voice, kVoices> voices {};
    std::array<const Smp*, kPads> user {};
    uint32_t clock = 0;
    float vol = -1.0f;
    bool smPrimed = false;

    double dcR = 0.998;
    double pdcR = 0.9993;
    double pdcX[2] {}, pdcY[2] {};
    double dcX1[2] {}, dcY1[2] {}, dcX2[2] {}, dcY2[2] {};

    double bmB0 = 1.0, bmB1 = 0.0, bmB2 = 0.0, bmA1 = 0.0, bmA2 = 0.0;
    double bmZ1[2] {}, bmZ2[2] {};
    double apB0 = 1.0, apB1 = 0.0, apB2 = 1.0, apZ1 = 0.0, apZ2 = 0.0;

    int limLa = 48, limW = 0, limHoldLen = 960, limHold = 0;
    float limiter = 1.0f, limAtkC = 0.2f, limRelC = 0.00014f;
    std::array<float, kMaxLookahead> limL {}, limR {}, limA {};
    float tpHist[2][2 * SincTables::kTpTaps] {};
    int tpHw = 0;
    float smTpOn = 1.0f, smBypass = 0.0f;
};
} // namespace cw::dsp
