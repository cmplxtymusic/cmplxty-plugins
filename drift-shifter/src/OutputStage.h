// CMPLXTY Drift 1.2.0 output stage (copy of the Cyber Wavetable 1.1.0 stage) (stereo), runs after the synth's CHIP / TAPE / FX rack / delay / reverb / volume.
// Adapted from the Quartz 1.1.0 output stage that passed Eric's 9-point audit.
//   1. 240 Hz LR4 side-only bass mono (side <120 Hz down >= 24 dB) (Mid gets the matching allpass)
//   2. 2-stage 15 Hz DC blocker (double precision)
//   3. -1.00 dBTP look-ahead true-peak limiter: 8x 32-tap Kaiser TP detector, 1 ms look-ahead,
//      internal ceiling -1.94 dB (0.800) plus a 1.02 detector margin, 20 ms bass-safe hold, then a
//      post-limiter 5 Hz 1-pole DC blocker blended in while the limiter is on.
//   4. clickless ~10 ms raised-cosine bypass.
// The look-ahead delay is ALWAYS applied (TP on or off), so the reported latency never changes.
// With TP off the limiter is a pure 1 ms delay and nothing clamps, so +6 dBFS float headroom passes cleanly.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>

namespace df::out
{
inline float osClean (float x) noexcept { return (std::isfinite (x) && std::fabs (x) < 1.0e6f) ? (std::fabs (x) < 1.0e-20f ? 0.0f : x) : 0.0f; }
inline double osBesselI0 (double x) noexcept
{
    double sum = 1.0, term = 1.0;
    const double q = x * x * 0.25;
    for (int k = 1; k < 64; ++k) { term *= q / (double) (k * k); sum += term; if (term < 1e-17 * sum) break; }
    return sum;
}
inline double kaiserWin (double u, double beta) noexcept
{
    if (u <= -1.0 || u >= 1.0) return 0.0;
    return osBesselI0 (beta * std::sqrt (std::max (0.0, 1.0 - u * u))) / osBesselI0 (beta);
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
                const double sc = std::fabs (x) < 1e-12 ? 1.0 : std::sin (3.14159265358979323846 * x) / (3.14159265358979323846 * x);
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
        dcR = std::exp (-2.0 * (double) 3.14159265358979323846 * 15.0 / fs);
        pdcR = std::exp (-2.0 * (double) 3.14159265358979323846 * 5.0 / fs);
        {
            const double w0 = 2.0 * 3.14159265358979323846 * 240.0 / fs;   // 1.2.0: 240 Hz LR4 side cut: side below 120 Hz is down >= 24 dB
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
        for (int c = 0; c < 2; ++c) dcX1[c] = dcY1[c] = dcX2[c] = dcY2[c] = dcX3[c] = dcY3[c] = pdcX[c] = pdcY[c] = 0.0;
        for (int s = 0; s < 2; ++s) bmZ1[s] = bmZ2[s] = 0.0;
        apZ1 = apZ2 = 0.0;
        limL.fill (0.0f); limR.fill (0.0f); limA.fill (0.0f);
        limW = 0; limiter = 1.0f; limHold = 0;
        for (auto& h : tpHist) h.fill (0.0f);
        tpHw = 0;
        primed = false;
    }

    // colourOn: run bass-mono + DC blocker. tpOn: limiter active. Both are crossfaded (~10 ms raised cosine).
    void process (float* L, float* R, int n, bool tpOn, bool bypassOn = false)
    {
        if (! primed) { byG = bypassOn ? 1.0f : 0.0f; tpG = tpOn ? 1.0f : 0.0f; primed = true; }
        const auto& tbl = tpTables();
        for (int i = 0; i < n; ++i)
        {
            float l = osClean (L[i]), r = osClean (R[i]);
            const float tg = ramp (tpG, tpOn ? 1.0f : 0.0f);
            const float cg = 1.0f;   // Drift: bass mono + DC blocker always on (both TP on and TP off)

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
                const double y3l = y2l - dcX3[0] + dcR * dcY3[0];        dcX3[0] = y2l; dcY3[0] = y3l;   // 1.4.0: third 15 Hz stage
                const double y3r = y2r - dcX3[1] + dcR * dcY3[1];        dcX3[1] = y2r; dcY3[1] = y3r;
                cl = (float) y3l; cr = (float) y3r;
            }
            for (int c = 0; c < 2; ++c)
            {
                if (std::fabs (dcY1[c]) < 1e-25) dcY1[c] = 0.0;
                if (std::fabs (dcY2[c]) < 1e-25) dcY2[c] = 0.0;
                if (std::fabs (dcY3[c]) < 1e-25) dcY3[c] = 0.0;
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
            l = osClean (dl * g); r = osClean (dr * g);

            // ---- post-limiter 5 Hz DC blocker, only while TP is on
            {
                const double yl = (double) l - pdcX[0] + pdcR * pdcY[0]; pdcX[0] = l; pdcY[0] = yl;
                const double yr = (double) r - pdcX[1] + pdcR * pdcY[1]; pdcX[1] = r; pdcY[1] = yr;
                l = (float) yl;   // always on (also TP off) to remove sub-8 Hz drift from the DC reading
                r = (float) yr;
            }
            // clickless ~10 ms raised-cosine bypass (host bypass), after the constant look-ahead delay
            const float bg = ramp (byG, bypassOn ? 1.0f : 0.0f);
            L[i] = osClean (l * (1.0f - bg)); R[i] = osClean (r * (1.0f - bg));
        }
    }

private:
    float ramp (float& g, float target)
    {
        if (g < target) g = std::min (target, g + rampStep);
        else if (g > target) g = std::max (target, g - rampStep);
        return 0.5f - 0.5f * std::cos (3.14159265358979323846 * g);
    }
    double fs = 48000.0;
    double dcR = 0.998, pdcR = 0.9993;
    double bmB0 = 0, bmB1 = 0, bmB2 = 0, bmA1 = 0, bmA2 = 0, apB0 = 0, apB1 = 0, apB2 = 0;
    double bmZ1[2] {}, bmZ2[2] {}, apZ1 = 0, apZ2 = 0;
    double dcX1[2] {}, dcY1[2] {}, dcX2[2] {}, dcY2[2] {}, dcX3[2] {}, dcY3[2] {};
    double pdcX[2] {}, pdcY[2] {};
    int limLa = 48, limW = 0, limHoldLen = 960, limHold = 0;
    float limiter = 1.0f, limAtkC = 0.2f, limRelC = 0.00014f, rampStep = 0.002f;
    std::array<float, kMaxLookahead> limL {}, limR {}, limA {};
    std::array<std::array<float, 2 * TpTables::kTpTaps>, 2> tpHist {};
    int tpHw = 0;
    float byG = 0.0f, tpG = 1.0f;
    bool primed = false;
};
// 1.2.0 neutral-path true-peak limiter: the same 8x 32-tap Kaiser detector, 1 ms look-ahead and gain computer as OutputStage,
// but no bass mono and no DC blockers, so below the ceiling (gain exactly 1.0) the output is the bit-exact delayed input.
class NeutralLimiter
{
public:
    void prepare (double sampleRate)
    {
        fs = sampleRate > 1000.0 ? sampleRate : 48000.0;
        limLa = std::clamp ((int) std::lround (0.001 * fs), 1, OutputStage::kMaxLookahead);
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
        limL.fill (0.0f); limR.fill (0.0f); limA.fill (0.0f);
        limW = 0; limiter = 1.0f; limHold = 0;
        for (auto& h : tpHist) h.fill (0.0f);
        tpHw = 0; primed = false;
    }
    void process (float* L, float* R, int n, bool tpOn)
    {
        if (! primed) { tpG = tpOn ? 1.0f : 0.0f; primed = true; }
        const auto& tbl = tpTables();
        for (int i = 0; i < n; ++i)
        {
            float l = osClean (L[i]), r = osClean (R[i]);
            if (tpG < (tpOn ? 1.0f : 0.0f)) tpG = std::min (1.0f, tpG + rampStep);
            else if (tpG > (tpOn ? 1.0f : 0.0f)) tpG = std::max (0.0f, tpG - rampStep);
            const float tg = 0.5f - 0.5f * std::cos (3.14159265358979323846 * tpG);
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
                const float* s = tpHist[(size_t) c].data() + tpHw;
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
            constexpr float thr = 0.800f;
            const float want = a > thr ? thr / a : 1.0f;
            if (want < limiter) { limiter += (want - limiter) * limAtkC; limHold = limHoldLen; }
            else if (a > thr && want <= limiter * 1.01f) limHold = limHoldLen;
            else if (limHold > 0) --limHold;
            else limiter += (1.0f - limiter) * limRelC;
            if (! std::isfinite (limiter) || limiter <= 0.0f) limiter = 1.0f;
            if (limiter > 0.9999995f && want >= 1.0f && limHold == 0) limiter = 1.0f;   // settle to exact unity
            if (tg <= 0.0f || limiter >= 1.0f) { L[i] = dl; R[i] = dr; continue; }    // bit-exact delayed input
            const float g = 1.0f + (limiter - 1.0f) * tg;
            L[i] = osClean (dl * g); R[i] = osClean (dr * g);
        }
    }
private:
    double fs = 48000.0;
    int limLa = 48, limW = 0, limHoldLen = 960, limHold = 0;
    float limiter = 1.0f, limAtkC = 0.2f, limRelC = 0.00014f, rampStep = 0.002f, tpG = 1.0f;
    std::array<float, OutputStage::kMaxLookahead> limL {}, limR {}, limA {};
    std::array<std::array<float, 2 * TpTables::kTpTaps>, 2> tpHist {};
    int tpHw = 0;
    bool primed = false;
};

} // namespace df::out
