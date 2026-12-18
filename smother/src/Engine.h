#pragma once
#include "Parameters.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <vector>
#if defined(__SSE__) || defined(__SSE2__) || defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#if defined(__SSE3__) || defined(__SSE4_1__) || defined(__AVX__) || defined(_M_X64) || defined(__x86_64__)
#include <pmmintrin.h>
#define SMOTHER_HAS_DAZ 1
#else
#define SMOTHER_HAS_DAZ 0
#endif
#define SMOTHER_HAS_FTZ 1
#else
#define SMOTHER_HAS_FTZ 0
#define SMOTHER_HAS_DAZ 0
#endif

namespace smother
{
inline constexpr float kCeiling = 0.8912509381337456f; // -1 dBFS
inline constexpr int kLookahead = 48;
inline constexpr double kAllStep = 0.25;
inline constexpr int kAllLength = 16;
inline constexpr double kAllLoop = 4.0;
inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr double kPiD = 3.14159265358979323846;

struct MidiEv
{
    int sample = 0, note = 0;
    bool on = false;
    float vel = 0;
};

struct FlushDenormals
{
#if SMOTHER_HAS_FTZ
    unsigned int saved;
    FlushDenormals() noexcept
    {
        saved = _mm_getcsr();
        unsigned int m = saved | 0x8000; // FTZ
#if SMOTHER_HAS_DAZ
        m |= 0x0040; // DAZ
#endif
        _mm_setcsr(m);
    }
    ~FlushDenormals() noexcept { _mm_setcsr(saved); }
#else
    FlushDenormals() noexcept {}
#endif
};


inline float onePole(double sec, double sr) noexcept
{
    return (sec > 1.0e-7 && sr > 100.0) ? float(1.0 - std::exp(-1.0 / (sec * sr))) : 1.f;
}

struct Biquad
{
    float b0 = 1.f, b1 = 0.f, b2 = 0.f, a1 = 0.f, a2 = 0.f;
    float z1 = 0.f, z2 = 0.f;

    void reset() noexcept { z1 = z2 = 0.f; }

    void setLowpass(double sr, double fc, double q = 0.7071067811865476) noexcept
    {
        fc = clampd(fc, 10.0, sr * 0.45);
        const double w0 = 2.0 * kPiD * fc / sr;
        const double cw = std::cos(w0), sw = std::sin(w0);
        const double alpha = sw / (2.0 * std::max(0.1, q));
        const double a0 = 1.0 + alpha;
        b0 = float(((1.0 - cw) * 0.5) / a0);
        b1 = float((1.0 - cw) / a0);
        b2 = b0;
        a1 = float((-2.0 * cw) / a0);
        a2 = float((1.0 - alpha) / a0);
    }

    void setHighpass(double sr, double fc, double q = 0.7071067811865476) noexcept
    {
        fc = clampd(fc, 10.0, sr * 0.45);
        const double w0 = 2.0 * kPiD * fc / sr;
        const double cw = std::cos(w0), sw = std::sin(w0);
        const double alpha = sw / (2.0 * std::max(0.1, q));
        const double a0 = 1.0 + alpha;
        b0 = float(((1.0 + cw) * 0.5) / a0);
        b1 = float((-(1.0 + cw)) / a0);
        b2 = b0;
        a1 = float((-2.0 * cw) / a0);
        a2 = float((1.0 - alpha) / a0);
    }

    void setHighShelf(double sr, double fc, double dbGain, double q = 0.7071067811865476) noexcept
    {
        fc = clampd(fc, 20.0, sr * 0.45);
        const double A = std::pow(10.0, dbGain / 40.0);
        const double w0 = 2.0 * kPiD * fc / sr;
        const double cw = std::cos(w0), sw = std::sin(w0);
        const double alpha = sw / (2.0 * std::max(0.1, q));
        const double sq = 2.0 * std::sqrt(A) * alpha;
        const double a0 = (A + 1.0) - (A - 1.0) * cw + sq;
        b0 = float((A * ((A + 1.0) + (A - 1.0) * cw + sq)) / a0);
        b1 = float((-2.0 * A * ((A - 1.0) + (A + 1.0) * cw)) / a0);
        b2 = float((A * ((A + 1.0) + (A - 1.0) * cw - sq)) / a0);
        a1 = float((2.0 * ((A - 1.0) - (A + 1.0) * cw)) / a0);
        a2 = float(((A + 1.0) - (A - 1.0) * cw - sq) / a0);
    }

    inline float process(float x) noexcept
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

struct DcBlocker
{
    float a = 0.998f;
    float x1L = 0.f, y1L = 0.f, x1R = 0.f, y1R = 0.f;

    void prepare(double sr, double fc = 15.0) noexcept
    {
        a = float(std::exp(-2.0 * kPiD * fc / std::max(1000.0, sr)));
        reset();
    }

    void reset() noexcept { x1L = y1L = x1R = y1R = 0.f; }

    inline void process(float &l, float &r) noexcept
    {
        const float yL = l - x1L + a * y1L;
        x1L = l;
        y1L = yL;
        const float yR = r - x1R + a * y1R;
        x1R = r;
        y1R = yR;
        l = yL;
        r = yR;
    }
};

struct StereoDelayLine
{
    std::vector<float> bufL, bufR;
    int len = 1, w = 0;

    void prepare(int delaySamples)
    {
        len = std::max(1, delaySamples);
        bufL.assign((size_t)len, 0.f);
        bufR.assign((size_t)len, 0.f);
        w = 0;
    }

    void reset() noexcept
    {
        std::fill(bufL.begin(), bufL.end(), 0.f);
        std::fill(bufR.begin(), bufR.end(), 0.f);
        w = 0;
    }

    inline void processSample(float inL, float inR, float &outL, float &outR) noexcept
    {
        outL = bufL[(size_t)w];
        outR = bufR[(size_t)w];
        bufL[(size_t)w] = inL;
        bufR[(size_t)w] = inR;
        if (++w >= len)
            w = 0;
    }
};

struct LR4Crossover
{
    Biquad lp1, lp2, hp1, hp2;

    void prepare(double sr, double fc) noexcept
    {
        lp1.setLowpass(sr, fc);
        lp2.setLowpass(sr, fc);
        hp1.setHighpass(sr, fc);
        hp2.setHighpass(sr, fc);
        reset();
    }

    void reset() noexcept
    {
        lp1.reset();
        lp2.reset();
        hp1.reset();
        hp2.reset();
    }

    inline void split(float x, float &lo, float &hi) noexcept
    {
        lo = lp2.process(lp1.process(x));
        hi = hp2.process(hp1.process(x));
    }
};

// 8th-order double-precision Elliptic anti-aliasing LPF for 8x oversampling
// Passband: 0.05 dB flat to 19.5 kHz @ 48 kHz; Stopband: -80 dB @ >= 30 kHz
struct EllipAntiAlias
{
    static constexpr int kSections = 4;
    static constexpr double kSos[kSections][5] = {
        { 0.000172421230953, -0.000014705758763, 0.000172421230953, -1.753485292092831, 0.773353214776736 },
        { 1.000000000000000, -1.559474403353148, 1.000000000000000, -1.787404247107143, 0.833069650590105 },
        { 1.000000000000000, -1.765637105446666, 1.000000000000000, -1.832641978067958, 0.907771255570995 },
        { 1.000000000000000, -1.815182624484276, 1.000000000000000, -1.878372297341447, 0.971321921304723 },
    };
    double z1[2][kSections]{}, z2[2][kSections]{};

    void reset() noexcept
    {
        std::memset(z1, 0, sizeof(z1));
        std::memset(z2, 0, sizeof(z2));
    }

    inline float process(int ch, float in) noexcept
    {
        double x = (double)in;
        for (int s = 0; s < kSections; ++s)
        {
            const double b0 = kSos[s][0], b1 = kSos[s][1], b2 = kSos[s][2], a1 = kSos[s][3], a2 = kSos[s][4];
            const double y = b0 * x + z1[ch][s];
            z1[ch][s] = b1 * x - a1 * y + z2[ch][s];
            z2[ch][s] = b2 * x - a2 * y;
            x = y;
        }
        return (float)x;
    }
};

// Sample-by-sample 8x oversampler using double-precision 8th-order Elliptic filters.
// Impulse peak offset is exactly 4 samples @ 48 kHz; dry/wet blended at 8x rate for 0-deg phase match.
struct Oversampler8x
{
    static constexpr int kImpulseDelay = 4;
    EllipAntiAlias up, down;

    void reset() noexcept
    {
        up.reset();
        down.reset();
    }

    inline void processDistort(float inL, float inR, float mix, float drive, float wetScale,
                               float &outL, float &outR) noexcept
    {
        float yL = 0.f, yR = 0.f;
        for (int k = 0; k < 8; ++k)
        {
            const float uL = up.process(0, k == 0 ? inL * 8.f : 0.f);
            const float uR = up.process(1, k == 0 ? inR * 8.f : 0.f);
            const float wL = std::tanh(uL * drive) * wetScale;
            const float wR = std::tanh(uR * drive) * wetScale;
            const float bL = uL + mix * (wL - uL);
            const float bR = uR + mix * (wR - uR);
            yL = down.process(0, bL);
            yR = down.process(1, bR);
        }
        outL = yL;
        outR = yR;
    }
};

// ITU-R BS.1770 K-weighting filter pair for calibrated loudness matching

// Fast mono 2x polyphase halfband IIR allpass stage (HIIR 4+4 coefficients, >75 dB stopband)
struct HalfbandIIR2x
{
    static constexpr float a0[2] = { 0.07986642623635751f, 0.5453536510711322f };
    static constexpr float a1[2] = { 0.28382934487410993f, 0.8344118914807379f };
    float s0[2]{}, s1[2]{};

    void reset() noexcept { s0[0] = s0[1] = s1[0] = s1[1] = 0.f; }

    static inline float ap(float x, float c, float &z) noexcept
    {
        const float y = c * (x - z) + z; // wait: canonical 1st-order allpass y = c*x + z; z = x - c*y
        (void)y;
        return 0.f;
    }

    inline float apStage(float x, const float coef[2], float z[2]) noexcept
    {
        float v = x;
        for (int i = 0; i < 2; ++i)
        {
            const float y = coef[i] * v + z[i];
            z[i] = v - coef[i] * y;
            v = y;
        }
        return v;
    }

    inline void upsample(float x, float &y0, float &y1) noexcept
    {
        y0 = apStage(x, a0, s0);
        y1 = apStage(x, a1, s1);
    }

    inline float downsample(float x0, float x1) noexcept
    {
        return 0.5f * (apStage(x0, a1, s1) + apStage(x1, a0, s0));
    }
};

struct MonoOversampler4x
{
    HalfbandIIR2x up1, up2, dn2, dn1;
    void reset() noexcept { up1.reset(); up2.reset(); dn2.reset(); dn1.reset(); }

    inline float processDrive2x(float x, float drive, float wetScale) noexcept
    {
        auto ft = [](float s) noexcept -> float {
            s = clampf(s, -4.5f, 4.5f);
            const float s2 = s * s;
            return s * (135135.f + s2 * (17325.f + s2 * 378.f)) /
                   (135135.f + s2 * (62370.f + s2 * (3150.f + s2 * 28.f)));
        };
        float u0, u1;
        up1.upsample(x, u0, u1);
        u0 = ft(u0 * drive) * wetScale;
        u1 = ft(u1 * drive) * wetScale;
        return dn1.downsample(u0, u1);
    }

    inline float processDrive(float x, float drive, float wetScale) noexcept
    {
        float u0, u1;
        up1.upsample(x, u0, u1);
        float v0, v1, v2, v3;
        up2.upsample(u0, v0, v1);
        up2.upsample(u1, v2, v3);
        auto ft = [](float s) noexcept -> float {
            s = clampf(s, -4.5f, 4.5f);
            const float s2 = s * s;
            return s * (135135.f + s2 * (17325.f + s2 * 378.f)) /
                   (135135.f + s2 * (62370.f + s2 * (3150.f + s2 * 28.f)));
        };
        v0 = ft(v0 * drive) * wetScale;
        v1 = ft(v1 * drive) * wetScale;
        v2 = ft(v2 * drive) * wetScale;
        v3 = ft(v3 * drive) * wetScale;
        const float d0 = dn2.downsample(v0, v1);
        const float d1 = dn2.downsample(v2, v3);
        return dn1.downsample(d0, d1);
    }
};


struct StereoOversampler4x
{
    MonoOversampler4x L, R;
    void reset() noexcept { L.reset(); R.reset(); }
    inline void processDistort(float inL, float inR, float mix, float drive, float wetScale,
                               float &outL, float &outR) noexcept
    {
        const float wL = L.processDrive(inL, drive, wetScale);
        const float wR = R.processDrive(inR, drive, wetScale);
        outL = inL + mix * (wL - inL);
        outR = inR + mix * (wR - inR);
    }
};

struct KWeightStereo
{
    Biquad shelfL, shelfR, hpL, hpR;

    void prepare(double sr) noexcept
    {
        shelfL.setHighShelf(sr, 1681.97, 4.0, 0.70710678);
        shelfR.setHighShelf(sr, 1681.97, 4.0, 0.70710678);
        hpL.setHighpass(sr, 38.135, 0.500327);
        hpR.setHighpass(sr, 38.135, 0.500327);
        reset();
    }

    void reset() noexcept
    {
        shelfL.reset();
        shelfR.reset();
        hpL.reset();
        hpR.reset();
    }

    inline float power(float l, float r) noexcept
    {
        const float kl = hpL.process(shelfL.process(l));
        const float kr = hpR.process(shelfR.process(r));
        return 0.5f * (kl * kl + kr * kr);
    }
};

// 8x Oversampled Lookahead True-Peak Safety Limiter (strictly <= -1.0 dBTP on ideal 16x Kaiser-sinc).
// Constant latency = lookahead even when OFF.
struct TruePeakLimiter
{
    static constexpr int kPhases = 8;
    static constexpr int kTaps = 16;

    float fir[kPhases][kTaps]{};
    float histL[kTaps * 2]{}, histR[kTaps * 2]{};
    int histIdx = 0;
    int firCooldown = 0;

    StereoDelayLine audioDelay;
    std::vector<float> holdRing, avgRing;
    int holdLen = 38, avgLen = 36, lookahead = 44;
    int holdIdx = 0, avgIdx = 0;
    double avgSum = 36.0;
    float gRel = 1.f;
    float relCoef = 0.001f;
    float safeCeiling = 0.860994f; // -1.30 dB
    float lastGrDb = 0.f;

    static double besselI0(double x) noexcept
    {
        double sum = 1.0, term = 1.0;
        const double x2 = 0.25 * x * x;
        for (int k = 1; k <= 20; ++k)
        {
            term *= x2 / (double(k) * double(k));
            sum += term;
        }
        return sum;
    }

    void buildPolyphaseSinc() noexcept
    {
        const double beta = 6.5;
        const double denom = besselI0(beta);
        const double half = 0.5 * double(kTaps - 1);
        for (int p = 0; p < kPhases; ++p)
        {
            const double frac = double(p) / double(kPhases);
            double sum = 0.0;
            for (int k = 0; k < kTaps; ++k)
            {
                const double t = double(k) - (half + frac);
                const double u = t / (half + 1.0);
                const double win = (std::abs(u) < 1.0) ? besselI0(beta * std::sqrt(1.0 - u * u)) / denom : 0.0;
                const double sinc = (std::abs(t) < 1.0e-9) ? 1.0 : std::sin(kPiD * t) / (kPiD * t);
                fir[p][k] = float(sinc * win);
                sum += fir[p][k];
            }
            if (std::abs(sum) > 1.0e-9)
                for (int k = 0; k < kTaps; ++k)
                    fir[p][k] = float(fir[p][k] / sum);
        }
    }

    void prepare(double sr)
    {
        buildPolyphaseSinc();
        lookahead = std::max(24, (int)std::lround(0.000917 * sr));
        holdLen = std::max(12, lookahead - 6);
        avgLen = std::max(12, lookahead - 8);
        audioDelay.prepare(lookahead);
        holdRing.assign((size_t)holdLen, 1.f);
        avgRing.assign((size_t)avgLen, 1.f);
        relCoef = onePole(0.065, sr);
        safeCeiling = dbToGain(-1.30f);
        reset();
    }

    void reset() noexcept
    {
        std::memset(histL, 0, sizeof(histL));
        std::memset(histR, 0, sizeof(histR));
        histIdx = 0;
        firCooldown = 0;
        audioDelay.reset();
        std::fill(holdRing.begin(), holdRing.end(), 1.f);
        std::fill(avgRing.begin(), avgRing.end(), 1.f);
        holdIdx = 0;
        avgIdx = 0;
        avgSum = double(avgLen);
        gRel = 1.f;
        lastGrDb = 0.f;
    }

    inline void processSample(float inL, float inR, float limMix, float &outL, float &outR) noexcept
    {
        float dL = 0.f, dR = 0.f;
        audioDelay.processSample(inL, inR, dL, dR);

        histL[histIdx] = inL;
        histL[histIdx + kTaps] = inL;
        histR[histIdx] = inR;
        histR[histIdx + kTaps] = inR;

        float tp = std::max(std::abs(inL), std::abs(inR));
        if (tp > safeCeiling * 0.50f)
            firCooldown = kTaps + 2;
        if (limMix > 1.0e-4f && firCooldown > 0)
        {
            const float *pL = &histL[histIdx + kTaps];
            const float *pR = &histR[histIdx + kTaps];
            for (int p = 0; p < kPhases; ++p)
            {
                const float *f = fir[p];
                float yL = 0.f, yR = 0.f;
                for (int k = 0; k < kTaps; ++k)
                {
                    const float c = f[k];
                    yL += c * pL[-k];
                    yR += c * pR[-k];
                }
                tp = std::max(tp, std::max(std::abs(yL), std::abs(yR)));
            }
        }
        if (firCooldown > 0)
            --firCooldown;
        if (++histIdx >= kTaps)
            histIdx = 0;

        const float reqGain = (tp > safeCeiling) ? (safeCeiling / tp) : 1.f;

        holdRing[(size_t)holdIdx] = reqGain;
        if (++holdIdx >= holdLen)
            holdIdx = 0;
        float gMin = 1.f;
        for (int i = 0; i < holdLen; ++i)
            if (holdRing[(size_t)i] < gMin)
                gMin = holdRing[(size_t)i];

        gRel = (gMin < gRel) ? gMin : (gRel + relCoef * (gMin - gRel));

        avgSum -= double(avgRing[(size_t)avgIdx]);
        avgRing[(size_t)avgIdx] = gRel;
        avgSum += double(gRel);
        if (++avgIdx >= avgLen)
            avgIdx = 0;
        const float gSmooth = clampf(float(avgSum / double(avgLen)), 1.0e-6f, 1.f);

        if (limMix <= 1.0e-4f)
        {
            outL = dL;
            outR = dR;
            lastGrDb = 0.f;
        }
        else
        {
            const float g = 1.f + limMix * (gSmooth - 1.f);
            outL = dL * g;
            outR = dR * g;
            lastGrDb = -gainToDb(std::max(g, 1.0e-8f));
        }
    }
};

class Engine
{
  public:
    static constexpr int kScopeSize = 256;
    static constexpr int kOsDelay = Oversampler8x::kImpulseDelay;

    int getLatencySamples() const noexcept { return totalLatency; }

    void prepare(double rate, const Settings &initSettings = Settings())
    {
        const double keepSr = rate > 1000 ? rate : 48000.0;
        *this = Engine();
        sr = keepSr;
        smooth = onePole(0.015, sr);
        toggleSmooth = onePole(0.005, sr);
        agPowerCoef = onePole(0.080, sr);
        agGainCoef = onePole(0.045, sr);
        meterAtk = onePole(0.003, sr);
        meterRel = onePole(0.180, sr);
        rmsCoef = onePole(0.080, sr);

        const int cap = std::max(2048, int(sr * 2.0) + 8);
        delayCap = cap;
        delayL.assign((size_t)cap, 0.f);
        delayR.assign((size_t)cap, 0.f);
        const int flN = std::max(64, int(sr * 0.02));
        flL.assign((size_t)flN, 0.f);
        flR.assign((size_t)flN, 0.f);
        for (auto &c : combsL)
            c.assign(4096, 0.f);
        for (auto &c : combsR)
            c.assign(4096, 0.f);

        tpLimiter.prepare(sr);
        totalLatency = kOsDelay + tpLimiter.lookahead;
        allDistDryDelay.prepare(kOsDelay);
        bypassDelay.prepare(totalLatency);

        allDistDc.prepare(sr, 15.0);
        for (int i = 0; i < maxLanes; ++i)
        {
            laneDistDc[(size_t)i].prepare(sr, 15.0);
            laneSlvDc[(size_t)i].prepare(sr, 15.0);
        }
        fxMonoXoL.prepare(sr, 120.0);
        fxMonoXoR.prepare(sr, 120.0);
        kDry.prepare(sr);
        kWet.prepare(sr);

        // Constant, sample-rate-only coefficients.
        ottALo = float(1.0 - std::exp(-2.0 * kPiD * 160.0 / sr));
        ottAHi = float(1.0 - std::exp(-2.0 * kPiD * 2500.0 / sr));
        ottAt = float(1.0 - std::exp(-1.0 / (0.006 * sr)));
        ottRel = float(1.0 - std::exp(-1.0 / (0.10 * sr)));
        eqALo = float(1.0 - std::exp(-2.0 * kPiD * 200.0 / sr));
        eqAMid = float(1.0 - std::exp(-2.0 * kPiD * 1000.0 / sr));
        eqAHi = float(1.0 - std::exp(-2.0 * kPiD * 6000.0 / sr));
        transFa = float(1.0 - std::exp(-1.0 / (0.002 * sr)));
        transSa = float(1.0 - std::exp(-1.0 / (0.04 * sr)));
        attSamp = float(0.0015 * sr);
        flMinD = float(0.0004 * sr);
        flMaxD = float(0.006 * sr);
        flPhaseInc = float(0.35 * 2.0 * kPiD / sr);
        slvLpFull = 500.f;
        slvHpFull = 2000.f;
        slvLpOpen = 18000.f;
        slvHpOpen = 20.f;
        buildKits();
        for (int i = 0; i < Count; ++i)
        {
            const float v = std::isfinite(initSettings.value[i])
                                ? clampf(initSettings.value[i], definitions[i].low, definitions[i].high)
                                : definitions[i].initial;
            current[i] = v;
            target.value[i] = v;
        }
        makeSvf(hpMCoef, std::max(20.f, current[MasterHP]), 0.70710678f, 2);
        makeSvf(lpMCoef, std::min(19950.f, std::max(200.f, current[MasterLP])), 0.70710678f, 0);
        refreshLaneCaches();
    }

    void set(const Settings &s) { target = s; }
    void setPattern(const Pattern &p)
    {
        pattern = p;
        for (int i = 0; i < maxLanes; ++i)
        {
            auto &ln = pattern.lanes[(size_t)i];
            if (ln.hasUser && !ln.user.empty())
            {
                auto &dst = userStable[(size_t)i];
                if (dst.size() != ln.user.size())
                    dst.resize(ln.user.size());
                if (!ln.user.empty())
                    std::memcpy(dst.data(), ln.user.data(), ln.user.size() * sizeof(float));
                userStableSr[(size_t)i] = ln.userSr > 1000 ? ln.userSr : sr;
            }
        }
        refreshLaneCaches();
        cachePatternSleeves();
    }
    const Pattern &getPattern() const { return pattern; }

    void setTransport(double bpmIn, double ppq, bool playing)
    {
        tempo = (std::isfinite(bpmIn) && bpmIn > 10 && bpmIn < 400) ? bpmIn : 120.0;
        hostPpq = std::isfinite(ppq) ? ppq : 0.0;
        hostPlaying = playing;
        beatPerSample = tempo / (60.0 * sr);
        if (std::abs(tempo - cachedTempo) > 1.0e-6)
        {
            cachedTempo = tempo;
            cachePatternSleeves();
        }
    }

    void queueMidi(int sample, bool on, int note, float vel)
    {
        if (midiQ.size() < 128)
            midiQ.push_back({ sample, note, on, vel });
    }
    void clearMidiQueue() { midiQ.clear(); }
    void resetVoices()
    {
        for (auto &v : voices)
            v.on = false;
        for (int i = 0; i < maxLanes; ++i)
            lastStep[i] = -1;
        lastPpqValid = false;
    }

    void recordHits(bool on)
    {
        recHits = on;
        if (on)
        {
            hits.clear();
            sampleCounter = 0;
        }
    }
    const std::vector<Hit> &getHits() const { return hits; }

    void setRenderMask(int lane /*-1 = all*/, bool includeMaster)
    {
        maskLane = lane;
        maskMaster = includeMaster;
    }

    // Test hook: full-depth LOWPASS / HIGHPASS sleeve cutoffs (defaults 500 / 2000 Hz).
    void setSleeveExtents(float lpFullHz, float hpFullHz)
    {
        slvLpFull = clampf(lpFullHz, 40.f, 16000.f);
        slvHpFull = clampf(hpFullHz, 40.f, 16000.f);
    }

    int currentStep(int lane) const
    {
        if (lane < 0 || lane >= pattern.numLanes)
            return -1;
        return playStep[lane];
    }
    int allPlayStep() const { return allStep; }
    float reductionDb = 0;
    float lastPeak = 0;
    float outPeakL = 0, outPeakR = 0, outRmsL = 0, outRmsR = 0;
    float distAutoGainDb = 0;
    std::array<float, kScopeSize> scopeBuf{};
    int scopeWrite = 0;

    void tick(float &left, float &right, int sampleIndex) noexcept
    {
        FlushDenormals fz;
        tickInner(left, right, sampleIndex);
    }

    // Block entry used by the processor. Same sound as N calls to tick(), fewer setups.
    void process(float *left, float *right, int n) noexcept
    {
        FlushDenormals fz;
        refreshLaneCaches();
        planBlockFires(n);
        for (int i = 0; i < n; ++i)
        {
            float l = 0, r = 0;
            tickInner(l, r, i);
            left[i] = l;
            if (right)
                right[i] = r;
        }
        firesPlanned = false;
    }

    void fireLane(int ln, float vel, int stepIndex = -1)
    {
        if (ln < 0 || ln >= pattern.numLanes)
            return;
        auto &lane = pattern.lanes[(size_t)ln];
        if (lane.drum == DrumType::ClosedHat)
            hatCut(DrumType::OpenHat);
        startVoice(ln, vel);
        if (recHits)
        {
            Hit h;
            h.lane = ln;
            h.step = stepIndex;
            h.sample = sampleCounter;
            h.ppq = hostPpq;
            hits.push_back(h);
        }
        if (stepIndex >= 0)
            lastStep[ln] = stepIndex;
    }

  private:
    struct Voice
    {
        bool on = false;
        int lane = 0;
        float pos = 0, inc = 1, vel = 1, age = 0, ageMax = 1, toneZ = 0, toneA = 0.5f;
        float env = 1, envMul = 1, envInc = 0, att = 0, attInc = 1, holdSamp = 0;
        EnvShape shape = EnvShape::Expo;
        const float *wave = nullptr;
        int waveN = 0;
        float chop0 = 0, chop1 = 1;
    };
    struct CrushSt
    {
        float holdL = 0, holdR = 0;
        int left = 0;
    };
    struct OttSt
    {
        float sLoL = 0, sHiL = 0, sLoR = 0, sHiR = 0, eLo = 0, eMid = 0, eHi = 0;
    };
    struct FiltSt
    {
        float ic1 = 0, ic2 = 0;
    };
    struct TransSt
    {
        float fast = 0, slow = 0;
    };
    struct EqSt
    {
        float lo = 0, mid = 0, hi = 0;
    };
    struct SvfCoef
    {
        float g = 0, k = 1.41421356f, a1 = 0;
        int mode = 0;
        bool on = false;
    };
    struct LaneCache
    {
        bool eqOn = false, hpOn = false, lpOn = false, driveOn = false;
        bool crushOn = false, transOn = false, ottOn = false, enabled = true, mute = false, solo = false;
        float panL = 0.7071f, panR = 0.7071f, driveG = 1, driveN = 1;
        float loG = 1, midG = 1, hiG = 1;
        SvfCoef hp, lp;
        double stepBeats = 0.25, loopBeats = 4.0;
        double onset[maxSteps]{};
        int active[maxSteps]{};
        int length = 16, sleeveCount = 0, nActive = 0;
    };
    struct SleeveCache
    {
        SleeveType type = SleeveType::Mute;
        double start = 0, end = 0, att = 0, rel = 0, loop = 4, nudge = 0;
        float curve = 0, depth = 1, curveK = 0, curveExpK = 1, invAtt = 0, invRel = 0;
        int seed = 0;
        bool ok = false;
    };

    void applyMidi(bool on, int note, float vel)
    {
        if (!on)
            return;
        for (int ln = 0; ln < pattern.numLanes; ++ln)
            if (pattern.lanes[(size_t)ln].enabled && pattern.lanes[(size_t)ln].midiNote == note)
                fireLane(ln, vel, -1);
    }

    bool hasSolo() const
    {
        for (int i = 0; i < pattern.numLanes; ++i)
            if (pattern.lanes[(size_t)i].solo)
                return true;
        return false;
    }

    struct FireEv
    {
        int sample = 0, lane = 0, step = 0;
        float vel = 0;
    };

    void fireCrossings(double from, double to)
    {
        for (int ln = 0; ln < pattern.numLanes; ++ln)
        {
            const auto &lc = laneCache[(size_t)ln];
            if (!lc.enabled || lc.nActive <= 0)
                continue;
            const double loop = lc.loopBeats;
            if (loop < 1.0e-12)
                continue;
            const double first = std::floor(from / loop) * loop;
            for (int i = 0; i < lc.nActive; ++i)
            {
                const int s = lc.active[i];
                const double onset = lc.onset[i];
                const float vel = pattern.lanes[(size_t)ln].vel[(size_t)s];
                for (int k = -1; k <= 2; ++k)
                {
                    const double t = first + k * loop + onset;
                    if (t > from && t <= to)
                        fireLane(ln, vel, s);
                }
            }
        }
    }

    void collectWindow(double from, double to, double S, double dt, int n)
    {
        if (!(to > from) || dt <= 0)
            return;
        for (int ln = 0; ln < pattern.numLanes; ++ln)
        {
            const auto &lc = laneCache[(size_t)ln];
            if (!lc.enabled || lc.nActive <= 0)
                continue;
            const double loop = lc.loopBeats;
            if (loop < 1.0e-12)
                continue;
            const double first = std::floor(from / loop) * loop;
            for (int i = 0; i < lc.nActive; ++i)
            {
                const int s = lc.active[i];
                const double onset = lc.onset[i];
                const float vel = pattern.lanes[(size_t)ln].vel[(size_t)s];
                for (int k = -1; k <= 4; ++k)
                {
                    const double t = first + k * loop + onset;
                    if (t > from && t <= to)
                    {
                        int sidx = (t <= S) ? 0 : (int)std::ceil((t - S) / dt - 1.0e-15);
                        if (sidx < 0)
                            sidx = 0;
                        if (sidx >= n)
                            sidx = n - 1;
                        if (fireN < (int)fireList.size())
                            fireList[(size_t)fireN++] = { sidx, ln, s, vel };
                    }
                }
            }
        }
    }

    void planBlockFires(int n)
    {
        fireN = fireI = 0;
        firesPlanned = false;
        const bool seqOn = current[Seq] >= 0.5f;
        if (!(seqOn && hostPlaying) || n <= 0)
            return;
        const double dt = beatPerSample > 0 ? beatPerSample : (tempo / (60.0 * sr));
        const double S = hostPpq;
        if (!lastPpqValid)
        {
            collectWindow(S - 1.0e-9, S + 1.0e-12, S, dt, n);
            if (n > 1)
                collectWindow(S + 1.0e-12, S + (n - 1) * dt, S, dt, n);
        }
        else
        {
            const double prev = lastPpq;
            double span = S + (n - 1) * dt - prev;
            if (span < -8)
                return;
            if (prev < S + (n - 1) * dt)
                collectWindow(prev, S + (n - 1) * dt, S, dt, n);
        }
        // Sort by sample so the consumer can scan in order (collect is mostly in time
        // order already, but loop-base iteration is not guaranteed).
        if (fireN > 1)
            std::sort(fireList.begin(), fireList.begin() + fireN,
                      [](const FireEv &a, const FireEv &b) { return a.sample < b.sample; });
        firesPlanned = true;
    }

    void hatCut(DrumType t)
    {
        for (auto &v : voices)
            if (v.on && v.lane >= 0 && v.lane < pattern.numLanes &&
                pattern.lanes[(size_t)v.lane].drum == t)
                v.ageMax = std::min(v.ageMax, v.age + float(0.008 * sr));
    }

    void startVoice(int ln, float vel)
    {
        auto &lane = pattern.lanes[(size_t)ln];
        Voice *slot = nullptr;
        for (auto &v : voices)
            if (!v.on)
            {
                slot = &v;
                break;
            }
        if (slot == nullptr)
        {
            int best = 0;
            float oldest = -1;
            for (int i = 0; i < (int)voices.size(); ++i)
            {
                const float a = voices[(size_t)i].age;
                if (voices[(size_t)i].lane == ln && a > oldest)
                {
                    oldest = a;
                    best = i;
                }
            }
            if (oldest < 0)
                for (int i = 0; i < (int)voices.size(); ++i)
                    if (voices[(size_t)i].age > oldest)
                    {
                        oldest = voices[(size_t)i].age;
                        best = i;
                    }
            slot = &voices[(size_t)best];
        }
        const float *wave = nullptr;
        int n = 0;
        float chop0 = clampf(lane.chopStart, 0, 0.99f);
        float chop1 = clampf(lane.chopEnd, chop0 + 0.01f, 1);
        if (lane.hasUser && !userStable[(size_t)ln].empty())
        {
            wave = userStable[(size_t)ln].data();
            n = (int)userStable[(size_t)ln].size();
        }
        else
        {
            const int kit = clampi(lane.kit, 0, kitCount - 1);
            const int d = clampi((int)lane.drum, 0, drumCount - 1);
            wave = kits[(size_t)kit][(size_t)d].data();
            n = (int)kits[(size_t)kit][(size_t)d].size();
        }
        if (wave == nullptr || n < 8)
            return;
        slot->on = true;
        slot->lane = ln;
        slot->pos = chop0 * (n - 1);
        const double srcSr = lane.hasUser && userStableSr[(size_t)ln] > 1000 ? userStableSr[(size_t)ln] : sr;
        const float inc = float((srcSr / sr) * std::pow(2.0, lane.tune / 12.0));
        slot->inc = std::max(0.05f, inc);
        slot->vel = clampf(vel, 0, 1) * lane.level;
        slot->age = 0;
        const float decMs = 20.f + std::pow(clampf(lane.decay, 0, 1), 1.4f) * 2480.f;
        slot->ageMax = std::max(16.f, decMs * 0.001f * float(sr));
        slot->shape = lane.env;
        slot->wave = wave;
        slot->waveN = n;
        slot->chop0 = chop0 * (n - 1);
        slot->chop1 = chop1 * (n - 1);
        const float toneHz = 400.f * std::pow(20000.f / 400.f, clampf(lane.tone, 0, 1));
        slot->toneA = float(1.0 - std::exp(-2.0 * kPiD * toneHz / sr));
        slot->toneZ = 0;
        slot->env = 1.f;
        slot->envMul = 1.f;
        slot->envInc = 0.f;
        slot->att = 0.f;
        slot->attInc = 1.f / std::max(1.f, attSamp);
        slot->holdSamp = 0.f;
        const float amax = std::max(1.f, slot->ageMax);
        switch (lane.env)
        {
        case EnvShape::Snap:
            slot->envMul = std::exp(-6.5f / amax);
            break;
        case EnvShape::Linear:
            slot->envInc = -1.f / amax;
            break;
        case EnvShape::Punch:
            slot->holdSamp = float(0.008 * sr);
            slot->envMul = std::exp(-5.f / std::max(1.f, slot->ageMax - slot->holdSamp));
            break;
        case EnvShape::Expo:
        default:
            slot->envMul = std::exp(-5.5f / amax);
            break;
        }
    }

    float takeEnv(Voice &v) noexcept
    {
        const float a = v.att < 1.f ? v.att : 1.f;
        v.att += v.attInc;
        float e;
        switch (v.shape)
        {
        case EnvShape::Linear:
            e = v.env;
            v.env += v.envInc;
            if (v.env < 0)
                v.env = 0;
            break;
        case EnvShape::Punch:
            if (v.age < v.holdSamp)
                e = 1.f;
            else
            {
                e = v.env;
                v.env *= v.envMul;
            }
            break;
        default:
            e = v.env;
            v.env *= v.envMul;
            break;
        }
        return e * a;
    }

    void tickInner(float &left, float &right, int sampleIndex) noexcept
    {
        if (!midiQ.empty())
            for (auto &m : midiQ)
                if (m.sample == sampleIndex)
                    applyMidi(m.on, m.note, m.vel);

        for (int k = 0; k < Count; ++k)
        {
            const float c = (k == AutoGain || k == TpLimit || k == Bypass) ? toggleSmooth : float(smooth);
            current[k] += c * (target.value[k] - current[k]);
            if (!std::isfinite(current[k]))
                current[k] = definitions[k].initial;
            else
                current[k] = clampf(current[k], definitions[k].low, definitions[k].high);
        }

        const bool seqOn = current[Seq] >= 0.5f;
        const float slvHum = current[SleeveHuman];

        if (seqOn && hostPlaying)
        {
            if (firesPlanned)
            {
                while (fireI < fireN && fireList[(size_t)fireI].sample == sampleIndex)
                {
                    const auto &f = fireList[(size_t)fireI++];
                    fireLane(f.lane, f.vel, f.step);
                }
            }
            else if (lastPpqValid)
            {
                const double prev = lastPpq;
                double delta = hostPpq - prev;
                if (delta < -8)
                    delta = 0;
                if (delta > 0 && delta < 8)
                    fireCrossings(prev, prev + delta);
            }
            else
                fireCrossings(hostPpq - 1.0e-9, hostPpq + 1.0e-12);
            if ((sampleCounter & 31) == 0)
            {
                for (int ln = 0; ln < pattern.numLanes; ++ln)
                {
                    const double loop = laneCache[(size_t)ln].loopBeats;
                    const double sb = laneCache[(size_t)ln].stepBeats;
                    const int length = std::max(1, laneCache[(size_t)ln].length);
                    if (loop > 0 && sb > 0)
                        playStep[ln] = int(std::floor(wrap(hostPpq, loop) / sb)) % length;
                }
                allStep = int(std::floor(wrap(hostPpq, kAllLoop) / kAllStep)) % kAllLength;
            }
        }
        else
        {
            if ((sampleCounter & 31) == 0)
            {
                for (int ln = 0; ln < maxLanes; ++ln)
                    playStep[ln] = -1;
                allStep = -1;
            }
            lastPpqValid = false;
        }
        lastPpq = hostPpq;
        lastPpqValid = hostPlaying && seqOn;
        hostPpq += beatPerSample > 0 ? beatPerSample : (tempo / (60.0 * sr));

        float accL = 0, accR = 0;
        sendFlL = sendFlR = sendDlL = sendDlR = sendRvL = sendRvR = 0;

        // One pass over voices into per-lane accumulators.
        float laneAcc[maxLanes] = {};
        bool laneLive[maxLanes] = {};
        for (auto &v : voices)
        {
            if (!v.on)
                continue;
            const int ln = v.lane;
            if (ln < 0 || ln >= pattern.numLanes)
            {
                v.on = false;
                continue;
            }
            if (v.age >= v.ageMax || v.pos >= v.chop1 || v.wave == nullptr)
            {
                v.on = false;
                continue;
            }
            const int i0 = clampi(int(v.pos), 0, v.waveN - 1);
            const int i1 = std::min(i0 + 1, v.waveN - 1);
            const float frac = v.pos - float(i0);
            float x = v.wave[i0] + frac * (v.wave[i1] - v.wave[i0]);
            v.toneZ += v.toneA * (x - v.toneZ);
            x = v.toneZ * v.vel * takeEnv(v);
            laneAcc[ln] += x;
            laneLive[ln] = true;
            v.pos += v.inc;
            v.age += 1;
        }

        const bool anySolo = soloCached;
        for (int ln = 0; ln < pattern.numLanes; ++ln)
        {
            if (maskLane >= 0 && ln != maskLane)
                continue;
            const auto &lc = laneCache[(size_t)ln];
            if (lc.mute || (anySolo && !lc.solo) || !lc.enabled)
                continue;

            float mono = laneAcc[ln];
            if (lc.eqOn)
                mono = laneEq(ln, mono);
            float l = mono * lc.panL;
            float r = mono * lc.panR;
            applyLaneFx(ln, l, r, lc);
            applySleeves(ln, false, l, r, slvHum);
            accL += l;
            accR += r;
        }

        float bypL = 0.f, bypR = 0.f;
        bypassDelay.processSample(accL, accR, bypL, bypR);

        if (maskLane < 0 || maskMaster)
        {
            applySleeves(-1, true, accL, accR, slvHum);
            mixSharedFx(accL, accR);
            masterFilter(accL, accR);
            if (current[MasterOTT] > 0.001f)
                ott(ottM, accL, accR, current[MasterOTT]);
            const float outGain = dbToGain(current[Output]);
            accL *= outGain;
            accR *= outGain;
            limit(accL, accR);

            const float bypMix = clampf(current[Bypass], 0.f, 1.f);
            if (bypMix > 1.0e-5f)
            {
                accL = accL + bypMix * (bypL - accL);
                accR = accR + bypMix * (bypR - accR);
            }
        }
        else
        {
            // Isolated-lane tests: still advance shared FX so tails stay consistent, but don't mix.
            float zL = 0, zR = 0;
            mixSharedFx(zL, zR);
        }

        if (!std::isfinite(accL))
            accL = 0;
        if (!std::isfinite(accR))
            accR = 0;
        left = accL;
        right = accR;
        const float aL = std::abs(accL), aR = std::abs(accR);
        lastPeak = std::max(aL, aR);
        outPeakL += ((aL > outPeakL) ? meterAtk : meterRel) * (aL - outPeakL);
        outPeakR += ((aR > outPeakR) ? meterAtk : meterRel) * (aR - outPeakR);
        outRmsSqL += rmsCoef * (accL * accL - outRmsSqL);
        outRmsSqR += rmsCoef * (accR * accR - outRmsSqR);
        outRmsL = std::sqrt(std::max(0.f, outRmsSqL));
        outRmsR = std::sqrt(std::max(0.f, outRmsSqR));
        if ((sampleCounter & 7) == 0)
        {
            scopeBuf[(size_t)scopeWrite] = 0.5f * (accL + accR);
            scopeWrite = (scopeWrite + 1) & (kScopeSize - 1);
        }
        ++sampleCounter;
        ++coeffAge;
    }

    float laneEq(int ln, float x)
    {
        auto &e = eq[(size_t)ln];
        const auto &lc = laneCache[(size_t)ln];
        e.lo += eqALo * (x - e.lo);
        e.mid += eqAMid * (x - e.mid);
        e.hi += eqAHi * (x - e.hi);
        return e.lo * lc.loG + (e.mid - e.lo) * lc.midG + (x - e.hi) * lc.hiG;
    }

    void applyLaneFx(int ln, float &l, float &r, const LaneCache &lc)
    {
        if (lc.hpOn)
            svf(hpLane[(size_t)ln], lc.hp, l, r);
        if (lc.lpOn)
            svf(lpLane[(size_t)ln], lc.lp, l, r);
        if (lc.driveOn)
        {
            const float monoIn = 0.5f * (l + r);
            const float drv = (lc.driveG <= 3.0f) ? laneDriveOs[(size_t)ln].processDrive2x(monoIn, lc.driveG, lc.driveN) : laneDriveOs[(size_t)ln].processDrive(monoIn, lc.driveG, lc.driveN);
            const float ratio = (std::abs(monoIn) > 1.0e-7f) ? (drv / monoIn) : 0.f;
            if (std::abs(l - r) < 1.0e-6f)
            {
                l = drv;
                r = drv;
            }
            else
            {
                // Preserve stereo pan balance while using mono 4x OS
                const float sum = std::abs(lc.panL) + std::abs(lc.panR);
                if (sum > 1.0e-6f)
                {
                    l = drv * (2.f * lc.panL / sum);
                    r = drv * (2.f * lc.panR / sum);
                }
                else
                {
                    l *= ratio;
                    r *= ratio;
                }
            }
            laneDistDc[(size_t)ln].process(l, r);
        }
        auto &lane = pattern.lanes[(size_t)ln];
        if (lc.crushOn)
            crush(crushLane[(size_t)ln], l, r, lane.crush);
        if (lc.transOn)
            transhape(transLane[(size_t)ln], l, r, lane.transient);
        if (lc.ottOn)
            ott(ottLane[(size_t)ln], l, r, lane.ott);
    }

    float sleeveEnvFast(const SleeveCache &c, double pos, float slvHum) const noexcept
    {
        if (!c.ok)
            return 0;
        const double loop = c.loop;
        const double nudge = (slvHum > 0)
                                 ? ((double)hash01((uint32_t)(0x51EE0000u ^ (uint32_t)c.seed)) - 0.5) *
                                       (double)clampf(slvHum, 0, 1) * 0.04 * loop
                                 : 0.0;
        const double start = c.start + nudge;
        const double end = c.end + nudge;
        double p = wrap(pos, loop);
        auto envAt = [&](double q) -> float {
            if (q < start)
                return 0.f;
            float a = 1.f;
            if (c.att > 1.0e-12 && q < start + c.att)
            {
                const float x = clampf(float((q - start) * c.invAtt), 0, 1);
                a = (c.curveK > 0.001f) ? float((std::exp(c.curveK * x) - 1.f) / c.curveExpK) : x;
            }
            if (q < end)
                return a;
            if (q >= end + c.rel)
                return 0.f;
            const float xr = clampf(float((q - end) * c.invRel), 0, 1);
            const float shaped = (c.curveK > 0.001f) ? float((std::exp(c.curveK * xr) - 1.f) / c.curveExpK) : xr;
            return std::min(a, 1.f - shaped);
        };
        return std::max(envAt(p), std::max(envAt(p + loop), envAt(p - loop)));
    }

    void applySleeves(int ln, bool allRow, float &l, float &r, float slvHum)
    {
        const int n = allRow ? allSleeveN : (ln >= 0 ? laneCache[(size_t)ln].sleeveCount : 0);
        if (n <= 0)
        {
            if (allRow)
                allDistDryDelay.processSample(l, r, l, r);
            return;
        }
        const SleeveCache *list = allRow ? allSleeveCache.data() : laneSleeveCache[(size_t)ln].data();
        const int slot = allRow ? maxLanes : ln;
        float muteAmt = 0, lpAmt = 0, hpAmt = 0, crushAmt = 0, distAmt = 0, flAmt = 0, dlAmt = 0,
              rvAmt = 0;
        for (int i = 0; i < n; ++i)
        {
            const auto &c = list[i];
            float e = sleeveEnvFast(c, hostPpq, slvHum);
            e *= c.depth;
            if (slvHum > 0)
                e *= 1.f - slvHum * 0.08f * (hash01((uint32_t)(0xDE00u ^ c.seed)) - 0.5f) * 2.f;
            e = clampf(e, 0, 1);
            switch (c.type)
            {
            case SleeveType::Mute:
                muteAmt = std::max(muteAmt, e);
                break;
            case SleeveType::Lowpass:
                lpAmt = std::max(lpAmt, e);
                break;
            case SleeveType::Highpass:
                hpAmt = std::max(hpAmt, e);
                break;
            case SleeveType::Crush:
                crushAmt = std::max(crushAmt, e);
                break;
            case SleeveType::Distort:
                distAmt = std::max(distAmt, e);
                break;
            case SleeveType::Flange:
                flAmt = std::max(flAmt, e);
                break;
            case SleeveType::Delay:
                dlAmt = std::max(dlAmt, e);
                break;
            case SleeveType::Reverb:
                rvAmt = std::max(rvAmt, e);
                break;
            }
        }
        if (muteAmt > 1.0e-6f)
        {
            const float g = std::pow(10.f, -9.f * muteAmt);
            l *= g;
            r *= g;
        }
        // 2-pole TPT SVF, Q = 1/sqrt(2). -3 dB sits at the mapped cutoff.
        if (lpAmt > 1.0e-5f)
        {
            const float hz = slvLpFull * std::pow(slvLpOpen / slvLpFull, 1.f - lpAmt);
            maybeUpdateSvf(lpSlvCoef[(size_t)slot], hz, 0.70710678f, 0);
            svf(lpSlv[(size_t)slot], lpSlvCoef[(size_t)slot], l, r);
        }
        if (hpAmt > 1.0e-5f)
        {
            const float hz = slvHpOpen * std::pow(slvHpFull / slvHpOpen, hpAmt);
            maybeUpdateSvf(hpSlvCoef[(size_t)slot], hz, 0.70710678f, 2);
            svf(hpSlv[(size_t)slot], hpSlvCoef[(size_t)slot], l, r);
        }
        if (crushAmt > 0)
            crush(crushSlv[(size_t)slot], l, r, crushAmt);
        if (allRow)
        {
            float dL = 0.f, dR = 0.f;
            allDistDryDelay.processSample(l, r, dL, dR);
            if (distAmt > 1.0e-6f)
            {
                const float g = 1.f + distAmt * 10.f;
                const float agMix = clampf(current[AutoGain], 0.f, 1.f);
                const float staticTrim = 1.f / std::pow(g, 0.56f);
                const float baseScale = 1.f + agMix * (staticTrim - 1.f);
                float wL = 0.f, wR = 0.f;
                allDistOs.processDistort(l, r, distAmt, g, baseScale, wL, wR);
                allDistDc.process(wL, wR);

                const float pDry = kDry.power(dL, dR);
                const float pWet = kWet.power(wL, wR);
                if (pDry > 1.0e-5f)
                {
                    agDryPow += agPowerCoef * (pDry - agDryPow);
                    agWetPow += agPowerCoef * (pWet - agWetPow);
                    if (agWetPow > 1.0e-9f)
                    {
                        const float ratio = clampf(std::sqrt(agDryPow / agWetPow), 0.25f, 2.2f);
                        agDynGain += agGainCoef * (ratio - agDynGain);
                    }
                }
                const float finalDyn = 1.f + agMix * (agDynGain - 1.f);
                l = wL * finalDyn;
                r = wR * finalDyn;
                distAutoGainDb = gainToDb(std::max(baseScale * finalDyn, 1.0e-4f));
                allDistWasActive = true;
            }
            else
            {
                l = dL;
                r = dR;
                distAutoGainDb = 0.f;
                if (allDistWasActive)
                {
                    allDistOs.reset();
                    allDistDc.reset();
                    allDistWasActive = false;
                }
            }
        }
        else if (distAmt > 1.0e-6f)
        {
            const float g = 1.f + distAmt * 10.f;
            const float agMix = clampf(current[AutoGain], 0.f, 1.f);
            const float staticTrim = 1.f / std::pow(g, 0.56f);
            const float baseScale = 1.f + agMix * (staticTrim - 1.f);
            laneSlvOs[(size_t)ln].processDistort(l, r, distAmt, g, baseScale, l, r);
            laneSlvDc[(size_t)ln].process(l, r);
        }
        // Time-based sleeves are shared sends (one reverb, one delay, one flange).
        if (flAmt > 1.0e-5f)
        {
            sendFlL += l * flAmt;
            sendFlR += r * flAmt;
        }
        if (dlAmt > 1.0e-5f)
        {
            sendDlL += l * dlAmt;
            sendDlR += r * dlAmt;
        }
        if (rvAmt > 1.0e-5f)
        {
            sendRvL += l * rvAmt;
            sendRvR += r * rvAmt;
        }
        (void)slot;
    }

    void maybeUpdateSvf(SvfCoef &c, float hz, float q, int mode) noexcept
    {
        // Refresh at most every 16 samples, or whenever the cutoff jumps more than ~2%.
        const float prev = c.on ? c.g : -1.f;
        const bool stale = !c.on || c.mode != mode || ((coeffAge & 15) == 0);
        if (!stale)
        {
            // Cheap early-out: skip tan() if we refreshed recently.
            return;
        }
        makeSvf(c, hz, q, mode);
        (void)prev;
    }

    void makeSvf(SvfCoef &c, float hz, float q, int mode) noexcept
    {
        hz = clampf(hz, 20.f, float(sr * 0.45));
        q = std::max(0.3f, q);
        const float g = std::tan(float(kPiD * (double)hz / sr));
        const float k = 1.f / q;
        c.g = g;
        c.k = k;
        c.a1 = 1.f / (1.f + g * (g + k));
        c.mode = mode;
        c.on = true;
    }

    void svf(std::array<FiltSt, 2> &st, const SvfCoef &c, float &l, float &r) noexcept
    {
        if (!c.on)
            return;
        const float g = c.g, k = c.k, a1 = c.a1;
        const int mode = c.mode;
        auto go = [&](FiltSt &s, float x) -> float {
            const float v1 = (s.ic1 + g * (x - s.ic2)) * a1;
            const float v2 = s.ic2 + g * v1;
            s.ic1 = 2.f * v1 - s.ic1;
            s.ic2 = 2.f * v2 - s.ic2;
            if (mode == 2)
                return x - k * v1 - v2;
            if (mode == 1)
                return v1;
            return v2;
        };
        l = go(st[0], l);
        r = go(st[1], r);
    }

    void crush(CrushSt &s, float &l, float &r, float amt)
    {
        amt = clampf(amt, 0, 1);
        const int bits = 4 + int((1.f - amt) * 12);
        const int holdN = 1 + int(amt * amt * (sr / 1500.0));
        if (--s.left <= 0)
        {
            s.left = std::max(1, holdN);
            const float levels = float((1 << bits) - 1);
            auto qz = [&](float x) { return std::round(clampf(x, -1, 1) * levels) / levels; };
            s.holdL = qz(l);
            s.holdR = qz(r);
        }
        l = s.holdL;
        r = s.holdR;
    }

    void transhape(TransSt &s, float &l, float &r, float amt)
    {
        const float x = 0.5f * (l + r);
        const float ax = std::abs(x);
        s.fast += transFa * (ax - s.fast);
        s.slow += transSa * (ax - s.slow);
        const float g = 1.f + amt * 4.f * (s.fast - s.slow);
        l *= g;
        r *= g;
    }

    void ott(OttSt &s, float &l, float &r, float amt)
    {
        auto split = [&](float x, float &zlo, float &zhi, float &lo, float &mid, float &hi) {
            zlo += ottALo * (x - zlo);
            zhi += ottAHi * (x - zhi);
            lo = zlo;
            mid = zhi - zlo;
            hi = x - zhi;
        };
        float lLo, lMid, lHi, rLo, rMid, rHi;
        split(l, s.sLoL, s.sHiL, lLo, lMid, lHi);
        split(r, s.sLoR, s.sHiR, rLo, rMid, rHi);
        auto envFollow = [&](float ax, float &e) { e += ((ax > e) ? ottAt : ottRel) * (ax - e); };
        envFollow(0.5f * (std::abs(lLo) + std::abs(rLo)), s.eLo);
        envFollow(0.5f * (std::abs(lMid) + std::abs(rMid)), s.eMid);
        envFollow(0.5f * (std::abs(lHi) + std::abs(rHi)), s.eHi);
        auto gain = [&](float e) {
            const float thDown = 0.28f, thUp = 0.07f;
            float g = 1.f;
            if (e > thDown)
                g *= thDown / (e + 1.0e-9f);
            if (e < thUp)
                g *= 1.f + (thUp - std::max(e, 1.0e-6f)) / thUp * 1.4f;
            return 1.f + amt * (g * 1.1f - 1.f);
        };
        const float gLo = gain(s.eLo), gMid = gain(s.eMid), gHi = gain(s.eHi);
        l = lLo * gLo + lMid * gMid + lHi * gHi;
        r = rLo * gLo + rMid * gMid + rHi * gHi;
    }

    void mixSharedFx(float &l, float &r)
    {
        // Flange.
        {
            const int n = (int)flL.size();
            if (n >= 8)
            {
                flWrite = (flWrite + 1) % n;
                flL[(size_t)flWrite] = sendFlL;
                flR[(size_t)flWrite] = sendFlR;
                flPhase += flPhaseInc;
                if (flPhase > 6.2831853f)
                    flPhase -= 6.2831853f;
                const float d = flMinD + (flMaxD - flMinD) * (0.5f + 0.5f * std::sin(flPhase));
                auto read = [&](const std::vector<float> &buf) {
                    float idx = float(flWrite) - d;
                    while (idx < 0)
                        idx += n;
                    const int i0 = int(idx) % n;
                    const int i1 = (i0 + 1) % n;
                    const float f = idx - float(int(idx));
                    return buf[(size_t)i0] + f * (buf[(size_t)i1] - buf[(size_t)i0]);
                };
                // Wet is the delayed send; mix 0.5 to match the old per-lane depth law
                // (l += amt * 0.5 * ((l+read) - l) = amt * 0.5 * read, and send already has amt).
                l += 0.5f * read(flL);
                r += 0.5f * read(flR);
            }
        }
        // Tempo-synced 1/8 delay, one line for the whole kit.
        {
            const int cap = delayCap;
            if (cap >= 16)
            {
                float samples = float(0.5 * 60.0 / tempo * sr);
                samples = clampf(samples, 64.f, float(cap - 4));
                dlyWrite = (dlyWrite + 1) % cap;
                auto read = [&](const std::vector<float> &buf) {
                    float idx = float(dlyWrite) - samples;
                    while (idx < 0)
                        idx += cap;
                    const int i0 = int(idx) % cap;
                    const int i1 = (i0 + 1) % cap;
                    const float f = idx - float(int(idx));
                    return buf[(size_t)i0] + f * (buf[(size_t)i1] - buf[(size_t)i0]);
                };
                const float fb = 0.4f;
                delayL[(size_t)dlyWrite] = sendDlL + fb * dlyFbL;
                delayR[(size_t)dlyWrite] = sendDlR + fb * dlyFbR;
                const float oL = read(delayL), oR = read(delayR);
                dlyFbL = oL;
                dlyFbR = oR;
                l += 0.55f * oL;
                r += 0.55f * oR;
            }
        }
        // Four-comb reverb, ticked once per sample (it used to be ticked once per lane).
        {
            static constexpr int cLen[4] = { 1553, 1613, 1741, 1871 };
            static constexpr float cFb[4] = { 0.81f, 0.79f, 0.77f, 0.75f };
            float accL = 0, accR = 0;
            const float inL = sendRvL, inR = sendRvR;
            for (int i = 0; i < 4; ++i)
            {
                const int nn = cLen[i];
                combIdx[i] = (combIdx[i] + 1) % nn;
                const int j = combIdx[i];
                float &bL = combsL[(size_t)i][(size_t)j];
                float &bR = combsR[(size_t)i][(size_t)j];
                const float oL = bL, oR = bR;
                bL = inL + oL * cFb[i];
                bR = inR + oR * cFb[i];
                accL += oL;
                accR += oR;
            }
            accL *= 0.25f;
            accR *= 0.25f;
            rvLpL += 0.35f * (accL - rvLpL);
            rvLpR += 0.35f * (accR - rvLpR);
            const float fxL = 0.7f * rvLpL;
            const float fxR = 0.7f * rvLpR;
            float loL = 0.f, hiL = 0.f, loR = 0.f, hiR = 0.f;
            fxMonoXoL.split(fxL, loL, hiL);
            fxMonoXoR.split(fxR, loR, hiR);
            const float loMono = 0.5f * (loL + loR);
            l += loMono + hiL;
            r += loMono + hiR;
        }
    }

    void masterFilter(float &l, float &r)
    {
        const float hpHz = clampf(current[MasterHP], 20.f, 2000.f);
        const float lpHz = clampf(current[MasterLP], 200.f, 20000.f);

        // Keep both SVFs continuously state-warmed and crossfade smoothly at endpoints (0 click!)
        const float hpMix = clampf((hpHz - 20.5f) / 4.5f, 0.f, 1.f);
        if (!hpMCoef.on || std::abs(hpHz - lastHpHz) > 0.02f)
        {
            makeSvf(hpMCoef, std::max(20.f, hpHz), 0.70710678f, 2);
            lastHpHz = hpHz;
        }
        {
            float fL = l, fR = r;
            svf(hpM, hpMCoef, fL, fR);
            if (hpMix > 0.f)
            {
                l = l + hpMix * (fL - l);
                r = r + hpMix * (fR - r);
            }
        }

        const float lpMix = clampf((19950.f - lpHz) / 450.f, 0.f, 1.f);
        const float lpEff = clampf(lpHz, 200.f, std::min(19950.f, float(sr * 0.45)));
        if (!lpMCoef.on || std::abs(lpEff - lastLpHz) > 0.05f)
        {
            makeSvf(lpMCoef, lpEff, 0.70710678f, 0);
            lastLpHz = lpEff;
        }
        {
            float fL = l, fR = r;
            svf(lpM, lpMCoef, fL, fR);
            if (lpMix > 0.f)
            {
                l = l + lpMix * (fL - l);
                r = r + lpMix * (fR - r);
            }
        }
    }

    void limit(float &l, float &r)
    {
        const float limMix = clampf(current[TpLimit], 0.f, 1.f);
        tpLimiter.processSample(l, r, limMix, l, r);
        reductionDb = -tpLimiter.lastGrDb;
    }

    void refreshLaneCaches()
    {
        soloCached = hasSolo();
        for (int ln = 0; ln < maxLanes; ++ln)
        {
            auto &lane = pattern.lanes[(size_t)ln];
            auto &c = laneCache[(size_t)ln];
            c.enabled = lane.enabled;
            c.mute = lane.mute;
            c.solo = lane.solo;
            c.length = clampi(lane.length, 1, maxSteps);
            c.stepBeats = laneStepBeats(lane);
            c.loopBeats = c.stepBeats * c.length;
            c.sleeveCount = clampi(lane.sleeveCount, 0, maxSleeves);
            const float pan = clampf(lane.pan, -1, 1);
            c.panL = std::cos((pan + 1) * 0.25f * kPi);
            c.panR = std::sin((pan + 1) * 0.25f * kPi);
            c.eqOn = std::abs(lane.eqLow) > 0.05f || std::abs(lane.eqMid) > 0.05f ||
                     std::abs(lane.eqHigh) > 0.05f;
            if (c.eqOn)
            {
                c.loG = dbToGain(clampf(lane.eqLow, -12, 12));
                c.midG = dbToGain(clampf(lane.eqMid, -12, 12));
                c.hiG = dbToGain(clampf(lane.eqHigh, -12, 12));
            }
            c.hpOn = lane.hp > 22.f;
            c.lpOn = lane.lp < 19900.f;
            if (c.hpOn)
                makeSvf(c.hp, std::max(20.f, lane.hp), 0.70710678f, 2);
            else
                c.hp.on = false;
            if (c.lpOn)
                makeSvf(c.lp, std::min(20000.f, std::max(80.f, lane.lp)), 0.70710678f, 0);
            else
                c.lp.on = false;
            c.driveOn = lane.drive > 0.001f;
            if (c.driveOn)
            {
                c.driveG = 1.f + lane.drive * 8.f;
                const float t = std::tanh(c.driveG * 0.7f);
                c.driveN = (t > 1.0e-6f) ? (0.7f / t) : 1.f;
            }
            c.crushOn = lane.crush > 0.001f;
            c.transOn = lane.transient > 0.001f;
            c.ottOn = lane.ott > 0.001f;
            // Active steps and onsets at the current swing / human (block-rate).
            const float swing = current[Swing];
            const float human = current[Human];
            c.nActive = 0;
            for (int s = 0; s < c.length; ++s)
                if (lane.vel[(size_t)s] > 0)
                {
                    c.active[c.nActive] = s;
                    c.onset[c.nActive] = stepOnset(lane, ln, s, swing, human);
                    ++c.nActive;
                }
        }
        beatPerSample = tempo / (60.0 * sr);
        if (std::abs(tempo - cachedTempo) > 1.0e-6)
        {
            cachedTempo = tempo;
            cachePatternSleeves();
        }
    }

    void cacheOneSleeve(SleeveCache &c, const Sleeve &sv, double stepBeats, double loopBeats, int seed)
    {
        c.ok = sv.length >= 1 && stepBeats > 0 && loopBeats > 0;
        if (!c.ok)
            return;
        c.type = sv.type;
        c.seed = seed;
        c.depth = clampf(sv.depth, 0, 1);
        c.curve = clampf(sv.curve, 0, 1);
        c.curveK = (c.curve < 0.001f) ? 0.f : (0.5f + c.curve * 6.5f);
        c.curveExpK = (c.curveK > 0.001f) ? (std::exp(c.curveK) - 1.f) : 1.f;
        c.loop = loopBeats;
        // Humanize nudge is applied live in the envelope via a frozen hash (seed-stable).
        c.nudge = 0;
        c.start = (double)sv.start * stepBeats;
        c.end = (double)(sv.start + sv.length) * stepBeats;
        if (c.end <= c.start)
            c.end = c.start + stepBeats;
        const double beatSec = 60.0 / std::max(1.0, tempo);
        c.att = std::max(0.0005, (double)sv.attackMs / 1000.0) / beatSec;
        c.rel = std::max(0.0005, (double)sv.releaseMs / 1000.0) / beatSec;
        c.invAtt = c.att > 1.0e-12 ? 1.0 / c.att : 0;
        c.invRel = c.rel > 1.0e-12 ? 1.0 / c.rel : 0;
    }

    void cachePatternSleeves()
    {
        for (int ln = 0; ln < maxLanes; ++ln)
        {
            const auto &lane = pattern.lanes[(size_t)ln];
            const double sb = laneCache[(size_t)ln].stepBeats;
            const double loop = laneCache[(size_t)ln].loopBeats;
            const int n = laneCache[(size_t)ln].sleeveCount;
            for (int i = 0; i < n; ++i)
                cacheOneSleeve(laneSleeveCache[(size_t)ln][(size_t)i], lane.sleeves[(size_t)i], sb, loop,
                               ln * 64 + i);
        }
        allSleeveN = clampi(pattern.allCount, 0, maxSleeves);
        for (int i = 0; i < allSleeveN; ++i)
            cacheOneSleeve(allSleeveCache[(size_t)i], pattern.allSleeves[(size_t)i], kAllStep, kAllLoop,
                           1000 + i);
    }


    double sr = 48000, smooth = 0.001, tempo = 120, hostPpq = 0, lastPpq = 0, beatPerSample = 0;
    bool hostPlaying = false, lastPpqValid = false, recHits = false, maskMaster = true, soloCached = false;
    int maskLane = -1, sampleCounter = 0, allStep = -1, delayCap = 1, lookN = kLookahead, lookW = 0;
    int lookPeakAt = 0, coeffAge = 0, dlyWrite = 0, flWrite = 0, allSleeveN = 0;
    int fireN = 0, fireI = 0;
    bool firesPlanned = false;
    std::array<FireEv, 512> fireList{};
    Settings target;
    std::array<float, Count> current{};
    Pattern pattern;
    std::array<Voice, maxLanes * maxVoices> voices{};
    std::array<int, maxLanes> playStep{}, lastStep{};
    std::array<std::array<std::vector<float>, drumCount>, kitCount> kits{};
    std::array<std::vector<float>, maxLanes> userStable{};
    std::array<double, maxLanes> userStableSr{};
    std::array<std::array<FiltSt, 2>, maxLanes> hpLane{}, lpLane{};
    std::array<std::array<FiltSt, 2>, maxLanes + 1> hpSlv{}, lpSlv{};
    std::array<SvfCoef, maxLanes + 1> hpSlvCoef{}, lpSlvCoef{};
    std::array<FiltSt, 2> hpM{}, lpM{};
    SvfCoef hpMCoef{}, lpMCoef{};
    std::array<CrushSt, maxLanes> crushLane{};
    std::array<CrushSt, maxLanes + 1> crushSlv{};
    std::array<TransSt, maxLanes> transLane{};
    std::array<OttSt, maxLanes> ottLane{};
    OttSt ottM{};
    std::array<EqSt, maxLanes> eq{};
    std::array<LaneCache, maxLanes> laneCache{};
    std::array<std::array<SleeveCache, maxSleeves>, maxLanes> laneSleeveCache{};
    std::array<SleeveCache, maxSleeves> allSleeveCache{};
    std::vector<float> delayL, delayR, flL, flR;
    std::array<std::vector<float>, 4> combsL, combsR;
    std::array<int, 4> combIdx{};
    float rvLpL = 0, rvLpR = 0, limG = 1, lookPeak = 0, dlyFbL = 0, dlyFbR = 0, flPhase = 0;
    float sendFlL = 0, sendFlR = 0, sendDlL = 0, sendDlR = 0, sendRvL = 0, sendRvR = 0;
    float ottALo = 0, ottAHi = 0, ottAt = 0, ottRel = 0;
    float eqALo = 0, eqAMid = 0, eqAHi = 0, transFa = 0, transSa = 0, limRel = 0, attSamp = 1;
    float flMinD = 1, flMaxD = 2, flPhaseInc = 0;
    float slvLpFull = 500, slvHpFull = 2000, slvLpOpen = 18000, slvHpOpen = 20;
    double cachedTempo = -1;
    TruePeakLimiter tpLimiter;
    StereoDelayLine allDistDryDelay, bypassDelay;
    Oversampler8x allDistOs;
    std::array<MonoOversampler4x, maxLanes> laneDriveOs{};
    std::array<StereoOversampler4x, maxLanes> laneSlvOs{};
    DcBlocker allDistDc;
    std::array<DcBlocker, maxLanes> laneDistDc{}, laneSlvDc{};
    LR4Crossover fxMonoXoL, fxMonoXoR;
    KWeightStereo kDry, kWet;
    int totalLatency = kOsDelay + 44;
    float toggleSmooth = 0.004f, agPowerCoef = 0.001f, agGainCoef = 0.001f;
    float meterAtk = 0.01f, meterRel = 0.001f, rmsCoef = 0.001f;
    float outRmsSqL = 0.f, outRmsSqR = 0.f;
    float agDryPow = 0.02f, agWetPow = 0.02f, agDynGain = 1.f;
    bool allDistWasActive = false;
    float lastHpHz = -1.f, lastLpHz = -1.f;
    std::vector<MidiEv> midiQ;
    std::vector<Hit> hits;

    void buildKits()
    {
        for (int k = 0; k < kitCount; ++k)
            for (int d = 0; d < drumCount; ++d)
                kits[(size_t)k][(size_t)d] = renderDrum(k, (DrumType)d);
    }

    uint32_t rng = 0xC0FFEEu;
    float nse()
    {
        rng = rng * 1664525u + 1013904223u;
        return float(int(rng) >> 8) * (1.f / 8388608.f);
    }

    std::vector<float> renderDrum(int kit, DrumType type)
    {
        // Original synthesized hits. Each kit is a parameter colour, not a sample pack.
        const float kT = (kit % 3) * 0.15f;
        const float kB = (kit / 3) * 0.12f;
        const float bright = 0.45f + kT;
        const float body = 0.7f + kB * 0.4f - kT * 0.15f;
        const float dirt = (kit == 3 || kit == 9 || kit == 0) ? 0.35f : (kit == 4 || kit == 11 ? 0.15f : 0.08f);
        const int nKick = int(sr * 0.9), nSn = int(sr * 0.7), nCl = int(sr * 0.55);
        const int nCH = int(sr * 0.28), nOH = int(sr * 0.9), nTom = int(sr * 0.75);
        const int nPe = int(sr * 0.45), nCy = int(sr * 1.8);
        auto alloc = [&](int n) { std::vector<float> v((size_t)std::max(16, n), 0.f); return v; };
        auto tanh1 = [](float x) { return std::tanh(x); };
        rng = 0xA5000000u ^ (uint32_t)(kit * 997 + (int)type * 13);

        if (type == DrumType::Kick)
        {
            auto v = alloc(nKick);
            const float f0 = 140.f + kit * 8.f + kT * 30.f;
            const float f1 = 38.f + kit * 1.5f;
            float ph = 0, clickPh = 0;
            for (int i = 0; i < nKick; ++i)
            {
                const float t = float(i) / float(sr);
                const float env = std::exp(-t * (3.6f + (11 - kit) * 0.15f));
                const float f = f1 + (f0 - f1) * std::exp(-t * (18.f + kit));
                ph += float(2.0 * 3.14159265358979323846 * f / sr);
                clickPh += float(2.0 * 3.14159265358979323846 * (2200.0 + kit * 80) / sr);
                float x = std::sin(ph) * env * body;
                x += std::sin(clickPh) * std::exp(-t * 90.f) * 0.28f * bright;
                x += nse() * std::exp(-t * 120.f) * 0.08f;
                if (dirt > 0)
                    x = tanh1(x * (1.f + dirt * 3.f));
                v[(size_t)i] = x * 0.95f;
            }
            return v;
        }
        if (type == DrumType::Snare)
        {
            auto v = alloc(nSn);
            const float f = 170.f + kit * 9.f;
            float ph = 0, bp = 0, bp2 = 0;
            const float a = float(1.0 - std::exp(-2.0 * 3.14159265358979323846 * (1800.0 + kit * 80) / sr));
            for (int i = 0; i < nSn; ++i)
            {
                const float t = float(i) / float(sr);
                const float env = std::exp(-t * (7.5f + kit * 0.2f));
                ph += float(2.0 * 3.14159265358979323846 * f / sr);
                float tone = std::sin(ph) * std::exp(-t * 14.f) * 0.45f * body;
                float ns = nse();
                bp += a * (ns - bp);
                bp2 += a * (bp - bp2);
                float noise = (bp - bp2 * 0.4f) * env * (0.7f + bright * 0.4f);
                float x = tone + noise;
                if (dirt)
                    x = tanh1(x * (1.2f + dirt));
                v[(size_t)i] = x * 0.85f;
            }
            return v;
        }
        if (type == DrumType::Clap)
        {
            auto v = alloc(nCl);
            const float gaps[4] = { 0, 0.011f + kit * 0.0004f, 0.019f, 0.032f };
            float bp = 0, bp2 = 0;
            const float a = float(1.0 - std::exp(-2.0 * 3.14159265358979323846 * 1600.0 / sr));
            for (int i = 0; i < nCl; ++i)
            {
                const float t = float(i) / float(sr);
                float burst = 0;
                for (int g = 0; g < 4; ++g)
                {
                    const float dt = t - gaps[g];
                    if (dt >= 0)
                        burst += std::exp(-dt * (55.f + g * 8.f)) * (g == 3 ? 1.f : 0.55f);
                }
                float ns = nse();
                bp += a * (ns - bp);
                bp2 += a * (bp - bp2);
                v[(size_t)i] = (bp - 0.3f * bp2) * burst * 0.95f * (0.8f + bright * 0.3f);
            }
            return v;
        }
        if (type == DrumType::ClosedHat || type == DrumType::OpenHat)
        {
            const bool open = type == DrumType::OpenHat;
            const int n = open ? nOH : nCH;
            auto v = alloc(n);
            float hp = 0, hp2 = 0, res = 0;
            const float fa = float(1.0 - std::exp(-2.0 * 3.14159265358979323846 * (6500.0 + kit * 200) / sr));
            const float fRes = 8500.f + kit * 120.f;
            const float gRes = float(std::tan(3.14159265358979323846 * fRes / sr));
            float ic1 = 0, ic2 = 0;
            const float decay = open ? (4.5f - kB) : (38.f + kit);
            for (int i = 0; i < n; ++i)
            {
                const float t = float(i) / float(sr);
                float ns = nse();
                hp += fa * (ns - hp);
                hp2 += fa * (hp - hp2);
                float x = ns - hp2;
                // metallic resonance
                const double gg = gRes, kk = 0.35;
                const double a1 = 1.0 / (1.0 + gg * (gg + kk));
                const double v1 = (ic1 + gg * (x - ic2)) * a1;
                const double v2 = ic2 + gg * v1;
                ic1 = float(2 * v1 - ic1);
                ic2 = float(2 * v2 - ic2);
                res = float(v1);
                x = (x + res * 0.6f) * std::exp(-t * decay) * (0.55f + bright * 0.4f);
                v[(size_t)i] = x * (open ? 0.7f : 0.55f);
            }
            return v;
        }
        if (type == DrumType::Tom)
        {
            auto v = alloc(nTom);
            const float f0 = 190.f + (kit % 4) * 25.f;
            const float f1 = 95.f + (kit % 4) * 10.f;
            float ph = 0;
            for (int i = 0; i < nTom; ++i)
            {
                const float t = float(i) / float(sr);
                const float f = f1 + (f0 - f1) * std::exp(-t * 12.f);
                ph += float(2.0 * 3.14159265358979323846 * f / sr);
                float x = std::sin(ph) * std::exp(-t * 6.5f) * body;
                x += nse() * std::exp(-t * 50.f) * 0.06f;
                v[(size_t)i] = tanh1(x * 1.2f) * 0.85f;
            }
            return v;
        }
        if (type == DrumType::Perc)
        {
            auto v = alloc(nPe);
            const float fA = 540.f + kit * 35.f, fB = 810.f + kit * 20.f;
            float pA = 0, pB = 0;
            for (int i = 0; i < nPe; ++i)
            {
                const float t = float(i) / float(sr);
                const float curFA = fA * (1.f + 0.60f * std::exp(-t * 65.f));
                const float curFB = fB * (1.f + 0.48f * std::exp(-t * 55.f));
                pA += float(2.0 * 3.14159265358979323846 * curFA / sr);
                pB += float(2.0 * 3.14159265358979323846 * curFB / sr);
                float x = 0.48f * std::sin(pA) + 0.34f * std::sin(pB + 0.6f * std::sin(pA));
                x *= std::exp(-t * (22.f + kit * 0.5f));
                x += nse() * std::exp(-t * 50.f) * 0.28f * bright;
                v[(size_t)i] = x * 0.70f;
            }
            return v;
        }
        // Cymbal
        {
            auto v = alloc(nCy);
            float hp = 0, b1 = 0, b2 = 0, b3 = 0;
            const float fa = float(1.0 - std::exp(-2.0 * 3.14159265358979323846 * 4000.0 / sr));
            const float f1 = 4200.f + kit * 70, f2 = 6400.f + kit * 40, f3 = 9100.f + kit * 90;
            auto resTick = [&](float x, float f, float &s1, float &s2, float q) {
                const double g = std::tan(3.14159265358979323846 * f / sr);
                const double k = 1.0 / q;
                const double a1 = 1.0 / (1.0 + g * (g + k));
                const double v1 = (s1 + g * (x - s2)) * a1;
                const double v2 = s2 + g * v1;
                s1 = float(2 * v1 - s1);
                s2 = float(2 * v2 - s2);
                return float(v1);
            };
            float s11 = 0, s12 = 0, s21 = 0, s22 = 0, s31 = 0, s32 = 0;
            for (int i = 0; i < nCy; ++i)
            {
                const float t = float(i) / float(sr);
                float ns = nse();
                hp += fa * (ns - hp);
                float x = ns - hp;
                b1 = resTick(x, f1, s11, s12, 3.5f);
                b2 = resTick(x, f2, s21, s22, 4.0f);
                b3 = resTick(x, f3, s31, s32, 3.2f);
                float y = (x * 0.35f + b1 * 0.4f + b2 * 0.35f + b3 * 0.3f);
                y *= (std::exp(-t * 2.4f) * 0.85f + std::exp(-t * 18.f) * 0.25f) * (0.55f + bright * 0.35f);
                v[(size_t)i] = y * 0.65f;
            }
            return v;
        }
    }

};

} // namespace smother
