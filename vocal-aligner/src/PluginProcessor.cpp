#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "ParamTable.h"

namespace
{
const va::PDef kParams[] = {
    { "tight",    "Tightness",     'f', 0.0f, 1.0f, 0.001f, 1.0f, 0.75f, "%" },
    { "maxShift", "Max Shift",     'f', 40.0f, 1000.0f, 1.0f, 0.5f, 300.0f, "ms" },
    { "pitchOn",  "Pitch Align",   'b', 0, 1, 1, 1, 0.0f, "" },
    { "pitchAmt", "Pitch Amount",  'f', 0.0f, 1.0f, 0.001f, 1.0f, 1.0f, "%" },
    { "autoAlign","Auto Align",    'b', 0, 1, 1, 1, 1.0f, "" },
    { "monitor",  "Monitor",       'c', 0, 2, 1, 1, 0.0f, "", "Aligned|Original|Guide" },
    { "gain",     "Output",        'f', -24.0f, 12.0f, 0.1f, 1.0f, 0.0f, "dB" },
    { "tpLimit",  "TP Limit",      'b', 0, 1, 1, 1, 0.0f, "" },
    { "bypass",   "Bypass",        'b', 0, 1, 1, 1, 0.0f, "" },
};

juce::File docsDir() { return juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("CMPLXTY Vocal Aligner"); }

std::vector<std::pair<float, float>> makePeaks (const VocalAlignerProcessor::Take& t, int bin)
{
    const int len = t.length;
    const int nCh = std::clamp (t.channels, 1, 2);
    std::vector<std::pair<float, float>> p ((size_t) ((len + bin - 1) / std::max (1, bin)));
    for (size_t b = 0; b < p.size(); ++b)
    {
        float lo = 0.0f, hi = 0.0f;
        const int s0 = (int) b * bin, s1 = std::min (len, (int) (b + 1) * bin);
        for (int c = 0; c < nCh; ++c)
        {
            if ((int) t.data[c].size() < s1) continue;
            const float* x = t.data[c].data();
            for (int i = s0; i < s1; ++i) { lo = std::min (lo, x[i]); hi = std::max (hi, x[i]); }
        }
        p[b] = { lo, hi };
    }
    return p;
}
} // namespace

struct AlignJob final : juce::Thread
{
    explicit AlignJob (VocalAlignerProcessor& p) : juce::Thread ("CMPLXTY Vocal Aligner align"), proc (p) {}
    void run() override { proc.runAlign(); }
    VocalAlignerProcessor& proc;
};

VocalAlignerProcessor::VocalAlignerProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)
                          .withInput  ("Guide (side-chain)", juce::AudioChannelSet::stereo(), false)),
      apvts (*this, &undoManager, "STATE", va::makeLayout (kParams))
{
    bypassParam = dynamic_cast<juce::AudioParameterBool*> (apvts.getParameter ("bypass"));
    presets.keepIds = { "monitor", "bypass", "tpLimit" };   // workflow & safety switches are not part of a preset
    auto g = [this] (const char* id) { return apvts.getRawParameterValue (id); };
    pTight = g ("tight"); pShift = g ("maxShift"); pPitchOn = g ("pitchOn"); pPitchAmt = g ("pitchAmt");
    pMonitor = g ("monitor"); pGain = g ("gain"); pAuto = g ("autoAlign"); pTpLimit = g ("tpLimit");
    setMessage ("Press CAPTURE and play the song (guide on the side-chain), or drop audio files here");
}

VocalAlignerProcessor::~VocalAlignerProcessor()
{
    cancel.store (true);
    if (worker) worker->stopThread (10000);
}

bool VocalAlignerProcessor::isBusesLayoutSupported (const BusesLayout& l) const
{
    const auto& out = l.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo()) return false;
    if (out != l.getMainInputChannelSet()) return false;
    if (l.inputBuses.size() > 1)
    {
        const auto& sc = l.inputBuses[1];
        if (! sc.isDisabled() && sc != juce::AudioChannelSet::mono() && sc != juce::AudioChannelSet::stereo()) return false;
    }
    return true;
}

void VocalAlignerProcessor::prepareToPlay (double sr, int maxBlock)
{
    sampleRate = sr > 0.0 ? sr : 48000.0;
    tpLimiter.prepare (sampleRate);
    setLatencySamples (tpLimiter.lookahead);
    bypass.prepare (sampleRate, maxBlock, juce::jmax (1, getMainBusNumOutputChannels()), tpLimiter.lookahead);
    { const juce::ScopedLock l (peakStore.lock); peakStore.bin = std::max (1, (int) std::lround (sampleRate / 100.0)); }
    gainSmooth = juce::Decibels::decibelsToGain (pGain->load());
    gainCoef = va::dsp::onePole (0.015, sampleRate);
    tpMixSmooth = pTpLimit->load() > 0.5f ? 1.0f : 0.0f;
    tpMixStep = (float) (1.0 / std::max (1.0, 0.005 * sampleRate));
    srcStep = (float) (1.0 / std::max (1.0, 0.005 * sampleRate));
    srcW[0] = 1.0f; srcW[1] = 0.0f; srcW[2] = 0.0f;
    srcPrimed = false;
    std::memset (lastTakeSamp, 0, sizeof (lastTakeSamp));
}

void VocalAlignerProcessor::setMessage (const juce::String& m) { const juce::SpinLock::ScopedLockType l (msgLock); message = m; }

VocalAlignerProcessor::Status VocalAlignerProcessor::status() const noexcept
{
    if (capturing.load()) return Status::capturing;
    if (aligning.load()) return Status::aligning;
    return takeLen[2].load() > 0 ? Status::ready : Status::idle;
}

void VocalAlignerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int n = buffer.getNumSamples();
    auto main = getBusBuffer (buffer, true, 0);
    const int nCh = main.getNumChannels();
    for (int c = getTotalNumInputChannels(); c < getTotalNumOutputChannels(); ++c) buffer.clear (c, 0, n);
    bypass.pushDry (buffer);
    const bool sc = getBusCount (true) > 1 && getBus (true, 1)->isEnabled() && getBus (true, 1)->getNumberOfChannels() > 0;
    scConnected.store (sc, std::memory_order_relaxed);

    float pk = 0.0f;
    for (int c = 0; c < nCh; ++c) pk = std::max (pk, main.getMagnitude (c, 0, n));
    level.store (std::max (pk, level.load (std::memory_order_relaxed) * 0.9f), std::memory_order_relaxed);

    bool playing = false; juce::int64 pos = -1;
    if (auto* ph = getPlayHead())
        if (auto info = ph->getPosition())
        {
            playing = info->getIsPlaying();
            if (auto t = info->getTimeInSamples()) pos = *t;
        }
    if (pos >= 0) playSec.store ((double) pos / sampleRate, std::memory_order_relaxed);

    const bool cap = capturing.load();
    if (cap && playing && pos >= 0)
    {
        const juce::SpinLock::ScopedTryLockType l (takeLock);
        if (l.isLocked())
        {
            auto write = [&] (Take& t, std::atomic<int>& len, const juce::AudioBuffer<float>& src)
            {
                const int scCh = std::clamp (src.getNumChannels(), 0, 2);
                if (t.data[0].empty() || scCh == 0) return;
                if (t.origin < 0) { t.origin = pos; t.channels = scCh; }
                const int capLen = (int) t.data[0].size();
                for (int i = 0; i < n; ++i)
                {
                    const juce::int64 idx = pos - t.origin + i;
                    if (idx < 0 || idx >= capLen) continue;
                    t.data[0][(size_t) idx] = src.getSample (0, i);
                    if (t.data[1].size() >= (size_t) capLen)
                        t.data[1][(size_t) idx] = (scCh >= 2) ? src.getSample (1, i) : src.getSample (0, i);
                    t.length = std::max (t.length, (int) idx + 1);
                }
                len.store (t.length, std::memory_order_relaxed);
            };
            if (armDub.load()) write (takes[1], takeLen[1], main);
            if (armGuide.load() && sc) { auto side = getBusBuffer (buffer, true, 1); write (takes[0], takeLen[0], side); }
        }
    }

    // Click-free playback crossfade (Live / Aligned / Guide), gain smoothing, and optional 8x TP ceiling.
    const int mon = (int) std::lround (pMonitor->load());
    const float gainTarget = juce::Decibels::decibelsToGain (pGain->load());
    const float tpTarget = pTpLimit->load() > 0.5f ? 1.0f : 0.0f;

    const juce::SpinLock::ScopedTryLockType playLock (takeLock);
    const bool haveLock = (! cap) && playLock.isLocked();
    const Take& tAl = takes[2];
    const Take& tGd = takes[0];

    auto readTake = [] (const Take& t, juce::int64 idx, float& outL, float& outR) noexcept -> bool
    {
        if (t.length <= 0 || idx < 0 || idx >= t.length) return false;
        outL = t.data[0][(size_t) idx];
        outR = (t.channels >= 2 && (int) t.data[1].size() > idx) ? t.data[1][(size_t) idx] : outL;
        return true;
    };

    for (int i = 0; i < n; ++i)
    {
        const float liveL = nCh > 0 ? main.getSample (0, i) : 0.0f;
        const float liveR = nCh > 1 ? main.getSample (1, i) : liveL;

        float alL = lastTakeSamp[0][0], alR = lastTakeSamp[0][1];
        float gdL = lastTakeSamp[1][0], gdR = lastTakeSamp[1][1];
        bool hasAl = false, hasGd = false;

        if (haveLock && playing && pos >= 0)
        {
            hasAl = readTake (tAl, pos - tAl.origin + i, alL, alR);
            hasGd = readTake (tGd, pos - tGd.origin + i, gdL, gdR);
            if (hasAl) { lastTakeSamp[0][0] = alL; lastTakeSamp[0][1] = alR; }
            if (hasGd) { lastTakeSamp[1][0] = gdL; lastTakeSamp[1][1] = gdR; }
        }

        const int fadeSamps = std::max (1, (int) std::lround (0.005 * sampleRate));
        int targetSrc = 0;
        if (! cap && playing && pos >= 0 && haveLock)
        {
            if (mon == 0 && hasAl && (pos - tAl.origin + i) < (tAl.length - fadeSamps)) targetSrc = 1;
            else if (mon == 2 && hasGd && (pos - tGd.origin + i) < (tGd.length - fadeSamps)) targetSrc = 2;
        }

        if (! srcPrimed)
        {
            srcW[0] = (targetSrc == 0) ? 1.0f : 0.0f;
            srcW[1] = (targetSrc == 1) ? 1.0f : 0.0f;
            srcW[2] = (targetSrc == 2) ? 1.0f : 0.0f;
            srcPrimed = true;
        }

        float outL = liveL, outR = liveR;
        const bool steady = (srcW[targetSrc] >= 1.0f - 1.0e-6f);
        if (steady)
        {
            if (targetSrc == 1) { outL = alL; outR = alR; }
            else if (targetSrc == 2) { outL = gdL; outR = gdR; }
        }
        else
        {
            float sum = 0.0f;
            float shaped[3];
            for (int k = 0; k < 3; ++k)
            {
                const float tg = (k == targetSrc) ? 1.0f : 0.0f;
                if (srcW[k] < tg) srcW[k] = std::min (tg, srcW[k] + srcStep);
                else if (srcW[k] > tg) srcW[k] = std::max (tg, srcW[k] - srcStep);
                shaped[k] = 0.5f - 0.5f * std::cos (va::dsp::kPi * srcW[k]);
                sum += shaped[k];
            }
            const float inv = sum > 1.0e-6f ? (1.0f / sum) : 1.0f;
            outL = (shaped[0] * liveL + shaped[1] * alL + shaped[2] * gdL) * inv;
            outR = (shaped[0] * liveR + shaped[1] * alR + shaped[2] * gdR) * inv;
        }

        if (std::fabs (gainTarget - gainSmooth) > 1.0e-7f)
            gainSmooth += gainCoef * (gainTarget - gainSmooth);
        else
            gainSmooth = gainTarget;

        if (gainSmooth != 1.0f) { outL *= gainSmooth; outR *= gainSmooth; }

        if (tpMixSmooth < tpTarget) tpMixSmooth = std::min (tpTarget, tpMixSmooth + tpMixStep);
        else if (tpMixSmooth > tpTarget) tpMixSmooth = std::max (tpTarget, tpMixSmooth - tpMixStep);

        tpLimiter.processStereo (outL, outR, tpMixSmooth);

        if (nCh > 0) main.setSample (0, i, outL);
        if (nCh > 1) main.setSample (1, i, outR);
    }

    bypass.mix (buffer, bypassParam->get());
}

// ---------------------------------------------------------------------------------------------------- capture / align
void VocalAlignerProcessor::startCapture()
{
    if (capturing.load()) return;
    cancelAlign();
    const bool sc = scConnected.load();
    const size_t cap = (size_t) (kMaxSeconds * sampleRate);
    Take fresh[2];
    fresh[1].data[0].assign (cap, 0.0f); fresh[1].data[1].assign (cap, 0.0f);
    fresh[1].channels = std::clamp (getMainBusNumInputChannels(), 1, 2);
    fresh[1].origin = -1; fresh[1].sr = sampleRate;
    if (sc)
    {
        fresh[0].data[0].assign (cap, 0.0f); fresh[0].data[1].assign (cap, 0.0f);
        fresh[0].channels = std::clamp (getBus (true, 1)->getNumberOfChannels(), 1, 2);
        fresh[0].origin = -1; fresh[0].sr = sampleRate;
    }
    Take old[3];
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        std::swap (takes[1], fresh[1]);
        if (sc) std::swap (takes[0], fresh[0]);
        std::swap (takes[2], old[2]);
        takeLen[1] = 0; if (sc) takeLen[0] = 0; takeLen[2] = 0;
    }
    armDub = true; armGuide = sc;
    capturing = true;
    setMessage (sc ? "Capturing dub + guide - play the part, then press STOP" : "Capturing the dub - play the part, then press STOP (no side-chain: load the guide as a file)");
    ++version;
}

void VocalAlignerProcessor::stopCapture()
{
    if (! capturing.load()) return;
    capturing = false;
    const bool which[2] = { armGuide.load(), armDub.load() };
    armGuide = false; armDub = false;
    auto& ps = peakStore;
    for (int w = 0; w < 2; ++w)
    {
        if (! which[w]) continue;
        Take t;
        { const juce::SpinLock::ScopedLockType l (takeLock); std::swap (t, takes[w]); }
        const size_t keep = (size_t) std::max (0, t.length);
        t.data[0].resize (keep); t.data[0].shrink_to_fit();
        if (t.channels >= 2) { t.data[1].resize (keep); t.data[1].shrink_to_fit(); }
        else { t.data[1].clear(); t.data[1].shrink_to_fit(); }
        if (t.length == 0) t.origin = 0;
        auto pk = makePeaks (t, ps.bin);
        { const juce::ScopedLock l (ps.lock); ps.peaks[w] = std::move (pk); ps.origin[w] = t.origin; }
        { const juce::SpinLock::ScopedLockType l (takeLock); std::swap (t, takes[w]); takeLen[w] = takes[w].length; }
    }
    ++version;
    if (! hasTake (Which::dub)) { setMessage ("Nothing captured - the host has to be playing while CAPTURE is on"); return; }
    if (! hasTake (Which::guide)) { setMessage ("Dub captured (" + juce::String (capturedSeconds (Which::dub), 1) + " s) - now load or drop the guide"); return; }
    if (pAuto->load() > 0.5f) startAlign();
    else setMessage ("Captured - press ALIGN");
}

void VocalAlignerProcessor::startAlign()
{
    if (capturing.load() || aligning.load()) return;
    if (! hasTake (Which::guide) || ! hasTake (Which::dub)) { setMessage ("Need both a guide and a dub take first"); return; }
    if (worker) worker->stopThread (10000);
    cancel = false; aligning = true; alignProgress = 0.0f;
    setMessage ("Aligning...");
    worker = std::make_unique<AlignJob> (*this);
    worker->startThread();
    ++version;
}

void VocalAlignerProcessor::cancelAlign()
{
    if (worker) { cancel = true; worker->stopThread (10000); worker.reset(); }
    aligning = false;
}

void VocalAlignerProcessor::runAlign()
{
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    std::vector<float> gMono, dCh[2];
    int dChCount = 1;
    juce::int64 gO = 0, dO = 0;
    int dLen = 0;
    double sr = 48000.0;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        const juce::int64 a = std::min (takes[0].origin, takes[1].origin);
        const juce::int64 b = std::max (takes[0].origin + takes[0].length, takes[1].origin + takes[1].length);
        const size_t total = (size_t) std::max<juce::int64> (0, b - a);
        gMono.assign (total, 0.0f);
        const juce::int64 gOff = takes[0].origin - a;
        if (takes[0].channels >= 2 && (int) takes[0].data[1].size() >= takes[0].length)
            for (int i = 0; i < takes[0].length; ++i) gMono[(size_t) (gOff + i)] = 0.5f * (takes[0].data[0][(size_t) i] + takes[0].data[1][(size_t) i]);
        else
            std::copy (takes[0].data[0].begin(), takes[0].data[0].begin() + takes[0].length, gMono.begin() + gOff);

        dChCount = (takes[1].channels >= 2 && (int) takes[1].data[1].size() >= takes[1].length) ? 2 : 1;
        for (int c = 0; c < dChCount; ++c)
        {
            dCh[c].assign (total, 0.0f);
            std::copy (takes[1].data[c].begin(), takes[1].data[c].begin() + takes[1].length, dCh[c].begin() + (takes[1].origin - a));
        }
        gO = a; dO = takes[1].origin - a; dLen = takes[1].length; sr = sampleRate;
    }
    va::dsp::Settings s;
    s.tightness = pTight->load(); s.maxShiftMs = pShift->load();
    s.pitchAmount = pPitchOn->load() > 0.5f ? pPitchAmt->load() : 0.0f;
    const float* dubPtrs[2] = { dCh[0].data(), dChCount >= 2 ? dCh[1].data() : nullptr };
    auto R = va::dsp::alignStereo (gMono.data(), (int) gMono.size(), dubPtrs, dChCount, (int) dCh[0].size(), sr, s, &cancel,
                                   [this] (float p) { alignProgress.store (p); });
    if (! R.ok || cancel.load())
    {
        aligning = false;
        setMessage (cancel.load() ? "Align cancelled" : "Could not align these takes (too short?)");
        ++version; return;
    }
    // the result replaces the dub over the dub's own captured range
    Take out;
    out.channels = R.numChannels;
    for (int c = 0; c < out.channels; ++c)
        out.data[c].assign (R.audio[c].begin() + dO, R.audio[c].begin() + dO + dLen);
    out.origin = gO + dO; out.length = dLen; out.sr = sr;
    double maxMove = 0.0;
    for (size_t i = 0; i < R.map.size(); ++i) maxMove = std::max (maxMove, std::fabs ((double) R.map[i] - (double) i) * 10.0);
    auto& ps = peakStore;
    auto pk = makePeaks (out, ps.bin);
    { const juce::ScopedLock l (ps.lock); ps.peaks[2] = std::move (pk); ps.origin[2] = out.origin; }
    { const juce::SpinLock::ScopedLockType l (takeLock); std::swap (takes[2], out); takeLen[2] = takes[2].length; }
    aligning = false; alignProgress = 1.0f;
    setMessage ("Aligned " + juce::String (dLen / sr, 1) + " s in " + juce::String ((juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0, 1)
                + " s - biggest move " + juce::String (juce::roundToInt (maxMove)) + " ms" + (s.pitchAmount > 0.0f ? ", pitch matched" : ""));
    ++version;
}

void VocalAlignerProcessor::clearTakes()
{
    if (capturing.load()) { capturing = false; armDub = false; armGuide = false; }
    cancelAlign();
    Take old[3];
    { const juce::SpinLock::ScopedLockType l (takeLock); for (int i = 0; i < 3; ++i) { std::swap (takes[i], old[i]); takeLen[i] = 0; } }
    auto& ps = peakStore;
    { const juce::ScopedLock l (ps.lock); for (auto& p : ps.peaks) p.clear(); }
    setMessage ("Cleared");
    ++version;
}

double VocalAlignerProcessor::capturedSeconds (Which w) const { return takeLen[(int) w].load() / sampleRate; }

juce::String VocalAlignerProcessor::loadFile (Which w, const juce::File& f)
{
    if (w == Which::aligned) return "Only the guide or the dub can be loaded";
    if (capturing.load()) return "Stop capturing first";
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
    if (r == nullptr) return "Can't read " + f.getFileName();
    if (r->lengthInSamples / r->sampleRate > kMaxSeconds) return f.getFileName() + " is longer than 5 minutes";
    const int len = (int) r->lengthInSamples, ch = (int) juce::jmax (1u, r->numChannels);
    juce::AudioBuffer<float> b (ch, len);
    r->read (&b, 0, len, 0, true, true);
    // preserve mono or stereo (downmix >2 ch to stereo), resampled with 4-point Hermite cubic to the session rate
    const int outCh = ch >= 2 ? 2 : 1;
    const double ratio = r->sampleRate / sampleRate;
    const bool sameRate = std::fabs (r->sampleRate - sampleRate) < 0.01;
    Take t; t.sr = sampleRate; t.channels = outCh;
    t.length = sameRate ? len : (int) std::floor (len / ratio);
    for (int c = 0; c < outCh; ++c)
    {
        t.data[c].assign ((size_t) t.length, 0.0f);
        const float* src = b.getReadPointer (c);
        if (sameRate)
            std::copy (src, src + t.length, t.data[c].begin());
        else
            for (int i = 0; i < t.length; ++i) t.data[c][(size_t) i] = va::dsp::readHermite (src, len, i * ratio);
    }
    // a file has no song position: it lines up with the other take (or the song start)
    const int other = w == Which::guide ? 1 : 0;
    { const juce::SpinLock::ScopedLockType l (takeLock); t.origin = takes[other].length > 0 ? takes[other].origin : 0; }
    cancelAlign();
    auto& ps = peakStore;
    auto pk = makePeaks (t, ps.bin);
    { const juce::ScopedLock l (ps.lock); ps.peaks[(int) w] = std::move (pk); ps.origin[(int) w] = t.origin; ps.peaks[2].clear(); }
    Take old, oldA;
    { const juce::SpinLock::ScopedLockType l (takeLock); std::swap (takes[(int) w], t); std::swap (takes[2], oldA); takeLen[(int) w] = takes[(int) w].length; takeLen[2] = 0; }
    setMessage ((w == Which::guide ? "Guide: " : "Dub: ") + f.getFileName());
    ++version;
    if (hasTake (Which::guide) && hasTake (Which::dub) && pAuto->load() > 0.5f) startAlign();
    return {};
}

juce::File VocalAlignerProcessor::exportFolder() const { return docsDir(); }

juce::File VocalAlignerProcessor::exportAligned (juce::String& error)
{
    std::vector<float> data[2]; int nCh = 1; juce::int64 origin = 0; double sr = sampleRate;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (takes[2].length <= 0) { error = "Nothing aligned yet"; return {}; }
        nCh = (takes[2].channels >= 2 && (int) takes[2].data[1].size() >= takes[2].length) ? 2 : 1;
        for (int c = 0; c < nCh; ++c)
            data[c].assign (takes[2].data[c].begin(), takes[2].data[c].begin() + takes[2].length);
        origin = takes[2].origin;
    }
    const auto dir = docsDir();
    if (! dir.createDirectory()) { error = "Can't create " + dir.getFullPathName(); return {}; }
    auto file = dir.getNonexistentChildFile ("Aligned dub " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H%M%S"), ".wav");
    std::unique_ptr<juce::OutputStream> os = std::make_unique<juce::FileOutputStream> (file);
    if (static_cast<juce::FileOutputStream*> (os.get())->failedToOpen()) { error = "Can't write " + file.getFullPathName(); return {}; }
    juce::WavAudioFormat wav;
    auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (sr).withNumChannels (nCh).withBitsPerSample (24));
    if (w == nullptr) { error = "Can't write a WAV file"; return {}; }
    // starts at the song's beginning, so it lines up when dropped at bar 1 (lead-in capped at 30 minutes)
    const juce::int64 lead = juce::jlimit<juce::int64> (0, (juce::int64) (1800.0 * sr), origin);
    std::vector<float> zeros (8192, 0.0f);
    const float* zp[2] = { zeros.data(), zeros.data() };
    for (juce::int64 done = 0; done < lead;)
    {
        const int k = (int) std::min<juce::int64> (8192, lead - done);
        w->writeFromFloatArrays (zp, nCh, k); done += k;
    }
    const float* ptrs[2] = { data[0].data(), nCh >= 2 ? data[1].data() : data[0].data() };
    if (! w->writeFromFloatArrays (ptrs, nCh, (int) data[0].size())) { error = "Write failed"; return {}; }
    w.reset();
    return file;
}

// ---------------------------------------------------------------------------------------------------- display
void VocalAlignerProcessor::overview (Which w, double t0, double t1, std::vector<std::pair<float, float>>& out) const
{
    const juce::ScopedLock l (peakStore.lock);
    const auto& pk = peakStore.peaks[(int) w];
    const int nb = (int) out.size();
    if (pk.empty() || nb <= 0 || t1 <= t0) { std::fill (out.begin(), out.end(), std::pair<float, float> { 0.0f, 0.0f }); return; }
    const double originSec = (double) peakStore.origin[(int) w] / sampleRate, binSec = (double) peakStore.bin / sampleRate;
    for (int i = 0; i < nb; ++i)
    {
        const double a = t0 + (t1 - t0) * i / nb, b = t0 + (t1 - t0) * (i + 1) / nb;
        const int j0 = std::max (0, (int) std::floor ((a - originSec) / binSec));
        const int j1 = std::min ((int) pk.size(), (int) std::ceil ((b - originSec) / binSec));
        float lo = 0.0f, hi = 0.0f;
        for (int j = j0; j < j1; ++j) { lo = std::min (lo, pk[(size_t) j].first); hi = std::max (hi, pk[(size_t) j].second); }
        out[(size_t) i] = { lo, hi };
    }
}

bool VocalAlignerProcessor::songRange (double& t0, double& t1) const
{
    const juce::ScopedLock l (peakStore.lock);
    bool any = false;
    for (int i = 0; i < 3; ++i)
    {
        if (peakStore.peaks[i].empty()) continue;
        const double a = (double) peakStore.origin[i] / sampleRate;
        const double b = a + (double) peakStore.peaks[i].size() * peakStore.bin / sampleRate;
        if (! any) { t0 = a; t1 = b; any = true; }
        else { t0 = std::min (t0, a); t1 = std::max (t1, b); }
    }
    return any;
}

void VocalAlignerProcessor::testSetTake (Which w, const std::vector<float>& data, juce::int64 origin, double sr)
{
    Take t; t.data[0] = data; t.channels = 1; t.length = (int) data.size(); t.origin = origin; t.sr = sr;
    auto& ps = peakStore;
    auto pk = makePeaks (t, ps.bin);
    { const juce::ScopedLock l (ps.lock); ps.peaks[(int) w] = std::move (pk); ps.origin[(int) w] = origin; }
    { const juce::SpinLock::ScopedLockType l (takeLock); std::swap (takes[(int) w], t); takeLen[(int) w] = takes[(int) w].length; }
    ++version;
}
void VocalAlignerProcessor::testSetTakeStereo (Which w, const std::vector<float>& left, const std::vector<float>& right, juce::int64 origin, double sr)
{
    const size_t n = std::min (left.size(), right.size());
    Take t;
    t.data[0].assign (left.begin(), left.begin() + (ptrdiff_t) n);
    t.data[1].assign (right.begin(), right.begin() + (ptrdiff_t) n);
    t.channels = 2; t.length = (int) n; t.origin = origin; t.sr = sr;
    auto& ps = peakStore;
    auto pk = makePeaks (t, ps.bin);
    { const juce::ScopedLock l (ps.lock); ps.peaks[(int) w] = std::move (pk); ps.origin[(int) w] = origin; }
    { const juce::SpinLock::ScopedLockType l (takeLock); std::swap (takes[(int) w], t); takeLen[(int) w] = takes[(int) w].length; }
    ++version;
}
bool VocalAlignerProcessor::testWaitAlign (int ms)
{
    const auto end = juce::Time::getMillisecondCounter() + (juce::uint32) ms;
    while (aligning.load() && juce::Time::getMillisecondCounter() < end) juce::Thread::sleep (10);
    return ! aligning.load() && takeLen[2].load() > 0;
}
std::vector<float> VocalAlignerProcessor::testAligned() const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    return { takes[2].data[0].begin(), takes[2].data[0].begin() + takes[2].length };
}
std::pair<std::vector<float>, std::vector<float>> VocalAlignerProcessor::testAlignedStereo() const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    std::vector<float> L (takes[2].data[0].begin(), takes[2].data[0].begin() + takes[2].length);
    std::vector<float> R = (takes[2].channels >= 2 && (int) takes[2].data[1].size() >= takes[2].length)
        ? std::vector<float> (takes[2].data[1].begin(), takes[2].data[1].begin() + takes[2].length)
        : L;
    return { std::move (L), std::move (R) };
}

// ---------------------------------------------------------------------------------------------------- state
// Layout: "VAL1" | uint32 xmlBytes | xml | 3 x (uint32 bytes | FLAC of the take, 1 or 2 channels).
juce::MemoryBlock VocalAlignerProcessor::encodeTake (const Take& t) const
{
    juce::MemoryBlock mb;
    if (t.length <= 0) return mb;
    const int nCh = (t.channels >= 2 && (int) t.data[1].size() >= t.length) ? 2 : 1;
    juce::FlacAudioFormat flac;
    std::unique_ptr<juce::OutputStream> os = std::make_unique<juce::MemoryOutputStream> (mb, false);
    auto w = flac.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (t.sr > 0 ? t.sr : sampleRate).withNumChannels (nCh).withBitsPerSample (24));
    if (w == nullptr) return {};
    const float* p[2] = { t.data[0].data(), nCh >= 2 ? t.data[1].data() : t.data[0].data() };
    w->writeFromFloatArrays (p, nCh, t.length);
    w.reset();
    return mb;
}

bool VocalAlignerProcessor::decodeTake (const juce::MemoryBlock& mb, Take& t) const
{
    if (mb.getSize() == 0) return false;
    juce::FlacAudioFormat flac;
    std::unique_ptr<juce::AudioFormatReader> r (flac.createReaderFor (new juce::MemoryInputStream (mb, false), true));
    if (r == nullptr || r->lengthInSamples <= 0 || r->lengthInSamples > (juce::int64) (kMaxSeconds * 192000.0)) return false;
    const int nCh = std::clamp ((int) r->numChannels, 1, 2);
    juce::AudioBuffer<float> b (nCh, (int) r->lengthInSamples);
    r->read (&b, 0, b.getNumSamples(), 0, true, nCh >= 2);
    t.channels = nCh;
    for (int c = 0; c < nCh; ++c)
        t.data[c].assign (b.getReadPointer (c), b.getReadPointer (c) + b.getNumSamples());
    t.length = b.getNumSamples(); t.sr = r->sampleRate;
    return true;
}

void VocalAlignerProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    juce::XmlElement xml ("VocalAlignerState");
    xml.setAttribute ("version", 1);
    xml.setAttribute ("presetName", presets.currentName()); xml.setAttribute ("presetUser", presets.currentIsUser());
    for (auto* prm : getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (prm))
            xml.setAttribute (r->paramID, (double) r->convertFrom0to1 (r->getValue()));
    if (uiWidth.load() > 0 && uiHeight.load() > 0) { xml.setAttribute ("uiW", uiWidth.load()); xml.setAttribute ("uiH", uiHeight.load()); }
    Take copy[3];
    if (! capturing.load())
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        for (int i = 0; i < 3; ++i)
        {
            copy[i].origin = takes[i].origin; copy[i].sr = takes[i].sr; copy[i].length = takes[i].length;
            copy[i].channels = (takes[i].channels >= 2 && (int) takes[i].data[1].size() >= takes[i].length) ? 2 : 1;
            const int len = std::max (0, takes[i].length);
            for (int c = 0; c < copy[i].channels; ++c)
                copy[i].data[c].assign (takes[i].data[c].begin(), takes[i].data[c].begin() + len);
        }
    }
    for (int i = 0; i < 3; ++i) xml.setAttribute ("origin" + juce::String (i), juce::String (copy[i].origin));
    const auto text = xml.toString (juce::XmlElement::TextFormat().singleLine().withoutHeader());
    juce::MemoryOutputStream out (dest, false);
    out.write ("VAL1", 4);
    out.writeInt ((int) text.getNumBytesAsUTF8());
    out.write (text.toRawUTF8(), text.getNumBytesAsUTF8());
    for (auto& t : copy) { const auto mb = encodeTake (t); out.writeInt ((int) mb.getSize()); out.write (mb.getData(), mb.getSize()); }
}

void VocalAlignerProcessor::setStateInformation (const void* data, int size)
{
    std::unique_ptr<juce::XmlElement> xml;
    Take loaded[3]; bool haveTakes = false;
    if (size >= 8 && std::memcmp (data, "VAL1", 4) == 0)
    {
        juce::MemoryInputStream in (data, (size_t) size, false);
        in.skipNextBytes (4);
        const int xb = in.readInt();
        if (xb <= 0 || xb > size) return;
        juce::MemoryBlock xm; in.readIntoMemoryBlock (xm, xb);
        xml = juce::parseXML (xm.toString());
        for (int i = 0; i < 3 && ! in.isExhausted(); ++i)
        {
            const int nb = in.readInt();
            if (nb < 0 || nb > in.getNumBytesRemaining()) break;
            juce::MemoryBlock mb; if (nb > 0) in.readIntoMemoryBlock (mb, nb);
            decodeTake (mb, loaded[i]);
        }
        haveTakes = true;
    }
    else xml = getXmlFromBinary (data, size);
    if (xml == nullptr || ! xml->hasTagName ("VocalAlignerState")) return;
    presets.setCurrent (xml->getStringAttribute ("presetName", "Init"), xml->getBoolAttribute ("presetUser", false));
    for (auto* prm : getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (prm))
            if (xml->hasAttribute (r->paramID))
                r->setValueNotifyingHost (r->convertTo0to1 ((float) xml->getDoubleAttribute (r->paramID)));
    const int w = xml->getIntAttribute ("uiW", 0), h = xml->getIntAttribute ("uiH", 0);
    if (w >= 300 && w <= 8000 && h >= 200 && h <= 6000) { uiWidth.store (w); uiHeight.store (h); }
    if (haveTakes)
    {
        if (capturing.load()) { capturing = false; armDub = false; armGuide = false; }
        cancelAlign();
        auto& ps = peakStore;
        for (int i = 0; i < 3; ++i)
        {
            loaded[i].origin = xml->getStringAttribute ("origin" + juce::String (i), "0").getLargeIntValue();
            auto pk = makePeaks (loaded[i], ps.bin);
            const juce::ScopedLock l (ps.lock); ps.peaks[i] = std::move (pk); ps.origin[i] = loaded[i].origin;
        }
        { const juce::SpinLock::ScopedLockType l (takeLock); for (int i = 0; i < 3; ++i) { std::swap (takes[i], loaded[i]); takeLen[i] = takes[i].length; } }
        if (takeLen[2].load() > 0) setMessage ("Aligned take restored (" + juce::String (capturedSeconds (Which::aligned), 1) + " s)");
        ++version;
    }
    juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<juce::AudioProcessorEditor> (getActiveEditor())]
                                     { if (safe != nullptr) if (auto* e = dynamic_cast<VocalAlignerEditor*> (safe.getComponent())) e->applySavedSize(); });
}

juce::AudioProcessorEditor* VocalAlignerProcessor::createEditor() { return new VocalAlignerEditor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new VocalAlignerProcessor(); }
