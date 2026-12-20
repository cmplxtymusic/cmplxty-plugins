// Small real-time-safe DSP building blocks (no allocation in process calls, no JUCE dependency).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>

namespace qz
{
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

inline float dbToGain (float db) { return std::pow (10.0f, db * 0.05f); }
inline float clampf (float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
inline float sanitize (float x) { return std::isfinite (x) ? x : 0.0f; }
inline float lerp (float a, float b, float t) { return a + (b - a) * t; }

// One-pole smoothing value updated once per chunk.
struct Smooth
{
    float cur = 0, tgt = 0;
    void snap (float v) { cur = tgt = v; }
    float step (float a) { cur += (tgt - cur) * a; if (std::fabs (tgt - cur) < 1e-7f) cur = tgt; return cur; }
};
inline float smoothCoef (int nSamples, float seconds, float fs) { return 1.0f - std::exp (-(float) nSamples / (seconds * fs)); }

// Prevent denormals from slowing the audio thread.
struct DenormalGuard
{
   #if defined(__SSE__) || defined(_M_X64) || defined(__x86_64__)
    unsigned int old;
    DenormalGuard() { old = __builtin_ia32_stmxcsr(); __builtin_ia32_ldmxcsr (old | 0x8040u); }
    ~DenormalGuard() { __builtin_ia32_ldmxcsr (old); }
   #else
    DenormalGuard() {}
   #endif
};

// Topology-preserving SVF (stable under modulation).
struct SVF
{
    float s1 = 0, s2 = 0, a1 = 0, a2 = 0, a3 = 0, k = 1;
    void set (float fc, float Q, float fs)
    {
        fc = clampf (fc, 5.0f, fs * 0.47f);
        const float g = std::tan (kPi * fc / fs);
        k = 1.0f / Q;
        a1 = 1.0f / (1.0f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
    inline void process (float v0, float& lp, float& bp, float& hp)
    {
        const float v3 = v0 - s2;
        const float v1 = a1 * s1 + a2 * v3;
        const float v2 = s2 + a2 * s1 + a3 * v3;
        s1 = 2 * v1 - s1;
        s2 = 2 * v2 - s2;
        lp = v2; bp = v1; hp = v0 - k * v1 - v2;
    }
    inline float lowpass (float x)  { float l, b, h; process (x, l, b, h); return l; }
    inline float highpass (float x) { float l, b, h; process (x, l, b, h); return h; }
    inline float bandpass (float x) { float l, b, h; process (x, l, b, h); return b; }
    void reset() { s1 = s2 = 0; }
};

struct OnePoleLP
{
    float z = 0, a = 0;
    void set (float fc, float fs) { a = 1.0f - std::exp (-kTwoPi * fc / fs); }
    inline float process (float x) { z += a * (x - z); return z; }
    void reset() { z = 0; }
};

struct DCBlock
{
    float x1 = 0, y1 = 0, r = 0.995f;
    void setup (float fs) { r = 1.0f - (kTwoPi * 12.0f / fs); }
    inline float process (float x) { float y = x - x1 + r * y1; x1 = x; y1 = y; return y; }
    void reset() { x1 = y1 = 0; }
};

// Fractional delay line (power-of-two buffer, linear/cubic read).
struct DelayLine
{
    std::vector<float> buf; int mask = 0, w = 0;
    void init (int maxSamples)
    {
        int n = 1; while (n < maxSamples + 4) n <<= 1;
        buf.assign ((size_t) n, 0.0f); mask = n - 1; w = 0;
    }
    void reset() { std::fill (buf.begin(), buf.end(), 0.0f); w = 0; }
    inline void push (float x) { buf[(size_t) w] = x; w = (w + 1) & mask; }
    // d >= 1 : samples back from the most recent pushed sample (d=1 -> the sample pushed last)
    inline float read (float d) const
    {
        const int di = (int) d; const float f = d - (float) di;
        const int i0 = (w - di) & mask, i1 = (i0 - 1) & mask;
        return buf[(size_t) i0] + f * (buf[(size_t) i1] - buf[(size_t) i0]);
    }
    inline float readInt (int d) const { return buf[(size_t) ((w - d) & mask)]; }
};

// Plain allpass (Schroeder), integer delay.
struct Allpass
{
    std::vector<float> buf; int pos = 0, len = 1; float g = 0.5f;
    void init (int n, float gain) { len = std::max (1, n); buf.assign ((size_t) len, 0.0f); pos = 0; g = gain; }
    void reset() { std::fill (buf.begin(), buf.end(), 0.0f); pos = 0; }
    inline float process (float x)
    {
        const float d = buf[(size_t) pos];
        const float v = x - g * d;
        buf[(size_t) pos] = v;
        if (++pos >= len) pos = 0;
        return d + g * v;
    }
};

// xorshift noise
struct Noise
{
    uint32_t s = 22222u;
    inline float next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (float) (int32_t) s * (1.0f / 2147483648.0f); }
};

// Windowed-sinc half-band FIR for 2x oversampling (linear phase, odd length).
struct HalfBand
{
    // 1.1.0: 65 taps so the 4x cascade (group delay 32 hi-rate samples per filter) has an INTEGER base-rate latency of 48 samples.
    static constexpr int kTaps = 65;           // group delay (taps-1)/2 = 32 high-rate samples per filter
    float h[kTaps];
    HalfBand()
    {
        const int c = kTaps / 2;
        float sum = 0;
        for (int i = 0; i < kTaps; ++i)
        {
            const float t = (float) (i - c);
            const float sinc = (i == c) ? 0.5f : std::sin (kPi * 0.5f * t) / (kPi * t);
            const float u = (float) i / (float) (kTaps - 1);
            const float win = 0.42f - 0.5f * std::cos (kTwoPi * u) + 0.08f * std::cos (2 * kTwoPi * u);   // Blackman
            h[i] = sinc * win; sum += h[i];
        }
        for (int i = 0; i < kTaps; ++i) h[i] /= sum;      // unity DC gain
    }
};

struct Oversampler2x
{
    HalfBand hb;
    float upState[HalfBand::kTaps] = {}, dnState[HalfBand::kTaps] = {};
    int upPos = 0, dnPos = 0;
    static constexpr int latencyBaseSamples() { return HalfBand::kTaps - 1; }   // up + down filters = 62 hi-rate samples = 31 base-rate samples
    void reset() { std::memset (upState, 0, sizeof upState); std::memset (dnState, 0, sizeof dnState); upPos = dnPos = 0; }
    inline float fir (float* st, int& pos, float in)
    {
        st[pos] = in;
        float acc = 0; int idx = pos;
        for (int i = 0; i < HalfBand::kTaps; ++i) { acc += hb.h[i] * st[idx]; if (--idx < 0) idx = HalfBand::kTaps - 1; }
        if (++pos >= HalfBand::kTaps) pos = 0;
        return acc;
    }
    // upsample: returns two high-rate samples for one input
    inline void up (float x, float& o0, float& o1) { o0 = 2.0f * fir (upState, upPos, x); o1 = 2.0f * fir (upState, upPos, 0.0f); }
    inline float down (float a, float b) { const float r = fir (dnState, dnPos, a); fir (dnState, dnPos, b); return r; }
};

// 4x oversampler: two cascaded linear-phase half-band stages (1x <-> 2x <-> 4x).
// Latency = 32*(1/2 + 1/4 + 1/4 + 1/2) = 48 base-rate samples (exact integer).
struct Oversampler4x
{
    HalfBand hb;
    struct Stage
    {
        float upState[HalfBand::kTaps] = {}, dnState[HalfBand::kTaps] = {};
        int upPos = 0, dnPos = 0;
        void reset() { std::memset (upState, 0, sizeof upState); std::memset (dnState, 0, sizeof dnState); upPos = dnPos = 0; }
    };
    Stage s1, s2;
    static constexpr int latencyBaseSamples() { return 3 * (HalfBand::kTaps - 1) / 4; }   // 48
    void reset() { s1.reset(); s2.reset(); }
    inline float fir (const float* h, float* st, int& pos, float in)
    {
        st[pos] = in;
        float acc = 0; int idx = pos;
        for (int i = 0; i < HalfBand::kTaps; ++i) { acc += h[i] * st[idx]; if (--idx < 0) idx = HalfBand::kTaps - 1; }
        if (++pos >= HalfBand::kTaps) pos = 0;
        return acc;
    }
    inline void up2 (Stage& s, float x, float& o0, float& o1) { o0 = 2.0f * fir (hb.h, s.upState, s.upPos, x); o1 = 2.0f * fir (hb.h, s.upState, s.upPos, 0.0f); }
    inline float down2 (Stage& s, float a, float b) { const float r = fir (hb.h, s.dnState, s.dnPos, a); fir (hb.h, s.dnState, s.dnPos, b); return r; }
    // returns 4 high-rate samples for one input
    inline void up (float x, float* o4)
    {
        float a, b;
        up2 (s1, x, a, b);
        up2 (s2, a, o4[0], o4[1]);
        up2 (s2, b, o4[2], o4[3]);
    }
    inline float down (const float* i4)
    {
        const float a = down2 (s2, i4[0], i4[1]);
        const float b = down2 (s2, i4[2], i4[3]);
        return down2 (s1, a, b);
    }
};

// 8x oversampler: three cascaded linear-phase half-band stages (1x <-> 2x <-> 4x <-> 8x).
// Latency = 2 * 32 * (1/2 + 1/4 + 1/8) = 56 base-rate samples (exact integer).
struct Oversampler8x
{
    HalfBand hb;
    struct Stage
    {
        float upState[HalfBand::kTaps] = {}, dnState[HalfBand::kTaps] = {};
        int upPos = 0, dnPos = 0;
        void reset() { std::memset (upState, 0, sizeof upState); std::memset (dnState, 0, sizeof dnState); upPos = dnPos = 0; }
    };
    Stage s1, s2, s3;
    static constexpr int latencyBaseSamples() { return 7 * (HalfBand::kTaps - 1) / 8; }   // 56
    void reset() { s1.reset(); s2.reset(); s3.reset(); }
    inline float fir (float* st, int& pos, float in)
    {
        st[pos] = in;
        float acc = 0; int idx = pos;
        for (int i = 0; i < HalfBand::kTaps; ++i) { acc += hb.h[i] * st[idx]; if (--idx < 0) idx = HalfBand::kTaps - 1; }
        if (++pos >= HalfBand::kTaps) pos = 0;
        return acc;
    }
    inline void up2 (Stage& s, float x, float& o0, float& o1) { o0 = 2.0f * fir (s.upState, s.upPos, x); o1 = 2.0f * fir (s.upState, s.upPos, 0.0f); }
    inline float down2 (Stage& s, float a, float b) { const float r = fir (s.dnState, s.dnPos, a); fir (s.dnState, s.dnPos, b); return r; }
    inline void up (float x, float* o8)
    {
        float a, b, c[4];
        up2 (s1, x, a, b);
        up2 (s2, a, c[0], c[1]);
        up2 (s2, b, c[2], c[3]);
        for (int i = 0; i < 4; ++i) up2 (s3, c[i], o8[2 * i], o8[2 * i + 1]);
    }
    inline float down (const float* i8)
    {
        float c[4];
        for (int i = 0; i < 4; ++i) c[i] = down2 (s3, i8[2 * i], i8[2 * i + 1]);
        const float a = down2 (s2, c[0], c[1]);
        const float b = down2 (s2, c[2], c[3]);
        return down2 (s1, a, b);
    }
};

// 1.1.0 Nyquist guard: 8th-order elliptic low-pass (4 biquads; 0.1 dB passband ripple, 100 dB stopband, 20.5 kHz)
// run in the 8x oversampled domain right after a waveshaper. Unlike a 4th-order Butterworth at 19-20 kHz (only ~8 dB
// down at 24 kHz), it is flat to ~20 kHz and >= 28 dB down from 22 kHz, so shaped harmonics that would fold back into
// the audio band are removed before decimation.
// 1.1.0: linear-phase FIR Nyquist guard, 385 taps at the 8x rate (pass to 20 kHz, stop from 24.5 kHz at 48 kHz,
// about -78 dB at 24.5 kHz and -81 dB at 25 kHz). Exact constant group delay of 192 samples at 8x = 24 base-rate samples.
struct NyquistGuard
{
    static constexpr int kTaps = 385;
    static constexpr int kDelay8x = (kTaps - 1) / 2;          // 192
    static constexpr int latencyBaseSamples() { return kDelay8x / 8; }   // 24
    static constexpr float h[kTaps] = {
        6.3745035400e-05f, -5.7943586859e-06f, -1.0170333984e-05f, -1.6638762104e-05f, -2.4018232987e-05f, -3.0889085242e-05f,
        -3.5754673979e-05f, -3.7263232734e-05f, -3.4423542213e-05f, -2.6817161293e-05f, -1.4723007536e-05f, 8.1358985144e-07f,
        1.8061560486e-05f, 3.4760369140e-05f, 4.8419751804e-05f, 5.6652302058e-05f, 5.7571816710e-05f, 5.0122973282e-05f,
        3.4366312873e-05f, 1.1581896104e-05f, -1.5750087755e-05f, -4.4203146221e-05f, -6.9771867530e-05f, -8.8423644861e-05f,
        -9.6655397591e-05f, -9.2098412129e-05f, -7.3955530552e-05f, -4.3335508026e-05f, -3.2491389079e-06f, 4.1559204509e-05f,
        8.5206567957e-05f, 1.2131529380e-04f, 1.4400509052e-04f, 1.4890931190e-04f, 1.3315371001e-04f, 9.7233381497e-05f,
        4.4164440759e-05f, -2.0184752155e-05f, -8.7829747418e-05f, -1.4953409716e-04f, -1.9607673595e-04f, -2.1951482558e-04f,
        -2.1447544714e-04f, -1.7910380244e-04f, -1.1567754796e-04f, -3.0605902947e-05f, 6.6085480207e-05f, 1.6189473366e-04f,
        2.4336882321e-04f, 2.9794797630e-04f, 3.1578185546e-04f, 2.9136530509e-04f, 2.2464043906e-04f, 1.2147177081e-04f,
        -6.7307502795e-06f, -1.4414763001e-04f, -2.7244738057e-04f, -3.7313296716e-04f, -4.3013886251e-04f, -4.3223192721e-04f,
        -3.7497276390e-04f, -2.6180490069e-04f, -1.0421645274e-04f, 7.9324845487e-05f, 2.6535708543e-04f, 4.2839969694e-04f,
        5.4439932470e-04f, 5.9391931665e-04f, 5.6549390931e-04f, 4.5754059302e-04f, 2.7937587450e-04f, 5.0632364530e-05f,
        -2.0072266310e-04f, -4.4170893043e-04f, -6.3853602224e-04f, -7.6123279690e-04f, -7.8802338440e-04f, -7.0888995271e-04f,
        -5.2771226556e-04f, -2.6265287076e-04f, 5.5431794119e-05f, 3.8641352785e-04f, 6.8583184072e-04f, 9.1072449083e-04f,
        1.0256373617e-03f, 1.0079560035e-03f, 8.5182333536e-04f, 5.6997198683e-04f, 1.9313391927e-04f, -2.3308136479e-04f,
        -6.5352675671e-04f, -1.0105061303e-03f, -1.2515154860e-03f, -1.3367551928e-03f, -1.2453050705e-03f, -9.7914296431e-04f,
        -5.6417998844e-04f, -4.8182232512e-05f, 5.0451821780e-04f, 1.0208895430e-03f, 1.4285400950e-03f, 1.6657710301e-03f,
        1.6905168457e-03f, 1.4872481124e-03f, 1.0705739409e-03f, 4.8497713606e-04f, -1.9957045623e-04f, -8.9568929135e-04f,
        -1.5095206635e-03f, -1.9531217119e-03f, -2.1567680438e-03f, -2.0794342876e-03f, -1.7159720764e-03f, -1.0997846622e-03f,
        -3.0042559318e-04f, 5.8386287520e-04f, 1.4379000510e-03f, 2.1442742082e-03f, 2.5991351548e-03f, 2.7270250920e-03f,
        2.4926463942e-03f, 1.9078439144e-03f, 1.0325659279e-03f, -3.0625878434e-05f, -1.1481186793e-03f, -2.1716316732e-03f,
        -2.9574846049e-03f, -3.3862458993e-03f, -3.3802355553e-03f, -2.9162536333e-03f, -2.0317462358e-03f, -8.2305013091e-04f,
        5.6440380538e-04f, 1.9529385668e-03f, 3.1548723759e-03f, 3.9972231801e-03f, 4.3458497711e-03f, 4.1256719197e-03f,
        3.3340903778e-03f, 2.0454100686e-03f, 4.0519777062e-04f, -1.3852402668e-03f, -3.0927133471e-03f, -4.4816302792e-03f,
        -5.3454725339e-03f, -5.5361927021e-03f, -4.9874931684e-03f, -3.7285539943e-03f, -1.8858331877e-03f, 3.2797745319e-04f,
        2.6371302532e-03f, 4.7357634948e-03f, 6.3268448762e-03f, 7.1623241233e-03f, 7.0792953731e-03f, 6.0271773816e-03f,
        4.0817942832e-03f, 1.4437320371e-03f, -1.5798227238e-03f, -4.6084207462e-03f, -7.2334668329e-03f, -9.0701363337e-03f,
        -9.8096952020e-03f, -9.2657025091e-03f, -7.4076470839e-03f, -4.3769372567e-03f, -4.8209660527e-04f, 3.8277892570e-03f,
        8.0094282922e-03f, 1.1487185743e-02f, 1.3723872867e-02f, 1.4292472101e-02f, 1.2940182681e-02f, 9.6366102073e-03f,
        4.5993172691e-03f, -1.7077358657e-03f, -8.6044355907e-03f, -1.5251745288e-02f, -2.0731061513e-02f, -2.4138047267e-02f,
        -2.4681311005e-02f, -2.1775309780e-02f, -1.5117054434e-02f, -4.7375567791e-03f, 8.9785915116e-03f, 2.5308892846e-02f,
        4.3243522093e-02f, 6.1566706383e-02f, 7.8961406773e-02f, 9.4127112352e-02f, 1.0589904904e-01f, 1.1335664718e-01f,
        1.1591017710e-01f, 1.1335664718e-01f, 1.0589904904e-01f, 9.4127112352e-02f, 7.8961406773e-02f, 6.1566706383e-02f,
        4.3243522093e-02f, 2.5308892846e-02f, 8.9785915116e-03f, -4.7375567791e-03f, -1.5117054434e-02f, -2.1775309780e-02f,
        -2.4681311005e-02f, -2.4138047267e-02f, -2.0731061513e-02f, -1.5251745288e-02f, -8.6044355907e-03f, -1.7077358657e-03f,
        4.5993172691e-03f, 9.6366102073e-03f, 1.2940182681e-02f, 1.4292472101e-02f, 1.3723872867e-02f, 1.1487185743e-02f,
        8.0094282922e-03f, 3.8277892570e-03f, -4.8209660527e-04f, -4.3769372567e-03f, -7.4076470839e-03f, -9.2657025091e-03f,
        -9.8096952020e-03f, -9.0701363337e-03f, -7.2334668329e-03f, -4.6084207462e-03f, -1.5798227238e-03f, 1.4437320371e-03f,
        4.0817942832e-03f, 6.0271773816e-03f, 7.0792953731e-03f, 7.1623241233e-03f, 6.3268448762e-03f, 4.7357634948e-03f,
        2.6371302532e-03f, 3.2797745319e-04f, -1.8858331877e-03f, -3.7285539943e-03f, -4.9874931684e-03f, -5.5361927021e-03f,
        -5.3454725339e-03f, -4.4816302792e-03f, -3.0927133471e-03f, -1.3852402668e-03f, 4.0519777062e-04f, 2.0454100686e-03f,
        3.3340903778e-03f, 4.1256719197e-03f, 4.3458497711e-03f, 3.9972231801e-03f, 3.1548723759e-03f, 1.9529385668e-03f,
        5.6440380538e-04f, -8.2305013091e-04f, -2.0317462358e-03f, -2.9162536333e-03f, -3.3802355553e-03f, -3.3862458993e-03f,
        -2.9574846049e-03f, -2.1716316732e-03f, -1.1481186793e-03f, -3.0625878434e-05f, 1.0325659279e-03f, 1.9078439144e-03f,
        2.4926463942e-03f, 2.7270250920e-03f, 2.5991351548e-03f, 2.1442742082e-03f, 1.4379000510e-03f, 5.8386287520e-04f,
        -3.0042559318e-04f, -1.0997846622e-03f, -1.7159720764e-03f, -2.0794342876e-03f, -2.1567680438e-03f, -1.9531217119e-03f,
        -1.5095206635e-03f, -8.9568929135e-04f, -1.9957045623e-04f, 4.8497713606e-04f, 1.0705739409e-03f, 1.4872481124e-03f,
        1.6905168457e-03f, 1.6657710301e-03f, 1.4285400950e-03f, 1.0208895430e-03f, 5.0451821780e-04f, -4.8182232512e-05f,
        -5.6417998844e-04f, -9.7914296431e-04f, -1.2453050705e-03f, -1.3367551928e-03f, -1.2515154860e-03f, -1.0105061303e-03f,
        -6.5352675671e-04f, -2.3308136479e-04f, 1.9313391927e-04f, 5.6997198683e-04f, 8.5182333536e-04f, 1.0079560035e-03f,
        1.0256373617e-03f, 9.1072449083e-04f, 6.8583184072e-04f, 3.8641352785e-04f, 5.5431794119e-05f, -2.6265287076e-04f,
        -5.2771226556e-04f, -7.0888995271e-04f, -7.8802338440e-04f, -7.6123279690e-04f, -6.3853602224e-04f, -4.4170893043e-04f,
        -2.0072266310e-04f, 5.0632364530e-05f, 2.7937587450e-04f, 4.5754059302e-04f, 5.6549390931e-04f, 5.9391931665e-04f,
        5.4439932470e-04f, 4.2839969694e-04f, 2.6535708543e-04f, 7.9324845487e-05f, -1.0421645274e-04f, -2.6180490069e-04f,
        -3.7497276390e-04f, -4.3223192721e-04f, -4.3013886251e-04f, -3.7313296716e-04f, -2.7244738057e-04f, -1.4414763001e-04f,
        -6.7307502795e-06f, 1.2147177081e-04f, 2.2464043906e-04f, 2.9136530509e-04f, 3.1578185546e-04f, 2.9794797630e-04f,
        2.4336882321e-04f, 1.6189473366e-04f, 6.6085480207e-05f, -3.0605902947e-05f, -1.1567754796e-04f, -1.7910380244e-04f,
        -2.1447544714e-04f, -2.1951482558e-04f, -1.9607673595e-04f, -1.4953409716e-04f, -8.7829747418e-05f, -2.0184752155e-05f,
        4.4164440759e-05f, 9.7233381497e-05f, 1.3315371001e-04f, 1.4890931190e-04f, 1.4400509052e-04f, 1.2131529380e-04f,
        8.5206567957e-05f, 4.1559204509e-05f, -3.2491389079e-06f, -4.3335508026e-05f, -7.3955530552e-05f, -9.2098412129e-05f,
        -9.6655397591e-05f, -8.8423644861e-05f, -6.9771867530e-05f, -4.4203146221e-05f, -1.5750087755e-05f, 1.1581896104e-05f,
        3.4366312873e-05f, 5.0122973282e-05f, 5.7571816710e-05f, 5.6652302058e-05f, 4.8419751804e-05f, 3.4760369140e-05f,
        1.8061560486e-05f, 8.1358985144e-07f, -1.4723007536e-05f, -2.6817161293e-05f, -3.4423542213e-05f, -3.7263232734e-05f,
        -3.5754673979e-05f, -3.0889085242e-05f, -2.4018232987e-05f, -1.6638762104e-05f, -1.0170333984e-05f, -5.7943586859e-06f,
        6.3745035400e-05f,
    };
    float st[kTaps] = {}; int pos = 0;
    void setup (double, double) {}
    inline float process (float x)
    {
        st[pos] = x;
        double acc = 0.0; int idx = pos;
        for (int i = 0; i < kTaps; ++i) { acc += (double) h[i] * st[idx]; if (--idx < 0) idx = kTaps - 1; }
        if (++pos >= kTaps) pos = 0;
        return (float) acc;
    }
    void reset() { std::fill (std::begin (st), std::end (st), 0.0f); pos = 0; }
};
// Pure delay of the guard's group delay, at the 8x rate (for the un-shaped path, so drive-wet blends stay aligned).
struct GuardDelay
{
    float st[NyquistGuard::kDelay8x] = {}; int pos = 0;
    inline float process (float x) { const float y = st[pos]; st[pos] = x; if (++pos >= NyquistGuard::kDelay8x) pos = 0; return y; }
    void reset() { std::fill (std::begin (st), std::end (st), 0.0f); pos = 0; }
};
} // namespace qz
