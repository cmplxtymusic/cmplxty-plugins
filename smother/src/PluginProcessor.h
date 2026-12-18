#pragma once
#include "Engine.h"
#include "Presets.h"
#include <juce_audio_utils/juce_audio_utils.h>

class SmotherProcessor final : public juce::AudioProcessor
{
  public:
    SmotherProcessor();
    void prepareToPlay(double, int) override;
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float> &, juce::MidiBuffer &) override;
    bool isBusesLayoutSupported(const BusesLayout &) const override;
    juce::AudioProcessorEditor *createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "CMPLXTY SMOTHER"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 2.5; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String &) override {}
    void getStateInformation(juce::MemoryBlock &) override;
    void setStateInformation(const void *, int) override;

    void set(const juce::String &, float);
    void factory(int);
    static int presetCount() { return smother::presetCount; }
    static juce::StringArray presetNames() { return smother::presetNameArray(); }

    smother::Pattern pattern() const;
    void setPattern(const smother::Pattern &);
    void addLane();
    void removeLane();
    bool loadSample(int lane, const juce::File &);
    bool loadSample(int lane, const float *data, int n, double sr, const juce::String &name = {});
    void clearSample(int lane);

    void setTestClock(double bpm, bool on);
    void setInternalPlay(bool on) noexcept;
    bool isInternalPlaying() const noexcept { return internalPlay.load(std::memory_order_relaxed); }
    void toggleInternalPlay() noexcept { setInternalPlay(!isInternalPlaying()); }
    double tempo() const noexcept { return bpm.load(); }
    int playStep(int lane) const noexcept
    {
        if (lane < 0 || lane >= smother::maxLanes)
            return -1;
        return steps[lane].load();
    }
    int allPlayStep() const noexcept { return allStep.load(); }

    enum class WavExportKind
    {
        Full = 0,
        KicksSnaresClaps,
        Tops,
        SingleLane
    };
    juce::File exportFolder() const;
    juce::String currentPresetTag() const;
    juce::String laneExportTag(const smother::Pattern &p, int lane) const;
    juce::File exportMidi(juce::String &err, int singleLane = -1) const;
    juce::File exportWav(juce::String &err, WavExportKind kind = WavExportKind::Full, int singleLane = -1);
    void renderPattern(juce::AudioBuffer<float> &out, double sr, double tempoBpm, int loops = 1);
    void renderPatternFiltered(juce::AudioBuffer<float> &out, double sr, double tempoBpm, int loops,
                               WavExportKind kind, int singleLane = -1, bool trimPdc = true);

    // Test hooks.
    void recordHits(bool on);
    std::vector<smother::Hit> lastHits() const;
    void setRenderMask(int lane, bool includeMaster);
    void fireLane(int lane, float vel);
    void setSleeveExtents(float lpFullHz, float hpFullHz) { engine.setSleeveExtents(lpFullHz, hpFullHz); }

    juce::AudioProcessorValueTreeState state;
    std::atomic<float> meter{ 0 }, reduction{ 0 };
    std::atomic<float> outPeakL{ 0 }, outPeakR{ 0 }, outRmsL{ 0 }, outRmsR{ 0 };
    std::atomic<float> distAutoGainDb{ 0 };
    void copyScope(std::array<float, smother::Engine::kScopeSize> &dst) const noexcept
    {
        const int w = scopeWriteIdx.load(std::memory_order_relaxed);
        for (int i = 0; i < smother::Engine::kScopeSize; ++i)
            dst[(size_t)i] = scopeSnap[(size_t)((w + i) & (smother::Engine::kScopeSize - 1))].load(std::memory_order_relaxed);
    }
    std::atomic<int> allStep{ -1 };
    std::array<std::atomic<int>, smother::maxLanes> steps{};
    std::atomic<double> bpm{ 120 };
    int lastPreset = 0;
    int selectedLane = 0, selectedSleeve = -1; // -1 none, -2 ALL sleeve (see selectedAll)
    int selectedAll = -1;
    juce::String statusMessage;

  private:
    static juce::AudioProcessorValueTreeState::ParameterLayout parameters();
    void writePattern(juce::ValueTree) const;
    void readPattern(const juce::ValueTree &);
    smother::Engine engine;
    smother::Pattern seq;
    mutable juce::SpinLock lock;
    std::array<std::atomic<float> *, smother::Count> values{};
    double internalPpq = 0, sampleRate = 48000;
    std::atomic<double> testBpm{ 120 };
    std::atomic<bool> testClock{ false };
    std::atomic<bool> internalPlay{ false };
    bool wasInternalPlaying = false;
    bool wasHostPlaying = false;
    uint32_t patternGen = 1, engineGen = 0;
    std::vector<float> monoScratch;
    std::array<std::atomic<float>, smother::Engine::kScopeSize> scopeSnap{};
    std::atomic<int> scopeWriteIdx{ 0 };
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SmotherProcessor)
};
