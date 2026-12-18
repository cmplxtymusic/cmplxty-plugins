// Vocal Aligner v1.2.0: multi-lane VocAlign-style workstation UI
// (transport/playhead, pinned Guide lane, scrollable Dub lanes up to 16, inline renaming,
//  interactive sync/warp micro-adjustment pins, and per-lane aligned WAV drag-out).
#include "PluginEditor.h"

namespace vaui
{
const PanelSpec& panelSpec()
{
    static const PanelSpec s {
        "CMPLXTY VOCAL ALIGNER", "MULTI-LANE TIMING + PITCH  /  OFFLINE",
        { 16, 54, 1048, 434 },
        {
            { "ALIGN",  nullptr,   { 16,  496, 424, 152 }, { { 'k', "tight", "TIGHTNESS" }, { 'k', "maxShift", "MAX SHIFT" }, { 't', "autoAlign", "AUTO ALIGN" } }, 136 },
            { "PITCH",  "pitchOn", { 450, 496, 210, 152 }, { { 'k', "pitchAmt", "AMOUNT" } } },
            { "OUTPUT", nullptr,   { 670, 496, 394, 152 }, { { 'k', "gain", "OUTPUT" }, { 'c', "monitor", "MONITOR" }, { 't', "tpLimit", "TP LIMIT" } }, 164 },
        },
        "tight"
    };
    return s;
}

namespace
{
const juce::Colour cBg (0xff101010), cLane (0xff161616), cLaneSel (0xff1b1b1b), cLine (0xff2d2d2d),
                   cPri (0xffffffff), cSec (0xffb8b8b8), cDim (0xff8a8a8a), cPinBg (0xff0b0b0b);

constexpr int kHeaderW = 248;
constexpr int kWaveGap = 6;
constexpr int kDubRowH = 82;
constexpr int kDubGap  = 4;

void styleMiniBtn (juce::TextButton& b)
{
    b.setWantsKeyboardFocus (false);
    b.setMouseClickGrabsKeyboardFocus (false);
}

void drawWaveformPeaks (juce::Graphics& g, juce::Rectangle<int> wave, const std::vector<std::pair<float, float>>& pk, juce::Colour col)
{
    if (pk.empty() || wave.getWidth() < 4) return;
    g.setColour (col);
    const float cy = (float) wave.getCentreY();
    const float h  = (float) wave.getHeight() * 0.44f;
    const int n = std::min (wave.getWidth(), (int) pk.size());
    for (int i = 0; i < n; ++i)
    {
        const float lo = pk[(size_t) i].first, hi = pk[(size_t) i].second;
        if (hi <= lo + 1.0e-5f) continue;
        const float y0 = cy - hi * h, y1 = cy - lo * h;
        g.drawVerticalLine (wave.getX() + i, y0, std::max (y0 + 1.0f, y1));
    }
}

void drawPlayhead (juce::Graphics& g, juce::Rectangle<int> wave, double playSec, double t0, double t1)
{
    if (t1 <= t0 || playSec < t0 || playSec > t1) return;
    const int px = wave.getX() + juce::roundToInt ((playSec - t0) / (t1 - t0) * wave.getWidth());
    if (px < wave.getX() || px > wave.getRight()) return;
    g.setColour (cPri.withAlpha (0.85f));
    g.drawVerticalLine (px, (float) wave.getY() + 1.0f, (float) wave.getBottom() - 1.0f);
}

juce::String fmtTime (double sec)
{
    if (sec < 0.0) sec = 0.0;
    const int mins = (int) (sec / 60.0);
    const double rem = sec - mins * 60.0;
    return juce::String::formatted ("%02d:%04.1f", mins, rem);
}

// ---------------------------------------------------------------------------------------------------- DubRowComponent
class DubRowComponent final : public juce::Component, public juce::FileDragAndDropTarget
{
public:
    struct Callbacks
    {
        std::function<void (int)> onSelect;
        std::function<void (int)> onLoad;
        std::function<void (int)> onRename;
        std::function<void (int)> onDragWav;
        std::function<void (double)> onScrub;
        std::function<void (int, const juce::File&)> onDropFile;
        std::function<void (const juce::String&)> onNote;
    };

    DubRowComponent (VocalAlignerProcessor& p, int idx, Callbacks cb)
        : proc (p), dubIdx (idx), callbacks (std::move (cb))
    {
        setWantsKeyboardFocus (false);
        setMouseClickGrabsKeyboardFocus (false);

        for (auto* b : { &muteBtn, &soloBtn, &loadBtn, &alignBtn, &clearPinsBtn })
        {
            addAndMakeVisible (*b);
            styleMiniBtn (*b);
        }
        muteBtn.setButtonText ("M");
        soloBtn.setButtonText ("S");
        loadBtn.setButtonText ("LOAD");
        alignBtn.setButtonText ("ALIGN");
        clearPinsBtn.setButtonText ("PINS x");

        muteBtn.onClick = [this] { proc.setLaneMuted (false, dubIdx, ! proc.isLaneMuted (false, dubIdx)); repaint(); };
        soloBtn.onClick = [this] { proc.setLaneSoloed (false, dubIdx, ! proc.isLaneSoloed (false, dubIdx)); repaint(); };
        loadBtn.onClick = [this] { if (callbacks.onLoad) callbacks.onLoad (dubIdx); };
        alignBtn.onClick = [this]
        {
            if (proc.status() == VocalAlignerProcessor::Status::aligning) proc.cancelAlign();
            else proc.startAlignLane (dubIdx);
            repaint();
        };
        clearPinsBtn.onClick = [this] { proc.clearSyncPoints (dubIdx, true); repaint(); };
    }

    void setLaneIndex (int idx) { dubIdx = idx; }
    void setTimeRange (double a, double b) { t0 = a; t1 = b; }

    void refreshCache()
    {
        const auto wave = waveRect();
        const int w = std::max (0, wave.getWidth());
        if (w > 4 && t1 > t0)
        {
            rawPeaks.resize ((size_t) w);
            alPeaks.resize ((size_t) w);
            proc.overviewDub (dubIdx, false, t0, t1, rawPeaks);
            proc.overviewDub (dubIdx, true,  t0, t1, alPeaks);
        }
        else
        {
            rawPeaks.clear();
            alPeaks.clear();
        }
        pins = proc.getSyncPoints (dubIdx);

        const bool hasRaw = proc.dubLaneHasRaw (dubIdx);
        const bool busy   = proc.status() == VocalAlignerProcessor::Status::aligning;
        const bool muted  = proc.isLaneMuted (false, dubIdx);
        const bool soloed = proc.isLaneSoloed (false, dubIdx);

        muteBtn.setToggleState (muted, juce::dontSendNotification);
        soloBtn.setToggleState (soloed, juce::dontSendNotification);
        muteBtn.setColour (juce::TextButton::buttonOnColourId, cPri);
        muteBtn.setColour (juce::TextButton::textColourOnId, cBg);
        soloBtn.setColour (juce::TextButton::buttonOnColourId, cPri);
        soloBtn.setColour (juce::TextButton::textColourOnId, cBg);

        alignBtn.setEnabled (proc.hasGuide() && hasRaw && ! proc.isCapturing());
        alignBtn.setButtonText (proc.dubLaneIsAligning (dubIdx) ? "STOP" : "ALIGN");
        loadBtn.setEnabled (! proc.isCapturing() && ! busy);
        clearPinsBtn.setEnabled (! pins.empty() && ! busy);
        clearPinsBtn.setAlpha (pins.empty() ? 0.35f : 1.0f);
        repaint();
    }

    juce::Rectangle<int> headerRect() const { return { 0, 0, kHeaderW, getHeight() }; }
    juce::Rectangle<int> waveRect()   const { return { kHeaderW + kWaveGap, 0, std::max (0, getWidth() - kHeaderW - kWaveGap), getHeight() }; }
    juce::Rectangle<int> nameRect()   const { return { 54, 5, kHeaderW - 108, 20 }; }
    juce::Rectangle<int> dragChipRect() const { return { kHeaderW - 86, 54, 80, 21 }; }

    void resized() override
    {
        muteBtn.setBounds (kHeaderW - 50, 6, 21, 18);
        soloBtn.setBounds (kHeaderW - 26, 6, 21, 18);
        loadBtn.setBounds (6, 54, 44, 21);
        alignBtn.setBounds (54, 54, 48, 21);
        clearPinsBtn.setBounds (106, 54, 50, 21);
        refreshCache();
    }

    void paint (juce::Graphics& g) override
    {
        const bool isActive = (proc.activeDub() == dubIdx);
        const bool hasRaw   = proc.dubLaneHasRaw (dubIdx);
        const bool hasAl    = proc.dubLaneHasAligned (dubIdx);
        const bool muted    = proc.isLaneMuted (false, dubIdx);

        const auto hdr  = headerRect();
        const auto wave = waveRect();

        // Header card
        g.setColour (isActive ? cLaneSel : cLane);
        g.fillRoundedRectangle (hdr.toFloat(), 4.0f);
        g.setColour (dragHover ? cPri : (isActive ? cPri.withAlpha (0.45f) : cLine));
        g.drawRoundedRectangle (hdr.toFloat().reduced (0.5f), 4.0f, 1.0f);
        if (isActive)
        {
            g.setColour (cPri);
            g.fillRect (hdr.getX() + 1, hdr.getY() + 6, 2, hdr.getHeight() - 12);
        }

        // Role badge ("DUB 1", "DUB 2", ...)
        const juce::Rectangle<float> pill (7.0f, 6.0f, 43.0f, 18.0f);
        g.setColour (cBg);
        g.fillRoundedRectangle (pill, 3.0f);
        g.setColour (cSec.withAlpha (isActive ? 0.85f : 0.45f));
        g.drawRoundedRectangle (pill.reduced (0.5f), 3.0f, 1.0f);
        g.setFont (uiFont (9.0f, true));
        g.setColour (isActive ? cPri : cSec);
        g.drawText ("DUB " + juce::String (dubIdx + 1), pill.toNearestInt(), juce::Justification::centred);

        // Editable custom lane name
        g.setFont (uiFont (12.0f, true));
        g.setColour (muted ? cDim : cPri);
        g.drawFittedText (proc.laneName (false, dubIdx), nameRect(), juce::Justification::centredLeft, 1);

        // Status line
        juce::String st;
        if (proc.dubLaneIsAligning (dubIdx))
            st = "ALIGNING...";
        else if (hasAl)
        {
            st = "ALIGNED  |  max " + juce::String (juce::roundToInt (proc.dubLaneMaxMoveMs (dubIdx))) + " ms";
            if (! pins.empty()) st += "  |  " + juce::String ((int) pins.size()) + (pins.size() == 1 ? " pin" : " pins");
        }
        else if (hasRaw)
            st = "READY  |  " + juce::String (proc.dubLaneSeconds (dubIdx, false), 1) + " s";
        else
            st = "EMPTY  |  drop WAV or LOAD";

        g.setFont (uiFont (9.5f));
        g.setColour (hasAl ? cSec : cDim);
        g.drawFittedText (st, 7, 30, kHeaderW - 14, 16, juce::Justification::centredLeft, 1);

        // DRAG WAV chip
        const auto chip = dragChipRect();
        g.setColour (hasAl ? cPri.withAlpha (0.10f) : cBg.withAlpha (0.5f));
        g.fillRoundedRectangle (chip.toFloat(), 3.0f);
        g.setColour (hasAl ? cPri.withAlpha (0.85f) : cLine);
        g.drawRoundedRectangle (chip.toFloat().reduced (0.5f), 3.0f, 1.0f);
        g.setFont (uiFont (9.5f, true));
        g.setColour (hasAl ? cPri : cDim.withAlpha (0.5f));
        g.drawText ("DRAG WAV", chip, juce::Justification::centred);

        // Waveform card
        g.setColour (cLane);
        g.fillRoundedRectangle (wave.toFloat(), 4.0f);
        g.setColour (dragHover ? cPri : (isActive ? cPri.withAlpha (0.35f) : cLine));
        g.drawRoundedRectangle (wave.toFloat().reduced (0.5f), 4.0f, 1.0f);

        g.setColour (cLine.withAlpha (0.55f));
        g.drawHorizontalLine (wave.getCentreY(), (float) wave.getX() + 2.0f, (float) wave.getRight() - 2.0f);

        if (hasAl)
        {
            // Subtle ghost of original unaligned dub behind crisp white aligned waveform
            drawWaveformPeaks (g, wave.reduced (2, 4), rawPeaks, cDim.withAlpha (0.28f));
            drawWaveformPeaks (g, wave.reduced (2, 4), alPeaks,  muted ? cDim.withAlpha (0.45f) : cPri.withAlpha (0.92f));
        }
        else if (hasRaw)
        {
            drawWaveformPeaks (g, wave.reduced (2, 4), rawPeaks, muted ? cDim.withAlpha (0.4f) : cSec.withAlpha (0.80f));
        }
        else
        {
            g.setFont (uiFont (10.5f));
            g.setColour (cDim.withAlpha (0.55f));
            g.drawText ("Drop WAV here to load " + proc.laneName (false, dubIdx), wave, juce::Justification::centred);
        }

        // Sync / Warp anchor pins
        if (hasAl && t1 > t0 && ! pins.empty())
        {
            const double originSec = proc.dubLaneOriginSec (dubIdx);
            for (int i = 0; i < (int) pins.size(); ++i)
            {
                const double tgtSec = (draggingPin == i) ? dragPreviewTargetSec : pins[(size_t) i].targetTimeSec;
                const double songSec = originSec + tgtSec;
                const int px = wave.getX() + juce::roundToInt ((songSec - t0) / (t1 - t0) * wave.getWidth());
                if (px < wave.getX() + 2 || px > wave.getRight() - 2) continue;

                const bool hot = (draggingPin == i || hoveredPin == i);
                g.setColour (hot ? cPri : cPri.withAlpha (0.82f));
                g.drawVerticalLine (px, (float) wave.getY() + 10.0f, (float) wave.getBottom() - 2.0f);

                // Diamond handle at top
                juce::Path dia;
                const float cy = (float) wave.getY() + 9.0f;
                const float r  = hot ? 5.0f : 4.0f;
                dia.startNewSubPath ((float) px, cy - r);
                dia.lineTo ((float) px + r, cy);
                dia.lineTo ((float) px, cy + r);
                dia.lineTo ((float) px - r, cy);
                dia.closeSubPath();
                g.setColour (cPri);
                g.fillPath (dia);

                // Millisecond offset badge
                const int deltaMs = juce::roundToInt ((tgtSec - pins[(size_t) i].dubTimeSec) * 1000.0);
                const juce::String badge = (deltaMs > 0 ? "+" : "") + juce::String (deltaMs) + "ms";
                const int bw = 42, bh = 14;
                const int bx = std::min (wave.getRight() - bw - 3, px + 7);
                const juce::Rectangle<int> br (bx, wave.getY() + 3, bw, bh);
                g.setColour (cPinBg.withAlpha (0.90f));
                g.fillRoundedRectangle (br.toFloat(), 3.0f);
                g.setColour (hot ? cPri : cSec.withAlpha (0.65f));
                g.drawRoundedRectangle (br.toFloat().reduced (0.5f), 3.0f, 1.0f);
                g.setFont (uiFont (8.5f, true));
                g.setColour (cPri);
                g.drawText (badge, br, juce::Justification::centred);
            }
        }

        // Synchronized playhead
        drawPlayhead (g, wave, proc.playheadSeconds(), t0, t1);
    }

    int hitTestPin (juce::Point<int> pt) const
    {
        const auto wave = waveRect();
        if (! wave.contains (pt) || t1 <= t0 || pins.empty()) return -1;
        const double originSec = proc.dubLaneOriginSec (dubIdx);
        int best = -1; int bestDist = 9;
        for (int i = 0; i < (int) pins.size(); ++i)
        {
            const double songSec = originSec + pins[(size_t) i].targetTimeSec;
            const int px = wave.getX() + juce::roundToInt ((songSec - t0) / (t1 - t0) * wave.getWidth());
            const int d = std::abs (pt.x - px);
            if (d < bestDist) { bestDist = d; best = i; }
        }
        return best;
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        const int h = hitTestPin (e.getPosition());
        if (h != hoveredPin) { hoveredPin = h; repaint(); }
        if (dragChipRect().contains (e.getPosition()) && proc.dubLaneHasAligned (dubIdx))
            setMouseCursor (juce::MouseCursor::DraggingHandCursor);
        else if (h >= 0)
            setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        else
            setMouseCursor (juce::MouseCursor::NormalCursor);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (callbacks.onSelect) callbacks.onSelect (dubIdx);

        if (e.mods.isPopupMenu())
        {
            const int pin = hitTestPin (e.getPosition());
            if (pin >= 0)
            {
                proc.removeSyncPoint (dubIdx, pin, true);
                refreshCache();
                return;
            }
            showContextMenu();
            return;
        }

        if (dragChipRect().contains (e.getPosition()) && proc.dubLaneHasAligned (dubIdx))
        {
            armDragWav = true;
            return;
        }

        const int pin = hitTestPin (e.getPosition());
        if (pin >= 0 && proc.dubLaneHasAligned (dubIdx))
        {
            draggingPin = pin;
            dragPreviewTargetSec = pins[(size_t) pin].targetTimeSec;
            repaint();
            return;
        }

        const auto wave = waveRect();
        if (wave.contains (e.getPosition()) && t1 > t0 && callbacks.onScrub)
        {
            const double sec = t0 + (t1 - t0) * (double) (e.x - wave.getX()) / (double) std::max (1, wave.getWidth());
            callbacks.onScrub (sec);
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (armDragWav && e.getDistanceFromDragStart() > 4)
        {
            armDragWav = false;
            if (callbacks.onDragWav) callbacks.onDragWav (dubIdx);
            return;
        }
        if (draggingPin >= 0 && draggingPin < (int) pins.size() && t1 > t0)
        {
            const auto wave = waveRect();
            const double songSec = t0 + (t1 - t0) * (double) (e.x - wave.getX()) / (double) std::max (1, wave.getWidth());
            const double originSec = proc.dubLaneOriginSec (dubIdx);
            const double maxSec = std::max (0.01, proc.dubLaneSeconds (dubIdx, false));
            const double lo = draggingPin > 0 ? (pins[(size_t) (draggingPin - 1)].targetTimeSec + 0.02) : 0.0;
            const double hi = draggingPin + 1 < (int) pins.size() ? (pins[(size_t) (draggingPin + 1)].targetTimeSec - 0.02) : maxSec;
            dragPreviewTargetSec = std::clamp (songSec - originSec, lo, std::max (lo, hi));
            repaint();
        }
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        armDragWav = false;
        if (draggingPin >= 0)
        {
            const int pin = draggingPin;
            const double tgt = dragPreviewTargetSec;
            draggingPin = -1;
            proc.moveSyncPoint (dubIdx, pin, tgt, true);
            if (callbacks.onNote)
            {
                const int dms = (pin < (int) pins.size()) ? juce::roundToInt ((tgt - pins[(size_t) pin].dubTimeSec) * 1000.0) : 0;
                callbacks.onNote ("Pin adjusted (" + juce::String (dms > 0 ? "+" : "") + juce::String (dms) + " ms) - re-aligning " + proc.laneName (false, dubIdx));
            }
            refreshCache();
        }
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (nameRect().contains (e.getPosition()))
        {
            if (callbacks.onRename) callbacks.onRename (dubIdx);
            return;
        }
        const auto wave = waveRect();
        if (wave.contains (e.getPosition()) && proc.dubLaneHasAligned (dubIdx) && t1 > t0)
        {
            const double songSec = t0 + (t1 - t0) * (double) (e.x - wave.getX()) / (double) std::max (1, wave.getWidth());
            const double relSec = songSec - proc.dubLaneOriginSec (dubIdx);
            const double dubSec = proc.lookupDubTimeForOutput (dubIdx, relSec);
            if (proc.addSyncPoint (dubIdx, dubSec, relSec, false) >= 0)
            {
                if (callbacks.onNote) callbacks.onNote ("Added sync pin on " + proc.laneName (false, dubIdx) + " - drag left/right to micro-adjust");
                refreshCache();
            }
        }
    }

    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void fileDragEnter (const juce::StringArray&, int, int) override { dragHover = true; repaint(); }
    void fileDragExit  (const juce::StringArray&) override           { dragHover = false; repaint(); }
    void filesDropped  (const juce::StringArray& files, int, int) override
    {
        dragHover = false; repaint();
        if (! files.isEmpty() && callbacks.onDropFile) callbacks.onDropFile (dubIdx, juce::File (files[0]));
    }

private:
    void showContextMenu()
    {
        juce::PopupMenu m;
        m.addItem (1, "Rename Lane");
        m.addItem (2, "Load WAV...");
        m.addItem (3, "Align This Lane", proc.hasGuide() && proc.dubLaneHasRaw (dubIdx));
        m.addSeparator();
        m.addItem (4, "Clear Sync Pins", ! pins.empty());
        m.addItem (5, "Clear Audio", proc.dubLaneHasRaw (dubIdx));
        m.addItem (6, "Remove Lane", proc.numDubLanes() > 1);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                         [safe = juce::Component::SafePointer<DubRowComponent> (this)] (int r)
                         {
                             if (safe == nullptr || r == 0) return;
                             auto& row = *safe;
                             if (r == 1 && row.callbacks.onRename) row.callbacks.onRename (row.dubIdx);
                             else if (r == 2 && row.callbacks.onLoad) row.callbacks.onLoad (row.dubIdx);
                             else if (r == 3) row.proc.startAlignLane (row.dubIdx);
                             else if (r == 4) row.proc.clearSyncPoints (row.dubIdx, true);
                             else if (r == 5) row.proc.clearDubLane (row.dubIdx);
                             else if (r == 6) row.proc.removeDubLane (row.dubIdx);
                         });
    }

    VocalAlignerProcessor& proc;
    int dubIdx = 0;
    Callbacks callbacks;
    double t0 = 0.0, t1 = 1.0;
    std::vector<std::pair<float, float>> rawPeaks, alPeaks;
    std::vector<va::dsp::SyncPoint> pins;
    juce::TextButton muteBtn, soloBtn, loadBtn, alignBtn, clearPinsBtn;
    bool dragHover = false, armDragWav = false;
    int hoveredPin = -1, draggingPin = -1;
    double dragPreviewTargetSec = 0.0;
};

// ---------------------------------------------------------------------------------------------------- TakeDisplay (main workstation)
class TakeDisplay final : public juce::Component, public juce::FileDragAndDropTarget, private juce::Timer
{
public:
    TakeDisplay (VocalAlignerProcessor& p) : proc (p)
    {
        setWantsKeyboardFocus (false);
        setMouseClickGrabsKeyboardFocus (false);

        for (auto* b : { &playBtn, &loopBtn, &captureBtn, &alignAllBtn, &clearBtn, &addLaneBtn, &removeLaneBtn, &exportBtn,
                         &guideLoadBtn, &guideMuteBtn, &guideSoloBtn, &guideClearBtn })
        {
            addAndMakeVisible (*b);
            styleMiniBtn (*b);
        }

        playBtn.onClick       = [this] { proc.setInternalPlaying (! proc.isInternalPlaying()); refresh(); };
        loopBtn.onClick       = [this] { proc.setInternalLoop (! proc.isInternalLoop()); refresh(); };
        captureBtn.onClick    = [this] { if (proc.isCapturing()) proc.stopCapture(); else proc.startCapture(); refresh(); };
        alignAllBtn.onClick   = [this] { if (proc.status() == VocalAlignerProcessor::Status::aligning) proc.cancelAlign(); else proc.startAlignAll(); refresh(); };
        clearBtn.onClick      = [this] { proc.clearTakes(); refresh(); };
        addLaneBtn.onClick    = [this] { proc.addDubLane(); rebuildDubRows(); refresh(); };
        removeLaneBtn.onClick = [this] { proc.removeDubLane (proc.activeDub()); rebuildDubRows(); refresh(); };
        exportBtn.onClick     = [this]
        {
            juce::String err; auto f = proc.exportAligned (err);
            note = err.isNotEmpty() ? err : "Saved " + f.getFileName() + " in Documents/CMPLXTY Vocal Aligner";
            if (f.existsAsFile()) f.revealToUser();
            repaint();
        };

        guideLoadBtn.onClick  = [this] { chooseFile (true, 0); };
        guideMuteBtn.onClick  = [this] { proc.setLaneMuted (true, 0, ! proc.isLaneMuted (true, 0)); refresh(); };
        guideSoloBtn.onClick  = [this] { proc.setLaneSoloed (true, 0, ! proc.isLaneSoloed (true, 0)); refresh(); };
        guideClearBtn.onClick = [this] { proc.clearGuide(); refresh(); };

        // Scrollable Dub Lanes Viewport (keyboard focus disabled on viewport + scrollbars!)
        dubViewport.setViewedComponent (&dubList, false);
        dubViewport.setScrollBarsShown (true, false);
        dubViewport.setScrollBarThickness (8);
        dubViewport.setWantsKeyboardFocus (false);
        dubViewport.setMouseClickGrabsKeyboardFocus (false);
        dubViewport.getVerticalScrollBar().setWantsKeyboardFocus (false);
        dubViewport.getVerticalScrollBar().setMouseClickGrabsKeyboardFocus (false);
        dubViewport.getHorizontalScrollBar().setWantsKeyboardFocus (false);
        dubViewport.getHorizontalScrollBar().setMouseClickGrabsKeyboardFocus (false);
        dubList.setWantsKeyboardFocus (false);
        dubList.setMouseClickGrabsKeyboardFocus (false);
        addAndMakeVisible (dubViewport);

        rebuildDubRows();
        startTimerHz (30);
        refresh();
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (10, 8).removeFromTop (26);
        playBtn.setBounds (r.removeFromLeft (72)); r.removeFromLeft (5);
        loopBtn.setBounds (r.removeFromLeft (48)); r.removeFromLeft (5);
        timeBox = r.removeFromLeft (60); r.removeFromLeft (14);

        captureBtn.setBounds (r.removeFromLeft (84)); r.removeFromLeft (5);
        alignAllBtn.setBounds (r.removeFromLeft (88)); r.removeFromLeft (5);
        clearBtn.setBounds (r.removeFromLeft (58)); r.removeFromLeft (14);

        addLaneBtn.setBounds (r.removeFromLeft (88)); r.removeFromLeft (5);
        removeLaneBtn.setBounds (r.removeFromLeft (60)); r.removeFromLeft (14);

        exportBtn.setBounds (r.removeFromLeft (66)); r.removeFromLeft (8);
        dragAllArea = r.removeFromRight (132);

        const int innerX = 10, innerW = getWidth() - 20;
        timelineRow = { innerX, 40, innerW, 20 };
        timelineWave = { innerX + kHeaderW + kWaveGap, 40, innerW - kHeaderW - kWaveGap, 20 };

        guideRow  = { innerX, 64, innerW, 70 };
        guideHdr  = { innerX, 64, kHeaderW, 70 };
        guideWave = { innerX + kHeaderW + kWaveGap, 64, innerW - kHeaderW - kWaveGap, 70 };
        guideNameRect = { guideHdr.getX() + 56, guideHdr.getY() + 6, kHeaderW - 110, 20 };

        guideMuteBtn.setBounds  (guideHdr.getRight() - 50, guideHdr.getY() + 6, 21, 18);
        guideSoloBtn.setBounds  (guideHdr.getRight() - 26, guideHdr.getY() + 6, 21, 18);
        guideLoadBtn.setBounds  (guideHdr.getX() + 6,  guideHdr.getY() + 44, 48, 20);
        guideClearBtn.setBounds (guideHdr.getX() + 58, guideHdr.getY() + 44, 44, 20);

        statusArea = { innerX, getHeight() - 26, innerW, 22 };
        dubViewport.setBounds (innerX, 140, innerW, statusArea.getY() - 144);
        layoutDubRows();
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (cBg);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 6.0f);
        g.setColour (cPri.withAlpha (0.25f));
        g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), 6.0f, 1.0f);

        // Time readout pill
        g.setColour (cLane);
        g.fillRoundedRectangle (timeBox.toFloat(), 4.0f);
        g.setColour (cLine);
        g.drawRoundedRectangle (timeBox.toFloat().reduced (0.5f), 4.0f, 1.0f);
        g.setFont (uiFont (11.0f, true));
        g.setColour (proc.isInternalPlaying() ? cPri : cSec);
        g.drawText (fmtTime (proc.playheadSeconds()), timeBox, juce::Justification::centred);

        // DRAG ALL WAV chip
        const bool anyReady = proc.anyDubLaneAligned();
        g.setColour (anyReady ? cPri.withAlpha (0.10f) : cLane);
        g.fillRoundedRectangle (dragAllArea.toFloat(), 4.0f);
        g.setColour (anyReady ? cPri.withAlpha (0.9f) : cLine);
        g.drawRoundedRectangle (dragAllArea.toFloat().reduced (0.5f), 4.0f, 1.0f);
        g.setFont (uiFont (10.0f, true));
        g.setColour (anyReady ? cPri : cDim.withAlpha (0.55f));
        g.drawText (anyReady ? "DRAG ALL WAV" : "DRAG ALL WAV", dragAllArea, juce::Justification::centred);

        // Timeline / scrub bar
        g.setFont (uiFont (9.0f, true));
        g.setColour (cDim);
        g.drawText ("LANES  (" + juce::String (proc.numDubLanes()) + " DUB" + (proc.numDubLanes() > 1 ? "S)" : ")"),
                    timelineRow.getX() + 2, timelineRow.getY(), kHeaderW - 4, timelineRow.getHeight(), juce::Justification::centredLeft);

        g.setColour (cLane);
        g.fillRoundedRectangle (timelineWave.toFloat(), 3.0f);
        g.setColour (cLine);
        g.drawRoundedRectangle (timelineWave.toFloat().reduced (0.5f), 3.0f, 1.0f);
        if (t1 > t0)
        {
            const double span = t1 - t0;
            const double step = span > 30.0 ? 5.0 : (span > 12.0 ? 2.0 : 1.0);
            const double first = std::ceil (t0 / step) * step;
            g.setFont (uiFont (8.5f));
            for (double s = first; s <= t1; s += step)
            {
                const int tx = timelineWave.getX() + juce::roundToInt ((s - t0) / span * timelineWave.getWidth());
                g.setColour (cLine);
                g.drawVerticalLine (tx, (float) timelineWave.getY() + 11.0f, (float) timelineWave.getBottom() - 1.0f);
                g.setColour (cDim);
                if (tx + 34 <= timelineWave.getRight()) g.drawText (juce::String (s, 1) + "s", tx + 3, timelineWave.getY() + 2, 34, 14, juce::Justification::centredLeft);
            }
            // Playhead triangle on timeline
            const double ps = proc.playheadSeconds();
            if (ps >= t0 && ps <= t1)
            {
                const int px = timelineWave.getX() + juce::roundToInt ((ps - t0) / span * timelineWave.getWidth());
                juce::Path tri;
                tri.startNewSubPath ((float) px - 5.0f, (float) timelineWave.getY() + 1.0f);
                tri.lineTo ((float) px + 5.0f, (float) timelineWave.getY() + 1.0f);
                tri.lineTo ((float) px, (float) timelineWave.getY() + 9.0f);
                tri.closeSubPath();
                g.setColour (cPri);
                g.fillPath (tri);
            }
        }

        // Pinned GUIDE lane
        const bool gMuted = proc.isLaneMuted (true, 0);
        g.setColour (cLaneSel);
        g.fillRoundedRectangle (guideHdr.toFloat(), 4.0f);
        g.setColour (guideDragHover ? cPri : cPri.withAlpha (0.50f));
        g.drawRoundedRectangle (guideHdr.toFloat().reduced (0.5f), 4.0f, 1.0f);

        // Bright white GUIDE role badge
        const juce::Rectangle<float> gPill ((float) guideHdr.getX() + 7.0f, (float) guideHdr.getY() + 6.0f, 45.0f, 18.0f);
        g.setColour (cPri);
        g.fillRoundedRectangle (gPill, 3.0f);
        g.setFont (uiFont (9.0f, true));
        g.setColour (cBg);
        g.drawText ("GUIDE", gPill.toNearestInt(), juce::Justification::centred);

        // Guide custom name
        g.setFont (uiFont (12.5f, true));
        g.setColour (gMuted ? cDim : cPri);
        g.drawFittedText (proc.laneName (true, 0), guideNameRect, juce::Justification::centredLeft, 1);

        // Guide duration/status
        g.setFont (uiFont (9.5f));
        g.setColour (cDim);
        const juce::String gStat = proc.hasGuide()
            ? (juce::String (proc.guideSeconds(), 1) + " s  |  reference track")
            : "EMPTY  |  drop Guide WAV or side-chain";
        g.drawFittedText (gStat, guideHdr.getX() + 7, guideHdr.getY() + 26, kHeaderW - 14, 15, juce::Justification::centredLeft, 1);

        // Guide waveform card
        g.setColour (cLane);
        g.fillRoundedRectangle (guideWave.toFloat(), 4.0f);
        g.setColour (guideDragHover ? cPri : cPri.withAlpha (0.35f));
        g.drawRoundedRectangle (guideWave.toFloat().reduced (0.5f), 4.0f, 1.0f);
        g.setColour (cLine.withAlpha (0.55f));
        g.drawHorizontalLine (guideWave.getCentreY(), (float) guideWave.getX() + 2.0f, (float) guideWave.getRight() - 2.0f);

        if (proc.hasGuide())
        {
            drawWaveformPeaks (g, guideWave.reduced (2, 4), guidePeaks, gMuted ? cDim.withAlpha (0.4f) : cPri.withAlpha (0.90f));
        }
        else
        {
            g.setFont (uiFont (10.5f));
            g.setColour (cDim.withAlpha (0.6f));
            g.drawText ("Drop Guide WAV here (or route side-chain input)", guideWave, juce::Justification::centred);
        }
        drawPlayhead (g, guideWave, proc.playheadSeconds(), t0, t1);

        // Status bar
        if (proc.status() == VocalAlignerProcessor::Status::aligning)
        {
            auto bar = statusArea.withWidth (220).reduced (0, 6);
            g.setColour (cLine); g.fillRoundedRectangle (bar.toFloat(), 3.0f);
            g.setColour (cPri);  g.fillRoundedRectangle (bar.withWidth ((int) (bar.getWidth() * proc.progress())).toFloat(), 3.0f);
            g.setFont (uiFont (10.5f)); g.setColour (cSec);
            g.drawText (proc.lastMessage(), bar.getRight() + 12, statusArea.getY(), statusArea.getWidth() - 240, statusArea.getHeight(), juce::Justification::centredLeft);
        }
        else
        {
            g.setFont (uiFont (10.5f)); g.setColour (cSec);
            const auto msg = note.isNotEmpty() ? note : proc.lastMessage();
            g.drawFittedText (msg, statusArea.getX(), statusArea.getY(), statusArea.getWidth() - 410, statusArea.getHeight(), juce::Justification::centredLeft, 1);
            g.setFont (uiFont (9.5f)); g.setColour (cDim);
            g.drawText ("Double-click wave: sync pin  |  Drag pin: nudge  |  Double-click name: rename",
                        statusArea.getRight() - 405, statusArea.getY(), 405, statusArea.getHeight(), juce::Justification::centredRight);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        finishRename (true);

        if (e.mods.isPopupMenu() && guideHdr.contains (e.getPosition()))
        {
            juce::PopupMenu m;
            m.addItem (1, "Rename Guide");
            m.addItem (2, "Load Guide WAV...");
            m.addItem (3, "Clear Guide", proc.hasGuide());
            m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                             [safe = juce::Component::SafePointer<TakeDisplay> (this)] (int r)
                             {
                                 if (safe == nullptr || r == 0) return;
                                 if (r == 1) safe->beginRename (true, 0);
                                 else if (r == 2) safe->chooseFile (true, 0);
                                 else if (r == 3) safe->proc.clearGuide();
                             });
            return;
        }

        if (dragAllArea.contains (e.getPosition()) && proc.anyDubLaneAligned())
        {
            armDragAll = true;
            return;
        }

        if ((timelineWave.contains (e.getPosition()) || guideWave.contains (e.getPosition())) && t1 > t0)
        {
            scrubbing = true;
            scrubAtX (e.x);
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (armDragAll && e.getDistanceFromDragStart() > 4)
        {
            armDragAll = false;
            juce::String err;
            auto files = proc.exportAllAlignedForDrag (err);
            if (! files.isEmpty())
            {
                note = "Dragging " + juce::String (files.size()) + " aligned WAV file" + (files.size() > 1 ? "s" : "");
                repaint();
                juce::DragAndDropContainer::performExternalDragDropOfFiles (files, false, this);
            }
            else if (err.isNotEmpty()) { note = err; repaint(); }
            return;
        }
        if (scrubbing && t1 > t0) scrubAtX (e.x);
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        armDragAll = false;
        scrubbing = false;
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (guideNameRect.contains (e.getPosition()))
            beginRename (true, 0);
    }

    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void fileDragEnter (const juce::StringArray&, int x, int y) override { guideDragHover = guideRow.contains (x, y); repaint(); }
    void fileDragMove  (const juce::StringArray&, int x, int y) override { guideDragHover = guideRow.contains (x, y); repaint(); }
    void fileDragExit  (const juce::StringArray&) override               { guideDragHover = false; repaint(); }
    void filesDropped  (const juce::StringArray& files, int x, int y) override
    {
        guideDragHover = false; repaint();
        if (files.isEmpty()) return;
        const juce::File f (files[0]);
        if (guideRow.contains (x, y))
        {
            note = proc.loadGuideFile (f);
        }
        else if (addLaneBtn.getBounds().contains (x, y))
        {
            const int idx = proc.addDubLane (f.getFileNameWithoutExtension());
            if (idx >= 0) note = proc.loadDubFile (idx, f);
            rebuildDubRows();
        }
        else
        {
            note = proc.loadDubFile (proc.activeDub(), f);
        }
        refresh();
    }

private:
    void scrubAtX (int x)
    {
        const double frac = std::clamp ((double) (x - timelineWave.getX()) / (double) std::max (1, timelineWave.getWidth()), 0.0, 1.0);
        proc.setInternalPlayheadSec (t0 + (t1 - t0) * frac);
        repaint();
        for (auto& r : dubRows) r->repaint();
    }

    void beginRename (bool isGuide, int dubIdx)
    {
        finishRename (false);
        renameIsGuide = isGuide;
        renameDubIdx = dubIdx;
        renameEditor = std::make_unique<juce::TextEditor>();
        renameEditor->setFont (uiFont (12.0f, true));
        renameEditor->setColour (juce::TextEditor::backgroundColourId, cBg);
        renameEditor->setColour (juce::TextEditor::textColourId, cPri);
        renameEditor->setColour (juce::TextEditor::outlineColourId, cPri);
        renameEditor->setText (proc.laneName (isGuide, dubIdx), false);
        renameEditor->selectAll();

        juce::Rectangle<int> b;
        if (isGuide)
        {
            b = guideNameRect.expanded (2, 1);
        }
        else if (dubIdx >= 0 && dubIdx < (int) dubRows.size())
        {
            const auto rowPos = getLocalPoint (dubRows[(size_t) dubIdx].get(), dubRows[(size_t) dubIdx]->nameRect().getTopLeft());
            b = { rowPos.x - 2, rowPos.y - 1, dubRows[(size_t) dubIdx]->nameRect().getWidth() + 4, 22 };
        }
        renameEditor->setBounds (b);
        renameEditor->onReturnKey = [this] { finishRename (true); };
        renameEditor->onEscapeKey = [this] { finishRename (false); };
        renameEditor->onFocusLost = [this] { finishRename (true); };
        addAndMakeVisible (*renameEditor);
        renameEditor->grabKeyboardFocus();
    }

    void finishRename (bool commit)
    {
        if (renameEditor == nullptr) return;
        const auto txt = renameEditor->getText();
        auto ed = std::move (renameEditor);
        removeChildComponent (ed.get());
        if (commit && txt.trim().isNotEmpty())
            proc.setLaneName (renameIsGuide, renameDubIdx, txt);
        vaui::hostkeys::release (*this);
        refresh();
    }

    void rebuildDubRows()
    {
        const int n = proc.numDubLanes();
        if ((int) dubRows.size() == n) return;
        dubRows.clear();
        dubList.removeAllChildren();

        DubRowComponent::Callbacks cb;
        cb.onSelect   = [this] (int idx) { proc.setActiveDub (idx); refresh(); };
        cb.onLoad     = [this] (int idx) { chooseFile (false, idx); };
        cb.onRename   = [this] (int idx) { beginRename (false, idx); };
        cb.onScrub    = [this] (double sec) { proc.setInternalPlayheadSec (sec); repaint(); for (auto& r : dubRows) r->repaint(); };
        cb.onDropFile = [this] (int idx, const juce::File& f) { note = proc.loadDubFile (idx, f); refresh(); };
        cb.onNote     = [this] (const juce::String& s) { note = s; repaint(); };
        cb.onDragWav  = [this] (int idx)
        {
            juce::String err;
            auto f = proc.exportDubLaneAligned (idx, err, true);
            if (f.existsAsFile())
            {
                note = "Dragging " + f.getFileName();
                repaint();
                juce::DragAndDropContainer::performExternalDragDropOfFiles ({ f.getFullPathName() }, false, this);
            }
            else if (err.isNotEmpty()) { note = err; repaint(); }
        };

        for (int i = 0; i < n; ++i)
        {
            auto row = std::make_unique<DubRowComponent> (proc, i, cb);
            dubList.addAndMakeVisible (*row);
            dubRows.push_back (std::move (row));
        }
        layoutDubRows();
    }

    void layoutDubRows()
    {
        const int vw = dubViewport.getWidth();
        const int n = (int) dubRows.size();
        const int totalH = std::max (dubViewport.getHeight(), n * (kDubRowH + kDubGap));
        const bool needsScroll = (n * (kDubRowH + kDubGap) > dubViewport.getHeight());
        const int contentW = std::max (100, vw - (needsScroll ? 10 : 0));
        dubList.setSize (contentW, totalH);
        for (int i = 0; i < n; ++i)
            dubRows[(size_t) i]->setBounds (0, i * (kDubRowH + kDubGap), contentW, kDubRowH);
    }

    void chooseFile (bool isGuide, int dubIdx)
    {
        auto title = isGuide ? "Choose Guide WAV" : ("Choose WAV for " + proc.laneName (false, dubIdx));
        chooser = std::make_unique<juce::FileChooser> (title, juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
        auto safe = juce::Component::SafePointer<TakeDisplay> (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe, isGuide, dubIdx] (const juce::FileChooser& fc)
            {
                if (safe == nullptr) return;
                auto f = fc.getResult();
                if (f.existsAsFile())
                {
                    safe->note = isGuide ? safe->proc.loadGuideFile (f) : safe->proc.loadDubFile (dubIdx, f);
                    safe->refresh();
                }
                vaui::hostkeys::release (*safe);
            });
    }

    void timerCallback() override
    {
        const int v = proc.contentVersion();
        const bool busy = proc.isCapturing() || proc.status() == VocalAlignerProcessor::Status::aligning || proc.isInternalPlaying();
        if (v != lastVersion) { lastVersion = v; note.clear(); refresh(); }
        else if (busy) { repaint(); for (auto& r : dubRows) r->repaint(); }
    }

    void refresh()
    {
        rebuildDubRows();

        const bool cap = proc.isCapturing();
        const bool al  = proc.status() == VocalAlignerProcessor::Status::aligning;
        const bool playing = proc.isInternalPlaying();

        playBtn.setButtonText (playing ? "STOP" : "PLAY");
        playBtn.setToggleState (playing, juce::dontSendNotification);
        playBtn.setColour (juce::TextButton::buttonOnColourId, cPri);
        playBtn.setColour (juce::TextButton::textColourOnId, cBg);

        loopBtn.setButtonText ("LOOP");
        loopBtn.setToggleState (proc.isInternalLoop(), juce::dontSendNotification);
        loopBtn.setColour (juce::TextButton::buttonOnColourId, cPri);
        loopBtn.setColour (juce::TextButton::textColourOnId, cBg);

        captureBtn.setButtonText (cap ? "STOP CAP" : "CAPTURE");
        captureBtn.setToggleState (cap, juce::dontSendNotification);
        alignAllBtn.setButtonText (al ? "CANCEL" : "ALIGN ALL");
        alignAllBtn.setEnabled (al || (! cap && proc.hasGuide()));
        clearBtn.setButtonText ("CLEAR");
        addLaneBtn.setButtonText ("+ DUB LANE");
        addLaneBtn.setEnabled (! cap && proc.numDubLanes() < VocalAlignerProcessor::kMaxDubLanes);
        removeLaneBtn.setButtonText ("- LANE");
        removeLaneBtn.setEnabled (! cap && proc.numDubLanes() > 1);
        exportBtn.setButtonText ("EXPORT");
        exportBtn.setEnabled (proc.anyDubLaneAligned());

        guideLoadBtn.setButtonText ("LOAD");
        guideClearBtn.setButtonText ("CLR");
        guideMuteBtn.setButtonText ("M");
        guideSoloBtn.setButtonText ("S");
        guideMuteBtn.setToggleState (proc.isLaneMuted (true, 0), juce::dontSendNotification);
        guideSoloBtn.setToggleState (proc.isLaneSoloed (true, 0), juce::dontSendNotification);
        guideMuteBtn.setColour (juce::TextButton::buttonOnColourId, cPri);
        guideMuteBtn.setColour (juce::TextButton::textColourOnId, cBg);
        guideSoloBtn.setColour (juce::TextButton::buttonOnColourId, cPri);
        guideSoloBtn.setColour (juce::TextButton::textColourOnId, cBg);
        guideClearBtn.setEnabled (proc.hasGuide() && ! cap);

        if (! proc.songRange (t0, t1) || t1 <= t0) { t0 = 0.0; t1 = 1.0; }
        const int gw = std::max (0, guideWave.getWidth());
        if (gw > 4 && proc.hasGuide())
        {
            guidePeaks.resize ((size_t) gw);
            proc.overviewGuide (t0, t1, guidePeaks);
        }
        else guidePeaks.clear();

        for (int i = 0; i < (int) dubRows.size(); ++i)
        {
            dubRows[(size_t) i]->setLaneIndex (i);
            dubRows[(size_t) i]->setTimeRange (t0, t1);
            dubRows[(size_t) i]->refreshCache();
        }
        repaint();
    }

    VocalAlignerProcessor& proc;
    juce::TextButton playBtn, loopBtn, captureBtn, alignAllBtn, clearBtn, addLaneBtn, removeLaneBtn, exportBtn;
    juce::TextButton guideLoadBtn, guideMuteBtn, guideSoloBtn, guideClearBtn;
    juce::Rectangle<int> timeBox, dragAllArea, timelineRow, timelineWave, guideRow, guideHdr, guideWave, guideNameRect, statusArea;
    juce::Viewport dubViewport;
    juce::Component dubList;
    std::vector<std::unique_ptr<DubRowComponent>> dubRows;
    std::vector<std::pair<float, float>> guidePeaks;
    double t0 = 0.0, t1 = 1.0;
    int lastVersion = -1;
    bool guideDragHover = false, armDragAll = false, scrubbing = false;
    juce::String note;
    std::unique_ptr<juce::FileChooser> chooser;

    std::unique_ptr<juce::TextEditor> renameEditor;
    bool renameIsGuide = false;
    int renameDubIdx = 0;
};
} // namespace

std::unique_ptr<juce::Component> makeDisplay (VocalAlignerProcessor& p, Panel&) { return std::make_unique<TakeDisplay> (p); }
} // namespace vaui
