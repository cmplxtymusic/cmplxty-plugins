#!/usr/bin/env python3
# Mix Tools 1.1.0 verification pack generator (offline, 48 kHz stereo float).
# usage: make_pack.py [OUT_DIR] [RENDER_BIN]
import subprocess, sys, os, json
import numpy as np, soundfile as sf
OUT = sys.argv[1] if len(sys.argv) > 1 else "/home/box/shared/plugins/eric-audit-2026-12-18/mix-tools-v1.1.0"
R = sys.argv[2] if len(sys.argv) > 2 else "/workspace/mt110-bld/MixToolsRender_artefacts/Release/MixToolsRender"
DRY = "/home/box/shared/plugins/eric-audit-2026-12-18/dry"
os.makedirs(OUT, exist_ok=True)
SR = 48000
desc = {}
TMP = "/tmp/mt_in"; os.makedirs(TMP, exist_ok=True)

def synth(name, x):
    p = os.path.join(TMP, name + ".wav"); sf.write(p, x, SR, subtype="FLOAT"); return p
def tone(f, secs, dbfs, fade=0.01, phase_r=0.0):
    t = np.arange(int(secs * SR)) / SR; a = 10 ** (dbfs / 20)
    l = a * np.sin(2 * np.pi * f * t); r = a * np.sin(2 * np.pi * f * t + phase_r)
    nf = int(fade * SR); env = np.ones_like(l)
    if nf: env[:nf] = 0.5 - 0.5 * np.cos(np.pi * np.arange(nf) / nf); env[-nf:] = env[:nf][::-1]
    return np.stack([l * env, r * env], 1)
def dry(n): return os.path.join(DRY, n + ".wav")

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

PRESETS = ["Init", "Master Safe -1 dBTP", "Loud Master", "Streaming -1 dBTP", "Wide Pads", "Mono Check", "Tight Low End",
           "Punchy Drums", "Snappy Snare", "Room Boost", "Tame Peaks", "Dry Up The Room", "Plucky Guitar", "Vocal Width",
           "Bass Bus", "Brickwall Smash", "Super Wide Synth", "Soft Glue"]
def slug(p): return p.lower().replace(" ", "_").replace("-", "m")
stems = ["bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead"]
WIDE = {"width": 1.6}                                  # widener active at defaults (Mono Bass 120 Hz)
LIMITED = {"drive": 12.0}                              # limiter working hard (-1 dBTP)
EXTREME = {"width": 2.0, "monoBass": 500, "attack": 1, "sustain": 1, "speed": 0, "drive": 24, "ceiling": -12, "release": 1, "gain": 0, "order": 1}

# ---------------- B1 stability / idle
render("idle_silence", dry("silence_5s"), d="B1 idle: 5 s digital silence, default (Init, neutral)")
render("idle_extreme", dry("silence_5s"), sets=EXTREME, d="B1 idle: extreme knobs, 5 s silence")
render("idle_bypass", dry("silence_5s"), hostbypass="0:5", d="B1 idle with host bypass, 5 s")
render("idle_wide_limited", dry("silence_5s"), sets={**WIDE, **LIMITED}, d="B1 idle: width 160 %, drive +12 dB, 5 s silence")
for i, p in enumerate(PRESETS):
    for s in (stems if i == 0 else ["full_bus"]):
        render(f"preset_{i:02d}_" + slug(p) + ("" if s == "full_bus" else "_" + s), dry(s), preset=i, d=f"B1 stability: preset '{p}' on {s}")
hot = synth("hot", tone(997, 4, 6.0, 0.02))
render("stress_tp_on", hot, sets=EXTREME, d="B1/B7 stress: +6 dBFS 997 Hz, extreme settings, limiter on")
render("stress_tp_off", hot, sets={**EXTREME, "lOn": 0}, d="B1/B7 stress: same, limiter off")

# ---------------- B2 DC
for k, st, src in [("dc_wide", WIDE, "full_bus"), ("dc_limited", LIMITED, "growl_lead"), ("dc_shaped", {"attack": 0.8, "sustain": -0.5}, "drums_kick_snare"),
                   ("dc_wide_limited", {**WIDE, **LIMITED}, "bass_sub_reese")]:
    for tp in (1, 0):
        render(f"{k}_lim_{'on' if tp else 'off'}", dry(src), sets={**st, "lOn": tp}, d=f"B2 DC: {k} on {src}, limiter {'on' if tp else 'off'}")
def dcsig(dc, f=440.0, amp_db=-12.0, step=None, secs=4.0):
    t = np.arange(int(secs * SR)) / SR
    a = 10 ** (amp_db / 20) * np.sin(2 * np.pi * f * t)
    nf = int(0.01 * SR); env = np.ones_like(a); env[:nf] = 0.5 - 0.5 * np.cos(np.pi * np.arange(nf) / nf); env[-nf:] = env[:nf][::-1]
    dd = np.full_like(a, dc)
    if step is not None: dd[int(step * SR):] = -dc
    return np.stack([a * env + dd, a * env + dd], 1)
dc_const = synth("dc_const", dcsig(0.1)); dc_step = synth("dc_step", dcsig(0.1, step=2.0))
for nm, src in (("const", dc_const), ("step", dc_step)):
    render(f"dcsynth_{nm}_neutral", src, d=f"B2 synthetic DC: {nm} DC 0.1 + 440 Hz -12 dBFS, neutral (Init)")
    for tp in (1, 0):
        render(f"dcsynth_{nm}_wide_lim_{'on' if tp else 'off'}", src, sets={**WIDE, "lOn": tp}, d=f"B2 synthetic DC: {nm} DC, width 160 %, limiter {'on' if tp else 'off'}")
        render(f"dcsynth_{nm}_driven_lim_{'on' if tp else 'off'}", src, sets={**LIMITED, "lOn": tp}, d=f"B2 synthetic DC: {nm} DC, drive +12 dB, limiter {'on' if tp else 'off'}")

# ---------------- B3 aliasing
for f, tag in ((5000, "5k"), (7000, "7k")):
    src = dry(f"sine_{tag}_-6dBFS")
    render(f"alias_{tag}_neutral", src, d=f"B3 {f} Hz sine -6 dBFS, neutral (Init)")
    render(f"alias_{tag}_wide", src, sets=WIDE, d=f"B3 {f} Hz, width 160 %")
    render(f"alias_{tag}_shaped", src, sets={"attack": 0.8, "sustain": 0.5}, d=f"B3 {f} Hz, attack +80 %, sustain +50 %")
    render(f"alias_{tag}_limited_drive6", src, sets={"drive": 6}, d=f"B3 {f} Hz, drive +6 dB (limited)")
    render(f"alias_{tag}_limited_drive12", src, sets=LIMITED, d=f"B3 {f} Hz, drive +12 dB (limited)")
    render(f"alias_{tag}_smash", src, preset=15, d=f"B3 {f} Hz, preset Brickwall Smash (drive +14 dB, ceiling -1.0 dB)")
    render(f"alias_{tag}_extreme", src, sets=EXTREME, d=f"B3 {f} Hz, extreme settings (drive +24 dB, ceiling -12 dB)")

# ---------------- B4 THD / response
render("thd_1k_neutral", dry("sine_1k_-12dBFS"), d="B4 1 kHz -12 dBFS, neutral")
render("thd_1k_wide", dry("sine_1k_-12dBFS"), sets=WIDE, d="B4 1 kHz -12 dBFS, width 160 %")
render("thd_1k_limited_4db", dry("sine_1k_-12dBFS"), sets={"drive": 3.0, "release": 80}, d="B4 1 kHz -12 dBFS, limiter ~3-4 dB GR, release 80 ms")
render("sine5k_neutral", dry("sine_5k_-6dBFS"), d="B4/B3 neutral 5 kHz")
render("sweep_neutral", dry("sweep_20_20k"), d="B4/B7 neutral frequency response, sweep 20 Hz - 20 kHz")
render("sweep_wide", dry("sweep_20_20k"), sets=WIDE, d="sweep, width 160 % (mono sweep: unaffected)")

# ---------------- B5 low end / nulls
for s in ("bass_sub_reese", "full_bus", "growl_lead"):
    tag = {"bass_sub_reese": "bass", "full_bus": "bus", "growl_lead": "growl"}[s]
    for i, p in enumerate(PRESETS):
        render(f"{tag}_preset_{i:02d}_" + slug(p), dry(s), preset=i, d=f"B5 low end: preset '{p}' on {s}")
    for w in (1.3, 1.6, 2.0):
        render(f"{tag}_default_width{int(w*100)}", dry(s), sets={"width": w}, d=f"B5 low end: default settings, width {int(w*100)} % (default Mono Bass 120 Hz active)")
        render(f"{tag}_default_width{int(w*100)}_shapefirst", dry(s), sets={"width": w, "order": 1}, d=f"B5 low end: default settings, width {int(w*100)} %, order Shape > Widen > Limit")
    render(f"{tag}_width200_monobass_off", dry(s), sets={"width": 2.0, "monoBass": 20}, d=f"B5 reference: width 200 %, Mono Bass explicitly Off (not a default)")
render("null_neutral", dry("full_bus"), d="B5 null: neutral (Init) vs dry")
render("null_init_preset", dry("full_bus"), preset=0, d="B5 null: preset Init vs dry")
render("null_bypass", dry("full_bus"), sets={**WIDE, **LIMITED}, hostbypass="0:10", d="B5 null: host bypass with width 160 % and drive +12 dB")
render("null_all_modules_off", dry("full_bus"), sets={"wOn": 0, "tOn": 0, "lOn": 0, "width": 1.8}, d="B5 null: widener, shaper and limiter off")
render("null_bypass_param", dry("full_bus"), sets={**WIDE, **LIMITED, "bypass": 1}, d="B5 null: Bypass parameter on with width 160 % and drive +12 dB")
render("null_limiter_off_neutral", dry("full_bus"), sets={"lOn": 0}, d="B5 null: limiter off, otherwise neutral")

# ---------------- B6 / B9 impulses
for nm, st, pr in (("neutral", {}, None), ("wide", WIDE, None), ("shapefirst", {"order": 1}, None), ("limited", LIMITED, None),
                   ("widener_off", {"wOn": 0}, None), ("shaper_off", {"tOn": 0}, None), ("limiter_off", {"lOn": 0}, None),
                   ("all_off", {"wOn": 0, "tOn": 0, "lOn": 0}, None), ("preset_punchy_drums", None, 7)):
    for tp in (1, 0):
        s = dict(st or {}); s["lOn"] = tp
        render(f"impulse_{nm}_lim_{'on' if tp else 'off'}", dry("impulse"), sets=s, preset=pr, d=f"B6/B9 impulse, {nm}, limiter {'on' if tp else 'off'}")
render("impulse_bypass", dry("impulse"), sets=WIDE, hostbypass="0:1", d="B6 impulse, host bypass")

# ---------------- B7 true peak / headroom / loudness
for tp in (1, 0):
    render(f"headroom_plus6_neutral_lim_{'on' if tp else 'off'}", dry("sine_1k_+6dBFS"), sets={"lOn": tp}, d=f"B7 +6 dBFS 1 kHz, neutral, limiter {'on' if tp else 'off'}")
    render(f"headroom_plus6_wide_lim_{'on' if tp else 'off'}", dry("sine_1k_+6dBFS"), sets={"lOn": tp, **WIDE}, d=f"B7 +6 dBFS 1 kHz, width 160 %, limiter {'on' if tp else 'off'}")
    render(f"headroom_plus6_shaped_lim_{'on' if tp else 'off'}", dry("sine_1k_+6dBFS"), sets={"lOn": tp, "attack": 0.5}, d=f"B7 +6 dBFS 1 kHz, limiter off path / shaper, limiter {'on' if tp else 'off'}")
for s in stems:
    render(f"{s}_neutral", dry(s), d=f"B7 neutral loudness: {s}")
hot_side = synth("hot_stereo", np.stack([tone(997, 4, 6.0, 0.02)[:, 0], tone(1331, 4, 3.0, 0.02)[:, 0]], 1))
fs11025 = synth("fs4", tone(11025, 3, 0.0, 0.02, phase_r=np.pi / 2))    # 0 dBFS, L/R quadrature: inter-sample peaks
for i, p in enumerate(PRESETS):
    render("tp_hot_" + slug(p), hot, preset=i, d=f"B7 TP: preset '{p}' on +6 dBFS 997 Hz")
render("tp_hot_stereo_default_drive12", hot_side, sets=LIMITED, d="B7 TP: +6 dBFS 997 Hz L / +3 dBFS 1331 Hz R, drive +12 dB")
render("tp_fs4_quadrature_default", fs11025, d="B7 TP: 11025 Hz (fs/4) 0 dBFS, R shifted 90 degrees, default")
render("tp_fs4_quadrature_drive12", fs11025, sets=LIMITED, d="B7 TP: 11025 Hz fs/4 quadrature, drive +12 dB")
render("tp_drums_smash", dry("drums_kick_snare"), preset=15, d="B7 TP: Brickwall Smash on drums")
render("tp_drums_loud_master", dry("drums_kick_snare"), preset=2, d="B7 TP: Loud Master on drums")

# ---------------- B8 automation
s200 = dry("sine_200_-12dBFS")
sweeps = {"width": (0.0, 2.0, WIDE), "monoBass": (20, 500, {"width": 1.6}), "attack": (-1, 1, {}), "sustain": (-1, 1, {}),
          "drive": (0, 24, {}), "ceiling": (0, -12, {"drive": 12}), "release": (1, 1000, {"drive": 6}), "gain": (-24, 12, {"lOn": 0})}
for k, (a, b, base) in sweeps.items():
    render(f"auto_{k}_sweep", s200, sets=base, autos=[f"{k}:1.5:1.6:{a}:{b}"], d=f"B8 {k} sweep {a} -> {b} over 100 ms at 1.5 s, 200 Hz -12 dBFS")
for k, base in (("wOn", WIDE), ("tOn", {"attack": 0.8}), ("lOn", LIMITED), ("order", {"width": 1.6, "attack": 0.8}), ("speed", {"attack": 0.8})):
    render(f"auto_{k}_toggle", s200, sets=base, toggles=[f"{k}:1.0", f"{k}:2.0"], d=f"B8 {k} toggled at 1 s and 2 s")
render("auto_bypass_toggle", s200, sets={**WIDE, **LIMITED}, hostbypass="1.0:2.0", d="B8 host bypass on at 1 s, off at 2 s, width 160 % drive +12 dB")
render("auto_width_to_100", s200, sets={"width": 1.6}, autos=["width:1.5:1.6:1.6:1.0"], d="B8 width 160 % -> 100 % over 100 ms (default Mono Bass disengages at 100 %)")

# ---------------- B9 transients
for tp in (1, 0):
    render(f"transient_drums_neutral_lim_{'on' if tp else 'off'}", dry("drums_kick_snare"), sets={"lOn": tp}, d=f"B9 drums, neutral, limiter {'on' if tp else 'off'}")
    render(f"transient_drums_wide_lim_{'on' if tp else 'off'}", dry("drums_kick_snare"), sets={"lOn": tp, **WIDE}, d=f"B9 drums, width 160 %, limiter {'on' if tp else 'off'}")
json.dump(desc, open("/tmp/mt_desc.json", "w"), indent=1)
print("rendered", len(desc))
