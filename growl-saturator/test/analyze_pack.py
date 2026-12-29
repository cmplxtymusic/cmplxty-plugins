#!/usr/bin/env python3
import os, sys, json, glob, subprocess
import numpy as np, soundfile as sf
from scipy import signal
OUT = sys.argv[1]
DRY = "/home/box/shared/plugins/eric-audit-2026-12-18/dry"
SR = 48000
LAT = 183
def db(x): return 20*np.log10(max(float(x), 1e-30))
def ld(f, base=OUT):
    x, sr = sf.read(os.path.join(base, f if f.endswith('.wav') else f+'.wav'), dtype='float64', always_2d=True)
    return x
files = sorted(os.path.basename(f) for f in glob.glob(os.path.join(OUT, '*.wav')))
M = {"files": len(files)}
nan = 0
peaks = {}
for f in files:
    x = ld(f); nan += int((~np.isfinite(x)).sum()); peaks[f] = float(np.nanmax(np.abs(x)))
idle = {}
for f in files:
    if f.startswith('idle_'):
        x = ld(f)
        idle[f] = {"peak": peaks[f], "rms_dbfs": round(db(np.sqrt(np.mean(x**2))), 2)}
M["B1"] = {"nan_inf": nan, "idle": idle, "max_peak_dbfs": round(db(max(peaks.values())), 2), "max_peak_file": max(peaks, key=peaks.get),
           "over_plus6": {f: round(db(p), 2) for f, p in peaks.items() if db(p) > 6.05}}

def dc_stats(x):
    worst = -999; at = 0
    for st in np.arange(0.1, 1.0001, 0.05):
        seg = x[int(st*SR):]
        if len(seg) < 100: continue
        v = max(db(abs(seg[:, c].mean())) for c in range(x.shape[1]))
        if v > worst: worst = v; at = float(st)
    seg = x[int(0.5*SR):]
    w = np.hanning(len(seg))
    hann = max(db(abs((seg[:, c]*w).sum()/max(w.sum(), 1e-12))) for c in range(x.shape[1]))
    return round(worst, 2), round(float(at), 2), round(hann, 2)
b2 = {}
for f in files:
    if f.startswith(('idle_', 'impulse_')): continue
    u, at, h = dc_stats(ld(f))
    b2[f] = {"unwindowed": u, "at": at, "hann": h}
M["B2"] = b2

def spectrum(x):
    n = len(x)
    w = np.hanning(n)
    X = np.fft.rfft(x*w)
    mag = np.abs(X) / (np.sum(w)/2)
    freq = np.fft.rfftfreq(n, 1/SR)
    return freq, mag

def alias(f, fin):
    x = ld(f)
    # steady middle
    a = int(0.4*SR); b = min(len(x), int(2.4*SR))
    out = {}
    for c, name in enumerate('LR'):
        freq, mag = spectrum(x[a:b, c])
        k0 = int(np.argmin(np.abs(freq-fin)))
        fund = mag[max(0, k0-3):k0+4].max()
        # exclude harmonics and bins near fundamental
        mask = np.ones_like(mag, dtype=bool)
        mask[:int(20*len(freq)/ (SR/2))] = False
        for h in range(1, 8):
            kh = fin*h
            if kh >= SR/2: break
            kk = int(np.argmin(np.abs(freq-kh)))
            mask[max(0, kk-6):kk+7] = False
        spur = mag[mask].max() if mask.any() else 0
        khz = float(freq[mask][np.argmax(mag[mask])]) if mask.any() else 0
        near = freq >= 20000
        nearpk = mag[near].max() if near.any() else 0
        out[name] = {"spur_db": round(db(spur/fund), 2), "spur_hz": round(khz, 1), "near_nyquist_db": round(db(nearpk/fund), 2), "fund": round(db(fund), 2)}
    return out
b3 = {}
for f in files:
    if f.startswith('alias_'):
        fin = 5000 if '_5k' in f else 7000
        b3[f] = alias(f, fin)
M["B3"] = b3

def thd(f):
    x = ld(f)
    a = int(0.5*SR); b = min(len(x)-1, int(3.0*SR))
    res = {}
    for c, name in enumerate('LR'):
        freq, mag = spectrum(x[a:b, c])
        def amp(hz):
            k = int(np.argmin(np.abs(freq-hz)))
            return mag[max(0,k-3):k+4].max()
        fund = amp(1000)
        hs = sum(amp(1000*h)**2 for h in range(2, 11))
        res[name] = round(db(np.sqrt(hs)/fund), 2)
    return res
M["B4"] = {f: thd(f) for f in files if f.startswith('thd_')}

def low_corr(x, dry=None):
    sos = signal.butter(8, 120, 'low', fs=SR, output='sos')
    L = signal.sosfiltfilt(sos, x[:, 0]); R = signal.sosfiltfilt(sos, x[:, 1])
    # trim edges
    a = int(0.2*SR); b = len(L)-int(0.2*SR)
    L = L[a:b]; R = R[a:b]
    if np.std(L) < 1e-12 or np.std(R) < 1e-12:
        corr = 1.0
    else:
        corr = float(np.corrcoef(L, R)[0, 1])
    mono = 0.5*(L+R)
    # mono loss: mono energy vs average channel energy
    e_ch = 0.5*(np.mean(L**2)+np.mean(R**2))
    e_m = np.mean(mono**2)
    loss = db(np.sqrt(e_ch)) - db(np.sqrt(e_m))  # positive means mono quieter
    return round(corr, 4), round(loss, 3)
b5 = {}
for f in files:
    if '_preset_' in f or f.endswith('_wet_wide.wav') or f.endswith('_neutral.wav') and f.split('_')[0] in ('bass','bus','growl'):
        c, loss = low_corr(ld(f))
        b5[f] = {"corr": c, "mono_loss_db": loss}
for s in stems if False else ["bass_sub_reese", "full_bus", "growl_lead"]:
    c, loss = low_corr(ld(s, DRY))
    b5['DRY_'+s] = {"corr": c, "mono_loss_db": loss}
M["B5_low"] = b5

def null_db(f, lat=LAT):
    y = ld(f); d = ld('full_bus', DRY)
    n = min(len(d), len(y)-lat)
    diff = y[lat:lat+n] - d[:n]
    lead = y[:lat]
    peak = max(np.max(np.abs(diff)), np.max(np.abs(lead)) if len(lead) else 0)
    rms = np.sqrt(np.mean(np.concatenate([diff.ravel(), lead.ravel()])**2))
    return {"peak_dbfs": round(db(peak), 2), "rms_dbfs": round(db(rms), 2)}
M["nulls"] = {f: null_db(f) for f in files if f.startswith('null_')}

b6 = {}
for f in files:
    if f.startswith('impulse_'):
        x = ld(f)
        pl = int(np.argmax(np.abs(x[:, 0]))); pr = int(np.argmax(np.abs(x[:, 1])))
        b6[f] = {"peak_L": pl-4800, "peak_R": pr-4800, "amp": round(float(np.max(np.abs(x))), 4), "lr_same": bool(np.allclose(x[:,0], x[:,1], atol=1e-6))}
M["B6"] = b6

def tp16(x):
    # 16x kaiser-ish via resample_poly
    up = signal.resample_poly(x, 16, 1, axis=0)
    return db(np.max(np.abs(up)))
def ff_tp(f):
    p = subprocess.run(['ffmpeg', '-hide_banner', '-nostats', '-i', os.path.join(OUT, f), '-filter_complex', 'ebur128=peak=true', '-f', 'null', '-'], capture_output=True, text=True)
    txt = p.stderr
    val = None
    for line in txt.splitlines():
        if 'Peak:' in line and 'dBFS' in line:
            try: val = float(line.split('Peak:')[1].split('dBFS')[0])
            except: pass
    return val
b7 = {}
for f in files:
    if 'tp_off' in f or f.startswith(('idle_', 'null_')): continue
    x = ld(f)
    b7[f] = {"tp16": round(tp16(x), 2), "ff": ff_tp(f), "sample_peak": round(db(np.max(np.abs(x))), 2)}
M["B7"] = b7
hr = {}
for f in files:
    if f.startswith('headroom_'):
        x = ld(f)
        hr[f] = {"peak": round(db(np.max(np.abs(x))), 3), "tp16": round(tp16(x), 2)}
M["headroom"] = hr

# neutral loudness and FR
loud = {}
for s in ["bass_sub_reese", "drums_kick_snare", "full_bus", "growl_lead"]:
    f = s + '_neutral.wav'
    if f in files:
        y = ld(f); d = ld(s, DRY)
        loud[s] = {"peak_delta": round(db(np.max(np.abs(y))) - db(np.max(np.abs(d))), 3),
                   "rms_delta": round(db(np.sqrt(np.mean(y[LAT:]**2))) - db(np.sqrt(np.mean(d[:len(y)-LAT]**2))), 3)}
M["neutral_loudness"] = loud

# FR neutral sweep
if 'sweep_neutral.wav' in files:
    y = ld('sweep_neutral.wav'); d = ld('sweep_20_20k', DRY)
    n = min(len(d), len(y)-LAT)
    yy = y[LAT:LAT+n, 0]; dd = d[:n, 0]
    fy, my = spectrum(yy); fd, md = spectrum(dd)
    dev = []
    for hz in np.geomspace(30, 20000, 80):
        k = int(np.argmin(np.abs(fy-hz)))
        if md[k] > 1e-6:
            dev.append(db(my[k]/md[k]))
    M["neutral_fr_max_dev"] = round(float(np.max(np.abs(dev))), 4) if dev else None

sos4 = signal.butter(8, 4000, 'high', fs=SR, output='sos')
RENDERER = "/workspace/growl120-bld/GrowlRender_artefacts/Release/GrowlRender"
S200 = os.path.join(DRY, "sine_200_-12dBFS.wav")
B8_STATIC_CFG = {
    "auto_mix_sweep.wav":           ("mix", [0, 0.5, 1], {}),
    "auto_drive_sweep.wav":         ("drive", [0, 0.5, 1], {}),
    "auto_bias_sweep.wav":          ("bias", [-1, 0, 1], {}),
    "auto_inGain_sweep.wav":        ("inGain", [-24, 0, 12, 24], {}),
    "auto_outGain_sweep.wav":       ("outGain", [-24, 0, 12], {}),
    "auto_crossover_sweep.wav":     ("crossover", [60, 120, 200], {}),
    "auto_subLevel_sweep.wav":      ("subLevel", [-48, 0, 6], {}),
    "auto_vowel_sweep.wav":         ("vowel", [0, 0.5, 1], {}),
    "auto_shift_sweep.wav":         ("shift", [-12, 0, 12], {}),
    "auto_focus_sweep.wav":         ("focus", [0, 0.5, 1], {}),
    "auto_formantAmount_sweep.wav": ("formantAmount", [0, 0.5, 1], {}),
    "auto_lfoDepth_sweep.wav":      ("lfoDepth", [0, 0.5, 1], {}),
    "auto_postCut_sweep.wav":       ("postCut", [20, 500, 5000, 20000], {"postOn": 1}),
    "auto_postRes_sweep.wav":       ("postRes", [0.5, 4, 10], {"postOn": 1}),
    "auto_driveOn_toggle.wav":      ("driveOn", [0, 1], {"postOn": 1, "drive": 0.6}),
    "auto_formantOn_toggle.wav":    ("formantOn", [0, 1], {"postOn": 1, "drive": 0.6}),
    "auto_postOn_toggle.wav":       ("postOn", [0, 1], {"postOn": 1, "drive": 0.6}),
    "auto_subMono_toggle.wav":      ("subMono", [0, 1], {"postOn": 1, "drive": 0.6}),
    "auto_limiter_toggle.wav":      ("limiter", [0, 1], {"postOn": 1, "drive": 0.6}),
    "auto_gainmatch_toggle.wav":    ("gainmatch", [0, 1], {"postOn": 1, "drive": 0.6}),
    "auto_tplimit_toggle.wav":      ("tplimit", [0, 1], {"postOn": 1, "drive": 0.6}),
    "auto_satType_toggle.wav":      ("satType", [0, 1], {"postOn": 1, "drive": 0.6}),
    "auto_oversampling_toggle.wav": ("oversampling", [0, 1], {"postOn": 1, "drive": 0.6}),
    "auto_postType_toggle.wav":     ("postType", [0, 1], {"postOn": 1, "drive": 0.6}),
    "auto_lfoShape_toggle.wav":     ("lfoShape", [0, 1], {"postOn": 1, "drive": 0.6}),
}
def hf_env_max(x, a, b):
    h = np.stack([signal.sosfiltfilt(sos4, x[:, c]) for c in (0, 1)], 1)
    win = int(0.005*SR)
    s = h[int(a*SR):int(b*SR)]
    n = len(s)//win
    if n <= 0: return -600.0
    return db(np.sqrt(np.mean(s[:n*win].reshape(n, win, 2)**2, axis=(1, 2))).max())

def b8(f):
    x = ld(f)
    tg = 'toggle' in f
    e0, e1 = (0.95, 2.25) if tg else (1.45, 1.85)
    ev_seg = x[int(e0*SR):int(e1*SR)]
    d1_ev = float(np.abs(np.diff(ev_seg, axis=0)).max())
    d2_ev = float(np.abs(np.diff(ev_seg, n=2, axis=0)).max())
    hf_ev = hf_env_max(x, e0, e1)
    hf_bef = hf_env_max(x, 0.4, 0.9 if tg else 1.4)
    # Compare against static renders at matched settings along the sweep (Eric's method)
    d1_st, d2_st, hf_st = 0.0, 0.0, -600.0
    if f in B8_STATIC_CFG and os.path.exists(RENDERER):
        param, vals, base = B8_STATIC_CFG[f]
        os.makedirs("/tmp/gw_b8_st", exist_ok=True)
        for v in vals:
            st_out = f"/tmp/gw_b8_st/{f}_{v}.wav"
            cmd = [RENDERER, S200, st_out]
            st_sets = dict(base); st_sets[param] = v
            for k, val in st_sets.items(): cmd += ["--set", f"{k}={val}"]
            subprocess.run(cmd, check=True, capture_output=True)
            xs, _ = sf.read(st_out, dtype='float64', always_2d=True)
            ss = xs[int(1.0*SR):int(2.0*SR)]
            d1_st = max(d1_st, float(np.abs(np.diff(ss, axis=0)).max()))
            d2_st = max(d2_st, float(np.abs(np.diff(ss, n=2, axis=0)).max()))
            hf_st = max(hf_st, hf_env_max(xs, 1.0, 2.0))
    else:
        ss = x[int(0.4*SR):int(0.9*SR)]
        d1_st = float(np.abs(np.diff(ss, axis=0)).max())
        d2_st = float(np.abs(np.diff(ss, n=2, axis=0)).max())
        hf_st = hf_bef
    ex_d1 = max(0.0, d1_ev - d1_st)
    ex_d2 = max(0.0, d2_ev - d2_st)
    ex_hf = db(max(0.0, 10**(hf_ev/20) - 10**(hf_st/20))) if hf_ev > hf_st else -600.0
    return {"hf_event": round(hf_ev, 2), "hf_static": round(hf_st, 2), "excess_hf": round(ex_hf, 2),
            "max_step": round(d1_ev, 5), "static_step": round(d1_st, 5), "excess_step": round(ex_d1, 5),
            "max_d2": round(d2_ev, 5), "static_d2": round(d2_st, 5), "excess_d2": round(ex_d2, 5),
            "pass": bool(ex_d1 <= 0.05 and ex_d2 <= 0.05 and ex_hf <= (-45.0 if tg else -60.0))}
M["B8"] = {f: b8(f) for f in files if f.startswith('auto_')}

def crest(x):
    pk = np.abs(x).max(); act = np.abs(x).max(1) > 1e-4*pk
    return db(pk) - db(np.sqrt(np.mean(x[act]**2)))
dcrest = crest(ld('drums_kick_snare', DRY))
b9 = {"dry_crest": round(dcrest, 2)}
for f in files:
    if f.startswith('transient_'):
        c = crest(ld(f)); b9[f] = {"crest": round(c, 2), "delta": round(c-dcrest, 2)}
for f in files:
    if f.startswith('impulse_'):
        x = ld(f)
        pk_i = int(np.argmax(np.abs(x[:, 0])))
        pk_v = float(np.abs(x[pk_i, 0]))
        pre1 = float(np.abs(x[pk_i - 1, 0])) if pk_i > 0 else 0.0
        b9[f+' prering_1samp'] = round(db(pre1 / (pk_v + 1e-30)), 1)
M["B9"] = b9

# Helper for LUFS
def ff_lufs_early(path):
    p = subprocess.run(['ffmpeg', '-hide_banner', '-nostats', '-i', path, '-filter_complex', 'ebur128', '-f', 'null', '-'], capture_output=True, text=True)
    for line in p.stderr.splitlines():
        if line.strip().startswith('I:'):
            try: return float(line.split('I:')[1].split('LUFS')[0])
            except: pass
    return None

# B4 2-6 kHz delta (loudness-matched on stems)
def band_delta_and_spike(f_out, f_dry, match_lufs=True):
    y = ld(f_out)[LAT:]; d = ld(f_dry, DRY)[:len(y)]
    g = 1.0
    if match_lufs:
        lo = ff_lufs_early(os.path.join(OUT, f_out))
        ld_ = ff_lufs_early(os.path.join(DRY, f_dry + '.wav'))
        if lo is not None and ld_ is not None:
            g = 10**((ld_ - lo) / 20.0)
    y = y * g
    sos = signal.butter(4, [2000, 6000], 'band', fs=SR, output='sos')
    yb = signal.sosfiltfilt(sos, y, axis=0); db_ = signal.sosfiltfilt(sos, d, axis=0)
    delta = round(db(np.sqrt(np.mean(yb**2))) - db(np.sqrt(np.mean(db_**2))), 2)
    return {"delta_2_6k_db": delta, "lufs_matched": match_lufs}

b4_26k = {}
for f_out, f_dry, ml in [
    ("sweep_clean.wav", "sweep_20_20k", False),
    ("sweep_init.wav", "sweep_20_20k", False),
    ("preset_00_init.wav", "full_bus", True),
    ("preset_00_init_bass_sub_reese.wav", "bass_sub_reese", True),
    ("preset_00_init_growl_lead.wav", "growl_lead", True),
    ("preset_04_neuro_fold.wav", "full_bus", True),
    ("bass_preset_04_neuro_fold.wav", "bass_sub_reese", True),
    ("growl_preset_04_neuro_fold.wav", "growl_lead", True),
    ("preset_05_hard_clip_reese.wav", "full_bus", True),
]:
    if f_out in files:
        b4_26k[f_out] = band_delta_and_spike(f_out, f_dry, ml)
M["B4_2_6k"] = b4_26k

# B5 comb_wet50 dip
if 'comb_wet50.wav' in files:
    y = ld('comb_wet50.wav')[LAT:, 0]; d = ld('sweep_20_20k', DRY)[:len(y), 0]
    fy, my = spectrum(y); fd, md = spectrum(d)
    mask = (fy >= 30) & (fy <= 18000) & (md > 1e-4 * md.max())
    rat = 20 * np.log10(np.maximum(my[mask], 1e-30) / md[mask])
    M["B5_comb"] = {"min_db": round(float(rat.min()), 3), "min_hz": round(float(fy[mask][np.argmin(rat)]), 1),
                    "max_db": round(float(rat.max()), 3)}

# B7 gain match LUFS
def ff_lufs(path):
    p = subprocess.run(['ffmpeg', '-hide_banner', '-nostats', '-i', path, '-filter_complex', 'ebur128', '-f', 'null', '-'], capture_output=True, text=True)
    for line in p.stderr.splitlines():
        if line.strip().startswith('I:'):
            try: return float(line.split('I:')[1].split('LUFS')[0])
            except: pass
    return None

dry_lufs = {s: ff_lufs(os.path.join(DRY, s + '.wav')) for s in ("bass_sub_reese", "growl_lead")}
b7_gm = {}
for f in files:
    if f.startswith('gainmatch_on_'):
        stem = "bass_sub_reese" if "bass_sub_reese" in f else "growl_lead"
        lv = ff_lufs(os.path.join(OUT, f))
        if lv is not None and dry_lufs[stem] is not None:
            b7_gm[f] = {"lufs": lv, "dry_lufs": dry_lufs[stem], "delta_lu": round(lv - dry_lufs[stem], 2)}
M["B7_gainmatch"] = b7_gm

json.dump(M, open(os.path.join(OUT, 'metrics.json'), 'w'), indent=1)
print('files', len(files), 'nan', nan)
print('B1 idle', idle, 'maxpeak', M['B1']['max_peak_dbfs'], M['B1']['max_peak_file'], 'over', M['B1']['over_plus6'])
print('--- B2 worst processed ---')
for f, v in sorted(b2.items(), key=lambda kv: -kv[1]['unwindowed'])[:12]:
    print(f, v)
print('--- B3 ---')
for f, v in sorted(b3.items()):
    print(f, v)
print('B4', M['B4'])
print('--- B5 low worst corr ---')
for f, v in sorted(b5.items(), key=lambda kv: kv[1]['corr'])[:18]:
    print(f, v)
print('nulls', M['nulls'])
print('B6', json.dumps(b6))
print('--- B7 worst tp ---')
for f, v in sorted(b7.items(), key=lambda kv: -kv[1]['tp16'])[:12]:
    print(f, v)
print('over -1.0', {f: v for f, v in b7.items() if v['tp16'] > -1.0 or (v['ff'] is not None and v['ff'] > -1.0)})
print('headroom', hr)
print('loud', loud, 'fr', M.get('neutral_fr_max_dev'))
print('--- B8 ---')
for f, v in M['B8'].items():
    print(f, v)
print('B9', b9)
