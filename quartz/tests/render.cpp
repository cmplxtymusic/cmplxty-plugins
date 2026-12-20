// QuartzRender (verification tool, not shipped): processes a stereo WAV through the real QuartzProcessor.
#include <juce_audio_formats/juce_audio_formats.h>
//   QuartzRender in.wav out.wav [--set id=value ...] [--auto id=start:end] [--toggle id=sample ...] [--block N] [--tail seconds]
//   --auto sweeps the parameter linearly from start to end (natural units) across the input length.
//   --toggle flips a bool parameter at the given sample positions.
// Prints the reported latency. Output is 32-bit float.
#include "PluginProcessor.h"
#include <cstdio>
#include <map>
#include <string>
#include <vector>

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 3) { std::fprintf (stderr, "usage: QuartzRender in.wav out.wav ...\n"); return 2; }
    juce::File inF (juce::File::getCurrentWorkingDirectory().getChildFile (argv[1]));
    juce::File outF (juce::File::getCurrentWorkingDirectory().getChildFile (argv[2]));
    std::map<juce::String, float> sets;
    struct Auto { juce::String id; float a, b; };
    std::vector<Auto> autos;
    struct Tog { juce::String id; int at; };
    std::vector<Tog> togs;
    int block = 256; double tail = 0.0;
    for (int i = 3; i < argc; ++i)
    {
        const juce::String a (argv[i]);
        auto nx = [&] { return juce::String (argv[++i]); };
        if (a == "--set") { auto s = nx(); sets[s.upToFirstOccurrenceOf ("=", false, false)] = s.fromFirstOccurrenceOf ("=", false, false).getFloatValue(); }
        else if (a == "--auto") { auto s = nx(); auto id = s.upToFirstOccurrenceOf ("=", false, false); auto r = s.fromFirstOccurrenceOf ("=", false, false);
                                  autos.push_back ({ id, r.upToFirstOccurrenceOf (":", false, false).getFloatValue(), r.fromFirstOccurrenceOf (":", false, false).getFloatValue() }); }
        else if (a == "--toggle") { auto s = nx(); togs.push_back ({ s.upToFirstOccurrenceOf ("=", false, false), s.fromFirstOccurrenceOf ("=", false, false).getIntValue() }); }
        else if (a == "--block") block = nx().getIntValue();
        else if (a == "--tail") tail = nx().getDoubleValue();
    }
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (inF));
    if (! rd) { std::fprintf (stderr, "cannot read %s\n", inF.getFullPathName().toRawUTF8()); return 1; }
    const double fs = rd->sampleRate;
    const int nIn = (int) rd->lengthInSamples;
    const int nAll = nIn + (int) std::lround (tail * fs);
    juce::AudioBuffer<float> buf (2, std::max (1, nAll));
    buf.clear();
    {
        juce::AudioBuffer<float> tmp ((int) std::max (1u, rd->numChannels), std::max (1, nIn));
        rd->read (&tmp, 0, nIn, 0, true, true);
        buf.copyFrom (0, 0, tmp, 0, 0, nIn);
        buf.copyFrom (1, 0, tmp, tmp.getNumChannels() > 1 ? 1 : 0, 0, nIn);
    }
    QuartzProcessor proc;
    auto setNat = [&] (const juce::String& id, float v)
    {
        if (auto* p = proc.apvts.getParameter (id)) p->setValueNotifyingHost (p->convertTo0to1 (v));
        else std::fprintf (stderr, "unknown param %s\n", id.toRawUTF8());
    };
    for (auto& s : sets) setNat (s.first, s.second);
    for (auto& a : autos) setNat (a.id, a.a);
    proc.setRateAndBufferSizeDetails (fs, block);
    proc.prepareToPlay (fs, block);
    std::printf ("latency %d\n", proc.getLatencySamples());
    if (std::getenv ("QR_DUMP")) for (auto* p : proc.getParameters()) std::printf ("  %s = %s\n", p->getName (64).toRawUTF8(), p->getCurrentValueAsText().toRawUTF8());
    juce::MidiBuffer midi;
    for (int pos = 0; pos < nAll; pos += block)
    {
        const int len = std::min (block, nAll - pos);
        for (auto& a : autos)
        {
            const float t = nIn > 1 ? juce::jlimit (0.0f, 1.0f, (float) pos / (float) (nIn - 1)) : 0.0f;
            setNat (a.id, a.a + (a.b - a.a) * t);
        }
        // split block at toggle points
        int done = 0;
        while (done < len)
        {
            int next = len;
            for (auto& tg : togs)
            {
                const int rel = tg.at - pos;
                if (rel > done && rel < next) next = rel;
                if (rel == done) if (auto* p = proc.apvts.getParameter (tg.id)) p->setValueNotifyingHost (p->getValue() > 0.5f ? 0.0f : 1.0f);
            }
            juce::AudioBuffer<float> sub (buf.getArrayOfWritePointers(), 2, pos + done, next - done);
            proc.processBlock (sub, midi);
            done = next;
        }
    }
    outF.deleteFile();
    juce::WavAudioFormat wf;
    std::unique_ptr<juce::OutputStream> os = std::make_unique<juce::FileOutputStream> (outF);
    auto opts = juce::AudioFormatWriterOptions{}.withSampleRate (fs).withNumChannels (2).withBitsPerSample (32).withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
    if (auto w = wf.createWriterFor (os, opts)) { w->writeFromAudioSampleBuffer (buf, 0, nAll); }
    return 0;
}
