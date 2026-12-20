// Drift DSP core - plain C++17, no JUCE dependency.
//
// A selective-band frequency shifter (single-sideband modulation).
//
// Signal flow (per channel, stereo max):
//   in -> 3-way Linkwitz-Riley split (xoLow / xoHigh, 24/48/96 dB per octave, allpass-compensated so low+mid+high is flat)
//       low band / high band : pass through (a removed band is merged into the middle band, a soloed band is auditioned alone)
//       mid band             : [+ feedback] -> Hilbert allpass pair (I, Q) -> multiply by cos/sin of the shift phase -> shifted signal
//   Every band also runs through the same "I" allpass chain, so that at zero shift the whole thing is a pure allpass (flat).
//   out = low + high + ( (1-mix) * dry_mid + mix * shifted_mid )
//
// If only one band is left the shifter acts on the full signal (that falls out naturally: the removed bands are merged into the middle one).
//
// The Hilbert transformer is a pair of IIR allpass chains (7 sections each, designed with tools/design_hilbert.py): zero latency,
// 0.02 degree phase error from about 0.0004 x fs (19 Hz at 48 kHz) up to the mirror frequency. Below that the image sideband
// rejection falls off, as it does in every Hilbert based shifter.
//
// All buffers are fixed-size members: process() never allocates. Everything is block-size independent: smoothers run per sample,
// filter coefficients are refreshed every kCtlInterval samples on a counter that survives block boundaries.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#include "Oversampler.h"

namespace df
{
constexpr int    kMaxChannels = 2;
constexpr int    kCtlInterval = 8;     // coefficient refresh period (samples)
constexpr int    kLatency     = 0;     // the allpass Hilbert pair has no latency (1.2.0: the processor adds the output stage look-ahead)
constexpr double kPi          = 3.14159265358979323846;

// ---- Hilbert allpass pair, coefficients from tools/design_hilbert.py 7 0.0004 ----
// N=7 sections per path, band 0.0004 .. 0.4996 x fs, worst phase error 0.0206 deg  (image rejection ~74.9 dB)
constexpr int kHilbertN = 7;
constexpr double kHilbertI[7] = { 0.4681394417825615, 0.7668394303461943, 0.9081386682896411, 0.9654465855882227, 0.9873768816747949, 0.9957156711413337, 0.9993320078285751 };
constexpr double kHilbertQ[7] = { 0.2489527942875909, 0.6413745183281527, 0.8523066503771626, 0.9434676345672638, 0.9790296700631729, 0.9925058392278172, 0.9978149079794422 };

// allpass section H(z) = (c - z^-2) / (1 - c z^-2), c = a^2, transposed direct form II (double precision: poles sit close to the unit circle)
struct HilbertChain
{
    double c[kHilbertN] {};
    double s1[kHilbertN] {}, s2[kHilbertN] {};
    double delay = 0.0;     // the 'I' path carries a one-sample delay
    bool   useDelay = false;
    void init (const double* coefs, bool withDelay) { for (int i = 0; i < kHilbertN; ++i) c[i] = coefs[i] * coefs[i]; useDelay = withDelay; reset(); }
    void reset() { for (int i = 0; i < kHilbertN; ++i) s1[i] = s2[i] = 0.0; delay = 0.0; }
    inline double tick (double x)
    {
        for (int i = 0; i < kHilbertN; ++i)
        {
            const double y = c[i] * x + s1[i];
            s1[i] = s2[i];
            s2[i] = c[i] * y - x;
            x = y;
        }
        if (useDelay) { const double o = delay; delay = x; x = o; }
        if (! std::isfinite (x)) { reset(); return 0.0; }   // 1.2.0: never let a non-finite value live in the recursive state
        return x;
    }
};

// ---- Linkwitz-Riley crossover (cascade of TPT state-variable sections) ----
constexpr int kMaxSections = 8;
enum Slope { Slope24 = 0, Slope48, Slope96, NumSlopes };
constexpr const char* kSlopeNames[NumSlopes] = { "24 dB", "48 dB", "96 dB" };

// section Qs of the squared Butterworth (LR) response: LR4 = 2 x BW2, LR8 = 2 x BW4, LR16 = 2 x BW8
inline int slopeSections (int slope) { return slope == Slope24 ? 2 : slope == Slope48 ? 4 : 8; }
inline double slopeQ (int slope, int i)
{
    static const double bw2[2] = { 0.70710678118654752, 0.70710678118654752 };
    static const double bw4[4] = { 0.54119610014619698, 1.3065629648763766, 0.54119610014619698, 1.3065629648763766 };
    static const double bw8[8] = { 0.50979557910415916, 0.60134488693504529, 0.89997622313641570, 2.5629154477415055,
                                   0.50979557910415916, 0.60134488693504529, 0.89997622313641570, 2.5629154477415055 };
    return slope == Slope24 ? bw2[i] : slope == Slope48 ? bw4[i] : bw8[i];
}

struct SvfCoef { double a1 = 0, a2 = 0, a3 = 0, k = 1.4142; };
struct XoverCoefs
{
    SvfCoef s[kMaxSections];
    int     n = 4;
    void set (double fc, double sr, int slope)
    {
        n = slopeSections (slope);
        fc = std::min (fc, sr * 0.45);
        const double g = std::tan (kPi * fc / sr);
        for (int i = 0; i < n; ++i)
        {
            const double k = 1.0 / slopeQ (slope, i);
            s[i].k = k; s[i].a1 = 1.0 / (1.0 + g * (g + k)); s[i].a2 = g * s[i].a1; s[i].a3 = g * s[i].a2;
        }
    }
};
struct SvfState
{
    double ic1[kMaxSections] {}, ic2[kMaxSections] {};
    inline bool bad() const { for (int i = 0; i < kMaxSections; ++i) if (! std::isfinite (ic1[i]) || ! std::isfinite (ic2[i])) return true; return false; }
    void reset() { for (int i = 0; i < kMaxSections; ++i) ic1[i] = ic2[i] = 0.0; }
    // low-pass cascade
    inline double lp (const XoverCoefs& c, double x)
    {
        for (int i = 0; i < c.n; ++i)
        {
            const SvfCoef& k = c.s[i];
            const double v3 = x - ic2[i];
            const double v1 = k.a1 * ic1[i] + k.a2 * v3;
            const double v2 = ic2[i] + k.a2 * ic1[i] + k.a3 * v3;
            ic1[i] = 2.0 * v1 - ic1[i]; ic2[i] = 2.0 * v2 - ic2[i];
            x = v2;
        }
        return x;
    }
    // high-pass cascade
    inline double hp (const XoverCoefs& c, double x)
    {
        for (int i = 0; i < c.n; ++i)
        {
            const SvfCoef& k = c.s[i];
            const double v3 = x - ic2[i];
            const double v1 = k.a1 * ic1[i] + k.a2 * v3;
            const double v2 = ic2[i] + k.a2 * ic1[i] + k.a3 * v3;
            ic1[i] = 2.0 * v1 - ic1[i]; ic2[i] = 2.0 * v2 - ic2[i];
            x = x - k.k * v1 - v2;
        }
        return x;
    }
};

// ---- 1.2.0 feedback-loop Nyquist / DC guard: cascades of TPT SVF sections (double) ----
struct GuardLp
{
    static constexpr int kN = 4;
    double a1[kN] {}, a2[kN] {}, a3[kN] {}, k[kN] {};
    double ic1[kN] {}, ic2[kN] {};
    void set (double fc, double sr)
    {
        static const double q8[4] = { 0.5097955791041592, 0.6013448869350453, 0.8999762231364156, 2.5629154477415055 };
        fc = std::min (fc, sr * 0.45);
        const double g = std::tan (kPi * fc / sr);
        for (int i = 0; i < kN; ++i) { k[i] = 1.0 / q8[i]; a1[i] = 1.0 / (1.0 + g * (g + k[i])); a2[i] = g * a1[i]; a3[i] = g * a2[i]; }
    }
    void reset() { for (int i = 0; i < kN; ++i) ic1[i] = ic2[i] = 0.0; }
    inline double tick (double x)
    {
        for (int i = 0; i < kN; ++i)
        {
            const double v3 = x - ic2[i];
            const double v1 = a1[i] * ic1[i] + a2[i] * v3;
            const double v2 = ic2[i] + a2[i] * ic1[i] + a3[i] * v3;
            ic1[i] = 2.0 * v1 - ic1[i]; ic2[i] = 2.0 * v2 - ic2[i];
            x = v2;
        }
        if (! std::isfinite (x)) { reset(); return 0.0; }
        return x;
    }
};
struct GuardHp
{
    static constexpr int kN = 2;
    double a1[kN] {}, a2[kN] {}, a3[kN] {}, k[kN] {};
    double ic1[kN] {}, ic2[kN] {};
    void set (double fc, double sr)
    {
        static const double q4[2] = { 0.541196100146197, 1.3065629648763766 };
        const double g = std::tan (kPi * fc / sr);
        for (int i = 0; i < kN; ++i) { k[i] = 1.0 / q4[i]; a1[i] = 1.0 / (1.0 + g * (g + k[i])); a2[i] = g * a1[i]; a3[i] = g * a2[i]; }
    }
    void reset() { for (int i = 0; i < kN; ++i) ic1[i] = ic2[i] = 0.0; }
    inline double tick (double x)
    {
        for (int i = 0; i < kN; ++i)
        {
            const double v3 = x - ic2[i];
            const double v1 = a1[i] * ic1[i] + a2[i] * v3;
            const double v2 = ic2[i] + a2[i] * ic1[i] + a3[i] * v3;
            ic1[i] = 2.0 * v1 - ic1[i]; ic2[i] = 2.0 * v2 - ic2[i];
            x = x - k[i] * v1 - v2;
        }
        if (! std::isfinite (x)) { reset(); return 0.0; }
        return x;
    }
};

// ---- parameters (plain values, already in user units) ----
struct Params
{
    float coarseHz   = 0.0f;    // -10000..10000
    float fineHz     = 0.0f;    // -500..500
    bool  shiftOn    = true;
    float spreadHz   = 0.0f;    // -500..500 : L gets -spread/2, R gets +spread/2 (only when wide)
    bool  wide       = true;
    float mix        = 1.0f;    // 0..1 (applies to the shifted band)
    float feedback   = 0.0f;    // 0..0.95
    bool  keyOn      = false;
    float keyHzPerSemi = 10.0f; // -100..100 Hz per semitone away from MIDI note 60
    bool  lowBand    = true;    // false = the low band is removed (merged into the middle band)
    bool  highBand   = true;
    float xoLowHz    = 200.0f;  // 40..8000
    float xoHighHz   = 4000.0f; // 80..16000, kept at least 1.25x above xoLow
    int   slope      = Slope48;
    bool  soloLow = false, soloMid = false, soloHigh = false;
};

// ---- lock-free sample FIFO feeding the spectrum display (audio thread writes, GUI thread reads the newest N samples) ----
class SampleTap
{
public:
    static constexpr int kSize = 1 << 14;
    void push (float v) noexcept { const uint32_t w = widx.load (std::memory_order_relaxed); buf[w & (kSize - 1)].store (v, std::memory_order_relaxed); widx.store (w + 1, std::memory_order_release); }
    // copies the newest n samples (oldest first); returns false until n samples have been written
    bool latest (float* dst, int n) const noexcept
    {
        const uint32_t w = widx.load (std::memory_order_acquire);
        if (w < (uint32_t) n || n > kSize) return false;
        for (int i = 0; i < n; ++i) dst[i] = buf[(w - (uint32_t) n + (uint32_t) i) & (kSize - 1)].load (std::memory_order_relaxed);
        return true;
    }
private:
    std::array<std::atomic<float>, kSize> buf {};
    std::atomic<uint32_t> widx { 0 };
};

// ---- the engine ----
class Engine
{
public:
    Engine() { for (int c = 0; c < kMaxChannels; ++c) { ch[c].hi.init (kHilbertI, true); ch[c].hq.init (kHilbertQ, false);
                                                      ch[c].lowI.init (kHilbertI, true); ch[c].highI.init (kHilbertI, true); ch[c].dryI.init (kHilbertI, true); } }

    void prepare (double sampleRate, int channels)
    {
        sr = std::max (8000.0, sampleRate); nch = std::max (1, std::min (kMaxChannels, channels));
        auto tc = [this] (double sec) { return 1.0 - std::exp (-1.0 / (sec * sr)); };
        aShift = tc (0.015); aGain = tc (0.010); aXo = tc (0.015); aDry = tc (0.008);
        slopeStep = 1.0 / std::max (1.0, 0.010 * sr);
        for (auto& c : ch) { c.fbLp.set (0.30 * sr, sr); c.fbLp2.set (0.30 * sr, sr); c.fbHp.set (20.0, sr); c.osUp.setFactor (8); c.osDn.setFactor (8); }
        reset();
    }

    void reset()
    {
        for (auto& c : ch) { c.hi.reset(); c.hq.reset(); c.lowI.reset(); c.highI.reset(); c.dryI.reset();
                             c.resetFilters(); c.fbState = 0.0; c.phase = 0.0; c.shiftCur = 0.0; }
        // jump smoothers to their targets
        keyCur = 0.0;
        snap = true; heldCount = 0; ctlCounter = 0; slopeFade = 1.0; activeBank = 0;
        for (auto& c : ch) { c.fbLp.reset(); c.fbLp2.reset(); c.fbHp.reset(); c.osUp.reset(); c.osDn.reset(); }
    }

    void setParams (const Params& p) { target = p; }

    // MIDI (monophonic, last note wins; released keys fall back to the previous held key, then to no offset)
    void noteOn (int note)
    {
        note = std::max (0, std::min (127, note));
        noteOff (note);
        if (heldCount < (int) held.size()) held[(size_t) heldCount++] = note; else { for (int i = 1; i < heldCount; ++i) held[(size_t) i - 1] = held[(size_t) i]; held[(size_t) heldCount - 1] = note; }
    }
    void noteOff (int note)
    {
        int j = 0; for (int i = 0; i < heldCount; ++i) if (held[(size_t) i] != note) held[(size_t) j++] = held[(size_t) i];
        heldCount = j;
    }
    void allNotesOff() { heldCount = 0; }
    int  currentNote() const { return heldCount > 0 ? held[(size_t) heldCount - 1] : -1; }

    // The spectrum taps are only fed while a display is open
    void setDisplayActive (bool on) noexcept { displayActive.store (on, std::memory_order_relaxed); }
    const SampleTap& inTap()  const noexcept { return tapIn; }
    const SampleTap& outTap() const noexcept { return tapOut; }
    double sampleRate() const noexcept { return sr; }
    // 1.2.0: how much of the last processed sample was the true-wire dry copy (1 = fully neutral / mix 0 / shift off)
    double dryAmount() const noexcept { return dryAmt; }
    void setDryTrace (double* t) noexcept { dryTrace = t; }   // optional per-sample record for the processor's aligned dry blend

    // in-place processing
    void process (float* const* chans, int numChans, int n)
    {
        const int nc = std::min (numChans, nch);
        const bool tapOn = displayActive.load (std::memory_order_relaxed);
        const Params& p = target;

        // block-constant targets
        const bool lowOn = p.lowBand, highOn = p.highBand;
        const bool sLow = p.soloLow && lowOn, sMid = p.soloMid, sHigh = p.soloHigh && highOn;
        const bool anySolo = sLow || sMid || sHigh;
        const double tgtWl = lowOn ? 1.0 : 0.0, tgtWh = highOn ? 1.0 : 0.0;
        const double tgtGl = anySolo ? (sLow ? 1.0 : 0.0) : 1.0, tgtGm = anySolo ? (sMid ? 1.0 : 0.0) : 1.0, tgtGh = anySolo ? (sHigh ? 1.0 : 0.0) : 1.0;
        const double tgtMix = p.shiftOn ? (double) std::clamp (p.mix, 0.0f, 1.0f) : 0.0;
        const double tgtFb  = p.shiftOn ? (double) std::clamp (p.feedback, 0.0f, 0.95f) : 0.0;
        const double xoL = std::clamp ((double) p.xoLowHz, 20.0, sr * 0.2);
        const double xoH = std::clamp (std::max ((double) p.xoHighHz, xoL * 1.25), 40.0, sr * 0.42);
        const double keyTarget = (p.keyOn && heldCount > 0) ? (double) p.keyHzPerSemi * (double) (std::clamp (held[(size_t) heldCount - 1], 0, 96) - 60) : 0.0;
        const double maxShift = sr * 0.48;
        const double base = std::clamp ((double) p.coarseHz + (double) p.fineHz, -maxShift, maxShift);
        const double half = p.wide ? (double) p.spreadHz * 0.5 : 0.0;
        const double sgn[2] = { -1.0, 1.0 };
        // True dry at 0 Hz: when there is nothing to shift (coarse, fine, spread, feedback
        // and key-track all at zero, or Shift is off), cross-fade to a bit-transparent copy
        // of the input. The Hilbert path keeps running so engaging a shift is click-free.
        const bool wantDry = (! p.shiftOn)
                          || (std::fabs (base) < 1.0e-9
                              && std::fabs (half) < 1.0e-9
                              && std::fabs ((double) p.feedback) < 1.0e-9
                              && ! p.keyOn)
                          || (double) p.mix <= 0.0;            // 1.2.0: mix 0 is the dry signal (latency-aligned in the processor)


        if (snap)
        {
            wl = tgtWl; wh = tgtWh; gl = tgtGl; gm = tgtGm; gh = tgtGh; mixC = tgtMix; fbC = tgtFb; xoLc = xoL; xoHc = xoH; keyCur = keyTarget;
            for (int c = 0; c < kMaxChannels; ++c)
            {
                const double s = (nch == 1) ? 0.0 : sgn[c] * half;
                ch[c].shiftCur = std::clamp (base + keyTarget + s, -maxShift, maxShift);
            }
            slopeCur = p.slope; coefL.set (xoLc, sr, slopeCur); coefH.set (xoHc, sr, slopeCur); dryAmt = wantDry ? 1.0 : 0.0; snap = false;
        }
        if (p.slope != slopeCur)
        {
            // 1.2.0: clickless slope change. The old slope keeps running on its own filter bank while the new slope starts from
            // cleared states on the other bank; the two splits are crossfaded over ~10 ms (raised cosine).
            slopeOld = slopeCur; slopeCur = p.slope;
            for (auto& c : ch) c.bank[1 - activeBank].reset();
            activeBank = 1 - activeBank;
            slopeFade = 0.0;
            coefL.set (xoLc, sr, slopeCur); coefH.set (xoHc, sr, slopeCur);
            coefLo.set (xoLc, sr, slopeOld); coefHo.set (xoHc, sr, slopeOld);
        }

        for (int i = 0; i < n; ++i)
        {
            wl += aGain * (tgtWl - wl); wh += aGain * (tgtWh - wh);
            gl += aGain * (tgtGl - gl); gm += aGain * (tgtGm - gm); gh += aGain * (tgtGh - gh);
            mixC += aGain * (tgtMix - mixC); fbC += aGain * (tgtFb - fbC);
            const double tgtDry = wantDry ? 1.0 : 0.0;
            dryAmt += aDry * (tgtDry - dryAmt);
            if (dryAmt > 0.999999) dryAmt = 1.0;
            if (dryAmt < 1.0e-7) dryAmt = 0.0;
            keyCur += aShift * (keyTarget - keyCur);
            xoLc += aXo * (xoL - xoLc); xoHc += aXo * (xoH - xoHc);
            if (++ctlCounter >= kCtlInterval)
            {
                ctlCounter = 0; coefL.set (xoLc, sr, slopeCur); coefH.set (xoHc, sr, slopeCur);
                if (slopeFade < 1.0) { coefLo.set (xoLc, sr, slopeOld); coefHo.set (xoHc, sr, slopeOld); }
            }
            double fadeNew = 1.0;
            const bool fading = slopeFade < 1.0;
            if (fading) { slopeFade = std::min (1.0, slopeFade + slopeStep); fadeNew = 0.5 - 0.5 * std::cos (kPi * slopeFade); }

            double inMono = 0.0, outMono = 0.0;
            for (int c = 0; c < nc; ++c)
            {
                Chan& s = ch[c];
                double x = (double) chans[c][i];
                if (! std::isfinite (x) || std::fabs (x) > 1.0e6) x = 0.0;   // 1.2.0: input sanitiser
                // split
                double low, mid, highAp;
                splitBands (s.bank[activeBank], coefL, coefH, x, low, mid, highAp);
                if (fading)
                {
                    double lo2, mid2, hi2;
                    splitBands (s.bank[1 - activeBank], coefLo, coefHo, x, lo2, mid2, hi2);
                    low = lo2 + fadeNew * (low - lo2); mid = mid2 + fadeNew * (mid - mid2); highAp = hi2 + fadeNew * (highAp - hi2);
                }
                // band routing: removed bands merge into the middle one
                const double lowU = wl * low, highU = wh * highAp;
                const double midU = mid + (1.0 - wl) * low + (1.0 - wh) * highAp;
                // shift
                // 1.2.0: feedback guard - 8th-order LP (~0.30 fs) stops repeated upward shifts from climbing into Nyquist and
                // wrapping back; 4th-order HP (20 Hz) stops repeated downward shifts from piling up at DC.
                const double fbg = s.fbHp.tick (s.fbLp.tick (s.fbState));
                const double fb = fbC * s.fbLp2.tick (s.clipOs (fbg));   // post-clip LP: removes harmonics the clip creates above the guard band
                const double midIn = midU + fb;
                const double I = s.hi.tick (midIn), Q = s.hq.tick (midIn);
                const double spreadOff = nch == 1 ? 0.0 : sgn[c] * half;
                const double wantF = std::clamp (base + keyCur + spreadOff, -maxShift, maxShift);
                s.shiftCur += aShift * (wantF - s.shiftCur);
                s.phase += 2.0 * kPi * s.shiftCur / sr;
                if (s.phase > kPi) s.phase -= 2.0 * kPi; else if (s.phase < -kPi) s.phase += 2.0 * kPi;
                // I + jQ is analytic with a negative-frequency image; I*cos + Q*sin moves every component up by shiftCur (down when negative)
                const double S = I * std::cos (s.phase) + Q * std::sin (s.phase);
                s.fbState = S;
                const double dry = s.dryI.tick (midU);
                const double lowO = s.lowI.tick (lowU), highO = s.highI.tick (highU);
                const double y = gl * lowO + gh * highO + gm * ((1.0 - mixC) * dry + mixC * S);
                const double out = dryAmt * x + (1.0 - dryAmt) * y;
                // Snap to exact input once the crossfade has settled, so a null test at 0 Hz is digital-zero.
                double o = (dryAmt >= 0.999999) ? x : out;
                if (! std::isfinite (o) || s.bad()) { s.resetAll(); o = 0.0; }
                chans[c][i] = (float) o;
                inMono += x; outMono += o;
            }
            if (dryTrace != nullptr) dryTrace[i] = dryAmt;
            if (tapOn) { const double k = 1.0 / std::max (1, nc); tapIn.push ((float) (inMono * k)); tapOut.push ((float) (outMono * k)); }
        }
        // channels beyond what we process (should not happen) are left untouched
    }

private:
    static inline double softClipD (double x)
    {
        const double a = std::fabs (x);
        if (a <= 0.8) return x;
        const double y = 0.8 + 0.2 * std::tanh ((a - 0.8) / 0.2);
        return x < 0 ? -y : y;
    }
    static inline double softClip (double x)
    {
        const double a = std::fabs (x);
        if (a <= 0.8) return x;
        const double y = 0.8 + 0.2 * std::tanh ((a - 0.8) / 0.2);
        return x < 0 ? -y : y;
    }

    struct Chan
    {
        HilbertChain hi, hq, lowI, highI, dryI;
        struct Bank { SvfState hLp, hHp, lLp, lHp, aLp, aHp;
                      void reset() { hLp.reset(); hHp.reset(); lLp.reset(); lHp.reset(); aLp.reset(); aHp.reset(); }
                      bool bad() const { return hLp.bad() || hHp.bad() || lLp.bad() || lHp.bad() || aLp.bad() || aHp.bad(); } };
        Bank bank[2];
        GuardLp fbLp, fbLp2; GuardHp fbHp;
        cmx::Oversampler osUp, osDn;
        // 8x oversampled feedback soft clip (linear below 0.8, so quiet feedback is unchanged apart from the oversampler's tiny group delay)
        inline double clipOs (double x)
        {
            float hi[8];
            osUp.up ((float) x, hi);
            for (int k = 0; k < 8; ++k) hi[k] = (float) softClipD ((double) hi[k]);
            const double y = (double) osDn.down (hi);
            return std::isfinite (y) ? y : 0.0;
        }
        double fbState = 0.0, phase = 0.0, shiftCur = 0.0;
        void resetFilters() { bank[0].reset(); bank[1].reset(); }
        void resetAll() { resetFilters(); hi.reset(); hq.reset(); lowI.reset(); highI.reset(); dryI.reset(); fbLp.reset(); fbLp2.reset(); fbHp.reset(); fbState = 0.0; }
        bool bad() const { return bank[0].bad() || bank[1].bad() || ! std::isfinite (fbState); }
    };
    static inline void splitBands (Chan::Bank& b, const XoverCoefs& cL, const XoverCoefs& cH, double x, double& low, double& mid, double& highAp)
    {
        const double lpH = b.hLp.lp (cH, x);
        const double hpH = b.hHp.hp (cH, x);
        low = b.lLp.lp (cL, lpH);
        mid = b.lHp.hp (cL, lpH);
        highAp = b.aLp.lp (cL, hpH) + b.aHp.hp (cL, hpH);   // allpass-compensates the high band against the low/mid split
    }
    Chan ch[kMaxChannels];
    XoverCoefs coefL, coefH, coefLo, coefHo;
    int activeBank = 0, slopeOld = Slope48;
    double slopeFade = 1.0, slopeStep = 1.0 / 480.0;
    Params target;
    double sr = 48000.0, aShift = 0.001, aGain = 0.002, aXo = 0.001, aDry = 0.002;
    double wl = 1, wh = 1, gl = 1, gm = 1, gh = 1, mixC = 1, fbC = 0, xoLc = 200, xoHc = 4000, keyCur = 0, dryAmt = 1;
    int nch = 2, slopeCur = Slope48, ctlCounter = 0, heldCount = 0;
    bool snap = true;
    std::array<int, 16> held {};
    std::atomic<bool> displayActive { false };
    SampleTap tapIn, tapOut;
    double* dryTrace = nullptr;
};

// ---- FFT + spectrum analysis for the display ----
class Fft
{
public:
    void init (int log2n)
    {
        order = log2n; n = 1 << log2n;
        cosT.resize ((size_t) n / 2); sinT.resize ((size_t) n / 2); rev.resize ((size_t) n);
        for (int i = 0; i < n / 2; ++i) { cosT[(size_t) i] = (float) std::cos (2.0 * kPi * i / n); sinT[(size_t) i] = (float) -std::sin (2.0 * kPi * i / n); }
        for (int i = 0; i < n; ++i) { int r = 0; for (int b = 0; b < log2n; ++b) if (i & (1 << b)) r |= 1 << (log2n - 1 - b); rev[(size_t) i] = r; }
    }
    int size() const { return n; }
    void forward (float* re, float* im) const
    {
        for (int i = 0; i < n; ++i) { const int j = rev[(size_t) i]; if (j > i) { std::swap (re[i], re[j]); std::swap (im[i], im[j]); } }
        for (int len = 2; len <= n; len <<= 1)
        {
            const int halfLen = len >> 1, step = n / len;
            for (int i = 0; i < n; i += len)
                for (int k = 0; k < halfLen; ++k)
                {
                    const float wr = cosT[(size_t) (k * step)], wi = sinT[(size_t) (k * step)];
                    const int a = i + k, b = a + halfLen;
                    const float tr = re[b] * wr - im[b] * wi, ti = re[b] * wi + im[b] * wr;
                    re[b] = re[a] - tr; im[b] = im[a] - ti; re[a] += tr; im[a] += ti;
                }
        }
    }
private:
    int order = 0, n = 0;
    std::vector<float> cosT, sinT; std::vector<int> rev;
};

class SpectrumAnalyzer
{
public:
    void init (int log2n)
    {
        fft.init (log2n); const int n = fft.size();
        win.resize ((size_t) n); re.resize ((size_t) n); im.resize ((size_t) n);
        double sum = 0; for (int i = 0; i < n; ++i) { const double w = 0.5 - 0.5 * std::cos (2.0 * kPi * i / n); win[(size_t) i] = (float) w; sum += w; }
        norm = (float) (2.0 / sum);
    }
    int size() const { return fft.size(); }
    int bins() const { return fft.size() / 2; }
    // in: size() samples; out: bins() magnitudes in dB (0 dB = full-scale sine)
    void analyse (const float* in, float* outDb)
    {
        const int n = fft.size();
        for (int i = 0; i < n; ++i) { re[(size_t) i] = in[i] * win[(size_t) i]; im[(size_t) i] = 0.0f; }
        fft.forward (re.data(), im.data());
        for (int i = 0; i < n / 2; ++i) { const float m = std::sqrt (re[(size_t) i] * re[(size_t) i] + im[(size_t) i] * im[(size_t) i]) * norm; outDb[i] = 20.0f * std::log10 (m + 1.0e-9f); }
    }
private:
    Fft fft; std::vector<float> win, re, im; float norm = 1.0f;
};
} // namespace df
