#pragma once
#include "Parameters.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__SSE__) || defined(__x86_64__) || defined(_M_X64) || defined(_M_IX86)
#include <xmmintrin.h>
#define FEVER_HAS_FTZ 1
#if defined(__SSE2__) || defined(_M_X64) || defined(__x86_64__)
#define FEVER_HAS_DAZ 1
#else
#define FEVER_HAS_DAZ 0
#endif
#else
#define FEVER_HAS_FTZ 0
#define FEVER_HAS_DAZ 0
#endif

namespace fever
{
struct FlushDenormals
{
#if FEVER_HAS_FTZ
    unsigned int saved;
    FlushDenormals() noexcept
    {
        saved = _mm_getcsr();
        unsigned int m = saved | 0x8000;
#if FEVER_HAS_DAZ
        m |= 0x0040;
#endif
        _mm_setcsr(m);
    }
    ~FlushDenormals() noexcept { _mm_setcsr(saved); }
#else
    FlushDenormals() noexcept {}
#endif
};

inline float hermite(const float *b, int cap, int wr, float delay) noexcept
{
    delay = clampf(delay, 4.f, float(cap - 6));
    const float rp = float(wr) - delay;
    const int i = (int)std::floor(rp);
    const float f = rp - (float)i;
    auto at = [b, cap](int k) noexcept {
        int j = k % cap;
        if (j < 0)
            j += cap;
        return b[j];
    };
    const float ym1 = at(i - 1), y0 = at(i), y1 = at(i + 1), y2 = at(i + 2);
    const float c = (y1 - ym1) * 0.5f;
    const float v = y0 - y1;
    const float w = c + v;
    const float a = w + v + (y2 - y0) * 0.5f;
    const float bw = w + a;
    return (((a * f) - bw) * f + c) * f + y0;
}

inline float catmullRom(float y0, float y1, float y2, float y3, float t) noexcept
{
    const float c = (y2 - y0) * 0.5f;
    const float v = y1 - y2;
    const float w = c + v;
    const float a = w + v + (y3 - y1) * 0.5f;
    const float bw = w + a;
    return (((a * t) - bw) * t + c) * t + y1;
}

// Cytomic / Zavalishin TPT SVF, band-pass output.
struct Svf
{
    float ic1 = 0, ic2 = 0;
    float g = 0, a1 = 1, a2 = 0, a3 = 0, k = 1;
    void set(float hz, float q, double sr) noexcept
    {
        hz = clampf(hz, 20.f, float(sr * 0.45));
        q = clampf(q, 0.3f, 40.f);
        g = std::tan(float(kPiD * (double)hz / sr));
        k = 1.f / q;
        a1 = 1.f / (1.f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
    float bp(float x) noexcept
    {
        const float v3 = x - ic2;
        const float v1 = a1 * ic1 + a2 * v3;
        const float v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.f * v1 - ic1;
        ic2 = 2.f * v2 - ic2;
        return v1;
    }
    void clear() noexcept { ic1 = ic2 = 0; }
};

class Engine
{
  public:
    int getLatencySamples() const noexcept { return lookahead; }

    void prepare(double rate, int /*maxBlock*/)
    {
        FlushDenormals fz;
        sr = rate > 100 ? rate : 48000;
        lookahead = clampi((int)std::round(0.001 * sr), 16, 256); // 48 samples @ 48 kHz (1.0 ms)
        const int gcap = (int)std::max(sr * 2.0, 8192.0);
        const int hcap = (int)std::max(sr * 0.40, 2048.0);
        const int tcap = (int)std::max(sr * 0.20, 1024.0);
        grainL.assign((size_t)gcap, 0.f);
        grainR.assign((size_t)gcap, 0.f);
        grainLpL.assign((size_t)gcap, 0.f);
        grainLpR.assign((size_t)gcap, 0.f);
        grainCap = gcap;
        haloL.assign((size_t)hcap, 0.f);
        haloR.assign((size_t)hcap, 0.f);
        haloCap = hcap;
        for (int c = 0; c < 4; ++c)
        {
            combL[(size_t)c].assign((size_t)tcap, 0.f);
            combR[(size_t)c].assign((size_t)tcap, 0.f);
        }
        for (int c = 0; c < 2; ++c)
        {
            apL[(size_t)c].assign((size_t)tcap, 0.f);
            apR[(size_t)c].assign((size_t)tcap, 0.f);
        }
        tailCap = tcap;
        hilbBufL.assign((size_t)kHilbTaps * 2, 0.f);
        hilbBufR.assign((size_t)kHilbTaps * 2, 0.f);
        limDelayL.assign((size_t)lookahead, 0.f);
        limDelayR.assign((size_t)lookahead, 0.f);
        dryDelayL.assign((size_t)lookahead, 0.f);
        dryDelayR.assign((size_t)lookahead, 0.f);
        peakWin.assign((size_t)lookahead, 0.f);
        setupDelays();
        setupKWeight();
        setupHilbert();
        smooth = onePole(0.020, sr);
        sideMixSmooth = onePole(0.012, sr);
        heartMixSmooth = onePole(0.012, sr);
        limMixSmooth = onePole(0.008, sr);
        matchSmooth = onePole(0.40, sr);
        matchFast = onePole(0.060, sr);
        limAtt = onePole(0.00009, sr);
        limRel = onePole(0.080, sr);
        bypassSmooth = onePole(0.006, sr);
        hpCoeff = onePole(1.0 / (2.0 * kPiD * 300.0), sr);
        coldHp = onePole(1.0 / (2.0 * kPiD * 320.0), sr);
        riftLpCoeff = onePole(1.0 / (2.0 * kPiD * 4500.0), sr);
        dcCoeff = float(std::exp(-2.0 * kPiD * 15.0 / sr));
        hateHpL.setHp(sr, 180.f);
        hateHpR.setHp(sr, 180.f);
        aaLpL.setLp(sr, 7200.f);
        aaLpR.setLp(sr, 7200.f);
        bassMono1.setHp(sr, 130.f);
        bassMono2.setHp(sr, 130.f);
        for (int i = 0; i < Count; ++i)
            cur.v[(size_t)i] = sm.v[(size_t)i] = definitions[(size_t)i].initial;
        reset();
        static constexpr float kPeakQ[kPeaks] = { 6.8f, 7.0f, 6.5f, 6.5f };
        for (int i = 0; i < kPeaks; ++i)
        {
            peakL[(size_t)i].set(kPeakHz[i], kPeakQ[i], sr);
            peakR[(size_t)i].set(kPeakHz[i], kPeakQ[i], sr);
        }
    }

    void reset()
    {
        std::fill(grainL.begin(), grainL.end(), 0.f);
        std::fill(grainR.begin(), grainR.end(), 0.f);
        std::fill(grainLpL.begin(), grainLpL.end(), 0.f);
        std::fill(grainLpR.begin(), grainLpR.end(), 0.f);
        std::fill(haloL.begin(), haloL.end(), 0.f);
        std::fill(haloR.begin(), haloR.end(), 0.f);
        for (int c = 0; c < 4; ++c)
        {
            std::fill(combL[(size_t)c].begin(), combL[(size_t)c].end(), 0.f);
            std::fill(combR[(size_t)c].begin(), combR[(size_t)c].end(), 0.f);
            combIdx[(size_t)c] = 0;
        }
        for (int c = 0; c < 2; ++c)
        {
            std::fill(apL[(size_t)c].begin(), apL[(size_t)c].end(), 0.f);
            std::fill(apR[(size_t)c].begin(), apR[(size_t)c].end(), 0.f);
            apIdx[(size_t)c] = 0;
        }
        for (auto &g : grains)
            g = {};
        std::fill(limDelayL.begin(), limDelayL.end(), 0.f);
        std::fill(limDelayR.begin(), limDelayR.end(), 0.f);
        std::fill(dryDelayL.begin(), dryDelayL.end(), 0.f);
        std::fill(dryDelayR.begin(), dryDelayR.end(), 0.f);
        std::fill(peakWin.begin(), peakWin.end(), 0.f);
        delayIdx = 0;
        for (int i = 0; i < 4; ++i)
            tpHistL[i] = tpHistR[i] = 0.f;
        grainWrite = haloWrite = 0;
        spawnAcc = 0;
        ratioCursor = 0;
        hpL = hpR = hpZL = hpZR = 0;
        riftLpL = riftLpR = 0;
        dcXL = dcYL = dcXR = dcYR = 0;
        hateHpL.resetState();
        hateHpR.resetState();
        aaLpL.resetState();
        aaLpR.resetState();
        bassMono1.resetState();
        bassMono2.resetState();
        for (int i = 0; i < 4; ++i)
            coldHpL[i] = coldHpR[i] = 0;
        for (int i = 0; i < kPeaks; ++i)
        {
            peakL[(size_t)i].clear();
            peakR[(size_t)i].clear();
        }
        setupHilbert();
        hilbWrite = 0;
        haloPhaseUp = haloPhaseDn = 0;
        if (!hilbBufL.empty())
        {
            std::fill(hilbBufL.begin(), hilbBufL.end(), 0.f);
            std::fill(hilbBufR.begin(), hilbBufR.end(), 0.f);
        }
        limiter = 1;
        limMix = sm[LimiterOn] >= 0.5f ? 1.f : 0.f;
        heartMix = sm[Heartbeat] >= 0.5f ? 1.f : 0.f;
        makeup = 1;
        inEnv = wetEnv = 1.0e-16f;
        bypassGain = sm[Bypass] >= 0.5f ? 0.f : 1.f;
        reductionDb = makeupDb = meter = 0;
        heartPhase = 0;
        heartPulse = 0;
        effectiveFever = sm[FeverAmt];
        loveAmtSm = loveAmt(effectiveFever);
        hateAmtSm = hateAmt(effectiveFever);
        kwIn[0] = kwIn[1] = kwWet[0] = kwWet[1] = {};
        rng = 0xC31D4E5Bu;
        activeGrains = 0;
    }

    void set(const Settings &s) { cur = s; }

    void snap()
    {
        sm = cur;
        reset();
        bypassGain = sm[Bypass] >= 0.5f ? 0.f : 1.f;
        limMix = sm[LimiterOn] >= 0.5f ? 1.f : 0.f;
        heartMix = sm[Heartbeat] >= 0.5f ? 1.f : 0.f;
        effectiveFever = sm[FeverAmt];
        loveAmtSm = loveAmt(effectiveFever);
        hateAmtSm = hateAmt(effectiveFever);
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
        const int rateIdx = clampi((int)std::round(sm[HeartRate]), 0, syncCount - 1);
        const double beats = syncBeats[rateIdx];
        if (sm[Heartbeat] >= 0.5f && hostPlaying)
            heartPhase = (float)(hostPpq / beats - std::floor(hostPpq / beats));
        const double phaseInc = ((double)tempo / 60.0) / beats / sr;

        for (int i = 0; i < n; ++i)
        {
            tickSmooth();

            float l = clean(left[i]);
            float r = clean(mono ? l : right[i]);
            const float dryL = l, dryR = r;

            // Always advance the dry delay line so PDC is constant across bypass/mix=0/active.
            const float dryDelL = dryDelayL[(size_t)delayIdx];
            const float dryDelR = dryDelayR[(size_t)delayIdx];
            dryDelayL[(size_t)delayIdx] = dryL;
            dryDelayR[(size_t)delayIdx] = dryR;

            bypassGain += bypassSmooth * ((sm[Bypass] >= 0.5f ? 0.f : 1.f) - bypassGain);
            if (bypassGain < 1.0e-5f)
            {
                limDelayL[(size_t)delayIdx] = dryL;
                limDelayR[(size_t)delayIdx] = dryR;
                peakWin[(size_t)delayIdx] = 0.f;
                delayIdx = (delayIdx + 1) % lookahead;
                left[i] = dryDelL;
                if (!mono)
                    right[i] = dryDelR;
                if (hostPlaying)
                    hostPpq += (tempo / 60.0) / sr;
                continue;
            }

            // Smooth Heartbeat toggle (12 ms ramp) so toggling Heartbeat mid-audio is click-free.
            const float heartTarget = sm[Heartbeat] >= 0.5f ? 1.f : 0.f;
            heartMix += heartMixSmooth * (heartTarget - heartMix);
            if (heartMix > 1.0e-5f)
            {
                heartPhase = (float)(heartPhase + phaseInc);
                if (heartPhase >= 1.f)
                    heartPhase -= (float)std::floor(heartPhase);
                heartPulse = 0.5f + 0.5f * std::cos(float(2.0 * kPiD * (double)heartPhase));
                const float depth = sm[HeartDepth];
                effectiveFever = clampf(sm[FeverAmt] + heartMix * depth * (heartPulse - 0.5f), 0.f, 1.f);
            }
            else
            {
                heartPulse = 0;
                effectiveFever = sm[FeverAmt];
            }

            const float loveTarget = loveAmt(effectiveFever);
            const float hateTarget = hateAmt(effectiveFever);
            loveAmtSm += sideMixSmooth * (loveTarget - loveAmtSm);
            hateAmtSm += sideMixSmooth * (hateTarget - hateAmtSm);
            const float love = (loveTarget < 1.0e-6f && loveAmtSm < 1.0e-6f) ? 0.f : loveAmtSm;
            const float hate = (hateTarget < 1.0e-6f && hateAmtSm < 1.0e-6f) ? 0.f : hateAmtSm;

            float cL = 0, cR = 0, sL = 0, sR = 0;
            const float lpInL = aaLpL.run(l);
            const float lpInR = aaLpR.run(r);
            if (love > 1.0e-5f || activeGrains > 0)
                tickLove(l, r, lpInL, lpInR, cL, cR, love);
            else
            {
                grainWrite = (grainWrite + 1) % grainCap;
                grainL[(size_t)grainWrite] = l;
                grainR[(size_t)grainWrite] = r;
                grainLpL[(size_t)grainWrite] = lpInL;
                grainLpR[(size_t)grainWrite] = lpInR;
            }
            if (hate > 1.0e-5f)
                tickHate(l, r, sL, sR);
            else
                decayHateIdle(l, r);

            float wL = love * cL + hate * sL;
            float wR = love * cR + hate * sR;

            if (love > 0.f || hate > 0.f || activeGrains > 0)
            {
                // 15 Hz DC blocker on the wet delta only (preserves bit-exact dry null at neutral).
                const float yL = wL - dcXL + dcCoeff * dcYL;
                dcXL = wL;
                dcYL = clean(yL);
                const float yR = wR - dcXR + dcCoeff * dcYR;
                dcXR = wR;
                dcYR = clean(yR);
                wL = dcYL;
                wR = dcYR;

                // 130 Hz LR4 side-only bass-mono on wet delta so < 120 Hz stays rock-solid mono.
                const float mid = 0.5f * (wL + wR);
                float side = 0.5f * (wL - wR);
                side = bassMono2.run(bassMono1.run(side));
                wL = mid + side;
                wR = mid - side;
            }

            float xL = clean(dryL + wL);
            float xR = clean(dryR + wR);

            const float kin = kWeight(dryL, dryR, kwIn);
            const float kwet = kWeight(xL, xR, kwWet);
            const float inSq = kin * kin, wetSq = kwet * kwet;
            inEnv += matchSmooth * (inSq - inEnv);
            wetEnv += matchSmooth * (wetSq - wetEnv);
            if (inEnv < 1.0e-16f)
                inEnv = 1.0e-16f;
            if (wetEnv < 1.0e-16f)
                wetEnv = 1.0e-16f;
            float want = 1.f;
            if (sm[GainMatch] >= 0.5f)
                want = clampf(std::sqrt(inEnv / wetEnv), 0.01f, 100.f);
            const float gap = std::abs(gainToDb(want) - gainToDb(std::max(makeup, 1.0e-6f)));
            const float ms = gap > 0.8f ? matchFast : matchSmooth;
            makeup += ms * (want - makeup);
            xL *= makeup;
            xR *= makeup;
            makeupDb = gainToDb(makeup);

            const float mix = sm[Mix];
            xL = dryL * (1.f - mix) + xL * mix;
            xR = dryR * (1.f - mix) + xR * mix;

            const float outG = dbToGain(sm[Output]);
            xL *= outG;
            xR *= outG;

            // 4x oversampled true-peak lookahead limiter with click-free 8 ms enable crossfade.
            const float delL = limDelayL[(size_t)delayIdx];
            const float delR = limDelayR[(size_t)delayIdx];
            limDelayL[(size_t)delayIdx] = xL;
            limDelayR[(size_t)delayIdx] = xR;

            tpHistL[0] = tpHistL[1];
            tpHistL[1] = tpHistL[2];
            tpHistL[2] = tpHistL[3];
            tpHistL[3] = xL;
            tpHistR[0] = tpHistR[1];
            tpHistR[1] = tpHistR[2];
            tpHistR[2] = tpHistR[3];
            tpHistR[3] = xR;

            float tp = std::max(std::abs(tpHistL[2]), std::abs(tpHistR[2]));
            tp = std::max(tp, std::max(std::abs(xL), std::abs(xR)));
            for (int k = 1; k <= 3; ++k)
            {
                const float t = 0.25f * (float)k;
                const float pL = std::abs(catmullRom(tpHistL[0], tpHistL[1], tpHistL[2], tpHistL[3], t));
                const float pR = std::abs(catmullRom(tpHistR[0], tpHistR[1], tpHistR[2], tpHistR[3], t));
                tp = std::max(tp, std::max(pL, pR));
            }
            peakWin[(size_t)delayIdx] = tp * 1.045f;
            delayIdx = (delayIdx + 1) % lookahead;

            const float limTarget = sm[LimiterOn] >= 0.5f ? 1.f : 0.f;
            limMix += limMixSmooth * (limTarget - limMix);

            // Always track lookahead envelope so toggling LimiterOn mid-audio is 100% click-free.
            float winPk = 0.f;
            for (int k = 0; k < lookahead; ++k)
                if (peakWin[(size_t)k] > winPk)
                    winPk = peakWin[(size_t)k];
            const float need = winPk > kTpCeiling ? (kTpCeiling / winPk) : 1.f;
            limiter = need < limiter ? (limiter + limAtt * (need - limiter))
                                     : (limiter + limRel * (need - limiter));

            float outL = delL;
            float outR = delR;
            if (limMix > 1.0e-5f)
            {
                const float delPk = std::max(std::abs(delL), std::abs(delR));
                const float safeGain = delPk > kTpCeiling ? std::min(limiter, kTpCeiling / delPk) : limiter;
                const float limL = clampf(delL * safeGain, -kTpCeiling, kTpCeiling);
                const float limR = clampf(delR * safeGain, -kTpCeiling, kTpCeiling);
                outL = delL + limMix * (limL - delL);
                outR = delR + limMix * (limR - delR);
                reductionDb = -gainToDb(std::max(safeGain, 1.0e-8f)) * limMix;
            }
            else
            {
                reductionDb = 0.f;
            }

            if (bypassGain < 0.9999f)
            {
                outL = dryDelL + bypassGain * (outL - dryDelL);
                outR = dryDelR + bypassGain * (outR - dryDelR);
            }

            outL = clean(outL);
            outR = clean(outR);
            left[i] = outL;
            if (!mono)
                right[i] = outR;
            const float pk = std::max(std::abs(outL), std::abs(outR));
            meter += 0.01f * (pk - meter);

            if (hostPlaying)
            {
                hostPpq += (tempo / 60.0) / sr;
            }
        }
    }

    float reductionDb = 0, makeupDb = 0, meter = 0;
    float heartPhase = 0, heartPulse = 0, effectiveFever = 0.5f;
    float loveAmtSm = 0, hateAmtSm = 0;
    int activeGrains = 0;
    Settings sm;

  private:
    struct Grain
    {
        bool on = false;
        double delay = 0, ratio = 1;
        float env = 0, envInc = 0, gain = 0, panL = 1, panR = 1;
    };
    static constexpr int kHilbTaps = 65;
    static constexpr int kHilbLat = 32;
    struct KwSt
    {
        float z1 = 0, z2 = 0, y1 = 0, y2 = 0;
        float r1 = 0, r2 = 0, q1 = 0, q2 = 0;
    };
    struct Biquad2
    {
        float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        void setHp(double srate, float hz)
        {
            const float w = std::tan(float(kPiD) * hz / float(srate));
            const float n = 1.f / (1.f + 1.41421356f * w + w * w);
            b0 = n;
            b1 = -2.f * n;
            b2 = n;
            a1 = 2.f * (w * w - 1.f) * n;
            a2 = (1.f - 1.41421356f * w + w * w) * n;
            resetState();
        }
        void setLp(double srate, float hz)
        {
            const float w = std::tan(float(kPiD) * hz / float(srate));
            const float n = 1.f / (1.f + 1.41421356f * w + w * w);
            b0 = w * w * n;
            b1 = 2.f * b0;
            b2 = b0;
            a1 = 2.f * (w * w - 1.f) * n;
            a2 = (1.f - 1.41421356f * w + w * w) * n;
            resetState();
        }
        void resetState() { x1 = x2 = y1 = y2 = 0; }
        float run(float x) noexcept
        {
            const float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = std::isfinite(y) ? y : 0.f;
            return y1;
        }
    };

    Settings cur;
    double sr = 48000;
    int lookahead = 48;
    float smooth = 0.001f, sideMixSmooth = 0.002f, heartMixSmooth = 0.002f, limMixSmooth = 0.003f;
    float matchSmooth = 0.001f, matchFast = 0.01f, limAtt = 0.08f, limRel = 0.001f, bypassSmooth = 0.01f;
    float tempo = 120;
    double hostPpq = 0;
    bool hostPlaying = false;
    float limiter = 1, limMix = 1, heartMix = 0, makeup = 1, inEnv = 1.0e-6f, wetEnv = 1.0e-6f, bypassGain = 1;
    float hpCoeff = 0.01f, coldHp = 0.01f, riftLpCoeff = 0.25f, dcCoeff = 0.998f;
    float hpL = 0, hpR = 0, hpZL = 0, hpZR = 0;
    float riftLpL = 0, riftLpR = 0;
    float dcXL = 0, dcYL = 0, dcXR = 0, dcYR = 0;
    Biquad2 hateHpL, hateHpR, aaLpL, aaLpR, bassMono1, bassMono2;
    float coldHpL[4]{}, coldHpR[4]{};

    std::vector<float> grainL, grainR, grainLpL, grainLpR, haloL, haloR;
    std::vector<float> limDelayL, limDelayR, dryDelayL, dryDelayR, peakWin;
    int delayIdx = 0;
    float tpHistL[4]{}, tpHistR[4]{};
    std::array<std::vector<float>, 4> combL, combR;
    std::array<std::vector<float>, 2> apL, apR;
    int grainCap = 0, haloCap = 0, tailCap = 0;
    int grainWrite = 0, haloWrite = 0;
    int combLen[4]{}, apLen[2]{}, combIdx[4]{}, apIdx[2]{};
    std::array<Grain, kMaxGrains> grains{};
    float spawnAcc = 0;
    int ratioCursor = 0;
    std::array<Svf, kPeaks> peakL{}, peakR{};
    float hilb[kHilbTaps]{};
    std::vector<float> hilbBufL, hilbBufR;
    int hilbWrite = 0;
    double haloPhaseUp = 0, haloPhaseDn = 0;
    KwSt kwIn[2]{}, kwWet[2]{};
    float kwB1[3]{}, kwA1[3]{}, kwB2[3]{}, kwA2[3]{};
    uint32_t rng = 0xC31D4E5Bu;

    float rand01() noexcept
    {
        rng = rng * 1664525u + 1013904223u;
        return float((rng >> 8) & 0x00FFFFFFu) * (1.f / 16777216.f);
    }

    void tickSmooth() noexcept
    {
        for (int i = 0; i < Count; ++i)
        {
            if (i == Bypass || i == GainMatch || i == LimiterOn || i == Heartbeat || i == HeartRate ||
                i == ReduceMotion)
                sm.v[(size_t)i] = cur.v[(size_t)i];
            else
                sm.v[(size_t)i] += smooth * (cur.v[(size_t)i] - sm.v[(size_t)i]);
        }
    }

    void setupDelays()
    {
        const float combMs[4] = { 30.11f, 37.13f, 43.71f, 53.17f };
        const float apMs[2] = { 7.31f, 11.17f };
        for (int i = 0; i < 4; ++i)
            combLen[i] = clampi((int)std::round(combMs[i] * 0.001 * sr), 16, tailCap - 2);
        for (int i = 0; i < 2; ++i)
            apLen[i] = clampi((int)std::round(apMs[i] * 0.001 * sr), 8, tailCap - 2);
    }

    void spawnGrain(float love, float density, float spread) noexcept
    {
        (void)love;
        int slot = -1;
        for (int i = 0; i < kMaxGrains; ++i)
            if (!grains[(size_t)i].on)
            {
                slot = i;
                break;
            }
        if (slot < 0)
            return;
        auto &g = grains[(size_t)slot];
        const float ratio0 = kRatio[ratioCursor];
        ratioCursor = (ratioCursor + 1) % kRatios;
        const float cents = (spread > 1.0e-5f) ? (rand01() * 2.f - 1.f) * kSpreadCents * spread : 0.f;
        g.ratio = ratio0 * centsToRatio(cents);
        const float glen = float((0.220 + 0.060 * (1.f - density)) * sr);
        g.env = 0;
        g.envInc = 1.f / std::max(glen, 64.f);
        const float need = glen * (float)std::max(g.ratio, 1.0) + float(0.030 * sr);
        const float extra = float(0.050 * sr) * (0.2f + 0.8f * rand01());
        g.delay = need + extra;
        if (g.delay > float(grainCap - 16))
            g.delay = float(grainCap - 16);
        const float pan = 0.5f + (spread > 1.0e-5f ? (rand01() * 2.f - 1.f) * 0.5f * spread : 0.f);
        const float a = clampf(pan, 0.f, 1.f);
        g.panL = std::sqrt(1.f - a);
        g.panR = std::sqrt(a);
        const float tip = (ratio0 == 3.f) ? 0.85f : 1.15f;
        g.gain = 0.28f * tip;
        g.on = true;
    }

    void tickLove(float l, float r, float lpL, float lpR, float &oL, float &oR, float love) noexcept
    {
        grainWrite = (grainWrite + 1) % grainCap;
        grainL[(size_t)grainWrite] = l;
        grainR[(size_t)grainWrite] = r;
        grainLpL[(size_t)grainWrite] = lpL;
        grainLpR[(size_t)grainWrite] = lpR;

        const float density = sm[SideA];
        const float spread = sm[SideB];
        const float rate = (4.f + density * 16.f) * (float)kRatios;
        if (love > 1.0e-4f)
        {
            spawnAcc += rate / float(sr);
            while (spawnAcc >= 1.f)
            {
                spawnAcc -= 1.f;
                spawnGrain(love, density, spread);
            }
        }

        oL = oR = 0;
        int live = 0;
        for (int i = 0; i < kMaxGrains; ++i)
        {
            auto &g = grains[(size_t)i];
            if (!g.on)
                continue;
            g.delay -= (g.ratio - 1.0);
            g.env += g.envInc;
            if (g.env >= 1.f || g.delay < 10.0 || g.delay > double(grainCap - 16))
            {
                g.on = false;
                continue;
            }
            ++live;
            const float w = 0.5f - 0.5f * std::cos(float(2.0 * kPiD * (double)g.env));
            const float *srcL = (g.ratio > 1.4) ? grainLpL.data() : grainL.data();
            const float *srcR = (g.ratio > 1.4) ? grainLpR.data() : grainR.data();
            const float sL = hermite(srcL, grainCap, grainWrite, (float)g.delay);
            const float sR = hermite(srcR, grainCap, grainWrite, (float)g.delay);
            oL += sL * w * g.gain * g.panL;
            oR += sR * w * g.gain * g.panR;
        }
        activeGrains = live;
        oL = clean(oL);
        oR = clean(oR);
    }

    float tickAllpass(std::vector<float> &buf, int idx, int len, float x, float coef) noexcept
    {
        const int i = idx % len;
        const float d = buf[(size_t)i];
        const float y = -x * coef + d;
        buf[(size_t)i] = x + y * coef;
        return y;
    }

    float tickComb(std::vector<float> &buf, int idx, int len, float x, float fb, float &hpz) noexcept
    {
        const int i = idx % len;
        const float d = buf[(size_t)i];
        const float hp = d - (hpz += coldHp * (d - hpz));
        buf[(size_t)i] = clean(x + hp * fb);
        return hp;
    }

    void setupHilbert()
    {
        for (int k = 0; k < kHilbTaps; ++k)
        {
            const int n = k - kHilbLat;
            if (n != 0 && (n % 2 != 0))
            {
                const float w = 0.42f - 0.5f * std::cos(float(2.0 * kPiD * k / (kHilbTaps - 1))) +
                                0.08f * std::cos(float(4.0 * kPiD * k / (kHilbTaps - 1)));
                hilb[k] = float(2.0 / (kPiD * n)) * w;
            }
            else
                hilb[k] = 0;
        }
    }

    void tickHilbert(float inL, float inR, float &reL, float &imL, float &reR, float &imR) noexcept
    {
        const int cap = kHilbTaps * 2;
        hilbWrite = (hilbWrite + 1) % cap;
        hilbBufL[(size_t)hilbWrite] = inL;
        hilbBufR[(size_t)hilbWrite] = inR;
        auto at = [cap](const std::vector<float> &b, int wr, int d) noexcept {
            int j = wr - d;
            j %= cap;
            if (j < 0)
                j += cap;
            return b[(size_t)j];
        };
        reL = at(hilbBufL, hilbWrite, kHilbLat);
        reR = at(hilbBufR, hilbWrite, kHilbLat);
        imL = imR = 0;
        for (int k = 0; k < kHilbTaps; ++k)
        {
            if (hilb[k] == 0)
                continue;
            imL += hilb[k] * at(hilbBufL, hilbWrite, k);
            imR += hilb[k] * at(hilbBufR, hilbWrite, k);
        }
    }

    void tickHate(float l, float r, float &oL, float &oR) noexcept
    {
        hpZL += hpCoeff * (l - hpZL);
        hpZR += hpCoeff * (r - hpZR);
        const float inL = l - hpZL;
        const float inR = r - hpZR;

        // Weighted inharmonic resonator bank (tames 2-6 kHz presence harshness while preserving all 4 peaks).
        static constexpr float kPeakW[kPeaks] = { -0.65f, 0.95f, 0.65f, 0.45f };
        float resL = 0, resR = 0;
        for (int i = 0; i < kPeaks; ++i)
        {
            resL += peakL[(size_t)i].bp(inL) * kPeakW[i];
            resR += peakR[(size_t)i].bp(inR) * kPeakW[i];
        }
        resL *= 0.80f;
        resR *= 0.80f;

        const float freeze = sm[SideA];
        const float rt = tailRt60(freeze);
        float cL[4], cR[4];
        const float feedL = (inL + 0.25f * resL) * 0.35f;
        const float feedR = (inR + 0.25f * resR) * 0.35f;
        for (int i = 0; i < 4; ++i)
        {
            const float delaySec = (float)combLen[i] / (float)sr;
            const float fb = std::pow(10.f, -3.f * delaySec / std::max(rt, 0.05f));
            const int ci = combIdx[i];
            cL[i] = tickComb(combL[(size_t)i], ci, combLen[i], feedL, clampf(fb, 0.f, 0.98f), coldHpL[i]);
            cR[i] = tickComb(combR[(size_t)i], ci, combLen[i], feedR, clampf(fb, 0.f, 0.98f), coldHpR[i]);
            combIdx[i] = (ci + 1) % combLen[i];
        }
        const float mL0 = 0.5f * (cL[0] + cL[1] + cL[2] + cL[3]);
        const float mR0 = 0.5f * (cR[0] + cR[1] + cR[2] + cR[3]);
        float aL = tickAllpass(apL[0], apIdx[0], apLen[0], mL0, 0.5f);
        aL = tickAllpass(apL[1], apIdx[1], apLen[1], aL, 0.5f);
        float aR = tickAllpass(apR[0], apIdx[0], apLen[0], mR0, 0.5f);
        aR = tickAllpass(apR[1], apIdx[1], apLen[1], aR, 0.5f);
        apIdx[0] = (apIdx[0] + 1) % apLen[0];
        apIdx[1] = (apIdx[1] + 1) % apLen[1];
        // Cohesive stereo field (keeps > 400 Hz stereo correlation positive even on wide bass stems).
        const float tailL = 0.82f * aL + 0.18f * aR;
        const float tailR = 0.82f * aR + 0.18f * aL;

        const float haloAmt = sm[SideB];
        float hL = 0, hR = 0;
        if (haloAmt > 1.0e-4f)
        {
            float reL, imL, reR, imR;
            tickHilbert(inL + 0.15f * resL, inR + 0.15f * resR, reL, imL, reR, imR);
            haloPhaseUp += 2.0 * kPiD * (double)kHaloUpHz / sr;
            haloPhaseDn += 2.0 * kPiD * (double)kHaloDnHz / sr;
            if (haloPhaseUp > 2.0 * kPiD)
                haloPhaseUp -= 2.0 * kPiD * std::floor(haloPhaseUp / (2.0 * kPiD));
            if (haloPhaseDn < -2.0 * kPiD)
                haloPhaseDn += 2.0 * kPiD * std::floor(-haloPhaseDn / (2.0 * kPiD));
            const float cU = (float)std::cos(haloPhaseUp), sU = (float)std::sin(haloPhaseUp);
            const float cD = (float)std::cos(haloPhaseDn), sD = (float)std::sin(haloPhaseDn);
            const float uL = reL * cU - imL * sU;
            const float uR = reR * cU - imR * sU;
            const float dL = reL * cD - imL * sD;
            const float dR = reR * cD - imR * sD;
            hL = 0.78f * uL + 0.62f * dL;
            hR = 0.62f * uR + 0.78f * dR;
        }
        else
        {
            float reL, imL, reR, imR;
            tickHilbert(inL, inR, reL, imL, reR, imR);
            (void)reL;
            (void)imL;
            (void)reR;
            (void)imR;
        }

        oL = clean(resL * 0.52f + tailL * 0.50f + hL * haloAmt * 0.45f);
        oR = clean(resR * 0.52f + tailR * 0.50f + hR * haloAmt * 0.45f);
        // Gentle 4.5 kHz damping LP + 180 Hz HPF on the rift wet path.
        riftLpL += riftLpCoeff * (oL - riftLpL);
        riftLpR += riftLpCoeff * (oR - riftLpR);
        oL = hateHpL.run(riftLpL);
        oR = hateHpR.run(riftLpR);
    }

    void decayHateIdle(float l, float r) noexcept
    {
        // Keep input HPF and Hilbert delay primed so sweeping FEVER across 0.5 is click-free.
        hpZL += hpCoeff * (l - hpZL);
        hpZR += hpCoeff * (r - hpZR);
        const float inL = l - hpZL;
        const float inR = r - hpZR;
        float reL, imL, reR, imR;
        tickHilbert(inL, inR, reL, imL, reR, imR);
        (void)reL;
        (void)imL;
        (void)reR;
        (void)imR;
        for (int i = 0; i < 4; ++i)
        {
            if (combIdx[i] >= 0 && combLen[i] > 0)
            {
                const int j = combIdx[i];
                if ((size_t)j < combL[(size_t)i].size())
                    combL[(size_t)i][(size_t)j] *= 0.995f;
                if ((size_t)j < combR[(size_t)i].size())
                    combR[(size_t)i][(size_t)j] *= 0.995f;
                combIdx[i] = (combIdx[i] + 1) % combLen[i];
            }
        }
    }

    void setupKWeight()
    {
        kwB1[0] = 1.53512485958697f;
        kwB1[1] = -2.69169618940638f;
        kwB1[2] = 1.19839281085285f;
        kwA1[0] = 1;
        kwA1[1] = -1.69065929318241f;
        kwA1[2] = 0.73248077421585f;
        kwB2[0] = 1;
        kwB2[1] = -2;
        kwB2[2] = 1;
        kwA2[0] = 1;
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
};

} // namespace fever
