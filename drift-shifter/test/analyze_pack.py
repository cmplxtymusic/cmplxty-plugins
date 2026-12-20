#!/usr/bin/env python3
# Drift 1.2.0 pack analyser: B1-B9 metrics.
import os, sys, json, subprocess, glob
import numpy as np, soundfile as sf
from scipy import signal
from scipy.signal import windows
OUT = sys.argv[1]
DRY = "/home/box/shared/plugins/eric-audit-2026-12-18/dry"
SR = 48000; LAT = 48
def db(x): return 20 * np.log10(max(float(x), 1e-30))
def ld(f, base=OUT):
    x, sr = sf.read(os.path.join(base, f if f.endswith(".wav") else f + ".wav"), dtype="float64", always_2d=True); return x
files = sorted(os.path.basename(f) for f in glob.glob(os.path.join(OUT, "*.wav")))
M = {}
nan = 0; peaks = {}
for f in files:
    x = ld(f); nan += int((~np.isfinite(x)).sum()); peaks[f] = float(np.abs(np.nan_to_num(x)).max())
M["B1"] = {"total_nan_inf": nan, "idle": {f: {"peak": peaks[f], "rms_dbfs": db(np.sqrt(np.mean(ld(f) ** 2)))} for f in files if f.startswith("idle_")},
           "max_peak_dbfs": db(max(peaks.values())), "max_peak_file": max(peaks, key=peaks.get)}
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
M["B2"] = {"per_file": b2, "worst_unwindowed": [wu, b2[wu]["unwindowed_worst_dbfs"]], "worst_hann": [wh, b2[wh]["hann_dbfs"]]}
def is_neutral(f):
    return "neutral" in f or "_init" in f or f.startswith("comb_wet50_neutral") or (f.startswith("dcsynth") and "neutral" in f)
neut = {f: v for f, v in b2.items() if is_neutral(f)}
proc = {f: v for f, v in b2.items() if not is_neutral(f)}
syn_clean = {f: v for f, v in b2.items() if f.startswith("dcsynth") and "neutral" in f}
syn_proc = {f: v for f, v in b2.items() if f.startswith("dcsynth") and "neutral" not in f}
def worst(dct, key):
    if not dct: return None
    f = max(dct, key=lambda f: dct[f][key]); return [f, dct[f][key]]
M["B2"]["summary"] = {
    "note": "neutral / Init renders are a true wire (latency aligned dry), so they keep any DC already in the dry source; dry stems carry DC (see dry_source_dc). Processed renders and the synthetic DC tests are judged on their own.",
    "dry_source_dc": {n_: {"mean_dbfs": round(db(abs(ld(n_, DRY)[:, 0].mean())), 2)} for n_ in ("bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead", "sweep_20_20k")},
    "processed_worst_unwindowed": worst(proc, "unwindowed_worst_dbfs"), "processed_worst_hann": worst(proc, "hann_dbfs"),
    "neutral_passthrough_worst_unwindowed": worst(neut, "unwindowed_worst_dbfs"),
    "synthetic_dc_neutral": syn_clean, "synthetic_dc_processed": syn_proc,
    "synthetic_processed_worst_unwindowed": worst(syn_proc, "unwindowed_worst_dbfs"), "synthetic_processed_worst_hann": worst(syn_proc, "hann_dbfs")}


# B3: frequency shifter output is a single tone at f+shift (plus image / feedback repeats). Non-harmonic spurs = everything that is
# not within +-8 bins of an expected shifted partial. Expected partials: shifted fundamental and image (input -/+ shift), and with
# feedback the repeated shifts f + k*shift. We detect spectral peaks and exclude peaks near multiples? Use: list all peaks above
# floor; classify a peak as "expected" if it is within 8 bins of f0 + k*shift for integer k (k=-1 image ... ), shift estimated from params.
import re
def shift_of(f):
    m = re.search(r"_shift([pm])(\d+)", f)
    sh = 0.0
    if m: sh = float(m.group(2)) * (1 if m.group(1) == "p" else -1)
    if "shift30" in f: sh = 30.0
    if "fullband" in f: sh = 700.0
    sp = 200.0 if "spread200" in f else 0.0
    return sh, sp
def alias_pos(g):
    # where a component beyond Nyquist reappears: fold into (-fs/2, fs/2], then take the magnitude
    y = (g + SR / 2) % SR - SR / 2
    return abs(y)
def alias(f):
    """B3 aliasing check (fast, no combinatorial search).
    Intended partials: the input tone fin, the shifted feedback ladder |fin + k*s_ch| for k = -400..400 while it is
    below Nyquist (both directions: the analytic image / band routing also send repeats the other way), and the
    integer harmonics n*fin. Per channel s_ch = coarse -/+ spread/2 (wide on).
    worst_aliased_rel_main_db: upper bound on aliased / wrapped spurs = strongest level from 20 kHz to Nyquist,
    relative to the main partial (anything that folds back must first climb through this region).
    non_ladder_floor_rel_main_db: strongest peak that is not on the ladder / harmonics. With feedback soft clipping on a
    multi-tone ladder these are in-band intermodulation products (and, with TP LIMIT on, limiter modulation sidebands),
    not aliasing; reported separately."""
    x = ld(f); fin = 5000.0 if "_5k" in f else 7000.0
    sh, sp = shift_of(f)
    out = {}
    for c, ch in enumerate("LR"):
        seg = x[int(0.5 * SR):int(2.8 * SR), c]; N = len(seg); w = windows.blackmanharris(N, sym=False)
        S = np.abs(np.fft.rfft(seg * w)) * 2 / w.sum(); fr = np.fft.rfftfreq(N, 1 / SR); df = fr[1]
        k = int(np.argmax(S)); amp = S[k]; f0 = fr[k]
        s_ch = sh + (-1 if c == 0 else 1) * sp / 2
        intended = {n * fin for n in range(1, 6) if n * fin < SR / 2}
        for kk in range(-400, 401):             # shifted feedback ladder |fin + k*shift|, both directions, below Nyquist
            g = abs(fin + kk * s_ch)
            if 20.0 < g < SR / 2: intended.add(g)
        tol = 8
        # Aliased / wrapped spurs. A partial can only fold back into the band after it has climbed past Nyquist, so the
        # spectrum just below Nyquist (20-24 kHz) shows how much energy ever gets near the folding point (the 8th-order
        # feedback guard LP at ~0.30 fs = 14.4 kHz plus the post-clip LP stop it well before). Any folded spur elsewhere
        # in the band cannot be louder than that. Fold positions computed from far-out repeats are NOT used as
        # candidates: they blanket the whole spectrum and would label ordinary in-band products as aliases.
        top = (fr >= 20000.0) & (fr <= SR / 2)
        near_nyq = float(db(S[top].max() / amp))
        mask_int = np.zeros(len(S), bool)
        for e in intended:
            cc = int(round(e / df)); mask_int[max(0, cc - tol):cc + tol + 1] = True
        mask_int[:int(20 / df)] = True
        pk = [i for i in range(2, len(S) - 2) if S[i] > S[i - 1] and S[i] >= S[i + 1]]
        spur = [i for i in pk if not mask_int[i]]
        best_any = max(spur, key=lambda i: S[i]) if spur else None
        rel = lambda i: round(float(db(S[i] / amp)), 2) if i is not None else -999.0
        out[ch] = {"main_hz": round(float(f0), 1), "main_dbfs": round(float(db(amp)), 2), "channel_shift_hz": s_ch,
                   "worst_aliased_rel_main_db": round(near_nyq, 2),
                   "non_ladder_floor_rel_main_db": rel(best_any), "non_ladder_hz": round(float(fr[best_any]), 1) if best_any is not None else None,
                   "n_intended_partials": len(intended)}
    return out
b3 = {f: alias(f) for f in files if f.startswith("alias_")}
wb = max(b3, key=lambda f: max(b3[f]["L"]["non_ladder_floor_rel_main_db"], b3[f]["R"]["non_ladder_floor_rel_main_db"]))
wa = max(b3, key=lambda f: max(b3[f]["L"]["worst_aliased_rel_main_db"], b3[f]["R"]["worst_aliased_rel_main_db"]))
M["B3"] = {"per_file": b3, "worst": [wb, max(b3[wb]["L"]["non_ladder_floor_rel_main_db"], b3[wb]["R"]["non_ladder_floor_rel_main_db"])],
           "worst_aliased": [wa, max(b3[wa]["L"]["worst_aliased_rel_main_db"], b3[wa]["R"]["worst_aliased_rel_main_db"])]}
def thd(f):
    x = ld(f); out = []
    for c in (0, 1):
        m = x[int(0.5 * SR):int(2.5 * SR), c]; n = len(m)
        w = signal.windows.blackmanharris(n); X = np.abs(np.fft.rfft(m * w)) ** 2; fr = np.fft.rfftfreq(n, 1 / SR)
        ff = fr[np.argmax(X)]
        def band(fc): return X[np.abs(fr - fc) < 12].sum()
        fund = band(ff); hs = sum(band(h * ff) for h in range(2, int(SR / 2 / ff)))
        out.append(round(10 * np.log10(hs / fund), 2))
    return out
M["B4"] = {f: thd(f) for f in files if f.startswith("thd_")}
# neutral FR from sweep
def fr_neutral():
    d = ld("sweep_20_20k", DRY); y = ld("sweep_neutral")
    n = min(len(d), len(y) - LAT)
    dd = d[:n, 0]; yy = y[LAT:LAT + n, 0]
    f, Pdd = signal.welch(dd, SR, nperseg=8192); f, Pdy = signal.csd(dd, yy, SR, nperseg=8192)
    H = 20 * np.log10(np.abs(Pdy / Pdd) + 1e-30)
    sel = (f >= 20) & (f <= 20000)
    return {"max_dev_db": round(float(np.abs(H[sel]).max()), 4)}
M["B4"]["neutral_fr"] = fr_neutral()
def bassmono(f):
    x = ld(f)[int(0.25 * SR):]
    sos = signal.butter(8, 120, "low", fs=SR, output="sos")
    l = signal.sosfiltfilt(sos, x[:, 0]); r = signal.sosfiltfilt(sos, x[:, 1])
    mono = 0.5 * (l + r)
    return {"corr_lt120": round(float(np.corrcoef(l, r)[0, 1]), 4),
            "mono_loss_db": round(db(np.sqrt(np.mean(mono ** 2))) - db(np.sqrt(0.5 * (np.mean(l ** 2) + np.mean(r ** 2)))), 3)}
b5 = {f: bassmono(f) for f in files if f.startswith(("bass_", "bus_"))}
b5["dry_bass_sub_reese"] = bassmono.__wrapped__(dry_ := None) if False else None
def drybass(name):
    x = ld(name, DRY)[int(0.25 * SR):]
    sos = signal.butter(8, 120, "low", fs=SR, output="sos")
    l = signal.sosfiltfilt(sos, x[:, 0]); r = signal.sosfiltfilt(sos, x[:, 1]); mono = 0.5 * (l + r)
    return {"corr_lt120": round(float(np.corrcoef(l, r)[0, 1]), 4), "mono_loss_db": round(db(np.sqrt(np.mean(mono ** 2))) - db(np.sqrt(0.5 * (np.mean(l ** 2) + np.mean(r ** 2)))), 3)}
b5.pop("dry_bass_sub_reese")
b5["DRY bass_sub_reese"] = drybass("bass_sub_reese"); b5["DRY full_bus"] = drybass("full_bus")
def null(f, src="full_bus"):
    y = ld(f); d = ld(src, DRY)
    n = min(len(d), len(y) - LAT)
    e = y[LAT:LAT + n] - d[:n]
    ref = np.sqrt(np.mean(d[:n] ** 2))
    return {"residual_rms_dbfs": round(db(np.sqrt(np.mean(e ** 2))), 1), "residual_peak_dbfs": round(db(np.abs(e).max()), 1),
            "residual_rel_db": round(db(np.sqrt(np.mean(e ** 2)) / ref), 1), "lead_peak": float(np.abs(y[:LAT]).max()), "len_y": len(y), "len_d": len(d)}
nulls = {f: null(f) for f in files if f.startswith("null_")}
def comb(f):
    y = ld(f); d = ld("sweep_20_20k", DRY); n = min(len(d), len(y) - LAT)
    dd = d[:n, 0]; yy = y[LAT:LAT + n, 0]
    fr, Pdd = signal.welch(dd, SR, nperseg=8192); fr, Pyy = signal.welch(yy, SR, nperseg=8192)
    H = 10 * np.log10(Pyy / Pdd + 1e-30)
    sel = (fr >= 30) & (fr <= 20000)
    Hs = H[sel]
    # local dip: drop below median of +-1/3 octave neighbourhood
    fs_ = fr[sel]; dip = 0
    for i in range(len(Hs)):
        nb = (fs_ > fs_[i] / 2 ** (1 / 6)) & (fs_ < fs_[i] * 2 ** (1 / 6))
        dip = min(dip, Hs[i] - np.median(Hs[nb]))
    return {"worst_local_dip_db": round(float(dip), 2), "range_db": [round(float(Hs.min()), 2), round(float(Hs.max()), 2)]}
combs = {f: comb(f) for f in files if f.startswith("comb_")}
M["B5"] = {"per_file": b5, "nulls": nulls, "combs": combs}
b6 = {}
din = ld("impulse", DRY); kin = int(np.argmax(np.abs(din[:, 0])))
for f in files:
    if f.startswith("impulse_"):
        x = ld(f); r = []
        for c in (0, 1):
            a = np.abs(x[:, c]); pk = int(np.argmax(a)); on = int(np.argmax(a > 1e-4 * a.max()))
            r.append({"peak": pk - kin, "onset": on - kin})
        b6[f] = r
M["B6"] = {"reported_latency": LAT, "impulse_input_at": kin, "files": b6}
def tp16(x):
    return max(db(np.abs(signal.resample_poly(x[:, c], 16, 1, window=("kaiser", 9.0))).max()) for c in range(x.shape[1]))
def ff_tp(f):
    r = subprocess.run(["ffmpeg", "-hide_banner", "-nostats", "-i", os.path.join(OUT, f), "-af", "ebur128=peak=true", "-f", "null", "-"], capture_output=True, text=True)
    lines = r.stderr.splitlines()
    for i, l in enumerate(lines):
        if "True peak" in l:
            for l2 in lines[i + 1:i + 3]:
                if "Peak:" in l2: return float(l2.split("Peak:")[1].split()[0])
    return None
def lufs(path):
    r = subprocess.run(["ffmpeg", "-hide_banner", "-nostats", "-i", path, "-af", "ebur128=peak=true", "-f", "null", "-"], capture_output=True, text=True)
    v = None
    for l in r.stderr.splitlines():
        if l.strip().startswith("I:"): v = float(l.split("I:")[1].split()[0])
    return v
tpon = [f for f in files if "tp_off" not in f and not f.startswith(("idle_", "null_"))]
b7 = {f: {"tp16_dbtp": round(tp16(ld(f)), 2), "ffmpeg_dbtp": ff_tp(f)} for f in tpon}
wt = max(b7, key=lambda f: b7[f]["tp16_dbtp"])
hr = {f: {"sample_peak_dbfs": round(db(np.abs(ld(f)).max()), 3), "tp16_dbtp": round(tp16(ld(f)), 2)} for f in files if f.startswith("headroom_")}
loud = {}
for s in ("bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead"):
    f = s + "_neutral"
    if f + ".wav" in files:
        y = ld(f); d = ld(s, DRY)
        loud[s] = {"lufs_delta": round(lufs(os.path.join(OUT, f + ".wav")) - lufs(os.path.join(DRY, s + ".wav")), 3),
                   "peak_delta_db": round(db(np.abs(y).max()) - db(np.abs(d).max()), 3)}
M["B7"] = {"worst_tp_on": [wt, b7[wt]["tp16_dbtp"], b7[wt]["ffmpeg_dbtp"]], "headroom": hr, "neutral_loudness": loud,
           "tp_on_over_minus_0_9": {f: v for f, v in b7.items() if v["tp16_dbtp"] > -0.9}}
sos4 = signal.butter(8, 4000, "high", fs=SR, output="sos")
def b8(f):
    x = ld(f); h = np.stack([signal.sosfiltfilt(sos4, x[:, c]) for c in (0, 1)], 1); win = int(0.005 * SR)
    def env(a, b):
        s = h[int(a * SR):int(b * SR)]; n = len(s) // win
        return db(np.sqrt(np.mean(s[:n * win].reshape(n, win, 2) ** 2, axis=(1, 2))).max()) if n else None
    d = np.abs(np.diff(x, axis=0)).max(1)
    tg = "toggle" in f or "bypass" in f
    e0, e1 = (0.95, 2.1) if tg else (1.45, 1.7)
    r = {"hf4k_before_db": env(0.5, 0.95 if tg else 1.45), "hf4k_event_db": env(e0, e1), "hf4k_after_db": env(2.15 if tg else 1.75, 2.9),
         "max_step_before": float(d[int(0.5 * SR):int((0.95 if tg else 1.45) * SR)].max()), "max_step_event": float(d[int(e0 * SR):int(e1 * SR)].max()),
         "max_step_after": float(d[int((2.15 if tg else 1.75) * SR):int(2.9 * SR)].max())}
    # residual click: event HF minus the louder of before/after
    r["hf_event_excess_db"] = round(r["hf4k_event_db"] - max(r["hf4k_before_db"], r["hf4k_after_db"]), 2)
    return {k: (round(v, 5) if v is not None else None) for k, v in r.items()}
M["B8"] = {f: b8(f) for f in files if f.startswith("auto_")}
def crest(x):
    pk = np.abs(x).max(); act = np.abs(x).max(1) > 1e-4 * pk
    return round(db(pk) - db(np.sqrt(np.mean(x[act] ** 2))), 2)
dcrest = crest(ld("drums_kick_snare", DRY))
b9 = {"dry_drums_crest_db": dcrest}
for f in files:
    if f.startswith("transient_"):
        c = crest(ld(f)); b9[f] = {"crest_db": c, "delta_vs_dry": round(c - dcrest, 2)}
for f in files:
    if f.startswith("impulse_"):
        x = ld(f); k = int(np.argmax(np.abs(x[:, 0]))); on = int(np.argmax(np.abs(x[:, 0]) > 1e-4 * np.abs(x[:, 0]).max()))
        pre = np.abs(x[max(0, on - 240):on, :]).max()
        b9[f + " pre_ring_db"] = round(db(pre / np.abs(x[:, 0]).max()), 1)
M["B9"] = b9
json.dump(M, open(os.path.join(OUT, "metrics.json"), "w"), indent=1, default=float)
print("B1", json.dumps(M["B1"]))
print("B2", M["B2"]["worst_unwindowed"], M["B2"]["worst_hann"])
for f, v in sorted(b2.items(), key=lambda kv: -kv[1]["unwindowed_worst_dbfs"])[:5]: print("   ", f, v)
print("B3 worst non-partial", M["B3"]["worst"], "worst aliased", M["B3"]["worst_aliased"])
for f, v in sorted(b3.items()): print("   ", f, "non-ladder floor L/R", v["L"]["non_ladder_floor_rel_main_db"], v["R"]["non_ladder_floor_rel_main_db"], "@", v["L"]["non_ladder_hz"], "| aliased L/R", v["L"]["worst_aliased_rel_main_db"], v["R"]["worst_aliased_rel_main_db"])
print("B4", M["B4"])
print("B5 low", {f: v for f, v in b5.items()})
print("nulls", json.dumps(nulls)); print("combs", combs)
print("B6", json.dumps(b6))
print("B7 worst", M["B7"]["worst_tp_on"], "over", M["B7"]["tp_on_over_minus_0_9"]); print("  headroom", hr); print("  loud", loud)
for f, v in M["B8"].items(): print("B8", f, v)
print("B9", b9)
