#!/usr/bin/env python3
# Growl 1.2.0 verification pack generator (offline, 48 kHz stereo float).
import subprocess, sys, os, json
import numpy as np, soundfile as sf
R = "/workspace/growl120-bld/GrowlRender_artefacts/Release/GrowlRender"
DRY = "/home/box/shared/plugins/eric-audit-2026-12-18/dry"
OUT = sys.argv[1] if len(sys.argv) > 1 else "/home/box/shared/plugins/eric-audit-2026-12-18/growl-v1.2.0"
os.makedirs(OUT, exist_ok=True)
SR = 48000
desc = {}
TMP = "/tmp/gw120_in"; os.makedirs(TMP, exist_ok=True)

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
PRESETS = ["Init", "Warm Tube Bass", "Growl Wobble", "Yoi Talk", "Neuro Fold", "Hard Clip Reese", "Diode Grit",
           "Vowel Sweep 1/16", "Square Chatter", "Subtle Harmonics", "Mid Honk", "Dark Gutter", "Screech Lead",
           "Parallel Snarl", "Saw Down Yawn", "Clean Sub, Dirty Top", "Lo-Fi Radio Growl"]
TYPES = ["tanh", "tube", "fold", "hard", "diode"]
NEU = {"mix": 0.0}
CLEAN = {"driveOn": 0, "formantOn": 0, "postOn": 0, "gainmatch": 0}
EXT = {"drive": 1.0, "inGain": 12.0, "bias": 1.0, "satType": 3, "focus": 1.0, "formantAmount": 1.0, "outGain": 12.0,
       "limiter": 0, "subLevel": 6.0, "gainmatch": 0}
stems = ["bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead"]
slug = lambda p: p.lower().replace(" ", "_").replace("-", "_").replace(",", "").replace("/", "_")

render("idle_silence", dry("silence_5s"), d="B1 idle: 5 s digital silence, default Init")
render("idle_neutral", dry("silence_5s"), sets=NEU, d="B1 idle: 5 s silence, neutral (mix 0)")
render("idle_extreme", dry("silence_5s"), sets=EXT, d="B1 idle: extreme drive/bias/gain, 5 s silence")
render("idle_bypass", dry("silence_5s"), hostbypass="0:5", d="B1 idle with host bypass, 5 s")

for i, p in enumerate(PRESETS):
    for s in (["full_bus"] if i else stems):
        render(f"preset_{i:02d}_" + slug(p) + ("" if s == "full_bus" else "_" + s), dry(s), preset=i,
               d=f"B1 stability: preset '{p}' on {s}")

hot = synth("hot", tone(997, 4, 6.0, 0.02))
render("stress_extreme_tp_on", hot, sets=dict(EXT, tplimit=1), d="B1/B7 stress: +6 dBFS 997 Hz, extreme drive, safety limiter off, TP on")
render("stress_extreme_tp_off", hot, sets=dict(EXT, tplimit=0), d="B1/B7 stress: same, TP off")
render("stress_extreme_diode_tp_off", hot, sets=dict(EXT, satType=4, tplimit=0), d="B1 stress: extreme diode, TP off")
render("stress_hot_input_tp_off", hot, sets={"inGain": 24, "drive": 1.0, "outGain": 12, "limiter": 0, "gainmatch": 0, "tplimit": 0},
       d="B1 stress: +24 dB input, drive 100%, +12 dB output, limiters off")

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
        render(f"dcsynth_{nm}_diode_bias_tp_{'on' if tp else 'off'}", src, sets={"satType": 4, "bias": 0.8, "drive": 0.8, "tplimit": tp},
               d=f"B2 synthetic DC: {nm}, diode + bias 0.8, TP {'on' if tp else 'off'}")
        render(f"dcsynth_{nm}_tube_tp_{'on' if tp else 'off'}", src, sets={"satType": 1, "drive": 0.8, "tplimit": tp},
               d=f"B2 synthetic DC: {nm}, tube, TP {'on' if tp else 'off'}")
render("dc_growl_init", dry("growl_lead"), d="B2 DC: growl, default Init")
render("dc_bass_default", dry("bass_sub_reese"), d="B2 DC: bass, default Init")

for f, tag in ((5000, "5k"), (7000, "7k")):
    src = dry(f"sine_{tag}_-6dBFS")
    render(f"alias_{tag}_neutral", src, sets=NEU, d=f"B3 {f} Hz sine -6 dBFS, neutral (mix 0)")
    render(f"alias_{tag}_clean", src, sets=CLEAN, d=f"B3 {f} Hz, all sections off (clean path)")
    render(f"alias_{tag}_init", src, d=f"B3 {f} Hz, default Init")
    for ti, tn in enumerate(TYPES):
        for os_, on in ((2, "4x"), (1, "2x"), (0, "off")):
            if os_ != 2 and tag == "7k" and ti not in (3, 4): continue
            render(f"alias_{tag}_{tn}_drive80_os{on}", src, sets={"satType": ti, "drive": 0.8, "oversampling": os_, "formantOn": 0},
                   d=f"B3 {f} Hz, {tn}, drive 80%, oversampling {on}")
    render(f"alias_{tag}_hard_drive100_bias", src, sets={"satType": 3, "drive": 1.0, "bias": 0.5, "formantAmount": 1.0, "focus": 1.0},
           d=f"B3 {f} Hz, hard clip drive 100%, bias, formant full")
    render(f"alias_{tag}_fold_drive100_bias", src, sets={"satType": 2, "drive": 1.0, "bias": 0.5, "formantOn": 0},
           d=f"B3 {f} Hz, fold drive 100%, bias 0.5, formant off")
    render(f"alias_{tag}_diode_drive100_bias", src, sets={"satType": 4, "drive": 1.0, "bias": 0.5, "formantOn": 0},
           d=f"B3 {f} Hz, diode drive 100%, bias 0.5, formant off")
    for i in (4, 5, 6, 16):
        render(f"alias_{tag}_preset_" + slug(PRESETS[i]), src, preset=i, d=f"B3 {f} Hz, preset '{PRESETS[i]}'")

render("thd_1k_neutral", dry("sine_1k_-12dBFS"), sets=NEU, d="B4 1 kHz -12 dBFS, neutral (mix 0)")
render("thd_1k_clean", dry("sine_1k_-12dBFS"), sets=CLEAN, d="B4 1 kHz -12 dBFS, all sections off")
render("thd_1k_init", dry("sine_1k_-12dBFS"), d="B4 1 kHz -12 dBFS, default Init")
render("sweep_neutral", dry("sweep_20_20k"), sets=NEU, d="B4/B7 neutral frequency response, sweep 20 Hz - 20 kHz")
render("sweep_clean", dry("sweep_20_20k"), sets=CLEAN, d="B4/B7 clean path (sections off) frequency response")
render("sweep_init", dry("sweep_20_20k"), d="B4 sweep, default Init")

for s in ("bass_sub_reese", "full_bus", "growl_lead"):
    tag = "bass" if s.startswith("bass") else ("bus" if s.startswith("full") else "growl")
    for i, p in enumerate(PRESETS):
        render(f"{tag}_preset_{i:02d}_" + slug(p), dry(s), preset=i, d=f"B5 low end: preset '{p}' on {s}")
    render(f"{tag}_submono_off", dry(s), sets={"subMono": 0, "drive": 0.7}, d=f"B5 low end: sub mono off on {s}")
    render(f"{tag}_neutral", dry(s), sets=NEU, d=f"B5/B7 neutral on {s}")

render("null_neutral", dry("full_bus"), sets=NEU, d="B5 null: neutral (mix 0) vs dry")
render("null_mix0", dry("full_bus"), sets={"mix": 0.0, "drive": 1.0, "satType": 3}, d="B5 null: mix 0% with drive 100% hard clip")
render("null_clean", dry("full_bus"), sets=CLEAN, d="B5 null: all sections off (clean path) vs dry")
render("null_bypass", dry("full_bus"), hostbypass="0:20", d="B5 null: host bypass")
render("null_bypass_param", dry("full_bus"), sets={"bypass": 1}, d="B5 null: bypass parameter")
render("null_init", dry("full_bus"), d="B5 Init vs dry, informational")
render("comb_wet50", dry("sweep_20_20k"), sets=dict(CLEAN, mix=0.5), d="B5 50% wet sweep, clean path (dry/wet alignment)")
render("comb_wet50_init", dry("sweep_20_20k"), sets={"mix": 0.5}, d="B5 50% wet sweep, Init settings, informational")

for nm, st, pr in (("neutral", NEU, None), ("clean", CLEAN, None), ("init", {}, None), ("preset_hard_clip_reese", None, 5)):
    for tp in (1, 0):
        s = {"tplimit": tp} if st is None else dict(st, tplimit=tp)
        render(f"impulse_{nm}_tp_{'on' if tp else 'off'}", dry("impulse"), sets=s, preset=pr, d=f"B6/B9 impulse, {nm}, TP {'on' if tp else 'off'}")
for os_ in (0, 1):
    render(f"impulse_init_os{os_}", dry("impulse"), sets={"oversampling": os_}, d=f"B6 impulse, Init, oversampling {os_}")
render("impulse_bypass", dry("impulse"), hostbypass="0:2", d="B6 impulse, host bypass")

for tp in (1, 0):
    render(f"headroom_plus6_neutral_tp_{'on' if tp else 'off'}", dry("sine_1k_+6dBFS"), sets=dict(NEU, tplimit=tp),
           d=f"B7 +6 dBFS 1 kHz, neutral, TP {'on' if tp else 'off'}")
    render(f"headroom_plus6_clean_tp_{'on' if tp else 'off'}", dry("sine_1k_+6dBFS"), sets=dict(CLEAN, tplimit=tp, limiter=0),
           d=f"B7 +6 dBFS 1 kHz, clean path, safety limiter off, TP {'on' if tp else 'off'}")
for s in stems:
    render(f"{s}_neutral", dry(s), sets=NEU, d=f"B7 neutral loudness: {s}")
    render(f"{s}_clean", dry(s), sets=CLEAN, d=f"B7 clean path loudness: {s}")
for gm in (0, 1):
    for dv in (0.25, 0.5, 0.75):
        for s in ("bass_sub_reese", "growl_lead"):
            render(f"gainmatch_{'on' if gm else 'off'}_drive{int(dv*100)}_{s}", dry(s), sets={"drive": dv, "gainmatch": gm},
                   d=f"B7 gain match {'on' if gm else 'off'}, drive {int(dv*100)}%, {s}")
for i in (0, 4, 5, 6):
    render(f"tp_hot_" + slug(PRESETS[i]), hot, preset=i, d=f"B7 TP: preset '{PRESETS[i]}' on +6 dBFS 997 Hz")
    render(f"tp_drums_" + slug(PRESETS[i]), dry("drums_kick_snare"), preset=i, d=f"B7 TP: preset '{PRESETS[i]}' on drums")

s200 = dry("sine_200_-12dBFS")
sweeps = {"mix": (0, 1), "drive": (0, 1), "bias": (-1, 1), "inGain": (-24, 24), "outGain": (-24, 12), "crossover": (60, 200),
          "subLevel": (-48, 6), "vowel": (0, 1), "shift": (-12, 12), "focus": (0, 1), "formantAmount": (0, 1), "lfoDepth": (0, 1),
          "postCut": (20, 20000), "postRes": (0.5, 10)}
for k, (a, b) in sweeps.items():
    base = {"postOn": 1} if k in ("postCut", "postRes") else {}
    render(f"auto_{k}_sweep", s200, sets=base, autos=[f"{k}:1.5:1.6:{a}:{b}"], d=f"B8 {k} sweep {a} -> {b} over 100 ms at 1.5 s, 200 Hz -12 dBFS")
for k in ("driveOn", "formantOn", "postOn", "subMono", "limiter", "gainmatch", "tplimit", "satType", "oversampling", "postType", "lfoShape"):
    render(f"auto_{k}_toggle", s200, sets={"postOn": 1, "drive": 0.6}, toggles=[f"{k}:1.0", f"{k}:2.0"], d=f"B8 {k} toggled at 1 s and 2 s")
render("auto_bypass_toggle", s200, hostbypass="1.0:2.0", d="B8 host bypass on at 1 s, off at 2 s")
render("auto_bypass_param_toggle", s200, toggles=["bypass:1.0", "bypass:2.0"], d="B8 bypass parameter toggled at 1 s and 2 s")

for tp in (1, 0):
    render(f"transient_drums_neutral_tp_{'on' if tp else 'off'}", dry("drums_kick_snare"), sets=dict(NEU, tplimit=tp),
           d=f"B9 drums, neutral, TP {'on' if tp else 'off'}")
    render(f"transient_drums_init_tp_{'on' if tp else 'off'}", dry("drums_kick_snare"), sets={"tplimit": tp},
           d=f"B9 drums, default Init, TP {'on' if tp else 'off'}")

json.dump(desc, open("/tmp/gw120_desc.json", "w"), indent=1)
print("rendered", len(desc))
