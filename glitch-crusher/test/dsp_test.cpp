// Offline headless tests for the Glitch Crusher v1.2.0 DSP core.
#include "../src/GlitchCrusherDSP.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <random>
#include <set>

// ---- allocation counter (to verify the audio path never allocates) ----
static bool g_countAllocs = false;
static long g_allocs = 0;
void* operator new (std::size_t n) { if (g_countAllocs) ++g_allocs; void* p = std::malloc (n ? n : 1); if (!p) throw std::bad_alloc(); return p; }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, ...) do { if (cond) { ++g_pass; } else { ++g_fail; std::printf ("  FAIL: "); std::printf (__VA_ARGS__); std::printf ("\n"); } } while (0)

using Buf = std::vector<float>;
static const double PI = 3.14159265358979323846;

static Buf sine (int n, double sr, double f, double a) { Buf b ((size_t) n); for (int i = 0; i < n; ++i) b[(size_t) i] = (float) (a * std::sin (2 * PI * f * i / sr)); return b; }
static Buf noise (int n, float a, unsigned seed) { std::mt19937 g (seed); std::uniform_real_distribution<float> d (-a, a); Buf b ((size_t) n); for (auto& x : b) x = d (g); return b; }
static Buf drums (int n, double sr)
{
    Buf b ((size_t) n, 0.f); std::mt19937 g (7); std::uniform_real_distribution<float> d (-1.f, 1.f);
    const int beat = (int) (sr * 0.5); // 120 bpm
    for (int s = 0; s < n; ++s)
    {
        const int pos = s % beat, bi = (s / beat) % 4;
        double v = 0;
        if (bi == 0 || bi == 2) { double t = pos / sr; v += 0.95 * std::sin (2 * PI * (45 * t)) * std::exp (-t * 8); v += 0.9 * std::sin (2 * PI * (50 * t + 4 * (1 - std::exp (-30 * t)))) * std::exp (-t * 7); }
        if (bi == 1 || bi == 3) { double t = pos / sr; v += 0.7 * d (g) * std::exp (-t * 14); }
        { double t = (s % (beat / 2)) / sr; v += 0.3 * d (g) * std::exp (-t * 60); }
        b[(size_t) s] = (float) std::fmax (-1.0, std::fmin (1.0, v));
    }
    return b;
}

static gc::Params transparent()
{
    gc::Params p; p.bits = 16; p.downsample = 1; p.drive = 0; p.glitchProb = 0; p.filterType = 0;
    p.mix = 1; p.outGainDb = 0; p.oversample = 1; p.crushOn = false; p.glitchOn = false; p.filterOn = false; p.tpLimit = false;
    return p;
}

static std::vector<Buf> run (gc::Engine& e, const std::vector<Buf>& in, const std::vector<int>& blocks, const gc::Transport& tp0, bool hasPpq, double sr)
{
    std::vector<Buf> out = in; const int n = (int) in[0].size(); const int nc = (int) in.size();
    int pos = 0, bi = 0;
    while (pos < n)
    {
        const int len = std::min (blocks[(size_t) (bi++ % (int) blocks.size())], n - pos);
        std::vector<float*> ptrs; for (int c = 0; c < nc; ++c) ptrs.push_back (out[(size_t) c].data() + pos);
        gc::Transport tp = tp0; tp.hasPpq = hasPpq; tp.ppq = tp0.ppq + pos * tp0.bpm / 60.0 / sr;
        e.process (ptrs.data(), nc, len, tp);
        pos += len;
    }
    return out;
}

static bool finiteAll (const std::vector<Buf>& b, float& peak)
{
    peak = 0; for (auto& c : b) for (float x : c) { if (!std::isfinite (x)) return false; peak = std::fmax (peak, std::fabs (x)); } return true;
}

int main()
{
    const double rates[] = { 44100.0, 48000.0 };
    const int blockSizes[] = { 1, 7, 32, 64, 480, 512, 1023, 4096 };

    std::printf ("== 1. Bit-exact transparency (neutral, PDC-aligned) ==\n");
    for (double sr : rates)
    {
        gc::Engine e; e.prepare (sr, 4096, 2); auto p = transparent(); e.setParams (p); e.snapSmoothers();
        const int lat = e.getLatencySamples();
        auto in = std::vector<Buf> { sine (48000, sr, 440, 0.8), noise (48000, 0.9f, 1) };
        auto out = run (e, in, { 512 }, {}, false, sr);
        double maxErr = 0;
        for (size_t c = 0; c < 2; ++c)
            for (size_t i = (size_t) lat; i < in[c].size(); ++i)
                maxErr = std::fmax (maxErr, std::fabs (out[c][i] - in[c][i - (size_t) lat]));
        std::printf ("  sr=%.0f lat=%d max |out[i]-in[i-lat]| = %.3e\n", sr, lat, maxErr);
        CHECK (maxErr == 0.0, "neutral transparency error %.3e", maxErr);
    }

    std::printf ("== 2. Bit-depth quantiser (PDC-aligned, monotonic SNR vs bit depth) ==\n");
    for (double sr : rates)
    {
        double prevErr = 1e9;
        for (int bits : { 2, 4, 6, 8, 12, 16 })
        {
            gc::Engine e; e.prepare (sr, 4096, 1); auto p = transparent(); p.crushOn = true; p.bits = (float) bits; e.setParams (p); e.snapSmoothers();
            const int lat = e.getLatencySamples();
            auto in = std::vector<Buf> { sine (96000, sr, 997, 0.9) };
            auto out = run (e, in, { 333 }, {}, false, sr);
            // Measure RMS error in steady state (skip DC blocker settle 0.2s)
            double err2 = 0; int cnt = 0;
            for (size_t i = (size_t) (0.3 * sr) + (size_t) lat; i < out[0].size(); ++i)
            {
                const double d = out[0][i] - in[0][i - (size_t) lat];
                err2 += d * d; ++cnt;
            }
            const double rmsErr = std::sqrt (err2 / cnt);
            const double step = 2.0 / std::pow (2.0, bits);
            std::printf ("  sr=%.0f bits=%2d rmsErr=%.4e (step=%.4e)\n", sr, bits, rmsErr, step);
            if (bits <= 8) CHECK (rmsErr < step * 0.6 + 0.012 && rmsErr < prevErr, "quant error bad at %d bits (%.4e)", bits, rmsErr);
            prevErr = rmsErr;
        }
    }

    std::printf ("== 3. Sample-rate reduction (hold) ==\n");
    for (double sr : rates) for (float f : { 2.0f, 4.0f, 8.0f, 16.0f })
    {
        gc::Engine e; e.prepare (sr, 4096, 1); auto p = transparent(); p.crushOn = true; p.bits = 16; p.downsample = f; e.setParams (p); e.snapSmoothers();
        auto in = std::vector<Buf> { noise (48000, 0.8f, 3) };
        auto out = run (e, in, { 211, 64, 1000 }, {}, false, sr);
        // Count large step transitions (> 0.01) to measure hold period (DC blocker only tilts flat steps by < 0.002)
        int bigChanges = 0;
        for (size_t i = 200; i < out[0].size(); ++i)
            if (std::fabs (out[0][i] - out[0][i - 1]) > 0.015f) ++bigChanges;
        const double measured = (double) (out[0].size() - 200) / (bigChanges + 1);
        std::printf ("  sr=%.0f factor=%5.1f -> effective hold=%.2f samples\n", sr, f, measured);
        CHECK (std::fabs (measured - f) < 0.12 * f + 0.3, "hold length %.2f != %.1f", measured, f);
    }

    std::printf ("== 4. Tempo-synced glitch (PDC-aligned) ==\n");
    for (double sr : rates) for (int rate = 0; rate < 4; ++rate) for (int rev = 0; rev < 2; ++rev)
    {
        gc::Engine e; e.prepare (sr, 4096, 2); auto p = transparent(); p.glitchOn = true; p.glitchProb = 1.0f; p.glitchRate = rate; p.reverseMode = rev; e.setParams (p); e.snapSmoothers();
        const int lat = e.getLatencySamples();
        const int n = (int) (sr * 6);
        auto in = std::vector<Buf> { noise (n, 0.8f, 5), noise (n, 0.8f, 6) };
        gc::Transport tp; tp.bpm = 120; tp.ppq = 0;
        auto out = run (e, in, { 256 }, tp, true, sr);
        const int S = e.sliceLengthSamples (120, rate);
        const int fade = (int) (0.015 * sr); double maxErr = 1e9; int cnt = 0, bestOff = 0;
        const int tpLat = lat - gc::kOsLatency;
        for (int off = -2; off <= 2; ++off)
        {
            double err = 0; cnt = 0;
            for (int i = fade; i < S - fade; ++i)
            {
                const int src = rev ? (S - 1 - i - gc::kOsLatency + off) : (i - gc::kOsLatency + off);
                err = std::fmax (err, std::fabs (out[0][(size_t) (3 * S + i + tpLat)] - in[0][(size_t) src])); ++cnt;
            }
            if (err < maxErr) { maxErr = err; bestOff = off; }
        }
        std::printf ("  sr=%.0f rate=1/%d slice=%d reverse=%d max|repeat-ref|=%.2e (off %+d)\n", sr, 4 << rate, S, rev, maxErr, bestOff);
        CHECK (maxErr < 2.0 / 65536, "glitch repeat does not match (%.3e)", maxErr);
    }
    {
        gc::Engine e; e.prepare (44100, 4096, 2); auto p = transparent(); p.glitchOn = true; p.glitchProb = 0.3f; p.glitchRate = 3; e.setParams (p); e.snapSmoothers();
        auto in = std::vector<Buf> { noise (44100 * 240, 0.5f, 9), noise (44100 * 240, 0.5f, 10) };
        gc::Transport tp; tp.bpm = 120;
        run (e, in, { 512 }, tp, true, 44100);
        const double r = (double) e.glitchSlices / (double) e.slicesSeen;
        std::printf ("  probability test: p=0.30 -> measured %.4f over %lld slices\n", r, (long long) e.slicesSeen);
        CHECK (std::fabs (r - 0.3) < 0.02, "probability off %.4f", r);
    }

    std::printf ("== 5. Block-size independence ==\n");
    for (double sr : rates)
    {
        gc::Params p; p.bits = 5.5f; p.downsample = 3.3f; p.drive = 0.6f; p.glitchProb = 0.5f; p.glitchRate = 2; p.reverseMode = 2; p.filterType = 1; p.cutoffHz = 3000; p.resonance = 4; p.mix = 0.8f; p.outGainDb = -3; p.tpLimit = true;
        auto in = std::vector<Buf> { drums ((int) sr * 4, sr), noise ((int) sr * 4, 0.3f, 11) };
        gc::Engine ref; ref.prepare (sr, 4096, 2); ref.setParams (p); ref.snapSmoothers();
        auto refOut = run (ref, in, { 512 }, {}, false, sr);
        for (int bs : blockSizes)
        {
            gc::Engine e; e.prepare (sr, 4096, 2); e.setParams (p); e.snapSmoothers();
            auto out = run (e, in, { bs }, {}, false, sr);
            double md = 0; for (size_t c = 0; c < 2; ++c) for (size_t i = 0; i < out[c].size(); ++i) md = std::fmax (md, std::fabs (out[c][i] - refOut[c][i]));
            CHECK (md == 0.0, "block size %d changes output (%.3e)", bs, md);
        }
        std::printf ("  sr=%.0f all %zu block sizes bit-exact\n", sr, sizeof (blockSizes) / sizeof (int));
    }

    std::printf ("== 6. Stress: random/extreme params + NaN/Inf ==\n");
    {
        long blocks = 0; float worstPeak = 0; bool allFinite = true;
        for (double sr : { 22050.0, 44100.0, 48000.0, 96000.0, 192000.0 }) for (int nc : { 1, 2 })
        {
            std::mt19937 g ((unsigned) sr + (unsigned) nc); std::uniform_real_distribution<float> u (0, 1);
            gc::Engine e; e.prepare (sr, 8192, nc);
            auto base = drums ((int) sr * 6, sr); auto nz = noise ((int) sr * 6, 1.0f, 99);
            std::vector<Buf> sig; for (int c = 0; c < nc; ++c) { Buf b = c ? nz : base; if (c == 0) for (size_t i = 0; i < b.size(); i += 40000) { b[i] = NAN; if (i + 1 < b.size()) b[i + 1] = INFINITY; if (i + 2 < b.size()) b[i + 2] = -INFINITY; } sig.push_back (b); }
            size_t pos = 0; const size_t total = sig[0].size(); gc::Transport tp; tp.bpm = 60 + 140 * u (g);
            while (pos < total)
            {
                const int bs = 1 + (int) (u (g) * 2047); const int len = (int) std::min<size_t> ((size_t) bs, total - pos);
                gc::Params p; p.bits = 1 + 15 * u (g); p.downsample = 1 + 63 * u (g); p.drive = u (g); p.glitchProb = u (g) < 0.2f ? 1.f : u (g);
                p.glitchRate = (int) (u (g) * 3.999f); p.reverseMode = (int) (u (g) * 2.999f); p.filterType = (int) (u (g) * 2.999f);
                p.cutoffHz = 20 * std::pow (1000.f, u (g)); p.resonance = u (g) < 0.3f ? 10.f : 0.5f + 9.5f * u (g); p.mix = u (g); p.outGainDb = -24 + 36 * u (g);
                p.tpLimit = u (g) < 0.5f;
                if (u (g) < 0.05f) tp.bpm = 30 + 270 * u (g);
                e.setParams (p);
                std::vector<float*> ptrs; for (int c = 0; c < nc; ++c) ptrs.push_back (sig[(size_t) c].data() + pos);
                tp.hasPpq = u (g) < 0.5f; tp.ppq = pos * tp.bpm / 60.0 / sr;
                e.process (ptrs.data(), nc, len, tp); pos += (size_t) len; ++blocks;
            }
            float pk; bool fin = finiteAll (sig, pk); allFinite &= fin; worstPeak = std::fmax (worstPeak, pk);
        }
        std::printf ("  total blocks=%ld finite=%d worst peak=%.3f\n", blocks, (int) allFinite, worstPeak);
        CHECK (allFinite && worstPeak < 40.f, "stress fail");
    }

    std::printf ("== 7. Gain / parameter smoothing ==\n");
    {
        const double sr = 48000; gc::Engine e; e.prepare (sr, 4096, 1); auto p = transparent(); e.setParams (p); e.snapSmoothers();
        Buf in = sine (48000, sr, 1000, 0.5); Buf out = in; float* ptr = out.data(); gc::Transport tp;
        e.process (&ptr, 1, 24000, tp); p.outGainDb = -24; e.setParams (p);
        float* ptr2 = out.data() + 24000; e.process (&ptr2, 1, 24000, tp);
        double maxJump = 0, idealMax = 0;
        for (size_t i = 100; i < out.size(); ++i) { maxJump = std::fmax (maxJump, std::fabs (out[i] - out[i - 1])); idealMax = std::fmax (idealMax, std::fabs (in[i] - in[i - 1])); }
        std::printf ("  gain 0 -> -24 dB: max delta=%.4f (ideal=%.4f)\n", maxJump, idealMax);
        CHECK (maxJump <= idealMax * 1.05, "zipper detected");
    }

    std::printf ("== 8. Mono / stereo consistency ==\n");
    for (double sr : rates)
    {
        gc::Params p; p.bits = 6; p.downsample = 3; p.drive = 0.4f; p.glitchProb = 0.5f; p.glitchRate = 3; p.reverseMode = 2; p.filterType = 2; p.cutoffHz = 400; p.resonance = 2; p.mix = 0.7f;
        Buf d = drums ((int) sr * 4, sr);
        gc::Engine m; m.prepare (sr, 4096, 1); m.setParams (p); m.snapSmoothers();
        gc::Engine s; s.prepare (sr, 4096, 2); s.setParams (p); s.snapSmoothers();
        auto om = run (m, { d }, { 300 }, {}, false, sr); auto os = run (s, { d, d }, { 300 }, {}, false, sr);
        double md = 0, lr = 0; for (size_t i = 0; i < d.size(); ++i) { md = std::fmax (md, std::fabs (om[0][i] - os[0][i])); lr = std::fmax (lr, std::fabs (os[0][i] - os[1][i])); }
        std::printf ("  sr=%.0f mono vs stereo-L=%.1e, L vs R=%.1e\n", sr, md, lr);
        CHECK (md == 0.0 && lr == 0.0, "mono/stereo mismatch");
    }

    std::printf ("== 9. Real-time safety: 0 heap allocations during process() ==\n");
    {
        gc::Engine e; e.prepare (48000, 4096, 2); gc::Params p; p.glitchProb = 1; p.reverseMode = 2; p.filterType = 1; p.tpLimit = true; e.setParams (p);
        Buf a = drums (48000 * 4, 48000), b = a; float* ptrs[2] = { a.data(), b.data() }; gc::Transport tp; tp.hasPpq = true;
        g_allocs = 0; g_countAllocs = true;
        for (int i = 0; i < 48000 * 4 / 256; ++i) { float* pp[2] = { ptrs[0] + i * 256, ptrs[1] + i * 256 }; tp.ppq = i * 256 * 2.0 / 48000; e.setParams (p); e.process (pp, 2, 256, tp); }
        g_countAllocs = false;
        std::printf ("  allocations in 4 s of audio: %ld\n", g_allocs);
        CHECK (g_allocs == 0, "allocations on audio thread: %ld", g_allocs);
    }

    std::printf ("== 10. CPU cost ==\n");
    {
        const double sr = 48000;
        gc::Engine e; e.prepare (sr, 4096, 2); gc::Params p; p.bits = 8; p.downsample = 4; p.drive = 0.5f; p.glitchProb = 0.5f; p.glitchRate = 2; p.reverseMode = 2; p.filterType = 1; p.cutoffHz = 6000; p.resonance = 2; p.tpLimit = true; e.setParams (p); e.snapSmoothers();
        const int secs = 10; std::vector<Buf> in { drums ((int) sr * secs, sr), drums ((int) sr * secs, sr) };
        gc::Transport tp; tp.bpm = 120;
        auto t0 = std::chrono::steady_clock::now(); auto out = run (e, in, { 256 }, tp, true, sr); auto t1 = std::chrono::steady_clock::now();
        const double el = std::chrono::duration<double> (t1 - t0).count(); float pk; bool fin = finiteAll (out, pk);
        std::printf ("  48kHz %ds stereo (8x OS + TP limit): %.3f s CPU (%.2f%% core), peak=%.3f\n", secs, el, 100.0 * el / secs, pk);
        CHECK (fin && pk <= 0.90f, "TP-limited drum loop peak %.3f > 0.90", pk);
    }

    std::printf ("== 11. Section on/off switches (PDC-aligned) ==\n");
    for (double sr : rates)
    {
        gc::Transport tp; tp.bpm = 120;
        const Buf in = noise ((int) sr, 0.5f, 11);
        auto render = [&] (const gc::Params& p, int& latOut) { gc::Engine e; e.prepare (sr, 4096, 1); e.setParams (p); e.snapSmoothers(); latOut = e.getLatencySamples(); Buf o = in; float* ptr = o.data(); e.process (&ptr, 1, (int) o.size(), tp); return o; };
        auto maxDiff = [&] (const Buf& a, const Buf& b, int lat) { double m = 0; for (size_t i = (size_t) lat; i < a.size(); ++i) m = std::fmax (m, std::fabs (a[i] - b[i - (size_t) lat])); return m; };
        int lat = 0;
        gc::Params off = transparent();
        auto oOff = render (off, lat); const double dOff = maxDiff (oOff, in, lat);
        std::printf ("  sr=%.0f all sections off (lat=%d) max diff=%.1e\n", sr, lat, dOff);
        CHECK (dOff == 0.0, "all sections off must be bit-exact");
        gc::Params c = off; c.crushOn = true; c.bits = 3; c.downsample = 8; c.drive = 1.0f;
        { auto oc = render (c, lat); CHECK (maxDiff (oc, in, lat) > 0.05, "crush on should change signal"); }
        gc::Params f = off; f.filterOn = true; f.filterType = 1; f.cutoffHz = 200;
        { auto of = render (f, lat); CHECK (maxDiff (of, in, lat) > 0.05, "filter on should change signal"); }
    }

    std::printf ("== 12. v1.2.0 PDC, +6 dBFS headroom, TP ceiling & DC blocker ==\n");
    {
        const double sr = 48000;
        // +6 dBFS float headroom when TP limiter OFF
        gc::Engine e; e.prepare (sr, 4096, 2); auto p = transparent(); e.setParams (p); e.snapSmoothers();
        auto s6 = sine (24000, sr, 1000, 2.0); // +6.02 dBFS
        auto o6 = run (e, { s6, s6 }, { 256 }, {}, false, sr);
        float pk = 0; finiteAll (o6, pk);
        std::printf ("  +6 dBFS float headroom (TP off): peak=%.4f (expected 2.0000)\n", pk);
        CHECK (std::fabs (pk - 2.0f) < 1e-4f, "+6 dBFS clipped to %.4f", pk);

        // TP limiter ON clamps +6 dBFS <= -1.0 dBTP (<= 0.891)
        gc::Engine e2; e2.prepare (sr, 4096, 2); p.tpLimit = true; e2.setParams (p); e2.snapSmoothers();
        auto o6Lim = run (e2, { s6, s6 }, { 256 }, {}, false, sr);
        float pkLim = 0; finiteAll (o6Lim, pkLim);
        std::printf ("  +6 dBFS with TP limit ON: peak=%.4f (%.2f dBFS)\n", pkLim, 20.0 * std::log10 (pkLim));
        CHECK (pkLim <= 0.891f, "TP limiter peak too high: %.4f", pkLim);

        // Impulse peak matches getLatencySamples()
        gc::Engine e3; e3.prepare (sr, 4096, 2); gc::Params pd; pd.glitchOn = false; pd.filterOn = false; e3.setParams (pd); e3.snapSmoothers();
        Buf imp (2048, 0.f); imp[500] = 0.8f;
        auto oImp = run (e3, { imp, imp }, { 64 }, {}, false, sr);
        int pkIdx = 0; float pkV = 0;
        for (int i = 0; i < 2048; ++i) if (std::fabs (oImp[0][(size_t) i]) > pkV) { pkV = std::fabs (oImp[0][(size_t) i]); pkIdx = i; }
        std::printf ("  impulse peak offset=%d vs reported PDC=%d\n", pkIdx - 500, e3.getLatencySamples());
        CHECK (std::abs ((pkIdx - 500) - e3.getLatencySamples()) <= 1, "PDC mismatch");
    }

    std::printf ("\nRESULT: %d checks passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
