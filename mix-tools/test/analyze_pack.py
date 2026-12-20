#!/usr/bin/env python3
# Mix Tools 1.1.0 pack analyser: B1-B9 metrics (all O(N) FFT / filtering, runs in seconds).
import os, sys, json, subprocess, glob, time, re
from concurrent.futures import ThreadPoolExecutor
import numpy as np, soundfile as sf
from scipy import signal
from scipy.signal import windows
T0 = time.time()
OUT = sys.argv[1] if len(sys.argv) > 1 else "/home/box/shared/plugins/eric-audit-2026-12-18/mix-tools-v1.1.0"
DRY = "/home/box/shared/plugins/eric-audit-2026-12-18/dry"
SR = 48000; LAT = 125   # 77 main look-ahead + 48 final TP guard
def db(x): return 20 * np.log10(max(float(x), 1e-30))
def ld(f, base=OUT):
    x, sr = sf.read(os.path.join(base, f if f.endswith(".wav") else f + ".wav"), dtype="float64", always_2d=True); return x
def r4(v): return None if v is None else round(float(v), 4)
files = sorted(os.path.basename(f) for f in glob.glob(os.path.join(OUT, "*.wav")))
cache = {f: ld(f) for f in files}
M = {"plugin": "CMPLXTY Mix Tools 1.1.0", "reported_latency_samples": LAT, "n_wavs": len(files)}

# ---------------- B1
nan = 0; peaks = {}
for f in files:
    x = cache[f]; nan += int((~np.isfinite(x)).sum()); peaks[f] = float(np.abs(np.nan_to_num(x)).max())
idle = {f: {"peak": peaks[f], "rms_dbfs": r4(db(np.sqrt(np.mean(cache[f] ** 2))))} for f in files if f.startswith("idle_")}
M["B1"] = {"total_nan_inf": nan, "idle": idle, "max_peak_dbfs": r4(db(max(peaks.values()))), "max_peak_file": max(peaks, key=peaks.get),
           "pass": nan == 0 and all(v["rms_dbfs"] <= -120 for v in idle.values())}

# ---------------- B2
def dc(x):
    worst = -999.0; at = 0
    for st in np.arange(0.1, 1.0001, 0.05):
        seg = x[int(st * SR):]
        v = max(db(abs(seg[:, c].mean())) for c in (0, 1))
        if v > worst: worst = v; at = st
    seg = x[int(0.5 * SR):]; w = np.hanning(len(seg))
    hann = max(db(abs((seg[:, c] * w).sum() / w.sum())) for c in (0, 1))
    return {"unwindowed_worst_dbfs": round(worst, 2), "worst_at_s": round(float(at), 2), "hann_dbfs": round(hann, 2)}
def dc_settled(x, step_t=None):
    # mean and Hann mean over settled spans: 250 ms after the start and, for a DC step, 250 ms after the step
    spans = [(0.25, None)] if step_t is None else [(0.25, step_t - 0.05), (step_t + 0.25, None)]
    vals = []
    for a, b in spans:
        seg = x[int(a * SR):(int(b * SR) if b else None)]
        if len(seg) < SR // 10: continue
        w = np.hanning(len(seg))
        vals.append(max(db(abs(seg[:, c].mean())) for c in (0, 1)))
        vals.append(max(db(abs((seg[:, c] * w).sum() / w.sum())) for c in (0, 1)))
    return round(max(vals), 2)
b2 = {f: dc(cache[f]) for f in files if not f.startswith(("idle_", "impulse_", "null_"))}
def is_neutral(f):
    return "neutral" in f or "_init" in f or f.startswith("null_") or f.startswith("headroom_plus6_neutral")
neut = {f: v for f, v in b2.items() if is_neutral(f)}
proc = {f: v for f, v in b2.items() if not is_neutral(f)}
def worst(dct, key):
    if not dct: return None
    f = max(dct, key=lambda f: dct[f][key]); return [f, dct[f][key]]
M["B2"] = {"per_file": b2,
    "dry_source_dc": {n_: {"mean_dbfs": round(db(abs(ld(n_, DRY)[:, 0].mean())), 2)} for n_ in ("bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead", "sweep_20_20k")},
    "neutral_passthrough_worst_unwindowed": worst(neut, "unwindowed_worst_dbfs"), "neutral_passthrough_worst_hann": worst(neut, "hann_dbfs"),
    "processed_worst_unwindowed": worst(proc, "unwindowed_worst_dbfs"), "processed_worst_hann": worst(proc, "hann_dbfs")}
syn_p = {f: v for f, v in b2.items() if f.startswith("dcsynth") and "neutral" not in f}
syn_n = {f: v for f, v in b2.items() if f.startswith("dcsynth") and "neutral" in f}
settled = {}
for f in b2:
    if f.startswith("dcsynth"):
        settled[f] = dc_settled(cache[f], 2.0 if "_step_" in f else None)
M["B2"]["synthetic_settled_dc_dbfs"] = settled
syn_ps = {f: v for f, v in settled.items() if "neutral" not in f}
M["B2"]["synthetic_processed_settled_worst"] = [max(syn_ps, key=syn_ps.get), max(syn_ps.values())] if syn_ps else None
M["B2"]["synthetic_dc_neutral"] = syn_n; M["B2"]["synthetic_dc_processed"] = syn_p
M["B2"]["synthetic_processed_worst_unwindowed"] = worst(syn_p, "unwindowed_worst_dbfs"); M["B2"]["synthetic_processed_worst_hann"] = worst(syn_p, "hann_dbfs")
# sweeps: an unwindowed mean over a log sweep contains low-frequency sweep content; judge sweeps by Hann
nonproc_sweep = {f: v for f, v in proc.items() if not f.startswith("sweep")}
M["B2"]["processed_non_sweep_worst_unwindowed"] = worst(nonproc_sweep, "unwindowed_worst_dbfs")

# ---------------- B3 aliasing: steady sine -> harmonics are intended; every non-harmonic spur is a spur (incl. folded ones)
def alias(f):
    x = cache[f]; fin = 5000.0 if "_5k" in f else 7000.0; out = {}
    for c, ch in enumerate("LR"):
        seg = x[int(0.5 * SR):int(2.5 * SR), c]; N = len(seg); w = windows.blackmanharris(N, sym=False)
        S = np.abs(np.fft.rfft(seg * w)) * 2 / w.sum(); fr = np.fft.rfftfreq(N, 1 / SR); df = fr[1]
        k = int(np.argmax(S)); amp = S[k]
        mask = np.zeros(len(S), bool); tol = 10
        for n in range(1, int(SR / 2 / fin) + 1):
            cc = int(round(n * fin / df)); mask[max(0, cc - tol):cc + tol + 1] = True
        mask[:int(20 / df)] = True
        pk = [i for i in range(2, len(S) - 2) if S[i] > S[i - 1] and S[i] >= S[i + 1] and not mask[i]]
        best = max(pk, key=lambda i: S[i]) if pk else None
        # strongest non-harmonic bin (incl. noise floor between peaks)
        nb = np.where(mask, 0, S)
        out[ch] = {"main_hz": round(float(fr[k]), 1), "worst_spur_rel_main_db": round(float(db(nb.max() / amp)), 2),
                   "worst_spur_hz": round(float(fr[int(np.argmax(nb))]), 1), "worst_spur_peak_rel_main_db": round(float(db(S[best] / amp)), 2) if best is not None else -999.0}
    return out
b3 = {f: alias(f) for f in files if f.startswith("alias_")}
def b3w(d):
    if not d: return None
    f = max(d, key=lambda f: max(d[f]["L"]["worst_spur_rel_main_db"], d[f]["R"]["worst_spur_rel_main_db"]))
    return [f, max(d[f]["L"]["worst_spur_rel_main_db"], d[f]["R"]["worst_spur_rel_main_db"])]
clean3 = {f: v for f, v in b3.items() if any(t in f for t in ("neutral", "_wide", "shaped"))}
lim3 = {f: v for f, v in b3.items() if f not in clean3}
M["B3"] = {"per_file": b3, "worst_clean": b3w(clean3), "worst_limited": b3w(lim3)}

# ---------------- B4
def thd(x):
    out = []
    for c in (0, 1):
        m = x[int(0.5 * SR):int(2.5 * SR), c]; n = len(m)
        w = windows.blackmanharris(n); X = np.abs(np.fft.rfft(m * w)) ** 2; fr = np.fft.rfftfreq(n, 1 / SR)
        ff = fr[np.argmax(X)]
        band = lambda fc: X[np.abs(fr - fc) < 12].sum()
        fund = band(ff); hs = sum(band(h * ff) for h in range(2, int(SR / 2 / ff)))
        out.append(round(10 * np.log10(hs / fund + 1e-30), 2))
    return out
M["B4"] = {f: thd(cache[f]) for f in files if f.startswith("thd_")}
def fr_of(f):
    d = ld("sweep_20_20k", DRY); y = cache[f]; n = min(len(d), len(y) - LAT)
    dd = d[:n, 0]; yy = y[LAT:LAT + n, 0]
    fr, Pdd = signal.welch(dd, SR, nperseg=8192); fr, Pdy = signal.csd(dd, yy, SR, nperseg=8192)
    H = 20 * np.log10(np.abs(Pdy / Pdd) + 1e-30); sel = (fr >= 20) & (fr <= 20000)
    return {"max_dev_db": round(float(np.abs(H[sel]).max()), 4), "range_db": [round(float(H[sel].min()), 4), round(float(H[sel].max()), 4)]}
M["B4"]["neutral_fr"] = fr_of("sweep_neutral.wav"); M["B4"]["wide_fr_mono_sweep"] = fr_of("sweep_wide.wav")

# ---------------- B5
def bassmono_x(x):
    x = x[int(0.25 * SR):]
    sos = signal.butter(8, 120, "low", fs=SR, output="sos")
    l = signal.sosfiltfilt(sos, x[:, 0]); r = signal.sosfiltfilt(sos, x[:, 1]); mono = 0.5 * (l + r)
    return {"corr_lt120": round(float(np.corrcoef(l, r)[0, 1]), 4),
            "mono_loss_db": round(db(np.sqrt(np.mean(mono ** 2))) - db(np.sqrt(0.5 * (np.mean(l ** 2) + np.mean(r ** 2)))), 3)}
b5 = {f: bassmono_x(cache[f]) for f in files if f.startswith(("bass_", "bus_", "growl_")) and not f.endswith("_neutral.wav")}
dryb = {s: bassmono_x(ld(s, DRY)) for s in ("bass_sub_reese", "full_bus", "growl_lead")}
def null(f, src="full_bus"):
    y = cache[f]; d = ld(src, DRY); n = min(len(d), len(y) - LAT)
    e = y[LAT:LAT + n] - d[:n]
    # full file from sample 0: leading latency region must be silent too
    full = np.concatenate([y[:LAT], e])
    best = min(range(LAT - 3, LAT + 4), key=lambda L: np.abs(y[L:] - d[:len(y) - L]).max())
    return {"residual_peak_dbfs": round(db(np.abs(full).max()), 1), "residual_rms_dbfs": round(db(np.sqrt(np.mean(full ** 2))), 1),
            "lead_peak_dbfs": round(db(np.abs(y[:LAT]).max()), 1), "best_lag": best, "len_y": len(y), "len_d": len(d)}
nulls = {f: null(f) for f in files if f.startswith("null_")}
judged = {f: v for f, v in b5.items() if "monobass_off" not in f}
wb5c = min(judged, key=lambda f: judged[f]["corr_lt120"]); wb5l = max(judged, key=lambda f: judged[f]["mono_loss_db"])
M["B5"] = {"per_file": b5, "dry": dryb, "nulls": nulls, "worst_corr": [wb5c, judged[wb5c]["corr_lt120"]], "worst_mono_loss": [wb5l, judged[wb5l]["mono_loss_db"]],
           "note": "Mix Tools has no dry/wet mix control, so the 50 % wet comb check does not apply. *_monobass_off files are reference renders with Mono Bass explicitly turned Off."}

# ---------------- B6
b6 = {}
din = ld("impulse", DRY); kin = int(np.argmax(np.abs(din[:, 0])))
for f in files:
    if f.startswith("impulse_"):
        x = cache[f]; r = []
        for c in (0, 1):
            a = np.abs(x[:, c]); r.append({"peak": int(np.argmax(a)) - kin, "onset": int(np.argmax(a > 1e-4 * a.max())) - kin})
        b6[f] = {"L": r[0], "R": r[1], "lr_identical": bool(np.array_equal(x[:, 0], x[:, 1]))}
M["B6"] = {"reported_latency": LAT, "impulse_input_at": kin, "files": b6}

# limiter state per file (from the pack description written by make_pack.py)
DESC = json.load(open("/tmp/mt_desc.json")) if os.path.exists("/tmp/mt_desc.json") else {}
PRESET_LIM_OFF = {"mono_check"}
def limiter_on(f):
    if "lim_off" in f or "tp_off" in f or f.startswith("impulse_bypass"): return False
    if f.startswith("auto_gain_sweep"): return False          # rendered with limiter off
    if any(k in f for k in PRESET_LIM_OFF): return False       # preset Mono Check has the limiter off
    return True
def ceiling_db(f):
    if "smash" in f: return -1.0   # 1.1.0: Brickwall Smash ceiling set to -1.0 dB
    if "extreme" in f: return -12.0
    if f.startswith("auto_ceiling_sweep"): return 0.0          # sweep starts at ceiling 0 dB
    return -1.0

# ---------------- B7
def tp16(x):
    return max(db(np.abs(signal.resample_poly(x[:, c], 16, 1, window=("kaiser", 12.0)))[64 * 16:-64 * 16].max()) for c in range(x.shape[1]))   # trim resampler edge transients
def ff(path):
    r = subprocess.run(["ffmpeg", "-hide_banner", "-nostats", "-i", path, "-af", "ebur128=peak=true", "-f", "null", "-"], capture_output=True, text=True)
    tp = None; I = None; lines = r.stderr.splitlines()
    for i, l in enumerate(lines):
        if "True peak" in l:
            for l2 in lines[i + 1:i + 3]:
                if "Peak:" in l2:
                    v = l2.split("Peak:")[1].split()[0]; tp = -999.0 if "inf" in v else float(v)
        if l.strip().startswith("I:"): I = float(l.split("I:")[1].split()[0])
    return tp, I
with ThreadPoolExecutor(4) as ex:
    ffc = dict(zip(files, ex.map(lambda f: ff(os.path.join(OUT, f)), files)))
lim_on = [f for f in files if limiter_on(f) and not f.startswith(("idle_", "null_"))]
lim_off = [f for f in files if not limiter_on(f) and not f.startswith(("idle_", "null_"))]
b7 = {f: {"tp16_dbtp": round(tp16(cache[f]), 3), "ffmpeg_dbtp": ffc[f][0], "ceiling_db": ceiling_db(f),
          "sample_peak_dbfs": round(db(np.abs(cache[f]).max()), 3)} for f in lim_on}
def_ceil = {f: v for f, v in b7.items() if v["ceiling_db"] == -1.0}
wt = max(def_ceil, key=lambda f: max(def_ceil[f]["tp16_dbtp"], def_ceil[f]["ffmpeg_dbtp"] or -999))
over = {f: v for f, v in b7.items() if max(v["tp16_dbtp"], v["ffmpeg_dbtp"] or -999) > v["ceiling_db"] + 0.001}
hr = {f: {"sample_peak_dbfs": round(db(np.abs(cache[f]).max()), 3), "tp16_dbtp": round(tp16(cache[f]), 3)} for f in files if f.startswith("headroom_")}
loud = {}
for s in ("bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead"):
    f = s + "_neutral.wav"
    if f in files:
        loud[s] = {"lufs_delta": round(ffc[f][1] - ff(os.path.join(DRY, s + ".wav"))[1], 3),
                   "peak_delta_db": round(db(np.abs(cache[f]).max()) - db(np.abs(ld(s, DRY)).max()), 3)}
M["B7"] = {"limiter_on": b7, "limiter_off_files": {f: {"tp16_dbtp": round(tp16(cache[f]), 3), "sample_peak_dbfs": round(db(np.abs(cache[f]).max()), 3)} for f in lim_off}, "worst_default_ceiling": [wt, def_ceil[wt]["tp16_dbtp"], def_ceil[wt]["ffmpeg_dbtp"]], "over_own_ceiling": over,
           "headroom": hr, "neutral_loudness": loud}

# ---------------- B8
sos4 = signal.butter(8, 4000, "high", fs=SR, output="sos")
def b8(f):
    x = cache[f]; h = np.stack([signal.sosfiltfilt(sos4, x[:, c]) for c in (0, 1)], 1); win = int(0.005 * SR)
    def env(a, b):
        s = h[int(a * SR):int(b * SR)]; n = len(s) // win
        return db(np.sqrt(np.mean(s[:n * win].reshape(n, win, 2) ** 2, axis=(1, 2))).max()) if n else None
    def rms(a, b):
        s = h[int(a * SR):int(b * SR)]; return db(np.sqrt(np.mean(s ** 2)))
    d = np.abs(np.diff(x, axis=0)).max(1)
    tg = "toggle" in f or "bypass" in f
    e0, e1 = (0.95, 2.1) if tg else (1.45, 1.7)
    bef_end = 0.95 if tg else 1.45; aft0 = 2.15 if tg else 1.75
    r = {"hf4k_before_db": env(0.5, bef_end), "hf4k_event_db": env(e0, e1), "hf4k_after_db": env(aft0, 2.9),
         "hf4k_event_rms_db": rms(e0, e1),
         "max_step_before": float(d[int(0.5 * SR):int(bef_end * SR)].max()), "max_step_event": float(d[int(e0 * SR):int(e1 * SR)].max()),
         "max_step_after": float(d[int(aft0 * SR):int(2.9 * SR)].max())}
    r["hf_event_excess_db"] = r["hf4k_event_db"] - max(r["hf4k_before_db"], r["hf4k_after_db"])
    # click residual: subtract a 200 Hz sinusoid fitted on the steady parts is not needed; report step excess instead
    r["max_step_excess"] = r["max_step_event"] - max(r["max_step_before"], r["max_step_after"])
    return {k: r4(v) for k, v in r.items()}
M["B8"] = {f: b8(f) for f in files if f.startswith("auto_")}

# ---------------- B9
def crest(x):
    pk = np.abs(x).max(); act = np.abs(x).max(1) > 1e-4 * pk
    return round(db(pk) - db(np.sqrt(np.mean(x[act] ** 2))), 2)
dcrest = crest(ld("drums_kick_snare", DRY))
b9 = {"dry_drums_crest_db": dcrest}
for f in files:
    if f.startswith("transient_") or f.startswith("drums_kick_snare_neutral"):
        c = crest(cache[f]); b9[f] = {"crest_db": c, "delta_vs_dry": round(c - dcrest, 2)}
for f in files:
    if f.startswith("impulse_"):
        x = cache[f]; on = int(np.argmax(np.abs(x[:, 0]) > 1e-4 * np.abs(x[:, 0]).max()))
        pre = np.abs(x[max(0, on - 240):on, :]).max()
        b9[f + " pre_ring_db"] = round(db(pre / np.abs(x).max()), 1) if pre > 0 else -999.0
M["B9"] = b9
M["analysis_seconds"] = round(time.time() - T0, 2)
json.dump(M, open(os.path.join(OUT, "metrics.json"), "w"), indent=1, default=float)
print("time", M["analysis_seconds"], "s")
print("B1", json.dumps(M["B1"]))
print("B2 neutral", M["B2"]["neutral_passthrough_worst_unwindowed"], M["B2"]["neutral_passthrough_worst_hann"])
print("B2 processed", M["B2"]["processed_worst_unwindowed"], M["B2"]["processed_worst_hann"], "non-sweep", M["B2"]["processed_non_sweep_worst_unwindowed"])
print("B2 synth settled", M["B2"].get("synthetic_processed_settled_worst"), M["B2"].get("synthetic_settled_dc_dbfs"))
print("B2 synth processed", M["B2"]["synthetic_processed_worst_unwindowed"], M["B2"]["synthetic_processed_worst_hann"], "synth neutral", syn_n)
for f, v in sorted(b2.items(), key=lambda kv: -max(kv[1]["unwindowed_worst_dbfs"], kv[1]["hann_dbfs"]))[:8]: print("   ", f, v)
print("B3 clean", M["B3"]["worst_clean"], "limited", M["B3"]["worst_limited"])
for f, v in sorted(b3.items()): print("   ", f, v["L"], v["R"]["worst_spur_rel_main_db"])
print("B4", M["B4"])
for f, v in sorted(b5.items()): print("B5", f, v)
print("dry", dryb); print("nulls", json.dumps(nulls))
for f, v in b6.items(): print("B6", f, v)
print("B7 worst default", M["B7"]["worst_default_ceiling"], "over own ceiling", over)
for f, v in sorted(b7.items(), key=lambda kv: -kv[1]["tp16_dbtp"])[:12]: print("   ", f, v)
print("  headroom", hr); print("  loud", loud)
for f, v in M["B8"].items(): print("B8", f, v)
print("B9", b9)
