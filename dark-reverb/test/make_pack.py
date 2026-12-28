#!/usr/bin/env python3
# Dark Reverb 1.1.0 verification pack generator (offline, 48 kHz stereo float).
import subprocess, sys, os, json
import numpy as np, soundfile as sf
R = "/workspace/dr110-bld/DarkReverbRender_artefacts/Release/DarkReverbRender"
DRY = "/home/box/shared/plugins/eric-audit-2026-12-18/dry"
OUT = sys.argv[1] if len(sys.argv) > 1 else "/home/box/shared/plugins/eric-audit-2026-12-18/dark-reverb-v1.1.0"
os.makedirs(OUT, exist_ok=True)
SR = 48000
desc = {}
TMP = "/tmp/dr110_in"; os.makedirs(TMP, exist_ok=True)

def synth(name, x):
    p = os.path.join(TMP, name + ".wav"); sf.write(p, x, SR, subtype="FLOAT"); return p
def tone(f, secs, dbfs, fade=0.01):
    t = np.arange(int(secs * SR)) / SR; a = 10 ** (dbfs / 20) * np.sin(2 * np.pi * f * t)
    nf = int(fade * SR); env = np.ones_like(a)
    if nf: env[:nf] = 0.5 - 0.5 * np.cos(np.pi * np.arange(nf) / nf); env[-nf:] = env[:nf][::-1]
    a = a * env; return np.stack([a, a], 1)

def render(name, src, sets=None, preset=None, autos=None, toggles=None, hostbypass=None, d="", bs=None, tail=None):
    cmd = [R, src, os.path.join(OUT, name + ".wav")]
    if preset is not None: cmd += ["--preset", str(preset)]
    for k, v in (sets or {}).items(): cmd += ["--set", f"{k}={v}"]
    for a in autos or []: cmd += ["--auto", a]
    for t in toggles or []: cmd += ["--toggle", t]
    if hostbypass: cmd += ["--hostbypass", hostbypass]
    if bs: cmd += ["--bs", str(bs)]
    if tail: cmd += ["--tail", str(tail)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode: print("ERR", name, r.stdout, r.stderr); sys.exit(1)
    desc[name + ".wav"] = d
    return name

dry = lambda n: os.path.join(DRY, n + ".wav")
PRESETS = ["Init", "Dark Room", "Black Hall", "Abyss", "Cathedral of Ash", "Metal Tank", "Rusted Plate",
           "Dark Shimmer", "Fifth Heaven", "Underworld", "Long Pre-Delay Vocal", "Drum Smash Room",
           "Mono Cave", "Wobbly Tape Verb", "Haunted Pad", "Thin Ambience"]
NEU = {"mix": 0.0}
WET = {"mix": 1.0, "decay": 8.0, "size": 0.9}
EXT = {"mix": 1.0, "decay": 30.0, "size": 1.0, "metal": 1.0, "mod": 1.0, "diffusion": 1.0,
       "shimOn": 1, "shimAmt": 1.0, "dark": 16000, "lowCut": 20, "gain": 6.0}
stems = ["bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead"]

render("idle_silence", dry("silence_5s"), d="B1 idle: 5 s digital silence, default Init")
render("idle_neutral", dry("silence_5s"), sets=NEU, d="B1 idle: 5 s silence, neutral (mix 0)")
render("idle_extreme", dry("silence_5s"), sets=EXT, d="B1 idle: extreme decay/size/metal/shimmer, 5 s silence")
render("idle_freeze", dry("silence_5s"), sets={"freeze": 1, "mix": 1.0, "decay": 30}, d="B1 idle: freeze on, 5 s silence")
render("idle_bypass", dry("silence_5s"), hostbypass="0:5", d="B1 idle with host bypass, 5 s")

for i, p in enumerate(PRESETS):
    for s in (["full_bus"] if i else stems):
        render(f"preset_{i:02d}_" + p.lower().replace(" ", "_").replace("-", "_") + ("" if s == "full_bus" else "_" + s),
               dry(s), preset=i, tail=2.0, d=f"B1 stability: preset '{p}' on {s}")

hot = synth("hot", tone(997, 4, 6.0, 0.02))
render("stress_extreme_tp_on", hot, sets=dict(EXT, tplimit=1), tail=2.0, d="B1/B7 stress: +6 dBFS 997 Hz, extreme reverb, TP on")
render("stress_extreme_tp_off", hot, sets=dict(EXT, tplimit=0), tail=2.0, d="B1/B7 stress: same, TP off")
render("stress_freeze_tp_on", hot, sets={"mix": 1, "decay": 30, "freeze": 1, "shimOn": 1, "shimAmt": 1, "tplimit": 1}, tail=3.0,
       d="B1/B7 stress: freeze + shimmer, +6 dBFS, TP on")

def dcsig(dc, f=440.0, amp_db=-12.0, step=None, secs=4.0):
    t = np.arange(int(secs * SR)) / SR
    a = 10 ** (amp_db / 20) * np.sin(2 * np.pi * f * t)
    nf = int(0.01 * SR); env = np.ones_like(a); env[:nf] = 0.5 - 0.5 * np.cos(np.pi * np.arange(nf) / nf); env[-nf:] = env[:nf][::-1]
    d = np.full_like(a, dc)
    if step is not None: d[int(step * SR):] = -dc
    return np.stack([a * env + d, a * env + d], 1)
dc_const = synth("dc_const", dcsig(0.1))
dc_step = synth("dc_step", dcsig(0.1, step=2.0))
for nm, src in (("const", dc_const), ("step", dc_step)):
    render(f"dcsynth_{nm}_neutral", src, sets=NEU, d=f"B2 synthetic DC: {nm} DC 0.1 + 440 Hz -12 dBFS, neutral (mix 0)")
    render(f"dcsynth_{nm}_init", src, d=f"B2 synthetic DC: {nm}, default Init")
    for tp in (1, 0):
        render(f"dcsynth_{nm}_wet_tp_{'on' if tp else 'off'}", src, sets=dict(WET, tplimit=tp), d=f"B2 synthetic DC: {nm}, 100% wet, TP {'on' if tp else 'off'}")
        render(f"dcsynth_{nm}_extreme_tp_{'on' if tp else 'off'}", src, sets=dict(EXT, tplimit=tp), d=f"B2 synthetic DC: {nm}, extreme, TP {'on' if tp else 'off'}")
render("dc_growl_wet", dry("growl_lead"), sets=WET, tail=1.0, d="B2 DC: growl, 100% wet")
render("dc_bass_default", dry("bass_sub_reese"), tail=1.0, d="B2 DC: bass, default Init")

for f, tag in ((5000, "5k"), (7000, "7k")):
    src = dry(f"sine_{tag}_-6dBFS")
    render(f"alias_{tag}_neutral", src, sets=NEU, d=f"B3 {f} Hz sine -6 dBFS, neutral (mix 0)")
    render(f"alias_{tag}_init", src, d=f"B3 {f} Hz, default Init")
    render(f"alias_{tag}_wet", src, sets=WET, tail=1.0, d=f"B3 {f} Hz, 100% wet")
    render(f"alias_{tag}_shimmer", src, sets={"mix": 1, "shimOn": 1, "shimAmt": 0.8, "decay": 10, "mod": 0.6}, tail=1.0, d=f"B3 {f} Hz, shimmer")
    render(f"alias_{tag}_metal_mod", src, sets={"mix": 1, "metal": 1, "mod": 1, "decay": 8, "dark": 16000}, tail=1.0, d=f"B3 {f} Hz, metal + modulation")
    render(f"alias_{tag}_extreme", src, sets=EXT, tail=1.0, d=f"B3 {f} Hz, extreme")

render("thd_1k_neutral", dry("sine_1k_-12dBFS"), sets=NEU, d="B4 1 kHz -12 dBFS, neutral (mix 0)")
render("thd_1k_init", dry("sine_1k_-12dBFS"), d="B4 1 kHz -12 dBFS, default Init")
render("thd_1k_wet", dry("sine_1k_-12dBFS"), sets=WET, tail=1.0, d="B4 1 kHz, 100% wet")
render("sweep_neutral", dry("sweep_20_20k"), sets=NEU, d="B4/B7 neutral frequency response, sweep 20 Hz - 20 kHz")
render("sweep_init", dry("sweep_20_20k"), d="B4 sweep, default Init")
render("sweep_wet", dry("sweep_20_20k"), sets=WET, tail=1.0, d="B4 sweep, 100% wet")

for s in ("bass_sub_reese", "full_bus", "growl_lead"):
    tag = "bass" if s.startswith("bass") else ("bus" if s.startswith("full") else "growl")
    for i, p in enumerate(PRESETS):
        render(f"{tag}_preset_{i:02d}_" + p.lower().replace(" ", "_").replace("-", "_"), dry(s), preset=i, tail=1.5,
               d=f"B5 low end: preset '{p}' on {s}")
    render(f"{tag}_wet_wide", dry(s), sets={"mix": 1.0, "width": 1.0, "decay": 8}, tail=1.5, d=f"B5 low end: 100% wet, width 100% on {s}")
    render(f"{tag}_neutral", dry(s), sets=NEU, d=f"B5/B7 neutral on {s}")

render("null_neutral", dry("full_bus"), sets=NEU, d="B5 null: neutral (mix 0) vs dry")
render("null_mix0", dry("full_bus"), sets={"mix": 0.0, "decay": 20, "shimOn": 1, "shimAmt": 1}, d="B5 null: mix 0% with long decay and shimmer")
render("null_bypass", dry("full_bus"), hostbypass="0:20", d="B5 null: host bypass")
render("null_bypass_param", dry("full_bus"), sets={"bypass": 1, "mix": 1}, d="B5 null: bypass parameter")
render("null_init", dry("full_bus"), d="B5 Init (35% wet) vs dry, informational")
render("comb_wet50", dry("sweep_20_20k"), sets={"mix": 0.5}, d="B5 50% wet sweep, informational for a time-based effect")

for nm, st, pr in (("neutral", NEU, None), ("init", {}, None), ("wet", WET, None), ("preset_abyss", None, 3)):
    for tp in (1, 0):
        s = {"tplimit": tp} if st is None else dict(st, tplimit=tp)
        render(f"impulse_{nm}_tp_{'on' if tp else 'off'}", dry("impulse"), sets=s, preset=pr, tail=0.5,
               d=f"B6/B9 impulse, {nm}, TP {'on' if tp else 'off'}")
render("impulse_bypass", dry("impulse"), hostbypass="0:2", d="B6 impulse, host bypass")

for tp in (1, 0):
    render(f"headroom_plus6_neutral_tp_{'on' if tp else 'off'}", dry("sine_1k_+6dBFS"), sets=dict(NEU, tplimit=tp),
           d=f"B7 +6 dBFS 1 kHz, neutral, TP {'on' if tp else 'off'}")
    render(f"headroom_plus6_wet_tp_{'on' if tp else 'off'}", dry("sine_1k_+6dBFS"), sets=dict(WET, tplimit=tp), tail=1.0,
           d=f"B7 +6 dBFS 1 kHz, 100% wet, TP {'on' if tp else 'off'}")
for s in stems:
    render(f"{s}_neutral", dry(s), sets=NEU, d=f"B7 neutral loudness: {s}")
for i in (0, 3, 7, 14):
    render(f"tp_hot_{PRESETS[i].lower().replace(' ', '_')}", hot, preset=i, tail=2.0, d=f"B7 TP: preset '{PRESETS[i]}' on +6 dBFS 997 Hz")
    render(f"tp_drums_{PRESETS[i].lower().replace(' ', '_')}", dry("drums_kick_snare"), preset=i, tail=1.0, d=f"B7 TP: preset '{PRESETS[i]}' on drums")

s200 = dry("sine_200_-12dBFS")
sweeps = {"mix": (0, 1), "decay": (0.3, 30), "size": (0, 1), "width": (0, 1), "gain": (-24, 12),
          "preDelay": (0, 500), "dark": (800, 16000), "lowCut": (20, 1000), "metal": (0, 1), "mod": (0, 1),
          "diffusion": (0, 1), "shimAmt": (0, 1)}
for k, (a, b) in sweeps.items():
    base = {"mix": 1.0} if k != "mix" else {}
    render(f"auto_{k}_sweep", s200, sets=base, autos=[f"{k}:1.5:1.6:{a}:{b}"], d=f"B8 {k} sweep {a} -> {b} over 100 ms at 1.5 s, 200 Hz -12 dBFS")
for k in ("shimOn", "freeze", "tplimit", "shimPitch"):
    render(f"auto_{k}_toggle", s200, sets={"mix": 1.0, "shimOn": 1, "shimAmt": 0.6, "decay": 6}, toggles=[f"{k}:1.0", f"{k}:2.0"],
           d=f"B8 {k} toggled at 1 s and 2 s")
render("auto_bypass_toggle", s200, sets={"mix": 1.0, "decay": 6}, hostbypass="1.0:2.0", d="B8 host bypass on at 1 s, off at 2 s")
render("auto_bypass_param_toggle", s200, sets={"mix": 1.0, "decay": 6}, toggles=["bypass:1.0", "bypass:2.0"], d="B8 bypass parameter toggled at 1 s and 2 s")

for tp in (1, 0):
    render(f"transient_drums_neutral_tp_{'on' if tp else 'off'}", dry("drums_kick_snare"), sets=dict(NEU, tplimit=tp),
           d=f"B9 drums, neutral, TP {'on' if tp else 'off'}")
    render(f"transient_drums_init_tp_{'on' if tp else 'off'}", dry("drums_kick_snare"), sets={"tplimit": tp},
           d=f"B9 drums, default Init, TP {'on' if tp else 'off'}")

json.dump(desc, open("/tmp/dr110_desc.json", "w"), indent=1)
print("rendered", len(desc))
