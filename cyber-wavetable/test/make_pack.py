#!/usr/bin/env python3
# Cyber Wavetable 1.1.0 verification pack generator + analyser (offline, 48 kHz stereo float).
import subprocess, sys, os, json, hashlib, re
import numpy as np, soundfile as sf
from scipy import signal

R = "/tmp/cw110-build/CyberWavetableRender_artefacts/Release/CyberWavetableRender"
OUT = sys.argv[1] if len(sys.argv) > 1 else "/home/box/shared/plugins/eric-audit-2026-12-18/cyber-wavetable-v1.1.0"
os.makedirs(OUT, exist_ok=True)
SR = 48000
desc = {}

def render(name, secs=3.0, preset=None, sets=None, notes=None, autos=None, toggles=None, hostbypass=None, d=""):
    cmd = [R, os.path.join(OUT, name + ".wav"), "--secs", str(secs)]
    if preset is not None: cmd += ["--preset", str(preset)]
    for k, v in (sets or {}).items(): cmd += ["--set", f"{k}={v}"]
    for n in notes or []: cmd += ["--note", n]
    for a in autos or []: cmd += ["--auto", a]
    for t in toggles or []: cmd += ["--toggle", t]
    if hostbypass: cmd += ["--hostbypass", hostbypass]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode: print("ERR", name, r.stdout, r.stderr); sys.exit(1)
    desc[name + ".wav"] = d
    return name

def post(name, x, sets=None, d=""):
    src = "/tmp/cw_post_in.wav"; sf.write(src, x, SR, subtype="FLOAT")
    cmd = [R, os.path.join(OUT, name + ".wav"), "--postimpulse", src]
    for k, v in (sets or {}).items(): cmd += ["--set", f"{k}={v}"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode: print("ERR", name, r.stdout, r.stderr); sys.exit(1)
    desc[name + ".wav"] = d

def ld(name):
    x, sr = sf.read(os.path.join(OUT, name if name.endswith(".wav") else name + ".wav"), dtype="float64", always_2d=True)
    return x

PRESETS = ["Init","Neon Supersaw","Night City Pad","Chrome Pluck","Grid Runner Bass","Replicant Lead","Data Stream Arp","Synthwave Brass",
           "Vocoder Ghost","Glitch Sync","Megacorp Reese","Hologram Bells","Acid Implant","Chiptune Hacker","Rain On Chrome","Overdrive Protocol",
           "Deep Net Drone","Cyber Organ","Laser Grid Stab","Android Choir","Sub Zero Kick Bass","Static Interference","Pressure Wave","Neural Keys",
           "Blackout Siren","Metro Rain Lead"]

# ---------------- B1
render("idle_silence", 5, d="B1 idle: no notes, 5 s")
render("idle_extreme", 5, sets={"aUni":7,"bOn":1,"bUni":7,"sub":1,"noise":1,"fDrive":1,"reso":1,"width":1,"volume":6,"aLevel":1,"bLevel":1}, d="B1 idle: extreme knobs, no notes, 5 s")
render("idle_bypass", 5, hostbypass="0:5", d="B1 idle with host bypass, 5 s")
for i, p in enumerate(PRESETS):
    render(f"preset_{i:02d}_" + re.sub(r"[^a-z0-9]+", "_", p.lower()).strip("_"), 3.5, preset=i,
           notes=["0.05:2.5:48:0.9", "0.05:2.5:55:0.8", "0.05:2.5:60:0.8"], d=f"B1 stability: preset '{p}', 3-note chord")
render("stress_tp_on", 5, sets={"aUni":7,"bOn":1,"bUni":7,"sub":1,"noise":0.5,"fDrive":1,"reso":0.9,"width":1,"volume":6,"cutoff":20000,"aLevel":1,"bLevel":1,"tplimit":1},
       notes=["0.05:4:48:1","0.05:4:55:1","0.05:4:60:1","0.05:4:64:1","0.05:4:67:1","0.05:4:72:1"], d="B1/B7 stress: max unison, drive, volume +6 dB, 8 notes, TP on")
render("stress_tp_off", 5, sets={"aUni":7,"bOn":1,"bUni":7,"sub":1,"noise":0.5,"fDrive":1,"reso":0.9,"width":1,"volume":6,"cutoff":20000,"aLevel":1,"bLevel":1,"tplimit":0},
       notes=["0.05:4:48:1","0.05:4:55:1","0.05:4:60:1","0.05:4:64:1","0.05:4:67:1","0.05:4:72:1"], d="B1/B7 stress: same, TP off")

# ---------------- B2 DC
dc_cases = {
 "dc_drive_max": ({"fDrive":1,"aPos":0.75,"cutoff":20000}, ["0.05:3:36:1"]),
 "dc_chip_bank": ({"aBank":5,"aPos":1.0,"fDrive":0.6,"cutoff":20000}, ["0.05:3:40:1"]),
 "dc_sync_bank": ({"aBank":3,"aPos":0.9,"fDrive":0.8,"cutoff":20000,"reso":0.6}, ["0.05:3:33:1"]),
 "dc_bass_grid": (None, ["0.05:0.4:36:1","0.6:0.4:36:1","1.2:0.4:39:1","1.8:0.4:36:1","2.4:0.6:31:1"]),
 "dc_metal_bank": ({"aBank":4,"aPos":1.0,"fDrive":1,"cutoff":20000}, ["0.05:3:45:1"]),
}
for k, (st, nt) in dc_cases.items():
    for tp in (1, 0):
        s = dict(st or {}); s["tplimit"] = tp
        render(f"{k}_tp_{'on' if tp else 'off'}", 3.5, preset=4 if k == "dc_bass_grid" else None, sets=s, notes=nt, d=f"B2 DC: {k}, TP {'on' if tp else 'off'}")

# ---------------- B3 aliasing
NOTES = {"a5": 81, "c6": 84, "e6": 88, "e7": 100}
WAVES = {"sine": (0, 0.0), "saw": (0, 0.5), "square": (0, 0.75), "sync": (3, 0.8), "metal": (4, 0.8), "chip": (5, 1.0), "vocal": (2, 0.5), "digital": (1, 1.0)}
for w, (bank, pos) in WAVES.items():
    for nn, note in NOTES.items():
        for drv in ("clean", "drive"):
            render(f"alias_{w}_{nn}_{drv}", 3, sets={"aBank": bank, "aPos": pos, "cutoff": 20000, "fDrive": 1 if drv == "drive" else 0, "volume": -6},
                   notes=[f"0.05:2.8:{note}:1"], d=f"B3 {w} {nn.upper()}, drive {'100%' if drv=='drive' else '0'}")
for nn, note in NOTES.items():
    render(f"alias_reso_{nn}", 3, sets={"aPos": 0.5, "cutoff": 3000, "reso": 1.0, "fDrive": 1}, notes=[f"0.05:2.8:{note}:1"], d=f"B3 saw {nn.upper()}, drive 100%, resonance 100%")

# ---------------- B4
t = np.arange(int(3.0 * SR)) / SR
s1k = 10 ** (-12 / 20) * np.sin(2 * np.pi * 1000 * t)
x = np.stack([s1k, s1k], 1)
post("thd_post_1k_sine_tp_on", x, {"tplimit": 1}, "B4 post-chain (output stage) 1 kHz sine -12 dBFS, TP on")
post("thd_post_1k_sine_tp_off", x, {"tplimit": 0}, "B4 post-chain (output stage) 1 kHz sine -12 dBFS, TP off")
render("thd_1k_sine_osc", 3, sets={"aPos": 0.0, "cutoff": 20000, "volume": -6}, notes=["0.05:2.8:71:1"], d="B4 sine-wave osc (Analog pos 0), B5 = 987.8 Hz")
for nm, pi in (("band_default_init", 0), ("band_medium_neon_supersaw", 1), ("band_pushed_overdrive_protocol", 15)):
    render(nm, 3.5, preset=pi, notes=["0.05:3:48:0.9", "0.05:3:55:0.9"], d=f"B4 tone: preset {PRESETS[pi]}")

# ---------------- B5 bass mono
bass = {"bass_wide_neon_supersaw": (1, 36), "bass_megacorp_reese": (10, 33), "bass_grid_runner": (4, 36), "bass_sub_zero": (20, 31), "bass_deep_net_drone": (16, 36)}
for k, (pi, note) in bass.items():
    render(k, 4, preset=pi, notes=[f"0.05:3.5:{note}:1"], d=f"B5 bass: preset {PRESETS[pi]}, low note {note}")
render("bass_wide_unison_max", 4, sets={"aUni":7,"aDetune":0.6,"bOn":1,"bUni":7,"bDetune":0.6,"width":1,"sub":0.5,"cutoff":20000}, notes=["0.05:3.5:33:1"], d="B5 bass: max unison + full width, low note")
render("null_bypass", 3, hostbypass="0:3", notes=["0.05:2:48:1"], d="B5 host bypass: output silent (instrument has no audio input)")

# ---------------- B6 latency
imp = np.zeros((int(0.5 * SR), 2)); imp[4800] = [0.5, -0.4]
for tp in (1, 0):
    post(f"impulse_post_tp_{'on' if tp else 'off'}", imp, {"tplimit": tp}, f"B6 post-chain impulse at sample 4800, TP {'on' if tp else 'off'}")
imp2 = np.zeros((int(0.5 * SR), 2)); imp2[4800] = [0.05, 0.05]
for tp in (1, 0):
    post(f"impulse_post_small_tp_{'on' if tp else 'off'}", imp2, {"tplimit": tp}, f"B6 post-chain small impulse, TP {'on' if tp else 'off'}")
for pi in range(0, 26, 5):
    render(f"onset_preset_{pi:02d}", 1.5, preset=pi, sets={"ampA": 1}, notes=["0.1:1:48:1"], d=f"B6 note onset at 0.1 s, preset {PRESETS[pi]}")

# ---------------- B7
for tp in (1, 0):
    sh = 10 ** (6 / 20) * np.sin(2 * np.pi * 997 * t)
    fi = np.ones_like(sh); nf = int(0.020 * SR); fi[:nf] = 0.5 - 0.5 * np.cos(np.pi * np.arange(nf) / nf); sh = sh * fi   # 20 ms fade-in: no step into the DC blockers
    post(f"headroom_hot_tp_{'on' if tp else 'off'}", np.stack([sh, sh * 0.9], 1), {"tplimit": tp}, f"B7 post-chain +6 dBFS 997 Hz sine, TP {'on' if tp else 'off'}")
for i, p in enumerate(PRESETS):
    if p in ("Grid Runner Bass", "Overdrive Protocol", "Neon Supersaw", "Acid Implant", "Megacorp Reese", "Pressure Wave"):
        render("tp_preset_" + re.sub(r"[^a-z0-9]+", "_", p.lower()), 5, preset=i, sets={"volume": 6},
               notes=["0.05:4.5:36:1", "0.05:4.5:43:1", "0.05:4.5:48:1", "0.05:4.5:55:1"], d=f"B7 TP: preset '{p}', volume +6 dB, 4-note chord")

# ---------------- B8 automation (0 -> 100 % over 100 ms at 1.5 s)
base8 = {"aPos": 0.0, "cutoff": 20000, "volume": -6}
sweeps = {
 "aPos": (0, 1, {}), "cutoff": (200, 20000, {}), "reso": (0, 1, {}), "fDrive": (0, 1, {}), "aLevel": (0, 1, {}), "volume": (-36, 6, {}),
 "width": (0, 1, {"aUni": 7, "aDetune": 0.5}), "aDetune": (0, 1, {"aUni": 7}), "sub": (0, 1, {}), "noise": (0, 1, {}), "aFine": (-100, 100, {}),
 "fEnv": (-1, 1, {}), "ampS": (0, 1, {}),
}
for k, (v0, v1, extra) in sweeps.items():
    s = dict(base8); s.update(extra)
    if k in s: s[k] = v0
    render(f"auto_{k}_sweep", 3, sets=s, notes=["0.05:2.8:45:0.9"], autos=[f"{k}:1.5:1.6:{v0}:{v1}"], d=f"B8 {k} sweep {v0} -> {v1} over 100 ms at 1.5 s")
render("auto_tplimit_toggle", 3, sets={"aPos": 0.0, "volume": 0, "fDrive": 0.5, "cutoff": 20000}, notes=["0.05:2.8:45:1"], toggles=["tplimit:1.0", "tplimit:2.0"], d="B8 TP LIMIT toggled off at 1 s, on at 2 s")
render("auto_bypass_toggle", 3, sets={"aPos": 0.0, "cutoff": 20000, "volume": -3}, notes=["0.05:2.8:45:1"], hostbypass="1.0:2.0", d="B8 host bypass on at 1 s, off at 2 s")
render("auto_aOn_toggle", 3, sets={"aPos": 0.0, "cutoff": 20000, "bOn": 1}, notes=["0.05:2.8:45:1"], toggles=["aOn:1.5"], d="B8 Osc A switched off at 1.5 s")
render("auto_fDrive_toggle_on", 3, sets={"aPos": 0.0, "cutoff": 20000, "volume": -6, "fDrive": 0.0}, notes=["0.05:2.8:45:1"], toggles=["fDrive:1.5"], d="B8 Drive switched on (0 -> parameter toggle) at 1.5 s")
render("auto_fDrive_toggle_off", 3, sets={"aPos": 0.0, "cutoff": 20000, "volume": -6, "fDrive": 0.8}, notes=["0.05:2.8:45:1"], toggles=["fDrive:1.5"], d="B8 Drive switched off at 1.5 s")

# ---------------- B9 transients
for tp in (1, 0):
    render(f"transient_pluck_tp_{'on' if tp else 'off'}", 3, preset=3, sets={"tplimit": tp}, notes=["0.05:0.3:60:1", "0.6:0.3:64:1", "1.2:0.3:67:1", "1.8:0.3:72:1"], d=f"B9 Chrome Pluck notes, TP {'on' if tp else 'off'}")
json.dump(desc, open("/tmp/cw_desc.json", "w"), indent=1)
print("rendered", len(desc))
