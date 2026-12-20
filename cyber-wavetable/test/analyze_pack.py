#!/usr/bin/env python3
# Cyber Wavetable 1.1.0 pack analyser: B1-B9 metrics (methods follow Eric's VVITCH 1.4.0 verification scripts).
import os, sys, json, subprocess, glob
import numpy as np, soundfile as sf
from scipy import signal
from scipy.signal import windows
OUT = sys.argv[1]
SR = 48000
def db(x): return 20 * np.log10(max(float(x), 1e-30))
def ld(f):
    x, sr = sf.read(os.path.join(OUT, f if f.endswith(".wav") else f + ".wav"), dtype="float64", always_2d=True); return x
files = sorted(os.path.basename(f) for f in glob.glob(os.path.join(OUT, "*.wav")))
M = {}
# ---- B1
nan = 0; peaks = {}
for f in files:
    x = ld(f); nan += int((~np.isfinite(x)).sum()); peaks[f] = float(np.abs(np.nan_to_num(x)).max())
M["B1"] = {"total_nan_inf": nan, "idle": {f: {"peak": peaks[f], "rms_dbfs": db(np.sqrt(np.mean(ld(f) ** 2)))} for f in files if f.startswith("idle_")},
           "max_peak_dbfs": db(max(peaks.values())), "max_peak_file": max(peaks, key=peaks.get)}
# ---- B2
def dc(f):
    x = ld(f); worst = -999.0; at = 0
    for st in np.arange(0.1, 1.0001, 0.05):
        seg = x[int(st * SR):]
        v = max(db(abs(seg[:, c].mean())) for c in (0, 1))
        if v > worst: worst = v; at = st
    seg = x[int(0.5 * SR):]; w = np.hanning(len(seg))
    hann = max(db(abs((seg[:, c] * w).sum() / w.sum())) for c in (0, 1))
    return {"unwindowed_worst_dbfs": round(worst, 2), "worst_at_s": round(float(at), 2), "hann_dbfs": round(hann, 2)}
b2 = {f: dc(f) for f in files if not f.startswith(("idle_", "impulse_", "null_"))}
wu = max(b2, key=lambda f: b2[f]["unwindowed_worst_dbfs"]); wh = max(b2, key=lambda f: b2[f]["hann_dbfs"])
M["B2"] = {"per_file": b2, "worst_unwindowed": [wu, b2[wu]["unwindowed_worst_dbfs"]], "worst_hann": [wh, b2[wh]["hann_dbfs"]],
           "method": "unwindowed mean per channel, settle starts 0.1..1.0 s in 50 ms steps (worst); Hann DC from 0.5 s"}
# ---- B3 (Eric's method: Blackman-Harris, fundamental refined near the played note, +-7 bins around DC and each harmonic masked,
#      worst non-harmonic spectral peak relative to the fundamental)
NOTES = {"a5": 880.0, "c6": 1046.502, "e6": 1318.510, "e7": 2637.020}
def alias(f, guess):
    x = ld(f); out = {}
    for c, ch in enumerate("LR"):
        seg = x[int(0.5 * SR):int(2.8 * SR), c]; N = len(seg); w = windows.blackmanharris(N, sym=False)
        S = np.abs(np.fft.rfft(seg * w)) * 2 / w.sum(); fr = np.fft.rfftfreq(N, 1 / SR); df = fr[1]
        lo = np.searchsorted(fr, guess * 0.97); hi = np.searchsorted(fr, guess * 1.03); k = lo + np.argmax(S[lo:hi])
        a, b_, c_ = np.log(S[k - 1] + 1e-30), np.log(S[k] + 1e-30), np.log(S[k + 1] + 1e-30)
        f0 = (k + 0.5 * (a - c_) / (a - 2 * b_ + c_)) * df; amp = S[k]
        mask = np.zeros(len(S), bool)
        for h in range(0, int(SR / 2 / f0) + 2):
            cc = int(round(h * f0 / df)); mask[max(0, cc - 7):cc + 8] = True
        mask[:int(20 / df)] = True
        pk = [i for i in range(2, len(S) - 2) if not mask[i] and S[i] > S[i - 1] and S[i] >= S[i + 1]]
        top = max(pk, key=lambda i: S[i]); strongest = S.max()
        out[ch] = {"f0": round(float(f0), 2), "fund_dbfs": round(db(amp), 2), "worst_rel_fund_db": round(db(S[top] / amp), 2),
                   "worst_spur_dbfs": round(db(S[top]), 2), "spur_hz": round(float(fr[top]), 1),
                   "worst_rel_strongest_db": round(db(S[top] / strongest), 2), "floor_rel_db": round(db(np.median(S[~mask]) / amp), 1)}
    return out
b3 = {f: alias(f, NOTES[[k for k in NOTES if "_" + k in f][0]]) for f in files if f.startswith("alias_")}
wb = max(b3, key=lambda f: max(b3[f]["L"]["worst_rel_fund_db"], b3[f]["R"]["worst_rel_fund_db"]))
M["B3"] = {"per_file": b3, "worst": [wb, max(b3[wb]["L"]["worst_rel_fund_db"], b3[wb]["R"]["worst_rel_fund_db"])]}
# ---- B4
def thd(f, f0=None):
    x = ld(f); out = []
    for c in (0, 1):
        m = x[int(0.5 * SR):int(2.5 * SR), c]; n = len(m)
        w = signal.windows.blackmanharris(n); X = np.abs(np.fft.rfft(m * w)) ** 2; fr = np.fft.rfftfreq(n, 1 / SR)
        ff = f0 or fr[np.argmax(X)]
        def band(fc): return X[np.abs(fr - fc) < 12].sum()
        fund = band(ff); hs = sum(band(h * ff) for h in range(2, int(SR / 2 / ff)))
        out.append(round(10 * np.log10(hs / fund), 2))
    return out
M["B4"] = {f: thd(f, 1000 if "post" in f else None) for f in files if f.startswith("thd_")}
# ---- B5
def bassmono(f):
    x = ld(f)[int(0.25 * SR):]
    sos = signal.butter(8, 120, "low", fs=SR, output="sos")
    l = signal.sosfiltfilt(sos, x[:, 0]); r = signal.sosfiltfilt(sos, x[:, 1])
    mono = 0.5 * (l + r)
    return {"corr_lt120": round(float(np.corrcoef(l, r)[0, 1]), 4),
            "mono_loss_db": round(db(np.sqrt(np.mean(mono ** 2))) - db(np.sqrt(0.5 * (np.mean(l ** 2) + np.mean(r ** 2)))), 3),
            "corr_full": round(float(np.corrcoef(x[:, 0], x[:, 1])[0, 1]), 4)}
b5 = {f: bassmono(f) for f in files if f.startswith("bass_")}
M["B5"] = {"per_file": b5, "min_corr_lt120": min(v["corr_lt120"] for v in b5.values()), "worst_mono_loss_db": min(v["mono_loss_db"] for v in b5.values()),
           "null_bypass_peak": peaks.get("null_bypass.wav")}
# ---- B6
M["B6"] = {f: [int(np.argmax(np.abs(ld(f)[:, 0]))) - 4800, int(np.argmax(np.abs(ld(f)[:, 1]))) - 4800] for f in files if f.startswith("impulse_")}
# ---- B7
def tp16(x):
    return max(db(np.abs(signal.resample_poly(x[:, c], 16, 1, window=("kaiser", 9.0))).max()) for c in range(x.shape[1]))
def ff_tp(f):
    r = subprocess.run(["ffmpeg", "-hide_banner", "-nostats", "-i", os.path.join(OUT, f), "-af", "ebur128=peak=true", "-f", "null", "-"], capture_output=True, text=True)
    lines = r.stderr.splitlines(); tp = None
    for i, l in enumerate(lines):
        if "True peak" in l:
            for l2 in lines[i + 1:i + 3]:
                if "Peak:" in l2: tp = float(l2.split("Peak:")[1].split()[0])
    return tp
tpon = [f for f in files if not f.endswith("tp_off.wav") and not f.startswith(("idle_", "null_"))]
b7 = {f: {"tp16_dbtp": round(tp16(ld(f)), 2), "ffmpeg_dbtp": ff_tp(f)} for f in tpon if not f.endswith("_tp_off.wav")}
# TP-on files: everything not explicitly TP off (default tplimit on)
b7 = {f: v for f, v in b7.items() if "tp_off" not in f}
wt = max(b7, key=lambda f: b7[f]["tp16_dbtp"])
hr = {}
for f in files:
    if f.startswith("headroom_"):
        x = ld(f); hr[f] = {"sample_peak_dbfs": round(db(np.abs(x).max()), 2), "steady_peak_dbfs_after_50ms": round(db(np.abs(x[int(0.05 * SR):]).max()), 2),
                            "tp16_dbtp": round(tp16(x), 2), "ffmpeg_dbtp": ff_tp(f)}
M["B7"] = {"tp_on": b7, "worst_tp_on": [wt, b7[wt]["tp16_dbtp"], b7[wt]["ffmpeg_dbtp"]], "headroom": hr,
           "tp_off_peaks_dbfs": {f: round(db(peaks[f]), 2) for f in files if "tp_off" in f}}
# ---- B8 (sine tone, filter open): >4 kHz RMS in 5 ms windows; sweep compared with the settled sound after it
sos4 = signal.butter(8, 4000, "high", fs=SR, output="sos")
def b8(f):
    x = ld(f); m = x.mean(1); h = signal.sosfiltfilt(sos4, m); win = int(0.005 * SR)
    def env(a, b):
        s = h[int(a * SR):int(b * SR)]; n = len(s) // win
        return db(np.sqrt(np.mean(s[:n * win].reshape(n, win) ** 2, axis=1)).max()) if n else None
    d = np.abs(np.diff(x, axis=0)).max(1)
    r = {"hf4k_before_db": env(0.5, 1.45), "hf4k_event_db": env(1.45, 1.7), "hf4k_after_db": env(1.75, 2.85),
         "max_step_before": float(d[int(0.5 * SR):int(1.45 * SR)].max()), "max_step_event": float(d[int(1.45 * SR):int(1.7 * SR)].max()),
         "max_step_after": float(d[int(1.75 * SR):int(2.85 * SR)].max())}
    if "toggle" in f or "bypass" in f:
        r["hf4k_at_1s_db"] = env(0.98, 1.1); r["hf4k_at_2s_db"] = env(1.98, 2.1)
    return {k: (round(v, 4) if v is not None else None) for k, v in r.items()}
M["B8"] = {f: b8(f) for f in files if f.startswith("auto_")}
# ---- B9
def crest(f):
    x = ld(f); pk = np.abs(x).max(); act = np.abs(x).max(1) > 1e-4 * pk
    return {"crest_active_db": round(db(pk) - db(np.sqrt(np.mean(x[act] ** 2))), 2), "peak_dbfs": round(db(pk), 2)}
b9 = {f: crest(f) for f in files if f.startswith("transient_")}
a = ld("transient_pluck_tp_on"); b = ld("transient_pluck_tp_off")
b9["pluck_tp_on_vs_off_max_diff"] = float(np.abs(a - b).max()) if a.shape == b.shape else None
for f in files:
    if f.startswith("impulse_post"):
        x = ld(f); k = int(np.argmax(np.abs(x[:, 0]))); pre = np.abs(x[max(0, k - 240):k, :]).max()
        b9[f + " pre_ring_db"] = round(db(pre / np.abs(x[k, 0])), 1)
M["B9"] = b9
json.dump(M, open(os.path.join(OUT, "metrics_raw.json") if len(sys.argv) > 2 else "/tmp/cw_metrics_raw.json", "w"), indent=1, default=float)
print("B1", json.dumps(M["B1"]))
print("B2", M["B2"]["worst_unwindowed"], M["B2"]["worst_hann"])
for f, v in sorted(b2.items(), key=lambda kv: -kv[1]["unwindowed_worst_dbfs"])[:6]: print("   ", f, v)
print("B3 worst", M["B3"]["worst"])
for f, v in sorted(b3.items()): print("   ", f, v["L"]["worst_rel_fund_db"], v["R"]["worst_rel_fund_db"], v["L"]["worst_rel_strongest_db"])
print("B4", M["B4"])
print("B5", M["B5"]["min_corr_lt120"], M["B5"]["worst_mono_loss_db"], M["B5"]["per_file"])
print("B6", M["B6"])
print("B7 worst", M["B7"]["worst_tp_on"], M["B7"]["headroom"])
for f, v in M["B8"].items(): print("B8", f, v)
print("B9", b9)
