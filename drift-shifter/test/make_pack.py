#!/usr/bin/env python3
# Drift 1.2.0 verification pack generator (offline, 48 kHz stereo float).
import subprocess, sys, os, json
import numpy as np, soundfile as sf
R = "/workspace/drift120-bld/DriftRender_artefacts/Release/DriftRender"
DRY = "/home/box/shared/plugins/eric-audit-2026-12-18/dry"
OUT = sys.argv[1] if len(sys.argv) > 1 else "/home/box/shared/plugins/eric-audit-2026-12-18/drift-v1.2.0"
os.makedirs(OUT, exist_ok=True)
SR = 48000
desc = {}
TMP = "/tmp/drift_in"; os.makedirs(TMP, exist_ok=True)

def synth(name, x):
    p = os.path.join(TMP, name + ".wav"); sf.write(p, x, SR, subtype="FLOAT"); return p
def tone(f, secs, dbfs, fade=0.01):
    t = np.arange(int(secs * SR)) / SR; a = 10 ** (dbfs / 20) * np.sin(2 * np.pi * f * t)
    nf = int(fade * SR); env = np.ones_like(a)
    if nf: env[:nf] = 0.5 - 0.5 * np.cos(np.pi * np.arange(nf) / nf); env[-nf:] = env[:nf][::-1]
    a = a * env; return np.stack([a, a], 1)

def render(name, src, sets=None, preset=None, autos=None, toggles=None, hostbypass=None, notes=None, d="", bs=None, tail=None):
    cmd = [R, src, os.path.join(OUT, name + ".wav")]
    if preset is not None: cmd += ["--preset", str(preset)]
    for k, v in (sets or {}).items(): cmd += ["--set", f"{k}={v}"]
    for a in autos or []: cmd += ["--auto", a]
    for t in toggles or []: cmd += ["--toggle", t]
    for n in notes or []: cmd += ["--note", n]
    if hostbypass: cmd += ["--hostbypass", hostbypass]
    if bs: cmd += ["--bs", str(bs)]
    if tail: cmd += ["--tail", str(tail)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode: print("ERR", name, r.stdout, r.stderr); sys.exit(1)
    desc[name + ".wav"] = d
    return name

dry = lambda n: os.path.join(DRY, n + ".wav")
PRESETS = ["Init", "Subtle Widener", "Detuned Chorus", "Barber Pole Up", "Barber Pole Down", "Metallic Ring", "Inharmonic Bells",
           "Robot Detune", "Keytracked Harmonics", "Mid Band Shimmer", "Air Shift", "Low End Safe", "Feedback Swirl", "Dark Downshift",
           "Stereo Drift", "Alien Radio"]
ACTIVE = {"coarse": 250, "spread": 30, "feedback": 0.4, "mix": 1.0}   # a clearly active setting for toggle tests

# ---------------- B1
render("idle_silence", dry("silence_5s"), d="B1 idle: 5 s digital silence, default (Init, neutral)")
render("idle_extreme", dry("silence_5s"), sets={"coarse": 10000, "fine": 500, "spread": 500, "feedback": 0.95, "slope": 2, "xoLow": 8000, "xoHigh": 16000}, d="B1 idle: extreme knobs, 5 s silence")
render("idle_bypass", dry("silence_5s"), hostbypass="0:5", d="B1 idle with host bypass, 5 s")
render("idle_active_silence", dry("silence_5s"), sets=ACTIVE, d="B1 idle: active setting, 5 s silence")
stems = ["bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead"]
for i, p in enumerate(PRESETS):
    for s in (["full_bus"] if i else stems):
        render(f"preset_{i:02d}_" + p.lower().replace(" ", "_") + ("" if s == "full_bus" else "_" + s), dry(s), preset=i,
               notes=["0.5:on:67", "1.5:off:67"] if i == 8 else None, d=f"B1 stability: preset '{p}' on {s}")
hot = synth("hot", tone(997, 4, 6.0, 0.02))
render("stress_tp_on", hot, sets={"coarse": 300, "feedback": 0.95, "spread": 100, "tplimit": 1}, d="B1/B7 stress: +6 dBFS 997 Hz, shift +300, feedback 95%, TP on")
render("stress_tp_off", hot, sets={"coarse": 300, "feedback": 0.95, "spread": 100, "tplimit": 0}, d="B1/B7 stress: same, TP off")

# ---------------- B2 DC
for k, st, src in [("dc_shift_feedback", {"coarse": 120, "feedback": 0.9}, "growl_lead"), ("dc_downshift", {"coarse": -1500, "feedback": 0.6}, "bass_sub_reese"),
                   ("dc_spread_wide", {"fine": 3, "spread": 40, "mix": 0.5}, "full_bus"), ("dc_hot_feedback", {"coarse": 300, "feedback": 0.95}, None)]:
    for tp in (1, 0):
        s = dict(st); s["tplimit"] = tp
        render(f"{k}_tp_{'on' if tp else 'off'}", hot if src is None else dry(src), sets=s, d=f"B2 DC: {k}, TP {'on' if tp else 'off'}")

# ---------------- B2 dedicated synthetic DC tests (DC offset + tone; constant DC and DC step)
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
    render(f"dcsynth_{nm}_neutral", src, d=f"B2 synthetic DC: {nm} DC 0.1 + 440 Hz -12 dBFS, neutral (Init)")
    for tp in (1, 0):
        render(f"dcsynth_{nm}_shift_tp_{'on' if tp else 'off'}", src, sets={"coarse": 120, "feedback": 0.9, "tplimit": tp}, d=f"B2 synthetic DC: {nm} DC, shift +120 feedback 90%, TP {'on' if tp else 'off'}")
        render(f"dcsynth_{nm}_driven_tp_{'on' if tp else 'off'}", src, sets={"coarse": 300, "feedback": 0.95, "spread": 100, "tplimit": tp}, d=f"B2 synthetic DC: {nm} DC, driven shift +300 spread 100 feedback 95%, TP {'on' if tp else 'off'}")

# ---------------- B3 aliasing
for f, tag in ((5000, "5k"), (7000, "7k")):
    src = dry(f"sine_{tag}_-6dBFS")
    render(f"alias_{tag}_neutral", src, d=f"B3 {f} Hz sine -6 dBFS, neutral (Init)")
    render(f"alias_{tag}_shift0_mix50", src, sets={"mix": 0.5}, d=f"B3 {f} Hz, shift 0, mix 50%")
    for sh in (100, 1000, -2500):
        render(f"alias_{tag}_shift{sh:+d}".replace("+", "p").replace("-", "m"), src, sets={"coarse": sh}, d=f"B3 {f} Hz, shift {sh:+d} Hz, no feedback")
        render(f"alias_{tag}_shift{sh:+d}_fb95".replace("+", "p").replace("-", "m"), src, sets={"coarse": sh, "feedback": 0.95}, d=f"B3 {f} Hz, shift {sh:+d} Hz, feedback 95% (soft clip in the feedback path)")
    render(f"alias_{tag}_fb95_shift30_spread200", src, sets={"coarse": 30, "spread": 200, "feedback": 0.95}, d=f"B3 {f} Hz, shift 30, spread 200, feedback 95%")
    render(f"alias_{tag}_fb95_fullband", src, sets={"coarse": 700, "feedback": 0.95, "lowBand": 0, "highBand": 0}, d=f"B3 {f} Hz, full-band shift 700, feedback 95%")

# ---------------- B4
render("thd_1k_neutral", dry("sine_1k_-12dBFS"), d="B4 1 kHz -12 dBFS, neutral")
render("thd_1k_shift1000", dry("sine_1k_-12dBFS"), sets={"coarse": 1000}, d="B4 1 kHz -12 dBFS, shift +1000 (linear path)")
render("sine5k_neutral", dry("sine_5k_-6dBFS"), d="B4/B3 neutral 5 kHz")
render("sweep_neutral", dry("sweep_20_20k"), d="B4/B7 neutral frequency response, sweep 20 Hz - 20 kHz")
render("sweep_shift500", dry("sweep_20_20k"), sets={"coarse": 500}, d="sweep, shift +500")

# ---------------- B5
for s in ("bass_sub_reese", "full_bus"):
    for i, p in enumerate(PRESETS):
        render(f"{'bass' if s.startswith('bass') else 'bus'}_preset_{i:02d}_" + p.lower().replace(" ", "_"), dry(s), preset=i,
               notes=["0.5:on:67"] if i == 8 else None, d=f"B5 low end: preset '{p}' on {s}")
    render(f"{'bass' if s.startswith('bass') else 'bus'}_spread_max", dry(s), sets={"spread": 500, "fine": 20, "feedback": 0.5}, d=f"B5 low end: max spread on {s}")
render("null_neutral", dry("full_bus"), d="B5 null: neutral (Init) vs dry")
render("null_mix0", dry("full_bus"), sets={"coarse": 800, "feedback": 0.5, "mix": 0.0}, d="B5 null: mix 0% with shift +800 and feedback 50%")
render("null_bypass", dry("full_bus"), sets=ACTIVE, hostbypass="0:10", d="B5 null: host bypass with active setting")
render("null_shift_off", dry("full_bus"), sets={"coarse": 800, "shiftOn": 0}, d="B5 null: Shift off with coarse +800")
render("comb_wet50_neutral", dry("sweep_20_20k"), sets={"mix": 0.5}, d="B5 50% wet, neutral / unshifted")
render("comb_wet50_shift300", dry("sweep_20_20k"), sets={"mix": 0.5, "coarse": 300}, d="B5 50% wet, shift +300")

# ---------------- B6 / B9 impulses
for nm, st in (("neutral", {}), ("shift300", {"coarse": 300}), ("shift300_fb50", {"coarse": 300, "feedback": 0.5}), ("default_preset2", None)):
    for tp in (1, 0):
        s = {"tplimit": tp} if st is None else dict(st, tplimit=tp)
        render(f"impulse_{nm}_tp_{'on' if tp else 'off'}", dry("impulse"), sets=s, preset=2 if st is None else None, d=f"B6/B9 impulse, {nm}, TP {'on' if tp else 'off'}")

# ---------------- B7
for tp in (1, 0):
    render(f"headroom_plus6_neutral_tp_{'on' if tp else 'off'}", dry("sine_1k_+6dBFS"), sets={"tplimit": tp}, d=f"B7 +6 dBFS 1 kHz, neutral, TP {'on' if tp else 'off'}")
    render(f"headroom_plus6_shift500_tp_{'on' if tp else 'off'}", dry("sine_1k_+6dBFS"), sets={"tplimit": tp, "coarse": 500}, d=f"B7 +6 dBFS 1 kHz, shift +500, TP {'on' if tp else 'off'}")
for s in stems:
    render(f"{s}_neutral", dry(s), d=f"B7 neutral loudness: {s}")
for i in (3, 5, 6, 15, 12):
    render(f"tp_hot_{PRESETS[i].lower().replace(' ', '_')}", hot, preset=i, d=f"B7 TP: preset '{PRESETS[i]}' on +6 dBFS 997 Hz")
    render(f"tp_drums_{PRESETS[i].lower().replace(' ', '_')}", dry("drums_kick_snare"), preset=i, d=f"B7 TP: preset '{PRESETS[i]}' on drums")

# ---------------- B8 automation
s200 = dry("sine_200_-12dBFS")
sweeps = {"coarse": (-10000, 10000), "fine": (-500, 500), "spread": (-500, 500), "mix": (0, 1), "feedback": (0, 0.95),
          "xoLow": (40, 8000), "xoHigh": (80, 16000), "keyAmt": (-100, 100)}
for k, (a, b) in sweeps.items():
    base = {"coarse": 200} if k in ("mix", "feedback", "xoLow", "xoHigh", "spread") else {}
    if k == "keyAmt": base = {"keyOn": 1}
    render(f"auto_{k}_sweep", s200, sets=base, autos=[f"{k}:1.5:1.6:{a}:{b}"], notes=["0:on:67"] if k == "keyAmt" else None, d=f"B8 {k} sweep {a} -> {b} over 100 ms at 1.5 s, 200 Hz -12 dBFS")
for k in ("shiftOn", "lowBand", "highBand", "wide", "soloMid", "tplimit", "slope"):
    base = dict(ACTIVE)
    if k == "wide": base["spread"] = 60
    render(f"auto_{k}_toggle", s200, sets=base, toggles=[f"{k}:1.0", f"{k}:2.0"], d=f"B8 {k} toggled at 1 s and 2 s, active setting")
render("auto_bypass_toggle", s200, sets=ACTIVE, hostbypass="1.0:2.0", d="B8 host bypass on at 1 s, off at 2 s, active setting")
render("auto_mix_to_zero", s200, sets={"coarse": 200}, autos=["mix:1.5:1.6:1:0"], d="B8 mix 100% -> 0% over 100 ms")

# ---------------- B9 transients
for tp in (1, 0):
    render(f"transient_drums_neutral_tp_{'on' if tp else 'off'}", dry("drums_kick_snare"), sets={"tplimit": tp}, d=f"B9 drums, neutral, TP {'on' if tp else 'off'}")
    render(f"transient_drums_shift150_tp_{'on' if tp else 'off'}", dry("drums_kick_snare"), sets={"tplimit": tp, "coarse": 150, "spread": 20}, d=f"B9 drums, shift +150 spread 20, TP {'on' if tp else 'off'}")
json.dump(desc, open("/tmp/drift_desc.json", "w"), indent=1)
print("rendered", len(desc))
