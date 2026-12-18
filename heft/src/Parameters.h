#pragma once
#include <array>

namespace heft
{
struct Definition
{
    const char *id;
    const char *name;
    float low, high, initial;
    const char *unit;
};

inline constexpr std::array<Definition, 22> definitions{{
    {"slam", "SLAM", 0.f, 1.f, 0.f, ""},
    {"fuzz", "FUZZ", 0.f, 1.f, 0.f, ""},
    {"wide", "WIDE", 0.f, 1.f, 0.f, ""},
    {"smear", "DISPERSER", 0.f, 1.f, 0.f, ""},
    {"shift", "FREQ SHIFT", -400.f, 400.f, 0.f, "Hz"},
    {"transient", "TRANSIENT", 0.f, 1.f, 0.f, ""},
    {"tight", "TIGHT", 0.f, 1.f, 0.f, ""},
    {"mix", "MIX", 0.f, 1.f, 1.f, ""},
    {"output", "OUTPUT", -24.f, 6.f, 0.f, "dB"},
    {"drive", "DRIVE RANGE", 1.f, 4.f, 2.f, "x"},
    {"threshold", "THRESHOLD", -36.f, -6.f, -18.f, "dB"},
    {"ratio", "RATIO", 1.f, 12.f, 4.f, ":1"},
    {"attack", "ATTACK", 1.f, 50.f, 10.f, "ms"},
    {"release", "RELEASE", 20.f, 400.f, 120.f, "ms"},
    {"tone", "NOISE TONE", 100.f, 10000.f, 2200.f, "Hz"},
    {"focus", "DISP FOCUS", 80.f, 4000.f, 700.f, "Hz"},
    {"rate", "LFO RATE", 0.05f, 12.f, 1.f, "Hz"},
    {"envtime", "ENV RELEASE", 10.f, 500.f, 100.f, "ms"},
    {"motion", "MOTION", 0.f, 1.f, 0.5f, ""},
    {"autogain", "AUTO-GAIN", 0.f, 1.f, 1.f, ""},
    {"limiter", "TP LIMIT", 0.f, 1.f, 0.f, ""},
    {"bypass", "BYPASS", 0.f, 1.f, 0.f, ""},
}};

enum Parameter
{
    Slam,
    Fuzz,
    Wide,
    Smear,
    Shift,
    Transient,
    Tight,
    Mix,
    Output,
    Drive,
    Threshold,
    Ratio,
    Attack,
    Release,
    Tone,
    Focus,
    Rate,
    EnvTime,
    Motion,
    AutoGain,
    Limiter,
    Bypass,
    Count
};

struct Route
{
    int source = 0, destination = 0;
    float amount = 0.f;
};

struct Settings
{
    std::array<float, Count> value{};
    std::array<Route, 4> routes{};
    Settings()
    {
        for (int i = 0; i < Count; ++i)
            value[i] = definitions[i].initial;
    }
};
} // namespace heft
