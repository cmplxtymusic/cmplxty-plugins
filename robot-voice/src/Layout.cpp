// Robot Voice v1.1.0: control layout + monochrome display (pitch trace, vocoder band meters, stereo IN/OUT/GR meters).
#include "PluginEditor.h"

namespace rvui
{
const PanelSpec& panelSpec()
{
    static const PanelSpec s {
        "CMPLXTY ROBOT VOICE", "PITCH SNAP  /  VOCODER  /  4x OS RING",
        { 16, 58, 928, 304 },
        {
            { "SNAP",    "snapOn", { 16, 372, 226, 172 },  { { 'k', "speed", "RETUNE" }, { 'c', "key", "KEY" }, { 'c', "scale", "SCALE" } }, 110 },
            { "VOCODER", "vocOn",  { 252, 372, 240, 172 }, { { 'k', "vocMix", "BLEND" }, { 'c', "carrier", "CARRIER" }, { 'c', "bands", "BANDS" }, { 'c', "octave", "OCTAVE" } }, 118 },
            { "RING",    "ringOn", { 502, 372, 214, 172 }, { { 'k', "ringHz", "FREQ" }, { 'k', "ringMix", "AMOUNT" } } },
            { "OUTPUT",  nullptr,  { 726, 372, 218, 172 }, { { 'k', "mix", "MIX" }, { 'k', "gain", "OUTPUT" } } },
        },
        "speed"
    };
    return s;
}

namespace
{
const juce::Colour cBg (0xff111111), cCard (0xff151515), cLine (0xff2a2a2a), cGrid (0xff1c1c1c);
const juce::Colour cPri (0xffffffff), cSec (0xffc8c8c8), cDim (0xff8c8c8c), cIn (0xff6e6e6e);
const char* kNames[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
juce::String noteName (float hz)
{
    if (hz <= 0) return "-";
    const int m = (int) std::lround (rv::dsp::hzToMidi (hz));
    return juce::String (kNames[(m % 12 + 12) % 12]) + juce::String (m / 12 - 1);
}

class RobotDisplay final : public juce::Component, private juce::Timer
{
public:
    explicit RobotDisplay (RobotVoiceProcessor& p) : proc (p) { setInterceptsMouseClicks (false, false); startTimerHz (30); }

    void paint (juce::Graphics& g) override
    {
        g.setColour (cBg); g.fillRoundedRectangle (getLocalBounds().toFloat(), 6.0f);
        g.setColour (cPri.withAlpha (0.22f)); g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), 6.0f, 1.0f);

        auto r = getLocalBounds().reduced (12, 10);
        auto ioBox = r.removeFromRight (132); r.removeFromRight (10);
        auto bandBox = r.removeFromRight (236); r.removeFromRight (12);
        auto readout = r.removeFromTop (34); r.removeFromTop (6);

        // Pitch readout
        g.setFont (uiFont (26.0f, true)); g.setColour (cPri);
        float in = 0, out = 0;
        for (int i = kHist - 1; i >= kHist - 12 && in <= 0; --i) { in = histIn[(size_t) i]; out = histOut[(size_t) i]; }
        g.drawText (proc.heldNote() >= 0 ? noteName (rv::dsp::midiToHz ((float) proc.heldNote())) : (out > 0 ? noteName (out) : juce::String ("--")), readout.removeFromLeft (78), juce::Justification::centredLeft);
        g.setFont (uiFont (11.0f, true)); g.setColour (cDim);
        juce::String sub = in > 0 ? "IN " + juce::String (in, 1) + " Hz   OUT " + juce::String (out, 1) + " Hz" : "NO PITCH";
        if (proc.heldNote() >= 0) sub << "   MIDI CARRIER";
        g.drawText (sub, readout, juce::Justification::centredLeft);

        // Pitch lane: MIDI 36..84
        g.setColour (cCard); g.fillRoundedRectangle (r.toFloat(), 4.0f);
        g.setColour (cLine); g.drawRoundedRectangle (r.toFloat().reduced (0.5f), 4.0f, 1.0f);
        auto yOf = [&] (float m) { return (float) r.getBottom() - (m - 36.0f) / 48.0f * (float) r.getHeight(); };
        for (int m = 36; m <= 84; ++m)
        {
            g.setColour (m % 12 == 0 ? cLine : cGrid);
            if (m % 12 == 0 || m % 12 == 5) g.drawHorizontalLine ((int) yOf ((float) m), (float) r.getX() + 1, (float) r.getRight() - 1);
            if (m % 12 == 0) { g.setColour (cDim.withAlpha (0.75f)); g.setFont (uiFont (9.5f)); g.drawText ("C" + juce::String (m / 12 - 1), r.getX() + 4, (int) yOf ((float) m) - 12, 30, 11, juce::Justification::left); }
        }
        auto trace = [&] (const std::vector<float>& h, juce::Colour c, float w)
        {
            juce::Path p; bool pen = false;
            for (size_t i = 0; i < h.size(); ++i)
            {
                const float x = (float) r.getX() + (float) i / (float) (kHist - 1) * (float) r.getWidth();
                if (h[i] <= 0) { pen = false; continue; }
                const float y = juce::jlimit ((float) r.getY() + 1.0f, (float) r.getBottom() - 1.0f, yOf (rv::dsp::hzToMidi (h[i])));
                if (! pen) p.startNewSubPath (x, y); else p.lineTo (x, y);
                pen = true;
            }
            g.setColour (c); g.strokePath (p, juce::PathStrokeType (w));
        };
        trace (histIn, cIn, 1.5f); trace (histOut, cPri, 2.0f);

        // Vocoder band meters
        g.setColour (cCard); g.fillRoundedRectangle (bandBox.toFloat(), 4.0f);
        g.setColour (cLine); g.drawRoundedRectangle (bandBox.toFloat().reduced (0.5f), 4.0f, 1.0f);
        g.setFont (uiFont (9.5f, true)); g.setColour (cDim);
        g.drawText ("VOCODER BANDS", bandBox.getX() + 8, bandBox.getY() + 4, bandBox.getWidth() - 16, 14, juce::Justification::centredLeft);
        auto mb = bandBox.reduced (8).withTrimmedTop (16);
        const int nb = proc.numBands();
        const float bw = (float) mb.getWidth() / (float) nb;
        for (int b = 0; b < nb; ++b)
        {
            const float db = juce::Decibels::gainToDecibels (lev[(size_t) b] * 8.0f, -60.0f);
            const float h = juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f) * (float) mb.getHeight();
            const float x = (float) mb.getX() + (float) b * bw;
            g.setColour (cGrid); g.fillRect (x + 1, (float) mb.getY(), bw - 2, (float) mb.getHeight());
            g.setColour (cSec.withAlpha (0.85f)); g.fillRect (x + 1, (float) mb.getBottom() - h, bw - 2, h);
            g.setColour (cPri); g.fillRect (x + 1, (float) mb.getBottom() - h, bw - 2, juce::jmin (2.0f, h));
        }

        // Stereo IN / OUT / GR meters
        g.setColour (cCard); g.fillRoundedRectangle (ioBox.toFloat(), 4.0f);
        g.setColour (cLine); g.drawRoundedRectangle (ioBox.toFloat().reduced (0.5f), 4.0f, 1.0f);
        g.setFont (uiFont (9.5f, true)); g.setColour (cDim);
        g.drawText ("METERS", ioBox.getX() + 8, ioBox.getY() + 4, ioBox.getWidth() - 16, 14, juce::Justification::centredLeft);

        auto mArea = ioBox.reduced (10, 8).withTrimmedTop (16);
        auto lblArea = mArea.removeFromBottom (14);
        const int barH = mArea.getHeight();
        const int barY = mArea.getY();
        auto normDb = [] (float v) { return juce::jlimit (0.0f, 1.0f, (juce::Decibels::gainToDecibels (v, -60.0f) + 60.0f) / 60.0f); };

        auto drawBar = [&] (int x, int w, float pk, float rms)
        {
            g.setColour (cGrid); g.fillRoundedRectangle ((float) x, (float) barY, (float) w, (float) barH, 2.0f);
            const float hPk = normDb (pk) * (float) barH;
            const float hRms = normDb (rms) * (float) barH;
            g.setColour (cSec.withAlpha (0.55f));
            g.fillRoundedRectangle ((float) x, (float) (barY + barH) - hPk, (float) w, hPk, 2.0f);
            g.setColour (cPri);
            g.fillRoundedRectangle ((float) x, (float) (barY + barH) - hRms, (float) w, hRms, 2.0f);
        };

        const int bwM = 14, gap = 3, grpGap = 11;
        const int x0 = mArea.getX() + 2;
        drawBar (x0, bwM, mInPkL, mInRmsL);
        drawBar (x0 + bwM + gap, bwM, mInPkR, mInRmsR);
        const int xOut = x0 + 2 * bwM + gap + grpGap;
        drawBar (xOut, bwM, mOutPkL, mOutRmsL);
        drawBar (xOut + bwM + gap, bwM, mOutPkR, mOutRmsR);
        // GR bar (top-down, 0..18 dB)
        const int xGr = xOut + 2 * bwM + gap + grpGap;
        const int grW = 18;
        g.setColour (cGrid); g.fillRoundedRectangle ((float) xGr, (float) barY, (float) grW, (float) barH, 2.0f);
        const float hGr = juce::jlimit (0.0f, 1.0f, mGrDb / 18.0f) * (float) barH;
        g.setColour (cSec); g.fillRoundedRectangle ((float) xGr, (float) barY, (float) grW, hGr, 2.0f);

        g.setFont (uiFont (9.0f, true)); g.setColour (cDim);
        g.drawText ("IN",  x0,   lblArea.getY(), 2 * bwM + gap, lblArea.getHeight(), juce::Justification::centred);
        g.drawText ("OUT", xOut, lblArea.getY(), 2 * bwM + gap, lblArea.getHeight(), juce::Justification::centred);
        g.drawText ("GR",  xGr,  lblArea.getY(), grW,           lblArea.getHeight(), juce::Justification::centred);
    }

    void demoFill()   // screenshot: a plausible sung phrase + active stereo meters
    {
        for (int i = 0; i < kHist; ++i)
        {
            const float t = (float) i / kHist; const bool v = std::fmod (t * 5.0f, 1.0f) < 0.82f || i > kHist - 4;
            const float m = 57.0f + 5.0f * std::sin (t * 6.0f) + 0.35f * std::sin (t * 90.0f);
            histIn[(size_t) i] = v ? rv::dsp::midiToHz (m) : 0.0f;
            histOut[(size_t) i] = v ? rv::dsp::midiToHz (rv::dsp::snapMidi (m, 0, 1)) : 0.0f;
        }
        for (int b = 0; b < rv::dsp::kMaxBands; ++b) lev[(size_t) b] = 0.08f * std::exp (-0.12f * b) * (1.0f + 0.5f * std::sin (b * 1.7f));
        mInPkL = 0.62f; mInPkR = 0.58f; mInRmsL = 0.36f; mInRmsR = 0.34f;
        mOutPkL = 0.78f; mOutPkR = 0.76f; mOutRmsL = 0.48f; mOutRmsR = 0.46f;
        mGrDb = 2.4f;
        demo = true; repaint();
    }

private:
    void timerCallback() override
    {
        if (demo) return;
        std::rotate (histIn.begin(), histIn.begin() + 1, histIn.end()); histIn.back() = proc.detectedHz();
        std::rotate (histOut.begin(), histOut.begin() + 1, histOut.end()); histOut.back() = proc.targetHz();
        for (int b = 0; b < rv::dsp::kMaxBands; ++b) lev[(size_t) b] = std::max (proc.bandLevel (b), lev[(size_t) b] * 0.85f);
        const auto m = proc.consumeMeters();
        auto decay = [] (float cur, float nxt, float d) { return std::max (nxt, cur * d); };
        mInPkL  = decay (mInPkL,  m.inPeakL,  0.84f); mInPkR  = decay (mInPkR,  m.inPeakR,  0.84f);
        mInRmsL = decay (mInRmsL, m.inRmsL,   0.80f); mInRmsR = decay (mInRmsR, m.inRmsR,   0.80f);
        mOutPkL = decay (mOutPkL, m.outPeakL, 0.84f); mOutPkR = decay (mOutPkR, m.outPeakR, 0.84f);
        mOutRmsL = decay (mOutRmsL, m.outRmsL, 0.80f); mOutRmsR = decay (mOutRmsR, m.outRmsR, 0.80f);
        mGrDb = decay (mGrDb, m.tpGrDb, 0.82f);
        repaint();
    }
    static constexpr int kHist = 150;
    RobotVoiceProcessor& proc;
    std::vector<float> histIn = std::vector<float> (kHist, 0.0f), histOut = std::vector<float> (kHist, 0.0f);
    std::array<float, rv::dsp::kMaxBands> lev {};
    float mInPkL = 0, mInPkR = 0, mInRmsL = 0, mInRmsR = 0;
    float mOutPkL = 0, mOutPkR = 0, mOutRmsL = 0, mOutRmsR = 0, mGrDb = 0;
    bool demo = false;
};
} // namespace

std::unique_ptr<juce::Component> makeDisplay (RobotVoiceProcessor& p, Panel&) { return std::make_unique<RobotDisplay> (p); }
void demoDisplay (juce::Component* c) { if (auto* d = dynamic_cast<RobotDisplay*> (c)) d->demoFill(); }
} // namespace rvui
