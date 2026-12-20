// Quartz 1.1.0 output stage (stereo), runs after ALTER -> QUARTZ and before the host-visible SmoothBypass.
//   1. 120 Hz LR4 side-only bass mono (Mid gets the matching allpass)      )  blended in with the
//   2. 2-stage 15 Hz DC blocker (double precision)                          )  "colour" crossfade (~10 ms)
//   3. -1.00 dBTP look-ahead true-peak limiter: 8x 32-tap Kaiser TP detector, 1 ms look-ahead,
//      internal ceiling -1.94 dB (0.800) plus a 1.02 detector margin, 20 ms bass-safe hold, then a
//      post-limiter 5 Hz 1-pole DC blocker blended in while the limiter is on.
// The look-ahead delay is ALWAYS applied (TP on or off), so the reported latency never changes.
// The bass-mono / DC stages here run only while the TP limiter is on (crossfaded ~10 ms), ahead of the
// look-ahead. With TP off the stage is a pure 1 ms delay, so 0%-wet / sections-off / bypass null exactly.
// With TP off the 2-stage 15 Hz DC blocker + bass mono live in the QUARTZ wet path (QuartzFx), before its mix.
#pragma once
#include "Dsp.h"
#include <array>

namespace qz
{
inline double besselI0 (double x) noexcept
{
    double sum = 1.0, term = 1.0;
    const double q = x * x * 0.25;
    for (int k = 1; k < 64; ++k) { term *= q / (double) (k * k); sum += term; if (term < 1e-17 * sum) break; }
    return sum;
}
inline double kaiserWin (double u, double beta) noexcept
{
    if (u <= -1.0 || u >= 1.0) return 0.0;
    return besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - u * u))) / besselI0 (beta);
}

// 8x, 32-tap Kaiser (beta 9) windowed-sinc true-peak interpolator (7 fractional phases).
struct TpTables
{
    static constexpr int kTpTaps = 32, kTpHalf = 16, kTpOs = 8;
    double tp[kTpOs - 1][kTpTaps] {};
    TpTables()
    {
        for (int q = 0; q < kTpOs - 1; ++q)
        {
            const double ph = (double) (q + 1) / (double) kTpOs;
            double sum = 0.0;
            for (int t = 0; t < kTpTaps; ++t)
            {
                const double x = (double) (t - kTpHalf + 1) - ph;
                const double sc = std::fabs (x) < 1e-12 ? 1.0 : std::sin (kPi * x) / (kPi * x);
                const double v = sc * kaiserWin (x / (double) kTpHalf, 9.0);
                tp[q][t] = v; sum += v;
            }
            for (int t = 0; t < kTpTaps; ++t) tp[q][t] /= (sum != 0.0 ? sum : 1.0);
        }
    }
};
inline const TpTables& tpTables() { static const TpTables t; return t; }

class OutputStage
{
public:
    static constexpr int kMaxLookahead = 256;

    void prepare (double sampleRate)
    {
        fs = sampleRate > 1000.0 ? sampleRate : 48000.0;
        dcR = std::exp (-2.0 * (double) kPi * 15.0 / fs);
        pdcR = std::exp (-2.0 * (double) kPi * 5.0 / fs);
        {
            const double w0 = 2.0 * kPi * 120.0 / fs;
            const double cw = std::cos (w0), sw = std::sin (w0), alpha = sw / std::sqrt (2.0);
            const double a0 = 1.0 + alpha;
            bmB0 = (1.0 + cw) * 0.5 / a0; bmB1 = -(1.0 + cw) / a0; bmB2 = bmB0;
            bmA1 = -2.0 * cw / a0; bmA2 = (1.0 - alpha) / a0;
            apB0 = (1.0 - alpha) / a0; apB1 = -2.0 * cw / a0; apB2 = 1.0;
        }
        limLa = std::clamp ((int) std::lround (0.001 * fs), 1, kMaxLookahead);
        limHoldLen = std::max (1, (int) std::lround (0.020 * fs));
        limAtkC = 1.0f - std::pow (1e-4f, 1.0f / (float) limLa);
        limRelC = 1.0f - std::exp (-1.0f / (float) (0.150 * fs));
        rampStep = 1.0f / std::max (1.0f, (float) (0.010 * fs));
        tpTables();
        reset();
    }
    int latency() const { return limLa; }

    void reset()
    {
        for (int c = 0; c < 2; ++c) dcX1[c] = dcY1[c] = dcX2[c] = dcY2[c] = pdcX[c] = pdcY[c] = 0.0;
        for (int s = 0; s < 2; ++s) bmZ1[s] = bmZ2[s] = 0.0;
        apZ1 = apZ2 = 0.0;
        limL.fill (0.0f); limR.fill (0.0f); limA.fill (0.0f);
        limW = 0; limiter = 1.0f; limHold = 0;
        for (auto& h : tpHist) h.fill (0.0f);
        tpHw = 0;
        primed = false;
    }

    // colourOn: run bass-mono + DC blocker. tpOn: limiter active. Both are crossfaded (~10 ms raised cosine).
    void process (float* L, float* R, int n, bool colourOn, bool tpOn)
    {
        if (! primed) { colG = colourOn ? 1.0f : 0.0f; tpG = tpOn ? 1.0f : 0.0f; primed = true; }
        const auto& tbl = tpTables();
        for (int i = 0; i < n; ++i)
        {
            float l = sanitize (L[i]), r = sanitize (R[i]);
            const float tg = ramp (tpG, tpOn ? 1.0f : 0.0f);
            const float cg = tg;   // colour here only while the limiter is on (limiter can re-introduce DC)

            // ---- coloured copy: bass mono + 2-stage DC block (always run so its state stays warm)
            float cl = l, cr = r;
            {
                const double mid = 0.5 * ((double) l + (double) r);
                const double side = 0.5 * ((double) l - (double) r);
                const double mOut = apB0 * mid + apZ1;
                apZ1 = apB1 * mid - bmA1 * mOut + apZ2;
                apZ2 = apB2 * mid - bmA2 * mOut;
                const double s1 = bmB0 * side + bmZ1[0];
                bmZ1[0] = bmB1 * side - bmA1 * s1 + bmZ2[0];
                bmZ2[0] = bmB2 * side - bmA2 * s1;
                const double s2 = bmB0 * s1 + bmZ1[1];
                bmZ1[1] = bmB1 * s1 - bmA1 * s2 + bmZ2[1];
                bmZ2[1] = bmB2 * s1 - bmA2 * s2;
                cl = (float) (mOut + s2); cr = (float) (mOut - s2);
            }
            {
                const double y1l = (double) cl - dcX1[0] + dcR * dcY1[0]; dcX1[0] = cl; dcY1[0] = y1l;
                const double y2l = y1l - dcX2[0] + dcR * dcY2[0];        dcX2[0] = y1l; dcY2[0] = y2l;
                const double y1r = (double) cr - dcX1[1] + dcR * dcY1[1]; dcX1[1] = cr; dcY1[1] = y1r;
                const double y2r = y1r - dcX2[1] + dcR * dcY2[1];        dcX2[1] = y1r; dcY2[1] = y2r;
                cl = (float) y2l; cr = (float) y2r;
            }
            for (int c = 0; c < 2; ++c)
            {
                if (std::fabs (dcY1[c]) < 1e-25) dcY1[c] = 0.0;
                if (std::fabs (dcY2[c]) < 1e-25) dcY2[c] = 0.0;
            }
            l = l + cg * (cl - l);
            r = r + cg * (cr - r);

            // ---- true-peak detector on the look-ahead input
            for (int c = 0; c < 2; ++c)
            {
                auto& h = tpHist[(size_t) c];
                const float v = c == 0 ? l : r;
                h[(size_t) tpHw] = v; h[(size_t) tpHw + TpTables::kTpTaps] = v;
            }
            if (++tpHw == TpTables::kTpTaps) tpHw = 0;
            float det = 0.0f;
            for (int c = 0; c < 2; ++c)
            {
                const float* s = tpHist[(size_t) c].data() + tpHw;   // oldest first
                float pk = std::max (std::fabs (s[TpTables::kTpHalf - 1]), std::fabs (s[TpTables::kTpHalf]));
                for (int q = 0; q < TpTables::kTpOs - 1; ++q)
                {
                    double acc = 0.0;
                    for (int k = 0; k < TpTables::kTpTaps; ++k) acc += (double) s[k] * tbl.tp[q][k];
                    pk = std::max (pk, (float) std::fabs (acc));
                }
                det = std::max (det, pk);
            }
            det *= 1.02f;

            const float dl = limL[(size_t) limW], dr = limR[(size_t) limW];
            limL[(size_t) limW] = l; limR[(size_t) limW] = r;
            limA[(size_t) limW] = std::max (det, std::max (std::fabs (l), std::fabs (r)));
            if (++limW == limLa) limW = 0;

            float a = 0.0f;
            for (int k = 0; k < limLa; ++k) a = std::max (a, limA[(size_t) k]);
            constexpr float thr = 0.800f;    // -1.94 dBFS internal ceiling
            const float want = a > thr ? thr / a : 1.0f;
            if (want < limiter) { limiter += (want - limiter) * limAtkC; limHold = limHoldLen; }
            else if (a > thr && want <= limiter * 1.01f) limHold = limHoldLen;
            else if (limHold > 0) --limHold;
            else limiter += (1.0f - limiter) * limRelC;
            if (! std::isfinite (limiter) || limiter <= 0.0f) limiter = 1.0f;

            const float g = 1.0f + (limiter - 1.0f) * tg;
            l = sanitize (dl * g); r = sanitize (dr * g);

            // ---- post-limiter 5 Hz DC blocker, only while TP is on
            {
                const double yl = (double) l - pdcX[0] + pdcR * pdcY[0]; pdcX[0] = l; pdcY[0] = yl;
                const double yr = (double) r - pdcX[1] + pdcR * pdcY[1]; pdcX[1] = r; pdcY[1] = yr;
                l = (float) ((double) l + (yl - (double) l) * (double) tg);
                r = (float) ((double) r + (yr - (double) r) * (double) tg);
            }
            L[i] = sanitize (l); R[i] = sanitize (r);
        }
    }

private:
    float ramp (float& g, float target)
    {
        if (g < target) g = std::min (target, g + rampStep);
        else if (g > target) g = std::max (target, g - rampStep);
        return 0.5f - 0.5f * std::cos (kPi * g);
    }
    double fs = 48000.0;
    double dcR = 0.998, pdcR = 0.9993;
    double bmB0 = 0, bmB1 = 0, bmB2 = 0, bmA1 = 0, bmA2 = 0, apB0 = 0, apB1 = 0, apB2 = 0;
    double bmZ1[2] {}, bmZ2[2] {}, apZ1 = 0, apZ2 = 0;
    double dcX1[2] {}, dcY1[2] {}, dcX2[2] {}, dcY2[2] {};
    double pdcX[2] {}, pdcY[2] {};
    int limLa = 48, limW = 0, limHoldLen = 960, limHold = 0;
    float limiter = 1.0f, limAtkC = 0.2f, limRelC = 0.00014f, rampStep = 0.002f;
    std::array<float, kMaxLookahead> limL {}, limR {}, limA {};
    std::array<std::array<float, 2 * TpTables::kTpTaps>, 2> tpHist {};
    int tpHw = 0;
    float colG = 1.0f, tpG = 1.0f;
    bool primed = false;
};
} // namespace qz
