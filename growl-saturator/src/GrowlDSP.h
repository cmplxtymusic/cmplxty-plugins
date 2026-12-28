// Growl DSP core - plain C++17, no JUCE dependency.
//
// Signal flow (per channel, stereo max):
//   in -> input gain -> Linkwitz-Riley 8 crossover (48 dB/oct) (60..200 Hz)
//     low  band : optional mono sum, level            (stays clean - never saturated)
//     high band : drive (tanh / tube / fold / hard / diode, 1x/2x/4x oversampled, bias)
//                 -> vowel formant bank (3 band-pass formants, morph + shift + focus, tempo-synced LFO on the morph)
//                 -> post filter (LP/HP SVF)
//   low + high -> dry/wet mix -> output gain -> soft safety limiter
//
// The whole plug-in has one fixed latency (kLatency samples) in every oversampling mode, so dry/wet is phase aligned
// and the host can compensate it. All buffers are fixed-size members: process() never allocates.
// Everything is block-size independent: smoothers run per sample, filter coefficients are refreshed every kCtlInterval
// samples on a counter that survives block boundaries.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#if defined(__SSE2__)
#include <xmmintrin.h>
#endif

namespace gw
{
constexpr int    kMaxChannels = 2;
constexpr int    kCtlInterval = 8;                    // coefficient refresh period (samples)
constexpr int    kM1          = 127;                  // 1.2.0: half-band half-length, stage 1 (255 taps, 1x<->2x), stop band from ~25 kHz
constexpr int    kM2          = 11;                   // half-band half-length, stage 2 (23 taps, 2x<->4x)
constexpr int    kM3          = 7;                    // half-band half-length, stage 3 (15 taps, 4x<->8x)
constexpr int    kOs8Extra    = 2;                    // stage-3 delay, filled so 8x latency is an integer (see latency())
constexpr int    kLatency     = kM1 + (kM2 + 1) / 2 + kOs8Extra;  // constant for every oversampling mode
constexpr double kPi          = 3.14159265358979323846;

enum SatType   { SatTanh = 0, SatTube, SatFold, SatHard, SatDiode, NumSatTypes };
enum OsMode    { OsOff = 0, Os2x, Os4x };
enum LfoShape  { LfoSine = 0, LfoTri, LfoSawUp, LfoSawDown, LfoSquare, NumLfoShapes };
// LFO rate choices -> beats (quarter notes) per cycle: 1/1, 1/2, 1/4, 1/8, 1/16, 1/32 note
constexpr double kLfoBeats[6] = { 4.0, 2.0, 1.0, 0.5, 0.25, 0.125 };

struct Params
{
    // input / split
    float inGainDb    = 0.0f;     // -24..+24
    float crossoverHz = 100.0f;   // 60..200
    float subLevelDb  = 0.0f;     // -48..+6 (-48 = off)
    bool  subMono     = true;     // sum the low band to mono
    // drive
    bool  driveOn     = true;
    float drive       = 0.28f;    // 0..1  (0 = bypass, up to +42 dB of pre-gain)
    int   satType     = 0;        // SatType
    float bias        = 0.0f;     // -1..1 asymmetry (DC offset into the shaper, removed afterwards)
    int   oversampling = 2;       // OsMode
    // formant
    bool  formantOn   = true;
    float vowel       = 0.4f;     // 0..1 morph  OO - OH - AH - EH - EE
    float formantShift = 0.0f;    // semitones, -12..+12
    float focus       = 0.5f;     // 0..1 formant sharpness
    float formantAmount = 0.3f;   // 0..1 blend dry high band -> formant output
    int   lfoRate     = 3;        // index into kLfoBeats
    int   lfoShape    = 0;
    float lfoDepth    = 0.0f;     // 0..1 (bipolar swing around the vowel knob; 0 = no modulation)
    // post filter
    bool  postOn      = false;
    int   postType    = 0;        // 0 lowpass, 1 highpass
    float postCutHz   = 9000.0f;  // 20..20000
    float postRes     = 0.707f;   // Q 0.5..10
    // out
    float mix         = 1.0f;     // 0..1
    float outGainDb   = 0.0f;     // -24..+12
    bool  limiter     = true;     // soft safety limiter (transparent below -1 dBFS)
    bool  gainMatch   = false;    // product default is ON via the JUCE parameter; tests leave this off
};

struct Transport
{
    double bpm    = 120.0;
    double ppq    = 0.0;     // quarter-note position of first sample of block (valid if hasPpq)
    bool   hasPpq = false;   // host provides ppq and is playing
};

namespace detail
{
inline float sanitize (float x) noexcept
{
    if (! (std::fabs (x) <= 3.0e38f)) return 0.0f;   // NaN or +/-inf -> silence
    return std::fmax (-32.0f, std::fmin (32.0f, x)); // hard safety rail (~+30 dBFS)
}
inline float flush (float x) noexcept { return std::fabs (x) < 1.0e-20f ? 0.0f : x; }

struct Smooth
{
    float cur = 0.f, target = 0.f, coef = 1.f;
    void set (float v) noexcept { target = v; }
    void snap (float v) noexcept { cur = target = v; }
    float next() noexcept { cur += (target - cur) * coef; return cur; }
};

// ---- TPT state-variable filter (Zavalishin) ----
struct Svf { float ic1 = 0.f, ic2 = 0.f; };
struct SvfCoef { float a1 = 0.f, a2 = 0.f, a3 = 0.f, k = 1.f; };
inline SvfCoef svfCoef (float fc, float q, float sr) noexcept
{
    fc = std::fmax (10.0f, std::fmin (fc, 0.45f * sr));
    const float g = std::tan ((float) kPi * fc / sr);
    SvfCoef c; c.k = 1.0f / q;
    c.a1 = 1.0f / (1.0f + g * (g + c.k)); c.a2 = g * c.a1; c.a3 = g * c.a2;
    return c;
}
inline void svfTick (Svf& s, const SvfCoef& c, float x, float& lp, float& bp, float& hp) noexcept
{
    const float v3 = x - s.ic2;
    const float v1 = c.a1 * s.ic1 + c.a2 * v3;
    const float v2 = s.ic2 + c.a2 * s.ic1 + c.a3 * v3;
    s.ic1 = 2.0f * v1 - s.ic1; s.ic2 = 2.0f * v2 - s.ic2;
    lp = v2; bp = v1; hp = x - c.k * v1 - v2;
}

inline float shapeOne (int t, float x) noexcept;   // defined below
// ---- 1.2.0 first-order antiderivative anti-aliasing (ADAA) waveshapers ----
// y[n] = (F(x[n]) - F(x[n-1])) / (x[n] - x[n-1]), midpoint fallback when the two inputs are almost equal.
// F = antiderivative of the shaper, continuous, F(0) = 0.
inline float logCoshFast (float x) noexcept
{
    // log(cosh(x)) = |x| + log1p(exp(-2|x|)) - ln 2. Above 9 the correction is < 2e-8.
    // Below 9, linear interpolation of a 1/16 table (error ~1e-4, inaudible and alias-neutral).
    static const float* table = [] {
        static float t[146];
        for (int i = 0; i <= 145; ++i)
        {
            const double a = (double) i / 16.0;
            t[i] = (float) (a + std::log1p (std::exp (-2.0 * a)) - 0.6931471805599453);
        }
        return t;
    }();
    const float a = std::fabs (x);
    if (a >= 9.0f) return a - 0.6931471805599453f;
    const float p = a * 16.0f;
    const int i = (int) p;
    const float f = p - (float) i;
    return table[i] + f * (table[i + 1] - table[i]);
}

template <int T> inline float shapeADFast (float x) noexcept
{
    if constexpr (T == SatTanh) return logCoshFast (x);
    else if constexpr (T == SatTube)
    {
        if (x >= 0.0f) return logCoshFast (x);
        return logCoshFast (1.5f * x) * (1.0f / 2.25f);
    }
    else if constexpr (T == SatFold) return -std::cos (x);
    else if constexpr (T == SatHard) { const float a = std::fabs (x); return a <= 1.0f ? 0.5f * x * x : a - 0.5f; }
    else
    {
        if (x >= 0.0f) { const float xc = std::min (x, 60.0f); return xc + std::exp (-xc) - 1.0f; }
        const float xc = std::max (x, -30.0f); return -0.5f * xc + 0.25f * std::exp (2.0f * xc) - 0.25f;
    }
}

template <int T> inline float shapeOneT (float x) noexcept
{
    if constexpr (T == SatTanh) return std::tanh (x);
    else if constexpr (T == SatTube) return x >= 0.0f ? std::tanh (x) : std::tanh (1.5f * x) * (1.0f / 1.5f);
    else if constexpr (T == SatFold) return std::sin (x);
    else if constexpr (T == SatHard) return std::fmax (-1.0f, std::fmin (1.0f, x));
    else return x >= 0.0f ? 1.0f - std::exp (-x) : -0.5f * (1.0f - std::exp (2.0f * x));
}

inline double shapeAD (int t, double x) noexcept
{
    switch (t)
    {
        case SatTanh: return logCoshFast ((float) x);
        case SatTube: return x >= 0.0 ? logCoshFast ((float) x) : logCoshFast ((float) (1.5 * x)) / 2.25;
        case SatFold: return -std::cos (x);
        case SatHard: { const double a = std::fabs (x); return a <= 1.0 ? 0.5 * x * x : a - 0.5; }
        default:
            if (x >= 0.0) { const double xc = std::min (x, 60.0); return xc + std::exp (-xc) - 1.0; }
            { const double xc = std::max (x, -30.0); return -0.5 * xc + 0.25 * std::exp (2.0 * xc) - 0.25; }
    }
}

struct Adaa
{
    // 1.2.0: one input history and one antiderivative history PER shaper type. Each type's ADAA quotient only ever
    // differences its own antiderivative, so crossfading between types cannot blow up when x[n] ~ x[n-1].
    float x1 = 0.0f, F1[NumSatTypes] {};
    bool have = false; int primedFor = -1;
    void reset() noexcept { x1 = 0.0f; for (auto& f : F1) f = 0.0f; have = false; primedFor = -1; }

    template <int T> float oneT (float x, float Fx) const noexcept
    {
        if (! have) return shapeOneT<T> (x);
        const float d = x - x1;
        if (std::fabs (d) < 1.0e-5f) return shapeOneT<T> (0.5f * (x + x1));
        return (Fx - F1[T]) * (1.0f / d);
    }

    template <int TA> float processFixed (float x, int tB, float xf, bool fading) noexcept
    {
        const float FA = shapeADFast<TA> (x);
        float y = oneT<TA> (x, FA);
        if (fading && tB != TA)
        {
            float yB = y;
            switch (tB)
            {
                case SatTanh:  { const float FB = shapeADFast<SatTanh> (x);  yB = oneT<SatTanh> (x, FB);  F1[SatTanh] = FB; break; }
                case SatTube:  { const float FB = shapeADFast<SatTube> (x);  yB = oneT<SatTube> (x, FB);  F1[SatTube] = FB; break; }
                case SatFold:  { const float FB = shapeADFast<SatFold> (x);  yB = oneT<SatFold> (x, FB);  F1[SatFold] = FB; break; }
                case SatHard:  { const float FB = shapeADFast<SatHard> (x);  yB = oneT<SatHard> (x, FB);  F1[SatHard] = FB; break; }
                default:       { const float FB = shapeADFast<SatDiode> (x); yB = oneT<SatDiode> (x, FB); F1[SatDiode] = FB; break; }
            }
            y = y + xf * (yB - y);
            primedFor = -1;
        }
        else
        {
            if (primedFor != TA)
            {
                for (int t = 0; t < NumSatTypes; ++t) if (t != TA) F1[t] = (float) shapeAD (t, x);
                primedFor = TA;
            }
        }
        F1[TA] = FA;
        x1 = x; have = true;
        return y;
    }

    float process (int tA, int tB, float xf, bool fading, float x) noexcept
    {
        tA = std::max (0, std::min (tA, (int) NumSatTypes - 1));
        tB = std::max (0, std::min (tB, (int) NumSatTypes - 1));
        switch (tA)
        {
            case SatTanh:  return processFixed<SatTanh> (x, tB, xf, fading);
            case SatTube:  return processFixed<SatTube> (x, tB, xf, fading);
            case SatFold:  return processFixed<SatFold> (x, tB, xf, fading);
            case SatHard:  return processFixed<SatHard> (x, tB, xf, fading);
            default:       return processFixed<SatDiode> (x, tB, xf, fading);
        }
    }
};

// ---- half-band polyphase oversampling (linear phase) ----
inline double besselI0 (double x) noexcept
{
    double sum = 1.0, term = 1.0; const double q = x * x * 0.25;
    for (int k = 1; k < 60; ++k) { term *= q / ((double) k * k); sum += term; if (term < 1e-18 * sum) break; }
    return sum;
}
// c[i] = h[2i-M], i = 0..M : the non-zero (odd-m) taps of a Kaiser-windowed half band filter whose odd taps sum to 0.5
template <int M> struct HalfBand
{
    float c[M + 1] {};
    HalfBand()
    {
        const double beta = M >= 127 ? 8.0 : 7.9;   // ~80 dB stop band
        double h[M + 1], sum = 0.0;
        for (int i = 0; i <= M; ++i)
        {
            const double m = (double) (2 * i - M);
            const double r = m / (double) (M + 1);
            const double w = besselI0 (beta * std::sqrt (std::fmax (0.0, 1.0 - r * r))) / besselI0 (beta);
            h[i] = std::sin (kPi * m * 0.5) / (kPi * m) * w;
            sum += h[i];
        }
        for (int i = 0; i <= M; ++i) c[i] = (float) (h[i] * 0.5 / sum);
    }
};
template <int M> const HalfBand<M>& halfBand() { static const HalfBand<M> hb; return hb; }

template <int M> struct Up2      // 1 in -> 2 out (even, odd). Delay = M samples at the output rate.
{
    float x[2 * (M + 1)] {};
    int w = 0;
    void reset() noexcept { std::memset (x, 0, sizeof (x)); w = 0; }
    void process (float in, float& even, float& odd) noexcept
    {
        // mirrored circular history: x[w] is newest, x[w+i] is i samples older, no memmove
        w = (w == 0) ? M : w - 1;
        x[w] = in;
        x[w + M + 1] = in;
        const float* h = x + w;
        const float* c = halfBand<M>().c;
        float s = 0.f;
#if defined(__SSE2__)
        {
            __m128 acc = _mm_setzero_ps();
            int i = 0;
            for (; i + 4 <= M + 1; i += 4)
                acc = _mm_add_ps (acc, _mm_mul_ps (_mm_loadu_ps (c + i), _mm_loadu_ps (h + i)));
            alignas(16) float tmp[4];
            _mm_store_ps (tmp, acc);
            s = tmp[0] + tmp[1] + tmp[2] + tmp[3];
            for (; i <= M; ++i) s += c[i] * h[i];
        }
#else
        for (int i = 0; i <= M; ++i) s += c[i] * h[i];
#endif
        even = 2.0f * s;
        odd  = h[(M - 1) / 2];
    }
};
template <int M> struct Down2    // 2 in (even, odd) -> 1 out. Even and odd histories are stored separately so the taps are contiguous.
{
    static constexpr int NE = M + 1;          // even inputs used: i = 0..M
    static constexpr int NO = (M / 2) + 2;    // odd inputs, center is the odd sample (M-1)/2 back
    float ev[2 * NE] {};
    float od[2 * (NO + 2)] {};
    int we = 0, wo = 0;
    void reset() noexcept { std::memset (ev, 0, sizeof (ev)); std::memset (od, 0, sizeof (od)); we = wo = 0; }
    float process (float even, float odd) noexcept
    {
        we = (we == 0) ? NE - 1 : we - 1;
        ev[we] = even; ev[we + NE] = even;
        const float* he = ev + we;
        const float* c = halfBand<M>().c;
        float s = 0.f;
#if defined(__SSE2__)
        {
            __m128 acc = _mm_setzero_ps();
            int i = 0;
            for (; i + 4 <= M + 1; i += 4)
                acc = _mm_add_ps (acc, _mm_mul_ps (_mm_loadu_ps (c + i), _mm_loadu_ps (he + i)));
            alignas(16) float tmp[4];
            _mm_store_ps (tmp, acc);
            s = tmp[0] + tmp[1] + tmp[2] + tmp[3];
            for (; i <= M; ++i) s += c[i] * he[i];
        }
#else
        for (int i = 0; i <= M; ++i) s += c[i] * he[i];
#endif
        // center tap 0.5 multiplies the odd sample that sits M positions back in the interleaved stream,
        // which is the odd input from (M-1)/2 input-pairs earlier. Push odd AFTER reading, matching the old order:
        // old code pushed even, read center, then pushed odd. So the newest odd is the one pushed on the previous call.
        const int back = (M - 1) / 2;
        const int NOd = NO + 2;
        int idx = wo + back;
        if (idx >= NOd) idx -= NOd;
        s += 0.5f * od[idx];
        wo = (wo == 0) ? NOd - 1 : wo - 1;
        od[wo] = odd; od[wo + NOd] = odd;
        return s;
    }
};

// One channel's oversampler. Latency (base-rate samples): off 0, 2x kM1, 4x kM1 + (kM2+1)/2.
struct Oversampler
{
    Up2<kM1> up1; Down2<kM1> dn1; Up2<kM2> up2; Down2<kM2> dn2; Up2<kM3> up3; Down2<kM3> dn3;
    float d2 = 0.f;
    float d8[8] {}; int d8w = 0;   // extra delay at the 8x rate so the 8x path latency is an integer number of base samples
    detail::Adaa seq;             // 1.2.0: one ADAA history along the oversampled stream, in time order
    void reset() noexcept { up1.reset(); dn1.reset(); up2.reset(); dn2.reset(); up3.reset(); dn3.reset(); d2 = 0.f; std::memset (d8, 0, sizeof (d8)); d8w = 0; seq.reset(); }
    // Off: 0. Any oversampled setting runs the nonlinear stage at 8x.
    static int latency (int mode) noexcept { return mode == OsOff ? 0 : kLatency; }

    float delay8 (float v) noexcept
    {
        // delay by kOs8Delay samples at 8x
        constexpr int D = 2;
        const float out = d8[d8w];
        d8[d8w] = v;
        d8w = (d8w + 1) % D;
        return D == 0 ? v : out;
    }

    float shape8 (float v, int tA, int tB, float xf, bool fading, float biasOff, float bdc) noexcept
    {
        return seq.process (tA, tB, xf, fading, v + biasOff) - bdc;
    }

    float processAdaa (float x, int mode, int tA, int tB, float xf, bool fading, float biasOff = 0.0f) noexcept
    {
        const float bA = shapeOne (tA, biasOff);
        const float bdc = fading ? bA + xf * (shapeOne (tB, biasOff) - bA) : bA;
        if (mode == OsOff) return seq.process (tA, tB, xf, fading, x + biasOff) - bdc;

        float e, o; up1.process (x, e, o);
        float r2[2], t2[2] = { d2, e };
        d2 = o;
        for (int k = 0; k < 2; ++k)
        {
            float a, b; up2.process (t2[k], a, b);
            float r4[2];
            const float t4[2] = { a, b };
            for (int j = 0; j < 2; ++j)
            {
                float p, q; up3.process (t4[j], p, q);
                const float yp = delay8 (shape8 (p, tA, tB, xf, fading, biasOff, bdc));
                const float yq = delay8 (shape8 (q, tA, tB, xf, fading, biasOff, bdc));
                r4[j] = dn3.process (yp, yq);
            }
            r2[k] = dn2.process (r4[0], r4[1]);
        }
        return dn1.process (r2[0], r2[1]);
    }
    template <class F> float process (float x, int mode, F&& shape) noexcept
    {
        if (mode == OsOff) return shape (x);
        float e, o; up1.process (x, e, o);
        float r2[2], t2[2] = { d2, e };
        d2 = o;
        for (int k = 0; k < 2; ++k)
        {
            float a, b; up2.process (t2[k], a, b);
            float r4[2];
            const float t4[2] = { a, b };
            for (int j = 0; j < 2; ++j)
            {
                float p, q; up3.process (t4[j], p, q);
                r4[j] = dn3.process (delay8 (shape (p)), delay8 (shape (q)));
            }
            r2[k] = dn2.process (r4[0], r4[1]);
        }
        return dn1.process (r2[0], r2[1]);
    }
};

struct Ring    // fixed delay line: push() then read (d) = sample pushed d calls ago
{
    float b[512] {}; int w = 0;
    void reset() noexcept { std::memset (b, 0, sizeof (b)); w = 0; }
    void push (float v) noexcept { b[w] = v; w = (w + 1) & 511; }
    float read (int d) const noexcept { return b[(w - 1 - d) & 511]; }
};

// ---- waveshapers (input pre-gained, unity slope at 0, output within about +/-1) ----
inline float shapeOne (int t, float x) noexcept
{
    switch (t)
    {
        case SatTanh:  return std::tanh (x);
        case SatTube:  return x >= 0.0f ? std::tanh (x) : std::tanh (1.5f * x) * (1.0f / 1.5f);          // asymmetric: even harmonics
        case SatFold:  return std::sin (x);                                                               // smooth wavefolder
        case SatHard:  return std::fmax (-1.0f, std::fmin (1.0f, x));
        default:       return x >= 0.0f ? 1.0f - std::exp (-x) : -0.5f * (1.0f - std::exp (2.0f * x));    // diode-like, strongly asymmetric
    }
}


inline float softLimit (float x) noexcept
{
    constexpr float t = 0.891f;   // -1 dBFS knee; exactly transparent below
    const float a = std::fabs (x);
    if (a <= t) return x;
    return std::copysign (t + (1.0f - t) * std::tanh ((a - t) / (1.0f - t)), x);
}

constexpr float kFormantMakeup = 9.0f;

// vowel morph -> three formant centre frequencies / Q.  pos 0..1 : OO - OH - AH - EH - EE
inline void vowelFormants (float pos, float shiftSemi, float focus, float sr, float F[3], float Q[3]) noexcept
{
    static const float tab[5][3] = { { 300, 870, 2240 }, { 450, 800, 2830 }, { 730, 1090, 2440 }, { 530, 1840, 2480 }, { 270, 2290, 3010 } };
    static const float qbase[3] = { 7.0f, 9.0f, 11.0f };
    pos = std::fmax (0.0f, std::fmin (1.0f, pos)) * 4.0f;
    const int i = std::min ((int) pos, 3); const float f = pos - (float) i;
    const float sh = std::exp2 (shiftSemi / 12.0f), qf = std::pow (3.0f, 2.0f * focus - 1.0f);
    for (int b = 0; b < 3; ++b)
    {
        const float fr = std::exp ((1.0f - f) * std::log (tab[i][b]) + f * std::log (tab[i + 1][b])) * sh;
        F[b] = std::fmax (50.0f, std::fmin (fr, 0.45f * sr));
        Q[b] = qbase[b] * qf;
    }
}
constexpr float kFormantWeight[3] = { 1.0f, 0.8f, 0.5f };
} // namespace detail
using detail::Svf; using detail::SvfCoef; using detail::Oversampler; using detail::Ring;

class Engine
{
public:
    void prepare (double sampleRate, int /*maxBlockSize*/, int numChannels)
    {
        sr = sampleRate > 1000.0 ? sampleRate : 44100.0;
        nch = std::max (1, std::min (numChannels, kMaxChannels));
        const float coef = 1.0f - std::exp (-1.0f / (0.02f * (float) sr));    // 20 ms
        for (auto* s : { &sIn, &sXover, &sSub, &sDrive, &sBias, &sVowel, &sShift, &sFocus, &sFAmt, &sDepth, &sPostCut, &sPostRes, &sMix, &sOut })
            s->coef = coef;
        const float swCoef = 1.0f - std::exp (-1.0f / (0.005f * (float) sr)); // 5 ms: section switches and type cross-fades
        for (auto* s : { &sMono, &sDriveOn, &sFormOn, &sPostOn, &sPostHp, &sLim, &sLfoOut })
            s->coef = swCoef;
        sMatch.coef = 1.0f - std::exp (-1.0f / (0.012f * (float) sr));   // 1.2.0: ~12 ms gain-match toggle crossfade
        sLfoOut.coef = 1.0f - std::exp (-1.0f / (0.0015f * (float) sr));      // 1.5 ms LFO de-zipper
        gateCoef = 1.0f - std::exp (-1.0f / (0.003f * (float) sr));
        matchCoef = 1.0f - std::exp (-1.0f / (0.40f * (float) sr));           // ~400 ms K-style window
        matchFast = 1.0f - std::exp (-1.0f / (0.060f * (float) sr));
        typeStep = 1.0f / std::fmax (1.0f, 0.012f * (float) sr);   // 1.2.0: 12 ms shaper crossfade
        dcR = 1.0f - 2.0f * (float) kPi * 12.0f / (float) sr;
        holdLen = std::max (64, (int) (0.004 * sr));
        reset();
        snapSmoothers();
    }

    void reset()
    {
        for (int c = 0; c < kMaxChannels; ++c)
        {
            xo[c] = {}; ch[c] = {};
            ch[c].os.reset(); ch[c].dry.reset(); ch[c].low.reset(); ch[c].hd.reset(); ch[c].pad.reset();
        }
        ctl = 0; freePpq = 0.0; osCur = osReq; gate = 1.0f; gateTarget = 1.0f; hold = 0;
        vowelNow = P.vowel;
        inEnv = wetEnv = 1.0e-16f; makeup = 1.0f; inSqAcc = wetSqAcc = 0;
    }

    void setParams (const Params& p)
    {
        P = p;
        P.satType = std::max (0, std::min (P.satType, (int) NumSatTypes - 1));
        P.oversampling = std::max (0, std::min (P.oversampling, 2));
        P.lfoRate = std::max (0, std::min (P.lfoRate, 5));
        P.lfoShape = std::max (0, std::min (P.lfoShape, (int) NumLfoShapes - 1));
        osReq = P.oversampling;
        if (P.satType != typeTo) { typeFrom = typeTo; typeTo = P.satType; xf = 0.0f; xfading = true; }
        sIn.set (std::pow (10.0f, std::fmax (-24.f, std::fmin (24.f, P.inGainDb)) / 20.0f));
        sXover.set (std::log (std::fmax (60.f, std::fmin (200.f, P.crossoverHz))));
        sSub.set (P.subLevelDb <= -47.9f ? 0.0f : std::pow (10.0f, std::fmin (6.f, P.subLevelDb) / 20.0f));
        sMono.set (P.subMono ? 1.0f : 0.0f);
        sDriveOn.set (P.driveOn ? 1.0f : 0.0f);
        sDrive.set (std::fmax (0.f, std::fmin (1.f, P.drive)));
        sBias.set (std::fmax (-1.f, std::fmin (1.f, P.bias)));
        sFormOn.set (P.formantOn ? 1.0f : 0.0f);
        sVowel.set (std::fmax (0.f, std::fmin (1.f, P.vowel)));
        sShift.set (std::fmax (-12.f, std::fmin (12.f, P.formantShift)));
        sFocus.set (std::fmax (0.f, std::fmin (1.f, P.focus)));
        sFAmt.set (std::fmax (0.f, std::fmin (1.f, P.formantAmount)));
        sDepth.set (std::fmax (0.f, std::fmin (1.f, P.lfoDepth)));
        sPostOn.set (P.postOn ? 1.0f : 0.0f);
        sPostHp.set (P.postType == 1 ? 1.0f : 0.0f);
        sPostCut.set (std::log (std::fmax (20.f, std::fmin (20000.f, P.postCutHz))));
        sPostRes.set (std::fmax (0.5f, std::fmin (10.f, P.postRes)));
        sMix.set (std::fmax (0.f, std::fmin (1.f, P.mix)));
        sOut.set (std::pow (10.0f, std::fmax (-24.f, std::fmin (12.f, P.outGainDb)) / 20.0f));
        sLim.set (P.limiter ? 1.0f : 0.0f);
        sMatch.set (P.gainMatch ? 1.0f : 0.0f);
    }

    void snapSmoothers()
    {
        for (auto* s : { &sIn, &sXover, &sSub, &sMono, &sDriveOn, &sDrive, &sBias, &sFormOn, &sVowel, &sShift, &sFocus, &sFAmt, &sDepth,
                         &sPostOn, &sPostHp, &sPostCut, &sPostRes, &sMix, &sOut, &sLim, &sMatch })
            s->snap (s->target);
        sLfoOut.snap (0.0f);
        typeFrom = typeTo = P.satType; xfading = false; xf = 1.0f;
        osCur = osReq; gate = gateTarget = 1.0f; hold = 0;
        vowelNow = sVowel.cur;
        ctl = 0;
    }

    float currentVowel() const noexcept { return vowelNow; }   // vowel morph incl. LFO (for the UI)
    int   latencySamples() const noexcept { return kLatency; }

    void process (float* const* io, int numChannels, int numSamples, const Transport& tp) noexcept
    {
        using namespace detail;
        const int n = std::min (numChannels, nch);
        const double beatsPerCycle = kLfoBeats[P.lfoRate];
        const double bpm = (tp.bpm > 10.0 && tp.bpm < 1000.0) ? tp.bpm : 120.0;
        const double ppqPerSample = bpm / 60.0 / sr;
        double ppq = tp.hasPpq ? tp.ppq : freePpq;
        const int shapeMode = P.lfoShape;

        for (int i = 0; i < numSamples; ++i)
        {
            // ---- smoothers ----
            const float gIn = sIn.next(), subG = sSub.next(), mono = sMono.next(), driveOnA = sDriveOn.next(), drv = sDrive.next(), bias = sBias.next();
            const float formOn = sFormOn.next(), fAmt = sFAmt.next(), depth = sDepth.next(), vow = sVowel.next();
            const float postOn = sPostOn.next(), postHp = sPostHp.next(), mix = sMix.next(), outG = sOut.next(), lim = sLim.next();
            sXover.next(); sShift.next(); sFocus.next(); sPostCut.next(); sPostRes.next();

            // ---- LFO -> vowel morph ----
            {
                double ph = ppq / beatsPerCycle; ph -= std::floor (ph);
                const float p = (float) ph; float l;
                switch (shapeMode)
                {
                    case LfoSine:    l = std::sin (2.0f * (float) kPi * p); break;
                    case LfoTri:     { float q = p + 0.25f; q -= std::floor (q); l = 1.0f - 4.0f * std::fabs (q - 0.5f); } break;
                    case LfoSawUp:   l = 2.0f * p - 1.0f; break;
                    case LfoSawDown: l = 1.0f - 2.0f * p; break;
                    default:         l = p < 0.5f ? 1.0f : -1.0f; break;
                }
                sLfoOut.set (l);
                vowelNow = std::fmax (0.0f, std::fmin (1.0f, vow + depth * sLfoOut.next()));
                ppq += ppqPerSample;
            }

            // ---- control-rate coefficient refresh ----
            if (ctl == 0)
            {
                ctl = kCtlInterval;
                const float fx = std::exp (sXover.cur);
                xoCoef[0] = svfCoef (fx, 0.54119610f, (float) sr); xoCoef[1] = svfCoef (fx, 1.30656296f, (float) sr);   // 2 x Butterworth-4 = Linkwitz-Riley 8 (48 dB/oct)
                float F[3], Q[3];
                vowelFormants (vowelNow, sShift.cur, sFocus.cur, (float) sr, F, Q);
                for (int b = 0; b < 3; ++b) { fmCoef[b] = svfCoef (F[b], Q[b], (float) sr); fmW[b] = kFormantWeight[b] * fmCoef[b].k * kFormantMakeup; }
                postCoef = svfCoef (std::exp (sPostCut.cur), sPostRes.cur, (float) sr);   // also refreshed every sample below
                for (int c = 0; c < kMaxChannels; ++c)
                {
                    for (auto& s : xo[c].lp) { s.ic1 = flush (s.ic1); s.ic2 = flush (s.ic2); }
                    for (auto& s : xo[c].hp) { s.ic1 = flush (s.ic1); s.ic2 = flush (s.ic2); }
                    ch[c].post.ic1 = flush (ch[c].post.ic1); ch[c].post.ic2 = flush (ch[c].post.ic2);
                    for (auto& s : ch[c].fm) { s.ic1 = flush (s.ic1); s.ic2 = flush (s.ic2); }
                }
            }
            --ctl;
            postCoef = svfCoef (std::exp (sPostCut.cur), sPostRes.cur, (float) sr);   // 1.2.0: per-sample post cutoff, no zipper

            // ---- oversampling-mode switch: mute the high band, swap, un-mute ----
            if (osReq != osCur || hold > 0)
            {
                gateTarget = 0.0f;
                if (osReq != osCur && gate < 0.002f)
                {
                    osCur = osReq; hold = holdLen;
                    for (int c = 0; c < kMaxChannels; ++c) { ch[c].os.reset(); ch[c].hd.reset(); ch[c].pad.reset(); }
                }
                else if (hold > 0 && osReq == osCur && --hold == 0) gateTarget = 1.0f;
            }
            else gateTarget = 1.0f;
            gate += (gateTarget - gate) * gateCoef;

            if (xfading) { xf += typeStep; if (xf >= 1.0f) { xf = 1.0f; xfading = false; typeFrom = typeTo; } }
            const int tA = typeFrom, tB = typeTo; const float xfv = xf; const bool xfa = xfading;

            const float preG   = std::pow (10.0f, 42.0f * drv / 20.0f);
            const float blend  = driveOnA * std::fmin (1.0f, drv * 20.0f);
            const int   Lmode  = Oversampler::latency (osCur);
            const int   padDly = kLatency - Lmode;
            const float biasOff = 0.6f * bias;
            const float gateV  = gate;

            // ---- stage A: split, low band, drive ----
            float lowC[kMaxChannels] {}, hiC[kMaxChannels] {};
            for (int c = 0; c < n; ++c)
            {
                auto& C = ch[c];
                const float x0 = sanitize (io[c][i]);
                C.dry.push (x0);
                const float x = x0 * gIn;
                float lp = x, hp = x, bp, t;
                for (int k = 0; k < 4; ++k) { svfTick (xo[c].lp[k], xoCoef[k & 1], lp, lp, bp, t); }
                for (int k = 0; k < 4; ++k) { svfTick (xo[c].hp[k], xoCoef[k & 1], hp, t, bp, hp); }
                lowC[c] = lp; hiC[c] = hp;
            }
            float lowM = lowC[0];
            if (n == 2) lowM = 0.5f * (lowC[0] + lowC[1]);

            for (int c = 0; c < n; ++c)
            {
                auto& C = ch[c];
                // low band: clean, optionally mono, level; delayed to the common latency
                C.low.push ((lowC[c] + mono * (lowM - lowC[c])) * subG);
                const float lowD = C.low.read (kLatency);

                // high band
                const float hi = hiC[c];
                C.hd.push (hi);
                const float hd = C.hd.read (Lmode);
                const float v = hi * preG;   // 1.2.0: bias is added at the oversampled rate (see processAdaa) so silence in stays exact zero
                const float y = C.os.processAdaa (v, osCur, tA, tB, xfv, xfa, biasOff);
                const float dcy = y - C.dcX + dcR * C.dcY; C.dcX = y; C.dcY = dcy;       // remove the DC the bias / asymmetric shapers create
                const float nl = hd + blend * (dcy - hd);
                C.pad.push (nl);
                const float hp0 = C.pad.read (padDly);

                // formant bank (3 parallel band-passes)
                float bpSum = 0.0f, l, b, h;
                for (int k = 0; k < 3; ++k) { svfTick (C.fm[k], fmCoef[k], hp0, l, b, h); bpSum += fmW[k] * b; }
                const float fa = formOn * fAmt;
                const float fo = hp0 + fa * (bpSum - hp0);

                // post filter (LP/HP cross-faded)
                float pl, pb, ph2; svfTick (C.post, postCoef, fo, pl, pb, ph2);
                const float pf = pl + postHp * (ph2 - pl);
                const float po = fo + postOn * (pf - fo);

                const float wet = lowD + po * gateV;
                const float dryD = C.dry.read (kLatency);
                inSqAcc += dryD * dryD;
                wetSqAcc += wet * wet;
                tmpDry[c] = dryD;
                tmpWet[c] = wet;
            }
            // Automatic gain match (same idea as FEVER / RIGGED): a ~400 ms mean-square
            // window, then a makeup gain so the wet path sits at the same loudness as the
            // input. On for new instances; old saved sessions load with it off.
            const float nn = (float) std::max (1, n);
            inEnv += matchCoef * (inSqAcc / nn - inEnv);
            wetEnv += matchCoef * (wetSqAcc / nn - wetEnv);
            if (inEnv < 1.0e-16f) inEnv = 1.0e-16f;
            if (wetEnv < 1.0e-16f) wetEnv = 1.0e-16f;
            const float matchA = sMatch.next();
            const float matched = std::fmax (0.01f, std::fmin (100.0f, std::sqrt (inEnv / wetEnv)));
            const float want = 1.0f + matchA * (matched - 1.0f);   // 1.2.0: crossfade gain match instead of a 0.5 threshold
            const float gap = std::fabs (20.0f * std::log10 (std::fmax (want, 1.0e-6f))
                                       - 20.0f * std::log10 (std::fmax (makeup, 1.0e-6f)));
            const float ms = gap > 0.8f ? matchFast : matchCoef;
            makeup += ms * (want - makeup);
            makeup += (1.0f - matchA) * (1.0f - makeup) * matchFast;   // release to 1 when Match is off
            inSqAcc = wetSqAcc = 0;
            for (int c = 0; c < n; ++c)
            {
                float o = (tmpDry[c] * (1.0f - mix) + tmpWet[c] * makeup * mix) * outG;
                o = o + lim * (softLimit (o) - o);
                io[c][i] = sanitize (o);
            }
        }
        if (! tp.hasPpq) freePpq = ppq;
    }

private:
    struct Xo { Svf lp[4], hp[4]; };
    struct Ch
    {
        Oversampler os; Ring dry, low, hd, pad; Svf fm[3]; Svf post; float dcX = 0.f, dcY = 0.f;
    };

    double sr = 44100.0; int nch = 2;
    Params P;
    detail::Smooth sIn, sXover, sSub, sMono, sDriveOn, sDrive, sBias, sFormOn, sVowel, sShift, sFocus, sFAmt, sDepth,
                   sPostOn, sPostHp, sPostCut, sPostRes, sMix, sOut, sLim, sMatch, sLfoOut;
    detail::SvfCoef xoCoef[2], fmCoef[3], postCoef; float fmW[3] {};
    Xo xo[kMaxChannels]; Ch ch[kMaxChannels];
    int ctl = 0; double freePpq = 0.0; float vowelNow = 0.4f;
    int osCur = 0, osReq = 0, hold = 0, holdLen = 192; float gate = 1.0f, gateTarget = 1.0f, gateCoef = 0.01f;
    int typeFrom = 0, typeTo = 0; float xf = 1.0f, typeStep = 0.01f; bool xfading = false;
    float dcR = 0.999f;
    float inEnv = 1.0e-16f, wetEnv = 1.0e-16f, makeup = 1.0f, matchCoef = 0.001f, matchFast = 0.01f;
    float inSqAcc = 0, wetSqAcc = 0, tmpDry[kMaxChannels] {}, tmpWet[kMaxChannels] {};
};
} // namespace gw
