#include "PluginProcessor.h"
#include "PluginEditor.h"

juce::AudioProcessorValueTreeState::ParameterLayout HeftProcessor::parameters()
{
    juce::AudioProcessorValueTreeState::ParameterLayout p;
    for (const auto &d : heft::definitions)
    {
        const juce::String id(d.id);
        const bool isBool = (id == "autogain" || id == "limiter" || id == "bypass");
        const float step = isBool ? 1.f : (d.high <= 1.f ? 0.001f : (d.high > 100.f ? 1.f : (d.high > 20.f ? 0.1f : 0.01f)));
        juce::NormalisableRange<float> range(d.low, d.high, step);
        if (!isBool && d.high > 100.f && id != "shift")
            range.setSkewForCentre(std::sqrt(d.low * d.high > 0.f ? d.low * d.high : 100.f));
        p.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID(d.id, 1), d.name, range, d.initial,
            juce::AudioParameterFloatAttributes().withLabel(d.unit).withStringFromValueFunction(
                [step, isBool](float v, int) {
                    if (isBool)
                        return v >= 0.5f ? juce::String("ON") : juce::String("OFF");
                    return juce::String(v, step < 0.01f ? 3 : (step < 0.1f ? 2 : (step < 1.f ? 1 : 0)));
                })));
    }
    for (int i = 0; i < 4; ++i)
    {
        const juce::String id = "mod" + juce::String(i);
        p.add(std::make_unique<juce::AudioParameterChoice>(
            juce::ParameterID(id + "src", 1), "Route " + juce::String(i + 1) + " source",
            juce::StringArray{"Off", "Envelope", "LFO", "Noise", "Sidechain"}, 0));
        p.add(std::make_unique<juce::AudioParameterChoice>(
            juce::ParameterID(id + "dst", 1), "Route " + juce::String(i + 1) + " destination",
            juce::StringArray{"Slam", "Fuzz", "Wide", "Disperser", "Freq shift", "Transient", "Tight"}, 0));
        p.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID(id + "amt", 1), "Route " + juce::String(i + 1) + " depth",
            juce::NormalisableRange<float>(-1.f, 1.f, 0.001f), 0.f,
            juce::AudioParameterFloatAttributes().withStringFromValueFunction(
                [](float v, int) { return juce::String(v, 3); })));
    }
    return p;
}

HeftProcessor::HeftProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)
                         .withInput("Sidechain", juce::AudioChannelSet::stereo(), false)),
      state(*this, nullptr, "HEFT", parameters())
{
    for (int i = 0; i < heft::Count; ++i)
        values[i] = state.getRawParameterValue(heft::definitions[i].id);
    for (int i = 0; i < 4; ++i)
    {
        juce::String id = "mod" + juce::String(i);
        routes[i] = {state.getRawParameterValue(id + "src"), state.getRawParameterValue(id + "dst"),
                     state.getRawParameterValue(id + "amt")};
    }
    engine.prepare(48000.0, getSettings());
    setLatencySamples(engine.getLatencySamples());
}

bool HeftProcessor::isBusesLayoutSupported(const BusesLayout &b) const
{
    const auto main = b.getMainInputChannelSet();
    const auto sc = b.getChannelSet(true, 1);
    return (main == juce::AudioChannelSet::mono() || main == juce::AudioChannelSet::stereo()) &&
           main == b.getMainOutputChannelSet() &&
           (sc.isDisabled() || sc == juce::AudioChannelSet::mono() || sc == juce::AudioChannelSet::stereo());
}

void HeftProcessor::prepareToPlay(double sr, int)
{
    lastSampleRate = sr > 100.0 ? sr : 48000.0;
    engine.prepare(lastSampleRate, getSettings());
    setLatencySamples(engine.getLatencySamples());
}

void HeftProcessor::reset()
{
    engine.reset(getSettings());
}

void HeftProcessor::processBlock(juce::AudioBuffer<float> &buffer, juce::MidiBuffer &midi)
{
    juce::ScopedNoDenormals guard;
    midi.clear();

    const auto s = getSettings();
    engine.set(s);

    auto main = getBusBuffer(buffer, false, 0);
    auto side = getBusBuffer(buffer, true, 1);
    const int numSamples = main.getNumSamples();
    if (numSamples <= 0 || main.getNumChannels() <= 0)
        return;

    float *left = main.getWritePointer(0);
    float *right = main.getNumChannels() > 1 ? main.getWritePointer(1) : nullptr;
    const float *scL = side.getNumChannels() > 0 ? side.getReadPointer(0) : nullptr;
    const float *scR = side.getNumChannels() > 1 ? side.getReadPointer(1) : nullptr;

    engine.processBlock(left, right, scL, scR, numSamples);

    inPeakL.store(engine.inPeakL);
    inPeakR.store(engine.inPeakR);
    inRmsL.store(engine.inRmsL);
    inRmsR.store(engine.inRmsR);
    outPeakL.store(engine.outPeakL);
    outPeakR.store(engine.outPeakR);
    outRmsL.store(engine.outRmsL);
    outRmsR.store(engine.outRmsR);
    meter.store(std::max(engine.outPeakL, engine.outPeakR));
    reduction.store(engine.reductionDb);
    makeup.store(engine.makeupDb);
}

void HeftProcessor::processBlockBypassed(juce::AudioBuffer<float> &buffer, juce::MidiBuffer &midi)
{
    juce::ScopedNoDenormals guard;
    midi.clear();
    auto main = getBusBuffer(buffer, false, 0);
    const int numSamples = main.getNumSamples();
    if (numSamples <= 0 || main.getNumChannels() <= 0)
        return;

    float *left = main.getWritePointer(0);
    float *right = main.getNumChannels() > 1 ? main.getWritePointer(1) : nullptr;
    engine.processBypassed(left, right, numSamples);

    inPeakL.store(engine.inPeakL);
    inPeakR.store(engine.inPeakR);
    inRmsL.store(engine.inRmsL);
    inRmsR.store(engine.inRmsR);
    outPeakL.store(engine.outPeakL);
    outPeakR.store(engine.outPeakR);
    outRmsL.store(engine.outRmsL);
    outRmsR.store(engine.outRmsR);
    meter.store(std::max(engine.outPeakL, engine.outPeakR));
    reduction.store(0.f);
    makeup.store(0.f);
}

heft::Settings HeftProcessor::getSettings() const
{
    heft::Settings s;
    for (int i = 0; i < heft::Count; ++i)
    {
        const float v = values[i]->load();
        s.value[i] = std::isfinite(v) ? juce::jlimit(heft::definitions[i].low, heft::definitions[i].high, v)
                                      : heft::definitions[i].initial;
    }
    for (int i = 0; i < 4; ++i)
    {
        auto read = [&](int j, float lo, float hi) {
            const float v = routes[i][j]->load();
            return std::isfinite(v) ? juce::jlimit(lo, hi, v) : 0.f;
        };
        s.routes[i] = {juce::roundToInt(read(0, 0.f, 4.f)), juce::roundToInt(read(1, 0.f, 6.f)), read(2, -1.f, 1.f)};
    }
    return s;
}

void HeftProcessor::copyScope(std::array<float, heft::Engine::kScopeSize> &dryOut,
                              std::array<float, heft::Engine::kScopeSize> &wetOut) const
{
    const int pos = engine.scopePos;
    constexpr int N = heft::Engine::kScopeSize;
    for (int i = 0; i < N; ++i)
    {
        const int idx = (pos + i) % N;
        dryOut[(size_t)i] = engine.scopeDry[(size_t)idx];
        wetOut[(size_t)i] = engine.scopeOut[(size_t)idx];
    }
}

void HeftProcessor::set(const juce::String &id, float v)
{
    if (auto *p = state.getParameter(id))
    {
        p->beginChangeGesture();
        p->setValueNotifyingHost(p->convertTo0to1(v));
        p->endChangeGesture();
    }
}

juce::StringArray HeftProcessor::presetNames()
{
    return {"01 / Neutral",          "02 / Drum weight",  "03 / Bass iron",   "04 / Air and grit",
            "05 / Wide pressure",    "06 / Smoked tails", "07 / Alloy shift", "08 / Moving mass",
            "09 / Sidechain breath", "10 / Soft glue"};
}

void HeftProcessor::factory(int n)
{
    for (const auto &d : heft::definitions)
        set(d.id, d.initial);
    for (int i = 0; i < 4; ++i)
    {
        juce::String id = "mod" + juce::String(i);
        set(id + "src", 0.f);
        set(id + "dst", 0.f);
        set(id + "amt", 0.f);
    }
    switch (n)
    {
    case 0: // Neutral
        break;
    case 1: // Drum weight
        set("slam", 0.65f);
        set("transient", 0.45f);
        set("tight", 0.4f);
        set("mix", 0.8f);
        set("limiter", 1.f);
        break;
    case 2: // Bass iron
        set("slam", 0.72f);
        set("drive", 2.5f);
        set("threshold", -12.f);
        set("mix", 0.75f);
        set("limiter", 1.f);
        break;
    case 3: // Air and grit
        set("slam", 0.4f);
        set("fuzz", 0.45f);
        set("tone", 4700.f);
        set("wide", 0.3f);
        break;
    case 4: // Wide pressure
        set("slam", 0.55f);
        set("wide", 0.7f);
        set("transient", 0.3f);
        set("limiter", 1.f);
        break;
    case 5: // Smoked tails
        set("slam", 0.5f);
        set("tight", 0.8f);
        set("smear", 0.3f);
        set("focus", 350.f);
        break;
    case 6: // Alloy shift
        set("slam", 0.3f);
        set("shift", 37.f);
        set("smear", 0.45f);
        set("mix", 0.5f);
        break;
    case 7: // Moving mass
        set("slam", 0.45f);
        set("mod0src", 2.f);
        set("mod0dst", 3.f);
        set("mod0amt", 0.7f);
        set("mod1src", 3.f);
        set("mod1dst", 1.f);
        set("mod1amt", 0.4f);
        set("rate", 0.35f);
        break;
    case 8: // Sidechain breath
        set("slam", 0.3f);
        set("mod0src", 4.f);
        set("mod0dst", 0.f);
        set("mod0amt", 0.8f);
        break;
    case 9: // Soft glue
        set("slam", 0.25f);
        set("ratio", 2.f);
        set("attack", 30.f);
        set("release", 200.f);
        set("mix", 0.7f);
        break;
    default:
        break;
    }
}

void HeftProcessor::dice()
{
    auto &r = juce::Random::getSystemRandom();
    for (int i = 0; i < 7; ++i)
        set(heft::definitions[i].id,
            i == heft::Shift ? (r.nextFloat() - 0.5f) * 180.f : r.nextFloat() * (i == heft::Fuzz ? 0.45f : 0.85f));
    set("tone", 300.f + 6000.f * r.nextFloat());
    set("focus", 150.f + 1800.f * r.nextFloat());
    set("rate", 0.1f + 3.f * r.nextFloat());
    for (int i = 0; i < 4; ++i)
    {
        juce::String id = "mod" + juce::String(i);
        set(id + "src", i == 0 ? float(1 + r.nextInt(4)) : 0.f);
        set(id + "dst", float(r.nextInt(7)));
        set(id + "amt", (r.nextFloat() - 0.5f) * 0.7f);
    }
    // Mix, output, compression internals, auto-gain, limiter, and bypass are never randomized.
}

void HeftProcessor::getStateInformation(juce::MemoryBlock &dest)
{
    auto xml = state.copyState().createXml();
    copyXmlToBinary(*xml, dest);
}

void HeftProcessor::setStateInformation(const void *data, int size)
{
    if (size <= 0 || size > 1024 * 1024)
        return;
    if (auto xml = getXmlFromBinary(data, size))
        if (xml->hasTagName("HEFT"))
            state.replaceState(juce::ValueTree::fromXml(*xml));
}

juce::AudioProcessorEditor *HeftProcessor::createEditor() { return new HeftEditor(*this); }
juce::AudioProcessor *JUCE_CALLTYPE createPluginFilter() { return new HeftProcessor(); }
