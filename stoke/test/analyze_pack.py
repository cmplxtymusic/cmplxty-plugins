#!/usr/bin/env python3
# CMPLXTY STOKE 1.1.0 verification pack analyzer (Eric B1-B9 exact methods).
import os, sys, json, glob, subprocess
import numpy as np, soundfile as sf
from scipy import signal

OUT = sys.argv[1]
DRY = "/home/box/shared/plugins/eric-audit-2026-12-18/dry"
SR = 48000
LAT = 48

def db(x): return 20.0 * np.log10(max(float(x), 1e-30))
def ld(f, base=OUT):
    x, _ = sf.read(os.path.join(base, f if f.endswith(".wav") else f + ".wav"), dtype="float64", always_2d=True)
    return x

files = sorted(os.path.basename(f) for f in glob.glob(os.path.join(OUT, "*.wav")))
M = {"files": len(files), "latency": LAT}

# --- B1: Stability, Idle, Stress Ceiling ---
nan_cnt = 0
denorm_cnt = 0
peaks = {}
for f in files:
    x = ld(f)
    nan_cnt += int((~np.isfinite(x)).sum())
    ax = np.abs(x)
    denorm_cnt += int(((ax > 0) & (ax < 1.175494e-38)).sum())
    peaks[f] = float(np.nanmax(ax))

idle = {}
for f in files:
    if f.startswith("idle_"):
        x = ld(f)
        idle[f] = {"peak": peaks[f], "rms_dbfs": round(db(np.sqrt(np.mean(x**2))), 2)}

M["B1"] = {
    "nan_inf": nan_cnt,
    "denormals": denorm_cnt,
    "idle": idle,
    "max_peak_dbfs": round(db(max(peaks.values())), 3),
    "max_peak_file": max(peaks, key=peaks.get),
    "over_plus6": {f: round(db(p), 3) for f, p in peaks.items() if db(p) > 6.05},
}

# --- B2: DC Offset (unwindowed & Hann) ---
def dc_stats(x):
    worst = -999.0; at = 0.0
    for st in np.arange(0.1, 1.0001, 0.05):
        seg = x[int(st * SR):]
        if len(seg) < 100: continue
        v = max(db(abs(seg[:, c].mean())) for c in range(x.shape[1]))
        if v > worst: worst = v; at = float(st)
    seg = x[int(0.5 * SR):]
    w = np.hanning(len(seg))
    hann = max(db(abs((seg[:, c] * w).sum() / max(w.sum(), 1e-12))) for c in range(x.shape[1]))
    return round(worst, 2), round(at, 2), round(hann, 2)

b2 = {}
for f in files:
    if f.startswith(("idle_", "impulse_", "static_")): continue
    u, at, h = dc_stats(ld(f))
    b2[f] = {"unwindowed": u, "at": at, "hann": h}
M["B2"] = b2

# --- B3: Aliasing at 5 kHz & 7 kHz ---
def spectrum(x):
    n = len(x); w = np.hanning(n)
    X = np.fft.rfft(x * w)
    mag = np.abs(X) / (np.sum(w) / 2.0)
    freq = np.fft.rfftfreq(n, 1.0 / SR)
    return freq, mag

def alias(f, fin):
    x = ld(f)
    a = int(0.4 * SR); b = min(len(x), int(2.4 * SR))
    out = {}
    for c, name in enumerate("LR"):
        freq, mag = spectrum(x[a:b, c])
        k0 = int(np.argmin(np.abs(freq - fin)))
        fund = mag[max(0, k0 - 3):k0 + 4].max()
        mask = np.ones_like(mag, dtype=bool)
        mask[:int(20 * len(freq) / (SR / 2))] = False
        for h in range(1, 8):
            kh = fin * h
            if kh >= SR / 2: break
            kk = int(np.argmin(np.abs(freq - kh)))
            mask[max(0, kk - 6):kk + 7] = False
        spur = mag[mask].max() if mask.any() else 0.0
        khz = float(freq[mask][np.argmax(mag[mask])]) if mask.any() else 0.0
        near = mask & (freq >= 20000)
        nearpk = mag[near].max() if near.any() else 0.0
        out[name] = {
            "spur_db": round(db(spur / fund), 2),
            "spur_hz": round(khz, 1),
            "near_nyquist_db": round(db(nearpk / fund), 2),
            "fund": round(db(fund), 2),
        }
    return out

M["B3"] = {f: alias(f, 5000 if "_5k_" in f else 7000) for f in files if f.startswith("alias_")}

# --- B4: 1 kHz THD & loudness-matched 2-6 kHz delta ---
def thd(f):
    x = ld(f); a = int(0.4 * SR); b = min(len(x), int(2.4 * SR))
    res = {}
    for c, name in enumerate("LR"):
        freq, mag = spectrum(x[a:b, c])
        def amp(hz):
            k = int(np.argmin(np.abs(freq - hz)))
            return mag[max(0, k - 3):k + 4].max()
        fund = amp(1000)
        hs = sum(amp(1000 * h) ** 2 for h in range(2, 11))
        res[name] = round(db(np.sqrt(hs) / fund), 2)
    return res

M["B4_thd"] = {f: thd(f) for f in files if f.startswith("thd_")}

def ff_lufs(path):
    p = subprocess.run(["ffmpeg", "-hide_banner", "-nostats", "-i", path, "-filter_complex", "ebur128", "-f", "null", "-"],
                       capture_output=True, text=True)
    for line in p.stderr.splitlines():
        if line.strip().startswith("I:"):
            try: return float(line.split("I:")[1].split("LUFS")[0])
            except: pass
    return None

def band_delta_2_6k(wet_f, stem):
    xw = ld(wet_f)[LAT:]
    xd = ld(stem, DRY)[:len(xw)]
    # Loudness match by RMS (or LUFS)
    lw = ff_lufs(os.path.join(OUT, wet_f))
    ldry = ff_lufs(os.path.join(DRY, stem + ".wav"))
    if lw is not None and ldry is not None:
        xw = xw * (10.0 ** ((ldry - lw) / 20.0))
    f1, P1 = signal.welch(xd.mean(1), fs=SR, nperseg=8192)
    f2, P2 = signal.welch(xw.mean(1), fs=SR, nperseg=8192)
    m = (f1 >= 2000) & (f1 <= 6000)
    delta_band = 10.0 * np.log10(max(P2[m].sum(), 1e-30) / max(P1[m].sum(), 1e-30))
    # Narrowband spike (1/3-octave smoothed or 100 Hz window)
    ratio_db = 10.0 * np.log10(np.maximum(P2[m], 1e-20) / np.maximum(P1[m], 1e-20))
    return {"delta_2_6k_db": round(float(delta_band), 2), "max_bin_2_6k_db": round(float(ratio_db.max()), 2)}

b4_tonal = {}
for f in files:
    if f.startswith("preset_00_init_") or f.startswith("b4_pushed_") or f.startswith("preset_11_air_presence_") or f.startswith("preset_03_synth_lead_"):
        for s in ["bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead"]:
            if f.endswith(s + ".wav"):
                b4_tonal[f] = band_delta_2_6k(f, s)
M["B4_tonal"] = b4_tonal

# --- B5: Bass Mono <120 Hz, Nulls, 50% Wet Comb, Clean FR ---
def low_corr(x):
    sos = signal.butter(8, 120, "low", fs=SR, output="sos")
    L = signal.sosfiltfilt(sos, x[:, 0]); R = signal.sosfiltfilt(sos, x[:, 1])
    a = int(0.2 * SR); b = len(L) - int(0.2 * SR)
    L = L[a:b]; R = R[a:b]
    corr = 1.0 if (np.std(L) < 1e-12 or np.std(R) < 1e-12) else float(np.corrcoef(L, R)[0, 1])
    mono = 0.5 * (L + R)
    e_ch = 0.5 * (np.mean(L**2) + np.mean(R**2))
    e_m = np.mean(mono**2)
    loss = db(np.sqrt(e_ch)) - db(np.sqrt(e_m))
    return round(corr, 4), round(loss, 3)

b5_low = {}
for f in files:
    if f.startswith("preset_") or f.startswith("b4_pushed_"):
        c, loss = low_corr(ld(f))
        b5_low[f] = {"corr": c, "mono_loss_db": loss}
M["B5_low"] = b5_low

dry_bus = ld("full_bus", DRY)
nulls = {}
for f in ["null_neutral.wav", "null_mix0.wav", "null_bypass.wav", "null_bypass_param.wav"]:
    if f in files:
        x = ld(f)
        n = min(len(dry_bus), len(x) - LAT)
        diff = x[LAT:LAT + n] - dry_bus[:n]
        nulls[f] = {"rms_dbfs": round(db(np.sqrt(np.mean(diff**2))), 2), "peak_dbfs": round(db(np.max(np.abs(diff))), 2)}
M["B5_nulls"] = nulls

# 50% wet comb dip & neutral FR on sweep_20_20k
dry_sw = ld("sweep_20_20k", DRY)[:, 0]
def fr_compare(wet_f):
    xw = ld(wet_f)[LAT:, 0]
    n = min(len(dry_sw), len(xw))
    fd, Pd = signal.welch(dry_sw[:n], fs=SR, nperseg=16384)
    fw, Pw = signal.welch(xw[:n], fs=SR, nperseg=16384)
    m = (fd >= 20) & (fd <= 20000) & (Pd > 1e-12)
    rat = 10.0 * np.log10(np.maximum(Pw[m], 1e-30) / Pd[m])
    m_sub = (fd >= 20) & (fd <= 120) & (Pd > 1e-12)
    rat_sub = 10.0 * np.log10(np.maximum(Pw[m_sub], 1e-30) / Pd[m_sub])
    return {
        "min_db": round(float(rat.min()), 4),
        "max_db": round(float(rat.max()), 4),
        "sub_20_120_min_db": round(float(rat_sub.min()), 4),
        "sub_20_120_max_db": round(float(rat_sub.max()), 4),
    }

M["B5_clean_fr"] = fr_compare("sweep_neutral.wav")
M["B5_comb_mix50_init"] = fr_compare("sweep_mix50_init.wav")
M["B5_comb_mix50_pushed"] = fr_compare("sweep_mix50_pushed.wav")

# --- B6 & B9: Latency & Pre-ringing ---
dry_imp = ld("impulse", DRY)
imp_pos = int(np.argmax(np.abs(dry_imp[:, 0])))
b6 = {}
b9_pre = {}
for f in files:
    if f.startswith("impulse_"):
        x = ld(f)
        pL = int(np.argmax(np.abs(x[:, 0])))
        pR = int(np.argmax(np.abs(x[:, 1])))
        b6[f] = {"lag_L": pL - imp_pos, "lag_R": pR - imp_pos}
        pk = max(np.max(np.abs(x[:, 0])), 1e-12)
        pre_start = max(0, pL - int(0.005 * SR))
        pre_end = max(0, pL - 1)
        pre_pk = float(np.max(np.abs(x[pre_start:pre_end, 0]))) if pre_end > pre_start else 0.0
        b9_pre[f] = round(db(pre_pk / pk), 2)
M["B6"] = b6
M["B9_prering"] = b9_pre

# --- B7: True Peak (16x Kaiser-sinc + ffmpeg ebur128) & Gain Match LUFS ---
def tp16(x):
    # 16x Kaiser-sinc oversampling
    y = signal.resample_poly(x, 16, 1, axis=0, window=("kaiser", 9.0))
    return round(db(np.max(np.abs(y))), 2)

def ff_tp(path):
    p = subprocess.run(["ffmpeg", "-hide_banner", "-nostats", "-i", path, "-filter_complex", "ebur128=peak=true", "-f", "null", "-"],
                       capture_output=True, text=True)
    for line in p.stderr.splitlines():
        if "Peak:" in line:
            try: return float(line.split("Peak:")[1].split("dBFS")[0])
            except: pass
    return None

b7_tp = {}
for f in files:
    if f.startswith(("idle_", "impulse_", "static_", "auto_", "null_")): continue
    if "tp_off" in f or "tpoff" in f or "_neutral" in f or f.startswith("alias_") or f.startswith("thd_") or "mix50" in f:
        continue
    x = ld(f)
    t16 = tp16(x)
    tff = ff_tp(os.path.join(OUT, f))
    b7_tp[f] = {"tp16": t16, "ff": tff}
M["B7_tp"] = b7_tp
M["B7_headroom_tp_off"] = round(db(np.max(np.abs(ld("headroom_tp_off.wav")))), 3)

dry_lufs = {s: ff_lufs(os.path.join(DRY, s + ".wav")) for s in ["bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead"]}
b7_gm = {}
for f in files:
    if f.startswith("gainmatch_on_"):
        for s in dry_lufs:
            if f.endswith(s + ".wav"):
                lv = ff_lufs(os.path.join(OUT, f))
                if lv is not None and dry_lufs[s] is not None:
                    b7_gm[f] = {"lufs": lv, "dry_lufs": dry_lufs[s], "delta_lu": round(lv - dry_lufs[s], 2)}
M["B7_gainmatch"] = b7_gm

# --- B8: Eric's Method (sweep-vs-static + d1 & d2 excess + >4 kHz HF zipper) ---
sos_hp4k = signal.butter(8, 4000, "high", fs=SR, output="sos")
def d1_d2(x):
    d1 = float(np.max(np.abs(np.diff(x, axis=0))))
    d2 = float(np.max(np.abs(np.diff(x, n=2, axis=0))))
    return d1, d2

def hf4k_peak_db(x):
    hp = signal.sosfiltfilt(sos_hp4k, x, axis=0)
    return round(db(np.max(np.abs(hp))), 2)

b8 = {}
for f in files:
    if not f.startswith("auto_"): continue
    x = ld(f)
    # Trim first/last 0.15s to skip dry sine fade-in/out
    seg = x[int(0.15 * SR):len(x) - int(0.15 * SR)]
    ev_d1, ev_d2 = d1_d2(seg)
    hf_db = hf4k_peak_db(seg)
    # Gather matching static refs
    parts = f.replace(".wav", "").split("_")
    pid = parts[1]
    kind = parts[2] # sweep or toggle
    stat_files = sorted(sf_name for sf_name in files if sf_name.startswith(f"static_{pid}_"))
    if pid == "hostbypass":
        stat_files = ["static_bypass_0.wav", "static_bypass_1.wav"]
    st_d1, st_d2 = 0.0, 0.0
    st_hf = -240.0
    for sf_name in stat_files:
        if sf_name in files:
            xs = ld(sf_name)[int(0.4 * SR):len(x) - int(0.4 * SR)]
            a1, a2 = d1_d2(xs)
            st_d1 = max(st_d1, a1)
            st_d2 = max(st_d2, a2)
            st_hf = max(st_hf, hf4k_peak_db(xs))
    b8[f] = {
        "kind": kind,
        "ev_d1": round(ev_d1, 5), "st_d1": round(st_d1, 5), "excess_d1": round(max(0.0, ev_d1 - st_d1), 5),
        "ev_d2": round(ev_d2, 5), "st_d2": round(st_d2, 5), "excess_d2": round(max(0.0, ev_d2 - st_d2), 5),
        "hf4k_db": hf_db, "st_hf4k_db": st_hf,
    }
M["B8"] = b8

# --- B9: Crest delta on drums ---
def crest(x):
    return db(np.max(np.abs(x))) - db(np.sqrt(np.mean(x**2)))

dry_drums = ld("drums_kick_snare", DRY)
c_dry = crest(dry_drums)
M["B9_crest"] = {
    "dry_db": round(c_dry, 2),
    "neutral_delta_db": round(crest(ld("drums_neutral.wav")[LAT:]) - c_dry, 2),
    "init_delta_db": round(crest(ld("preset_00_init_drums_kick_snare.wav")[LAT:]) - c_dry, 2),
}

with open(os.path.join(OUT, "metrics.json"), "w") as f:
    json.dump(M, f, indent=1)

print("=== SUMMARY ===")
print("Files:", M["files"], "NaN/Inf:", M["B1"]["nan_inf"], "Denorm:", M["B1"]["denormals"])
print("B1 max peak:", M["B1"]["max_peak_dbfs"], M["B1"]["max_peak_file"], "over +6:", M["B1"]["over_plus6"])
print("B1 idle:", M["B1"]["idle"])
print("B2 worst unwindowed:", sorted(b2.items(), key=lambda kv: -kv[1]["unwindowed"])[:5])
print("B2 worst hann:", sorted(b2.items(), key=lambda kv: -kv[1]["hann"])[:5])
print("B3 aliasing:")
for k, v in sorted(M["B3"].items()): print(" ", k, v)
print("B4 THD:", M["B4_thd"])
print("B4 tonal 2-6k worst:", sorted(b4_tonal.items(), key=lambda kv: -kv[1]["delta_2_6k_db"])[:8])
print("B5 low worst corr:", sorted(b5_low.items(), key=lambda kv: kv[1]["corr"])[:6])
print("B5 nulls:", M["B5_nulls"])
print("B5 clean FR:", M["B5_clean_fr"])
print("B5 comb 50% init:", M["B5_comb_mix50_init"], "pushed:", M["B5_comb_mix50_pushed"])
print("B6 latency:", M["B6"])
print("B7 worst TP:", sorted(b7_tp.items(), key=lambda kv: -kv[1]["tp16"])[:6])
print("B7 TP over -1.0:", {k: v for k, v in b7_tp.items() if v["tp16"] > -1.0 or (v["ff"] is not None and v["ff"] > -1.0)})
print("B7 headroom TP off:", M["B7_headroom_tp_off"])
print("B7 gainmatch:", M["B7_gainmatch"])
print("B8 automation:")
for k, v in sorted(M["B8"].items()): print(" ", k, v)
print("B9 crest:", M["B9_crest"], "prering:", M["B9_prering"])
