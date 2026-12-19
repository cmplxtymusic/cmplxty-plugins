#pragma once
#include "Oversampler.h"
#include "Parameters.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>
namespace fallout
{
class Engine
{
  public:
    static constexpr int kSincTaps = 12, kSincHalf = 6;

    Engine() { initSincTable(); }

    void prepare(double rate)
    {
        *this = Engine();
        sr = rate > 1000 ? rate : 48000;
        smooth = 1.0 - std::exp(-1.0 / (.012 * sr));
        rampStep = 1.0f / std::max(1.0f, float(0.010 * sr)); // 10 ms raised-cosine toggle/bypass ramp
        const int cap = std::max(256, int(sr * 2.5) + 8);
        delayL.assign((size_t)cap, 0.f);
        delayR.assign((size_t)cap, 0.f);
        delayCap = cap;
        for (int i = 0; i < Count; ++i)
            current[i] = definitions[i].initial;
        cutoffNow = definitions[Cutoff].initial;
        smPrimed = false;

        // 8x polyphase elliptic IIR downsampler (4x->2x + 8th-order elliptic 2x guard LPF + 2x->1x)
        osDown4.setFactor(4);
        osDown2.setFactor(2);
        for (int s = 0; s < 4; ++s)
            aaZ1[s] = aaZ2[s] = 0.0;

        // 2-stage 15 Hz DC blocker
        dcR = std::exp(-2.0 * pi * 15.0 / sr);
        for (int c = 0; c < 2; ++c)
            dcX1[c] = dcY1[c] = dcX2[c] = dcY2[c] = 0.0;

        // 150 Hz LR4 side-only bass-mono HPF (two cascaded 2nd-order Butterworth HPFs)
        {
            const double w0 = 2.0 * pi * 150.0 / sr;
            const double cw = std::cos(w0), sw = std::sin(w0), alpha = sw / std::sqrt(2.0);
            const double a0 = 1.0 + alpha;
            bmB0 = (1.0 + cw) * 0.5 / a0;
            bmB1 = -(1.0 + cw) / a0;
            bmB2 = (1.0 + cw) * 0.5 / a0;
            bmA1 = -2.0 * cw / a0;
            bmA2 = (1.0 - alpha) / a0;
            for (int s = 0; s < 2; ++s)
                bmZ1[s] = bmZ2[s] = 0.0;
        }

        // 1 ms constant look-ahead true-peak limiter (48 samples at 48 kHz)
        limLa = std::max(1, int(std::lround(0.001 * sr)));
        limL.assign((size_t)limLa, 0.f);
        limR.assign((size_t)limLa, 0.f);
        limA.assign((size_t)limLa, 0.f);
        limW = 0;
        limiter = 1.f;
        limHoldLen = std::max(1, int(std::lround(0.020 * sr)));
        limHold = 0;
        limAtkC = 1.0f - std::pow(1e-4f, 1.0f / float(limLa));
        limRelC = 1.0f - std::exp(-1.0f / float(0.150 * sr));
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < kSincTaps; ++k)
                tpHist[c][k] = 0.f;
        tpHw = 0;
        smTpOn = 1.f;
        smBypass = 0.f;
    }

    int latencySamples() const noexcept { return limLa; }

    void set(const Settings &s) { target = s; }
    void setPattern(const Pattern &p)
    {
        pattern = p;
        if (pattern.length < 1)
            pattern.length = 1;
        if (pattern.length > maxSteps)
            pattern.length = maxSteps;
    }
    const Pattern &getPattern() const { return pattern; }
    void setTransport(double bpm, double ppq, bool playing)
    {
        tempo = (std::isfinite(bpm) && bpm > 10 && bpm < 400) ? bpm : 120.0;
        hostPpq = std::isfinite(ppq) ? ppq : 0.0;
        hostPlaying = playing;
    }
    void resetVoice()
    {
        gate = false;
        env = amp = 0;
        midiHeld = 0;
        liveNote = -1;
        transpose = 0;
        lastSeqStep = -1;
        pendingOff = -1;
    }
    // Incoming MIDI at the start of a block, sample-accurate offsets applied in tick via queue.
    void queueMidi(int sample, bool on, int note, float vel)
    {
        if (midiQ.size() < 64)
            midiQ.push_back({sample, note, on, vel});
    }
    void clearMidiQueue() { midiQ.clear(); }

    void tick(float &left, float &right, int sampleIndex) noexcept
    {
        for (auto &m : midiQ)
            if (m.sample == sampleIndex)
                applyMidi(m.on, m.note, m.vel);

        if (!smPrimed)
        {
            for (int k = 0; k < Count; ++k)
            {
                const float tv = target.value[k];
                current[k] = std::isfinite(tv) ? std::clamp(tv, definitions[k].low, definitions[k].high)
                                               : definitions[k].initial;
            }
            cutoffNow = current[Cutoff];
            smTpOn = current[TpLimit] >= 0.5f ? 1.f : 0.f;
            smBypass = current[Bypass] >= 0.5f ? 1.f : 0.f;
            smPrimed = true;
        }
        else
        {
            for (int k = 0; k < Count; ++k)
            {
                current[k] += float(smooth) * (target.value[k] - current[k]);
                if (!std::isfinite(current[k]))
                    current[k] = definitions[k].initial;
                else
                    current[k] = std::clamp(current[k], definitions[k].low, definitions[k].high);
            }
        }

        const bool seqOn = target.value[Seq] >= .5f;
        const int rateIdx = clampi(int(std::lround(target.value[Rate])), 0, 7);
        const int length = clampi(int(std::lround(target.value[Length])), 1, maxSteps);
        pattern.length = length;
        const double stepBeats = rateBeats[rateIdx];
        const double loopBeats = length * stepBeats;
        const double human = std::clamp(current[Human], 0.f, 1.f);

        if (seqOn && hostPlaying && loopBeats > 1.e-6)
        {
            // Detect step crossings between the previous and current ppq, including wrap.
            const double pos = wrap(hostPpq, loopBeats);
            if (lastPpqValid)
            {
                double prev = wrap(lastPpq, loopBeats);
                double delta = pos - prev;
                if (delta < -loopBeats * .5)
                    delta += loopBeats;
                if (delta > 0 && delta < loopBeats * .75)
                    triggerCrossings(prev, prev + delta, loopBeats, stepBeats, length, human);
            }
            else
            {
                // First sample of a run: fire a step whose trigger sits on this beat (usually step 0).
                triggerCrossings(pos - 1.0e-9, pos + 1.0e-12, loopBeats, stepBeats, length, human);
            }
            playStep = int(std::floor(wrap(pos, loopBeats) / stepBeats)) % length;
            playPpq = pos;
        }
        else
        {
            playStep = -1;
            lastPpqValid = false;
        }
        lastPpq = hostPpq;
        lastPpqValid = hostPlaying && seqOn;
        hostPpq += tempo / (60.0 * sr); // advance one sample of musical time for the next tick
                                          // (processor overwrites from the host at block start)

        // Pitch
        float targetMidi = voiceMidi + current[Tune] + voiceMicro * .01f;
        if (!gate && liveNote < 0)
            targetMidi = currentMidi;
        const float glideSec = .003f + current[Glide] * .45f;
        const float glideA = float(1 - std::exp(-1.0 / (glideSec * sr)));
        if (sliding && gate)
            currentMidi += (targetMidi - currentMidi) * glideA;
        else if (gate)
            currentMidi = targetMidi;
        const float hz = std::clamp(midiToHz(currentMidi), 8.f, float(sr * .42));

        // Envelopes
        const float decSec = std::max(.005f, current[Decay] * .001f);
        const float decA = float(std::exp(-1.0 / (decSec * sr)));
        if (gate)
        {
            env *= decA;
            amp += float(1 - std::exp(-1.0 / (.003 * sr))) * (ampTarget - amp);
        }
        else
        {
            env *= decA;
            amp *= float(std::exp(-1.0 / (.01 * sr)));
        }
        if (env < 1.e-6f)
            env = 0;
        if (amp < 1.e-6f)
            amp = 0;

        const float envAmt = current[EnvMod] * (voiceAccent ? (1.f + current[Accent]) : 1.f);
        const float cutHz = std::clamp(current[Cutoff] * std::exp2(env * envAmt * 4.8f), 20.f,
                                       float(sr * .42));
        cutoffNow += float(smooth) * (cutHz - cutoffNow);

        // 8x oversampled nonlinear path (osc + ladder + ADAA drive) with elliptic Nyquist guard
        float wet = 0.f;
        if (amp > 0.f)
        {
            float hi[8];
            const double sr8 = sr * 8.0;
            const float drv = current[Drive];
            const float preGain = .7f + drv * .9f;
            const float drvGain = 1.f + drv * 3.6f;
            for (int s = 0; s < 8; ++s)
            {
                const float osc = oscillator(hz, sr8);
                const float filtered = ladder(osc * preGain, cutoffNow, current[Resonance], sr8);
                const float driven = filtered * drvGain;
                const float sat = adaa(driven, prevDrive);
                prevDrive = driven;
                hi[s] = filtered * (1.f - drv) + sat * drv;
            }
            const float m2[2] = {aaGuard2x(osDown4.down(hi)), aaGuard2x(osDown4.down(hi + 4))};
            wet = clean(osDown2.down(m2) * amp);
        }
        else
        {
            const float z4[4] = {0.f, 0.f, 0.f, 0.f};
            const float m2[2] = {aaGuard2x(osDown4.down(z4)), aaGuard2x(osDown4.down(z4))};
            wet = clean(osDown2.down(m2));
            prevDrive = 0.f;
            for (auto &v : lp)
                if (std::abs(v) < 1.e-20f)
                    v = 0.f;
        }

        // Delay
        const int ddiv = clampi(int(std::lround(target.value[DelayDiv])), 0, 7);
        const float delayBeats = float(rateBeats[ddiv]);
        const float delaySamp = std::clamp(float(delayBeats * 60.0 / tempo * sr), 1.f, float(delayCap - 4));
        if (std::abs(delaySamp - delaySamples) > float(sr * .15))
            delaySamples = delaySamp; // snap on start-up or a large tempo/division jump
        else
            delaySamples += float(smooth) * (delaySamp - delaySamples);
        const float toneA = float(std::exp(-2 * pi * std::min(current[DelayTone], float(sr * .4)) / sr));
        float delayed = readDelay(delaySamples);
        delayLp += (1.f - toneA) * (delayed - delayLp);
        delayLp = clean(delayLp);
        delayed = delayLp;
        const int wi = delayWrite % delayCap;
        const float fb = std::clamp(current[DelayFb], 0.f, .95f);
        const float inject = clean(wet + delayed * fb);
        delayL[(size_t)wi] = inject;
        delayR[(size_t)wi] = inject;
        delayWrite = (delayWrite + 1) % delayCap;
        const float mix = std::clamp(current[DelayMix], 0.f, 1.f);
        float l = wet * (1.f - mix) + delayed * mix;
        float r = l;

        const float out = std::pow(10.f, current[Output] / 20.f);
        l *= out;
        r *= out;

        processOutputStage(l, r, target.value[TpLimit] >= 0.5f, target.value[Bypass] >= 0.5f);
        left = l;
        right = r;
    }

    // Output stage exposed for direct PDC / headroom / limiter verification in unit tests:
    // Bass-mono (<150 Hz LR4 side HPF) -> 2-stage 15 Hz DC blocker -> 4x windowed-sinc -1.0 dBTP limiter (1 ms look-ahead) -> clickless bypass.
    void processOutputStage(float &l, float &r, bool tpOn, bool bypassOn) noexcept
    {
        l = clean(l);
        r = clean(r);

        // 150 Hz LR4 side-only bass-mono (preserves Mid 100%, cleans <120 Hz stereo phase)
        {
            const double mid = 0.5 * ((double)l + (double)r);
            const double side = 0.5 * ((double)l - (double)r);
            double s1 = bmB0 * side + bmZ1[0];
            bmZ1[0] = bmB1 * side - bmA1 * s1 + bmZ2[0];
            bmZ2[0] = bmB2 * side - bmA2 * s1;
            double s2 = bmB0 * s1 + bmZ1[1];
            bmZ1[1] = bmB1 * s1 - bmA1 * s2 + bmZ2[1];
            bmZ2[1] = bmB2 * s1 - bmA2 * s2;
            if (std::abs(bmZ1[0]) < 1e-24) bmZ1[0] = 0.0;
            if (std::abs(bmZ2[0]) < 1e-24) bmZ2[0] = 0.0;
            if (std::abs(bmZ1[1]) < 1e-24) bmZ1[1] = 0.0;
            if (std::abs(bmZ2[1]) < 1e-24) bmZ2[1] = 0.0;
            l = float(mid + s2);
            r = float(mid - s2);
        }

        // 2-stage 15 Hz stereo DC blocker (double precision)
        {
            const double y1l = (double)l - dcX1[0] + dcR * dcY1[0]; dcX1[0] = (double)l; dcY1[0] = y1l;
            const double y2l = y1l - dcX2[0] + dcR * dcY2[0];       dcX2[0] = y1l;       dcY2[0] = y2l;
            const double y1r = (double)r - dcX1[1] + dcR * dcY1[1]; dcX1[1] = (double)r; dcY1[1] = y1r;
            const double y2r = y1r - dcX2[1] + dcR * dcY2[1];       dcX2[1] = y1r;       dcY2[1] = y2r;
            for (int c = 0; c < 2; ++c)
            {
                if (std::abs(dcY1[c]) < 1e-24) dcY1[c] = 0.0;
                if (std::abs(dcY2[c]) < 1e-24) dcY2[c] = 0.0;
            }
            l = clean(float(y2l));
            r = clean(float(y2r));
        }

        // 4x 12-tap Blackman-windowed sinc true-peak detector on look-ahead input
        const float tpG = rampCos(smTpOn, tpOn ? 1.f : 0.f, rampStep);
        const float byG = rampCos(smBypass, bypassOn ? 1.f : 0.f, rampStep);

        tpHist[0][(size_t)tpHw] = l;
        tpHist[1][(size_t)tpHw] = r;
        tpHw = (tpHw + 1 == kSincTaps) ? 0 : (tpHw + 1);
        const float a4 = 1.02f * std::max(tp4x(tpHist[0], tpHw), tp4x(tpHist[1], tpHw));

        const float dl = limL[(size_t)limW];
        const float dr = limR[(size_t)limW];
        limL[(size_t)limW] = l;
        limR[(size_t)limW] = r;
        limA[(size_t)limW] = std::max(a4, std::max(std::abs(l), std::abs(r)));
        limW = (limW + 1 == limLa) ? 0 : (limW + 1);

        float a = 0.f;
        for (int k = 0; k < limLa; ++k)
            a = std::max(a, limA[(size_t)k]);
        constexpr float thr = 0.861f; // -1.30 dB internal ceiling -> strictly <= -1.0 dBTP
        const float want = a > thr ? (thr / a) : 1.f;
        if (want < limiter)
        {
            limiter += (want - limiter) * limAtkC;
            limHold = limHoldLen;
        }
        else if (a > thr && want <= limiter * 1.01f)
        {
            limHold = limHoldLen;
        }
        else if (limHold > 0)
        {
            --limHold;
        }
        else
        {
            limiter += (1.f - limiter) * limRelC;
        }
        if (!std::isfinite(limiter) || limiter <= 0.f)
            limiter = 1.f;

        // Smooth gain reduction crossfade (when TP LIMIT off, full float headroom passes cleanly)
        const float activeGain = 1.f + (limiter - 1.f) * tpG;
        const float outGain = activeGain * (1.f - byG);
        l = clean(dl * outGain);
        r = clean(dr * outGain);
        reductionDb = tpG > 1e-4f ? -20.f * std::log10(std::max(activeGain, 1.e-8f)) : 0.f;
        outPeak = std::max(std::abs(l), std::abs(r));
    }

    int currentStep() const { return playStep; }
    float meter() const { return outPeak; }
    float reductionDb = 0;
    float outPeak = 0;
    int pendingOff = -1; // last released live note, for tests
    int transpose = 0;
    bool gate = false;

    // Pitch currently heading to (for glide tests)
    float currentMidi = 36, voiceMidi = 36, voiceMicro = 0, cutoffNow = 720;

  private:
    struct MidiEv
    {
        int sample, note;
        bool on;
        float vel;
    };
    static constexpr double pi = 3.14159265358979323846;
    static constexpr float pif = 3.14159265f;
    static float clean(float x)
    {
        return std::isfinite(x) && std::abs(x) > 1.e-25f ? std::clamp(x, -32.f, 32.f) : 0.f;
    }
    static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
    static float rampCos(float &state, float targetVal, float step) noexcept
    {
        if (state == targetVal)
            return targetVal;
        if (state < targetVal)
            state = std::min(targetVal, state + step);
        else
            state = std::max(targetVal, state - step);
        return 0.5f - 0.5f * std::cos(pif * state);
    }
    void initSincTable()
    {
        const double fracs[3] = {0.25, 0.5, 0.75};
        for (int p = 0; p < 3; ++p)
        {
            double sum = 0.0;
            for (int t = 0; t < kSincTaps; ++t)
            {
                const double x = double(t - kSincHalf + 1) - fracs[p];
                const double s = std::abs(x) < 1e-9 ? 1.0 : std::sin(pi * x) / (pi * x);
                const double u = (x + double(kSincHalf)) / double(kSincTaps);
                const double w = (u >= 0.0 && u <= 1.0)
                                     ? (0.42 - 0.5 * std::cos(2.0 * pi * u) + 0.08 * std::cos(4.0 * pi * u))
                                     : 0.0;
                sincPh[p][(size_t)t] = float(s * w);
                sum += s * w;
            }
            const float inv = sum > 1e-9 ? float(1.0 / sum) : 1.f;
            for (int t = 0; t < kSincTaps; ++t)
                sincPh[p][(size_t)t] *= inv;
        }
    }
    float tp4x(const float h[kSincTaps], int w) const noexcept
    {
        const int i0 = (w + kSincHalf - 1) % kSincTaps;
        const int i1 = (w + kSincHalf) % kSincTaps;
        float pk = std::max(std::abs(h[i0]), std::abs(h[i1]));
        for (int p = 0; p < 3; ++p)
        {
            const float *t = sincPh[p].data();
            float acc = 0.f;
            for (int k = 0; k < kSincTaps; ++k)
                acc += h[(w + k) % kSincTaps] * t[k];
            pk = std::max(pk, std::abs(acc));
        }
        return pk;
    }
    static double wrap(double x, double m)
    {
        if (m <= 0)
            return 0;
        x = std::fmod(x, m);
        if (x < 0)
            x += m;
        return x;
    }
    static float logcosh(float x)
    {
        const float a = std::abs(x);
        return a + std::log1p(std::exp(-2 * a)) - .69314718056f;
    }
    static float adaa(float x, float old)
    {
        return std::abs(x - old) > 1.e-3f ? (logcosh(x) - logcosh(old)) / (x - old) : std::tanh((x + old) * .5f);
    }
    static float polyblep(float t, float dt)
    {
        if (dt <= 0.f)
            return 0.f;
        if (t < dt)
        {
            const float u = t / dt;
            const float u2 = u * u;
            const float Iu = 0.5f + (0.75f * u2 * u2 - 2.f * u2 * u + 4.f * u) * (1.f / 6.f);
            return 2.f * (Iu - 1.f);
        }
        if (t < 2.f * dt)
        {
            const float v = 2.f - t / dt;
            const float v2 = v * v;
            return -v2 * v2 * (1.f / 12.f);
        }
        if (t > 1.f - dt)
        {
            const float w = (1.f - t) / dt;
            const float w2 = w * w;
            const float Iw = 0.5f + (0.75f * w2 * w2 - 2.f * w2 * w + 4.f * w) * (1.f / 6.f);
            return 2.f * (1.f - Iw);
        }
        if (t > 1.f - 2.f * dt)
        {
            const float v = 2.f + (t - 1.f) / dt;
            const float v2 = v * v;
            return v2 * v2 * (1.f / 12.f);
        }
        return 0.f;
    }
    static float saw(float t, float dt) { return (2.f * t - 1.f) - polyblep(t, dt); }
    static float pulse(float t, float dt, float pw)
    {
        float x = (t < pw ? 1.f : -1.f) - (2.f * pw - 1.f);
        x += polyblep(t, dt);
        float s = t - pw;
        if (s < 0)
            s += 1.f;
        x -= polyblep(s, dt);
        return x;
    }
    float random()
    {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return float(double(rng) / 2147483648.0 - 1);
    }
    float oscillator(float hz, double rate)
    {
        const int kind = clampi(int(std::lround(target.value[Osc])), 0, 5);
        const float dt0 = std::clamp(hz / float(rate), 1.e-6f, .49f);
        auto advance = [&](float &ph, float dt)
        {
            ph += dt;
            if (ph >= 1.f)
                ph -= std::floor(ph);
            if (ph < 0)
                ph = 0;
        };
        float out = 0;
        switch (kind)
        {
        case 0: // EDGE saw
            advance(phase[0], dt0);
            out = saw(phase[0], dt0);
            break;
        case 1: // SLAB square
            advance(phase[0], dt0);
            out = pulse(phase[0], dt0, .5f);
            break;
        case 2: // DUTY pulse
            advance(phase[0], dt0);
            out = pulse(phase[0], dt0, std::clamp(current[Pwm], .05f, .95f));
            break;
        case 3: // HORDE detuned saws
        {
            const float spread[5] = {-1.f, -.47f, 0.f, .53f, 1.09f};
            const float cents = current[Detune] * 28.f;
            out = 0;
            for (int i = 0; i < 5; ++i)
            {
                const float dti = std::clamp(dt0 * std::exp2(spread[i] * cents / 1200.f), 1.e-6f, .49f);
                advance(phase[i], dti);
                out += saw(phase[i], dti);
            }
            out *= .22f;
            break;
        }
        case 4: // FOLD sine-fold
            advance(phase[0], dt0);
            {
                const float s = std::sin(phase[0] * float(2 * pi));
                const float g = 1.f + current[Fold] * 8.f;
                out = current[Fold] <= 1e-4f ? s : std::sin(s * g);
            }
            break;
        default: // SNARL noise-ring
            advance(phase[0], dt0);
            out = saw(phase[0], dt0) * (random() * .85f);
            // mild lowpass matched to 8x oversampled rate
            snarlLp += .102f * (out - snarlLp);
            out = snarlLp;
            break;
        }
        return clean(out);
    }
    float ladder(float in, float cutoff, float res, double rate)
    {
        const float ny = float(rate * .42);
        cutoff = std::clamp(cutoff, 20.f, ny);
        const float wc = std::tan(float(pi) * cutoff / float(rate));
        const float g = wc / (1.f + wc);
        const float k = std::clamp(res, 0.f, 1.f) * 3.9f * (1.f - .25f * g);
        float x = std::tanh(in - k * lp[3]);
        for (int i = 0; i < 4; ++i)
        {
            const float y = lp[i] + g * (x - lp[i]);
            lp[i] = clean(y);
            x = y;
        }
        return clean(x);
    }
    float readDelay(float samples)
    {
        samples = std::clamp(samples, 1.f, float(delayCap - 4));
        float read = float(delayWrite) - samples;
        while (read < 0)
            read += float(delayCap);
        const int i0 = int(read) % delayCap;
        const int i1 = (i0 + 1) % delayCap;
        const float f = read - std::floor(read);
        return delayL[(size_t)i0] * (1 - f) + delayL[(size_t)i1] * f;
    }
    void applyMidi(bool on, int note, float vel)
    {
        const int mode = clampi(int(std::lround(target.value[MidiMode])), 0, 2);
        if (mode == 0)
            return;
        note = clampNote(note);
        if (note < 0)
            return;
        if (mode == 2) // Transpose: held key relative to C3
        {
            if (on)
            {
                if (midiHeld < (int)held.size())
                    held[(size_t)midiHeld++] = note;
                transpose = held[0] - 60;
            }
            else
            {
                for (int i = 0; i < midiHeld; ++i)
                    if (held[(size_t)i] == note)
                    {
                        for (int j = i; j < midiHeld - 1; ++j)
                            held[(size_t)j] = held[(size_t)j + 1];
                        --midiHeld;
                        --i;
                    }
                transpose = midiHeld > 0 ? held[0] - 60 : 0;
            }
            return;
        }
        // Live: a note while another is held is a legato slide, like a 303 tie.
        if (on)
        {
            const bool legato = midiHeld > 0 && gate;
            liveNote = note;
            startVoice(float(note), 0, vel > .85f, legato);
            if (midiHeld < (int)held.size())
                held[(size_t)midiHeld++] = note;
        }
        else
        {
            for (int i = 0; i < midiHeld; ++i)
                if (held[(size_t)i] == note)
                {
                    for (int j = i; j < midiHeld - 1; ++j)
                        held[(size_t)j] = held[(size_t)j + 1];
                    --midiHeld;
                    --i;
                }
            if (midiHeld > 0)
            {
                liveNote = held[midiHeld - 1];
                startVoice(float(liveNote), 0, false, false);
            }
            else
            {
                liveNote = -1;
                pendingOff = note;
                // If the sequencer is running, do not choke a seq note mid-step.
                if (!(target.value[Seq] >= .5f && hostPlaying))
                    gate = false;
            }
        }
    }
    void startVoice(float midi, float micro, bool accented, bool slide)
    {
        voiceMidi = midi;
        voiceMicro = micro;
        voiceAccent = accented;
        sliding = slide;
        gate = true;
        const float peak = accented ? (1.f + current[Accent] * .75f) : 1.f;
        if (!slide)
        {
            env = peak;
            ampTarget = peak;
            amp = std::max(amp, peak * .35f);
            currentMidi = midi + current[Tune] + micro * .01f;
        }
        else
            ampTarget = peak;
    }
    void triggerCrossings(double from, double to, double loopBeats, double stepBeats, int length, double human)
    {
        // Trigger any step whose (possibly nudged) time sits in (from, to], where wrap has been
        // flattened by the caller (to may be > loopBeats).
        for (int n = 0; n < length; ++n)
        {
            const auto &st = pattern.steps[(size_t)n];
            const double nudge = std::clamp((double)st.rubato, -.45, .45) * human * stepBeats;
            double t = n * stepBeats + nudge;
            double t2 = t + loopBeats;
            auto hit = [&](double trig)
            {
                if (trig > from && trig <= to)
                    fireStep(n);
            };
            hit(t);
            hit(t2);
        }
    }
    void fireStep(int n)
    {
        if (liveNote >= 0)
            return; // live MIDI has priority
        lastSeqStep = n;
        const auto &st = pattern.steps[(size_t)n];
        const bool prevSlide = n > 0 ? pattern.steps[(size_t)n - 1].slide
                                     : pattern.steps[(size_t)(pattern.length - 1)].slide;
        // Slide is on the source step: the previous step's slide glides into this one.
        if (st.note < 0)
        {
            if (!prevSlide)
                gate = false;
            return;
        }
        const float midi = float(clampNote(st.note + transpose));
        startVoice(midi, st.micro, st.accent, prevSlide && gate);
        playStep = n;
    }

    double sr = 48000, smooth = .001, tempo = 120, hostPpq = 0, lastPpq = 0, playPpq = 0;
    bool hostPlaying = false, lastPpqValid = false, sliding = false, voiceAccent = false, smPrimed = false;
    Settings target;
    std::array<float, Count> current{};
    Pattern pattern;
    std::array<float, 5> phase{};
    std::array<float, 4> lp{};
    // 8th-order elliptic anti-aliasing guard LPF at 2x rate (flat +-0.05 dB to 19.9 kHz, -65 dB at 24 kHz)
    float aaGuard2x(float in) noexcept
    {
        static constexpr double sos[4][5] = {
            {0.0122446629, 0.0215046918, 0.0122446629, -0.8784000668, 0.2481424784},
            {1.0, 0.7430929679, 1.0, -0.6995727099, 0.4961106939},
            {1.0, 0.1528600848, 1.0, -0.5297373383, 0.7519814796},
            {1.0, -0.0605944807, 1.0, -0.4557319160, 0.9275786286},
        };
        double x = (double)in;
        for (int s = 0; s < 4; ++s)
        {
            const double y = sos[s][0] * x + aaZ1[s];
            aaZ1[s] = sos[s][1] * x - sos[s][3] * y + aaZ2[s];
            aaZ2[s] = sos[s][2] * x - sos[s][4] * y;
            x = y;
        }
        return clean(float(x));
    }
    cmx::Oversampler osDown4, osDown2;
    double aaZ1[4]{}, aaZ2[4]{};
    float env = 0, amp = 0, ampTarget = 0, prevDrive = 0, snarlLp = 0, delayLp = 0, delaySamples = 1000,
          limiter = 1, limAtkC = 0.2f, limRelC = 0.001f, rampStep = 0.002f, smTpOn = 1.f, smBypass = 0.f;
    std::vector<float> delayL, delayR, limL, limR, limA;
    int delayCap = 1, delayWrite = 0, limLa = 48, limW = 0, tpHw = 0, limHold = 0, limHoldLen = 960;
    int playStep = -1, lastSeqStep = -1, liveNote = -1, midiHeld = 0;
    std::array<int, 16> held{};
    std::array<std::array<float, kSincTaps>, 3> sincPh{};
    float tpHist[2][kSincTaps]{};
    double dcR = 0.998, dcX1[2]{}, dcY1[2]{}, dcX2[2]{}, dcY2[2]{};
    double bmB0 = 1, bmB1 = 0, bmB2 = 0, bmA1 = 0, bmA2 = 0, bmZ1[2]{}, bmZ2[2]{};
    uint32_t rng = 0xC0FFEE11;
    std::vector<MidiEv> midiQ;
};
} // namespace fallout
