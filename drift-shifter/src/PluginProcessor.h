#pragma once
#include "SmoothBypass.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include "DriftDSP.h"
#include "OutputStage.h"
#include "PresetKit.h"
#include "UpdateCheck.h"

class DriftProcessor final : public juce::AudioProcessor
{
public:
    // editor window: a fixed-ratio, freely scalable window; the base size is what the layout is designed at
    static constexpr int kBaseW = 900, kBaseH = 590;

    DriftProcessor();
    ~DriftProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    // host bypass: a real parameter with a short, latency-matched crossfade (no click, no timing jump)
    void processBlockBypassed (juce::AudioBuffer<float>& b, juce::MidiBuffer& m) override { hostBypassed = true; processBlock (b, m); hostBypassed = false; }
    juce::AudioProcessorParameter* getBypassParameter() const override { return bypassParam; }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "CMPLXTY Drift"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.25; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::UndoManager undoManager;               // behind the editor's UNDO / REDO buttons (declared before apvts)
    juce::AudioProcessorValueTreeState apvts;
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    pk::PresetManager presets { apvts, &undoManager, "CMPLXTY Drift", df::upd::dataDir(), DF_VERSION_STRING };

    // the engine's lock-free sample taps feed the editor's spectrum display
    df::Engine& getEngine() noexcept { return engine; }
    std::atomic<int> heldNote { -1 };            // MIDI note currently driving keytrack (-1: none) - for the editor
    // saved with the preset (not host parameters): editor size in pixels (0 = default)
    std::atomic<int> uiWidth { 0 }, uiHeight { 0 };

private:
    df::Engine engine;
    struct Ptrs
    {
        std::atomic<float> *coarse, *fine, *shiftOn, *spread, *wide, *mix, *feedback, *keyOn, *keyAmt,
                           *lowBand, *highBand, *xoLow, *xoHigh, *slope, *soloLow, *soloMid, *soloHigh;
    } P {};

    juce::AudioParameterBool* bypassParam = nullptr;
    bool hostBypassed = false;   // set while the host calls processBlockBypassed
    std::atomic<float>* tpParam = nullptr;

    // 1.2.0 output path: output stage (bass mono, DC blockers, -1 dBTP look-ahead limiter) on the processed signal, blended
    // per sample with the latency-aligned dry input wherever the engine is in its true-wire state (neutral, mix 0, shift off),
    // and with the latency-aligned dry input again for host bypass. All three paths carry the same constant delay.
    df::out::OutputStage outStage;
    df::out::NeutralLimiter neutralLim;   // 1.2.0: TP limiter on the neutral / true-wire path (bit-exact below the ceiling)
    std::vector<float> limDry[2];
    std::vector<float> dryIn[2], dryDel[2];
    std::vector<double> dryTrace;
    std::vector<float> dRing[2];
    int dW = 0, lat = 0;
    float wireG = 1.0f, byG = 0.0f, fadeStep = 0.002f;
    bool fadePrimed = false;
    juce::AudioBuffer<float> stageBuf;
    cmx::SmoothBypass bypass;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DriftProcessor)
};
