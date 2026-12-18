#pragma once
#include "PluginProcessor.h"

class SmotherLook final : public juce::LookAndFeel_V4
{
  public:
    SmotherLook();
    juce::Font getLabelFont(juce::Label &) override;
    juce::Font getComboBoxFont(juce::ComboBox &) override;
    juce::Font getTextButtonFont(juce::TextButton &, int) override;
    juce::Font getPopupMenuFont() override;
    void drawRotarySlider(juce::Graphics &, int, int, int, int, float, float, float, juce::Slider &) override;
    void drawLinearSlider(juce::Graphics &, int, int, int, int, float, float, float, juce::Slider::SliderStyle,
                          juce::Slider &) override;
    void drawToggleButton(juce::Graphics &, juce::ToggleButton &, bool, bool) override;
    void drawButtonBackground(juce::Graphics &, juce::Button &, const juce::Colour &, bool, bool) override;
    void drawComboBox(juce::Graphics &, int, int, bool, int, int, int, int, juce::ComboBox &) override;
    juce::Typeface::Ptr face, bold;
};

class PlayButton final : public juce::Button
{
  public:
    PlayButton();
    void paintButton(juce::Graphics &g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override;
};

class GridView final : public juce::Component, public juce::SettableTooltipClient
{
  public:
    explicit GridView(SmotherProcessor &);
    void paint(juce::Graphics &) override;
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    void mouseMove(const juce::MouseEvent &) override;
    void mouseExit(const juce::MouseEvent &) override;
    void mouseDoubleClick(const juce::MouseEvent &) override;
    bool sleeveMode = false;
    juce::String lastError;

    // Layout geometry, used by hit testing.
    int desiredHeight(int viewportHeight) const;
    juce::Rectangle<int> rowBounds(int visualRow) const;
    juce::Rectangle<int> stepCell(int visualRow, int step, int length) const;
    juce::Rectangle<int> laneWavChipBounds(int visualRow) const;
    juce::Rectangle<int> laneMidiChipBounds(int visualRow) const;
    int headerW = 172, allRows = 1;
    static constexpr int kMinRowH = 40;

  private:
    enum DragKind
    {
        None,
        Step,
        NewSleeve,
        MoveSleeve,
        ResizeL,
        ResizeR,
        DragLaneWav,
        DragLaneMidi
    };
    SmotherProcessor &proc;
    DragKind drag = None;
    int downRow = -1, downStep = -1, dragSleeve = -1, dragAll = 0;
    int startStart = 0, startLen = 0;
    int lastToggle = -1;
    int dragLaneIdx = -1;
    bool laneDragStarted = false;
    int hoverChipRow = -1, hoverChipKind = 0; // 0 none, 1 W, 2 M
};

class DragChip final : public juce::Component, public juce::SettableTooltipClient
{
  public:
    enum class Kind
    {
        FullWav = 0,
        KscWav,
        TopsWav,
        Midi
    };
    DragChip(SmotherProcessor &, Kind);
    void paint(juce::Graphics &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseEnter(const juce::MouseEvent &) override;
    void mouseExit(const juce::MouseEvent &) override;
    juce::String lastError;

  private:
    SmotherProcessor &proc;
    Kind kind;
    bool dragging = false, hover = false;
};

class SampleDrop final : public juce::Component, public juce::FileDragAndDropTarget
{
  public:
    explicit SampleDrop(SmotherProcessor &);
    void paint(juce::Graphics &) override;
    void mouseDown(const juce::MouseEvent &) override;
    bool isInterestedInFileDrag(const juce::StringArray &) override;
    void filesDropped(const juce::StringArray &, int, int) override;
    bool hover = false;

  private:
    SmotherProcessor &proc;
};

class SmotherEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
  public:
    explicit SmotherEditor(SmotherProcessor &);
    ~SmotherEditor() override;
    void paint(juce::Graphics &) override;
    void resized() override;

  private:
    using SA = juce::AudioProcessorValueTreeState::SliderAttachment;
    using CA = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    using BA = juce::AudioProcessorValueTreeState::ButtonAttachment;
    void timerCallback() override;
    void file(bool save);
    void syncInspector();
    void writeInspector();
    void updateGridSize();
    void layoutKnob(juce::Slider &s, juce::Label &l, juce::Rectangle<int> r);
    void drawCard(juce::Graphics &g, juce::Rectangle<int> area, const juce::String &title,
                  const juce::String &subtitle, int subtitleRightTrim = 0) const;
    void drawMeterColumn(juce::Graphics &g, juce::Rectangle<int> area, float peak, float rms,
                         const juce::String &label) const;
    void drawGrColumn(juce::Graphics &g, juce::Rectangle<int> area, float grDb) const;
    void drawScope(juce::Graphics &g, juce::Rectangle<int> area) const;
    SmotherProcessor &proc;
    SmotherLook look;
    std::array<juce::Slider, smother::Count> knobs;
    std::array<juce::Label, smother::Count> labels;
    std::array<juce::ComboBox, smother::Count> boxes;
    std::vector<std::unique_ptr<SA>> attachments;
    std::vector<std::unique_ptr<CA>> choices;
    PlayButton playBtn;
    juce::ComboBox presets;
    juce::TextButton save{ "SAVE" }, load{ "LOAD" };
    juce::TextButton addLane{ "+ LANE" }, remLane{ "- LANE" };
    juce::TextButton stepMode{ "STEPS" }, sleeveMode{ "SLEEVES" };
    juce::TextButton delSleeve{ "REMOVE SLEEVE" };
    juce::TextButton clearSample{ "CLEAR SAMPLE" };
    juce::Label status, inspTitle, laneTitle;
    juce::Viewport gridViewport;
    GridView grid;
    DragChip fullWavChip, kscWavChip, topsWavChip, midiChip;
    SampleDrop drop;
    juce::TooltipWindow tooltipWindow{ this, 450 };
    // Per-lane inspector (not APVTS).
    juce::Slider tune, decay, tone, pan, level, eqLo, eqMid, eqHi, hp, lp, drive, crush, trans, ott;
    juce::Slider chop0, chop1, att, rel, depth, curve, length, midiNote;
    juce::Label tuneL, decayL, toneL, panL, levelL, eqLoL, eqMidL, eqHiL, hpL, lpL, driveL, crushL,
        transL, ottL, chop0L, chop1L, attL, relL, depthL, curveL, lengthL, midiL;
    juce::ComboBox rateBox, envBox, drumBox, typeBox, kitLane;
    juce::ToggleButton dbl{ "DOUBLE" }, mute{ "MUTE" }, solo{ "SOLO" };
    // Master toggles (1.1.0+)
    juce::ToggleButton autoGainBtn{ "AUTO-GAIN" }, tpLimitBtn{ "TP LIMIT -1 dBTP" }, bypassBtn{ "BYPASS" };
    std::unique_ptr<BA> autoGainAtt, tpLimitAtt, bypassAtt;

    // Layout rects for painting modular cards
    juce::Rectangle<int> headerRect, masterCard, gridCard, laneCard, sleeveCard, scopeCard, meterCard, statusRect;
    // Cached telemetry
    std::array<float, smother::Engine::kScopeSize> scope{};
    float dispPeakL = 0.f, dispPeakR = 0.f, dispRmsL = 0.f, dispRmsR = 0.f, dispGrDb = 0.f, dispAgDb = 0.f;
    int lastLaneCount = -1;
    std::unique_ptr<juce::FileChooser> chooser;
    bool syncing = false;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SmotherEditor)
};
