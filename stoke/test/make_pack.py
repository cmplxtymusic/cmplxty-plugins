#!/usr/bin/env python3
# CMPLXTY STOKE 1.1.0 verification pack generator (offline, 48 kHz 32-bit float stereo).
import subprocess, sys, os, json
import numpy as np, soundfile as sf

R = "/workspace/wt-stoke-110/stoke/build/linux/StokeRender_artefacts/Release/StokeRender"
DRY = "/home/box/shared/plugins/eric-audit-2026-12-18/dry"
OUT = sys.argv[1] if len(sys.argv) > 1 else "/home/box/shared/plugins/eric-audit-2026-12-18/stoke-v1.1.0"
os.makedirs(OUT, exist_ok=True)
SR = 48000
TMP = "/tmp/stoke110_in"
os.makedirs(TMP, exist_ok=True)
desc = {}

def synth(name, x):
    p = os.path.join(TMP, name + ".wav")
    sf.write(p, x.astype(np.float32), SR, subtype="FLOAT")
    return p

def tone(f, secs, dbfs, fade=0.01):
    t = np.arange(int(secs * SR)) / SR
    a = 10 ** (dbfs / 20.0) * np.sin(2 * np.pi * f * t)
    nf = int(fade * SR)
    env = np.ones_like(a)
    if nf:
        env[:nf] = 0.5 - 0.5 * np.cos(np.pi * np.arange(nf) / nf)
        env[-nf:] = env[:nf][::-1]
    a = a * env
    return np.stack([a, a], 1)

def render(name, src, sets=None, preset=None, autos=None, toggles=None, hostbypass=None, d="", bs=None, tail=None):
    cmd = [R, src, os.path.join(OUT, name + ".wav")]
    if preset is not None:
        cmd += ["--preset", str(preset)]
    for k, v in (sets or {}).items():
        cmd += ["--set", f"{k}={v}"]
    for a in (autos or []):
        cmd += ["--auto", a]
    for t in (toggles or []):
        cmd += ["--toggle", t]
    if hostbypass:
        cmd += ["--hostbypass", hostbypass]
    if bs:
        cmd += ["--bs", str(bs)]
    if tail:
        cmd += ["--tail", str(tail)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print("ERR", name, r.stdout, r.stderr)
        sys.exit(1)
    desc[name + ".wav"] = d
    return name

dry = lambda n: os.path.join(DRY, n + ".wav")
PRESETS = [
    "Init", "Subtle", "Vocal Forward", "Synth Lead", "Bass Mids", "Snare Crack",
    "Master Glue", "Guitar Bite", "Podcast Voice", "Drum Bus", "Piano Body", "Air Presence"
]
slug = lambda p: p.lower().replace(" ", "_").replace("-", "_")
stems = ["bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead"]

NEU = {"focus": 0.0, "output": 0.0}
EXT = {"focus": 1.0, "centre": 2500.0, "width": 2.5, "glow": 1.0, "smooth": 0.0, "output": 12.0, "gainmatch": 0}

# --- B1: Idle & Stability & Stress ---
render("idle_silence", dry("silence_5s"), d="B1 idle: 5s silence, Init")
render("idle_neutral", dry("silence_5s"), sets=NEU, d="B1 idle: 5s silence, neutral (focus=0)")
render("idle_extreme", dry("silence_5s"), sets=dict(EXT, limiter=0), d="B1 idle: 5s silence, extreme TP off")
render("idle_bypass", dry("silence_5s"), hostbypass="0:5", d="B1 idle: 5s silence, host bypass")

for i, p in enumerate(PRESETS):
    for s in (stems if i == 0 else ["full_bus", "growl_lead"]):
        render(f"preset_{i:02d}_{slug(p)}_{s}", dry(s), preset=i,
               d=f"B1/B4/B5/B7: preset '{p}' on {s}")

hot = synth("hot_997_p6", tone(997.0, 4.0, 6.0, 0.02))
render("stress_extreme_tp_on", hot, sets=dict(EXT, limiter=1), d="B1/B7 stress: +6 dBFS 997 Hz, extreme, TP on")
render("stress_extreme_tp_off", hot, sets=dict(EXT, limiter=0), d="B1 stress: +6 dBFS 997 Hz, extreme, TP off")
render("stress_bus_extreme_tp_on", dry("full_bus"), sets=dict(EXT, limiter=1), d="B1/B7 stress: full_bus, extreme, TP on")
render("stress_bus_extreme_tp_off", dry("full_bus"), sets=dict(EXT, limiter=0), d="B1 stress: full_bus, extreme, TP off")

# --- B2: Synthetic DC injection ---
def dcsig(dc, f=440.0, amp_db=-12.0, secs=4.0):
    t = np.arange(int(secs * SR)) / SR
    a = 10 ** (amp_db / 20.0) * np.sin(2 * np.pi * f * t) + dc
    return np.stack([a, a], 1)

dc_in = synth("dc_const_440", dcsig(0.25))
render("dcsynth_init_tp_on", dc_in, preset=0, sets={"limiter": 1}, d="B2 DC: 440 Hz + 0.25 DC, Init TP on")
render("dcsynth_extreme_tp_on", dc_in, sets=dict(EXT, limiter=1), d="B2 DC: 440 Hz + 0.25 DC, extreme TP on")
render("dcsynth_extreme_tp_off", dc_in, sets=dict(EXT, limiter=0), d="B2 DC: 440 Hz + 0.25 DC, extreme TP off")

# --- B3: Aliasing at 5 kHz & 7 kHz (-6 dBFS) ---
for fn, fk in [("5k", "sine_5k_-6dBFS"), ("7k", "sine_7k_-6dBFS")]:
    render(f"alias_{fn}_neutral", dry(fk), sets=dict(NEU, limiter=0), d=f"B3 clean {fn}: neutral")
    render(f"alias_{fn}_init", dry(fk), preset=0, sets={"limiter": 0}, d=f"B3 {fn}: Init")
    render(f"alias_{fn}_glow_max", dry(fk), sets={"focus": 1.0, "glow": 1.0, "centre": 1650.0, "smooth": 0.0, "gainmatch": 0, "limiter": 0}, d=f"B3 {fn}: focus=1 glow=1 centre=1650")
    render(f"alias_{fn}_extreme", dry(fk), sets={"focus": 1.0, "glow": 1.0, "centre": 5000.0, "width": 3.0, "smooth": 0.0, "gainmatch": 0, "limiter": 0}, d=f"B3 {fn}: extreme focus=1 glow=1 centre=5000")

# --- B4: 1 kHz THD & 2-6 kHz tonal delta ---
render("thd_1k_neutral", dry("sine_1k_-12dBFS"), sets=dict(NEU, limiter=0), d="B4 clean 1k THD: neutral")
render("thd_1k_init", dry("sine_1k_-12dBFS"), preset=0, sets={"limiter": 0}, d="B4 1k THD: Init")
render("thd_1k_glow_max", dry("sine_1k_-12dBFS"), sets={"focus": 1.0, "glow": 1.0, "smooth": 0.0, "gainmatch": 1, "limiter": 0}, d="B4 1k THD: focus=1 glow=1")

for s in stems:
    render(f"b4_pushed_{s}", dry(s), sets={"focus": 1.0, "glow": 1.0, "centre": 1650.0, "width": 1.6, "smooth": 0.55, "gainmatch": 1, "limiter": 1},
           d=f"B4 pushed (focus=1, glow=1, centre=1650) on {s}")

# --- B5: Nulls, 50% wet comb, clean FR ---
render("null_neutral", dry("full_bus"), sets=NEU, d="B5 null: neutral (focus=0, out=0)")
render("null_mix0", dry("full_bus"), sets={"focus": 1.0, "glow": 1.0, "mix": 0.0, "output": 0.0}, d="B5 null: mix=0")
render("null_bypass", dry("full_bus"), preset=0, hostbypass="0:10", d="B5 null: host bypass")
render("null_bypass_param", dry("full_bus"), preset=0, sets={"bypass": 1}, d="B5 null: bypass param=1")

render("sweep_neutral", dry("sweep_20_20k"), sets=dict(NEU, limiter=0), d="B5/B7 neutral FR sweep 20-20k")
render("sweep_init", dry("sweep_20_20k"), preset=0, sets={"limiter": 1}, d="B2/B7 Init sweep 20-20k")
render("sweep_mix50_init", dry("sweep_20_20k"), preset=0, sets={"mix": 0.5, "limiter": 0}, d="B5 50% wet comb: Init")
render("sweep_mix50_pushed", dry("sweep_20_20k"), sets={"focus": 1.0, "glow": 0.7, "mix": 0.5, "gainmatch": 1, "limiter": 0}, d="B5 50% wet comb: pushed")

# --- B6 & B9: Impulses ---
render("impulse_neutral", dry("impulse"), sets=dict(NEU, limiter=1), d="B6/B9 impulse: neutral TP on")
render("impulse_neutral_tpoff", dry("impulse"), sets=dict(NEU, limiter=0), d="B6/B9 impulse: neutral TP off")
render("impulse_init", dry("impulse"), preset=0, sets={"limiter": 1}, d="B6/B9 impulse: Init TP on")
render("impulse_init_tpoff", dry("impulse"), preset=0, sets={"limiter": 0}, d="B6/B9 impulse: Init TP off")
render("impulse_midonly", dry("impulse"), preset=6, d="B6/B9 impulse: Master Glue (midonly=1)")
render("impulse_bypass", dry("impulse"), preset=0, hostbypass="0:2", d="B6/B9 impulse: host bypass")

# --- B7: Headroom (+6 dBFS neutral TP off) & Gain Match LUFS ---
render("headroom_tp_off", dry("sine_1k_+6dBFS"), sets=dict(NEU, limiter=0), d="B7 headroom: +6 dBFS 1 kHz neutral TP off")
render("headroom_tp_on", dry("sine_1k_+6dBFS"), sets={"focus": 0.5, "limiter": 1}, d="B7 true peak: +6 dBFS 1 kHz Init TP on")

for s in stems:
    render(f"gainmatch_on_init_{s}", dry(s), preset=0, sets={"gainmatch": 1, "limiter": 1}, d=f"B7 gainmatch Init on {s}")
    render(f"gainmatch_on_pushed_{s}", dry(s), sets={"focus": 0.85, "glow": 0.7, "gainmatch": 1, "limiter": 1}, d=f"B7 gainmatch pushed on {s}")

# --- B8: Automation (Eric's exact method: 200 Hz -12 dBFS sine, sweeps + 5-point static refs + toggles) ---
S200 = dry("sine_200_-12dBFS")
SWEEPS = [
    ("focus", 0.0, 1.0, {}),
    ("centre", 300.0, 5000.0, {"focus": 0.7, "glow": 0.5}),
    ("width", 0.5, 3.0, {"focus": 0.7}),
    ("glow", 0.0, 1.0, {"focus": 0.7}),
    ("smooth", 0.0, 1.0, {"focus": 0.7}),
    ("mix", 0.0, 1.0, {"focus": 0.7, "glow": 0.5}),
    ("output", -12.0, 6.0, {"focus": 0.5, "limiter": 0}),
]
for pid, v0, v1, base in SWEEPS:
    s0 = dict(base)
    s0[pid] = v0
    render(f"auto_{pid}_sweep", S200, preset=0, sets=s0, autos=[f"{pid}:0.5:3.5:{v0}:{v1}"],
           d=f"B8 sweep {pid} {v0}->{v1} on 200 Hz -12 dBFS")
    for k, frac in enumerate([0.0, 0.25, 0.5, 0.75, 1.0]):
        sv = dict(base)
        sv[pid] = v0 + (v1 - v0) * frac
        render(f"static_{pid}_{k}", S200, preset=0, sets=sv,
               d=f"B8 static ref {pid}={sv[pid]:.3f}")

TOGGLES = [
    ("midonly", {"focus": 0.7, "midonly": 0}),
    ("gainmatch", {"focus": 0.8, "glow": 0.5, "gainmatch": 0}),
    ("limiter", {"focus": 0.8, "output": 6.0, "limiter": 0}),
    ("bypass", {"focus": 0.7, "bypass": 0}),
]
for pid, base in TOGGLES:
    render(f"auto_{pid}_toggle", S200, preset=0, sets=base, toggles=[f"{pid}:1.5", f"{pid}:2.5"],
           d=f"B8 toggle {pid} at 1.5s & 2.5s on 200 Hz -12 dBFS")
    s_off = dict(base); s_off[pid] = 0
    s_on = dict(base); s_on[pid] = 1
    render(f"static_{pid}_0", S200, preset=0, sets=s_off, d=f"B8 static ref {pid}=0")
    render(f"static_{pid}_1", S200, preset=0, sets=s_on, d=f"B8 static ref {pid}=1")

render("auto_hostbypass_toggle", S200, preset=0, sets={"focus": 0.7}, hostbypass="1.5:2.5",
       d="B8 hostbypass toggle 1.5..2.5s on 200 Hz -12 dBFS")

# --- B9: Neutral drums for crest delta ---
render("drums_neutral", dry("drums_kick_snare"), sets=dict(NEU, limiter=0), d="B9 drums neutral")

with open(os.path.join(OUT, "descriptions.json"), "w") as f:
    json.dump(desc, f, indent=1)
print(f"Rendered {len(desc)} WAVs into {OUT}")
