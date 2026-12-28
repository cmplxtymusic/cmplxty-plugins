#pragma once
#include "SmoothBypass.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include "PresetKit.h"
#include "UpdateCheck.h"
#include "ReverbDSP.h"
#include "OutputStage.h"

// CMPLXTY Dark Reverb: a big, dark, metallic reverb (8-line feedback delay network) with a pitch-shifted shimmer loop
// and an infinite freeze. 1.1.0: constant 1 ms look-ahead from the true-peak output stage.
class DarkReverbProcessor final : public juce::AudioProcessor
{
public:
    static constexpr int kBaseW = 900, kBaseH = 560;
    static constexpr const char* kShortName = "Dark Reverb";

    DarkReverbProcessor();
    ~DarkReverbProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    // host bypass: a real parameter with a short, latency-matched crossfade (no click, no timing jump)
    void processBlockBypassed (juce::AudioBuffer<float>& b, juce::MidiBuffer& m) override
    {
        hostBypassed = true;
        processBlock (b, m);
        hostBypassed = false;
    }
    juce::AudioProcessorParameter* getBypassParameter() const override { return bypassParam; }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "CMPLXTY Dark Reverb"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return pFreeze->load() > 0.5f ? 120.0 : (double) pDecay->load() * 4.0 + (double) pPre->load() * 0.001 + 8.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::UndoManager undoManager;
    juce::AudioProcessorValueTreeState apvts;
    pk::PresetManager presets { apvts, &undoManager, "CMPLXTY Dark Reverb", dr::upd::dataDir(), DR_VERSION_STRING };
    std::atomic<int> uiWidth { 0 }, uiHeight { 0 };

    // display
    float inLevel() const noexcept { return engine.inLevel.load (std::memory_order_relaxed); }
    float wetLevel() const noexcept { return engine.wetLevel.load (std::memory_order_relaxed); }
    float freezeAmount() const noexcept { return engine.freezeAmt.load (std::memory_order_relaxed); }
    dr::dsp::Params currentParams() const;

private:
    dr::dsp::Engine engine;
    dr::out::OutputStage outStage;
    dr::out::NeutralLimiter neutralLim;
    std::atomic<float> *pPre, *pSize, *pDecay, *pDiff, *pDark, *pLow, *pMetal, *pMod, *pShOn, *pShP, *pShAmt, *pFreeze, *pWidth, *pMix, *pGain, *pTp;
    std::vector<float> dryIn[2], procL, procR, neutL, neutR;
    std::vector<std::vector<float>> dRing;
    int dW = 0, lat = 48;
    float wireG = 0.0f, fadeStep = 0.002f;
    bool fadePrimed = false;
    bool hostBypassed = false;
    double dcX[2] {}, dcY[2] {}, dcR = 0.9993;
    juce::AudioParameterBool* bypassParam = nullptr;
    cmx::SmoothBypass bypass;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DarkReverbProcessor)
};
