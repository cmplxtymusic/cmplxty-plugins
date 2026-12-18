// Neon FX v1.1.0: monochrome obsidian/silver control layout + hero performance & telemetry display:
// 16-step gate grid, STUTTER / TAPE STOP hold pads, live dual-trace scope + tape/LFO readout, stereo IN/OUT/GR meters.
#include "PluginEditor.h"
#include <cmath>

namespace cwui
{
const PanelSpec& panelSpec()
{
    static const PanelSpec s {
        "CMPLXTY NEON FX", "STUTTER / GATE / TAPE STOP / FILTER / 16x DRIVE",
        { 16, 56, 1068, 170 },
        {
            { "DRIVE", "drOn", { 16, 234, 530, 118 }, { { 'k', "drDrive", "DRIVE" }, { 'k', "drTone", "TONE" }, { 'c', "drMode", "MODE" } }, 130 },
            { "FILTER", "flOn", { 554, 234, 530, 118 }, { { 'k', "flCut", "CUTOFF" }, { 'k', "flReso", "RESO" }, { 'k', "flVowel", "VOWEL" }, { 'k', "flLfoDepth", "LFO DEPTH" }, { 'c', "flMode", "MODE" }, { 'c', "flLfoRate", "LFO RATE" } }, 130 },
            { "TRANCE GATE", "gtOn", { 16, 358, 530, 118 }, { { 'k', "gtDepth", "DEPTH" }, { 'k', "gtSmooth", "SMOOTH" }, { 'c', "gtRate", "RATE" }, { 'c', "gtPattern", "PATTERN" } }, 130 },
            { "STUTTER", "stOn", { 554, 358, 530, 118 }, { { 'k', "stGate", "GATE" }, { 'k', "stDecay", "DECAY" }, { 'c', "stLen", "LENGTH" } }, 130 },
            { "TAPE STOP", "tsOn", { 16, 482, 530, 118 }, { { 'k', "tsStop", "STOP" }, { 'k', "tsStart", "START" } }, 130 },
            { "MACROS", nullptr, { 554, 482, 530, 118 }, { { 'k', "djFilter", "DJ FILTER" }, { 'k', "intensity", "INTENSITY" }, { 'k', "mix", "MIX" }, { 'k', "output", "OUTPUT" } }, 130 },
        },
        "flCut"
    };
    return s;
}

namespace
{
const juce::Colour cBg (0xff0f0f13), cCard (0xff141419), cLine (0xff2a2a33);
const juce::Colour cPri (0xfff4f4f6), cSec (0xffc8c8cf), cDim (0xff8a8a94), cOff (0xff34343e), cAcc (0xffe8e8ef);

inline float linToNormDb (float lin) noexcept
{
    const float db = lin > 1e-5f ? 20.0f * std::log10 (lin) : -60.0f;
    return juce::jmap (juce::jlimit (-60.0f, 0.0f, db), -60.0f, 0.0f, 0.0f, 1.0f);
}

class PerfDisplay final : public juce::Component, private juce::Timer
{
public:
    PerfDisplay (NeonFXProcessor& p, Panel& pn) : proc (p), panel (pn)
    {
        setWantsKeyboardFocus (false); setMouseClickGrabsKeyboardFocus (false);
        startTimerHz (30);
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (cBg); g.fillRoundedRectangle (getLocalBounds().toFloat(), 6.0f);
        g.setColour (cPri.withAlpha (0.20f)); g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), 6.0f, 1.0f);

        const auto P = proc.currentParams();
        const auto& e = proc.dspEngine();

        auto drawCard = [&] (juce::Rectangle<int> b)
        {
            g.setColour (cCard); g.fillRoundedRectangle (b.toFloat(), 5.0f);
            g.setColour (cLine); g.drawRoundedRectangle (b.toFloat().reduced (0.5f), 5.0f, 1.0f);
        };

        // ---- 1. Trance Gate 16-step grid
        {
            auto card = gateArea();
            drawCard (card);
            auto r = card.reduced (10, 8).toFloat();
            g.setFont (uiFont (10.5f, true)); g.setColour (P.gtOn ? cPri : cDim);
            g.drawText ("GATE  " + juce::String (gateName (P.gtPattern)).toUpperCase(), r.removeFromTop (15), juce::Justification::centredLeft);
            const char* pat = cw::dsp::gatePattern (P.gtPattern);
            const int cur = demo ? 5 : e.stepNow.load (std::memory_order_relaxed);
            const float w = (r.getWidth() - 15 * 3.0f) / 16.0f;
            for (int i = 0; i < 16; ++i)
            {
                auto c = juce::Rectangle<float> (r.getX() + i * (w + 3.0f), r.getY() + 8, w, r.getHeight() - 28);
                const bool on = pat[i] == '1';
                g.setColour (on ? (P.gtOn ? cSec : cOff.brighter (0.25f)) : juce::Colour (0xff1b1b21));
                g.fillRoundedRectangle (c, 2.5f);
                if (P.gtOn && i == cur)
                {
                    g.setColour (on ? cPri : cPri.withAlpha (0.45f));
                    g.drawRoundedRectangle (c.expanded (1.2f), 3.0f, 1.4f);
                    if (on) g.fillRoundedRectangle (c, 2.5f);
                }
            }
            g.setFont (uiFont (10.0f)); g.setColour (cDim);
            g.drawText (juce::String (proc.hostBpm.load(), 1) + " BPM" + (proc.hostPlaying.load() ? "  SYNC" : "  FREE"),
                        r.removeFromBottom (13), juce::Justification::centredLeft);
        }

        // ---- 2. Live Hold Pads (STUTTER / TAPE STOP)
        for (int i = 0; i < 2; ++i)
        {
            auto a = padArea (i).toFloat();
            const bool on = i == 0 ? (demo ? true : P.stOn) : (demo ? false : P.tsOn);
            const bool live = i == 0 ? (e.stutterOn.load() || e.stutterCapturing.load()) : (e.speedNow.load() < 0.999f);
            g.setColour (on ? cAcc : cCard);
            g.fillRoundedRectangle (a, 5.0f);
            g.setColour (on || live ? cPri : cLine.brighter (0.25f));
            g.drawRoundedRectangle (a.reduced (0.5f), 5.0f, on ? 1.8f : 1.0f);
            g.setFont (uiFont (13.5f, true));
            g.setColour (on ? juce::Colour (0xff0a0a0c) : cPri);
            g.drawText (i == 0 ? "STUTTER" : "TAPE STOP", a.withTrimmedBottom (20), juce::Justification::centred);
            g.setFont (uiFont (10.0f, true));
            g.setColour (on ? juce::Colour (0xff2a2a32) : cDim);
            const juce::String sub = i == 0 ? juce::String (lenName (P.stLen)) + "  HOLD" : "HOLD";
            g.drawText (sub, a.withTrimmedTop (a.getHeight() * 0.5f + 6), juce::Justification::centredTop);
        }

        // ---- 3. Dual-Trace Waveform Scope + Tape Speed / LFO Strip
        {
            auto card = scopeArea();
            drawCard (card);
            auto r = card.reduced (10, 8).toFloat();
            auto hdr = r.removeFromTop (15);
            g.setFont (uiFont (10.5f, true)); g.setColour (cPri);
            g.drawText ("SCOPE  DRY / WET", hdr.removeFromLeft (130), juce::Justification::centredLeft);
            g.setFont (uiFont (9.5f)); g.setColour (cDim);
            const float sp = demo ? 1.0f : e.speedNow.load();
            g.drawText ("TAPE " + juce::String (juce::roundToInt (sp * 100)) + "%", hdr, juce::Justification::centredRight);

            auto waveBox = r.removeFromTop (96).reduced (0, 3);
            g.setColour (juce::Colour (0xff0b0b0e)); g.fillRoundedRectangle (waveBox, 3.0f);
            g.setColour (cLine); g.drawRoundedRectangle (waveBox, 3.0f, 1.0f);
            const float midY = waveBox.getCentreY();
            g.setColour (cPri.withAlpha (0.10f));
            g.drawHorizontalLine ((int) midY, waveBox.getX() + 2, waveBox.getRight() - 2);

            float dryBuf[cw::dsp::kScopeSize], wetBuf[cw::dsp::kScopeSize];
            if (demo)
            {
                for (int i = 0; i < cw::dsp::kScopeSize; ++i)
                {
                    const float ph = (float) i / (float) cw::dsp::kScopeSize * 6.2831853f * 3.0f;
                    const float env = 0.55f + 0.35f * std::sin (ph * 0.25f);
                    dryBuf[i] = 0.55f * env * std::sin (ph);
                    wetBuf[i] = 0.78f * std::tanh (2.4f * dryBuf[i] + 0.25f * std::sin (ph * 3.0f));
                }
            }
            else
            {
                proc.copyScope (dryBuf, wetBuf);
            }

            juce::Path pDry, pWet;
            const float x0 = waveBox.getX() + 3.0f, wW = waveBox.getWidth() - 6.0f, amp = waveBox.getHeight() * 0.42f;
            for (int i = 0; i < cw::dsp::kScopeSize; ++i)
            {
                const float px = x0 + wW * (float) i / (float) (cw::dsp::kScopeSize - 1);
                const float yd = midY - juce::jlimit (-1.0f, 1.0f, dryBuf[i]) * amp;
                const float yw = midY - juce::jlimit (-1.0f, 1.0f, wetBuf[i]) * amp;
                if (i == 0) { pDry.startNewSubPath (px, yd); pWet.startNewSubPath (px, yw); }
                else        { pDry.lineTo (px, yd);          pWet.lineTo (px, yw); }
            }
            g.setColour (cDim.withAlpha (0.55f)); g.strokePath (pDry, juce::PathStrokeType (1.1f));
            g.setColour (cPri);                   g.strokePath (pWet, juce::PathStrokeType (1.5f));

            // Compact LFO bipolar bar under scope
            auto lfoRow = r.reduced (0, 2);
            g.setFont (uiFont (9.5f, true)); g.setColour (cDim);
            g.drawText ("LFO", lfoRow.removeFromLeft (28), juce::Justification::centredLeft);
            auto bar = lfoRow.reduced (0, 5);
            g.setColour (juce::Colour (0xff1c1c23)); g.fillRoundedRectangle (bar, 2.0f);
            const float lfoVal = (P.flOn && P.flLfoDepth > 0) ? (demo ? 0.55f : e.lfoOut.load()) * P.flLfoDepth : 0.0f;
            const float cx = bar.getCentreX(), lx = cx + lfoVal * bar.getWidth() * 0.48f;
            g.setColour (P.flOn && P.flLfoDepth > 0 ? cPri : cOff);
            g.fillRoundedRectangle (juce::Rectangle<float> (std::min (cx, lx), bar.getY(), std::abs (lx - cx) + 1.5f, bar.getHeight()), 2.0f);
        }

        // ---- 4. Stereo IN / OUT / GR Vertical Meters
        {
            auto card = meterArea();
            drawCard (card);
            auto r = card.reduced (10, 8).toFloat();
            g.setFont (uiFont (10.5f, true)); g.setColour (cPri);
            g.drawText ("METERS", r.removeFromTop (15), juce::Justification::centredLeft);

            auto m = proc.getMeters();
            if (demo)
            {
                m.inPeakL = 0.58f; m.inPeakR = 0.54f; m.inRmsL = 0.32f; m.inRmsR = 0.30f;
                m.outPeakL = 0.72f; m.outPeakR = 0.70f; m.outRmsL = 0.45f; m.outRmsR = 0.43f;
                m.tpGrDb = 1.8f;
            }

            auto barArea = r.withTrimmedBottom (16).withTrimmedTop (4);
            auto lblArea = r.removeFromBottom (14);

            auto drawPair = [&] (juce::Rectangle<float> slot, float pkL, float rmsL, float pkR, float rmsR, const juce::String& name)
            {
                const float bw = (slot.getWidth() - 4.0f) * 0.5f;
                auto bL = juce::Rectangle<float> (slot.getX(), slot.getY(), bw, slot.getHeight());
                auto bR = juce::Rectangle<float> (slot.getX() + bw + 4.0f, slot.getY(), bw, slot.getHeight());
                for (auto [b, pk, rm] : { std::tuple { bL, pkL, rmsL }, std::tuple { bR, pkR, rmsR } })
                {
                    g.setColour (juce::Colour (0xff1b1b22)); g.fillRoundedRectangle (b, 2.0f);
                    const float hPk = b.getHeight() * linToNormDb (pk);
                    const float hRm = b.getHeight() * linToNormDb (rm);
                    g.setColour (cDim.withAlpha (0.55f)); g.fillRoundedRectangle (b.withTop (b.getBottom() - hPk), 2.0f);
                    g.setColour (cPri);                   g.fillRoundedRectangle (b.withTop (b.getBottom() - hRm), 2.0f);
                }
                g.setFont (uiFont (9.5f, true)); g.setColour (cDim);
                g.drawText (name, juce::Rectangle<float> (slot.getX(), lblArea.getY(), slot.getWidth(), lblArea.getHeight()), juce::Justification::centred);
            };

            const float colW = (barArea.getWidth() - 16.0f) / 3.0f;
            drawPair ({ barArea.getX(), barArea.getY(), colW, barArea.getHeight() }, m.inPeakL, m.inRmsL, m.inPeakR, m.inRmsR, "IN");
            drawPair ({ barArea.getX() + colW + 8.0f, barArea.getY(), colW, barArea.getHeight() }, m.outPeakL, m.outRmsL, m.outPeakR, m.outRmsR, "OUT");

            // GR meter (top-down gain reduction bar)
            auto grSlot = juce::Rectangle<float> (barArea.getX() + 2.0f * (colW + 8.0f), barArea.getY(), colW, barArea.getHeight());
            auto grBar = grSlot.reduced (colW * 0.22f, 0.0f);
            g.setColour (juce::Colour (0xff1b1b22)); g.fillRoundedRectangle (grBar, 2.0f);
            const float grNorm = juce::jlimit (0.0f, 1.0f, m.tpGrDb / 12.0f);
            if (grNorm > 0.005f)
            {
                g.setColour (cSec);
                g.fillRoundedRectangle (grBar.withHeight (grBar.getHeight() * grNorm), 2.0f);
            }
            g.setFont (uiFont (9.5f, true)); g.setColour (cDim);
            g.drawText ("GR", juce::Rectangle<float> (grSlot.getX(), lblArea.getY(), grSlot.getWidth(), lblArea.getHeight()), juce::Justification::centred);
        }
    }

    void mouseDown (const juce::MouseEvent& ev) override
    {
        const int i = padAt (ev.getPosition());
        if (ev.mods.isPopupMenu()) { showMenu (i, ev.getPosition()); return; }
        if (i < 0) return;
        held = i; setBool (i == 0 ? "stOn" : "tsOn", true);
    }
    void mouseUp (const juce::MouseEvent&) override
    {
        if (held >= 0) setBool (held == 0 ? "stOn" : "tsOn", false);
        held = -1; cwui::hostkeys::releaseLater (*this);
    }
    void demoFill() { demo = true; repaint(); }
    bool holdPad (int i, bool down) { if (i < 0 || i > 1) return false; if (down) { held = i; setBool (i == 0 ? "stOn" : "tsOn", true); } else { setBool (i == 0 ? "stOn" : "tsOn", false); held = -1; } return true; }

private:
    static const char* gateName (int i) { static const char* n[] = { "Straight", "Halves", "Offbeat", "Trance 1", "Trance 2", "Syncopate", "Build", "Stair" }; return n[juce::jlimit (0, 7, i)]; }
    static const char* lenName (int i) { static const char* n[] = { "1/2", "1/4", "1/8", "1/16", "1/32", "1/4T", "1/8T", "1/16T" }; return n[juce::jlimit (0, 7, i)]; }
    juce::Rectangle<int> gateArea() const { return { 10, 10, 326, getHeight() - 20 }; }
    juce::Rectangle<int> padArea (int i) const { return { 346 + i * 124, 10, 116, getHeight() - 20 }; }
    juce::Rectangle<int> scopeArea() const { return { 594, 10, 294, getHeight() - 20 }; }
    juce::Rectangle<int> meterArea() const { return { 898, 10, getWidth() - 908, getHeight() - 20 }; }
    int padAt (juce::Point<int> p) const { for (int i = 0; i < 2; ++i) if (padArea (i).contains (p)) return i; return -1; }
    void setBool (const char* id, bool v)
    {
        if (auto* p = proc.apvts.getParameter (id)) { p->beginChangeGesture(); p->setValueNotifyingHost (v ? 1.0f : 0.0f); p->endChangeGesture(); }
        repaint();
    }
    void showMenu (int i, juce::Point<int> pos)
    {
        std::vector<PopupOverlay::Item> v;
        const auto P = proc.currentParams();
        if (i != 1) v.push_back ({ P.stOn ? "Release &stutter" : "Latch &stutter", [this, on = P.stOn] { setBool ("stOn", ! on); } });
        if (i != 0) v.push_back ({ P.tsOn ? "Release &tape stop" : "Latch &tape stop", [this, on = P.tsOn] { setBool ("tsOn", ! on); } });
        v.push_back ({ "Release &all", [this] { setBool ("stOn", false); setBool ("tsOn", false); } });
        panel.popupOverlay().show (pos, std::move (v));
    }
    void timerCallback() override { if (! demo) repaint(); }

    NeonFXProcessor& proc;
    Panel& panel;
    int held = -1;
    bool demo = false;
};
} // namespace

std::unique_ptr<juce::Component> makeDisplay (NeonFXProcessor& p, Panel& pn) { return std::make_unique<PerfDisplay> (p, pn); }
void demoDisplay (juce::Component* c) { if (auto* d = dynamic_cast<PerfDisplay*> (c)) d->demoFill(); }
} // namespace cwui
