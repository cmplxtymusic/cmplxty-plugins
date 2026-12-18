#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include "GranularDSP.h"
#include "PresetManager.h"
#include "SmoothBypass.h"

class GranularProcessor final : public juce::AudioProcessor, private juce::Timer
{
public:
    static constexpr const char* kShortName = "CMPLXTY Granular";
    static constexpr int kBaseW = 900, kBaseH = 560;

    GranularProcessor();
    ~GranularProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void reset() override { engine.reset(); bypass.reset(); }
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "CMPLXTY Granular"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return pFreeze->load() > 0.5f ? 60.0 : (4.0 + 12.0 * (double) pFb->load()); }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;
    juce::AudioProcessorParameter* getBypassParameter() const override { return bypassParam; }

    gr::dsp::Params currentParams() const;
    const gr::dsp::Engine& dspEngine() const { return engine; }
    float inLevel() const { return engine.inLevel.load (std::memory_order_relaxed); }
    float outLevel() const { return engine.outLevel.load (std::memory_order_relaxed); }
    float freezeAmount() const { return engine.freezeAmt.load (std::memory_order_relaxed); }
    float tpGrDb() const { return engine.tpGrDb.load (std::memory_order_relaxed); }
    int latencySamples() const { return engine.latencySamples(); }

    juce::UndoManager undoManager;
    juce::AudioProcessorValueTreeState apvts;
    gr::PresetManager presets;
    std::atomic<int> uiWidth { 0 }, uiHeight { 0 };

private:
    void timerCallback() override { undoManager.beginNewTransaction(); }
    gr::dsp::Engine engine;
    cmx::SmoothBypass bypass;
    juce::AudioParameterBool* bypassParam = nullptr;
    std::atomic<float> *pSize = nullptr, *pDens = nullptr, *pPos = nullptr, *pSpray = nullptr, *pPitch = nullptr, *pSpread = nullptr;
    std::atomic<float> *pMode = nullptr, *pRev = nullptr, *pChaos = nullptr, *pShape = nullptr, *pWidth = nullptr, *pFb = nullptr;
    std::atomic<float> *pTone = nullptr, *pFreeze = nullptr, *pMix = nullptr, *pGain = nullptr, *pTpLimit = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GranularProcessor)
};
