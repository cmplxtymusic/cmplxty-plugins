#pragma once
#include "Parameters.h"
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#if defined(__SSE__) || defined(__x86_64__) || defined(_M_X64) || defined(_M_IX86)
#include <xmmintrin.h>
#define RIGGED_HAS_FTZ 1
#if defined(__SSE2__) || defined(_M_X64) || defined(__x86_64__)
#define RIGGED_HAS_DAZ 1
#else
#define RIGGED_HAS_DAZ 0
#endif
#else
#define RIGGED_HAS_FTZ 0
#define RIGGED_HAS_DAZ 0
#endif

namespace rigged
{
struct FlushDenormals
{
#if RIGGED_HAS_FTZ
    unsigned int saved;
    FlushDenormals() noexcept
    {
        saved = _mm_getcsr();
        unsigned int m = saved | 0x8000; // FTZ
#if RIGGED_HAS_DAZ
        m |= 0x0040; // DAZ
#endif
        _mm_setcsr(m);
    }
    ~FlushDenormals() noexcept { _mm_setcsr(saved); }
#else
    FlushDenormals() noexcept {}
#endif
};

// Simple integer-sample stereo delay line for exact PDC & dry/wet alignment.
struct StereoDelayLine
{
    std::vector<float> bufL, bufR;
    int cap = 1, writeIdx = 0, delaySamples = 0;

    void prepare(int maxDelay)
    {
        delaySamples = std::max(0, maxDelay);
        cap = std::max(delaySamples + 8, 16);
        bufL.assign((size_t)cap, 0.f);
        bufR.assign((size_t)cap, 0.f);
        writeIdx = 0;
    }

    void reset()
    {
        std::fill(bufL.begin(), bufL.end(), 0.f);
        std::fill(bufR.begin(), bufR.end(), 0.f);
        writeIdx = 0;
    }

    inline void processSample(float inL, float inR, float &outL, float &outR) noexcept
    {
        if (delaySamples <= 0)
        {
            outL = inL;
            outR = inR;
            return;
        }
        bufL[(size_t)writeIdx] = inL;
        bufR[(size_t)writeIdx] = inR;
        int readIdx = writeIdx - delaySamples;
        if (readIdx < 0)
            readIdx += cap;
        outL = bufL[(size_t)readIdx];
        outR = bufR[(size_t)readIdx];
        if (++writeIdx >= cap)
            writeIdx = 0;
    }
};

// 1st-order 15 Hz DC-blocking HPF (stereo).
struct DcBlocker
{
    float r = 0.998f;
    float x1L = 0, y1L = 0, x1R = 0, y1R = 0;

    void prepare(double sr, double hz = 15.0)
    {
        r = clampf(float(1.0 - (2.0 * kPiD * hz / std::max(sr, 1000.0))), 0.90f, 0.9999f);
        reset();
    }

    void reset() { x1L = y1L = x1R = y1R = 0; }

    inline void process(float &l, float &rCh) noexcept
    {
        const float yL = l - x1L + r * y1L;
        x1L = l;
        y1L = yL;
        l = yL;
        const float yR = rCh - x1R + r * y1R;
        x1R = rCh;
        y1R = yR;
        rCh = yR;
    }
};

// 2nd-order biquad (Direct Form II Transposed) for Butterworth / LR4 crossovers and HPFs.
struct Biquad
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1 = 0, z2 = 0;

    void reset() { z1 = z2 = 0; }

    void setLowpass(double sr, double fc, double q = 0.7071067811865476)
    {
        const double w0 = 2.0 * kPiD * clampf((float)fc, 10.f, (float)(sr * 0.45)) / sr;
        const double c = std::cos(w0), s = std::sin(w0);
        const double alpha = s / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = float((1.0 - c) * 0.5 / a0);
        b1 = float((1.0 - c) / a0);
        b2 = b0;
        a1 = float((-2.0 * c) / a0);
        a2 = float((1.0 - alpha) / a0);
    }

    void setHighpass(double sr, double fc, double q = 0.7071067811865476)
    {
        const double w0 = 2.0 * kPiD * clampf((float)fc, 10.f, (float)(sr * 0.45)) / sr;
        const double c = std::cos(w0), s = std::sin(w0);
        const double alpha = s / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = float((1.0 + c) * 0.5 / a0);
        b1 = float(-(1.0 + c) / a0);
        b2 = b0;
        a1 = float((-2.0 * c) / a0);
        a2 = float((1.0 - alpha) / a0);
    }

    void setHighShelf(double sr, double fc, double gainDb, double slope = 0.70710678)
    {
        const double A = std::pow(10.0, gainDb / 40.0);
        const double w0 = 2.0 * kPiD * clampf((float)fc, 20.f, (float)(sr * 0.45)) / sr;
        const double c = std::cos(w0), s = std::sin(w0);
        const double alpha = s / (2.0 * slope);
        const double sq = 2.0 * std::sqrt(A) * alpha;
        const double a0 = (A + 1.0) - (A - 1.0) * c + sq;
        b0 = float((A * ((A + 1.0) + (A - 1.0) * c + sq)) / a0);
        b1 = float((-2.0 * A * ((A - 1.0) + (A + 1.0) * c)) / a0);
        b2 = float((A * ((A + 1.0) + (A - 1.0) * c - sq)) / a0);
        a1 = float((2.0 * ((A - 1.0) - (A + 1.0) * c)) / a0);
        a2 = float(((A + 1.0) - (A - 1.0) * c - sq) / a0);
    }

    inline float process(float x) noexcept
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// Linkwitz-Riley 4th-order (LR4) crossover pair: LP4 + HP4 sums to exact 0 dB flat allpass.
struct LR4Crossover
{
    Biquad lp1, lp2, hp1, hp2;

    void prepare(double sr, double fc)
    {
        lp1.setLowpass(sr, fc);
        lp2.setLowpass(sr, fc);
        hp1.setHighpass(sr, fc);
        hp2.setHighpass(sr, fc);
        reset();
    }

    void reset()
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
// Passband: 0.05 dB flat to 19.5 kHz @ 48 kHz; Stopband: -44 dB @ 25 kHz, -80 dB @ >= 30 kHz
struct EllipAntiAlias
{
    static constexpr int kSections = 4;
    static constexpr double kSos[kSections][5] = {
        { 0.000185728034525, 0.000010185690855, 0.000185728034525, -1.736403586266147, 0.759058286858818 },
        { 1.000000000000000, -1.501438592118626, 1.000000000000000, -1.770197714091611, 0.822330256689996 },
        { 1.000000000000000, -1.732722176838095, 1.000000000000000, -1.815775521483007, 0.901681310625034 },
        { 1.000000000000000, -1.788835878197781, 1.000000000000000, -1.862923008236820, 0.969378467715247 },
    };
    double z1[2][kSections]{}, z2[2][kSections]{};

    void reset()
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

// 8x Oversampled Lookahead True-Peak Safety Limiter (strictly <= -1.0 dBTP when engaged).
// Constant latency = lookaheadSamples even when bypassed/off.
struct TruePeakLimiter
{
    static constexpr int kPhases = 8;
    static constexpr int kTaps = 16;

    float fir[kPhases][kTaps]{};
    float histL[kTaps]{}, histR[kTaps]{};
    int histIdx = 0;

    StereoDelayLine audioDelay;
    std::vector<float> holdRing, avgRing;
    int holdLen = 34, avgLen = 32, lookahead = 36;
    int holdIdx = 0, avgIdx = 0;
    double avgSum = 32.0;
    float gRel = 1.f;
    float relCoef = 0.001f;
    float safeCeiling = 0.886136f; // -1.05 dBTP (0.05 dB safety margin below -1.0 dBTP)
    float lastGrDb = 0.f;

    static double besselI0(double x)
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

    void buildPolyphaseSinc()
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
        // Lookahead = ~0.92 ms (44 samples @ 48 kHz, matching 7.5-sample 16-tap FIR + 36-sample smooth ramp)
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

    void reset()
    {
        std::memset(histL, 0, sizeof(histL));
        std::memset(histR, 0, sizeof(histR));
        histIdx = 0;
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
        // Always advance audio lookahead delay (constant latency even when limiter is OFF).
        float dL = 0, dR = 0;
        audioDelay.processSample(inL, inR, dL, dR);

        // Push into 8-tap FIR history
        histL[histIdx] = inL;
        histR[histIdx] = inR;

        // 8x polyphase true-peak detection
        float tp = std::max(std::abs(inL), std::abs(inR));
        if (limMix > 1.0e-4f)
        {
            for (int p = 0; p < kPhases; ++p)
            {
                float yL = 0, yR = 0;
                int idx = histIdx;
                for (int k = 0; k < kTaps; ++k)
                {
                    const float c = fir[p][k];
                    yL += c * histL[idx];
                    yR += c * histR[idx];
                    if (--idx < 0)
                        idx = kTaps - 1;
                }
                tp = std::max(tp, std::max(std::abs(yL), std::abs(yR)));
            }
        }
        if (++histIdx >= kTaps)
            histIdx = 0;

        const float reqGain = (tp > safeCeiling) ? (safeCeiling / tp) : 1.f;

        // Sliding window minimum over holdLen
        holdRing[(size_t)holdIdx] = reqGain;
        if (++holdIdx >= holdLen)
            holdIdx = 0;
        float gMin = 1.f;
        for (int i = 0; i < holdLen; ++i)
            if (holdRing[(size_t)i] < gMin)
                gMin = holdRing[(size_t)i];

        // Instant attack, 65 ms release
        gRel = (gMin < gRel) ? gMin : (gRel + relCoef * (gMin - gRel));

        // Moving average over avgLen for smooth lookahead ramp-down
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

// Modulated 8-channel Hadamard FDN Reverb with >= 180 Hz input/wet HPF and zero resonant spikes.
struct ModulatedFdnReverb
{
    static constexpr int kN = 8;
    static constexpr int kBaseDelays[kN] = { 1103, 1307, 1511, 1733, 1987, 2239, 2503, 2797 };
    static constexpr float kLfoRates[kN] = { 0.31f, 0.43f, 0.53f, 0.61f, 0.71f, 0.79f, 0.89f, 0.97f };
    static constexpr int kDiffBase[2] = { 149, 211 };

    double sr = 48000.0;
    std::array<std::vector<float>, kN> buf{};
    std::array<int, kN> cap{}, writeIdx{}, baseLen{};
    std::array<float, kN> dampSt{};
    std::array<double, kN> lfoPhase{};
    float lfoDepth = 6.5f;

    std::array<std::vector<float>, 2> diffL{}, diffR{};
    std::array<int, 2> diffLen{}, diffIdx{};

    Biquad inHpL, inHpR, outHpL, outHpR;

    void prepare(double rate)
    {
        sr = rate > 100.0 ? rate : 48000.0;
        const double scale = sr / 48000.0;
        lfoDepth = float(6.5 * scale);
        for (int i = 0; i < kN; ++i)
        {
            baseLen[i] = std::max(32, (int)std::lround(kBaseDelays[i] * scale));
            cap[i] = baseLen[i] + (int)std::ceil(lfoDepth * 2.0f) + 16;
            buf[i].assign((size_t)cap[i], 0.f);
            writeIdx[i] = 0;
            dampSt[i] = 0.f;
            lfoPhase[i] = double(i) * (2.0 * kPiD / double(kN));
        }
        for (int i = 0; i < 2; ++i)
        {
            diffLen[i] = std::max(16, (int)std::lround(kDiffBase[i] * scale));
            diffL[i].assign((size_t)diffLen[i], 0.f);
            diffR[i].assign((size_t)diffLen[i], 0.f);
            diffIdx[i] = 0;
        }
        inHpL.setHighpass(sr, 180.0);
        inHpR.setHighpass(sr, 180.0);
        outHpL.setHighpass(sr, 180.0);
        outHpR.setHighpass(sr, 180.0);
        reset();
    }

    void reset()
    {
        for (int i = 0; i < kN; ++i)
        {
            std::fill(buf[i].begin(), buf[i].end(), 0.f);
            writeIdx[i] = 0;
            dampSt[i] = 0.f;
            lfoPhase[i] = double(i) * (2.0 * kPiD / double(kN));
        }
        for (int i = 0; i < 2; ++i)
        {
            std::fill(diffL[i].begin(), diffL[i].end(), 0.f);
            std::fill(diffR[i].begin(), diffR[i].end(), 0.f);
            diffIdx[i] = 0;
        }
        inHpL.reset();
        inHpR.reset();
        outHpL.reset();
        outHpR.reset();
    }

    inline void process(float &l, float &r, float size, float damp, float mix) noexcept
    {
        // Highpass send at 180 Hz; preserve dry sub < 180 Hz cleanly.
        const float hiL = inHpL.process(l);
        const float hiR = inHpR.process(r);
        const float subL = l - hiL;
        const float subR = r - hiR;

        // 2-stage stereo input allpass diffuser
        float dL = hiL, dR = hiR;
        for (int s = 0; s < 2; ++s)
        {
            const int n = diffLen[s];
            const int j = diffIdx[s];
            const float g = 0.5f;
            const float bL = diffL[s][(size_t)j], bR = diffR[s][(size_t)j];
            const float tL = dL + g * bL, tR = dR + g * bR;
            diffL[s][(size_t)j] = tL;
            diffR[s][(size_t)j] = tR;
            dL = bL - g * tL;
            dR = bR - g * tR;
            if (++diffIdx[s] >= n)
                diffIdx[s] = 0;
        }

        // Read modulated 8-channel FDN outputs
        const float fb = 0.35f + 0.51f * clampf(size, 0.f, 1.f); // 0.35..0.86
        const float lpHz = 12000.f - clampf(damp, 0.f, 1.f) * 10200.f; // 12 kHz .. 1.8 kHz
        const float lpC = onePole(1.0 / (2.0 * kPiD * (double)lpHz), sr);

        float v[kN];
        for (int i = 0; i < kN; ++i)
        {
            lfoPhase[i] += 2.0 * kPiD * (double)kLfoRates[i] / sr;
            if (lfoPhase[i] > 2.0 * kPiD)
                lfoPhase[i] -= 2.0 * kPiD;
            const float mod = lfoDepth * float(std::sin(lfoPhase[i]));
            const float d = float(baseLen[i]) + mod;
            float idx = float(writeIdx[i]) - d;
            const int c = cap[i];
            while (idx < 0.f)
                idx += float(c);
            const int i0 = int(idx) % c;
            const int i1 = (i0 + 1) % c;
            const float f = idx - float(int(idx));
            float y = buf[i][(size_t)i0] + f * (buf[i][(size_t)i1] - buf[i][(size_t)i0]);
            dampSt[i] += lpC * (y - dampSt[i]);
            v[i] = dampSt[i];
        }

        // Unitary 8x8 Hadamard feedback matrix (energy-preserving, maximally diffusive)
        const float a0 = v[0] + v[1], a1 = v[0] - v[1], a2 = v[2] + v[3], a3 = v[2] - v[3];
        const float a4 = v[4] + v[5], a5 = v[4] - v[5], a6 = v[6] + v[7], a7 = v[6] - v[7];
        const float b0 = a0 + a2, b1 = a1 + a3, b2 = a0 - a2, b3 = a1 - a3;
        const float b4 = a4 + a6, b5 = a5 + a7, b6 = a4 - a6, b7 = a5 - a7;
        constexpr float s8 = 0.3535533905932738f;
        const float u[kN] = {
            (b0 + b4) * s8, (b1 + b5) * s8, (b2 + b6) * s8, (b3 + b7) * s8,
            (b0 - b4) * s8, (b1 - b5) * s8, (b2 - b6) * s8, (b3 - b7) * s8
        };

        // Inject stereo diffused input into FDN channels
        const float inj = 0.35355339f;
        for (int i = 0; i < kN; ++i)
        {
            const float inSig = ((i & 1) == 0 ? dL : dR) * (((i & 2) == 0) ? inj : -inj);
            buf[i][(size_t)writeIdx[i]] = clean(inSig + fb * u[i]);
            if (++writeIdx[i] >= cap[i])
                writeIdx[i] = 0;
        }

        // Stereo wet tap with healthy positive correlation + >= 180 Hz wet return HPF
        const float tapA = 0.38f * (v[0] + v[2] - v[4] + v[6]);
        const float tapB = 0.38f * (v[1] - v[3] + v[5] + v[7]);
        const float monoTap = 0.5f * (tapA + tapB);
        const float diffTap = 0.5f * (tapA - tapB);
        const float rawWetL = monoTap * 1.15f + diffTap * 0.55f;
        const float rawWetR = monoTap * 1.15f - diffTap * 0.55f;
        const float wetL = outHpL.process(rawWetL);
        const float wetR = outHpR.process(rawWetR);

        // Preserve sub < 180 Hz cleanly unless mix approaches 100% wet (0.8..1.0)
        const float subKeep = mix <= 0.8f ? 1.f : clampf((1.f - mix) * 5.f, 0.f, 1.f);
        l = subL * subKeep + hiL * (1.f - mix) + wetL * mix;
        r = subR * subKeep + hiR * (1.f - mix) + wetR * mix;
    }
};

class Engine
{
  public:
    static constexpr int kChunk = 64;
    static constexpr int kScopeSize = 256;

    Engine() = default;
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    void prepare(double rate, int /*maxBlock*/)
    {
        FlushDenormals fz;
        sr = rate > 100.0 ? rate : 48000.0;
        smooth = onePole(0.015, sr);
        matchSmooth = onePole(0.40, sr);
        matchFast = onePole(0.060, sr);
        bypassSmooth = onePole(0.006, sr);
        meterAtk = onePole(0.005, sr);
        meterRel = onePole(0.180, sr);
        rmsCoef = onePole(0.100, sr);
        wdthEnvCoef = onePole(0.050, sr);

        const int dly = (int)std::max(sr * 2.2, 4096.0);
        delayL.assign((size_t)dly, 0.f);
        delayR.assign((size_t)dly, 0.f);
        delayCap = dly;
        dlyWrite = 0;

        const int ch = (int)std::max(sr * 0.08, 256.0);
        chorL.assign((size_t)ch, 0.f);
        chorR.assign((size_t)ch, 0.f);
        chorCap = ch;
        chorWrite = 0;

        // 8x minimum-phase polyphase IIR oversampling for Drive (zero pre-ringing, > 90 dB stopband)
        drvOs = std::make_unique<juce::dsp::Oversampling<float>>(
            2, 3, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true);
        drvOs->initProcessing((size_t)kChunk);
        dryOs = std::make_unique<juce::dsp::Oversampling<float>>(
            2, 3, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true);
        dryOs->initProcessing((size_t)kChunk);

        osLatency = std::max(1, (int)std::lround(drvOs->getLatencyInSamples())) + 3;
        ringSubHpL.setHighpass(sr, 250.0, 0.5);
        ringSubHpR.setHighpass(sr, 250.0, 0.5);
        ringSubHpL2.setHighpass(sr, 250.0, 0.5);
        ringSubHpR2.setHighpass(sr, 250.0, 0.5);

        // True-peak lookahead limiter
        tpLimiter.prepare(sr);
        totalLatency = osLatency + tpLimiter.lookahead;

        // Exact integer delay lines for PDC & dry/wet alignment
        wetOsAlign.prepare(osLatency);
        dryOsAlign.prepare(osLatency);
        bypassDelay.prepare(totalLatency);

        // DC blockers (15 Hz HPF) post-Drive, post-Crush, post-Ring
        drvDc.prepare(sr, 15.0);
        crshDc.prepare(sr, 15.0);
        ringDc.prepare(sr, 15.0);

        // Width LR4 bass-mono crossover at 140 Hz
        wdthMidXo.prepare(sr, 140.0);
        wdthSideXo.prepare(sr, 140.0);

        // Modulated 8-channel FDN reverb
        fdnReverb.prepare(sr);

        for (int i = 0; i < Count; ++i)
            cur.v[(size_t)i] = sm.v[(size_t)i] = definitions[(size_t)i].initial;

        setupKWeight();
        reset();
    }

    int getLatencySamples() const noexcept { return totalLatency; }

    void reset()
    {
        resetFxState();
        makeup = 1.f;
        inEnv = 1.0e-16f;
        wetEnv = 1.0e-16f;
        sm = cur;
        updateCoeffsFrom(sm);
        bypassGain = sm[Bypass] >= 0.5f ? 0.f : 1.f;
        reductionDb = 0.f;
        makeupDb = 0.f;
        meter = 0.f;
        compGrDb = 0.f;
        inPeakL = inPeakR = inRmsL = inRmsR = 0.f;
        outPeakL = outPeakR = outRmsL = outRmsR = 0.f;
        inSqL = inSqR = outSqL = outSqR = 0.f;
        scopePos = 0;
        std::fill(scopeOut.begin(), scopeOut.end(), 0.f);
        std::fill(scopeDry.begin(), scopeDry.end(), 0.f);
    }

    void set(const Settings &s) { cur = s; }

    void snap()
    {
        sm = cur;
        updateCoeffsFrom(sm);
        dlyTime = 0.f;
        makeup = 1.f;
        inEnv = wetEnv = 1.0e-16f;
        bypassGain = sm[Bypass] >= 0.5f ? 0.f : 1.f;
    }

    void setTempo(double bpm, bool playing = false, double ppq = 0)
    {
        tempo = clampf((float)bpm, 20.f, 300.f);
        hostPlaying = playing;
        hostPpq = ppq;
    }

    void process(float *left, float *right, int n) noexcept
    {
        FlushDenormals fz;
        if (n <= 0 || left == nullptr)
            return;
        const bool mono = (right == nullptr);

        int offset = 0;
        while (offset < n)
        {
            const int m = std::min(kChunk, n - offset);
            processChunk(left + offset, mono ? nullptr : (right + offset), m);
            offset += m;
        }
    }

    // Telemetry & visual feedback
    float reductionDb = 0, makeupDb = 0, meter = 0, compGrDb = 0;
    float inPeakL = 0, inPeakR = 0, inRmsL = 0, inRmsR = 0;
    float outPeakL = 0, outPeakR = 0, outRmsL = 0, outRmsR = 0;
    std::array<float, kScopeSize> scopeOut{};
    std::array<float, kScopeSize> scopeDry{};
    int scopePos = 0;

    Settings sm; // smoothed (test-visible)

  private:
    struct FiltSt
    {
        float ic1 = 0, ic2 = 0;
    };
    struct SvfCoef
    {
        float g = 0, k = 1.41421356f, a1 = 0;
        int mode = 0;
        bool on = false;
    };
    struct KwSt
    {
        float z1 = 0, z2 = 0, y1 = 0, y2 = 0;
        float r1 = 0, r2 = 0, q1 = 0, q2 = 0;
    };

    Settings cur;
    std::array<Settings, kChunk> smChunk{};
    double sr = 48000.0;
    float smooth = 0.001f, matchSmooth = 0.001f, matchFast = 0.01f, bypassSmooth = 0.01f;
    float meterAtk = 0.01f, meterRel = 0.001f, rmsCoef = 0.001f, wdthEnvCoef = 0.001f;
    float tempo = 120.f, hostPpq = 0.f;
    bool hostPlaying = false;
    unsigned age = 0;
    float makeup = 1.f, inEnv = 1.0e-16f, wetEnv = 1.0e-16f, bypassGain = 1.f;
    float inSqL = 0, inSqR = 0, outSqL = 0, outSqR = 0;

    int osLatency = 2;
    int totalLatency = 38;
    std::unique_ptr<juce::dsp::Oversampling<float>> drvOs;
    std::unique_ptr<juce::dsp::Oversampling<float>> dryOs;
    EllipAntiAlias drvEllip, dryEllip;
    Biquad ringSubHpL, ringSubHpR, ringSubHpL2, ringSubHpR2;
    StereoDelayLine wetOsAlign, dryOsAlign, bypassDelay;
    TruePeakLimiter tpLimiter;

    // Scratch chunk buffers (no heap alloc in process)
    float inBufL[kChunk]{}, inBufR[kChunk]{};
    float dryBufL[kChunk]{}, dryBufR[kChunk]{};
    float wetBufL[kChunk]{}, wetBufR[kChunk]{};
    float bypBufL[kChunk]{}, bypBufR[kChunk]{};
    float bypGainBuf[kChunk]{};

    // Filter
    std::array<FiltSt, 2> fltSt{};
    SvfCoef fltCoef{};

    // Drive
    float drvLp[2]{};
    Biquad drvShelf[2]{};
    float drvLastTone = -1.f;
    DcBlocker drvDc;

    // Crush
    float crushHoldL = 0, crushHoldR = 0;
    int crushLeft = 0;
    DcBlocker crshDc;

    // Ring
    double ringPhase = 0;
    DcBlocker ringDc;

    // Chorus
    std::vector<float> chorL, chorR;
    int chorCap = 0, chorWrite = 0;
    double chorPhase = 0;

    // Phaser
    float phApX[2][6]{}, phApY[2][6]{};
    float phFbL = 0, phFbR = 0;
    double phPhase = 0;

    // Delay
    std::vector<float> delayL, delayR;
    int delayCap = 0, dlyWrite = 0;
    float dlyTime = 0, dlyLpL = 0, dlyLpR = 0;

    // Reverb (Modulated 8-channel FDN)
    ModulatedFdnReverb fdnReverb;

    // Comp
    float compEnv = 0;

    // Tremolo
    double tremPhase = 0;

    // Width (LR4 bass-mono + correlation guard)
    LR4Crossover wdthMidXo, wdthSideXo;
    float wdthMEnv = 1.0e-12f, wdthSEnv = 1.0e-12f;

    // K-weight
    float kwB1[3]{}, kwA1[3]{}, kwB2[3]{}, kwA2[3]{};
    KwSt kwIn[2]{}, kwWet[2]{};

    void resetFxState()
    {
        fltSt = {};
        fltCoef = {};
        drvLp[0] = drvLp[1] = 0.f;
        drvShelf[0].reset();
        drvShelf[1].reset();
        drvLastTone = -1.f;
        drvDc.reset();
        crshDc.reset();
        ringDc.reset();
        if (drvOs)
            drvOs->reset();
        if (dryOs)
            dryOs->reset();
        drvEllip.reset();
        dryEllip.reset();
        ringSubHpL.reset();
        ringSubHpR.reset();
        ringSubHpL2.reset();
        ringSubHpR2.reset();
        wetOsAlign.reset();
        dryOsAlign.reset();
        bypassDelay.reset();
        tpLimiter.reset();
        wdthMidXo.reset();
        wdthSideXo.reset();
        wdthMEnv = wdthSEnv = 1.0e-12f;
        crushHoldL = crushHoldR = 0.f;
        crushLeft = 0;
        ringPhase = chorPhase = phPhase = tremPhase = 0.0;
        phFbL = phFbR = 0.f;
        std::memset(phApX, 0, sizeof(phApX));
        std::memset(phApY, 0, sizeof(phApY));
        if (!delayL.empty())
        {
            std::fill(delayL.begin(), delayL.end(), 0.f);
            std::fill(delayR.begin(), delayR.end(), 0.f);
        }
        if (!chorL.empty())
        {
            std::fill(chorL.begin(), chorL.end(), 0.f);
            std::fill(chorR.begin(), chorR.end(), 0.f);
        }
        dlyWrite = chorWrite = 0;
        dlyTime = 0.f;
        dlyLpL = dlyLpR = 0.f;
        fdnReverb.reset();
        compEnv = 0.f;
        kwIn[0] = kwIn[1] = kwWet[0] = kwWet[1] = {};
    }

    void setupKWeight()
    {
        kwB1[0] = 1.53512485958697f;
        kwB1[1] = -2.69169618940638f;
        kwB1[2] = 1.19839281085285f;
        kwA1[0] = 1.f;
        kwA1[1] = -1.69065929318241f;
        kwA1[2] = 0.73248077421585f;
        kwB2[0] = 1.f;
        kwB2[1] = -2.f;
        kwB2[2] = 1.f;
        kwA2[0] = 1.f;
        kwA2[1] = -1.99004745483398f;
        kwA2[2] = 0.99007225036621f;
    }

    float kWeight(float l, float r, KwSt st[2]) noexcept
    {
        auto go = [&](KwSt &s, float x) -> float {
            const float p = kwB1[0] * x + kwB1[1] * s.z1 + kwB1[2] * s.z2 - kwA1[1] * s.y1 - kwA1[2] * s.y2;
            s.z2 = s.z1;
            s.z1 = x;
            s.y2 = s.y1;
            s.y1 = p;
            const float q = kwB2[0] * p + kwB2[1] * s.r1 + kwB2[2] * s.r2 - kwA2[1] * s.q1 - kwA2[2] * s.q2;
            s.r2 = s.r1;
            s.r1 = p;
            s.q2 = s.q1;
            s.q1 = q;
            return q;
        };
        const float a = go(st[0], l);
        const float b = go(st[1], r);
        return std::sqrt(0.5f * (a * a + b * b) + 1.0e-16f);
    }

    void tickSmooth() noexcept
    {
        for (int i = 0; i < Count; ++i)
        {
            if (isLockParam(i) || i == Randomize || i == ReduceMotion)
                sm.v[(size_t)i] = cur.v[(size_t)i];
            else
                sm.v[(size_t)i] += smooth * (cur.v[(size_t)i] - sm.v[(size_t)i]);
        }
        sm.order = cur.order;
    }

    void updateCoeffsFrom(const Settings &s) noexcept
    {
        const float hz = clampf(s[FltCut], 20.f, float(sr * 0.45));
        const float q = clampf(s[FltRes], 0.3f, 12.f);
        makeSvf(fltCoef, hz, q, clampi((int)std::round(s[FltMode]), 0, 2));
    }

    void makeSvf(SvfCoef &c, float hz, float q, int mode) noexcept
    {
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
                return k * v1; // band
            if (mode == 1)
                return x - k * v1 - v2; // high
            return v2;                  // low
        };
        l = go(st[0], l);
        r = go(st[1], r);
    }

    static float readDelay(const std::vector<float> &buf, int cap, int write, float samples) noexcept
    {
        if (cap < 8)
            return 0.f;
        samples = clampf(samples, 1.f, float(cap - 4));
        float idx = float(write) - samples;
        while (idx < 0.f)
            idx += float(cap);
        const int i0 = int(idx) % cap;
        const int i1 = (i0 + 1) % cap;
        const float f = idx - float(int(idx));
        return buf[(size_t)i0] + f * (buf[(size_t)i1] - buf[(size_t)i0]);
    }

    void processChunk(float *left, float *right, int m) noexcept
    {
        const bool mono = (right == nullptr);

        // 1. Capture cleaned input, update input meters, advance bypass delay & per-sample smoothers
        bool allBypassed = true;
        bool driveActive = false;
        bool anyFxActive = false;
        for (int i = 0; i < m; ++i)
        {
            const float l = clean(left[i]);
            const float r = clean(mono ? l : right[i]);
            inBufL[i] = dryBufL[i] = wetBufL[i] = l;
            inBufR[i] = dryBufR[i] = wetBufR[i] = r;

            // Input meters
            const float aL = std::abs(l), aR = std::abs(r);
            inPeakL += (aL > inPeakL ? meterAtk : meterRel) * (aL - inPeakL);
            inPeakR += (aR > inPeakR ? meterAtk : meterRel) * (aR - inPeakR);
            inSqL += rmsCoef * (l * l - inSqL);
            inSqR += rmsCoef * (r * r - inSqR);
            inRmsL = std::sqrt(std::max(inSqL, 0.f));
            inRmsR = std::sqrt(std::max(inSqR, 0.f));

            // Constant-latency bypass delay
            bypassDelay.processSample(l, r, bypBufL[i], bypBufR[i]);

            tickSmooth();
            smChunk[(size_t)i] = sm;

            const float targetByp = sm[Bypass] >= 0.5f ? 0.f : 1.f;
            bypassGain += bypassSmooth * (targetByp - bypassGain);
            bypGainBuf[i] = bypassGain;
            if (bypassGain >= 1.0e-4f)
                allBypassed = false;

            if (sm[DrvOn] >= 0.001f)
                driveActive = true;

            for (int f = 0; f < kFxCount; ++f)
            {
                if (sm[enableOf(f)] >= 0.001f)
                {
                    if (f == (int)Fx::Width && std::abs(sm[WdthAmt] - 1.f) < 1.0e-4f)
                        continue;
                    anyFxActive = true;
                }
            }
        }

        // Fast exact-PDC bypass path
        if (allBypassed)
        {
            for (int i = 0; i < m; ++i)
            {
                const float xL = bypBufL[i];
                const float xR = bypBufR[i];
                left[i] = xL;
                if (!mono)
                    right[i] = xR;
                updateOutMeters(xL, xR, xL, xR);
            }
            reductionDb = 0.f;
            compGrDb = 0.f;
            return;
        }

        // Locate Drive slot in current FX order
        int drvSlot = -1;
        for (int s = 0; s < kFxCount; ++s)
            if (cur.order[(size_t)s] == (int)Fx::Drive)
                drvSlot = s;

        // 2. Pre-Drive FX (sample-by-sample)
        for (int i = 0; i < m; ++i)
        {
            const auto &s = smChunk[(size_t)i];
            if ((age & 7) == 0)
                updateCoeffsFrom(s);
            ++age;

            float xL = wetBufL[i], xR = wetBufR[i];
            const int endPre = (drvSlot >= 0) ? drvSlot : kFxCount;
            for (int slot = 0; slot < endPre; ++slot)
            {
                const int fx = cur.order[(size_t)slot];
                if (fx < 0 || fx >= kFxCount || fx == (int)Fx::Drive)
                    continue;
                const float en = s[enableOf(fx)];
                if (en < 0.001f)
                    continue;
                if (en < 0.999f)
                {
                    float aL = xL, aR = xR;
                    processFx(fx, s, aL, aR);
                    xL = xL + en * (aL - xL);
                    xR = xR + en * (aR - xR);
                }
                else
                    processFx(fx, s, xL, xR);
                xL = clean(xL);
                xR = clean(xR);
            }
            wetBufL[i] = xL;
            wetBufR[i] = xR;
        }

        // 3. Drive stage (8x min-phase polyphase IIR oversampling) OR exact integer alignment delay
        if (driveActive && drvOs)
        {
            processDriveChunk(wetBufL, wetBufR, m);
        }
        else
        {
            for (int i = 0; i < m; ++i)
                wetOsAlign.processSample(wetBufL[i], wetBufR[i], wetBufL[i], wetBufR[i]);
        }

        // 4. Post-Drive FX (sample-by-sample)
        if (drvSlot >= 0 && drvSlot + 1 < kFxCount)
        {
            for (int i = 0; i < m; ++i)
            {
                const auto &s = smChunk[(size_t)i];
                if ((i & 7) == 0)
                    updateCoeffsFrom(s);
                float xL = wetBufL[i], xR = wetBufR[i];
                for (int slot = drvSlot + 1; slot < kFxCount; ++slot)
                {
                    const int fx = cur.order[(size_t)slot];
                    if (fx < 0 || fx >= kFxCount || fx == (int)Fx::Drive)
                        continue;
                    const float en = s[enableOf(fx)];
                    if (en < 0.001f)
                        continue;
                    if (en < 0.999f)
                    {
                        float aL = xL, aR = xR;
                        processFx(fx, s, aL, aR);
                        xL = xL + en * (aL - xL);
                        xR = xR + en * (aR - xR);
                    }
                    else
                        processFx(fx, s, xL, xR);
                    xL = clean(xL);
                    xR = clean(xR);
                }
                wetBufL[i] = xL;
                wetBufR[i] = xR;
            }
        }

        // 5. Dry path alignment (exact 0-sample phase match to wet!)
        if (driveActive && dryOs)
        {
            float *chPtrs[2] = { dryBufL, dryBufR };
            juce::dsp::AudioBlock<float> blk(chPtrs, 2, (size_t)m);
            auto osBlk = dryOs->processSamplesUp(blk);
            const size_t osN = osBlk.getNumSamples();
            float *dL = osBlk.getChannelPointer(0);
            float *dR = osBlk.getChannelPointer(1);
            for (size_t k = 0; k < osN; ++k)
            {
                dL[k] = dryEllip.process(0, dL[k]);
                dR[k] = dryEllip.process(1, dR[k]);
            }
            dryOs->processSamplesDown(blk);
        }
        else
        {
            for (int i = 0; i < m; ++i)
                dryOsAlign.processSample(dryBufL[i], dryBufR[i], dryBufL[i], dryBufR[i]);
        }

        // 6. GainMatch, Output (wet-only), Mix, 8x True-Peak Ceiling, Bypass crossfade
        for (int i = 0; i < m; ++i)
        {
            const auto &s = smChunk[(size_t)i];
            const float dL = dryBufL[i], dR = dryBufR[i];
            float xL = wetBufL[i], xR = wetBufR[i];

            const float kin = kWeight(dL, dR, kwIn);
            const float kwet = kWeight(xL, xR, kwWet);
            inEnv += matchSmooth * (kin * kin - inEnv);
            wetEnv += matchSmooth * (kwet * kwet - wetEnv);
            if (inEnv < 1.0e-16f)
                inEnv = 1.0e-16f;
            if (wetEnv < 1.0e-16f)
                wetEnv = 1.0e-16f;

            float want = 1.f;
            if (anyFxActive && s[GainMatch] >= 0.5f)
                want = clampf(std::sqrt(inEnv / wetEnv), 0.01f, 100.f);
            const float gap = std::abs(gainToDb(want) - gainToDb(std::max(makeup, 1.0e-6f)));
            const float ms = gap > 0.8f ? matchFast : matchSmooth;
            makeup += ms * (want - makeup);
            xL *= makeup;
            xR *= makeup;
            makeupDb = gainToDb(makeup);

            // Output gain applied to wet path so mix = 0 always nulls cleanly to dry
            const float outG = dbToGain(s[Output]);
            xL *= outG;
            xR *= outG;

            const float mix = clampf(s[Mix], 0.f, 1.f);
            xL = dL * (1.f - mix) + xL * mix;
            xR = dR * (1.f - mix) + xR * mix;

            // 8x oversampled lookahead true-peak ceiling (constant latency even when off)
            const float limMix = clampf(s[LimiterOn], 0.f, 1.f);
            float outL = 0.f, outR = 0.f;
            tpLimiter.processSample(xL, xR, limMix, outL, outR);
            reductionDb = tpLimiter.lastGrDb;

            // Mid-audio bypass crossfade (0-sample aligned with bypBuf)
            const float bg = bypGainBuf[i];
            if (bg < 0.9999f)
            {
                outL = bypBufL[i] + bg * (outL - bypBufL[i]);
                outR = bypBufR[i] + bg * (outR - bypBufR[i]);
            }

            outL = clean(outL);
            outR = clean(outR);
            left[i] = outL;
            if (!mono)
                right[i] = outR;

            updateOutMeters(outL, outR, bypBufL[i], bypBufR[i]);
        }
    }

    inline void updateOutMeters(float outL, float outR, float dryAlignedL, float dryAlignedR) noexcept
    {
        const float aL = std::abs(outL), aR = std::abs(outR);
        outPeakL += (aL > outPeakL ? meterAtk : meterRel) * (aL - outPeakL);
        outPeakR += (aR > outPeakR ? meterAtk : meterRel) * (aR - outPeakR);
        outSqL += rmsCoef * (outL * outL - outSqL);
        outSqR += rmsCoef * (outR * outR - outSqR);
        outRmsL = std::sqrt(std::max(outSqL, 0.f));
        outRmsR = std::sqrt(std::max(outSqR, 0.f));
        const float pk = std::max(aL, aR);
        meter += 0.01f * (pk - meter);

        if ((age & 3) == 0)
        {
            scopeOut[(size_t)scopePos] = 0.5f * (outL + outR);
            scopeDry[(size_t)scopePos] = 0.5f * (dryAlignedL + dryAlignedR);
            if (++scopePos >= kScopeSize)
                scopePos = 0;
        }
    }

    void processDriveChunk(float *bufL, float *bufR, int m) noexcept
    {
        // Upsample 8x via min-phase polyphase IIR
        float *chPtrs[2] = { bufL, bufR };
        juce::dsp::AudioBlock<float> blk(chPtrs, 2, (size_t)m);
        auto osBlk = drvOs->processSamplesUp(blk);

        const size_t osN = osBlk.getNumSamples();
        const int factor = (int)(osN / (size_t)std::max(m, 1));
        float *osL = osBlk.getChannelPointer(0);
        float *osR = osBlk.getChannelPointer(1);

        // Apply per-sample smoothed drive & waveshaper at 8x sample rate
        for (int i = 0; i < m; ++i)
        {
            const auto &s = smChunk[(size_t)i];
            const float amt = clampf(s[DrvAmt], 0.f, 1.f);
            const float effMix = clampf(s[DrvMix] * s[DrvOn], 0.f, 1.f);
            const float gain = dbToGain(amt * 24.f);
            const float comp = dbToGain(-amt * 10.f);
            const float blend = std::min(1.f, amt * 10.f);

            const int base = i * factor;
            for (int k = 0; k < factor; ++k)
            {
                const int idx = base + k;
                const float xL = osL[idx], xR = osR[idx];
                float yL = xL, yR = xR;
                if (blend > 1.0e-5f)
                {
                    const float sL = std::tanh(xL * gain) * comp;
                    const float sR = std::tanh(xR * gain) * comp;
                    yL = xL + blend * (sL - xL);
                    yR = xR + blend * (sR - xR);
                }
                osL[idx] = drvEllip.process(0, xL + effMix * (yL - xL));
                osR[idx] = drvEllip.process(1, xR + effMix * (yR - xR));
            }
        }

        // Downsample 8x back to base rate
        drvOs->processSamplesDown(blk);

        // Open, transparent Tone (flat at tone == 0.5!) + 15 Hz DC blocker
        for (int i = 0; i < m; ++i)
        {
            const auto &s = smChunk[(size_t)i];
            const float tone = clampf(s[DrvTone], 0.f, 1.f);
            const float effMix = clampf(s[DrvMix] * s[DrvOn], 0.f, 1.f);
            float yL = bufL[i], yR = bufR[i];

            if (tone < 0.495f)
            {
                // Gentle darken: 20 kHz at 0.5 down to 1.8 kHz at 0.0, cleanly bypassed at 0.5
                const float t = clampf(tone * 2.f, 0.f, 1.f);
                const float fc = 1800.f * std::pow(20000.f / 1800.f, t);
                const float lpC = onePole(1.0 / (2.0 * kPiD * (double)fc), sr);
                drvLp[0] += lpC * (yL - drvLp[0]);
                drvLp[1] += lpC * (yR - drvLp[1]);
                const float darkAmt = (1.f - t) * effMix;
                yL = yL + darkAmt * (drvLp[0] - yL);
                yR = yR + darkAmt * (drvLp[1] - yR);
            }
            else if (tone > 0.505f)
            {
                // Gentle crisp high-shelf (+0 to +3 dB @ 3.5 kHz)
                if (std::abs(tone - drvLastTone) > 0.002f)
                {
                    const float boostDb = (tone - 0.5f) * 6.f; // 0..+3 dB
                    drvShelf[0].setHighShelf(sr, 3500.0, boostDb);
                    drvShelf[1].setHighShelf(sr, 3500.0, boostDb);
                    drvLastTone = tone;
                }
                const float sL = drvShelf[0].process(yL);
                const float sR = drvShelf[1].process(yR);
                yL = yL + effMix * (sL - yL);
                yR = yR + effMix * (sR - yR);
            }

            // 15 Hz DC blocker post-Drive
            drvDc.process(yL, yR);
            bufL[i] = clean(yL);
            bufR[i] = clean(yR);
        }
    }

    void processFx(int fx, const Settings &s, float &l, float &r) noexcept
    {
        switch ((Fx)fx)
        {
        case Fx::Filter:
            processFilter(s, l, r);
            break;
        case Fx::Crush:
            processCrush(s, l, r);
            break;
        case Fx::Ring:
            processRing(s, l, r);
            break;
        case Fx::Chorus:
            processChorus(s, l, r);
            break;
        case Fx::Phaser:
            processPhaser(s, l, r);
            break;
        case Fx::Delay:
            processDelay(s, l, r);
            break;
        case Fx::Reverb:
            processReverb(s, l, r);
            break;
        case Fx::Comp:
            processComp(s, l, r);
            break;
        case Fx::Tremolo:
            processTremolo(s, l, r);
            break;
        case Fx::Width:
            processWidth(s, l, r);
            break;
        default:
            break;
        }
    }

    void processFilter(const Settings &s, float &l, float &r) noexcept
    {
        const float modeF = clampf(s[FltMode], 0.f, 2.f);
        const int mode = clampi((int)std::round(cur[FltMode]), 0, 2);
        const float cut = s[FltCut];
        const float res = s[FltRes];

        // Keep ZDF/TPT SVF running continuously so sweeping from 20 kHz never clicks
        float a = l, b = r;
        svf(fltSt, fltCoef, a, b);

        // Clean bypass when LP is at max (19-20 kHz) or HP is at min (20-23 Hz) with low resonance
        float bypassFrac = 0.f;
        if (mode == 0 && cut > 19000.f && res < 1.0f)
            bypassFrac = clampf((cut - 19000.f) / 800.f, 0.f, 1.f);
        else if (mode == 1 && cut < 23.f && res < 1.0f)
            bypassFrac = clampf((23.f - cut) / 2.5f, 0.f, 1.f);

        const float frac = std::abs(modeF - (float)mode);
        if (frac > 0.02f)
        {
            const float w = 1.f - 2.f * std::min(frac, 0.5f);
            a = l + w * (a - l);
            b = r + w * (b - r);
        }

        const float m = s[FltMix] * (1.f - bypassFrac);
        l = l + m * (a - l);
        r = r + m * (b - r);
    }

    void processCrush(const Settings &s, float &l, float &r) noexcept
    {
        // Deliberately un-oversampled: SR reduction & bitcrushing are intentional lo-fi aliasing
        const int bits = clampi((int)std::round(s[CrshBits]), 1, 16);
        const int holdN = clampi((int)std::round(s[CrshRate]), 1, 64);
        if (--crushLeft <= 0)
        {
            crushLeft = holdN;
            const float levels = float((1 << bits) - 1);
            const float half = levels * 0.5f;
            auto q = [&](float x) { return std::round(clampf(x, -1.f, 1.f) * half) / std::max(half, 1.f); };
            crushHoldL = q(l);
            crushHoldR = q(r);
        }
        float cL = crushHoldL, cR = crushHoldR;
        crshDc.process(cL, cR);
        const float m = s[CrshMix];
        l = l + m * (cL - l);
        r = r + m * (cR - r);
    }

    void processRing(const Settings &s, float &l, float &r) noexcept
    {
        const float hz = clampf(s[RingFreq], 1.f, float(sr * 0.45));
        ringPhase += 2.0 * kPiD * (double)hz / sr;
        if (ringPhase > 2.0 * kPiD)
            ringPhase -= 2.0 * kPiD * std::floor(ringPhase / (2.0 * kPiD));
        // Preserve < 250 Hz low end cleanly (LR4) so Ring Mod adds grit to mids/highs without sub suck-out or low-mid spikes
        const float hiL = ringSubHpL2.process(ringSubHpL.process(l));
        const float hiR = ringSubHpR2.process(ringSubHpR.process(r));
        const float subL = l - hiL;
        const float subR = r - hiR;
        const float carrier = float(std::sin(ringPhase));
        float rL = hiL * carrier, rR = hiR * carrier;
        ringDc.process(rL, rR);
        const float m = s[RingMix];
        l = subL + hiL * (1.f - m) + rL * m;
        r = subR + hiR * (1.f - m) + rR * m;
    }

    void processChorus(const Settings &s, float &l, float &r) noexcept
    {
        if (chorCap < 16)
            return;
        chorWrite = (chorWrite + 1) % chorCap;
        chorL[(size_t)chorWrite] = l;
        chorR[(size_t)chorWrite] = r;
        const float rate = clampf(s[ChorRate], 0.01f, 20.f);
        chorPhase += 2.0 * kPiD * (double)rate / sr;
        if (chorPhase > 2.0 * kPiD)
            chorPhase -= 2.0 * kPiD;
        const float depth = s[ChorDepth];
        const float base = float(0.012 * sr);
        const float span = float(0.010 * sr) * depth;
        const float d1 = base + span * (0.5f + 0.5f * float(std::sin(chorPhase)));
        const float d2 = base * 1.47f + span * 0.85f * (0.5f + 0.5f * float(std::sin(chorPhase + 2.094)));
        const float wL = 0.5f * (readDelay(chorL, chorCap, chorWrite, d1) +
                                 readDelay(chorL, chorCap, chorWrite, d2));
        const float wR = 0.5f * (readDelay(chorR, chorCap, chorWrite, d2) +
                                 readDelay(chorR, chorCap, chorWrite, d1 * 1.07f));
        const float m = s[ChorMix];
        l = l + m * (wL - l);
        r = r + m * (wR - r);
    }

    void processPhaser(const Settings &s, float &l, float &r) noexcept
    {
        const float rate = clampf(s[PhasRate], 0.01f, 20.f);
        phPhase += 2.0 * kPiD * (double)rate / sr;
        if (phPhase > 2.0 * kPiD)
            phPhase -= 2.0 * kPiD;
        const float depth = s[PhasDepth];
        const float fc = 220.f + (1650.f * depth) * (0.5f + 0.5f * float(std::sin(phPhase)));
        const float tn = std::tan(float(kPiD * std::min(fc, float(sr * 0.2)) / sr));
        const float ap = (tn - 1.f) / (tn + 1.f);
        const float fb = s[PhasFb];
        auto go = [&](int c, float x, float &fbs) {
            float u = x + fbs * fb;
            for (int j = 0; j < 6; ++j)
            {
                float y = ap * u + phApX[c][j] - ap * phApY[c][j];
                phApX[c][j] = u;
                phApY[c][j] = y;
                u = y;
            }
            fbs = u;
            return u;
        };
        float a = go(0, l, phFbL), b = go(1, r, phFbR);
        const float m = s[PhasMix];
        l = l + m * (a - l);
        r = r + m * (b - r);
    }

    void processDelay(const Settings &s, float &l, float &r) noexcept
    {
        if (delayCap < 64)
            return;
        const int sync = clampi((int)std::round(s[DlaySync]), 0, syncCount - 1);
        const float want = float(syncBeats[sync] * 60.0 / (double)tempo * sr);
        if (dlyTime < 1.f)
            dlyTime = want;
        else
            dlyTime += onePole(0.18, sr) * (want - dlyTime);
        dlyWrite = (dlyWrite + 1) % delayCap;
        const float fb = clampf(s[DlayFb], 0.f, 0.95f);
        const float oL = readDelay(delayL, delayCap, dlyWrite, dlyTime);
        const float oR = readDelay(delayR, delayCap, dlyWrite, dlyTime);
        dlyLpL += 0.25f * (oL - dlyLpL);
        dlyLpR += 0.25f * (oR - dlyLpR);
        delayL[(size_t)dlyWrite] = l + fb * dlyLpR;
        delayR[(size_t)dlyWrite] = r + fb * dlyLpL;
        const float m = s[DlayMix];
        l = l * (1.f - m) + oL * m;
        r = r * (1.f - m) + oR * m;
    }

    void processReverb(const Settings &s, float &l, float &r) noexcept
    {
        fdnReverb.process(l, r, s[RvrbSize], s[RvrbDamp], s[RvrbMix]);
    }

    void processComp(const Settings &s, float &l, float &r) noexcept
    {
        const float th = s[CompThres];
        const float ratio = std::max(1.f, s[CompRatio]);
        const float atk = onePole(s[CompAtk] * 0.001, sr);
        const float rel = onePole(s[CompRel] * 0.001, sr);
        const float peak = std::max(std::abs(l), std::abs(r));
        const float coef = peak > compEnv ? atk : rel;
        compEnv += coef * (peak - compEnv);
        if (compEnv < 1.0e-12f)
            compEnv = 0.f;
        const float envDb = gainToDb(compEnv);
        const float over = envDb - th;
        float gr = 0.f;
        if (over > 0.f)
            gr = over * (1.f - 1.f / ratio);
        compGrDb = gr;
        const float g = dbToGain(-gr);
        l *= g;
        r *= g;
    }

    void processTremolo(const Settings &s, float &l, float &r) noexcept
    {
        const int sync = clampi((int)std::round(s[TremSync]), 0, syncCount - 1);
        const double beats = syncBeats[sync];
        const double hz = (double)tempo / (60.0 * beats);
        if (hostPlaying && hostPpq > 0)
        {
            const double cyc = hostPpq / beats;
            tremPhase = 2.0 * kPiD * (cyc - std::floor(cyc));
        }
        else
        {
            tremPhase += 2.0 * kPiD * hz / sr;
            if (tremPhase > 2.0 * kPiD)
                tremPhase -= 2.0 * kPiD * std::floor(tremPhase / (2.0 * kPiD));
        }
        const int shape = clampi((int)std::round(s[TremShape]), 0, 2);
        float wave = 0.f;
        const float ph = float(tremPhase);
        if (shape == 1)
        {
            const float t = float(tremPhase / (2.0 * kPiD));
            wave = 1.f - 4.f * std::abs(t - std::floor(t + 0.5f));
        }
        else if (shape == 2)
            wave = std::sin(ph) >= 0.f ? 1.f : -1.f;
        else
            wave = float(std::sin(tremPhase));
        const float depth = s[TremDepth];
        const float g = 1.f - depth * (0.5f + 0.5f * wave);
        l *= g;
        r *= g;
    }

    void processWidth(const Settings &s, float &l, float &r) noexcept
    {
        const float w = clampf(s[WdthAmt], 0.f, 2.f);
        // Clean unity bypass when w == 1.0 (zero LR4 phase shift on neutral init!)
        const float amt = clampf(std::abs(w - 1.f) * 20.f, 0.f, 1.f);
        if (amt < 1.0e-5f)
            return;

        const float mid = 0.5f * (l + r);
        const float side = 0.5f * (l - r);

        // 140 Hz LR4 bass-mono crossover on both Mid and Side (exact phase match)
        float mLo = 0.f, mHi = 0.f, sLo = 0.f, sHi = 0.f;
        wdthMidXo.split(mid, mLo, mHi);
        wdthSideXo.split(side, sLo, sHi);

        // Below 140 Hz: mono-sum when widening (w > 1), scale down when narrowing (w < 1)
        const float subSideGain = (w >= 1.f) ? clampf(1.f - (w - 1.f) * 2.5f, 0.f, 1.f) : w;
        const float sLoOut = sLo * subSideGain;

        // Above 140 Hz: track M/S RMS and cap Side gain so > 400 Hz correlation stays >= 0.0
        wdthMEnv += wdthEnvCoef * (mHi * mHi - wdthMEnv);
        wdthSEnv += wdthEnvCoef * (sHi * sHi - wdthSEnv);
        float wEff = w;
        if (w > 1.f && wdthSEnv > 1.0e-12f)
        {
            const float maxSafe = std::sqrt(std::max(wdthMEnv, 1.0e-12f) / wdthSEnv) * 0.70f;
            wEff = std::min(w, clampf(maxSafe, 0.40f, 2.0f));
        }

        const float mOut = mLo + mHi;
        const float sOut = sLoOut + sHi * wEff;
        const float wL = mOut + sOut;
        const float wR = mOut - sOut;

        l = l + amt * (wL - l);
        r = r + amt * (wR - r);
    }
};

} // namespace rigged
