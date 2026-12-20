#include "PluginProcessor.h"
#include "PluginEditor.h"

using APVTS = juce::AudioProcessorValueTreeState;

namespace
{
juce::String signedHz (float v, int)
{
    const int r = juce::roundToInt (v);
    return (r > 0 ? "+" : "") + juce::String (r);
}
juce::String signedHz1 (float v, int)
{
    const float r = std::round (v * 10.0f) / 10.0f + 0.0f;   // + 0.0f turns -0.0 into 0.0 (no "-0.0" text)
    return (r > 0.0f ? "+" : "") + juce::String (r, 1);
}
float parseNumber (const juce::String& s)
{
    const auto t = s.trim().toLowerCase();
    const float v = t.retainCharacters ("0123456789.-+").getFloatValue();
    return t.endsWithChar ('k') || t.endsWith ("khz") ? v * 1000.0f : v;   // "+1.5k" = +1500
}
juce::String pct (float v, int) { return juce::String (juce::roundToInt (v * 100.0f)); }
float fromPct (const juce::String& s) { return s.getFloatValue() / 100.0f; }
juce::String hzText (float v, int) { return v >= 1000.0f ? juce::String (v / 1000.0f, 2) + "k" : juce::String (juce::roundToInt (v)); }
float hzFromText (const juce::String& s)
{
    return parseNumber (s);   // parseNumber already applies the "k" suffix
}
// symmetric range around zero with finer resolution near the middle: x in 0..1 -> v = sign * |2x-1|^curve * max
juce::NormalisableRange<float> symmetric (float maxV, float curve, float step)
{
    return { -maxV, maxV,
             [=] (float, float, float x) { const float v = 2.0f * x - 1.0f; return std::copysign (std::pow (std::fabs (v), curve), v) * maxV; },
             [=] (float, float, float v) { const float n = juce::jlimit (-1.0f, 1.0f, v / maxV); return 0.5f + 0.5f * std::copysign (std::pow (std::fabs (n), 1.0f / curve), n); },
             [=] (float, float, float v) { return juce::jlimit (-maxV, maxV, step > 0.0f ? std::round (v / step) * step : v); } };
}
} // namespace

APVTS::ParameterLayout DriftProcessor::createLayout()
{
    using namespace juce;
    using A = AudioParameterFloatAttributes;
    std::vector<std::unique_ptr<RangedAudioParameter>> p;
    auto pid = [] (const char* id) { return ParameterID { id, 1 }; };
    auto flt = [&] (const char* id, const char* name, float lo, float hi, float step, float skew, float def, A a)
    { p.push_back (std::make_unique<AudioParameterFloat> (pid (id), name, NormalisableRange<float> (lo, hi, step, skew), def, a)); };
    auto sym = [&] (const char* id, const char* name, float maxV, float curve, float step, float def, A a)
    { p.push_back (std::make_unique<AudioParameterFloat> (pid (id), name, symmetric (maxV, curve, step), def, a)); };
    auto choice = [&] (const char* id, const char* name, StringArray s, int def)
    { p.push_back (std::make_unique<AudioParameterChoice> (pid (id), name, s, def)); };
    auto toggle = [&] (const char* id, const char* name, bool def)
    { p.push_back (std::make_unique<AudioParameterBool> (pid (id), name, def)); };
    auto percent = [] { return A().withLabel ("%").withStringFromValueFunction (pct).withValueFromStringFunction (fromPct); };

    // shifter
    sym ("coarse", "Coarse Shift", 10000.0f, 2.0f, 1.0f, 0.0f, A().withLabel ("Hz").withStringFromValueFunction (signedHz).withValueFromStringFunction (parseNumber));
    sym ("fine", "Fine Shift", 500.0f, 1.0f, 0.1f, 0.0f, A().withLabel ("Hz").withStringFromValueFunction (signedHz1).withValueFromStringFunction (parseNumber));
    toggle ("shiftOn", "Shift On", true);
    sym ("spread", "Stereo Spread", 500.0f, 1.5f, 0.1f, 0.0f, A().withLabel ("Hz").withStringFromValueFunction (signedHz1).withValueFromStringFunction (parseNumber));
    toggle ("wide", "Wide", true);
    flt ("mix", "Mix", 0.0f, 1.0f, 0.001f, 1.0f, 1.0f, percent());
    flt ("feedback", "Feedback", 0.0f, 0.95f, 0.001f, 1.0f, 0.0f, percent());
    // keytrack
    toggle ("keyOn", "Keytrack On", false);
    sym ("keyAmt", "Keytrack Amount", 100.0f, 2.0f, 0.1f, 10.0f, A().withLabel ("Hz/st").withStringFromValueFunction (signedHz1).withValueFromStringFunction (parseNumber));
    // bands
    toggle ("lowBand", "Low Band", true);
    toggle ("highBand", "High Band", true);
    flt ("xoLow", "Low Crossover", 40.0f, 8000.0f, 1.0f, 0.35f, 200.0f, A().withLabel ("Hz").withStringFromValueFunction (hzText).withValueFromStringFunction (hzFromText));
    flt ("xoHigh", "High Crossover", 80.0f, 16000.0f, 1.0f, 0.35f, 4000.0f, A().withLabel ("Hz").withStringFromValueFunction (hzText).withValueFromStringFunction (hzFromText));
    choice ("slope", "Crossover Slope", StringArray { "24 dB", "48 dB", "96 dB" }, 1);
    toggle ("soloLow", "Solo Low", false);
    toggle ("soloMid", "Solo Mid", false);
    toggle ("soloHigh", "Solo High", false);
    // display
    toggle ("eco", "Eco Mode", false);
    p.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "bypass", 1 }, "Bypass", false));
    // 1.2.0: output true-peak limiter. Appended so existing parameter indices / host automation stay put.
    p.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "tplimit", 1 }, "TP Limit -1 dBTP", true));
    return { p.begin(), p.end() };
}

DriftProcessor::DriftProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, &undoManager, "STATE", createLayout())
{
    bypassParam = dynamic_cast<juce::AudioParameterBool*> (apvts.getParameter ("bypass"));
    presets.keepIds.addIfNotAlreadyThere ("bypass");   // presets never bypass / un-bypass
    presets.keepIds = { "eco", "bypass", "tplimit" };   // display preference, bypass and the user's safety-ceiling choice
    auto g = [this] (const char* id) { return apvts.getRawParameterValue (id); };
    P = { g ("coarse"), g ("fine"), g ("shiftOn"), g ("spread"), g ("wide"), g ("mix"), g ("feedback"), g ("keyOn"), g ("keyAmt"),
          g ("lowBand"), g ("highBand"), g ("xoLow"), g ("xoHigh"), g ("slope"), g ("soloLow"), g ("soloMid"), g ("soloHigh") };
    tpParam = apvts.getRawParameterValue ("tplimit");
    setLatencySamples (df::kLatency);
}

bool DriftProcessor::isBusesLayoutSupported (const BusesLayout& l) const
{
    const auto& out = l.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo()) return false;
    return out == l.getMainInputChannelSet();
}

void DriftProcessor::prepareToPlay (double sr, int maxBlock)
{
    const int mb = juce::jmax (maxBlock, 64);
    engine.prepare (sr, juce::jmax (1, getMainBusNumOutputChannels()));
    outStage.prepare (sr);
    neutralLim.prepare (sr);
    lat = outStage.latency();
    for (int c = 0; c < 2; ++c) { dryIn[c].assign ((size_t) mb, 0.0f); dryDel[c].assign ((size_t) mb, 0.0f); limDry[c].assign ((size_t) mb, 0.0f); dRing[c].assign ((size_t) lat + 1, 0.0f); }
    dryTrace.assign ((size_t) mb, 1.0);
    stageBuf.setSize (2, mb, false, true, false);
    engine.setDryTrace (dryTrace.data());
    dW = 0; fadePrimed = false;
    fadeStep = (float) (1.0 / juce::jmax (1.0, 0.010 * sr));
    heldNote.store (-1);
    setLatencySamples (lat);   // 1.2.0: constant 1 ms look-ahead of the output stage (TP on or off)
}

void DriftProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const int nCh = juce::jmin (buffer.getNumChannels(), df::kMaxChannels);
    const int n = buffer.getNumSamples();
    for (int c = getTotalNumInputChannels(); c < getTotalNumOutputChannels(); ++c) buffer.clear (c, 0, n);
    if (n <= 0 || nCh <= 0) return;
    if (n > (int) dryTrace.size())   // host broke its promised block size: grow (rare)
    {
        for (int c = 0; c < 2; ++c) { dryIn[c].resize ((size_t) n, 0.0f); dryDel[c].resize ((size_t) n, 0.0f); limDry[c].resize ((size_t) n, 0.0f); }
        dryTrace.resize ((size_t) n, 1.0); stageBuf.setSize (2, n, false, true, false);
        engine.setDryTrace (dryTrace.data());
    }
    // sanitised input copy + latency-aligned dry copy
    for (int c = 0; c < 2; ++c)
    {
        const float* x = buffer.getReadPointer (juce::jmin (c, nCh - 1));
        auto& ring = dRing[c]; const int size = lat + 1;
        int wp = dW;
        for (int i = 0; i < n; ++i)
        {
            float v = x[i];
            if (! std::isfinite (v) || std::fabs (v) > 1.0e6f) v = 0.0f;
            dryIn[c][(size_t) i] = v;
            ring[(size_t) wp] = v;
            int rp = wp - lat; if (rp < 0) rp += size;
            dryDel[c][(size_t) i] = ring[(size_t) rp];
            if (++wp == size) wp = 0;
        }
        if (c == 1) dW = wp;
    }
    if (nCh == 1) { float* x = buffer.getWritePointer (0); for (int i = 0; i < n; ++i) x[i] = dryIn[0][(size_t) i]; }
    else for (int c = 0; c < 2; ++c) { float* x = buffer.getWritePointer (c); for (int i = 0; i < n; ++i) x[i] = dryIn[c][(size_t) i]; }

    df::Params p;
    auto on = [] (std::atomic<float>* a) { return a->load() > 0.5f; };
    p.coarseHz = P.coarse->load(); p.fineHz = P.fine->load(); p.shiftOn = on (P.shiftOn);
    p.spreadHz = P.spread->load(); p.wide = on (P.wide); p.mix = P.mix->load(); p.feedback = P.feedback->load();
    p.keyOn = on (P.keyOn); p.keyHzPerSemi = P.keyAmt->load();
    p.lowBand = on (P.lowBand); p.highBand = on (P.highBand); p.xoLowHz = P.xoLow->load(); p.xoHighHz = P.xoHigh->load();
    p.slope = juce::jlimit (0, (int) df::NumSlopes - 1, (int) std::lround (P.slope->load()));
    p.soloLow = on (P.soloLow); p.soloMid = on (P.soloMid); p.soloHigh = on (P.soloHigh);
    for (auto* v : { &p.coarseHz, &p.fineHz, &p.spreadHz, &p.mix, &p.feedback, &p.keyHzPerSemi, &p.xoLowHz, &p.xoHighHz })
        if (! std::isfinite (*v)) *v = 0.0f;
    engine.setParams (p);

    // MIDI notes drive keytrack; the block is split at every note event so that the offset follows sample-accurately
    float* ptrs[df::kMaxChannels] = { nullptr, nullptr };
    for (int c = 0; c < nCh; ++c) ptrs[c] = buffer.getWritePointer (c);
    int pos = 0;
    auto renderTo = [&] (int end)
    {
        if (end <= pos) return;
        float* off[df::kMaxChannels] = { ptrs[0] ? ptrs[0] + pos : nullptr, ptrs[1] ? ptrs[1] + pos : nullptr };
        engine.setDryTrace (dryTrace.data() + pos);
        engine.process (off, nCh, end - pos);
        pos = end;
    };
    for (const auto meta : midi)
    {
        const auto m = meta.getMessage();
        if (! (m.isNoteOn() || m.isNoteOff() || m.isAllNotesOff() || m.isAllSoundOff())) continue;
        renderTo (juce::jlimit (0, n, meta.samplePosition));
        if (m.isNoteOn()) engine.noteOn (m.getNoteNumber());
        else if (m.isNoteOff()) engine.noteOff (m.getNoteNumber());
        else engine.allNotesOff();
    }
    renderTo (n);
    heldNote.store (engine.currentNote(), std::memory_order_relaxed);

    // output stage on the processed signal (always adds the constant look-ahead delay)
    float* sL = stageBuf.getWritePointer (0); float* sR = stageBuf.getWritePointer (1);
    for (int i = 0; i < n; ++i) { sL[i] = buffer.getSample (0, i); sR[i] = nCh > 1 ? buffer.getSample (1, i) : sL[i]; }
    const bool tpOn = tpParam == nullptr || tpParam->load() > 0.5f;
    outStage.process (sL, sR, n, tpOn, false);
    // neutral path through the same limiter (latency-aligned, bit-exact while the limiter is idle)
    float* nL = limDry[0].data(); float* nR = limDry[1].data();
    for (int i = 0; i < n; ++i) { nL[i] = dryIn[0][(size_t) i]; nR[i] = dryIn[nCh > 1 ? 1 : 0][(size_t) i]; }
    neutralLim.process (nL, nR, n, tpOn);

    const bool byp = hostBypassed || (bypassParam != nullptr && bypassParam->get());
    if (! fadePrimed) { wireG = dryTrace[0] >= 0.999999 ? 1.0f : 0.0f; byG = byp ? 1.0f : 0.0f; fadePrimed = true; }
    auto ramp = [this] (float& g, float target)
    {
        if (g < target) g = juce::jmin (target, g + fadeStep); else if (g > target) g = juce::jmax (target, g - fadeStep);
        return 0.5f - 0.5f * std::cos (juce::MathConstants<float>::pi * g);
    };
    for (int i = 0; i < n; ++i)
    {
        const float w = ramp (wireG, dryTrace[(size_t) i] >= 0.999999 ? 1.0f : 0.0f);
        const float b = ramp (byG, byp ? 1.0f : 0.0f);
        for (int c = 0; c < nCh; ++c)
        {
            const float st = c == 0 ? sL[i] : sR[i];
            const float dd = dryDel[c][(size_t) i];
            // true wire (neutral / mix 0 / shift off): latency-aligned dry through the TP limiter while the plugin is active
            const float nd = c == 0 ? nL[i] : nR[i];
            float y;
            if (w >= 1.0f) y = nd;
            else y = st + w * (nd - st);
            if (b >= 1.0f) y = dd;                                   // host bypass: bit-exact latency-aligned dry
            else if (b > 0.0f) y = y + b * (dd - y);
            if (! std::isfinite (y)) y = 0.0f;
            buffer.setSample (c, i, y);
        }
    }
    // mono output of a stereo stage: nothing else to do; channels above stereo were cleared above
}

juce::AudioProcessorEditor* DriftProcessor::createEditor() { return new DriftEditor (*this); }

// State = flat XML of "parameter id -> plain value" read straight from the parameter objects (so it is deterministic and does not
// depend on the ValueTree being in sync), plus the editor size.  Band layout (bands on/off, solos, crossovers, slope) are parameters.
void DriftProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    juce::XmlElement xml ("DriftState");
    xml.setAttribute ("version", 1);
    xml.setAttribute ("presetName", presets.currentName()); xml.setAttribute ("presetUser", presets.currentIsUser());
    for (auto* prm : getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (prm))
            xml.setAttribute (r->paramID, (double) r->convertFrom0to1 (r->getValue()));
    if (uiWidth.load() > 0 && uiHeight.load() > 0) { xml.setAttribute ("uiW", uiWidth.load()); xml.setAttribute ("uiH", uiHeight.load()); }
    copyXmlToBinary (xml, dest);
}

void DriftProcessor::setStateInformation (const void* data, int size)
{
    if (auto xml = getXmlFromBinary (data, size))
        if (xml->hasTagName ("DriftState"))
        {
            presets.setCurrent (xml->getStringAttribute ("presetName", "Init"), xml->getBoolAttribute ("presetUser", false));
            for (auto* prm : getParameters())
                if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (prm))
                    if (xml->hasAttribute (r->paramID))
                        r->setValueNotifyingHost (r->convertTo0to1 ((float) xml->getDoubleAttribute (r->paramID)));
            const int w = xml->getIntAttribute ("uiW", 0), h = xml->getIntAttribute ("uiH", 0);
            if (w >= 300 && w <= 8000 && h >= 200 && h <= 6000) { uiWidth.store (w); uiHeight.store (h); }
            // the editor, if open, follows the saved size
            juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<juce::AudioProcessorEditor> (getActiveEditor())]
                                             { if (safe != nullptr) if (auto* e = dynamic_cast<DriftEditor*> (safe.getComponent())) e->applySavedSize(); });
        }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new DriftProcessor(); }
