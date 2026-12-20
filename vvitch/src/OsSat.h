// VVITCH 1.4.0: 8x oversampled saturator helper (FX-rack Distortion, Tape Age).
// 1x -> 8x polyphase IIR half-band upsampling, nonlinearity at 8x, 8x -> 2x decimation, 8th-order elliptic
// Nyquist guard at 2x (flat to 19.9 kHz, -65 dB at 24 kHz), 2x -> 1x decimation. Minimum-phase IIR: well under one
// sample of group delay in the audio band, so the reported latency (output-stage look-ahead) stays constant.
#pragma once
#include "Oversampler.h"
#include <cmath>

namespace vv::dsp
{
struct OsSat8
{
    cmx::Oversampler up, dn4, dn2;
    double z1[4] {}, z2[4] {};
    OsSat8() { up.setFactor (8); dn4.setFactor (4); dn2.setFactor (2); }
    void reset()
    {
        up.reset(); dn4.reset(); dn2.reset();
        for (int s = 0; s < 4; ++s) z1[s] = z2[s] = 0.0;
    }
    float guard (float in) noexcept
    {
        static constexpr double sos[4][5] = {
            {0.0122446629, 0.0215046918, 0.0122446629, -0.8784000668, 0.2481424784},
            {1.0, 0.7430929679, 1.0, -0.6995727099, 0.4961106939},
            {1.0, 0.1528600848, 1.0, -0.5297373383, 0.7519814796},
            {1.0, -0.0605944807, 1.0, -0.4557319160, 0.9275786286},
        };
        double x = (double) in;
        for (int s = 0; s < 4; ++s)
        {
            const double y = sos[s][0] * x + z1[s];
            z1[s] = sos[s][1] * x - sos[s][3] * y + z2[s];
            z2[s] = sos[s][2] * x - sos[s][4] * y;
            x = y;
        }
        return (float) x;
    }
    // f: nonlinearity applied to each 8x-rate sample
    template <class F>
    inline float process (float x, F&& f)
    {
        float hi[8]; up.up (x, hi);
        float m2[2];
        for (int h = 0; h < 2; ++h)
        {
            float q[4];
            for (int k = 0; k < 4; ++k) q[k] = f (hi[4 * h + k]);
            m2[h] = guard (dn4.down (q));
        }
        return dn2.down (m2);
    }
};
} // namespace vv::dsp

namespace vv::dsp
{
// 1.4.0 CPU fix: plain delay line standing in for a linear (pass-through) OsSat8 stage when the stage is inactive.
// Its length matches the linear OsSat8 peak delay, so the reported latency stays constant at near-zero CPU.
struct LinDelay
{
    static constexpr int N = 64;
    float b[2][N] {};
    int w = 0, d = 8;
    void reset() { for (auto& c : b) for (auto& v : c) v = 0.0f; w = 0; }
    inline void process (float& l, float& r)
    {
        b[0][w] = l; b[1][w] = r;
        int q = w - d; if (q < 0) q += N;
        l = b[0][q]; r = b[1][q];
        w = (w + 1) % N;
    }
};
} // namespace vv::dsp
