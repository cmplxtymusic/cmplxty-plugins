#pragma once
#include "PluginProcessor.h"
#include <array>
#include <memory>
#include <vector>

class RiggedLook final : public juce::LookAndFeel_V4
{
  public:
    RiggedLook();
    juce::Typeface::Ptr regular() const { return face; }
    juce::Typeface::Ptr bold() const { return faceB; }
    juce::Font getLabelFont(juce::Label &) override;
    juce::Font getComboBoxFont(juce::ComboBox &) override;
    juce::Font getTextButtonFont(juce::TextButton &, int) override;
    void drawRotarySlider(juce::Graphics &, int, int, int, int, float, float, float, juce::Slider &) override;
    void drawLinearSlider(juce::Graphics &, int, int, int, int, float, float, float,
                          juce::Slider::SliderStyle, juce::Slider &) override;
    void drawToggleButton(juce::Graphics &, juce::ToggleButton &, bool, bool) override;
    void drawButtonBackground(juce::Graphics &, juce::Button &, const juce::Colour &, bool, bool) override;
    void drawComboBox(juce::Graphics &, int, int, bool, int, int, int, int, juce::ComboBox &) override;

  private:
    juce::Typeface::Ptr face, faceB;
};

class DiceView final : public juce::Component, private juce::Timer
{
  public:
    DiceView();
    void kick();
    void setReduce(bool r);
    void paint(juce::Graphics &) override;

  private:
    void timerCallback() override;
    float angle = 0.4f, speed = 0.015f, spin = 0.f;
    int pip = 5;
    bool reduce = false;
};

class StereoMeterView final : public juce::Component
{
  public:
    StereoMeterView(juce::String title, bool showGrBar, RiggedLook &look);
    void setLevels(float pkL, float pkR, float rmsL, float rmsR, float grDb = 0.f, bool ceilingOn = false);
    void paint(juce::Graphics &) override;

  private:
    juce::String title;
    bool showGr = false;
    RiggedLook &look;
    float peakL = 0, peakR = 0, rmsL = 0, rmsR = 0, gr = 0;
    bool ceiling = false;
};

class ScopeView final : public juce::Component
{
  public:
    explicit ScopeView(RiggedLook &look);
    void update(const std::array<float, rigged::Engine::kScopeSize> &dry,
                const std::array<float, rigged::Engine::kScopeSize> &wet,
                const juce::String &chainText, const juce::String &statsText);
    void paint(juce::Graphics &) override;

  private:
    RiggedLook &look;
    std::array<float, rigged::Engine::kScopeSize> dryBuf{};
    std::array<float, rigged::Engine::kScopeSize> wetBuf{};
    juce::String chain, stats;
};

class ModulePanel final : public juce::Component
{
  public:
    ModulePanel(int fxIndex, RiggedProcessor &, RiggedLook &);
    void paint(juce::Graphics &) override;
    void resized() override;
    int fx() const { return fxIndex; }
    void setSlotIndex(int s) { slotIndex = s; repaint(); }
    void setDragHighlight(bool h) { highlight = h; repaint(); }
    juce::Rectangle<int> headerBounds() const { return getLocalBounds().removeFromTop(30); }
    void updateDim();

  private:
    using SA = juce::AudioProcessorValueTreeState::SliderAttachment;
    using BA = juce::AudioProcessorValueTreeState::ButtonAttachment;
    using CA = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    int fxIndex = 0;
    int slotIndex = 0;
    bool highlight = false;
    RiggedProcessor &proc;
    RiggedLook &look;
    juce::ToggleButton on{ "ON" }, lock{ "LOCK" };
    std::vector<std::unique_ptr<juce::Slider>> knobs;
    std::vector<std::unique_ptr<juce::Label>> labels;
    std::vector<std::unique_ptr<juce::ComboBox>> boxes;
    std::vector<std::unique_ptr<SA>> sAtt;
    std::vector<std::unique_ptr<BA>> bAtt;
    std::vector<std::unique_ptr<CA>> cAtt;
};

class RiggedEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
  public:
    explicit RiggedEditor(RiggedProcessor &);
    ~RiggedEditor() override;
    void paint(juce::Graphics &) override;
    void resized() override;
    void refreshTelemetry() { timerCallback(); }
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;

  private:
    using SA = juce::AudioProcessorValueTreeState::SliderAttachment;
    using BA = juce::AudioProcessorValueTreeState::ButtonAttachment;
    void timerCallback() override;
    void file(bool save);
    void layoutModules();
    void applyOrder(const std::array<int, rigged::kFxCount> &);
    juce::Rectangle<int> masterCardBounds() const;

    RiggedProcessor &proc;
    RiggedLook look;
    DiceView dice;
    StereoMeterView inMeter;
    StereoMeterView outMeter;
    ScopeView scope;

    std::array<std::unique_ptr<ModulePanel>, rigged::kFxCount> modules;
    juce::Slider amount, mix, output;
    juce::Label amountL, mixL, outputL;
    juce::ToggleButton match{ "MATCH" }, limit{ "TP LIMIT" }, bypass{ "BYPASS" }, reduce{ "STILL" };
    juce::TextButton roll{ "ROLL" }, undo{ "UNDO" }, redo{ "REDO" }, save{ "SAVE" }, load{ "LOAD" };
    juce::ComboBox presets;

    std::vector<std::unique_ptr<SA>> sAtt;
    std::vector<std::unique_ptr<BA>> bAtt;
    std::unique_ptr<juce::FileChooser> chooser;
    int lastKick = 0;
    int dragFx = -1, hoverSlot = -1;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RiggedEditor)
};
