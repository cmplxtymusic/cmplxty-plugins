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
juce::File dragDir() { return juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("CMPLXTY_VocalAligner_Drag"); }

juce::String sanitizeFilePart (const juce::String& raw)
{
    juce::String out;
    for (int i = 0; i < raw.length(); ++i)
    {
        const auto ch = raw[i];
        if (juce::CharacterFunctions::isLetterOrDigit (ch) || ch == '-' || ch == '_')
            out += ch;
        else if (juce::CharacterFunctions::isWhitespace (ch))
            out += '_';
    }
    out = out.trimCharactersAtStart ("_").trimCharactersAtEnd ("_");
    return out.isNotEmpty() ? out : juce::String ("Dub");
}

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

void renderOverviewFromPeaks (const std::vector<std::pair<float, float>>& pk, juce::int64 origin, int bin, double sr,
                              double t0, double t1, std::vector<std::pair<float, float>>& out)
{
    const int nb = (int) out.size();
    if (pk.empty() || nb <= 0 || t1 <= t0 || sr <= 0.0)
    {
        std::fill (out.begin(), out.end(), std::pair<float, float> { 0.0f, 0.0f });
        return;
    }
    const double originSec = (double) origin / sr;
    const double binSec = (double) std::max (1, bin) / sr;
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

    dubLanes.resize (1);
    dubLanes[0].name = "Dub 1";
    peakStore.dubs.resize (1);
    setMessage ("Load or drop Guide + Dub WAVs, or press CAPTURE while playing");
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
    intFade = 0.0f; intLastL = 0.0f; intLastR = 0.0f;
    for (float& g : laneGainSmooth) g = 1.0f;
}

void VocalAlignerProcessor::setMessage (const juce::String& m) { const juce::SpinLock::ScopedLockType l (msgLock); message = m; }

VocalAlignerProcessor::Status VocalAlignerProcessor::status() const noexcept
{
    if (capturing.load()) return Status::capturing;
    if (aligning.load()) return Status::aligning;
    return anyAlignedCount.load() > 0 ? Status::ready : Status::idle;
}

void VocalAlignerProcessor::updateCachedRange()
{
    juce::int64 rStart = 0, rEnd = 0;
    bool any = false;
    int alignedCnt = 0;
    auto acc = [&] (const Take& t)
    {
        if (t.length <= 0) return;
        const juce::int64 a = t.origin;
        const juce::int64 b = t.origin + t.length;
        if (! any) { rStart = a; rEnd = b; any = true; }
        else { rStart = std::min (rStart, a); rEnd = std::max (rEnd, b); }
    };
    const juce::SpinLock::ScopedLockType l (takeLock);
    guideLen.store (guideTake.length, std::memory_order_relaxed);
    acc (guideTake);
    for (const auto& lane : dubLanes)
    {
        acc (lane.dub);
        acc (lane.aligned);
        if (lane.aligned.length > 0) ++alignedCnt;
    }
    anyAlignedCount.store (alignedCnt, std::memory_order_relaxed);
    cachedRangeStart.store (any ? rStart : 0, std::memory_order_relaxed);
    cachedRangeEnd.store (any ? rEnd : 0, std::memory_order_relaxed);
}

void VocalAlignerProcessor::refreshGuidePeaks (const Take& t)
{
    const int bin = [&] { const juce::ScopedLock l (peakStore.lock); return peakStore.bin; }();
    auto pk = makePeaks (t, bin);
    const juce::ScopedLock l (peakStore.lock);
    peakStore.guide = std::move (pk);
    peakStore.guideOrigin = t.origin;
}

void VocalAlignerProcessor::refreshDubPeaks (int dubIdx, bool aligned, const Take& t)
{
    const int bin = [&] { const juce::ScopedLock l (peakStore.lock); return peakStore.bin; }();
    auto pk = makePeaks (t, bin);
    const juce::ScopedLock l (peakStore.lock);
    if (dubIdx < 0 || dubIdx >= (int) peakStore.dubs.size()) return;
    if (aligned) { peakStore.dubs[(size_t) dubIdx].aligned = std::move (pk); peakStore.dubs[(size_t) dubIdx].alignedOrigin = t.origin; }
    else         { peakStore.dubs[(size_t) dubIdx].raw = std::move (pk);     peakStore.dubs[(size_t) dubIdx].rawOrigin = t.origin; }
}

// ---------------------------------------------------------------------------------------------------- audio thread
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

    bool hostPlaying = false; juce::int64 hostPos = -1;
    if (auto* ph = getPlayHead())
        if (auto info = ph->getPosition())
        {
            hostPlaying = info->getIsPlaying();
            if (auto t = info->getTimeInSamples()) hostPos = *t;
        }

    // If host transport starts rolling, disengage internal playback cleanly so there is never double audio.
    if (hostPlaying && internalPlaying.load (std::memory_order_relaxed))
        internalPlaying.store (false, std::memory_order_relaxed);

    const bool cap = capturing.load (std::memory_order_relaxed);
    if (cap && hostPlaying && hostPos >= 0)
    {
        const juce::SpinLock::ScopedTryLockType l (takeLock);
        if (l.isLocked())
        {
            auto write = [&] (Take& t, const juce::AudioBuffer<float>& src)
            {
                const int scCh = std::clamp (src.getNumChannels(), 0, 2);
                if (t.data[0].empty() || scCh == 0) return;
                if (t.origin < 0) { t.origin = hostPos; t.channels = scCh; }
                const int capLen = (int) t.data[0].size();
                for (int i = 0; i < n; ++i)
                {
                    const juce::int64 idx = hostPos - t.origin + i;
                    if (idx < 0 || idx >= capLen) continue;
                    t.data[0][(size_t) idx] = src.getSample (0, i);
                    if (t.data[1].size() >= (size_t) capLen)
                        t.data[1][(size_t) idx] = (scCh >= 2) ? src.getSample (1, i) : src.getSample (0, i);
                    t.length = std::max (t.length, (int) idx + 1);
                }
            };
            const int dIdx = captureDubIdx.load (std::memory_order_relaxed);
            if (armDub.load (std::memory_order_relaxed) && dIdx >= 0 && dIdx < (int) dubLanes.size())
                write (dubLanes[(size_t) dIdx].dub, main);
            if (armGuide.load (std::memory_order_relaxed) && sc)
            {
                auto side = getBusBuffer (buffer, true, 1);
                write (guideTake, side);
                guideLen.store (guideTake.length, std::memory_order_relaxed);
            }
        }
    }

    const int mon = (int) std::lround (pMonitor->load());
    const float gainTarget = juce::Decibels::decibelsToGain (pGain->load());
    const float tpTarget = pTpLimit->load() > 0.5f ? 1.0f : 0.0f;

    const juce::SpinLock::ScopedTryLockType playLock (takeLock);
    const bool haveLock = (! cap) && playLock.isLocked();

    auto readTake = [] (const Take& t, juce::int64 idx, float& outL, float& outR) noexcept -> bool
    {
        if (t.length <= 0 || idx < 0 || idx >= t.length) return false;
        outL = t.data[0][(size_t) idx];
        outR = (t.channels >= 2 && (int) t.data[1].size() > idx) ? t.data[1][(size_t) idx] : outL;
        return true;
    };

    // Handle pending internal playhead seek
    const juce::int64 seekReq = internalSeekSamples.exchange (-1, std::memory_order_relaxed);
    if (seekReq >= 0) internalPos = seekReq;

    const juce::int64 rStart = cachedRangeStart.load (std::memory_order_relaxed);
    const juce::int64 rEnd   = cachedRangeEnd.load (std::memory_order_relaxed);
    bool intPlay = (! cap) && (! hostPlaying) && internalPlaying.load (std::memory_order_relaxed);
    if (intPlay && rEnd <= rStart)
    {
        internalPlaying.store (false, std::memory_order_relaxed);
        intPlay = false;
    }
    if (intPlay && (internalPos < rStart || internalPos >= rEnd))
        internalPos = rStart;

    if (hostPlaying && hostPos >= 0)
        playSec.store ((double) hostPos / sampleRate, std::memory_order_relaxed);
    else if (intPlay)
        playSec.store ((double) internalPos / sampleRate, std::memory_order_relaxed);

    const int nDubs = haveLock ? std::min (kMaxDubLanes, (int) dubLanes.size()) : 0;
    bool anySolo = false;
    if (haveLock)
    {
        if (guideSoloed) anySolo = true;
        for (int d = 0; d < nDubs; ++d)
            if (dubLanes[(size_t) d].soloed) { anySolo = true; break; }
    }

    const int fadeSamps = std::max (1, (int) std::lround (0.005 * sampleRate));

    for (int i = 0; i < n; ++i)
    {
        const float liveL = nCh > 0 ? main.getSample (0, i) : 0.0f;
        const float liveR = nCh > 1 ? main.getSample (1, i) : liveL;

        float outL = liveL, outR = liveR;

        if (intPlay || intFade > 1.0e-6f)
        {
            // Built-in internal playback path (DAW stopped)
            float mixL = intLastL, mixR = intLastR;
            if (intPlay && haveLock)
            {
                mixL = 0.0f; mixR = 0.0f;
                // Guide lane (slot 0)
                const bool gAud = anySolo ? (guideSoloed && ! guideMuted) : (! guideMuted);
                const float gTgt = gAud ? 1.0f : 0.0f;
                if (laneGainSmooth[0] < gTgt) laneGainSmooth[0] = std::min (gTgt, laneGainSmooth[0] + srcStep);
                else if (laneGainSmooth[0] > gTgt) laneGainSmooth[0] = std::max (gTgt, laneGainSmooth[0] - srcStep);
                if (laneGainSmooth[0] > 1.0e-6f)
                {
                    float gl = 0.0f, gr = 0.0f;
                    if (readTake (guideTake, internalPos - guideTake.origin, gl, gr))
                    {
                        mixL += gl * laneGainSmooth[0];
                        mixR += gr * laneGainSmooth[0];
                    }
                }
                // Dub lanes (slots 1..nDubs)
                for (int d = 0; d < nDubs; ++d)
                {
                    const auto& lane = dubLanes[(size_t) d];
                    bool dAud = false;
                    if (anySolo) dAud = lane.soloed && ! lane.muted;
                    else         dAud = (mon != 2) && ! lane.muted;
                    const float dTgt = dAud ? 1.0f : 0.0f;
                    float& sm = laneGainSmooth[1 + d];
                    if (sm < dTgt) sm = std::min (dTgt, sm + srcStep);
                    else if (sm > dTgt) sm = std::max (dTgt, sm - srcStep);
                    if (sm > 1.0e-6f)
                    {
                        const Take& srcTake = (mon != 1 && lane.aligned.length > 0) ? lane.aligned : lane.dub;
                        float dl = 0.0f, dr = 0.0f;
                        if (readTake (srcTake, internalPos - srcTake.origin, dl, dr))
                        {
                            mixL += dl * sm;
                            mixR += dr * sm;
                        }
                    }
                }
                intLastL = mixL; intLastR = mixR;

                ++internalPos;
                if (internalPos >= rEnd)
                {
                    if (internalLoop.load (std::memory_order_relaxed))
                    {
                        internalPos = rStart;
                    }
                    else
                    {
                        internalPlaying.store (false, std::memory_order_relaxed);
                        intPlay = false;
                        internalPos = rStart;
                    }
                }
            }

            const float fTgt = intPlay ? 1.0f : 0.0f;
            if (intFade < fTgt) intFade = std::min (fTgt, intFade + srcStep);
            else if (intFade > fTgt) intFade = std::max (fTgt, intFade - srcStep);
            const float w = 0.5f - 0.5f * std::cos (va::dsp::kPi * intFade);
            outL = liveL * (1.0f - w) + mixL * w;
            outR = liveR * (1.0f - w) + mixR * w;
            // keep host crossfade primed to live when internal playback stops
            srcW[0] = 1.0f; srcW[1] = 0.0f; srcW[2] = 0.0f; srcPrimed = true;
        }
        else
        {
            // Host transport playback path (exact 1.1.0 DSP parity!)
            float alL = lastTakeSamp[0][0], alR = lastTakeSamp[0][1];
            float gdL = lastTakeSamp[1][0], gdR = lastTakeSamp[1][1];
            bool hasAl = false, hasGd = false;
            bool alBeforeFadeEnd = false, gdBeforeFadeEnd = false;

            if (haveLock && hostPlaying && hostPos >= 0)
            {
                // Guide take
                const juce::int64 gIdx = hostPos - guideTake.origin + i;
                hasGd = readTake (guideTake, gIdx, gdL, gdR);
                if (hasGd)
                {
                    lastTakeSamp[1][0] = gdL; lastTakeSamp[1][1] = gdR;
                    gdBeforeFadeEnd = (gIdx < (guideTake.length - fadeSamps));
                }

                // Sum audible aligned dub lanes (bit-exact single lane when 1 dub lane is active & unmuted!)
                float sumL = 0.0f, sumR = 0.0f;
                for (int d = 0; d < nDubs; ++d)
                {
                    const auto& lane = dubLanes[(size_t) d];
                    const bool audible = anySolo ? (lane.soloed && ! lane.muted) : (! lane.muted);
                    if (! audible || lane.aligned.length <= 0) continue;
                    const juce::int64 aIdx = hostPos - lane.aligned.origin + i;
                    float dl = 0.0f, dr = 0.0f;
                    if (readTake (lane.aligned, aIdx, dl, dr))
                    {
                        sumL += dl; sumR += dr;
                        hasAl = true;
                        if (aIdx < (lane.aligned.length - fadeSamps)) alBeforeFadeEnd = true;
                    }
                }
                if (hasAl)
                {
                    alL = sumL; alR = sumR;
                    lastTakeSamp[0][0] = alL; lastTakeSamp[0][1] = alR;
                }
            }

            int targetSrc = 0;
            if (! cap && hostPlaying && hostPos >= 0 && haveLock)
            {
                if (mon == 0 && hasAl && alBeforeFadeEnd) targetSrc = 1;
                else if (mon == 2 && hasGd && gdBeforeFadeEnd) targetSrc = 2;
            }

            if (! srcPrimed)
            {
                srcW[0] = (targetSrc == 0) ? 1.0f : 0.0f;
                srcW[1] = (targetSrc == 1) ? 1.0f : 0.0f;
                srcW[2] = (targetSrc == 2) ? 1.0f : 0.0f;
                srcPrimed = true;
            }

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

    if (intPlay)
        playSec.store ((double) internalPos / sampleRate, std::memory_order_relaxed);

    bypass.mix (buffer, bypassParam->get());
}

// ---------------------------------------------------------------------------------------------------- built-in playback control
void VocalAlignerProcessor::setInternalPlaying (bool play)
{
    if (play)
    {
        if (capturing.load()) return;
        const juce::int64 rStart = cachedRangeStart.load();
        const juce::int64 rEnd   = cachedRangeEnd.load();
        if (rEnd <= rStart) { setMessage ("Load or capture audio first to play back"); return; }
        const double curSec = playSec.load();
        const juce::int64 curSamp = (juce::int64) std::llround (curSec * sampleRate);
        if (curSamp < rStart || curSamp >= rEnd)
            internalSeekSamples.store (rStart, std::memory_order_relaxed);
    }
    internalPlaying.store (play, std::memory_order_relaxed);
    ++version;
}

void VocalAlignerProcessor::setInternalPlayheadSec (double sec)
{
    const juce::int64 rStart = cachedRangeStart.load();
    const juce::int64 rEnd   = cachedRangeEnd.load();
    juce::int64 s = (juce::int64) std::llround (sec * sampleRate);
    if (rEnd > rStart) s = std::clamp (s, rStart, rEnd - 1);
    else s = std::max<juce::int64> (0, s);
    internalSeekSamples.store (s, std::memory_order_relaxed);
    playSec.store ((double) s / sampleRate, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------------------------------- multi-lane management
int VocalAlignerProcessor::numDubLanes() const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    return (int) dubLanes.size();
}

void VocalAlignerProcessor::setActiveDub (int idx)
{
    const int n = numDubLanes();
    if (n <= 0) return;
    activeDubIndex.store (std::clamp (idx, 0, n - 1));
    ++version;
}

int VocalAlignerProcessor::addDubLane (const juce::String& name)
{
    if (capturing.load()) return -1;
    cancelAlign();
    int newIdx = -1;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if ((int) dubLanes.size() >= kMaxDubLanes) return -1;
        DubLane lane;
        lane.name = name.trim().isNotEmpty() ? name.trim() : ("Dub " + juce::String ((int) dubLanes.size() + 1));
        dubLanes.push_back (std::move (lane));
        newIdx = (int) dubLanes.size() - 1;
    }
    {
        const juce::ScopedLock l (peakStore.lock);
        peakStore.dubs.resize ((size_t) (newIdx + 1));
    }
    activeDubIndex.store (newIdx);
    ++version;
    return newIdx;
}

bool VocalAlignerProcessor::removeDubLane (int idx)
{
    if (capturing.load()) return false;
    cancelAlign();
    int newCount = 0;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if ((int) dubLanes.size() <= 1 || idx < 0 || idx >= (int) dubLanes.size()) return false;
        dubLanes.erase (dubLanes.begin() + idx);
        newCount = (int) dubLanes.size();
    }
    {
        const juce::ScopedLock l (peakStore.lock);
        if (idx >= 0 && idx < (int) peakStore.dubs.size())
            peakStore.dubs.erase (peakStore.dubs.begin() + idx);
    }
    activeDubIndex.store (std::clamp (activeDubIndex.load(), 0, newCount - 1));
    updateCachedRange();
    ++version;
    return true;
}

juce::String VocalAlignerProcessor::laneName (bool isGuide, int dubIdx) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    if (isGuide) return guideName;
    if (dubIdx >= 0 && dubIdx < (int) dubLanes.size()) return dubLanes[(size_t) dubIdx].name;
    return {};
}

void VocalAlignerProcessor::setLaneName (bool isGuide, int dubIdx, const juce::String& name)
{
    const auto clean = name.trim().substring (0, 32);
    if (clean.isEmpty()) return;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (isGuide) guideName = clean;
        else if (dubIdx >= 0 && dubIdx < (int) dubLanes.size()) dubLanes[(size_t) dubIdx].name = clean;
    }
    ++version;
}

bool VocalAlignerProcessor::isLaneMuted (bool isGuide, int dubIdx) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    if (isGuide) return guideMuted;
    if (dubIdx >= 0 && dubIdx < (int) dubLanes.size()) return dubLanes[(size_t) dubIdx].muted;
    return false;
}

bool VocalAlignerProcessor::isLaneSoloed (bool isGuide, int dubIdx) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    if (isGuide) return guideSoloed;
    if (dubIdx >= 0 && dubIdx < (int) dubLanes.size()) return dubLanes[(size_t) dubIdx].soloed;
    return false;
}

void VocalAlignerProcessor::setLaneMuted (bool isGuide, int dubIdx, bool m)
{
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (isGuide) guideMuted = m;
        else if (dubIdx >= 0 && dubIdx < (int) dubLanes.size()) dubLanes[(size_t) dubIdx].muted = m;
    }
    ++version;
}

void VocalAlignerProcessor::setLaneSoloed (bool isGuide, int dubIdx, bool s)
{
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (isGuide) guideSoloed = s;
        else if (dubIdx >= 0 && dubIdx < (int) dubLanes.size()) dubLanes[(size_t) dubIdx].soloed = s;
    }
    ++version;
}

bool VocalAlignerProcessor::hasGuide() const { return guideLen.load() > 0; }
double VocalAlignerProcessor::guideSeconds() const { return guideLen.load() / sampleRate; }
double VocalAlignerProcessor::guideOriginSec() const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    return (double) guideTake.origin / sampleRate;
}

bool VocalAlignerProcessor::dubLaneHasRaw (int dubIdx) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    return dubIdx >= 0 && dubIdx < (int) dubLanes.size() && dubLanes[(size_t) dubIdx].dub.length > 0;
}

bool VocalAlignerProcessor::dubLaneHasAligned (int dubIdx) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    return dubIdx >= 0 && dubIdx < (int) dubLanes.size() && dubLanes[(size_t) dubIdx].aligned.length > 0;
}

bool VocalAlignerProcessor::anyDubLaneAligned() const { return anyAlignedCount.load() > 0; }

double VocalAlignerProcessor::dubLaneSeconds (int dubIdx, bool aligned) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return 0.0;
    const auto& t = aligned ? dubLanes[(size_t) dubIdx].aligned : dubLanes[(size_t) dubIdx].dub;
    return (double) t.length / sampleRate;
}

double VocalAlignerProcessor::dubLaneOriginSec (int dubIdx) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return 0.0;
    const auto& lane = dubLanes[(size_t) dubIdx];
    const auto& t = lane.aligned.length > 0 ? lane.aligned : lane.dub;
    return (double) t.origin / sampleRate;
}

double VocalAlignerProcessor::dubLaneMaxMoveMs (int dubIdx) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return 0.0;
    return dubLanes[(size_t) dubIdx].lastMaxMoveMs;
}

bool VocalAlignerProcessor::dubLaneIsAligning (int dubIdx) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return false;
    return dubLanes[(size_t) dubIdx].aligning;
}

// ---------------------------------------------------------------------------------------------------- capture / align
void VocalAlignerProcessor::startCapture()
{
    if (capturing.load()) return;
    internalPlaying.store (false);
    cancelAlign();
    const bool sc = scConnected.load();
    const size_t cap = (size_t) (kMaxSeconds * sampleRate);
    const int dIdx = std::clamp (activeDubIndex.load(), 0, std::max (0, numDubLanes() - 1));
    captureDubIdx.store (dIdx);

    Take freshDub, freshGuide, oldAligned;
    freshDub.data[0].assign (cap, 0.0f); freshDub.data[1].assign (cap, 0.0f);
    freshDub.channels = std::clamp (getMainBusNumInputChannels(), 1, 2);
    freshDub.origin = -1; freshDub.sr = sampleRate;
    if (sc)
    {
        freshGuide.data[0].assign (cap, 0.0f); freshGuide.data[1].assign (cap, 0.0f);
        freshGuide.channels = std::clamp (getBus (true, 1)->getNumberOfChannels(), 1, 2);
        freshGuide.origin = -1; freshGuide.sr = sampleRate;
    }
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dIdx < (int) dubLanes.size())
        {
            std::swap (dubLanes[(size_t) dIdx].dub, freshDub);
            std::swap (dubLanes[(size_t) dIdx].aligned, oldAligned);
            dubLanes[(size_t) dIdx].syncPoints.clear();
            dubLanes[(size_t) dIdx].lastMap.clear();
            dubLanes[(size_t) dIdx].lastMaxMoveMs = 0.0;
        }
        if (sc) { std::swap (guideTake, freshGuide); guideLen = 0; }
    }
    armDub = true; armGuide = sc;
    capturing = true;
    setMessage (sc ? "Capturing dub + guide - play the part, then press STOP" : "Capturing dub - play the part, then press STOP (or drop Guide WAV)");
    ++version;
}

void VocalAlignerProcessor::stopCapture()
{
    if (! capturing.load()) return;
    capturing = false;
    const bool capG = armGuide.load(), capD = armDub.load();
    armGuide = false; armDub = false;
    const int dIdx = captureDubIdx.load();

    auto trimTake = [] (Take& t)
    {
        const size_t keep = (size_t) std::max (0, t.length);
        t.data[0].resize (keep); t.data[0].shrink_to_fit();
        if (t.channels >= 2) { t.data[1].resize (keep); t.data[1].shrink_to_fit(); }
        else { t.data[1].clear(); t.data[1].shrink_to_fit(); }
        if (t.length == 0) t.origin = 0;
    };

    if (capG)
    {
        Take t;
        { const juce::SpinLock::ScopedLockType l (takeLock); std::swap (t, guideTake); }
        trimTake (t);
        refreshGuidePeaks (t);
        { const juce::SpinLock::ScopedLockType l (takeLock); std::swap (t, guideTake); }
    }
    if (capD)
    {
        Take t;
        {
            const juce::SpinLock::ScopedLockType l (takeLock);
            if (dIdx >= 0 && dIdx < (int) dubLanes.size()) std::swap (t, dubLanes[(size_t) dIdx].dub);
        }
        trimTake (t);
        refreshDubPeaks (dIdx, false, t);
        {
            const juce::SpinLock::ScopedLockType l (takeLock);
            if (dIdx >= 0 && dIdx < (int) dubLanes.size()) std::swap (t, dubLanes[(size_t) dIdx].dub);
        }
    }
    updateCachedRange();
    ++version;
    if (! dubLaneHasRaw (dIdx)) { setMessage ("Nothing captured - the host has to be playing while CAPTURE is on"); return; }
    if (! hasGuide()) { setMessage ("Dub captured (" + juce::String (dubLaneSeconds (dIdx, false), 1) + " s) - now load or drop the guide"); return; }
    if (pAuto->load() > 0.5f) startAlignLane (dIdx);
    else setMessage ("Captured - press ALIGN");
}

void VocalAlignerProcessor::startAlign() { startAlignLane (activeDubIndex.load()); }

void VocalAlignerProcessor::startAlignLane (int dubIdx)
{
    if (capturing.load()) return;
    if (! hasGuide() || ! dubLaneHasRaw (dubIdx)) { setMessage ("Need both a guide and a dub take first"); return; }
    if (worker) { cancel = true; worker->stopThread (10000); worker.reset(); }
    cancel = false; aligning = true; alignProgress = 0.0f;
    alignTargetLane.store (dubIdx);
    setMessage ("Aligning " + laneName (false, dubIdx) + "...");
    worker = std::make_unique<AlignJob> (*this);
    worker->startThread();
    ++version;
}

void VocalAlignerProcessor::startAlignAll()
{
    if (capturing.load()) return;
    if (! hasGuide()) { setMessage ("Load or capture a Guide take first"); return; }
    bool anyDub = false;
    const int n = numDubLanes();
    for (int i = 0; i < n; ++i) if (dubLaneHasRaw (i)) { anyDub = true; break; }
    if (! anyDub) { setMessage ("Load or capture at least one Dub take first"); return; }
    if (worker) { cancel = true; worker->stopThread (10000); worker.reset(); }
    cancel = false; aligning = true; alignProgress = 0.0f;
    alignTargetLane.store (-1);
    setMessage ("Aligning all dub lanes...");
    worker = std::make_unique<AlignJob> (*this);
    worker->startThread();
    ++version;
}

void VocalAlignerProcessor::cancelAlign()
{
    if (worker) { cancel = true; worker->stopThread (10000); worker.reset(); }
    aligning = false;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        for (auto& lane : dubLanes) lane.aligning = false;
    }
}

bool VocalAlignerProcessor::alignSingleLane (int dubIdx, float progBase, float progSpan)
{
    std::vector<float> gMono, dCh[2];
    std::vector<va::dsp::SyncPoint> pins;
    int dChCount = 1;
    juce::int64 gO = 0, dO = 0;
    int dLen = 0;
    double sr = 48000.0;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return false;
        auto& lane = dubLanes[(size_t) dubIdx];
        if (guideTake.length <= 0 || lane.dub.length <= 0) return false;
        lane.aligning = true;

        const juce::int64 a = std::min (guideTake.origin, lane.dub.origin);
        const juce::int64 b = std::max (guideTake.origin + guideTake.length, lane.dub.origin + lane.dub.length);
        const size_t total = (size_t) std::max<juce::int64> (0, b - a);
        gMono.assign (total, 0.0f);
        const juce::int64 gOff = guideTake.origin - a;
        if (guideTake.channels >= 2 && (int) guideTake.data[1].size() >= guideTake.length)
            for (int i = 0; i < guideTake.length; ++i) gMono[(size_t) (gOff + i)] = 0.5f * (guideTake.data[0][(size_t) i] + guideTake.data[1][(size_t) i]);
        else
            std::copy (guideTake.data[0].begin(), guideTake.data[0].begin() + guideTake.length, gMono.begin() + gOff);

        dChCount = (lane.dub.channels >= 2 && (int) lane.dub.data[1].size() >= lane.dub.length) ? 2 : 1;
        for (int c = 0; c < dChCount; ++c)
        {
            dCh[c].assign (total, 0.0f);
            std::copy (lane.dub.data[c].begin(), lane.dub.data[c].begin() + lane.dub.length, dCh[c].begin() + (lane.dub.origin - a));
        }
        gO = a; dO = lane.dub.origin - a; dLen = lane.dub.length; sr = sampleRate;
        // Convert lane-relative sync points (seconds from dub start) into alignment-window seconds
        const double dOffSec = (double) dO / sr;
        pins.reserve (lane.syncPoints.size());
        for (const auto& sp : lane.syncPoints)
            pins.push_back ({ sp.dubTimeSec + dOffSec, sp.targetTimeSec + dOffSec });
    }

    va::dsp::Settings s;
    s.tightness = pTight->load(); s.maxShiftMs = pShift->load();
    s.pitchAmount = pPitchOn->load() > 0.5f ? pPitchAmt->load() : 0.0f;
    s.syncPoints = std::move (pins);

    const float* dubPtrs[2] = { dCh[0].data(), dChCount >= 2 ? dCh[1].data() : nullptr };
    auto R = va::dsp::alignStereo (gMono.data(), (int) gMono.size(), dubPtrs, dChCount, (int) dCh[0].size(), sr, s, &cancel,
                                   [this, progBase, progSpan] (float p) { alignProgress.store (progBase + progSpan * p); });
    if (! R.ok || cancel.load())
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dubIdx >= 0 && dubIdx < (int) dubLanes.size()) dubLanes[(size_t) dubIdx].aligning = false;
        return false;
    }

    Take out;
    out.channels = R.numChannels;
    for (int c = 0; c < out.channels; ++c)
        out.data[c].assign (R.audio[c].begin() + dO, R.audio[c].begin() + dO + dLen);
    out.origin = gO + dO; out.length = dLen; out.sr = sr;

    double maxMove = 0.0;
    for (size_t i = 0; i < R.map.size(); ++i)
        maxMove = std::max (maxMove, std::fabs ((double) R.map[i] - (double) i) * 10.0);

    refreshDubPeaks (dubIdx, true, out);
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dubIdx >= 0 && dubIdx < (int) dubLanes.size())
        {
            auto& lane = dubLanes[(size_t) dubIdx];
            std::swap (lane.aligned, out);
            lane.lastMap = std::move (R.map);
            lane.lastHop = R.hop;
            lane.mapOrigin = gO;
            lane.lastMaxMoveMs = maxMove;
            lane.aligning = false;
        }
    }
    updateCachedRange();
    ++version;
    return true;
}

void VocalAlignerProcessor::runAlign()
{
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    const int target = alignTargetLane.load();
    std::vector<int> list;
    if (target >= 0)
    {
        list.push_back (target);
    }
    else
    {
        const int n = numDubLanes();
        for (int i = 0; i < n; ++i)
            if (dubLaneHasRaw (i)) list.push_back (i);
    }

    int okCount = 0;
    double biggestMove = 0.0;
    double totalSec = 0.0;
    const float span = list.empty() ? 1.0f : (1.0f / (float) list.size());
    for (size_t idx = 0; idx < list.size(); ++idx)
    {
        if (cancel.load()) break;
        const int dIdx = list[idx];
        if (alignSingleLane (dIdx, (float) idx * span, span))
        {
            ++okCount;
            biggestMove = std::max (biggestMove, dubLaneMaxMoveMs (dIdx));
            totalSec += dubLaneSeconds (dIdx, true);
        }
    }

    aligning = false;
    if (cancel.load())
    {
        setMessage ("Align cancelled");
    }
    else if (okCount == 0)
    {
        setMessage ("Could not align these takes (too short?)");
    }
    else if (list.size() == 1)
    {
        const bool pitched = pPitchOn->load() > 0.5f && pPitchAmt->load() > 0.001f;
        setMessage ("Aligned " + laneName (false, list[0]) + " (" + juce::String (totalSec, 1) + " s in "
                    + juce::String ((juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0, 1)
                    + " s - max " + juce::String (juce::roundToInt (biggestMove)) + " ms" + (pitched ? ", pitch" : "") + ")");
    }
    else
    {
        setMessage ("Aligned " + juce::String (okCount) + " dub lanes in "
                    + juce::String ((juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0, 1)
                    + " s (max " + juce::String (juce::roundToInt (biggestMove)) + " ms)");
    }
    alignProgress = okCount > 0 ? 1.0f : 0.0f;
    ++version;
}

void VocalAlignerProcessor::clearTakes()
{
    if (capturing.load()) { capturing = false; armDub = false; armGuide = false; }
    internalPlaying.store (false);
    cancelAlign();
    Take oldG;
    std::vector<DubLane> oldD;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        std::swap (guideTake, oldG);
        std::swap (dubLanes, oldD);
        dubLanes.resize (1);
        dubLanes[0].name = "Dub 1";
        guideName = "Guide";
        guideMuted = false; guideSoloed = false;
    }
    {
        const juce::ScopedLock l (peakStore.lock);
        peakStore.guide.clear(); peakStore.guideOrigin = 0;
        peakStore.dubs.clear(); peakStore.dubs.resize (1);
    }
    activeDubIndex.store (0);
    updateCachedRange();
    setMessage ("Cleared");
    ++version;
}

void VocalAlignerProcessor::clearGuide()
{
    if (capturing.load()) return;
    internalPlaying.store (false);
    cancelAlign();
    Take oldG;
    { const juce::SpinLock::ScopedLockType l (takeLock); std::swap (guideTake, oldG); }
    { const juce::ScopedLock l (peakStore.lock); peakStore.guide.clear(); peakStore.guideOrigin = 0; }
    updateCachedRange();
    setMessage ("Guide cleared");
    ++version;
}

void VocalAlignerProcessor::clearDubLane (int dubIdx)
{
    if (capturing.load()) return;
    cancelAlign();
    Take oldD, oldA;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return;
        std::swap (dubLanes[(size_t) dubIdx].dub, oldD);
        std::swap (dubLanes[(size_t) dubIdx].aligned, oldA);
        dubLanes[(size_t) dubIdx].syncPoints.clear();
        dubLanes[(size_t) dubIdx].lastMap.clear();
        dubLanes[(size_t) dubIdx].lastMaxMoveMs = 0.0;
    }
    {
        const juce::ScopedLock l (peakStore.lock);
        if (dubIdx >= 0 && dubIdx < (int) peakStore.dubs.size())
        {
            peakStore.dubs[(size_t) dubIdx].raw.clear();
            peakStore.dubs[(size_t) dubIdx].aligned.clear();
        }
    }
    updateCachedRange();
    setMessage (laneName (false, dubIdx) + " cleared");
    ++version;
}

// ---------------------------------------------------------------------------------------------------- sync points
std::vector<va::dsp::SyncPoint> VocalAlignerProcessor::getSyncPoints (int dubIdx) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return {};
    return dubLanes[(size_t) dubIdx].syncPoints;
}

double VocalAlignerProcessor::lookupDubTimeForOutput (int dubIdx, double outputRelSec) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return outputRelSec;
    const auto& lane = dubLanes[(size_t) dubIdx];
    const double maxSec = (double) lane.dub.length / sampleRate;
    if (lane.lastMap.size() < 2 || lane.lastHop <= 0)
        return std::clamp (outputRelSec, 0.0, maxSec);

    const double dOffSec = (double) (lane.dub.origin - lane.mapOrigin) / sampleRate;
    const double winSec = outputRelSec + dOffSec;
    const double fpos = winSec * sampleRate / (double) lane.lastHop;
    const int N = (int) lane.lastMap.size();
    const int i = std::clamp ((int) std::floor (fpos), 0, N - 2);
    const double fr = std::clamp (fpos - (double) i, 0.0, 1.0);
    const double dubFrame = (1.0 - fr) * (double) lane.lastMap[(size_t) i] + fr * (double) lane.lastMap[(size_t) (i + 1)];
    const double dubWinSec = dubFrame * (double) lane.lastHop / sampleRate;
    return std::clamp (dubWinSec - dOffSec, 0.0, maxSec);
}

int VocalAlignerProcessor::addSyncPoint (int dubIdx, double dubTimeSec, double targetTimeSec, bool autoRealign)
{
    int insertedIdx = -1;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return -1;
        auto& lane = dubLanes[(size_t) dubIdx];
        const double maxSec = std::max (0.01, (double) lane.dub.length / sampleRate);
        va::dsp::SyncPoint sp;
        sp.dubTimeSec    = std::clamp (dubTimeSec, 0.0, maxSec);
        sp.targetTimeSec = std::clamp (targetTimeSec, 0.0, maxSec);
        // Prevent placing directly on top of an existing pin (within 15 ms)
        for (const auto& ex : lane.syncPoints)
            if (std::fabs (ex.targetTimeSec - sp.targetTimeSec) < 0.015) return -1;
        lane.syncPoints.push_back (sp);
        std::sort (lane.syncPoints.begin(), lane.syncPoints.end(),
                   [] (const va::dsp::SyncPoint& a, const va::dsp::SyncPoint& b) { return a.targetTimeSec < b.targetTimeSec; });
        for (int i = 0; i < (int) lane.syncPoints.size(); ++i)
            if (std::fabs (lane.syncPoints[(size_t) i].targetTimeSec - sp.targetTimeSec) < 1e-9) { insertedIdx = i; break; }
    }
    ++version;
    if (autoRealign && hasGuide() && dubLaneHasRaw (dubIdx)) startAlignLane (dubIdx);
    return insertedIdx;
}

bool VocalAlignerProcessor::moveSyncPoint (int dubIdx, int pinIdx, double newTargetTimeSec, bool autoRealign)
{
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return false;
        auto& lane = dubLanes[(size_t) dubIdx];
        if (pinIdx < 0 || pinIdx >= (int) lane.syncPoints.size()) return false;
        const double maxSec = std::max (0.01, (double) lane.dub.length / sampleRate);
        const double lo = pinIdx > 0 ? (lane.syncPoints[(size_t) (pinIdx - 1)].targetTimeSec + 0.02) : 0.0;
        const double hi = pinIdx + 1 < (int) lane.syncPoints.size() ? (lane.syncPoints[(size_t) (pinIdx + 1)].targetTimeSec - 0.02) : maxSec;
        const double clamped = std::clamp (newTargetTimeSec, lo, std::max (lo, hi));
        lane.syncPoints[(size_t) pinIdx].targetTimeSec = clamped;
    }
    ++version;
    if (autoRealign && hasGuide() && dubLaneHasRaw (dubIdx)) startAlignLane (dubIdx);
    return true;
}

bool VocalAlignerProcessor::removeSyncPoint (int dubIdx, int pinIdx, bool autoRealign)
{
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return false;
        auto& lane = dubLanes[(size_t) dubIdx];
        if (pinIdx < 0 || pinIdx >= (int) lane.syncPoints.size()) return false;
        lane.syncPoints.erase (lane.syncPoints.begin() + pinIdx);
    }
    ++version;
    if (autoRealign && hasGuide() && dubLaneHasRaw (dubIdx)) startAlignLane (dubIdx);
    return true;
}

void VocalAlignerProcessor::clearSyncPoints (int dubIdx, bool autoRealign)
{
    bool hadAny = false;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return;
        hadAny = ! dubLanes[(size_t) dubIdx].syncPoints.empty();
        dubLanes[(size_t) dubIdx].syncPoints.clear();
    }
    if (! hadAny) return;
    ++version;
    if (autoRealign && hasGuide() && dubLaneHasRaw (dubIdx)) startAlignLane (dubIdx);
}

// ---------------------------------------------------------------------------------------------------- legacy Which helpers & file loading
bool VocalAlignerProcessor::hasTake (Which w) const
{
    if (w == Which::guide) return hasGuide();
    const int dIdx = activeDubIndex.load();
    return w == Which::dub ? dubLaneHasRaw (dIdx) : dubLaneHasAligned (dIdx);
}

double VocalAlignerProcessor::capturedSeconds (Which w) const
{
    if (w == Which::guide) return guideSeconds();
    const int dIdx = activeDubIndex.load();
    return dubLaneSeconds (dIdx, w == Which::aligned);
}

juce::String VocalAlignerProcessor::readAudioFileToTake (const juce::File& f, Take& t) const
{
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
    if (r == nullptr) return "Can't read " + f.getFileName();
    if (r->lengthInSamples / r->sampleRate > kMaxSeconds) return f.getFileName() + " is longer than 5 minutes";
    const int len = (int) r->lengthInSamples, ch = (int) juce::jmax (1u, r->numChannels);
    juce::AudioBuffer<float> b (ch, len);
    r->read (&b, 0, len, 0, true, true);
    const int outCh = ch >= 2 ? 2 : 1;
    const double ratio = r->sampleRate / sampleRate;
    const bool sameRate = std::fabs (r->sampleRate - sampleRate) < 0.01;
    t = Take{};
    t.sr = sampleRate; t.channels = outCh;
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
    return {};
}

juce::String VocalAlignerProcessor::loadGuideFile (const juce::File& f)
{
    if (capturing.load()) return "Stop capturing first";
    Take t;
    const auto err = readAudioFileToTake (f, t);
    if (err.isNotEmpty()) return err;
    cancelAlign();
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        t.origin = (! dubLanes.empty() && dubLanes[0].dub.length > 0) ? dubLanes[0].dub.origin : 0;
        std::swap (guideTake, t);
    }
    refreshGuidePeaks ([&] { const juce::SpinLock::ScopedLockType l (takeLock); return guideTake; }());
    updateCachedRange();
    setMessage ("Guide: " + f.getFileName());
    ++version;
    if (pAuto->load() > 0.5f)
    {
        bool anyDub = false;
        for (int i = 0; i < numDubLanes(); ++i) if (dubLaneHasRaw (i)) { anyDub = true; break; }
        if (anyDub) startAlignAll();
    }
    return {};
}

juce::String VocalAlignerProcessor::loadDubFile (int dubIdx, const juce::File& f)
{
    if (capturing.load()) return "Stop capturing first";
    Take t;
    const auto err = readAudioFileToTake (f, t);
    if (err.isNotEmpty()) return err;
    cancelAlign();
    Take oldA;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return "Invalid dub lane";
        t.origin = guideTake.length > 0 ? guideTake.origin : 0;
        std::swap (dubLanes[(size_t) dubIdx].dub, t);
        std::swap (dubLanes[(size_t) dubIdx].aligned, oldA);
        dubLanes[(size_t) dubIdx].syncPoints.clear();
        dubLanes[(size_t) dubIdx].lastMap.clear();
        dubLanes[(size_t) dubIdx].lastMaxMoveMs = 0.0;
    }
    {
        Take snap;
        { const juce::SpinLock::ScopedLockType l (takeLock); snap = dubLanes[(size_t) dubIdx].dub; }
        refreshDubPeaks (dubIdx, false, snap);
        const juce::ScopedLock pl (peakStore.lock);
        if (dubIdx < (int) peakStore.dubs.size()) peakStore.dubs[(size_t) dubIdx].aligned.clear();
    }
    activeDubIndex.store (dubIdx);
    updateCachedRange();
    setMessage (laneName (false, dubIdx) + ": " + f.getFileName());
    ++version;
    if (hasGuide() && pAuto->load() > 0.5f) startAlignLane (dubIdx);
    return {};
}

juce::String VocalAlignerProcessor::loadFile (Which w, const juce::File& f)
{
    if (w == Which::aligned) return "Only the guide or a dub can be loaded";
    if (w == Which::guide) return loadGuideFile (f);
    return loadDubFile (activeDubIndex.load(), f);
}

// ---------------------------------------------------------------------------------------------------- export & drag-out
juce::File VocalAlignerProcessor::exportFolder() const { return docsDir(); }

juce::File VocalAlignerProcessor::exportDubLaneAligned (int dubIdx, juce::String& error, bool forDragOut)
{
    std::vector<float> data[2];
    int nCh = 1;
    juce::int64 origin = 0;
    double sr = sampleRate;
    juce::String laneTitle;
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dubIdx < 0 || dubIdx >= (int) dubLanes.size() || dubLanes[(size_t) dubIdx].aligned.length <= 0)
        {
            error = "Nothing aligned yet on this lane";
            return {};
        }
        const auto& t = dubLanes[(size_t) dubIdx].aligned;
        laneTitle = dubLanes[(size_t) dubIdx].name;
        nCh = (t.channels >= 2 && (int) t.data[1].size() >= t.length) ? 2 : 1;
        for (int c = 0; c < nCh; ++c)
            data[c].assign (t.data[c].begin(), t.data[c].begin() + t.length);
        origin = t.origin;
    }

    const auto dir = forDragOut ? dragDir() : docsDir();
    if (! dir.createDirectory()) { error = "Can't create " + dir.getFullPathName(); return {}; }
    const auto safeName = sanitizeFilePart (laneTitle);
    juce::File file;
    if (forDragOut)
    {
        file = dir.getChildFile ("VocalAligner_" + safeName + "_Aligned.wav");
        file.deleteFile();
    }
    else
    {
        file = dir.getNonexistentChildFile ("VocalAligner_" + safeName + "_Aligned_" + juce::Time::getCurrentTime().formatted ("%Y-%m-%d_%H%M%S"), ".wav");
    }

    std::unique_ptr<juce::OutputStream> os = std::make_unique<juce::FileOutputStream> (file);
    if (static_cast<juce::FileOutputStream*> (os.get())->failedToOpen()) { error = "Can't write " + file.getFullPathName(); return {}; }
    juce::WavAudioFormat wav;
    auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (sr).withNumChannels (nCh).withBitsPerSample (24));
    if (w == nullptr) { error = "Can't write a WAV file"; return {}; }

    // For song-timeline Documents export, pad lead-in so dropping at bar 1 lines up;
    // for drag-out clips, start directly at sample 0 (zero PDC latency, drops onto beat 1 / clip start).
    if (! forDragOut)
    {
        const juce::int64 lead = juce::jlimit<juce::int64> (0, (juce::int64) (1800.0 * sr), origin);
        std::vector<float> zeros (8192, 0.0f);
        const float* zp[2] = { zeros.data(), zeros.data() };
        for (juce::int64 done = 0; done < lead;)
        {
            const int k = (int) std::min<juce::int64> (8192, lead - done);
            w->writeFromFloatArrays (zp, nCh, k); done += k;
        }
    }
    const float* ptrs[2] = { data[0].data(), nCh >= 2 ? data[1].data() : data[0].data() };
    if (! w->writeFromFloatArrays (ptrs, nCh, (int) data[0].size())) { error = "Write failed"; return {}; }
    w.reset();
    return file;
}

juce::File VocalAlignerProcessor::exportAligned (juce::String& error)
{
    return exportDubLaneAligned (activeDubIndex.load(), error, false);
}

juce::StringArray VocalAlignerProcessor::exportAllAlignedForDrag (juce::String& error)
{
    juce::StringArray files;
    const int n = numDubLanes();
    for (int i = 0; i < n; ++i)
    {
        if (! dubLaneHasAligned (i)) continue;
        juce::String e;
        auto f = exportDubLaneAligned (i, e, true);
        if (f.existsAsFile()) files.add (f.getFullPathName());
        else if (error.isEmpty()) error = e;
    }
    if (files.isEmpty() && error.isEmpty()) error = "No aligned dub lanes yet";
    return files;
}

// ---------------------------------------------------------------------------------------------------- display overviews
void VocalAlignerProcessor::overviewGuide (double t0, double t1, std::vector<std::pair<float, float>>& out) const
{
    const juce::ScopedLock l (peakStore.lock);
    renderOverviewFromPeaks (peakStore.guide, peakStore.guideOrigin, peakStore.bin, sampleRate, t0, t1, out);
}

void VocalAlignerProcessor::overviewDub (int dubIdx, bool aligned, double t0, double t1, std::vector<std::pair<float, float>>& out) const
{
    const juce::ScopedLock l (peakStore.lock);
    if (dubIdx < 0 || dubIdx >= (int) peakStore.dubs.size())
    {
        std::fill (out.begin(), out.end(), std::pair<float, float> { 0.0f, 0.0f });
        return;
    }
    const auto& dp = peakStore.dubs[(size_t) dubIdx];
    renderOverviewFromPeaks (aligned ? dp.aligned : dp.raw, aligned ? dp.alignedOrigin : dp.rawOrigin, peakStore.bin, sampleRate, t0, t1, out);
}

void VocalAlignerProcessor::overview (Which w, double t0, double t1, std::vector<std::pair<float, float>>& out) const
{
    if (w == Which::guide) overviewGuide (t0, t1, out);
    else overviewDub (activeDubIndex.load(), w == Which::aligned, t0, t1, out);
}

bool VocalAlignerProcessor::songRange (double& t0, double& t1) const
{
    const juce::ScopedLock l (peakStore.lock);
    bool any = false;
    auto acc = [&] (const std::vector<std::pair<float, float>>& pk, juce::int64 origin)
    {
        if (pk.empty()) return;
        const double a = (double) origin / sampleRate;
        const double b = a + (double) pk.size() * peakStore.bin / sampleRate;
        if (! any) { t0 = a; t1 = b; any = true; }
        else { t0 = std::min (t0, a); t1 = std::max (t1, b); }
    };
    acc (peakStore.guide, peakStore.guideOrigin);
    for (const auto& dp : peakStore.dubs)
    {
        acc (dp.raw, dp.rawOrigin);
        acc (dp.aligned, dp.alignedOrigin);
    }
    return any;
}

// ---------------------------------------------------------------------------------------------------- test hooks
void VocalAlignerProcessor::testSetTake (Which w, const std::vector<float>& data, juce::int64 origin, double sr)
{
    Take t; t.data[0] = data; t.channels = 1; t.length = (int) data.size(); t.origin = origin; t.sr = sr;
    if (w == Which::guide)
    {
        refreshGuidePeaks (t);
        { const juce::SpinLock::ScopedLockType l (takeLock); std::swap (guideTake, t); }
    }
    else
    {
        const int dIdx = activeDubIndex.load();
        refreshDubPeaks (dIdx, w == Which::aligned, t);
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dIdx >= 0 && dIdx < (int) dubLanes.size())
            std::swap (w == Which::aligned ? dubLanes[(size_t) dIdx].aligned : dubLanes[(size_t) dIdx].dub, t);
    }
    updateCachedRange();
    ++version;
}

void VocalAlignerProcessor::testSetTakeStereo (Which w, const std::vector<float>& left, const std::vector<float>& right, juce::int64 origin, double sr)
{
    const size_t n = std::min (left.size(), right.size());
    Take t;
    t.data[0].assign (left.begin(), left.begin() + (ptrdiff_t) n);
    t.data[1].assign (right.begin(), right.begin() + (ptrdiff_t) n);
    t.channels = 2; t.length = (int) n; t.origin = origin; t.sr = sr;
    if (w == Which::guide)
    {
        refreshGuidePeaks (t);
        { const juce::SpinLock::ScopedLockType l (takeLock); std::swap (guideTake, t); }
    }
    else
    {
        const int dIdx = activeDubIndex.load();
        refreshDubPeaks (dIdx, w == Which::aligned, t);
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dIdx >= 0 && dIdx < (int) dubLanes.size())
            std::swap (w == Which::aligned ? dubLanes[(size_t) dIdx].aligned : dubLanes[(size_t) dIdx].dub, t);
    }
    updateCachedRange();
    ++version;
}

void VocalAlignerProcessor::testSetDubLane (int dubIdx, const std::vector<float>& left, const std::vector<float>& right, juce::int64 origin, double sr)
{
    const size_t n = std::min (left.size(), right.size());
    Take t;
    t.data[0].assign (left.begin(), left.begin() + (ptrdiff_t) n);
    t.data[1].assign (right.begin(), right.begin() + (ptrdiff_t) n);
    t.channels = 2; t.length = (int) n; t.origin = origin; t.sr = sr;
    refreshDubPeaks (dubIdx, false, t);
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        if (dubIdx >= 0 && dubIdx < (int) dubLanes.size())
            std::swap (dubLanes[(size_t) dubIdx].dub, t);
    }
    updateCachedRange();
    ++version;
}

bool VocalAlignerProcessor::testWaitAlign (int ms)
{
    const auto end = juce::Time::getMillisecondCounter() + (juce::uint32) ms;
    while (aligning.load() && juce::Time::getMillisecondCounter() < end) juce::Thread::sleep (10);
    return ! aligning.load() && anyAlignedCount.load() > 0;
}

std::vector<float> VocalAlignerProcessor::testAlignedLane (int dubIdx) const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    if (dubIdx < 0 || dubIdx >= (int) dubLanes.size()) return {};
    const auto& t = dubLanes[(size_t) dubIdx].aligned;
    return { t.data[0].begin(), t.data[0].begin() + t.length };
}

std::vector<float> VocalAlignerProcessor::testAligned() const { return testAlignedLane (activeDubIndex.load()); }

std::pair<std::vector<float>, std::vector<float>> VocalAlignerProcessor::testAlignedStereo() const
{
    const juce::SpinLock::ScopedLockType l (takeLock);
    const int dIdx = activeDubIndex.load();
    if (dIdx < 0 || dIdx >= (int) dubLanes.size()) return {};
    const auto& t = dubLanes[(size_t) dIdx].aligned;
    std::vector<float> L (t.data[0].begin(), t.data[0].begin() + t.length);
    std::vector<float> R = (t.channels >= 2 && (int) t.data[1].size() >= t.length)
        ? std::vector<float> (t.data[1].begin(), t.data[1].begin() + t.length)
        : L;
    return { std::move (L), std::move (R) };
}

// ---------------------------------------------------------------------------------------------------- state
// Outer layout keeps "VAL1" magic for backward compatibility with PresetKitTest and v1.0/v1.1:
//   "VAL1" | uint32 xmlBytes | xml (version="2") | FLAC takes: guide, then for each dub lane: raw, aligned.
// Legacy version="1" states have 3 FLAC takes: guide, dub[0], aligned[0].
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
    xml.setAttribute ("version", 2);
    xml.setAttribute ("presetName", presets.currentName());
    xml.setAttribute ("presetUser", presets.currentIsUser());
    xml.setAttribute ("activeDub", activeDubIndex.load());
    xml.setAttribute ("loop", internalLoop.load());
    for (auto* prm : getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (prm))
            xml.setAttribute (r->paramID, (double) r->convertFrom0to1 (r->getValue()));
    if (uiWidth.load() > 0 && uiHeight.load() > 0) { xml.setAttribute ("uiW", uiWidth.load()); xml.setAttribute ("uiH", uiHeight.load()); }

    auto copyTake = [] (const Take& src) -> Take
    {
        Take dst;
        dst.origin = src.origin; dst.sr = src.sr; dst.length = src.length;
        dst.channels = (src.channels >= 2 && (int) src.data[1].size() >= src.length) ? 2 : 1;
        const int len = std::max (0, src.length);
        for (int c = 0; c < dst.channels; ++c)
            dst.data[c].assign (src.data[c].begin(), src.data[c].begin() + len);
        return dst;
    };

    Take gCopy;
    juce::String gName;
    bool gMute = false, gSolo = false;
    struct LaneSnap { juce::String name; bool muted, soloed; double maxMove; Take dub, aligned; std::vector<va::dsp::SyncPoint> pins; };
    std::vector<LaneSnap> snaps;
    if (! capturing.load())
    {
        const juce::SpinLock::ScopedLockType l (takeLock);
        gCopy = copyTake (guideTake);
        gName = guideName; gMute = guideMuted; gSolo = guideSoloed;
        snaps.reserve (dubLanes.size());
        for (const auto& lane : dubLanes)
        {
            LaneSnap sn;
            sn.name = lane.name; sn.muted = lane.muted; sn.soloed = lane.soloed; sn.maxMove = lane.lastMaxMoveMs;
            sn.dub = copyTake (lane.dub); sn.aligned = copyTake (lane.aligned);
            sn.pins = lane.syncPoints;
            snaps.push_back (std::move (sn));
        }
    }
    if (snaps.empty()) snaps.push_back ({ "Dub 1", false, false, 0.0, {}, {}, {} });

    auto* gx = xml.createNewChildElement ("Guide");
    gx->setAttribute ("name", gName.isNotEmpty() ? gName : juce::String ("Guide"));
    gx->setAttribute ("origin", juce::String (gCopy.origin));
    gx->setAttribute ("mute", gMute);
    gx->setAttribute ("solo", gSolo);

    xml.setAttribute ("numDubLanes", (int) snaps.size());
    for (const auto& sn : snaps)
    {
        auto* dx = xml.createNewChildElement ("DubLane");
        dx->setAttribute ("name", sn.name);
        dx->setAttribute ("dubOrigin", juce::String (sn.dub.origin));
        dx->setAttribute ("alignedOrigin", juce::String (sn.aligned.origin));
        dx->setAttribute ("mute", sn.muted);
        dx->setAttribute ("solo", sn.soloed);
        dx->setAttribute ("maxMove", sn.maxMove);
        for (const auto& sp : sn.pins)
        {
            auto* px = dx->createNewChildElement ("Pin");
            px->setAttribute ("dub", sp.dubTimeSec);
            px->setAttribute ("target", sp.targetTimeSec);
        }
    }

    const auto text = xml.toString (juce::XmlElement::TextFormat().singleLine().withoutHeader());
    juce::MemoryOutputStream out (dest, false);
    out.write ("VAL1", 4);
    out.writeInt ((int) text.getNumBytesAsUTF8());
    out.write (text.toRawUTF8(), text.getNumBytesAsUTF8());
    auto writeTake = [&] (const Take& t)
    {
        const auto mb = encodeTake (t);
        out.writeInt ((int) mb.getSize());
        out.write (mb.getData(), mb.getSize());
    };
    writeTake (gCopy);
    for (const auto& sn : snaps) { writeTake (sn.dub); writeTake (sn.aligned); }
}

void VocalAlignerProcessor::setStateInformation (const void* data, int size)
{
    std::unique_ptr<juce::XmlElement> xml;
    std::vector<Take> rawTakes;
    bool haveTakes = false;

    if (size >= 8 && std::memcmp (data, "VAL1", 4) == 0)
    {
        juce::MemoryInputStream in (data, (size_t) size, false);
        in.skipNextBytes (4);
        const int xb = in.readInt();
        if (xb <= 0 || xb > size) return;
        juce::MemoryBlock xm; in.readIntoMemoryBlock (xm, xb);
        xml = juce::parseXML (xm.toString());
        if (xml == nullptr || ! xml->hasTagName ("VocalAlignerState")) return;
        const int ver = xml->getIntAttribute ("version", 1);
        const int nDubs = ver >= 2 ? std::clamp (xml->getIntAttribute ("numDubLanes", 1), 1, kMaxDubLanes) : 1;
        const int expectedTakes = 1 + 2 * nDubs;
        rawTakes.resize ((size_t) expectedTakes);
        for (int i = 0; i < expectedTakes && ! in.isExhausted(); ++i)
        {
            const int nb = in.readInt();
            if (nb < 0 || nb > in.getNumBytesRemaining()) break;
            juce::MemoryBlock mb; if (nb > 0) in.readIntoMemoryBlock (mb, nb);
            decodeTake (mb, rawTakes[(size_t) i]);
        }
        haveTakes = true;
    }
    else
    {
        xml = getXmlFromBinary (data, size);
    }

    if (xml == nullptr || ! xml->hasTagName ("VocalAlignerState")) return;
    presets.setCurrent (xml->getStringAttribute ("presetName", "Init"), xml->getBoolAttribute ("presetUser", false));
    for (auto* prm : getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (prm))
            if (xml->hasAttribute (r->paramID))
                r->setValueNotifyingHost (r->convertTo0to1 ((float) xml->getDoubleAttribute (r->paramID)));
    const int w = xml->getIntAttribute ("uiW", 0), h = xml->getIntAttribute ("uiH", 0);
    if (w >= 300 && w <= 8000 && h >= 200 && h <= 6000) { uiWidth.store (w); uiHeight.store (h); }
    if (xml->hasAttribute ("loop")) internalLoop.store (xml->getBoolAttribute ("loop", true));

    if (haveTakes)
    {
        if (capturing.load()) { capturing = false; armDub = false; armGuide = false; }
        internalPlaying.store (false);
        cancelAlign();

        const int ver = xml->getIntAttribute ("version", 1);
        Take newGuide = rawTakes.empty() ? Take{} : std::move (rawTakes[0]);
        juce::String newGName = "Guide";
        bool newGMute = false, newGSolo = false;
        std::vector<DubLane> newLanes;

        if (ver >= 2)
        {
            if (auto* gx = xml->getChildByName ("Guide"))
            {
                newGName = gx->getStringAttribute ("name", "Guide");
                newGuide.origin = gx->getStringAttribute ("origin", "0").getLargeIntValue();
                newGMute = gx->getBoolAttribute ("mute", false);
                newGSolo = gx->getBoolAttribute ("solo", false);
            }
            int idx = 0;
            for (auto* dx : xml->getChildWithTagNameIterator ("DubLane"))
            {
                if (idx >= kMaxDubLanes) break;
                DubLane lane;
                lane.name = dx->getStringAttribute ("name", "Dub " + juce::String (idx + 1));
                lane.muted = dx->getBoolAttribute ("mute", false);
                lane.soloed = dx->getBoolAttribute ("solo", false);
                lane.lastMaxMoveMs = dx->getDoubleAttribute ("maxMove", 0.0);
                const size_t rawI = (size_t) (1 + 2 * idx);
                const size_t alI  = (size_t) (2 + 2 * idx);
                if (rawI < rawTakes.size()) lane.dub = std::move (rawTakes[rawI]);
                if (alI  < rawTakes.size()) lane.aligned = std::move (rawTakes[alI]);
                lane.dub.origin     = dx->getStringAttribute ("dubOrigin", "0").getLargeIntValue();
                lane.aligned.origin = dx->getStringAttribute ("alignedOrigin", "0").getLargeIntValue();
                for (auto* px : dx->getChildWithTagNameIterator ("Pin"))
                {
                    va::dsp::SyncPoint sp;
                    sp.dubTimeSec    = px->getDoubleAttribute ("dub", 0.0);
                    sp.targetTimeSec = px->getDoubleAttribute ("target", 0.0);
                    lane.syncPoints.push_back (sp);
                }
                newLanes.push_back (std::move (lane));
                ++idx;
            }
        }
        else
        {
            // Legacy VAL1 v1.0 / v1.1 state -> Guide + Dub 1
            newGuide.origin = xml->getStringAttribute ("origin0", "0").getLargeIntValue();
            DubLane lane;
            lane.name = "Dub 1";
            if (rawTakes.size() > 1) { lane.dub = std::move (rawTakes[1]); lane.dub.origin = xml->getStringAttribute ("origin1", "0").getLargeIntValue(); }
            if (rawTakes.size() > 2) { lane.aligned = std::move (rawTakes[2]); lane.aligned.origin = xml->getStringAttribute ("origin2", "0").getLargeIntValue(); }
            newLanes.push_back (std::move (lane));
        }

        if (newLanes.empty()) { DubLane l; l.name = "Dub 1"; newLanes.push_back (std::move (l)); }

        // Build display peaks before swapping into peakStore
        const int bin = [&] { const juce::ScopedLock l (peakStore.lock); return peakStore.bin; }();
        auto gPk = makePeaks (newGuide, bin);
        std::vector<DubPeakPair> dPks (newLanes.size());
        for (size_t i = 0; i < newLanes.size(); ++i)
        {
            dPks[i].raw = makePeaks (newLanes[i].dub, bin);
            dPks[i].rawOrigin = newLanes[i].dub.origin;
            dPks[i].aligned = makePeaks (newLanes[i].aligned, bin);
            dPks[i].alignedOrigin = newLanes[i].aligned.origin;
        }
        {
            const juce::ScopedLock l (peakStore.lock);
            peakStore.guide = std::move (gPk); peakStore.guideOrigin = newGuide.origin;
            peakStore.dubs = std::move (dPks);
        }
        {
            const juce::SpinLock::ScopedLockType l (takeLock);
            std::swap (guideTake, newGuide);
            guideName = newGName; guideMuted = newGMute; guideSoloed = newGSolo;
            std::swap (dubLanes, newLanes);
        }
        activeDubIndex.store (std::clamp (xml->getIntAttribute ("activeDub", 0), 0, numDubLanes() - 1));
        updateCachedRange();
        if (anyAlignedCount.load() > 0) setMessage ("Session restored (" + juce::String (anyAlignedCount.load()) + " aligned lane" + (anyAlignedCount.load() > 1 ? "s" : "") + ")");
        ++version;
    }

    juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<juce::AudioProcessorEditor> (getActiveEditor())]
                                     { if (safe != nullptr) if (auto* e = dynamic_cast<VocalAlignerEditor*> (safe.getComponent())) e->applySavedSize(); });
}

juce::AudioProcessorEditor* VocalAlignerProcessor::createEditor() { return new VocalAlignerEditor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new VocalAlignerProcessor(); }
