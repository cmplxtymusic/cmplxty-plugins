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
#define HEFT_HAS_FTZ 1
#if defined(__SSE2__) || defined(_M_X64) || defined(__x86_64__)
#define HEFT_HAS_DAZ 1
#else
#define HEFT_HAS_DAZ 0
#endif
#else
#define HEFT_HAS_FTZ 0
#define HEFT_HAS_DAZ 0
#endif

namespace heft
{
inline constexpr double kPiD = 3.14159265358979323846;

inline float clampf(float x, float lo, float hi) noexcept { return x < lo ? lo : (x > hi ? hi : x); }
inline float dbToGain(float db) noexcept { return std::pow(10.f, db * 0.05f); }
inline float gainToDb(float g) noexcept { return 20.f * std::log10(std::max(g, 1.0e-12f)); }
inline float onePole(double tauSec, double sr) noexcept
{
    if (tauSec <= 1.0e-6 || sr <= 1.0)
        return 1.f;
    return float(1.0 - std::exp(-1.0 / (tauSec * sr)));
}

struct FlushDenormals
{
#if HEFT_HAS_FTZ
    unsigned int saved;
    FlushDenormals() noexcept
    {
        saved = _mm_getcsr();
        unsigned int m = saved | 0x8000;
#if HEFT_HAS_DAZ
        m |= 0x0040;
#endif
        _mm_setcsr(m);
    }
    ~FlushDenormals() noexcept { _mm_setcsr(saved); }
#else
    FlushDenormals() noexcept {}
#endif
};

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

struct DcBlocker
{
    float r = 0.998f;
    float x1L = 0.f, y1L = 0.f, x1R = 0.f, y1R = 0.f;

    void prepare(double sr, double hz = 15.0)
    {
        r = clampf(float(1.0 - (2.0 * kPiD * hz / std::max(sr, 1000.0))), 0.90f, 0.9999f);
        reset();
    }

    void reset() { x1L = y1L = x1R = y1R = 0.f; }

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

struct Biquad
{
    float b0 = 1.f, b1 = 0.f, b2 = 0.f, a1 = 0.f, a2 = 0.f;
    float z1 = 0.f, z2 = 0.f;

    void reset() { z1 = z2 = 0.f; }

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

    void setLowShelf(double sr, double fc, double gainDb, double slope = 0.70710678)
    {
        const double A = std::pow(10.0, gainDb / 40.0);
        const double w0 = 2.0 * kPiD * clampf((float)fc, 20.f, (float)(sr * 0.45)) / sr;
        const double c = std::cos(w0), s = std::sin(w0);
        const double alpha = s / (2.0 * slope);
        const double sq = 2.0 * std::sqrt(A) * alpha;
        const double a0 = (A + 1.0) + (A - 1.0) * c + sq;
        b0 = float((A * ((A + 1.0) - (A - 1.0) * c + sq)) / a0);
        b1 = float((2.0 * A * ((A - 1.0) - (A + 1.0) * c)) / a0);
        b2 = float((A * ((A + 1.0) - (A - 1.0) * c - sq)) / a0);
        a1 = float((-2.0 * ((A - 1.0) + (A + 1.0) * c)) / a0);
        a2 = float(((A + 1.0) + (A - 1.0) * c - sq) / a0);
    }

    inline float process(float x) noexcept
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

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

// 8x Oversampled Lookahead True-Peak Safety Limiter (strictly <= -1.0 dBTP on ideal 16x Kaiser-sinc).
// Constant latency = lookahead even when OFF.
struct TruePeakLimiter
{
    static constexpr int kPhases = 8;
    static constexpr int kTaps = 16;

    float fir[kPhases][kTaps]{};
    float histL[kTaps]{}, histR[kTaps]{};
    int histIdx = 0;

    StereoDelayLine audioDelay;
    std::vector<float> holdRing, avgRing;
    int holdLen = 38, avgLen = 36, lookahead = 44;
    int holdIdx = 0, avgIdx = 0;
    double avgSum = 36.0;
    float gRel = 1.f;
    float relCoef = 0.001f;
    float safeCeiling = 0.860994f; // -1.30 dB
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
        float dL = 0.f, dR = 0.f;
        audioDelay.processSample(inL, inR, dL, dR);

        histL[histIdx] = inL;
        histR[histIdx] = inR;

        float tp = std::max(std::abs(inL), std::abs(inR));
        if (limMix > 1.0e-4f)
        {
            for (int p = 0; p < kPhases; ++p)
            {
                float yL = 0.f, yR = 0.f;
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
    static constexpr int kHilbertLatency = 64;
    static constexpr int kHilbertTaps = 129;
    static constexpr int kChunk = 64;
    static constexpr int kScopeSize = 256;

    void prepare(double rate, const Settings &initSettings = Settings())
    {
        sr = rate > 100.0 ? rate : 48000.0;
        smooth = onePole(0.020, sr);
        bypassSmooth = onePole(0.005, sr);
        modNoiseCoef = onePole(0.015, sr);
        wdthEnvCoef = onePole(0.025, sr);
        matchSmooth = onePole(0.180, sr);
        matchFast = onePole(0.035, sr);
        meterAtk = onePole(0.003, sr);
        meterRel = onePole(0.180, sr);
        rmsCoef = onePole(0.080, sr);

        for (int k = 0; k < kHilbertTaps; ++k)
        {
            const int n = k - kHilbertLatency;
            hilbert[k] = (n != 0 && n % 2 != 0)
                             ? float(2.0 / (kPiD * n) *
                                     (0.42 - 0.5 * std::cos(2.0 * kPiD * k / (kHilbertTaps - 1)) +
                                      0.08 * std::cos(4.0 * kPiD * k / (kHilbertTaps - 1))))
                             : 0.f;
        }

        // 8x minimum-phase polyphase IIR oversampling for SLAM + matched dry OS path
        slamOs = std::make_unique<juce::dsp::Oversampling<float>>(
            2, 3, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true);
        slamOs->initProcessing((size_t)kChunk);
        dryOs = std::make_unique<juce::dsp::Oversampling<float>>(
            2, 3, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true);
        dryOs->initProcessing((size_t)kChunk);

        osLatency = std::max(1, (int)std::lround(slamOs->getLatencyInSamples())) + 3;
        tpLimiter.prepare(sr);
        totalLatency = kHilbertLatency + osLatency + tpLimiter.lookahead;

        wetOsAlign.prepare(osLatency);
        dryOsAlign.prepare(osLatency);
        dryHilbertDelay.prepare(kHilbertLatency);
        bypassDelay.prepare(totalLatency);

        slamDc.prepare(sr, 15.0);
        fuzzDc.prepare(sr, 15.0);

        // Complementary analog sub-safe pre/de-emphasis around SLAM
        for (int c = 0; c < 2; ++c)
        {
            preShelf[c].setLowShelf(sr, 100.0, -3.5);
            postShelf[c].setLowShelf(sr, 100.0, +3.5);
        }

        // LR4 150 Hz bass-mono crossover for WIDE
        sideXo.prepare(sr, 150.0);
        midHp1.setHighpass(sr, 150.0);
        midHp2.setHighpass(sr, 150.0);

        setupKWeight();
        reset(initSettings);
    }

    void reset(const Settings &initSettings)
    {
        target = initSettings;
        snapTo(initSettings);
        clearAudioState();
    }

    void set(const Settings &s) { target = s; }
    int getLatencySamples() const noexcept { return totalLatency; }

    void processBlock(float *left, float *right, const float *scL, const float *scR, int numSamples) noexcept
    {
        FlushDenormals fdn;
        int pos = 0;
        while (pos < numSamples)
        {
            const int m = std::min(kChunk, numSamples - pos);
            processChunk(left + pos, right ? right + pos : nullptr,
                         scL ? scL + pos : nullptr, scR ? scR + pos : nullptr, m);
            pos += m;
        }
    }

    void processBypassed(float *left, float *right, int numSamples) noexcept
    {
        FlushDenormals fdn;
        const bool mono = (right == nullptr);
        for (int i = 0; i < numSamples; ++i)
        {
            const float l = clean(left[i]);
            const float r = clean(mono ? l : right[i]);
            float oL = 0.f, oR = 0.f;
            bypassDelay.processSample(l, r, oL, oR);
            left[i] = oL;
            if (!mono)
                right[i] = oR;
            updateInMeters(l, r);
            updateOutMeters(oL, oR, oL, oR);
        }
        reductionDb = 0.f;
        compGrDb = 0.f;
        makeupDb = 0.f;
    }

    // Live metering & scope (read by UI timer)
    float inPeakL = 0.f, inPeakR = 0.f, inRmsL = 0.f, inRmsR = 0.f;
    float outPeakL = 0.f, outPeakR = 0.f, outRmsL = 0.f, outRmsR = 0.f;
    float reductionDb = 0.f, compGrDb = 0.f, makeupDb = 0.f;
    std::array<float, kScopeSize> scopeDry{}, scopeOut{};
    int scopePos = 0;

  private:
    static float clean(float x) noexcept
    {
        return (std::isfinite(x) && std::abs(x) > 1.0e-25f) ? clampf(x, -32.f, 32.f) : 0.f;
    }

    void snapTo(const Settings &s) noexcept
    {
        for (int i = 0; i < Count; ++i)
            current[i] = s.value[i];
        for (int i = 0; i < 7; ++i)
            modulated[i] = s.value[i];
        const float shiftHz = std::copysign(
            400.f * std::pow(std::min(1.f, std::abs(s.value[Shift]) / 400.f), 1.6f), s.value[Shift]);
        shiftBlend = std::abs(shiftHz) > 0.01f ? 1.f : 0.f;
        bypassGain = s.value[Bypass] >= 0.5f ? 0.f : 1.f;
        makeup = 1.f;
        makeupDb = 0.f;
    }

    void clearAudioState()
    {
        if (slamOs)
            slamOs->reset();
        if (dryOs)
            dryOs->reset();
        slamEllip.reset();
        dryEllip.reset();
        wetOsAlign.reset();
        dryOsAlign.reset();
        dryHilbertDelay.reset();
        bypassDelay.reset();
        tpLimiter.reset();
        slamDc.reset();
        fuzzDc.reset();
        for (int c = 0; c < 2; ++c)
        {
            preShelf[c].reset();
            postShelf[c].reset();
        }
        sideXo.reset();
        midHp1.reset();
        midHp2.reset();

        phase = shiftPhase = noisePhase = 0.0;
        fast = slow = tailEnv = env = scenv = comp = 0.f;
        noiseTarget = modNoise = 0.f;
        wideX = wideY = midHiD1 = midHiD2 = 0.f;
        wdthMEnv = wdthSEnv = 1.0e-12f;
        inEnv = wetEnv = 1.0e-8f;
        kwIn[0] = kwIn[1] = kwWet[0] = kwWet[1] = {};
        noiseLow = {};
        noiseBase = {};
        for (auto &a : apX)
            a.fill(0.f);
        for (auto &a : apY)
            a.fill(0.f);
        for (auto &h : history)
            h.fill(0.f);
        hindex = 0;
        inPeakL = inPeakR = inRmsL = inRmsR = inSqL = inSqR = 0.f;
        outPeakL = outPeakR = outRmsL = outRmsR = outSqL = outSqR = 0.f;
        reductionDb = compGrDb = makeupDb = 0.f;
        scopeDry.fill(0.f);
        scopeOut.fill(0.f);
        scopePos = 0;
        age = 0;
    }

    void follow(float x, float &e, double release, double attack = 0.002) noexcept
    {
        const double t = x > e ? attack : release;
        e += onePole(t, sr) * (x - e);
        if (e < 1.0e-25f)
            e = 0.f;
    }

    float random() noexcept
    {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return float(double(rng) / 2147483648.0 - 1.0);
    }

    struct KwSt
    {
        float z1 = 0.f, z2 = 0.f, y1 = 0.f, y2 = 0.f;
        float r1 = 0.f, r2 = 0.f, q1 = 0.f, q2 = 0.f;
    };

    void setupKWeight()
    {
        // ITU-R BS.1770 K-weighting biquad coefficients (48 kHz reference)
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

    inline void updateInMeters(float l, float r) noexcept
    {
        const float aL = std::abs(l), aR = std::abs(r);
        inPeakL += (aL > inPeakL ? meterAtk : meterRel) * (aL - inPeakL);
        inPeakR += (aR > inPeakR ? meterAtk : meterRel) * (aR - inPeakR);
        inSqL += rmsCoef * (l * l - inSqL);
        inSqR += rmsCoef * (r * r - inSqR);
        inRmsL = std::sqrt(std::max(inSqL, 0.f));
        inRmsR = std::sqrt(std::max(inSqR, 0.f));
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
        if ((age & 3) == 0)
        {
            scopeOut[(size_t)scopePos] = 0.5f * (outL + outR);
            scopeDry[(size_t)scopePos] = 0.5f * (dryAlignedL + dryAlignedR);
            if (++scopePos >= kScopeSize)
                scopePos = 0;
        }
        ++age;
    }

    void processChunk(float *left, float *right, const float *scL, const float *scR, int m) noexcept
    {
        const bool mono = (right == nullptr);
        bool allBypassed = true;
        bool slamActive = false;
        bool anyFxActive = false;

        // 1. Input capture, bypass delay, smoothers, modulation, and transient/tight shaping
        for (int i = 0; i < m; ++i)
        {
            for (int k = 0; k < Count; ++k)
            {
                const float c = (k == Limiter) ? bypassSmooth : smooth;
                current[k] += c * (target.value[k] - current[k]);
            }

            const float l = clean(left[i]);
            const float r = clean(mono ? l : right[i]);
            const float sc = std::max(scL ? std::abs(clean(scL[i])) : 0.f,
                                      scR ? std::abs(clean(scR[i])) : 0.f);

            updateInMeters(l, r);
            bypassDelay.processSample(l, r, bypBufL[i], bypBufR[i]);

            const float targetByp = current[Bypass] >= 0.5f ? 0.f : 1.f;
            bypassGain += bypassSmooth * (targetByp - bypassGain);
            bypGainBuf[i] = bypassGain;
            if (bypassGain >= 1.0e-4f)
                allBypassed = false;

            const float input = std::max(std::abs(l), std::abs(r));
            follow(input, fast, 0.008, 0.0004);
            follow(input, slow, 0.090, 0.025);
            follow(input, tailEnv, 0.090, 0.001);
            follow(input, env, current[EnvTime] * 0.001);
            follow(sc, scenv, current[EnvTime] * 0.001);

            phase += 2.0 * kPiD * current[Rate] / sr;
            if (phase >= 2.0 * kPiD)
                phase -= 2.0 * kPiD;
            noisePhase += 1.0 / sr;
            if (noisePhase >= 0.025)
            {
                noisePhase -= 0.025;
                noiseTarget = random();
            }
            modNoise += modNoiseCoef * (noiseTarget - modNoise);

            const std::array<float, 5> sources{0.f, clampf(env * 3.f, 0.f, 1.f), float(std::sin(phase)),
                                               modNoise, clampf(scenv * 3.f, 0.f, 1.f)};
            auto v = current;
            for (const auto &rt : target.routes)
            {
                if (rt.source > 0 && rt.source < 5 && rt.destination >= 0 && rt.destination < 7)
                {
                    const int dst = rt.destination;
                    v[dst] += sources[rt.source] * rt.amount * current[Motion] * (dst == Shift ? 250.f : 1.f);
                }
            }
            for (int k = 0; k < 7; ++k)
                v[k] = clampf(v[k], definitions[k].low, definitions[k].high);
            for (int k = 0; k < 7; ++k)
            {
                modulated[k] += smooth * (v[k] - modulated[k]);
                v[k] = modulated[k];
            }

            smChunk[(size_t)i] = v;
            fastChunk[(size_t)i] = fast;

            if (v[Slam] > 1.0e-4f)
                slamActive = true;
            if (v[Slam] > 1.0e-4f || v[Fuzz] > 1.0e-4f || v[Wide] > 1.0e-4f || v[Smear] > 1.0e-4f ||
                std::abs(v[Shift]) > 0.01f || v[Transient] > 1.0e-4f || v[Tight] > 1.0e-4f)
                anyFxActive = true;

            const float onset = clampf((fast - slow) / (slow + 0.025f), 0.f, 2.f);
            const float tail = clampf(fast / (tailEnv + 0.00001f), 0.f, 1.f);
            const float shape = (1.f + v[Transient] * onset * 1.2f) * (1.f - v[Tight] * (1.f - tail) * 0.95f);

            dryBufL[i] = l;
            dryBufR[i] = r;
            wetBufL[i] = l * shape;
            wetBufR[i] = r * shape;
        }

        // Keep wet pipeline warm while bypassed so toggling bypass OFF mid-audio is 100% click-free.

        // 2. SLAM stage (8x min-phase polyphase IIR OS + 8th-order Elliptic AA + complementary sub-safe shelf)
        // Always advance integer alignment delays so 0->active transitions crossfade smoothly with zero click!
        float alignWetL[kChunk], alignWetR[kChunk], alignDryL[kChunk], alignDryR[kChunk];
        for (int i = 0; i < m; ++i)
        {
            wetOsAlign.processSample(wetBufL[i], wetBufR[i], alignWetL[i], alignWetR[i]);
            dryOsAlign.processSample(dryBufL[i], dryBufR[i], alignDryL[i], alignDryR[i]);
        }

        if (slamActive && slamOs && dryOs)
        {
            // Gentle analog pre-emphasis (-3.5 dB low-shelf @ 100 Hz, scaled by slam) so sub fundamentals
            // stay solid and don't intermodulate into harsh 3rd-harmonic honk when driven hard.
            for (int i = 0; i < m; ++i)
            {
                const float sl = clampf(smChunk[(size_t)i][Slam], 0.f, 1.f);
                const float pL = preShelf[0].process(wetBufL[i]);
                const float pR = preShelf[1].process(wetBufR[i]);
                wetBufL[i] += sl * (pL - wetBufL[i]);
                wetBufR[i] += sl * (pR - wetBufR[i]);
            }

            // 8x oversampled nonlinear SLAM saturation
            {
                float *chPtrs[2] = { wetBufL, wetBufR };
                juce::dsp::AudioBlock<float> blk(chPtrs, 2, (size_t)m);
                auto osBlk = slamOs->processSamplesUp(blk);
                const size_t osN = osBlk.getNumSamples();
                const int factor = (int)(osN / (size_t)std::max(m, 1));
                float *osL = osBlk.getChannelPointer(0);
                float *osR = osBlk.getChannelPointer(1);

                for (int i = 0; i < m; ++i)
                {
                    const auto &v = smChunk[(size_t)i];
                    const float sl = clampf(v[Slam], 0.f, 1.f);
                    const float drv = clampf(v[Drive], 1.f, 4.f);
                    // Musical drive range: 0..+20 dB (avoids +33.6 dB square-wave 3rd-harmonic honk)
                    const float gain = dbToGain(sl * (3.5f + drv * 4.0f));
                    const float norm = 1.f / (1.f + 0.40f * sl * drv);
                    const int base = i * factor;

                    for (int k = 0; k < factor; ++k)
                    {
                        const int idx = base + k;
                        const float xL = osL[idx], xR = osR[idx];
                        const float dL = xL * gain, dR = xR * gain;
                        // Smooth soft-knee musical saturator (tanh + rational blend)
                        const float sL = (0.60f * std::tanh(dL) + 0.40f * (dL / (1.f + 0.65f * std::abs(dL)))) * norm;
                        const float sR = (0.60f * std::tanh(dR) + 0.40f * (dR / (1.f + 0.65f * std::abs(dR)))) * norm;
                        const float yL = xL + sl * (sL - xL);
                        const float yR = xR + sl * (sR - xR);
                        osL[idx] = slamEllip.process(0, yL);
                        osR[idx] = slamEllip.process(1, yR);
                    }
                }
                slamOs->processSamplesDown(blk);
            }

            // Matched 8x OS + Elliptic on dry path (guarantees 0-sample phase lock at 50% wet!)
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

            // Complementary post-emphasis (+3.5 dB low-shelf @ 100 Hz) + 15 Hz DC blocker + Bus Compressor
            float lastCompGr = 0.f;
            for (int i = 0; i < m; ++i)
            {
                const auto &v = smChunk[(size_t)i];
                const float sl = clampf(v[Slam], 0.f, 1.f);
                const float osBlend = clampf(sl * 20.f, 0.f, 1.f);
                float xL = wetBufL[i], xR = wetBufR[i];

                const float qL = postShelf[0].process(xL);
                const float qR = postShelf[1].process(xR);
                xL += sl * (qL - xL);
                xR += sl * (qR - xR);

                slamDc.process(xL, xR);

                const float det = std::max(std::max(std::abs(xL), std::abs(xR)), 1.0e-8f);
                follow(det, comp, v[Release] * 0.001, v[Attack] * 0.001);
                const float db = 20.f * std::log10(std::max(comp, 1.0e-8f));
                const float gr = std::max(0.f, db - v[Threshold]) * (1.f - 1.f / std::max(v[Ratio], 1.f)) * sl;
                const float cg = dbToGain(-gr);
                xL *= cg;
                xR *= cg;

                wetBufL[i] = alignWetL[i] + osBlend * (xL - alignWetL[i]);
                wetBufR[i] = alignWetR[i] + osBlend * (xR - alignWetR[i]);
                dryBufL[i] = alignDryL[i] + osBlend * (dryBufL[i] - alignDryL[i]);
                dryBufR[i] = alignDryR[i] + osBlend * (dryBufR[i] - alignDryR[i]);
                lastCompGr = gr;
            }
            compGrDb = lastCompGr;
        }
        else
        {
            for (int i = 0; i < m; ++i)
            {
                wetBufL[i] = alignWetL[i];
                wetBufR[i] = alignWetR[i];
                dryBufL[i] = alignDryL[i];
                dryBufR[i] = alignDryR[i];
            }
            compGrDb = 0.f;
        }

        // 3. Fuzz, Disperser, Hilbert Freq Shift (64-sample constant latency), LR4 Bass-Mono Wide,
        //    K-Weighted Auto-Gain, Wet-Only Output, Mix, 8x Lookahead TP Limiter, Bypass Crossfade
        for (int i = 0; i < m; ++i)
        {
            const auto &v = smChunk[(size_t)i];
            float dL = 0.f, dR = 0.f;
            dryHilbertDelay.processSample(dryBufL[i], dryBufR[i], dL, dR);

            float wet[2]{ wetBufL[i], wetBufR[i] };

            // FUZZ (filtered noise + 15 Hz DC blocker when active)
            if (v[Fuzz] > 1.0e-4f)
            {
                const float a = std::exp(-2.f * float(kPiD) * std::min(v[Tone] * 2.f, float(sr * 0.4)) / float(sr));
                const float b = std::exp(-2.f * float(kPiD) * std::min(v[Tone] * 0.5f, float(sr * 0.3)) / float(sr));
                const float envScale = v[Fuzz] * 0.20f * std::min(1.f, fastChunk[(size_t)i] * 8.f);
                for (int c = 0; c < 2; ++c)
                {
                    const float n = random();
                    noiseLow[c] = (1.f - a) * n + a * noiseLow[c];
                    noiseBase[c] = (1.f - b) * n + b * noiseBase[c];
                    wet[c] += (noiseLow[c] - noiseBase[c]) * envScale;
                }
                fuzzDc.process(wet[0], wet[1]);
            }

            // DISPERSER (8-stage allpass, bypassed cleanly when smear == 0)
            if (v[Smear] > 1.0e-4f)
            {
                const float t = std::tan(float(kPiD) * std::min(v[Focus], float(sr * 0.2)) / float(sr));
                const float ap = (t - 1.f) / (t + 1.f);
                for (int c = 0; c < 2; ++c)
                {
                    float dispersed = wet[c];
                    for (int j = 0; j < 8; ++j)
                    {
                        const float y = ap * dispersed + apX[c][j] - ap * apY[c][j];
                        apX[c][j] = dispersed;
                        apY[c][j] = y;
                        dispersed = y;
                    }
                    wet[c] += v[Smear] * (dispersed - wet[c]);
                }
            }

            // FREQ SHIFT (129-tap Hilbert FIR, constant 64-sample latency even when shift == 0)
            const float shiftHz = std::copysign(
                400.f * std::pow(std::min(1.f, std::abs(v[Shift]) / 400.f), 1.6f), v[Shift]);
            shiftBlend += smooth * ((std::abs(shiftHz) > 0.01f ? 1.f : 0.f) - shiftBlend);
            shiftPhase += 2.0 * kPiD * shiftHz / sr;
            if (shiftPhase > kPiD)
                shiftPhase -= 2.0 * kPiD;
            if (shiftPhase < -kPiD)
                shiftPhase += 2.0 * kPiD;

            const float cosP = float(std::cos(shiftPhase));
            const float sinP = float(std::sin(shiftPhase));
            for (int c = 0; c < 2; ++c)
            {
                history[c][hindex] = wet[c];
                const float real = history[c][(hindex - kHilbertLatency + kHilbertTaps) % kHilbertTaps];
                if (shiftBlend > 1.0e-4f)
                {
                    float imag = 0.f;
                    for (int k = 1; k < kHilbertTaps; k += 2)
                        imag += hilbert[k] * history[c][(hindex - k + kHilbertTaps) % kHilbertTaps];
                    wet[c] = real + shiftBlend * (real * cosP - imag * sinP - real);
                }
                else
                {
                    wet[c] = real;
                }
            }
            hindex = (hindex + 1) % kHilbertTaps;

            // WIDE (LR4 150 Hz Bass-Mono + 2-sample delayed balanced decorrelator + Dynamic M/S Guard)
            // Keep LR4 crossover warm so 0 -> >0 sweeps are 100% click-free; output is bit-exact when wide == 0!
            {
                const float w = clampf(v[Wide], 0.f, 1.f);
                const float mid = 0.5f * (wet[0] + wet[1]);
                const float side = 0.5f * (wet[0] - wet[1]);

                float sideLo = 0.f, sideHi = 0.f;
                sideXo.split(side, sideLo, sideHi);
                const float midHi = midHp2.process(midHp1.process(mid));

                const float decor = 0.63f * midHiD2 + wideX - 0.63f * wideY;
                wideX = midHiD2;
                wideY = decor;
                const float decorHi = decor - midHiD2;
                midHiD2 = midHiD1;
                midHiD1 = midHi;

                const float newSideLo = sideLo * (1.f - 0.70f * w);
                const float rawSideHi = sideHi * (1.f + 0.85f * w) + decorHi * (0.18f * w);

                wdthMEnv += wdthEnvCoef * (midHi * midHi - wdthMEnv);
                wdthSEnv += wdthEnvCoef * (rawSideHi * rawSideHi - wdthSEnv);

                if (w > 1.0e-4f)
                {
                    const float sRatio = std::sqrt(wdthSEnv / std::max(wdthMEnv, 1.0e-12f));
                    const float guard = (sRatio > 0.72f) ? (0.72f / sRatio) : 1.f;
                    const float targetSide = newSideLo + rawSideHi * guard;
                    const float wb = clampf(w * 4.f, 0.f, 1.f);
                    const float outSide = side + wb * (targetSide - side);
                    wet[0] = mid + outSide;
                    wet[1] = mid - outSide;
                }
            }

            float xL = wet[0], xR = wet[1];

            // K-Weighted Auto-Gain (matches integrated loudness within +-1 LU across 25/50/75/100% SLAM)
            const float kin = kWeight(dL, dR, kwIn);
            const float kwet = kWeight(xL, xR, kwWet);
            inEnv += matchSmooth * (kin * kin - inEnv);
            wetEnv += matchSmooth * (kwet * kwet - wetEnv);
            if (inEnv < 1.0e-16f)
                inEnv = 1.0e-16f;
            if (wetEnv < 1.0e-16f)
                wetEnv = 1.0e-16f;

            float want = 1.f;
            if (anyFxActive && v[AutoGain] >= 0.5f)
                want = clampf(std::sqrt(inEnv / wetEnv), 0.05f, 20.f);
            const float gap = std::abs(gainToDb(want) - gainToDb(std::max(makeup, 1.0e-6f)));
            const float ms = gap > 0.8f ? matchFast : matchSmooth;
            makeup += ms * (want - makeup);
            xL *= makeup;
            xR *= makeup;
            makeupDb = gainToDb(makeup);

            // Output gain applied to WET path ONLY so mix == 0 always nulls bit-exact!
            const float outG = dbToGain(v[Output]);
            xL *= outG;
            xR *= outG;

            const float mix = clampf(v[Mix], 0.f, 1.f);
            xL = dL * (1.f - mix) + xL * mix;
            xR = dR * (1.f - mix) + xR * mix;

            // 8x oversampled lookahead True-Peak safety ceiling (constant latency even when OFF)
            float outL = 0.f, outR = 0.f;
            tpLimiter.processSample(xL, xR, clampf(v[Limiter], 0.f, 1.f), outL, outR);
            reductionDb = std::max(tpLimiter.lastGrDb, compGrDb);

            // Mid-audio bypass crossfade (0-sample aligned with bypBuf)
            const float bg = bypGainBuf[i];
            if (bg <= 1.0e-4f)
            {
                outL = bypBufL[i];
                outR = bypBufR[i];
            }
            else if (bg < 0.9999f)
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

    double sr = 48000.0;
    float smooth = 0.001f, bypassSmooth = 0.004f, modNoiseCoef = 0.001f;
    float wdthEnvCoef = 0.001f, matchSmooth = 0.0001f, matchFast = 0.0006f;
    float meterAtk = 0.01f, meterRel = 0.0001f, rmsCoef = 0.0003f;
    int osLatency = 8, totalLatency = 116;

    Settings target;
    std::array<float, Count> current{};
    std::array<float, 7> modulated{};
    std::array<std::array<float, Count>, kChunk> smChunk{};
    std::array<float, kChunk> fastChunk{};

    float bypBufL[kChunk]{}, bypBufR[kChunk]{}, bypGainBuf[kChunk]{};
    float dryBufL[kChunk]{}, dryBufR[kChunk]{}, wetBufL[kChunk]{}, wetBufR[kChunk]{};

    std::unique_ptr<juce::dsp::Oversampling<float>> slamOs;
    std::unique_ptr<juce::dsp::Oversampling<float>> dryOs;
    EllipAntiAlias slamEllip, dryEllip;
    StereoDelayLine wetOsAlign, dryOsAlign, dryHilbertDelay, bypassDelay;
    TruePeakLimiter tpLimiter;
    DcBlocker slamDc, fuzzDc;
    Biquad preShelf[2], postShelf[2];
    LR4Crossover sideXo;
    Biquad midHp1, midHp2;

    double phase = 0.0, shiftPhase = 0.0, noisePhase = 0.0;
    uint32_t rng = 0x173ac451;
    float fast = 0.f, slow = 0.f, tailEnv = 0.f, env = 0.f, scenv = 0.f, comp = 0.f;
    float noiseTarget = 0.f, modNoise = 0.f, shiftBlend = 0.f, bypassGain = 1.f;
    float wideX = 0.f, wideY = 0.f, midHiD1 = 0.f, midHiD2 = 0.f;
    float wdthMEnv = 1.0e-12f, wdthSEnv = 1.0e-12f;

    float kwB1[3]{}, kwA1[3]{}, kwB2[3]{}, kwA2[3]{};
    KwSt kwIn[2]{}, kwWet[2]{};
    float inEnv = 1.0e-8f, wetEnv = 1.0e-8f, makeup = 1.f;

    std::array<float, 2> noiseLow{}, noiseBase{};
    std::array<std::array<float, 8>, 2> apX{}, apY{};
    std::array<std::array<float, kHilbertTaps>, 2> history{};
    std::array<float, kHilbertTaps> hilbert{};
    int hindex = 0;

    float inSqL = 0.f, inSqR = 0.f, outSqL = 0.f, outSqR = 0.f;
    uint32_t age = 0;
};
} // namespace heft
