// CyberWavetableRender: offline renderer for VVITCH verification packs.
// usage: CyberWavetableRender out.wav --secs S [--preset N|name] [--set id=v ...] [--note t:dur:note:vel ...] [--chord t:dur:vel:n1,n2,..] 
//        [--auto id:t0:t1:v0:v1 ...] [--toggle id:t ...] [--hostbypass t0:t1] [--bs N] [--latency]
#include "PluginProcessor.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include <sstream>
#include <iterator>
#include <map>

static bool writeWav (const std::string& path, const std::vector<float>& L, const std::vector<float>& R, int sr)
{
    std::ofstream f (path, std::ios::binary); if (! f) return false;
    const uint32_t n = (uint32_t) L.size(), data = n * 8;
    auto w32 = [&] (uint32_t v) { f.write ((const char*) &v, 4); }; auto w16 = [&] (uint16_t v) { f.write ((const char*) &v, 2); };
    f.write ("RIFF", 4); w32 (36 + data); f.write ("WAVE", 4); f.write ("fmt ", 4); w32 (16); w16 (3); w16 (2); w32 ((uint32_t) sr);
    w32 ((uint32_t) sr * 8); w16 (8); w16 (32); f.write ("data", 4); w32 (data);
    for (uint32_t i = 0; i < n; ++i) { f.write ((const char*) &L[i], 4); f.write ((const char*) &R[i], 4); }
    return true;
}
struct NoteEv { int at; bool on; int note; float vel; };
struct Auto { std::string id; double t0, t1, v0, v1; };
struct Toggle { std::string id; double t; };
static std::vector<std::string> split (const std::string& s, char c) { std::vector<std::string> o; std::stringstream ss (s); std::string t; while (std::getline (ss, t, c)) o.push_back (t); return o; }

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 2) { std::fprintf (stderr, "usage\n"); return 1; }
    const std::string out = argv[1];
    const int sr = 48000; int bs = 256; double secs = 4.0;
    std::string preset; std::vector<std::pair<std::string, float>> sets; std::vector<NoteEv> notes; std::vector<Auto> autos; std::vector<Toggle> toggles;
    double byp0 = -1, byp1 = -1; bool printLat = false; std::string postImpulse; double impAt = 0.1, impAmp = 0.5;
    for (int i = 2; i < argc; ++i)
    {
        std::string a = argv[i]; auto next = [&] { return std::string (argv[++i]); };
        if (a == "--secs") secs = std::atof (next().c_str());
        else if (a == "--bs") bs = std::atoi (next().c_str());
        else if (a == "--preset") preset = next();
        else if (a == "--latency") printLat = true;
        else if (a == "--postimpulse") postImpulse = next();
        else if (a == "--impat") impAt = std::atof (next().c_str());
        else if (a == "--impamp") impAmp = std::atof (next().c_str());
        else if (a == "--set") { auto s = next(); auto p = s.find ('='); sets.push_back ({ s.substr (0, p), (float) std::atof (s.substr (p + 1).c_str()) }); }
        else if (a == "--note" || a == "--chord")
        {
            auto v = split (next(), ':');
            const double t = std::atof (v[0].c_str()), d = std::atof (v[1].c_str());
            std::vector<int> ns; float vel;
            if (a == "--note") { vel = (float) std::atof (v[3].c_str()); ns.push_back (std::atoi (v[2].c_str())); }
            else { vel = (float) std::atof (v[2].c_str()); for (auto& x : split (v[3], ',')) ns.push_back (std::atoi (x.c_str())); }
            for (int nn : ns) { notes.push_back ({ (int) std::lround (t * sr), true, nn, vel }); if (d > 0) notes.push_back ({ (int) std::lround ((t + d) * sr), false, nn, 0 }); }
        }
        else if (a == "--auto") { auto v = split (next(), ':'); autos.push_back ({ v[0], std::atof (v[1].c_str()), std::atof (v[2].c_str()), std::atof (v[3].c_str()), std::atof (v[4].c_str()) }); }
        else if (a == "--toggle") { auto v = split (next(), ':'); toggles.push_back ({ v[0], std::atof (v[1].c_str()) }); }
        else if (a == "--hostbypass") { auto v = split (next(), ':'); byp0 = std::atof (v[0].c_str()); byp1 = std::atof (v[1].c_str()); }
        else { std::fprintf (stderr, "unknown arg %s\n", a.c_str()); return 1; }
    }
    CyberWavetableProcessor proc;
    proc.setPlayConfigDetails (0, 2, sr, bs);
    proc.prepareToPlay (sr, bs);
    auto setPlain = [&] (const std::string& id, float v) {
        auto* p = proc.apvts.getParameter (id);
        if (p == nullptr) { std::fprintf (stderr, "no param %s\n", id.c_str()); std::exit (2); }
        p->setValueNotifyingHost (p->convertTo0to1 (v));
    };
    if (! preset.empty())
    {
        int idx = -1; const auto& fp = cw::factoryPresets();
        if (std::isdigit ((unsigned char) preset[0])) idx = std::atoi (preset.c_str());
        else for (size_t k = 0; k < fp.size(); ++k) if (preset == fp[k].name) idx = (int) k;
        if (idx < 0 || ! proc.presets.loadFactory (idx)) { std::fprintf (stderr, "bad preset %s\n", preset.c_str()); return 2; }
    }
    for (auto& s : sets) setPlain (s.first, s.second);
    if (printLat) { std::printf ("latency %d\n", proc.getLatencySamples()); return 0; }
    if (! postImpulse.empty())
    {
        std::ifstream fi (postImpulse, std::ios::binary);
        if (! fi) { std::fprintf (stderr, "cannot read %s\n", postImpulse.c_str()); return 4; }
        std::vector<char> raw ((std::istreambuf_iterator<char> (fi)), std::istreambuf_iterator<char>());
        auto u16 = [&] (size_t o) { return (int) ((unsigned char) raw[o] | ((unsigned char) raw[o + 1] << 8)); };
        auto u32 = [&] (size_t o) { return (uint32_t) ((unsigned char) raw[o] | ((unsigned char) raw[o + 1] << 8) | ((unsigned char) raw[o + 2] << 16) | ((unsigned int) (unsigned char) raw[o + 3] << 24)); };
        size_t pos = 12; int fmt = 0, ch = 0, bits = 0; size_t dpos = 0, dlen = 0;
        while (pos + 8 <= raw.size())
        {
            const std::string id (raw.data() + pos, 4); const uint32_t len = u32 (pos + 4);
            if (id == "fmt ") { fmt = u16 (pos + 8); ch = u16 (pos + 10); bits = u16 (pos + 22); }
            if (id == "data") { dpos = pos + 8; dlen = len; break; }
            pos += 8 + len + (len & 1);
        }
        if (dpos == 0 || ch < 1) { std::fprintf (stderr, "bad wav\n"); return 4; }
        const int bytes = bits / 8; const int n = (int) (dlen / (size_t) (bytes * ch));
        juce::AudioBuffer<float> in (2, n); in.clear();
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < 2; ++c)
            {
                const int cc = std::min (c, ch - 1); const size_t o = dpos + (size_t) (i * ch + cc) * (size_t) bytes;
                float v = 0;
                if (fmt == 3 && bits == 32) { std::memcpy (&v, raw.data() + o, 4); }
                else if (fmt == 1 && bits == 16) { v = (float) (int16_t) u16 (o) / 32768.0f; }
                else if (fmt == 1 && bits == 24) { int32_t t = (int32_t) (((unsigned char) raw[o]) | ((unsigned char) raw[o + 1] << 8) | ((unsigned char) raw[o + 2] << 16)); if (t & 0x800000) t |= ~0xFFFFFF; v = (float) t / 8388608.0f; }
                else if (fmt == 1 && bits == 32) { v = (float) (int32_t) u32 (o) / 2147483648.0f; }
                in.setSample (c, i, v);
            }
        std::vector<float> L ((size_t) n), Rr ((size_t) n);
        for (int i = 0; i < n; ++i) { L[(size_t) i] = in.getSample (0, i); Rr[(size_t) i] = in.getSample (1, i) ; }
        proc.dspEngineForTest().setParams (proc.currentParams());   // apply --set / preset (e.g. tplimit) to the engine
        proc.dspEngineForTest().renderPostChain (L.data(), Rr.data(), n);
        writeWav (out, L, Rr, sr);
        std::printf ("wrote %s latency %d\n", out.c_str(), proc.getLatencySamples());
        return 0;
    }
    const int total = (int) std::lround (secs * sr);
    std::vector<float> oL ((size_t) total, 0.0f), oR ((size_t) total, 0.0f);
    juce::AudioBuffer<float> buf (2, bs);
    std::stable_sort (notes.begin(), notes.end(), [] (const NoteEv& a, const NoteEv& b) { return a.at < b.at; });
    size_t ni = 0;
    for (int pos = 0; pos < total; pos += bs)
    {
        const int n = std::min (bs, total - pos);
        buf.setSize (2, n, false, false, true); buf.clear();
        const double tb = (double) pos / sr;
        for (auto& au : autos)
        {
            const double u = au.t1 > au.t0 ? std::clamp ((tb - au.t0) / (au.t1 - au.t0), 0.0, 1.0) : (tb >= au.t0 ? 1.0 : 0.0);
            setPlain (au.id, (float) (au.v0 + (au.v1 - au.v0) * u));
        }
        for (auto& tg : toggles)
            if (tb <= tg.t && tg.t < tb + (double) n / sr + 1e-9)
            {
                auto* p = proc.apvts.getParameter (tg.id);
                p->setValueNotifyingHost (p->getValue() > 0.5f ? 0.0f : 1.0f);
            }
        juce::MidiBuffer midi;
        while (ni < notes.size() && notes[ni].at < pos + n)
        {
            const int off = std::max (0, notes[ni].at - pos);
            midi.addEvent (notes[ni].on ? juce::MidiMessage::noteOn (1, notes[ni].note, notes[ni].vel) : juce::MidiMessage::noteOff (1, notes[ni].note), off);
            ++ni;
        }
        const bool byp = byp0 >= 0 && tb >= byp0 && (byp1 < 0 || tb < byp1);
        if (byp) proc.processBlockBypassed (buf, midi); else proc.processBlock (buf, midi);
        for (int i = 0; i < n; ++i) { oL[(size_t) (pos + i)] = buf.getSample (0, i); oR[(size_t) (pos + i)] = buf.getSample (1, i); }
    }
    if (! writeWav (out, oL, oR, sr)) return 3;
    std::printf ("wrote %s latency %d\n", out.c_str(), proc.getLatencySamples());
    return 0;
}
