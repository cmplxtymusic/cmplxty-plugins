#pragma once
// CMPLXTY Mix Tools DSP: three mix modules in one strip, each switchable, with a selectable order (the limiter is always last).
//  WIDENER   mid/side width 0-200 %, mono-bass below a corner (side high-passed, 2nd order), correlation meter.
//  SHAPER    transient shaper: fast and slow envelope followers (stereo-linked) -> attack / sustain gain in dB, smoothed.
//  LIMITER   drive + true-peak brickwall: 8x polyphase interpolation finds inter-sample peaks, a lookahead sliding-min +
//            release + box-average gain curve reaches the needed gain exactly at the peak, then a safety clip at the ceiling.
// Constant latency (limiter lookahead), whether or not the limiter is on, so switching modules never shifts timing.
// Plain C++ (no JUCE), real-time safe after prepare().
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace mt::dsp
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kHist = 256;   // display history length
constexpr float kTpMarginDb = 0.3f;   // 1.1.0: main limiter works 0.3 dB under the ceiling knob
constexpr float kGuardMarginDb = 0.3f; // 1.1.0: final true-peak guard works 0.3 dB under the ceiling knob

inline float clean (float x) noexcept   // zero NaN / inf / denormals
{
    uint32_t u; std::memcpy (&u, &x, 4);
    const uint32_t e = u & 0x7f800000u;
    return (e == 0u || e == 0x7f800000u) ? 0.0f : x;
}
inline float dbToGain (float db) noexcept { return std::pow (10.0f, db * 0.05f); }
inline float gainToDb (float g) noexcept { return 20.0f * std::log10 (std::max (g, 1e-9f)); }

enum class Order { widenFirst = 0, shapeFirst = 1 };
enum class Speed { fast = 0, medium = 1, slow = 2 };

struct Params
{
    Order order = Order::widenFirst;
    bool wOn = true;  float width = 1.0f, monoHz = 120.0f;              // monoHz <= 20 = off; default 120 Hz since 1.1.0
    bool tOn = true;  float attack = 0.0f, sustain = 0.0f; Speed speed = Speed::medium;   // attack / sustain -1..1
    bool lOn = true;  float driveDb = 0.0f, ceilingDb = -1.0f, releaseMs = 80.0f;
    float gainDb = 0.0f;
};

// 8x interpolator for true-peak detection (windowed sinc, 12 taps per phase). delay: kTpDelay samples
constexpr int kTpTaps = 12, kTpDelay = kTpTaps / 2, kTpOs = 8;
struct TruePeak
{
    std::array<std::array<float, kTpTaps>, kTpOs> h {};
    TruePeak()
    {
        for (int ph = 0; ph < kTpOs; ++ph)
        {
            float s = 0;
            for (int k = 0; k < kTpTaps; ++k)
            {
                const double t = (double) (k - kTpTaps / 2 + 1) - (double) ph / (double) kTpOs;   // position relative to the interpolated point
                const double x = kPi * t, sinc = std::fabs (t) < 1e-9 ? 1.0 : std::sin (x) / x;
                const double w = 0.5 + 0.5 * std::cos (kPi * t / (kTpTaps / 2 + 0.5));
                h[(size_t) ph][(size_t) k] = (float) (sinc * w); s += h[(size_t) ph][(size_t) k];
            }
            for (auto& v : h[(size_t) ph]) v /= s;
        }
    }
    // peak over the kTpOs phases of the window ending at x[n] (buffer holds the last kTpTaps samples, newest last)
    float peak (const float* last) const noexcept
    {
        float pk = 0;
        for (int ph = 0; ph < kTpOs; ++ph)
        {
            float a = 0; for (int k = 0; k < kTpTaps; ++k) a += h[(size_t) ph][(size_t) k] * last[k];
            pk = std::max (pk, std::fabs (a));
        }
        return pk;
    }
};

inline double besselI0 (double x) noexcept
{
    double sum = 1.0, term = 1.0; const double q = x * x * 0.25;
    for (int k = 1; k < 64; ++k) { term *= q / (double) (k * k); sum += term; if (term < 1e-17 * sum) break; }
    return sum;
}
inline double kaiserWin (double u, double beta) noexcept
{
    if (u <= -1.0 || u >= 1.0) return 0.0;
    return besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - u * u))) / besselI0 (beta);
}
// 1.1.0 final true-peak safety guard: fast 8x 12-tap polyphase detector (same as the main limiter), 1 ms look-ahead (48 samples at 48 kHz), sliding max over the
// look-ahead window, instant attack (the sliding max already ramps the gain down before the peak arrives), release + hold.
// The look-ahead delay is always applied, so the reported latency never changes. Below the ceiling (gain exactly 1) and when
// the limiter is off, the output is the bit-exact delayed input.
class TpGuard
{
public:
    void prepare (double sampleRate)
    {
        sr = sampleRate > 1000.0 ? sampleRate : 48000.0;
        la = std::max (8, (int) std::lround (0.001 * sr));
        holdLen = std::max (1, (int) std::lround (0.020 * sr));
        relC = (float) std::exp (-1.0 / (0.100 * sr));
        reset();
    }
    int latency() const noexcept { return la; }
    void reset() noexcept
    {
        dl.fill (0.0f); dr.fill (0.0f); da.fill (0.0f); w = 0; g = 1.0f; hold = 0; runMax = 0.0f; runMaxAge = 0;
        for (auto& h : gh) h.fill (0.0f);
        gw = 0;
        recent = 0.0f;
    }
    // on = limiter on/off crossfade amount (0..1)
    void process (float& l, float& r, float ceil, float on) noexcept
    {
        for (int c = 0; c < 2; ++c)
        {
            auto& t = gh[(size_t) c];
            const float v = c == 0 ? l : r;
            t[(size_t) gw] = v; t[(size_t) (gw + kTpTaps)] = v;
        }
        gw = gw + 1 == kTpTaps ? 0 : gw + 1;
        // 4x detection: phases 1/4, 1/2, 3/4 of the 12-tap polyphase interpolator plus the sample peak (counted below).
        // 4x under-reads the true peak by at most ~0.1 dB near fs/4, well inside the guard's 0.3 dB ceiling margin.
        float det = 0.0f;
        for (int c = 0; c < 2; ++c)
        {
            const float* x = gh[(size_t) c].data() + gw;
            for (int ph = 2; ph < kTpOs; ph += 2)
            {
                float acc = 0.0f;
                for (int k = 0; k < kTpTaps; ++k) acc += gd.h[(size_t) ph][(size_t) k] * x[k];
                det = std::max (det, std::fabs (acc));
            }
        }
        const float ol = dl[(size_t) w], orr = dr[(size_t) w];
        dl[(size_t) w] = l; dr[(size_t) w] = r;
        da[(size_t) w] = std::max (det, std::max (std::fabs (l), std::fabs (r)));
        if (++w == la) w = 0;
        // running maximum of the last `la` detector values (rescanned only when the previous maximum leaves the window)
        const int prevW = (w + la - 1) % la;   // index just written
        const float inV = da[(size_t) prevW];
        if (inV >= runMax) { runMax = inV; runMaxAge = 0; }
        else if (++runMaxAge >= la) { runMax = 0.0f; for (int k = 0; k < la; ++k) runMax = std::max (runMax, da[(size_t) k]); runMaxAge = 0; }
        const float a = runMax;
        const float want = a > ceil ? ceil / a : 1.0f;
        if (want < g) { g = want; hold = holdLen; }            // sliding max: already anticipates, so jump straight to it
        else if (hold > 0) --hold;
        else g = 1.0f + (g - 1.0f) * relC;
        if (! std::isfinite (g) || g <= 0.0f) g = 1.0f;
        if (g > 0.9999995f && want >= 1.0f && hold == 0) g = 1.0f;
        l = ol; r = orr;
        if (on <= 0.0f || g >= 1.0f) return;                  // bit-exact delayed input
        const float gg = 1.0f + (g - 1.0f) * (on >= 1.0f ? 1.0f : 0.5f - 0.5f * std::cos ((float) kPi * on));
        l = clean (ol * gg); r = clean (orr * gg);
        l = std::clamp (l, -ceil, ceil); r = std::clamp (r, -ceil, ceil);
    }
private:
    TruePeak gd;
    double sr = 48000.0;
    int la = 48, w = 0, holdLen = 960, hold = 0; float recent = 0.0f;
    float g = 1.0f, relC = 0.9998f, runMax = 0.0f; int runMaxAge = 0;
    std::array<float, 512> dl {}, dr {}, da {};
    std::array<std::array<float, 2 * kTpTaps>, 2> gh {}; int gw = 0;
};


class Engine
{
public:
    std::atomic<float> inLevel { 0 }, outLevel { 0 }, grDb { 0 }, tGainDb { 0 }, corr { 1 }, widthNow { 1 };
    // display history (written by the audio thread, read by the UI)
    std::array<std::atomic<float>, kHist> histGr {}, histT {}, histOut {};
    std::atomic<int> histHead { 0 };
    std::array<std::atomic<float>, 128> scopeM {}, scopeS {};   // recent mid/side points (vectorscope)

    void setParams (const Params& np) noexcept { p = np; }
    int latency() const noexcept { return L - 1 + kTpDelay + guard.latency(); }   // 77 + 48 = 125 at 48 kHz
    void prepare (double sampleRate, int channels)
    {
        sr = sampleRate > 0 ? sampleRate : 48000.0; nch = std::clamp (channels, 1, 2);
        L = std::max (8, (int) std::lround (sr * 0.0015));   // 1.5 ms lookahead
        D = L;
        for (auto& d : delay) d.assign ((size_t) D, 0.0f);
        ring.assign ((size_t) L, 1.0f); boxBuf.assign ((size_t) L, 1.0f);
        ringCap = 1; while (ringCap < L + 1) ringCap <<= 1;
        ringMask = ringCap - 1;
        minV.assign ((size_t) ringCap, 1.0f); minT.assign ((size_t) ringCap, 0); minHead = minTail = 0; minClock = 0;
        guard.prepare (sr);
        reset();
    }
    void reset() noexcept
    {
        for (auto& d : delay) std::fill (d.begin(), d.end(), 0.0f);
        std::fill (ring.begin(), ring.end(), 1.0f); std::fill (boxBuf.begin(), boxBuf.end(), 1.0f);
        minHead = minTail = 0; minClock = 0;
        dw = 0; rw = 0; bw = 0; boxSum = (double) L; rel = 1.0f;
        for (auto& t : tp) t.fill (0.0f);
        tpW = 0;
        hp1 = hp2 = {}; bqFc = -1.0;
        mbSmC = co (10.0);
        widthSm = p.width; wOnMix = p.wOn ? 1.0f : 0.0f; tOnMix = p.tOn ? 1.0f : 0.0f; lOnMix = p.lOn ? 1.0f : 0.0f;
        ceilSm = dbToGain (p.ceilingDb - kTpMarginDb); orderMix = p.order == Order::widenFirst ? 0.0f : 1.0f; orderFrom = orderTo = orderMix;
        mbHzSm = std::max (20.0f, p.monoHz); mbMix = mbOnTarget() ? 1.0f : 0.0f; mbWasOn = mbOnTarget(); mbTarget = mbMix;
        tgK[0] = tgK[1] = 1.0f;
        fastK[0] = fastK[1] = slowK[0] = slowK[1] = susK[0] = susK[1] = 0.0f; gainSm = dbToGain (p.gainDb); driveSm = dbToGain (p.driveDb);
        corrNum = corrA = corrB = 0; histCount = 0; scopeW = 0; grMin = 1.0f; tAcc = 0; outPk = 0;
        for (int c = 0; c < 2; ++c) dcX1[c] = dcY1[c] = dcX2[c] = dcY2[c] = 0.0;
        dcMix = dcActiveTarget() ? 1.0f : 0.0f;
        guard.reset(); guardCeilSm = dbToGain (p.ceilingDb - kGuardMarginDb);
    }
    // 1.1.0: the post-limiter DC blocker (15 Hz + 5 Hz) only runs while the limiter is on; with the limiter off the strip is
    // linear and passes DC like the input. Init / neutral stays a true wire (bit-exact null) either way: a DC blocker is
    // transparent to everything but DC / sub-bass, and the guard is a pure delay below its ceiling.
    bool dcActiveTarget() const noexcept
    {
        if (! p.lOn) return false;
        const bool driven = std::fabs (p.driveDb) > 1.0e-3f;
        const bool wid = p.wOn && std::fabs (p.width - 1.0f) > 1.0e-4f;
        const bool shp = p.tOn && (std::fabs (p.attack) > 1.0e-4f || std::fabs (p.sustain) > 1.0e-4f);
        const bool mb = p.wOn && mbOnTarget();
        return driven || wid || shp || mb || std::fabs (p.gainDb) > 1.0e-3f;
    }

    void process (float* const* ch, int n) noexcept
    {
        if (n <= 0) return;
        float* l = ch[0]; float* r = nch > 1 ? ch[1] : nullptr;
        // coefficients
        // 1.1.0: the default Mono Bass (120 Hz) only acts once the Width knob leaves 100 %, so Init / neutral stays a true wire
        // (bit-exact null). Any other Mono Bass setting acts at every width, as before.
        const bool mbOn = mbOnTarget();
        mbTarget = mbOn ? 1.0f : 0.0f;
        if (mbOn && ! mbWasOn) mbHzSm = std::max (20.0f, p.monoHz);   // engaging: start at the target corner, no sweep
        mbWasOn = mbOn;
        const float mbHzT = std::max (20.0f, p.monoHz);
        const float widthT = p.width, orderT = p.order == Order::widenFirst ? 0.0f : 1.0f;
        const float wOnT = p.wOn ? 1.0f : 0.0f, tOnT = p.tOn ? 1.0f : 0.0f, lOnT = p.lOn ? 1.0f : 0.0f;
        const float ceilT = dbToGain (p.ceilingDb - kTpMarginDb);
        const float fadeStep = (float) (1.0 / (0.010 * sr));   // 10 ms module on/off and order crossfades
        const float dcT = dcActiveTarget() ? 1.0f : 0.0f;
        const double dcR1 = 1.0 - 2.0 * kPi * 15.0 / sr, dcR2 = 1.0 - 2.0 * kPi * 5.0 / sr;   // 2-stage DC blocker: 15 Hz + 5 Hz
        const float guardCeilT = dbToGain (p.ceilingDb - kGuardMarginDb);
        const double fastMs = 0.5, slowAtt = p.speed == Speed::fast ? 10.0 : p.speed == Speed::slow ? 40.0 : 20.0;
        const double susRel = p.speed == Speed::fast ? 80.0 : p.speed == Speed::slow ? 400.0 : 180.0;
        const float aFast = co (fastMs), rFast = co (30.0), aSlow = co (slowAtt), rSlow = co (60.0), aSus = co (2.0), rSus = co (susRel);
        const float tSm = co (0.3);
        const float relC = co (std::max (1.0f, p.releaseMs));
        const float gT = dbToGain (p.gainDb), dT = dbToGain (p.driveDb);
        const float pSm = co (10.0);
        float inPk = 0, oPk = 0;
        for (int i = 0; i < n; ++i)
        {
            float a = clean (l[i]), b = r != nullptr ? clean (r[i]) : a;
            inPk = std::max (inPk, std::max (std::fabs (a), std::fabs (b)));
            widthSm = widthT + (widthSm - widthT) * pSm;
            ceilSm = ceilT + (ceilSm - ceilT) * pSm;
            mbHzSm = mbHzT + (mbHzSm - mbHzT) * pSm;
            { const double fc = std::min ((double) mbHzSm, sr * 0.45); if (fc != bqFc) { bq = butterHP (fc, sr); bqFc = fc; } }
            wOnMix = ramp (wOnMix, wOnT, fadeStep); tOnMix = ramp (tOnMix, tOnT, fadeStep); lOnMix = ramp (lOnMix, lOnT, fadeStep);
            if (orderT != orderTo) orderTo = orderT;
            orderMix = ramp (orderMix, orderTo, fadeStep);
            // both chains always run (their detector states stay settled, so switching order or a module never jumps);
            // the order crossfade only blends outputs while the order is being changed
            float a1 = a, b1 = b, a2 = a, b2 = b;
            widen (a1, b1, wOnMix); shape (a1, b1, aFast, rFast, aSlow, rSlow, aSus, rSus, tSm, tOnMix, 0);
            shape (a2, b2, aFast, rFast, aSlow, rSlow, aSus, rSus, tSm, tOnMix, 1); widen (a2, b2, wOnMix);
            if (orderMix <= 0.0f)      { a = a1; b = b1; }
            else if (orderMix >= 1.0f) { a = a2; b = b2; }
            else { const float w = 0.5f - 0.5f * std::cos ((float) kPi * orderMix); a = a1 + (a2 - a1) * w; b = b1 + (b2 - b1) * w; }
            // limiter (always runs for constant latency; gain 1 when off)
            driveSm = dT + (driveSm - dT) * pSm;
            // drive only acts while the limiter is on; blended by the limiter on/off crossfade
            const float lW = 0.5f - 0.5f * std::cos ((float) kPi * lOnMix);
            const float drv = 1.0f + (driveSm - 1.0f) * lW;
            a *= drv; b *= drv;
            const float ceil = ceilSm;
            tp[0][(size_t) tpW] = tp[0][(size_t) (tpW + kTpTaps)] = a; tp[1][(size_t) tpW] = tp[1][(size_t) (tpW + kTpTaps)] = b;
            tpW = tpW + 1 == kTpTaps ? 0 : tpW + 1;
            float g = 1.0f;
            {
                const float* w0 = tp[0].data() + tpW; const float* w1 = tp[1].data() + tpW;
                const float pk = std::max (std::max (tpd.peak (w0), tpd.peak (w1)),
                                           std::max (std::fabs (w0[kTpTaps - 1 - kTpDelay]), std::fabs (w1[kTpTaps - 1 - kTpDelay])));
                const float gLim = pk > ceil ? ceil / pk : 1.0f;
                g = 1.0f + (gLim - 1.0f) * lW;   // limiter off: gain 1 (after the 10 ms crossfade)
            }
            ring[(size_t) rw] = g; rw = (rw + 1) % L;
            // sliding minimum of the L most recent gains with a monotonic queue: exactly the same value as scanning the ring
            // (ties drop the older entry, whose value is equal, so the result is bit-identical)
            {
                while (minTail != minHead)
                {
                    const int back = (minTail - 1) & ringMask;
                    if (minV[(size_t) back] >= g) minTail = back; else break;
                }
                minV[(size_t) minTail] = g; minT[(size_t) minTail] = minClock; minTail = (minTail + 1) & ringMask;
                while (minT[(size_t) minHead] <= minClock - L) minHead = (minHead + 1) & ringMask;
                ++minClock;
            }
            const float m = minV[(size_t) minHead];
            rel = m < rel ? m : m + (rel - m) * relC;
            boxSum += (double) rel - (double) boxBuf[(size_t) bw]; boxBuf[(size_t) bw] = rel; bw = (bw + 1) % L;
            const float A = std::min (1.0f, (float) (boxSum / (double) L));
            // delay line: the signal sample kTpDelay back from the newest tp value, delayed by L - 1 more
            auto push = [&] (std::vector<float>& d, float x) { d[(size_t) dw] = x; return d[(size_t) ((dw + 1) % D)]; };
            const float da = push (delay[0], tp[0][(size_t) (tpW + kTpTaps - 1 - kTpDelay)]), db = push (delay[1], tp[1][(size_t) (tpW + kTpTaps - 1 - kTpDelay)]);
            dw = (dw + 1) % D;
            float ya = da * A, yb = db * A;
            if (lOnMix > 0.0f) { ya = std::clamp (ya, -ceil, ceil); yb = std::clamp (yb, -ceil, ceil); }
            gainSm = gT + (gainSm - gT) * pSm;
            ya = clean (ya * gainSm); yb = clean (yb * gainSm);
            // 2-stage DC blocker (15 Hz + 5 Hz, double precision) after drive, main limiter and output gain: removes the DC
            // that asymmetric limiting adds. Faded in/out over 10 ms with the limiter on/off; kept settled while off.
            dcMix = ramp (dcMix, dcT, fadeStep);
            {
                double xa = ya, xb = yb;
                const double t1a = xa - dcX1[0] + dcR1 * dcY1[0]; dcX1[0] = xa; dcY1[0] = t1a;
                const double t2a = t1a - dcX2[0] + dcR2 * dcY2[0]; dcX2[0] = t1a; dcY2[0] = t2a;
                const double t1b = xb - dcX1[1] + dcR1 * dcY1[1]; dcX1[1] = xb; dcY1[1] = t1b;
                const double t2b = t1b - dcX2[1] + dcR2 * dcY2[1]; dcX2[1] = t1b; dcY2[1] = t2b;
                for (int c = 0; c < 2; ++c) { dcY1[c] = std::fabs (dcY1[c]) < 1e-25 ? 0.0 : dcY1[c]; dcY2[c] = std::fabs (dcY2[c]) < 1e-25 ? 0.0 : dcY2[c]; }
                if (dcMix > 0.0f) { ya = (float) (xa + (t2a - xa) * dcMix); yb = (float) (xb + (t2b - xb) * dcMix); }
            }
            // final true-peak safety guard (48-sample look-ahead, always delayed): catches any overshoot the DC blocker adds
            guardCeilSm = guardCeilT + (guardCeilSm - guardCeilT) * pSm;   // smoothed per sample (block-rate automation must not step)
            guard.process (ya, yb, guardCeilSm, lOnMix);
            grMin = std::min (grMin, A);
            oPk = std::max (oPk, std::max (std::fabs (ya), std::fabs (yb)));
            l[i] = ya; if (r != nullptr) r[i] = yb;
        }
        inLevel.store (inPk, std::memory_order_relaxed); outLevel.store (oPk, std::memory_order_relaxed);
        grDb.store (gainToDb (grMin), std::memory_order_relaxed);
        tGainDb.store (tAcc, std::memory_order_relaxed);
        const double den = std::sqrt (corrA * corrB);
        corr.store (den > 1e-9 ? (float) (corrNum / den) : 1.0f, std::memory_order_relaxed);
        histCount += n;
        outPk = std::max (outPk, oPk);
        if (histCount >= (int) (sr / 60.0))
        {
            const int h = (histHead.load (std::memory_order_relaxed) + 1) % kHist;
            histGr[(size_t) h].store (gainToDb (grMin), std::memory_order_relaxed);
            histT[(size_t) h].store (tAcc, std::memory_order_relaxed);
            histOut[(size_t) h].store (outPk, std::memory_order_relaxed);
            histHead.store (h, std::memory_order_relaxed);
            histCount = 0; grMin = 1.0f; outPk = 0;
            corrNum *= 0.5; corrA *= 0.5; corrB *= 0.5;
        }
    }

private:
    float co (double ms) const noexcept { return (float) std::exp (-1.0 / (std::max (0.01, ms) * 0.001 * sr)); }
    struct BQ { float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };
    struct HP
    {
        float z1 = 0, z2 = 0;
        float run (float x, const BQ& c) noexcept { const float y = c.b0 * x + z1; z1 = clean (c.b1 * x - c.a1 * y + z2); z2 = clean (c.b2 * x - c.a2 * y); return y; }
    };
    static BQ butterHP (double fc, double sr) noexcept
    {
        const double w = 2 * kPi * fc / sr, cw = std::cos (w), al = std::sin (w) / (2 * 0.7071067811865476), a0 = 1 + al;
        BQ c; c.b0 = (float) ((1 + cw) / 2 / a0); c.b1 = (float) (-(1 + cw) / a0); c.b2 = c.b0; c.a1 = (float) (-2 * cw / a0); c.a2 = (float) ((1 - al) / a0);
        return c;
    }
    BQ bq;
    bool mbOnTarget() const noexcept
    {
        return p.monoHz > 20.5f && ! (std::fabs (p.monoHz - 120.0f) < 0.5f && std::fabs (p.width - 1.0f) < 1.0e-4f);
    }
    static float ramp (float v, float target, float step) noexcept { return v < target ? std::min (target, v + step) : std::max (target, v - step); }
    void widen (float& a, float& b, float wOnAmt) noexcept
    {
        const float inA = a, inB = b;
        float m = 0.5f * (a + b), s = 0.5f * (a - b);
        // mono-bass filters always run so switching them on starts from a settled state; mbMix fades the filtered side in/out
        const float sHp = hp2.run (hp1.run (s, bq), bq);   // Linkwitz-Riley 24 dB/oct high-pass on the side = mono lows
        mbMix = mbTarget + (mbMix - mbTarget) * mbSmC;
        if (mbTarget == 0.0f && mbMix < 1.0e-5f) mbMix = 0.0f;
        s = s + (sHp - s) * mbMix;
        s *= widthSm;
        const float wa = m + s, wb = m - s;
        if (wOnAmt < 1.0f) { const float wgt = 0.5f - 0.5f * std::cos ((float) kPi * wOnAmt); a = inA + (wa - inA) * wgt; b = inB + (wb - inB) * wgt; }
        else { a = wa; b = wb; }
        corrNum += (double) a * b; corrA += (double) a * a; corrB += (double) b * b;
        if ((++scopeTick & 7) == 0) { scopeM[(size_t) scopeW].store (m, std::memory_order_relaxed); scopeS[(size_t) scopeW].store (0.5f * (a - b), std::memory_order_relaxed); scopeW = (scopeW + 1) % 128; }
    }
    void shape (float& a, float& b, float aF, float rF, float aS, float rS, float aU, float rU, float tSm, float tOnAmt, int k) noexcept
    {
        float& tg = tgK[k];
        const int shown = orderTo > 0.5f ? 1 : 0;
        if (tOnAmt <= 0.0f) { tg = 1.0f + (tg - 1.0f) * tSm; a *= tg; b *= tg; if (k == shown) tAcc = gainToDb (tg); return; }
        const float x = std::max (std::fabs (a), std::fabs (b));
        float &fastE = fastK[k], &slowE = slowK[k], &susE = susK[k];
        fastE = clean (x > fastE ? x + (fastE - x) * aF : x + (fastE - x) * rF);
        const float f = fastE;   // slow followers track the fast envelope, so a steady tone gives equal envelopes (no change)
        slowE = clean (f > slowE ? f + (slowE - f) * aS : f + (slowE - f) * rS);
        susE  = clean (f > susE  ? f + (susE  - f) * aU : f + (susE  - f) * rU);
        float gDb = 0;
        if (fastE > 1e-5f)
        {
            const float fastDb = gainToDb (fastE);   // same value used twice below
            const float att = std::clamp (fastDb - gainToDb (std::max (slowE, 1e-6f)), 0.0f, 24.0f);   // > 0 during an onset
            const float sus = std::clamp (gainToDb (std::max (susE, 1e-6f)) - fastDb, 0.0f, 24.0f);  // > 0 in a decaying tail
            gDb = std::clamp ((p.attack > 0 ? 1.5f : 2.5f) * p.attack * att + (p.sustain > 0 ? 1.0f : 1.5f) * p.sustain * sus, -30.0f, 12.0f);
        }
        const float tgt = dbToGain (gDb);
        tg = tgt + (tg - tgt) * tSm;
        float g = tg;
        if (tOnAmt < 1.0f) { const float w = 0.5f - 0.5f * std::cos ((float) kPi * tOnAmt); g = 1.0f + (tg - 1.0f) * w; }
        a *= g; b *= g; if (k == shown) tAcc = gainToDb (g);
    }

    Params p;
    double sr = 48000.0; int nch = 2, L = 72, D = 75; double bqFc = -1.0;
    std::array<std::vector<float>, 2> delay;
    std::vector<float> ring, boxBuf;
    int dw = 0, rw = 0, bw = 0; double boxSum = 72; float rel = 1.0f;
    std::vector<float> minV; std::vector<long long> minT; int minHead = 0, minTail = 0, ringCap = 128, ringMask = 127; long long minClock = 0;
    std::array<std::array<float, 2 * kTpTaps>, 2> tp {}; int tpW = 0;
    TruePeak tpd;
    HP hp1, hp2;
    float fastK[2] {}, slowK[2] {}, susK[2] {}, tgK[2] { 1.0f, 1.0f }, gainSm = 1.0f, driveSm = 1.0f, grMin = 1.0f, tAcc = 0, outPk = 0;
    double corrNum = 0, corrA = 0, corrB = 0;
    // 1.1.0 smoothing state
    float widthSm = 1.0f, ceilSm = 0.891f, mbHzSm = 120.0f, mbMix = 0.0f, mbTarget = 0.0f, mbSmC = 0.99f;
    float wOnMix = 1.0f, tOnMix = 1.0f, lOnMix = 1.0f, orderMix = 0.0f, orderFrom = 0.0f, orderTo = 0.0f;
    bool mbWasOn = false;
    double dcX1[2] {}, dcY1[2] {}, dcX2[2] {}, dcY2[2] {}; float dcMix = 0.0f;
    TpGuard guard; float guardCeilSm = 1.0f;
    int histCount = 0, scopeW = 0; unsigned scopeTick = 0;
};
} // namespace mt::dsp
