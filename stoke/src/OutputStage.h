#pragma once
#include <algorithm>
#include <array>
#include <cmath>

namespace stoke::out
{

inline float osClean(float x) noexcept
{
    return (std::isfinite(x) && std::fabs(x) < 1.0e6f) ? (std::fabs(x) < 1.0e-20f ? 0.0f : x) : 0.0f;
}

inline double osBesselI0(double x) noexcept
{
    double sum = 1.0, term = 1.0;
    const double q = x * x * 0.25;
    for (int k = 1; k < 64; ++k)
    {
        term *= q / (double)(k * k);
        sum += term;
        if (term < 1e-17 * sum)
            break;
    }
    return sum;
}

inline double kaiserWin(double u, double beta) noexcept
{
    if (u <= -1.0 || u >= 1.0)
        return 0.0;
    return osBesselI0(beta * std::sqrt(std::max(0.0, 1.0 - u * u))) / osBesselI0(beta);
}

// 8x, 32-tap Kaiser (beta 9) windowed-sinc true-peak interpolator (7 fractional phases).
struct TpTables
{
    static constexpr int kTpTaps = 32, kTpHalf = 16, kTpOs = 8;
    double tp[kTpOs - 1][kTpTaps]{};
    TpTables()
    {
        for (int q = 0; q < kTpOs - 1; ++q)
        {
            const double ph = (double)(q + 1) / (double)kTpOs;
            double sum = 0.0;
            for (int t = 0; t < kTpTaps; ++t)
            {
                const double x = (double)(t - kTpHalf + 1) - ph;
                const double sc = std::fabs(x) < 1e-12
                                      ? 1.0
                                      : std::sin(3.14159265358979323846 * x) /
                                            (3.14159265358979323846 * x);
                const double v = sc * kaiserWin(x / (double)kTpHalf, 9.0);
                tp[q][t] = v;
                sum += v;
            }
            for (int t = 0; t < kTpTaps; ++t)
                tp[q][t] /= (sum != 0.0 ? sum : 1.0);
        }
    }
};

inline const TpTables &tpTables()
{
    static const TpTables t;
    return t;
}

// Side-only 120 Hz LR4 bass-mono filter (keeps < 120 Hz mono while preserving 120-250 Hz low-mid width).
// Mid is untouched so mono signals and 50% dry/wet blends stay phase-aligned.
struct SideBassMono
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double s1x1 = 0, s1x2 = 0, s1y1 = 0, s1y2 = 0;
    double s2x1 = 0, s2x2 = 0, s2y1 = 0, s2y2 = 0;

    void prepare(double fs) noexcept
    {
        const double w0 = 2.0 * 3.14159265358979323846 * 120.0 / std::max(fs, 8000.0);
        const double cw = std::cos(w0), sw = std::sin(w0);
        const double alpha = sw / std::sqrt(2.0);
        const double a0 = 1.0 + alpha;
        b0 = (1.0 + cw) * 0.5 / a0;
        b1 = -(1.0 + cw) / a0;
        b2 = b0;
        a1 = -2.0 * cw / a0;
        a2 = (1.0 - alpha) / a0;
        reset();
    }

    void reset() noexcept
    {
        s1x1 = s1x2 = s1y1 = s1y2 = 0.0;
        s2x1 = s2x2 = s2y1 = s2y2 = 0.0;
    }

    inline float tick(float side) noexcept
    {
        const double x = (double)side;
        const double y1 = b0 * x + b1 * s1x1 + b2 * s1x2 - a1 * s1y1 - a2 * s1y2;
        s1x2 = s1x1; s1x1 = x; s1y2 = s1y1; s1y1 = y1;
        const double y2 = b0 * y1 + b1 * s2x1 + b2 * s2x2 - a1 * s2y1 - a2 * s2y2;
        s2x2 = s2x1; s2x1 = y1; s2y2 = s2y1; s2y1 = y2;
        return (float)y2;
    }
};

// Constant 1 ms (48-sample at 48 kHz) look-ahead true-peak limiter (-1.00 dBTP ceiling)
// with matched dry delay for bit-exact click-free bypass and TP-off +6 dBFS headroom.
class TruePeakStage
{
  public:
    static constexpr int kMaxLookahead = 256;

    void prepare(double sampleRate) noexcept
    {
        fs = sampleRate > 1000.0 ? sampleRate : 48000.0;
        limLa = std::clamp((int)std::lround(0.001 * fs), 1, kMaxLookahead);
        limHoldLen = std::max(1, (int)std::lround(0.020 * fs));
        limAtkC = 1.0f - std::pow(1e-4f, 1.0f / (float)limLa);
        limRelC = 1.0f - std::exp(-1.0f / (float)(0.150 * fs));
        rampStep = 1.0f / std::max(1.0f, (float)(0.010 * fs));
        pdcR = std::exp(-2.0 * 3.14159265358979323846 * 3.0 / fs);
        tpTables();
        reset();
    }

    int latency() const noexcept { return limLa; }

    void reset() noexcept
    {
        limW = 0;
        limHold = 0;
        limiter = 1.0f;
        tpActive = 0;
        tpHw = 0;
        primed = false;
        tpG = 1.0f;
        bpG = 1.0f;
        limL.fill(0.0f);
        limR.fill(0.0f);
        dryL.fill(0.0f);
        dryR.fill(0.0f);
        limA.fill(0.0f);
        for (auto &h : tpHist)
            h.fill(0.0f);
        pdcX = { 0.0, 0.0 };
        pdcY = { 0.0, 0.0 };
        reductionDb = 0.0f;
    }

    void snap(bool tpEnable, bool bypassed) noexcept
    {
        tpG = tpEnable ? 1.0f : 0.0f;
        bpG = bypassed ? 0.0f : 1.0f;
        primed = true;
    }

    inline void tick(float wetL, float wetR, float inL, float inR, bool tpEnable, bool bypassed,
                     bool isNeutral, float &outL, float &outR) noexcept
    {
        if (!primed)
        {
            tpG = tpEnable ? 1.0f : 0.0f;
            bpG = bypassed ? 0.0f : 1.0f;
            primed = true;
        }

        const float tpTarget = tpEnable ? 1.0f : 0.0f;
        if (tpG < tpTarget)
            tpG = std::min(tpTarget, tpG + rampStep);
        else if (tpG > tpTarget)
            tpG = std::max(tpTarget, tpG - rampStep);

        const float bpTarget = bypassed ? 0.0f : 1.0f;
        if (bpG < bpTarget)
            bpG = std::min(bpTarget, bpG + rampStep);
        else if (bpG > bpTarget)
            bpG = std::max(bpTarget, bpG - rampStep);

        const float tg = 0.5f - 0.5f * std::cos(3.14159265358979323846f * tpG);
        const float bg = 0.5f - 0.5f * std::cos(3.14159265358979323846f * bpG);

        const float l = osClean(wetL);
        const float r = osClean(wetR);
        const float absPk = std::max(std::fabs(l), std::fabs(r));

        tpHist[0][(size_t)tpHw] = l;
        tpHist[0][(size_t)(tpHw + TpTables::kTpTaps)] = l;
        tpHist[1][(size_t)tpHw] = r;
        tpHist[1][(size_t)(tpHw + TpTables::kTpTaps)] = r;
        if (++tpHw == TpTables::kTpTaps)
            tpHw = 0;

        float det = absPk;
        if (absPk > 0.28f)
            tpActive = TpTables::kTpTaps + 2;
        if (tpActive > 0)
        {
            --tpActive;
            const auto &tbl = tpTables();
            for (int ch = 0; ch < 2; ++ch)
            {
                const float *s = &tpHist[(size_t)ch][(size_t)tpHw];
                float pk = 0.0f;
                for (int q = 0; q < TpTables::kTpOs - 1; ++q)
                {
                    double acc = 0.0;
                    for (int k = 0; k < TpTables::kTpTaps; ++k)
                        acc += (double)s[k] * tbl.tp[q][k];
                    pk = std::max(pk, (float)std::fabs(acc));
                }
                det = std::max(det, pk);
            }
        }
        det *= 1.02f;

        const float dl = limL[(size_t)limW];
        const float dr = limR[(size_t)limW];
        const float ddl = dryL[(size_t)limW];
        const float ddr = dryR[(size_t)limW];
        limL[(size_t)limW] = l;
        limR[(size_t)limW] = r;
        dryL[(size_t)limW] = inL;
        dryR[(size_t)limW] = inR;
        limA[(size_t)limW] = std::max(det, absPk);
        if (++limW == limLa)
            limW = 0;

        float a = 0.0f;
        for (int k = 0; k < limLa; ++k)
            a = std::max(a, limA[(size_t)k]);

        constexpr float thrOn = 0.800f;  // -1.94 dB internal ceiling -> guarantees <= -1.00 dBTP
        constexpr float thrOff = 0.995f; // 0 dBFS lookahead ceiling for TP-off processed path (zero 1x aliasing)
        const float effThr = isNeutral ? 1.0e9f : (thrOff + tg * (thrOn - thrOff));
        const float want = a > effThr ? effThr / a : 1.0f;
        if (want < limiter)
        {
            limiter += (want - limiter) * limAtkC;
            limHold = limHoldLen;
        }
        else if (a > effThr && want <= limiter * 1.01f)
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
        if (!std::isfinite(limiter) || limiter <= 0.0f)
            limiter = 1.0f;
        if (limiter > 0.9999995f && want >= 1.0f && limHold == 0)
            limiter = 1.0f;

        float yL = dl;
        float yR = dr;
        const float g = isNeutral ? 1.0f : limiter;
        if (g < 1.0f)
        {
            yL = osClean(dl * g);
            yR = osClean(dr * g);
            // Post-limiter 3 Hz DC blocker active only while limiting
            const double dcl = (double)yL - pdcX[0] + pdcR * pdcY[0];
            pdcX[0] = (double)yL; pdcY[0] = dcl;
            const double dcr = (double)yR - pdcX[1] + pdcR * pdcY[1];
            pdcX[1] = (double)yR; pdcY[1] = dcr;
            const float dcMix = std::clamp((1.0f - g) * 8.0f, 0.0f, 1.0f);
            yL += dcMix * ((float)dcl - yL);
            yR += dcMix * ((float)dcr - yR);
            reductionDb = -20.0f * std::log10(std::max(g, 1.0e-8f));
        }
        else
        {
            // Keep post-limiter DC state tracking quietly
            const double dcl = (double)yL - pdcX[0] + pdcR * pdcY[0];
            pdcX[0] = (double)yL; pdcY[0] = dcl;
            const double dcr = (double)yR - pdcX[1] + pdcR * pdcY[1];
            pdcX[1] = (double)yR; pdcY[1] = dcr;
            reductionDb = 0.0f;
        }

        if (bg <= 0.0f)
        {
            outL = ddl;
            outR = ddr;
        }
        else if (bg >= 1.0f)
        {
            outL = yL;
            outR = yR;
        }
        else
        {
            outL = osClean(ddl + bg * (yL - ddl));
            outR = osClean(ddr + bg * (yR - ddr));
        }
    }

    float reductionDb = 0.0f;

  private:
    double fs = 48000.0;
    double pdcR = 0.9996;
    int limLa = 48, limW = 0, limHoldLen = 960, limHold = 0, tpActive = 0;
    float limiter = 1.0f, limAtkC = 0.2f, limRelC = 0.00014f, rampStep = 0.002f;
    float tpG = 1.0f, bpG = 1.0f;
    std::array<float, kMaxLookahead> limL{}, limR{}, dryL{}, dryR{}, limA{};
    std::array<std::array<float, 2 * TpTables::kTpTaps>, 2> tpHist{};
    std::array<double, 2> pdcX{}, pdcY{};
    int tpHw = 0;
    bool primed = false;
};

} // namespace stoke::out
