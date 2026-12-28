#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "ParamTable.h"

namespace
{
const dr::PDef kParams[] = {
    { "preDelay",  "Pre-Delay",     'f', 0.0f, 500.0f, 0.1f, 0.5f, 20.0f, "ms" },
    { "size",      "Size",          'f', 0.0f, 1.0f, 0.001f, 1.0f, 0.6f, "%" },
    { "decay",     "Decay",         'f', 0.3f, 30.0f, 0.01f, 0.35f, 6.0f, "s" },
    { "diffusion", "Diffusion",     'f', 0.0f, 1.0f, 0.001f, 1.0f, 0.7f, "%" },
    { "dark",      "Darkness",      'f', 800.0f, 16000.0f, 1.0f, 0.3f, 3500.0f, "Hz" },
    { "lowCut",    "Low Cut",       'f', 20.0f, 1000.0f, 0.1f, 0.3f, 150.0f, "Hz" },
    { "metal",     "Metal",         'f', 0.0f, 1.0f, 0.001f, 1.0f, 0.25f, "%" },
    { "mod",       "Modulation",    'f', 0.0f, 1.0f, 0.001f, 1.0f, 0.3f, "%" },
    { "shimOn",    "Shimmer",       'b', 0, 1, 1, 1, 0.0f, "" },
    { "shimPitch", "Shimmer Pitch", 'c', 0, 4, 1, 1, 0.0f, "", "+12 st|+7 st|+19 st|+24 st|-12 st" },
    { "shimAmt",   "Shimmer Amount",'f', 0.0f, 1.0f, 0.001f, 1.0f, 0.3f, "%" },
    { "freeze",    "Freeze",        'b', 0, 1, 1, 1, 0.0f, "" },
    { "width",     "Width",         'f', 0.0f, 1.0f, 0.001f, 1.0f, 1.0f, "%" },
    { "mix",       "Mix",           'f', 0.0f, 1.0f, 0.001f, 1.0f, 0.35f, "%" },
    { "gain",      "Output",        'f', -24.0f, 12.0f, 0.1f, 1.0f, 0.0f, "dB" },
    { "bypass",    "Bypass",       'b', 0, 1, 1, 1, 0.0f, "" },
    { "tplimit",   "TP Limit -1 dBTP", 'b', 0, 1, 1, 1, 1.0f, "" },
};
const float kShimSemis[] = { 12.0f, 7.0f, 19.0f, 24.0f, -12.0f };
} // namespace

DarkReverbProcessor::DarkReverbProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, &undoManager, "STATE", dr::makeLayout (kParams))
{
    bypassParam = dynamic_cast<juce::AudioParameterBool*> (apvts.getParameter ("bypass"));
    presets.keepIds = { "freeze", "bypass", "tplimit" };   // performance switches: changing presets never freezes / un-freezes the tail or (un)bypasses
    auto g = [this] (const char* id) { return apvts.getRawParameterValue (id); };
    pPre = g ("preDelay"); pSize = g ("size"); pDecay = g ("decay"); pDiff = g ("diffusion"); pDark = g ("dark"); pLow = g ("lowCut");
    pMetal = g ("metal"); pMod = g ("mod"); pShOn = g ("shimOn"); pShP = g ("shimPitch"); pShAmt = g ("shimAmt"); pFreeze = g ("freeze");
    pWidth = g ("width"); pMix = g ("mix"); pGain = g ("gain"); pTp = g ("tplimit");
}

bool DarkReverbProcessor::isBusesLayoutSupported (const BusesLayout& l) const
{
    const auto& out = l.getMainOutputChannelSet();
    return (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo()) && out == l.getMainInputChannelSet();
}

dr::dsp::Params DarkReverbProcessor::currentParams() const
{
    dr::dsp::Params p;
    p.preDelayMs = pPre->load(); p.size = pSize->load(); p.decayS = pDecay->load(); p.diffusion = pDiff->load();
    p.darkHz = pDark->load(); p.lowCutHz = pLow->load(); p.metal = pMetal->load(); p.mod = pMod->load();
    p.shimOn = pShOn->load() > 0.5f; p.shimSemis = kShimSemis[juce::jlimit (0, 4, (int) pShP->load())]; p.shimAmt = pShAmt->load();
    p.freeze = pFreeze->load() > 0.5f; p.width = pWidth->load(); p.mix = pMix->load(); p.gainDb = pGain->load();
    p.tpLimit = pTp == nullptr || pTp->load() > 0.5f;
    return p;
}

void DarkReverbProcessor::prepareToPlay (double sr, int maxBlock)
{
    const double rate = sr > 0 ? sr : 48000.0;
    const int mb = juce::jmax (maxBlock, 64);
    engine.setParams (currentParams());
    engine.prepare (rate, juce::jmax (1, getTotalNumOutputChannels()));
    outStage.prepare (rate);
    neutralLim.prepare (rate);
    lat = outStage.latency();
    dcR = std::exp (-2.0 * 3.14159265358979323846 * 5.0 / rate);
    dcX[0] = dcX[1] = dcY[0] = dcY[1] = 0.0;
    for (int c = 0; c < 2; ++c)
    {
        dryIn[c].assign ((size_t) mb, 0.0f);
        dRing.assign (2, std::vector<float> ((size_t) lat + 1, 0.0f));
    }
    procL.assign ((size_t) mb, 0.0f); procR.assign ((size_t) mb, 0.0f);
    neutL.assign ((size_t) mb, 0.0f); neutR.assign ((size_t) mb, 0.0f);
    dW = 0; fadePrimed = false;
    fadeStep = (float) (1.0 / juce::jmax (1.0, 0.010 * rate));
    setLatencySamples (lat);
    bypass.prepare (rate, mb, juce::jmax (1, getMainBusNumOutputChannels()), lat);
}

void DarkReverbProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const int n = buffer.getNumSamples();
    for (int c = getTotalNumInputChannels(); c < getTotalNumOutputChannels(); ++c) buffer.clear (c, 0, n);
    midi.clear();
    const int nch = juce::jmin (2, buffer.getNumChannels());
    if (n <= 0 || nch <= 0) return;
    if (n > (int) procL.size())
    {
        for (int c = 0; c < 2; ++c) dryIn[c].resize ((size_t) n, 0.0f);
        procL.resize ((size_t) n); procR.resize ((size_t) n);
        neutL.resize ((size_t) n); neutR.resize ((size_t) n);
    }
    // sanitised input, and a dry copy delayed by the constant look-ahead (host bypass uses SmoothBypass's own delay)
    for (int c = 0; c < 2; ++c)
    {
        const float* x = buffer.getReadPointer (juce::jmin (c, nch - 1));
        for (int i = 0; i < n; ++i)
        {
            float v = x[i];
            if (! std::isfinite (v) || std::fabs (v) > 1.0e6f) v = 0.0f;
            dryIn[c][(size_t) i] = v;
            if (c < nch) buffer.setSample (c, i, v);
        }
    }
    bypass.pushDry (buffer);

    engine.setParams (currentParams());
    engine.process (buffer.getArrayOfWritePointers(), n);

    for (int i = 0; i < n; ++i)
    {
        procL[(size_t) i] = buffer.getSample (0, i);
        procR[(size_t) i] = nch > 1 ? buffer.getSample (1, i) : procL[(size_t) i];
        neutL[(size_t) i] = procL[(size_t) i];
        neutR[(size_t) i] = procR[(size_t) i];
    }
    const bool tpOn = pTp == nullptr || pTp->load() > 0.5f;
    outStage.process (procL.data(), procR.data(), n, tpOn, false);
    // 1.1.0: processed-path sample ceiling, after the output-stage filters so their overshoot is included.
    // Transparent below 1.45, asymptote 1.80 (+5.1 dBFS), so TP-off wet/stress stays under +6 dBFS.
    // The neutral (mix 0) path skips this and keeps +6 dBFS float headroom.
    auto wetCeil = [] (float x) noexcept
    {
        if (! std::isfinite (x)) return 0.0f;
        const float a = std::fabs (x);
        constexpr float t = 1.45f, c = 1.80f;
        if (a <= t) return x;
        const float y = t + (c - t) * std::tanh ((a - t) / (c - t));
        return std::copysign (y, x);
    };
    for (int i = 0; i < n; ++i)
    {
        float l = wetCeil (procL[(size_t) i]);
        float r = wetCeil (procR[(size_t) i]);
        // post-ceiling 5 Hz DC blocker on the processed path only (the ceiling can leave a small offset)
        const double yl = (double) l - dcX[0] + dcR * dcY[0]; dcX[0] = l; dcY[0] = yl;
        const double yr = (double) r - dcX[1] + dcR * dcY[1]; dcX[1] = r; dcY[1] = yr;
        procL[(size_t) i] = (float) yl;
        procR[(size_t) i] = (float) yr;
    }
    neutralLim.process (neutL.data(), neutR.data(), n, tpOn);

    const float mixT = pMix->load();
    const bool neutral = mixT <= 1.0e-6f;
    if (! fadePrimed) { wireG = neutral ? 1.0f : 0.0f; fadePrimed = true; }
    for (int i = 0; i < n; ++i)
    {
        const float target = neutral ? 1.0f : 0.0f;
        if (wireG < target) wireG = juce::jmin (target, wireG + fadeStep);
        else if (wireG > target) wireG = juce::jmax (target, wireG - fadeStep);
        const float w = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::pi * wireG);
        float l = procL[(size_t) i];
        float r = procR[(size_t) i];
        if (w >= 1.0f) { l = neutL[(size_t) i]; r = neutR[(size_t) i]; }
        else if (w > 0.0f) { l = l + w * (neutL[(size_t) i] - l); r = r + w * (neutR[(size_t) i] - r); }
        if (! std::isfinite (l)) l = 0.0f;
        if (! std::isfinite (r)) r = 0.0f;
        buffer.setSample (0, i, l);
        if (nch > 1) buffer.setSample (1, i, r);
    }
    bypass.mix (buffer, hostBypassed || (bypassParam != nullptr && bypassParam->get()));
}

void DarkReverbProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    auto state = apvts.copyState();
    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    if (uiWidth.load() > 0 && uiHeight.load() > 0) { xml->setAttribute ("uiW", uiWidth.load()); xml->setAttribute ("uiH", uiHeight.load()); }
    xml->setAttribute ("presetName", presets.currentName()); xml->setAttribute ("presetUser", presets.currentIsUser());
    copyXmlToBinary (*xml, dest);
}

void DarkReverbProcessor::setStateInformation (const void* data, int size)
{
    std::unique_ptr<juce::XmlElement> xml (getXmlFromBinary (data, size));
    if (xml == nullptr || ! xml->hasTagName (apvts.state.getType())) return;
    uiWidth.store (xml->getIntAttribute ("uiW", 0)); uiHeight.store (xml->getIntAttribute ("uiH", 0));
    apvts.replaceState (juce::ValueTree::fromXml (*xml));
    presets.setCurrent (xml->getStringAttribute ("presetName", "Init"), xml->getBoolAttribute ("presetUser", false));
}

juce::AudioProcessorEditor* DarkReverbProcessor::createEditor() { return new DarkReverbEditor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new DarkReverbProcessor(); }
