#pragma once
#include "PluginProcessor.h"

class HeftLook final : public juce::LookAndFeel_V4
{
  public:
    HeftLook();
    juce::Font getLabelFont(juce::Label &) override;
    juce::Font getComboBoxFont(juce::ComboBox &) override;
    juce::Font getTextButtonFont(juce::TextButton &, int) override;
    void drawRotarySlider(juce::Graphics &, int, int, int, int, float, float, float, juce::Slider &) override;
    void drawLinearSlider(juce::Graphics &, int, int, int, int, float, float, float,
                          juce::Slider::SliderStyle, juce::Slider &) override;
    void drawToggleButton(juce::Graphics &, juce::ToggleButton &, bool, bool) override;
    void drawButtonBackground(juce::Graphics &, juce::Button &, const juce::Colour &, bool, bool) override;
    void drawComboBox(juce::Graphics &, int, int, bool, int, int, int, int, juce::ComboBox &) override;
    juce::Typeface::Ptr face, faceB;
};

class HeftEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
  public:
    explicit HeftEditor(HeftProcessor &);
    ~HeftEditor() override;
    void paint(juce::Graphics &) override;
    void resized() override;
    void showAdvanced(bool);

  private:
    using SA = juce::AudioProcessorValueTreeState::SliderAttachment;
    using CA = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    using BA = juce::AudioProcessorValueTreeState::ButtonAttachment;

    void timerCallback() override;
    void file(bool save);
    void drawCard(juce::Graphics &g, juce::Rectangle<int> area, const juce::String &title,
                  const juce::String &subtitle) const;
    void drawMeterColumn(juce::Graphics &g, juce::Rectangle<int> area, float peak, float rms,
                         const juce::String &label, bool showCeilingTick) const;
    void drawGrColumn(juce::Graphics &g, juce::Rectangle<int> area, float grDb) const;
    void drawScope(juce::Graphics &g, juce::Rectangle<int> area) const;

    HeftProcessor &proc;
    HeftLook look;
    bool advanced = false;

    // Knobs & labels for the 19 continuous parameters (indices 0..18)
    std::array<juce::Slider, 19> knobs;
    std::array<juce::Label, 19> labels;
    std::vector<std::unique_ptr<SA>> attachments;

    // Toggle buttons for AutoGain, TP Limiter, Bypass
    juce::ToggleButton autoGainBtn{"AUTO-GAIN"};
    juce::ToggleButton limiterBtn{"TP LIMIT  -1 dBTP"};
    juce::ToggleButton bypassBtn{"BYPASS"};
    std::unique_ptr<BA> autoGainAtt, limiterAtt, bypassAtt;

    // Modulation matrix (drawer)
    std::array<juce::ComboBox, 4> sources, destinations;
    std::array<juce::Slider, 4> depths;
    std::vector<std::unique_ptr<CA>> choices;

    // Header controls
    juce::ComboBox presets;
    juce::TextButton diceButton{"DICE"}, cover{"MOD +"}, save{"SAVE"}, load{"LOAD"};
    std::unique_ptr<juce::FileChooser> chooser;

    // Cached layout rects for painting
    juce::Rectangle<int> inMeterRect, scopeRect, outMeterRect;
    juce::Rectangle<int> cardSlam, cardPunch, cardSpace, cardMaster, cardMod;

    // Cached telemetry
    std::array<float, heft::Engine::kScopeSize> scopeDry{}, scopeOut{};
    float dispInPeakL = 0.f, dispInPeakR = 0.f, dispInRmsL = 0.f, dispInRmsR = 0.f;
    float dispOutPeakL = 0.f, dispOutPeakR = 0.f, dispOutRmsL = 0.f, dispOutRmsR = 0.f;
    float dispGrDb = 0.f, dispMakeupDb = 0.f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HeftEditor)
};
