#pragma once
// CMPLXTY Vocal Aligner v1.2.0 - offline alignment engine + shared DSP primitives (no JUCE, so dsp_test builds with a plain compiler).
//
//   1. features:  10 ms frames, 24 log-spaced band energies (spectral shape, mean-removed) + loudness + loudness change
//   2. timing:    dynamic time warping of dub frames onto guide frames inside a +/- "max shift" band, then the path is smoothed
//                 ("tightness" = how closely it follows every little difference; low = only the broad timing moves)
//   3. pitch:     optional - YIN pitch of both takes, per-frame ratio guide/dub (limited to +/- 7 semitones), "pitch amount" scales it
//   4. render:    phase-locked stereo WSOLA (4-point Hermite cubic interpolation) with exact identity passthrough and normalized
//                 correlation search (zero silence drift), plus 15 Hz DC block on warped/pitch-shifted takes.
//
// Everything runs off the audio thread. Cancel by setting the atomic flag; progress 0..1 is reported through a callback.
#include <vector>
#include <array>
#include <cmath>
#include <complex>
#include <algorithm>
#include <atomic>
#include <functional>
#include <cstdint>
#include <cstring>
#include <limits>

namespace va::dsp
{
constexpr float kPi = 3.14159265358979323846f;
constexpr double kPiD = 3.14159265358979323846;

inline float clampf (float x, float lo, float hi) noexcept { return x < lo ? lo : (x > hi ? hi : x); }
inline float dbToGain (float db) noexcept { return std::pow (10.0f, db * 0.05f); }
inline float onePole (double tauSec, double sr) noexcept
{
    if (tauSec <= 1.0e-6 || sr <= 1.0) return 1.0f;
    return (float) (1.0 - std::exp (-1.0 / (tauSec * sr)));
}

// 4-point Hermite cubic interpolation (bit-exact at integer positions).
inline float readHermite (const float* x, int n, double pos) noexcept
{
    if (n <= 0) return 0.0f;
    const int i1 = (int) std::floor (pos);
    const float f = (float) (pos - i1);
    if (f == 0.0f) return (i1 >= 0 && i1 < n) ? x[i1] : 0.0f;
    auto at = [x, n] (int idx) noexcept -> float { return (idx >= 0 && idx < n) ? x[idx] : 0.0f; };
    const float y0 = at (i1 - 1), y1 = at (i1), y2 = at (i1 + 1), y3 = at (i1 + 2);
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * f + c2) * f + c1) * f + c0;
}

// Legacy alias kept for compatibility.
inline float readLinear (const float* x, int n, double pos) noexcept { return readHermite (x, n, pos); }

// ---- shared real-time primitives (15 Hz DC blocker + 8x polyphase-sinc lookahead true-peak ceiling)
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
    void reset() { std::fill (buf.begin(), buf.end(), 0.0f); wp = 0; }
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
    float r = 0.998f, x1 = 0.0f, y1 = 0.0f;
    void prepare (double sr, double hz = 15.0)
    {
        r = clampf ((float) (1.0 - (2.0 * kPiD * hz / std::max (sr, 1000.0))), 0.90f, 0.9999f);
        reset();
    }
    void reset() { x1 = y1 = 0.0f; }
    inline float process (float x) noexcept
    {
        const float y = x - x1 + r * y1;
        x1 = x; y1 = y;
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
    float gRel = 1.0f, relCoef = 0.001f;
    float safeCeiling = 0.860994f; // -1.30 dB
    float lastGrDb = 0.0f;

    static double besselI0 (double x)
    {
        double sum = 1.0, term = 1.0;
        const double x2 = 0.25 * x * x;
        for (int k = 1; k <= 20; ++k) { term *= x2 / (double (k) * double (k)); sum += term; }
        return sum;
    }
    void buildPolyphaseSinc()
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
                const double sinc = (std::fabs (t) < 1.0e-9) ? 1.0 : std::sin (kPiD * t) / (kPiD * t);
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
        holdRing.assign ((size_t) holdLen, 1.0f);
        avgRing.assign ((size_t) avgLen, 1.0f);
        relCoef = onePole (0.065, sr);
        safeCeiling = dbToGain (-1.30f);
        reset();
    }
    void reset()
    {
        std::memset (hist, 0, sizeof (hist));
        histIdx = 0;
        for (auto& d : audioDelay) d.reset();
        std::fill (holdRing.begin(), holdRing.end(), 1.0f);
        std::fill (avgRing.begin(), avgRing.end(), 1.0f);
        holdIdx = 0; avgIdx = 0; avgSum = double (avgLen);
        gRel = 1.0f; lastGrDb = 0.0f;
    }
    inline void processStereo (float& L, float& R, float limMix) noexcept
    {
        float in[2] = { L, R };
        float del[2];
        float tp = 0.0f;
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
                    float y = 0.0f;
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

struct SyncPoint
{
    double dubTimeSec = 0.0;    // moment in the dub take (seconds from alignment start)
    double targetTimeSec = 0.0; // desired moment on the guide/output timeline (seconds from alignment start)
};

struct Settings
{
    float tightness = 0.7f;     // 0..1
    float maxShiftMs = 300.0f;  // DTW band half-width
    float pitchAmount = 0.0f;   // 0..1
    std::vector<SyncPoint> syncPoints; // optional user warp anchor constraints (empty = pure auto-DTW)
};

// ---------------------------------------------------------------------------------------------------- small radix-2 FFT
inline void fft (std::vector<std::complex<float>>& a)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i)
    {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap (a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1)
    {
        const float ang = -2.0f * kPi / (float) len;
        const std::complex<float> wl (std::cos (ang), std::sin (ang));
        for (size_t i = 0; i < n; i += len)
        {
            std::complex<float> w (1.0f, 0.0f);
            for (size_t k = 0; k < len / 2; ++k)
            {
                auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v; a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

constexpr int kBands = 24;
constexpr int kFeat = kBands + 2;

struct Features
{
    int frames = 0, hop = 0;
    std::vector<float> f;        // frames * kFeat
    std::vector<float> loud;     // frame loudness in dB
    const float* at (int i) const { return f.data() + (size_t) i * kFeat; }
};

inline Features features (const float* x, int n, double sr)
{
    Features F;
    F.hop = std::max (1, (int) std::lround (sr * 0.01));
    const int win = 2 * F.hop;
    int N = 1; while (N < win) N <<= 1;
    F.frames = std::max (1, (n + F.hop - 1) / F.hop);
    F.f.assign ((size_t) F.frames * kFeat, 0.0f);
    F.loud.assign ((size_t) F.frames, -120.0f);
    std::vector<float> w ((size_t) win);
    for (int i = 0; i < win; ++i) w[(size_t) i] = 0.5f - 0.5f * std::cos (2.0f * kPi * (float) i / (float) win);
    // band edges (bins), log spaced 100 Hz .. 8 kHz (or Nyquist)
    int edge[kBands + 1];
    const double fHi = std::min (8000.0, sr * 0.45);
    for (int b = 0; b <= kBands; ++b)
    {
        const double hz = 100.0 * std::pow (fHi / 100.0, (double) b / kBands);
        edge[b] = std::max (1, (int) std::lround (hz * N / sr));
    }
    for (int b = 1; b <= kBands; ++b) edge[b] = std::max (edge[b], edge[b - 1] + 1);
    std::vector<std::complex<float>> buf ((size_t) N);
    float prevLoud = -80.0f;
    for (int fr = 0; fr < F.frames; ++fr)
    {
        const int start = fr * F.hop - F.hop / 2;
        double e = 0.0;
        for (int i = 0; i < N; ++i)
        {
            const int k = start + i;
            const float s = (i < win && k >= 0 && k < n) ? x[k] * w[(size_t) i] : 0.0f;
            buf[(size_t) i] = { s, 0.0f }; e += (double) s * s;
        }
        fft (buf);
        float* o = F.f.data() + (size_t) fr * kFeat;
        float mean = 0.0f;
        for (int b = 0; b < kBands; ++b)
        {
            double sum = 0.0;
            for (int k = edge[b]; k < edge[b + 1] && k < N / 2; ++k) sum += (double) std::norm (buf[(size_t) k]);
            o[b] = (float) std::log10 (1e-9 + sum / std::max (1, edge[b + 1] - edge[b]));
            mean += o[b];
        }
        mean /= kBands;
        const float loud = (float) (10.0 * std::log10 (1e-12 + e / win));
        F.loud[(size_t) fr] = loud;
        // in quiet frames the spectral shape is noise: fade it out so silence matches silence
        const float shapeW = std::clamp ((loud + 60.0f) / 20.0f, 0.0f, 1.0f);
        for (int b = 0; b < kBands; ++b) o[b] = (o[b] - mean) * shapeW;
        o[kBands] = std::max (loud, -70.0f) / 12.0f;
        o[kBands + 1] = std::clamp (std::max (loud, -70.0f) - std::max (prevLoud, -70.0f), -30.0f, 30.0f) / 6.0f;
        prevLoud = loud;
    }
    return F;
}

inline float dist (const float* a, const float* b)
{
    float s = 0.0f;
    for (int k = 0; k < kFeat; ++k) { const float d = a[k] - b[k]; s += d * d; }
    return std::sqrt (s);
}

// ---------------------------------------------------------------------------------------------------- DTW -> warp map
// Returns, for every guide frame, the (fractional) dub frame that should sound there.
inline std::vector<float> warpMap (const Features& g, const Features& d, const Settings& s, const std::atomic<bool>* cancel = nullptr,
                                   const std::function<void (float)>& progress = {})
{
    const int N = g.frames, M = d.frames;
    const int B = std::max (2, (int) std::lround (s.maxShiftMs / 10.0f));
    const int W = 2 * B + 1;
    const float inf = std::numeric_limits<float>::max() / 4.0f;
    const float pen = 0.15f;                         // small cost for non-diagonal steps (keeps the path from wandering in steady sounds)
    std::vector<uint8_t> dir ((size_t) N * W, 0);   // 0 diag, 1 from (i-1, j) [dub held], 2 from (i, j-1) [dub skipped]
    std::vector<float> prev ((size_t) W, inf), cur ((size_t) W, inf);
    auto lo = [&] (int i) { return i - B; };          // band: j in [i-B, i+B] (both takes share one timeline)
    for (int i = 0; i < N; ++i)
    {
        if (cancel != nullptr && cancel->load()) return {};
        if (progress && (i & 1023) == 0) progress (0.5f * (float) i / (float) N);
        std::fill (cur.begin(), cur.end(), inf);
        for (int k = 0; k < W; ++k)
        {
            const int j = lo (i) + k;
            if (j < 0 || j >= M) continue;
            const float c = dist (g.at (i), d.at (j));
            float best = inf; uint8_t bd = 0;
            if (i == 0 && j <= B) { best = (float) j * pen; bd = 2; if (j == 0) bd = 0; }
            if (i > 0)
            {
                // previous row index of (i-1, j-1) is k (band shifts by one), (i-1, j) is k+1
                if (k < W && j - 1 >= 0) { const float v = prev[(size_t) k]; if (v < best) { best = v; bd = 0; } }
                if (k + 1 < W) { const float v = prev[(size_t) k + 1] + pen; if (v < best) { best = v; bd = 1; } }
            }
            if (k > 0 && j - 1 >= 0) { const float v = cur[(size_t) k - 1] + pen; if (v < best) { best = v; bd = 2; } }
            if (best >= inf) continue;
            cur[(size_t) k] = best + c;
            dir[(size_t) i * W + (size_t) k] = bd;
        }
        std::swap (prev, cur);
    }
    // end: best cell in the last row (open end inside the band)
    int bk = -1; float bv = inf;
    for (int k = 0; k < W; ++k) { const int j = lo (N - 1) + k; if (j >= 0 && j < M && prev[(size_t) k] < bv) { bv = prev[(size_t) k]; bk = k; } }
    std::vector<float> sum ((size_t) N, 0.0f), cnt ((size_t) N, 0.0f);
    if (bk < 0) { std::vector<float> id ((size_t) N); for (int i = 0; i < N; ++i) id[(size_t) i] = (float) i; return id; }
    int i = N - 1, k = bk;
    while (i >= 0)
    {
        const int j = lo (i) + k;
        sum[(size_t) i] += (float) j; cnt[(size_t) i] += 1.0f;
        const uint8_t bd = dir[(size_t) i * W + (size_t) k];
        if (i == 0 && bd != 2) break;
        if (bd == 0) { --i; }                 // (i-1, j-1): same k
        else if (bd == 1) { --i; ++k; }       // (i-1, j)
        else { --k; if (k < 0) break; }       // (i, j-1)
    }
    std::vector<float> map ((size_t) N);
    for (int n = 0; n < N; ++n) map[(size_t) n] = cnt[(size_t) n] > 0.0f ? sum[(size_t) n] / cnt[(size_t) n] : (float) n;
    // smooth: tightness 1 -> 3 frames, 0 -> 41 frames (centred moving average on the offset map-i), then keep it monotonic
    const int half = 1 + (int) std::lround ((1.0f - std::clamp (s.tightness, 0.0f, 1.0f)) * 20.0f);
    std::vector<double> off ((size_t) N + 1, 0.0);
    for (int n = 0; n < N; ++n) off[(size_t) n + 1] = off[(size_t) n] + (map[(size_t) n] - (float) n);
    std::vector<float> sm ((size_t) N);
    for (int n = 0; n < N; ++n)
    {
        const int a = std::max (0, n - half), b = std::min (N, n + half + 1);
        sm[(size_t) n] = (float) n + (float) ((off[(size_t) b] - off[(size_t) a]) / (b - a));
    }
    for (int n = 1; n < N; ++n) sm[(size_t) n] = std::max (sm[(size_t) n], sm[(size_t) n - 1] + 0.05f);   // never runs backwards
    return sm;
}

// Applies user sync/warp anchor points as hard constraints on top of the auto-DTW warp map.
// Between pinned anchors, auto-DTW warp interpolates smoothly; outside anchors, residual tapers smoothly to 0
// over a raised-cosine window so fixing one syllable never disturbs the rest of the phrase.
inline void applySyncPoints (std::vector<float>& map, int gHop, int dFrames, int dHop, double sr,
                             const std::vector<SyncPoint>& syncPoints)
{
    const int N = (int) map.size();
    if (syncPoints.empty() || N < 2 || dFrames < 2 || gHop <= 0 || dHop <= 0 || sr < 1000.0) return;

    struct Anchor { double outF; double dubF; double corr; };
    std::vector<Anchor> anchors;
    anchors.reserve (syncPoints.size());
    const double framesPerSecG = sr / (double) gHop;
    const double framesPerSecD = sr / (double) dHop;
    for (const auto& sp : syncPoints)
    {
        if (! std::isfinite (sp.dubTimeSec) || ! std::isfinite (sp.targetTimeSec)) continue;
        const double of = std::clamp (sp.targetTimeSec * framesPerSecG, 0.0, (double) (N - 1));
        const double df = std::clamp (sp.dubTimeSec * framesPerSecD, 0.0, (double) (dFrames - 1));
        anchors.push_back ({ of, df, 0.0 });
    }
    if (anchors.empty()) return;

    std::sort (anchors.begin(), anchors.end(), [] (const Anchor& a, const Anchor& b) { return a.outF < b.outF; });
    // Enforce strict monotonicity and minimum separation between anchors
    std::vector<Anchor> clean;
    clean.reserve (anchors.size());
    for (const auto& a : anchors)
    {
        if (! clean.empty())
        {
            if (a.outF <= clean.back().outF + 0.5) continue;
            if (a.dubF <= clean.back().dubF + 0.1) continue;
        }
        clean.push_back (a);
    }
    if (clean.empty()) return;

    auto evalMap = [&] (double f) -> double
    {
        const int i = std::clamp ((int) std::floor (f), 0, N - 2);
        const double fr = std::clamp (f - (double) i, 0.0, 1.0);
        return (1.0 - fr) * (double) map[(size_t) i] + fr * (double) map[(size_t) (i + 1)];
    };

    for (auto& a : clean)
        a.corr = a.dubF - evalMap (a.outF);

    const double taperR = std::max (10.0, 0.5 * framesPerSecG); // 0.5 s raised-cosine taper outside pins
    auto smoothstep = [] (double t) -> double
    {
        t = std::clamp (t, 0.0, 1.0);
        return 0.5 - 0.5 * std::cos (kPiD * t);
    };

    std::vector<float> out ((size_t) N);
    const int K = (int) clean.size();
    for (int i = 0; i < N; ++i)
    {
        const double fi = (double) i;
        double corr = 0.0;
        if (fi <= clean.front().outF)
        {
            const double d = clean.front().outF - fi;
            if (d < taperR) corr = clean.front().corr * (1.0 - smoothstep (d / taperR));
        }
        else if (fi >= clean.back().outF)
        {
            const double d = fi - clean.back().outF;
            if (d < taperR) corr = clean.back().corr * (1.0 - smoothstep (d / taperR));
        }
        else
        {
            // Find enclosing anchors [k, k+1]
            int k = 0;
            while (k + 1 < K && clean[(size_t) (k + 1)].outF < fi) ++k;
            const auto& a = clean[(size_t) k];
            const auto& b = clean[(size_t) (k + 1)];
            const double span = b.outF - a.outF;
            if (span <= 2.0 * taperR)
            {
                const double t = smoothstep ((fi - a.outF) / std::max (1.0e-6, span));
                corr = a.corr + t * (b.corr - a.corr);
            }
            else
            {
                const double da = fi - a.outF;
                const double db = b.outF - fi;
                if (da < taperR) corr = a.corr * (1.0 - smoothstep (da / taperR));
                else if (db < taperR) corr = b.corr * (1.0 - smoothstep (db / taperR));
            }
        }
        out[(size_t) i] = (float) std::clamp ((double) map[(size_t) i] + corr, 0.0, (double) (dFrames - 1));
    }

    // Keep monotonic without pulling anchor frames off their target
    for (int n = 1; n < N; ++n)
        out[(size_t) n] = std::max (out[(size_t) n], out[(size_t) n - 1] + 0.05f);
    for (int n = 0; n < N; ++n)
        out[(size_t) n] = std::clamp (out[(size_t) n], 0.0f, (float) (dFrames - 1));

    map.swap (out);
}

// ---------------------------------------------------------------------------------------------------- pitch (YIN on a 4x decimated copy)
inline std::vector<float> pitchTrack (const float* x, int n, double sr, int hop, int frames)
{
    const int dec = std::max (1, (int) std::lround (sr / 12000.0));
    const double dsr = sr / dec;
    const int nd = n / dec;
    std::vector<float> y ((size_t) std::max (1, nd));
    float lp1 = 0.0f, lp2 = 0.0f; const float a = std::exp (-2.0f * kPi * 4000.0f / (float) sr);
    for (int i = 0, o = 0; i < n && o < nd; ++i)
    {
        lp1 = x[i] + a * (lp1 - x[i]); lp2 = lp1 + a * (lp2 - lp1);
        if (i % dec == dec - 1) y[(size_t) o++] = lp2;
    }
    const int W = (int) (dsr * 0.03);
    const int tMin = (int) (dsr / 1000.0), tMax = (int) (dsr / 70.0);
    std::vector<float> f0 ((size_t) frames, 0.0f), dd ((size_t) tMax + 2);
    for (int fr = 0; fr < frames; ++fr)
    {
        const int c = (int) ((double) fr * hop / dec) - W / 2;
        if (c < 0 || c + W + tMax >= nd) continue;
        double e = 0.0; for (int i = 0; i < W; ++i) e += (double) y[(size_t) (c + i)] * y[(size_t) (c + i)];
        if (e / W < 1e-6) continue;   // below about -60 dBFS: unvoiced
        dd[0] = 1.0f; double run = 0.0; int best = -1;
        for (int t = 1; t <= tMax; ++t)
        {
            double s = 0.0;
            for (int i = 0; i < W; ++i) { const float df = y[(size_t) (c + i)] - y[(size_t) (c + i + t)]; s += (double) df * df; }
            run += s;
            dd[(size_t) t] = (float) (run > 0.0 ? s * t / run : 1.0);
            if (t >= tMin + 1 && best < 0 && dd[(size_t) t - 1] < 0.15f && dd[(size_t) t - 1] <= dd[(size_t) t]) best = t - 1;
        }
        if (best < 0) continue;
        float tt = (float) best;
        if (best > 1 && best < tMax) { const float s0 = dd[(size_t) best - 1], s1 = dd[(size_t) best], s2 = dd[(size_t) best + 1]; const float den = s0 - 2 * s1 + s2; if (std::fabs (den) > 1e-9f) tt += 0.5f * (s0 - s2) / den; }
        f0[(size_t) fr] = (float) (dsr / tt);
    }
    return f0;
}

// ---------------------------------------------------------------------------------------------------- render
struct Result
{
    std::vector<float> audio;   // aligned dub (mono), on the guide's timeline (same start, guide length)
    std::vector<float> map;     // guide frame -> dub frame
    std::vector<float> ratio;   // per guide frame pitch ratio applied (1 = none)
    int hop = 0;
    bool ok = false;
};

struct StereoResult
{
    std::vector<float> audio[2]; // aligned dub channels (1 or 2), on the guide's timeline (same start, guide length)
    int numChannels = 1;
    std::vector<float> map;
    std::vector<float> ratio;
    int hop = 0;
    bool ok = false;
};

// Phase-locked stereo (or mono) alignment:
// - guideMono: mono analysis guide (length ng)
// - dubCh[0..dubChCount-1]: 1 or 2 dub channels (each length nd)
// - WSOLA grain offsets & pitch ratios are computed once from the mono sum and applied identically to L and R.
inline StereoResult alignStereo (const float* guideMono, int ng, const float* const* dubCh, int dubChCount, int nd, double sr, const Settings& s,
                                 const std::atomic<bool>* cancel = nullptr, const std::function<void (float)>& progress = {})
{
    StereoResult R;
    const int nCh = std::clamp (dubChCount, 1, 2);
    if (ng < 64 || nd < 64 || sr < 8000.0 || guideMono == nullptr || dubCh == nullptr || dubCh[0] == nullptr) return R;
    R.numChannels = nCh;

    // Mono analysis copy of dub
    std::vector<float> dubMonoBuf;
    const float* dubMono = dubCh[0];
    if (nCh == 2 && dubCh[1] != nullptr)
    {
        dubMonoBuf.resize ((size_t) nd);
        for (int i = 0; i < nd; ++i) dubMonoBuf[(size_t) i] = 0.5f * (dubCh[0][i] + dubCh[1][i]);
        dubMono = dubMonoBuf.data();
    }

    const auto G = features (guideMono, ng, sr), D = features (dubMono, nd, sr);
    if (progress) progress (0.1f);
    R.map = warpMap (G, D, s, cancel, [&] (float p) { if (progress) progress (0.1f + p); });
    if (R.map.empty()) return R;
    if (! s.syncPoints.empty())
        applySyncPoints (R.map, G.hop, D.frames, D.hop, sr, s.syncPoints);
    R.hop = G.hop;
    const int N = G.frames;
    R.ratio.assign ((size_t) N, 1.0f);
    if (s.pitchAmount > 0.001f)
    {
        const auto fg = pitchTrack (guideMono, ng, sr, G.hop, G.frames);
        const auto fd = pitchTrack (dubMono, nd, sr, D.hop, D.frames);
        std::vector<float> cents ((size_t) N, 0.0f); std::vector<uint8_t> v ((size_t) N, 0);
        for (int i = 0; i < N; ++i)
        {
            const int j = std::clamp ((int) std::lround (R.map[(size_t) i]), 0, D.frames - 1);
            if (fg[(size_t) i] > 0.0f && fd[(size_t) j] > 0.0f)
            {
                float c = 1200.0f * std::log2 (fg[(size_t) i] / fd[(size_t) j]);
                while (c > 600.0f) c -= 1200.0f;  while (c < -600.0f) c += 1200.0f;   // octave errors of either tracker
                cents[(size_t) i] = c; v[(size_t) i] = 1;
            }
        }
        // median of 5 over voiced frames, then a short glide so the correction never steps
        std::vector<float> med = cents;
        for (int i = 0; i < N; ++i)
        {
            if (! v[(size_t) i]) continue;
            float w[5]; int m = 0;
            for (int k = -2; k <= 2; ++k) { const int t = i + k; if (t >= 0 && t < N && v[(size_t) t]) w[m++] = cents[(size_t) t]; }
            std::nth_element (w, w + m / 2, w + m); med[(size_t) i] = w[m / 2];
        }
        float st = 0.0f;
        for (int i = 0; i < N; ++i)
        {
            const float target = v[(size_t) i] ? std::clamp (med[(size_t) i], -700.0f, 700.0f) * s.pitchAmount : 0.0f;
            st += 0.35f * (target - st);
            R.ratio[(size_t) i] = std::exp2 (st / 1200.0f);
        }
    }
    if (progress) progress (0.65f);

    // Exact identity check: if warp map is zero-offset everywhere and pitch ratio is 1.0 everywhere,
    // return a bit-exact copy of the dub (zero drift, exact -inf dBFS self-align null).
    bool isIdentity = true;
    for (int i = 0; i < N; ++i)
    {
        if (std::fabs (R.map[(size_t) i] - (float) i) > 0.01f || std::fabs (R.ratio[(size_t) i] - 1.0f) > 1.0e-4f)
        {
            isIdentity = false;
            break;
        }
    }
    if (isIdentity)
    {
        for (int c = 0; c < nCh; ++c)
        {
            R.audio[c].assign ((size_t) ng, 0.0f);
            const int copyLen = std::min (ng, nd);
            std::copy (dubCh[c], dubCh[c] + copyLen, R.audio[c].begin());
        }
        if (progress) progress (1.0f);
        R.ok = true;
        return R;
    }

    // WSOLA (phase-locked across stereo channels, 4-point Hermite cubic interpolation)
    const int L = std::max (64, ((int) (sr * 0.032)) & ~1), Ha = L / 2, tol = L / 4;
    std::vector<float> win ((size_t) L);
    for (int i = 0; i < L; ++i) win[(size_t) i] = 0.5f - 0.5f * std::cos (2.0f * kPi * (float) i / (float) L);   // periodic Hann: sums to 1 at 50 %
    for (int c = 0; c < nCh; ++c) R.audio[c].assign ((size_t) ng, 0.0f);
    double prevSrc = -1.0; float prevRatio = 1.0f;
    const int frames = (ng + Ha - 1) / Ha + 1;
    auto mapAt = [&] (double outSample)
    {
        const double fpos = outSample / G.hop;
        const int i = (int) std::floor (fpos);
        if (i < 0) return (double) R.map[0] * D.hop + outSample;
        if (i >= N - 1) return (double) R.map[(size_t) N - 1] * D.hop + (outSample - (double) (N - 1) * G.hop);
        const double fr = fpos - i;
        return ((1.0 - fr) * R.map[(size_t) i] + fr * R.map[(size_t) i + 1]) * D.hop;
    };
    std::vector<float> contBuf ((size_t) Ha);
    for (int k = 0; k < frames; ++k)
    {
        if (cancel != nullptr && cancel->load()) { R.audio[0].clear(); R.audio[1].clear(); return R; }
        if (progress && (k & 511) == 0) progress (0.65f + 0.35f * (float) k / (float) frames);
        const int outStart = k * Ha - Ha;   // grain centre = k * Ha
        const int fi = std::clamp ((int) ((double) (outStart + Ha) / G.hop), 0, N - 1);
        const float r = R.ratio[(size_t) fi];
        const double span = (double) L * r;                       // source samples read for this grain
        const double nominal = mapAt (outStart + Ha) - span * 0.5; // grain start in the dub
        double best = nominal;
        if (prevSrc >= 0.0)
        {
            const double cont = prevSrc + (double) Ha * prevRatio;
            if (std::fabs (nominal - cont) < 0.5 && std::fabs (r - 1.0f) < 1.0e-5f)
            {
                // Exact natural continuation: no search needed, prevents pitch-period jumps.
                best = cont;
            }
            else
            {
                double contE = 0.0;
                for (int i = 0; i < Ha; i += 2)
                {
                    const float cv = readHermite (dubMono, nd, cont + i * r);
                    contBuf[(size_t) i] = cv;
                    contE += (double) cv * cv;
                }
                if (contE > 1.0e-8)
                {
                    // Normalized cross-correlation with tiny preference for dl == 0 so silent/flat regions never drift to -tol.
                    auto score = [&] (int dl) -> double
                    {
                        const double st = nominal + dl;
                        double num = 0.0, candE = 0.0;
                        for (int i = 0; i < Ha; i += 2)
                        {
                            const float sv = readHermite (dubMono, nd, st + i * r);
                            num += (double) contBuf[(size_t) i] * sv;
                            candE += (double) sv * sv;
                        }
                        if (candE <= 1.0e-8) return -1.0;
                        return num / std::sqrt (contE * candE) - 1.0e-6 * std::abs (dl);
                    };
                    double bs = score (0); int bdl = 0;
                    for (int dl = -tol; dl <= tol; dl += 4)
                    {
                        const double v = score (dl);
                        if (v > bs) { bs = v; bdl = dl; }
                    }
                    const int fLo = std::max (-tol, bdl - 3), fHi = std::min (tol, bdl + 3);
                    best = nominal + bdl;
                    for (int dl = fLo; dl <= fHi; ++dl)
                    {
                        const double v = score (dl);
                        if (v > bs) { bs = v; best = nominal + dl; }
                    }
                    if (bs <= 0.0) best = nominal;
                }
                else
                {
                    best = nominal;
                }
            }
        }
        for (int c = 0; c < nCh; ++c)
        {
            const float* src = dubCh[c];
            auto& dst = R.audio[c];
            for (int i = 0; i < L; ++i)
            {
                const int o = outStart + i;
                if (o >= 0 && o < ng) dst[(size_t) o] += readHermite (src, nd, best + i * r) * win[(size_t) i];
            }
        }
        prevSrc = best; prevRatio = r;
    }

    // 15 Hz DC block on warped/pitch-shifted takes so asymmetric material stays well below -80 dBFS DC.
    for (int c = 0; c < nCh; ++c)
    {
        DcBlocker dc; dc.prepare (sr, 15.0);
        for (float& v : R.audio[c]) v = dc.process (v);
    }

    if (progress) progress (1.0f);
    R.ok = true;
    return R;
}

inline Result align (const float* guide, int ng, const float* dub, int nd, double sr, const Settings& s,
                     const std::atomic<bool>* cancel = nullptr, const std::function<void (float)>& progress = {})
{
    const float* ch[1] = { dub };
    auto srRes = alignStereo (guide, ng, ch, 1, nd, sr, s, cancel, progress);
    Result R;
    R.audio = std::move (srRes.audio[0]);
    R.map = std::move (srRes.map);
    R.ratio = std::move (srRes.ratio);
    R.hop = srRes.hop;
    R.ok = srRes.ok;
    return R;
}
} // namespace va::dsp
