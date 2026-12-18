#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "AlignDSP.h"
#include "UpdateCheck.h"
#include "PresetKit.h"
#include "SmoothBypass.h"

// CMPLXTY Vocal Aligner v1.2.0 (multi-lane offline dub-to-guide timing + pitch workstation, stereo end-to-end):
//  - GUIDE lane + up to 16 scrollable DUB lanes, each with custom name, mute/solo, raw + aligned stereo audio,
//    interactive sync/warp anchor pins, and per-lane aligned WAV drag-out.
//  - Built-in internal playback (Play/Stop/Loop/scrub playhead) that works when the DAW is stopped and cleanly
//    hands back if the DAW transport starts rolling.
//  - Preserves 100% of v1.1.0 DSP quality: phase-locked stereo 4-point Hermite WSOLA, exact identity null,
//    5 ms click-free crossfades, constant 44-sample PDC, 15 Hz DC blockers, and optional 8x -1 dBTP limiter.
class VocalAlignerProcessor final : public juce::AudioProcessor
{
public:
    static constexpr int kBaseW = 1080, kBaseH = 680;
    static constexpr int kMaxDubLanes = 16;
    static constexpr const char* kShortName = "Vocal Aligner";
    static constexpr double kMaxSeconds = 300.0;   // longest take (5 minutes)

    VocalAlignerProcessor();
    ~VocalAlignerProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    // host bypass: a real parameter with a short, latency-matched crossfade (no click, no timing jump)
    void processBlockBypassed (juce::AudioBuffer<float>& b, juce::MidiBuffer& m) override { processBlock (b, m); }
    juce::AudioProcessorParameter* getBypassParameter() const override { return bypassParam; }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "CMPLXTY Vocal Aligner"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::UndoManager undoManager;
    juce::AudioProcessorValueTreeState apvts;
    pk::PresetManager presets { apvts, &undoManager, "CMPLXTY Vocal Aligner", va::upd::dataDir(), VA_VERSION_STRING };
    std::atomic<int> uiWidth { 0 }, uiHeight { 0 };

    // ---- takes & multi-lane model (message thread API) -------------------------------------------------------------------------
    enum class Which { guide = 0, dub = 1, aligned = 2 };
    enum class Status { idle, capturing, aligning, ready };
    struct Take
    {
        std::vector<float> data[2];
        int channels = 1;
        juce::int64 origin = 0;
        int length = 0;
        double sr = 0.0;
    };

    struct DubLane
    {
        juce::String name { "Dub 1" };
        Take dub;
        Take aligned;
        std::vector<va::dsp::SyncPoint> syncPoints;
        std::vector<float> lastMap;
        int lastHop = 480;
        juce::int64 mapOrigin = 0;
        double lastMaxMoveMs = 0.0;
        bool muted = false;
        bool soloed = false;
        bool aligning = false;
    };

    // Legacy single-lane convenience API (operates on Guide + activeDubIndex)
    void startCapture();                 // arms active dub (and guide if side-chain is connected)
    void stopCapture();                  // and aligns straight away if "Auto Align" is on and both takes exist
    bool isCapturing() const noexcept { return capturing.load(); }
    bool sidechainConnected() const noexcept { return scConnected.load(); }
    void startAlign();                   // aligns active dub lane
    void startAlignLane (int dubIdx);    // aligns a specific dub lane
    void startAlignAll();                // aligns all populated dub lanes
    void cancelAlign();
    void clearTakes();                   // clears guide + all dub lanes (resets to 1 empty dub lane)
    juce::String loadFile (Which, const juce::File&);
    juce::File exportAligned (juce::String& error); // exports active dub lane (song-start lead-in)
    juce::File exportFolder() const;

    // Multi-lane API
    int numDubLanes() const;
    int activeDub() const noexcept { return activeDubIndex.load(); }
    void setActiveDub (int idx);
    int addDubLane (const juce::String& name = {});
    bool removeDubLane (int idx);
    juce::String laneName (bool isGuide, int dubIdx = 0) const;
    void setLaneName (bool isGuide, int dubIdx, const juce::String& name);
    bool isLaneMuted (bool isGuide, int dubIdx = 0) const;
    bool isLaneSoloed (bool isGuide, int dubIdx = 0) const;
    void setLaneMuted (bool isGuide, int dubIdx, bool m);
    void setLaneSoloed (bool isGuide, int dubIdx, bool s);

    bool hasGuide() const;
    double guideSeconds() const;
    double guideOriginSec() const;
    bool dubLaneHasRaw (int dubIdx) const;
    bool dubLaneHasAligned (int dubIdx) const;
    bool anyDubLaneAligned() const;
    double dubLaneSeconds (int dubIdx, bool aligned) const;
    double dubLaneOriginSec (int dubIdx) const;
    double dubLaneMaxMoveMs (int dubIdx) const;
    bool dubLaneIsAligning (int dubIdx) const;

    juce::String loadGuideFile (const juce::File&);
    juce::String loadDubFile (int dubIdx, const juce::File&);
    void clearGuide();
    void clearDubLane (int dubIdx);

    // Per-lane export & drag-out (forDragOut = true writes beat-1 trimmed VocalAligner_<Name>_Aligned.wav)
    juce::File exportDubLaneAligned (int dubIdx, juce::String& error, bool forDragOut = false);
    juce::StringArray exportAllAlignedForDrag (juce::String& error);

    // Per-lane Sync / Warp anchor points (micro-adjustments)
    std::vector<va::dsp::SyncPoint> getSyncPoints (int dubIdx) const;
    double lookupDubTimeForOutput (int dubIdx, double outputRelSec) const;
    int addSyncPoint (int dubIdx, double dubTimeSec, double targetTimeSec, bool autoRealign = true);
    bool moveSyncPoint (int dubIdx, int pinIdx, double newTargetTimeSec, bool autoRealign = true);
    bool removeSyncPoint (int dubIdx, int pinIdx, bool autoRealign = true);
    void clearSyncPoints (int dubIdx, bool autoRealign = true);

    // Built-in playback (works when DAW is stopped; auto-disengages if host transport rolls)
    void setInternalPlaying (bool play);
    bool isInternalPlaying() const noexcept { return internalPlaying.load(); }
    void setInternalLoop (bool loop) noexcept { internalLoop.store (loop); }
    bool isInternalLoop() const noexcept { return internalLoop.load(); }
    void setInternalPlayheadSec (double sec);

    Status status() const noexcept;
    float progress() const noexcept { return alignProgress.load(); }
    double capturedSeconds (Which) const;
    float inputLevel() const noexcept { return level.load(); }
    bool hasTake (Which w) const;
    int contentVersion() const noexcept { return version.load(); }
    juce::String lastMessage() const { const juce::SpinLock::ScopedLockType l (msgLock); return message; }

    // overview of a take for the display: min/max per bin over [t0, t1) song seconds
    void overview (Which, double t0, double t1, std::vector<std::pair<float, float>>& out) const;
    void overviewGuide (double t0, double t1, std::vector<std::pair<float, float>>& out) const;
    void overviewDub (int dubIdx, bool aligned, double t0, double t1, std::vector<std::pair<float, float>>& out) const;
    bool songRange (double& t0, double& t1) const;   // union of all takes, in song seconds
    double playheadSeconds() const noexcept { return playSec.load(); }

    // test hooks
    void testSetTake (Which, const std::vector<float>& data, juce::int64 originSamples, double sr);
    void testSetTakeStereo (Which, const std::vector<float>& left, const std::vector<float>& right, juce::int64 originSamples, double sr);
    void testSetDubLane (int dubIdx, const std::vector<float>& left, const std::vector<float>& right, juce::int64 originSamples, double sr);
    bool testWaitAlign (int timeoutMs);
    std::vector<float> testAligned() const;
    std::vector<float> testAlignedLane (int dubIdx) const;
    std::pair<std::vector<float>, std::vector<float>> testAlignedStereo() const;

private:
    friend struct AlignJob;
    void setMessage (const juce::String&);
    void runAlign();
    bool alignSingleLane (int dubIdx, float progBase, float progSpan);
    void updateCachedRange();
    void refreshGuidePeaks (const Take& t);
    void refreshDubPeaks (int dubIdx, bool aligned, const Take& t);
    juce::String readAudioFileToTake (const juce::File& f, Take& out) const;
    juce::MemoryBlock encodeTake (const Take&) const;
    bool decodeTake (const juce::MemoryBlock&, Take&) const;

    double sampleRate = 48000.0;
    Take guideTake;
    juce::String guideName { "Guide" };
    bool guideMuted = false, guideSoloed = false;
    std::vector<DubLane> dubLanes;                 // size 1..kMaxDubLanes
    mutable juce::SpinLock takeLock;               // audio thread only ever try-locks it
    std::atomic<int> activeDubIndex { 0 };
    std::atomic<int> guideLen { 0 };
    std::atomic<int> anyAlignedCount { 0 };

    std::atomic<bool> capturing { false }, armGuide { false }, armDub { false }, scConnected { false };
    std::atomic<int> captureDubIdx { 0 };
    std::atomic<float> level { 0.0f }, alignProgress { 0.0f };
    std::atomic<double> playSec { 0.0 };
    std::atomic<int> version { 0 };
    std::atomic<bool> aligning { false }, cancel { false };
    std::atomic<int> alignTargetLane { -1 };       // >=0 single lane, -1 all populated lanes
    std::unique_ptr<juce::Thread> worker;
    mutable juce::SpinLock msgLock;
    juce::String message;
    std::atomic<float> *pTight = nullptr, *pShift = nullptr, *pPitchOn = nullptr, *pPitchAmt = nullptr,
                       *pMonitor = nullptr, *pGain = nullptr, *pAuto = nullptr, *pTpLimit = nullptr;

    // Built-in internal playback state
    std::atomic<bool> internalPlaying { false };
    std::atomic<bool> internalLoop { true };
    std::atomic<juce::int64> internalSeekSamples { -1 };
    std::atomic<juce::int64> cachedRangeStart { 0 }, cachedRangeEnd { 0 };
    juce::int64 internalPos = 0;
    float intFade = 0.0f;
    float intLastL = 0.0f, intLastR = 0.0f;
    float laneGainSmooth[1 + kMaxDubLanes] {};

    // real-time smoothing & safety ceiling
    float gainSmooth = 1.0f, gainCoef = 0.0014f;
    float tpMixSmooth = 0.0f, tpMixStep = 0.004f;
    float srcW[3] { 1.0f, 0.0f, 0.0f };   // 0=live, 1=aligned, 2=guide
    float srcStep = 0.00417f;             // 5 ms crossfade
    bool srcPrimed = false;
    float lastTakeSamp[2][2] {};          // [0=aligned, 1=guide][L/R] for click-free fade-out at boundaries
    va::dsp::TruePeakLimiter tpLimiter;

    // display overview (one min/max pair per 10 ms) - never touched by the audio thread
    struct DubPeakPair
    {
        std::vector<std::pair<float, float>> raw, aligned;
        juce::int64 rawOrigin = 0, alignedOrigin = 0;
    };
    struct PeakStore
    {
        juce::CriticalSection lock;
        std::vector<std::pair<float, float>> guide;
        juce::int64 guideOrigin = 0;
        std::vector<DubPeakPair> dubs;
        int bin = 480;
    };
    mutable PeakStore peakStore;

    juce::AudioParameterBool* bypassParam = nullptr;
    cmx::SmoothBypass bypass;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VocalAlignerProcessor)
};
