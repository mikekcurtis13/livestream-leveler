#!/usr/bin/env python3
"""
SCRATCH EXPERIMENT COPY of dialog_detector.py — safe to delete.

Adds two mechanisms under test (kept separate from dialog_detector.py so a
concurrent cooldown experiment in that file is not disturbed):

  att_smooth — EMA the scoreEnv attack when recent music context is high,
               so intermittent sung bursts can't ratchet the score up to the
               section-entry threshold between bursts.
  gap_gate   — gate dialog evidence on envelope valley depth ("gap depth"):
               speech has near-silent inter-syllable gaps, held sung vowels /
               room tail / beds keep the envelope floor up.

Offline port of the AgcLoop dialog-bias detector (source/dsp/AgcLoop.h),
plus the three hardening variants under test in dialog_bias_bakeoff.py.

Feature extraction matches analysis/v04/detector_trace.py: K-weight, speech
bands, syllabic modulation, harmonicity (flatness + contrast + HF crest),
and the 2.5 s / 20 s section machine. Known simplification vs the plugin:
applause is the hard speechFrac/hiFrac test from detector_trace, not the
smoothed three-evidence product.

Variants never change the feature extractors — they only change how
scoreEnv / section / bias are formed from those features.
"""

from __future__ import annotations

import math

from dataclasses import dataclass

import numpy as np
from scipy import ndimage, signal

KNOB_LU = 7.0


def kweight_sos(sr):
    f0 = 1681.974450955533
    G = 3.999843853973347
    Q = 0.7071752369554196
    K = np.tan(np.pi * f0 / sr)
    Vh = 10 ** (G / 20)
    Vb = Vh ** 0.4996667741545416
    a0 = 1 + K / Q + K * K
    b0 = (Vh + Vb * K / Q + K * K) / a0
    b1 = 2 * (K * K - Vh) / a0
    b2 = (Vh - Vb * K / Q + K * K) / a0
    a1 = 2 * (K * K - 1) / a0
    a2 = (1 - K / Q + K * K) / a0
    sos1 = [b0, b1, b2, 1.0, a1, a2]

    f0 = 38.13547087602444
    Q = 0.5003270373238773
    K = np.tan(np.pi * f0 / sr)
    a0 = 1 + K / Q + K * K
    a1 = 2 * (K * K - 1) / a0
    a2 = (1 - K / Q + K * K) / a0
    sos2 = [1.0 / a0, -2.0 / a0, 1.0 / a0, 1.0, a1, a2]
    return np.array([sos1, sos2])


def ema(x, coef):
    return signal.lfilter([1.0 - coef], [1.0, -coef], x)


def onepole_hp(x, coef):
    return signal.lfilter([coef, -coef], [1.0, -coef], x)


def onepole_lp(x, coef):
    return signal.lfilter([1.0 - coef], [1.0, -coef], x)


def yin_f0(x, sr, fmin=70.0, fmax=400.0, hop=512, wsize=2048, thresh=0.15):
    """Frame-wise YIN in the speech-F0 band.

    fmax is 400 Hz so a 700 Hz formant sine (the speech fixture's F1)
    cannot register as a parked 'pitch'. Instruments whose fundamental
    sits above 400 Hz are already the harmonicity gate's job.
    """
    x = np.asarray(x, dtype=np.float64)
    if x.ndim == 2:
        x = np.mean(x, axis=1)
    n = len(x)
    tau_min = max(2, int(sr / fmax))
    tau_max = min(int(sr / fmin), wsize // 2 - 1)
    n_frames = 1 + max(0, (n - wsize) // hop)
    f0 = np.full(n_frames, np.nan)
    if n_frames <= 0:
        return f0, hop / sr
    nfft = 1 << int(np.ceil(np.log2(2 * wsize)))
    win = np.hanning(wsize)
    for i in range(n_frames):
        frame = x[i * hop : i * hop + wsize] * win
        spec = np.fft.rfft(frame, nfft)
        r = np.fft.irfft(np.abs(spec) ** 2, nfft)[:wsize]
        d = np.maximum(r[0] - r[: tau_max + 1], 0.0)
        d[0] = 0.0
        csum = np.cumsum(d)
        tau = np.arange(tau_max + 1)
        cmnd = d.copy()
        cmnd[1:] = d[1:] * tau[1:] / np.maximum(csum[1:], 1e-20)
        below = np.nonzero(cmnd[tau_min:] < thresh)[0]
        if len(below) == 0:
            t0 = tau_min + int(np.argmin(cmnd[tau_min:]))
            if cmnd[t0] > 0.45:
                continue
        else:
            t0 = tau_min + int(below[0])
        if t0 <= 0 or t0 >= tau_max:
            continue
        c0, c1, c2 = cmnd[t0 - 1], cmnd[t0], cmnd[t0 + 1]
        denom = 2.0 * (c0 - 2.0 * c1 + c2)
        shift = 0.0 if abs(denom) < 1e-12 else (c0 - c2) / denom
        tau_hat = t0 + np.clip(shift, -1.0, 1.0)
        f0[i] = sr / tau_hat
    return f0, hop / sr


def f0_stable_series(f0, hop_s, n_out, step_s, park_cents=20.0):
    """1 ms-grid parked-pitch score in 0..1. High = instrument-like."""
    n_fr = len(f0)
    if n_fr < 2:
        return np.zeros(n_out)
    voiced = np.isfinite(f0)
    cents = np.zeros(n_fr)
    cents[voiced] = 1200.0 * np.log2(np.clip(f0[voiced], 1.0, None))
    parked = np.zeros(n_fr)
    for i in range(1, n_fr):
        if voiced[i] and voiced[i - 1]:
            parked[i] = 1.0 if abs(cents[i] - cents[i - 1]) < park_cents else 0.0
        elif voiced[i]:
            parked[i] = 0.5
    t_fr = np.arange(n_fr) * hop_s
    t_out = np.arange(n_out) * step_s
    voiced_s = np.interp(t_out, t_fr, voiced.astype(np.float64), left=0.0, right=0.0)
    parked_s = np.interp(t_out, t_fr, parked, left=0.0, right=0.0)
    coef = np.exp(-step_s / 0.50)
    stable = ema(voiced_s * parked_s, coef)
    return np.clip(stable, 0.0, 1.0)


def meter_strength_series(env_fast_1ms, step_s, lookback_s=4.0,
                          lag_lo=0.40, lag_hi=1.20, hop_s=0.050):
    """Beat-scale envelope periodicity in 0..1. High = metrical music."""
    n = len(env_fast_1ms)
    out = np.zeros(n)
    hop = max(1, int(round(hop_s / step_s)))
    n_lb = max(8, int(round(lookback_s / step_s)))
    lag0 = max(1, int(round(lag_lo / step_s)))
    lag1 = max(lag0 + 1, int(round(lag_hi / step_s)))
    last = 0.0
    for i in range(0, n, hop):
        a = max(0, i - n_lb)
        seg = env_fast_1ms[a:i + 1]
        if len(seg) < lag1 + 8:
            out[i:i + hop] = last
            continue
        e = seg - np.mean(seg)
        var = float(np.dot(e, e))
        if var < 1e-20:
            last = 0.0
            out[i:i + hop] = 0.0
            continue
        # FFT autocorrelation, lags in (lag_lo, lag_hi)
        nfft = 1 << int(np.ceil(np.log2(2 * len(e))))
        spec = np.fft.rfft(e, nfft)
        ac = np.fft.irfft(np.abs(spec) ** 2, nfft)[: len(e)]
        sl = ac[lag0:lag1]
        peak = float(np.max(sl)) if len(sl) else 0.0
        last = float(np.clip(peak / max(ac[0], 1e-20), 0.0, 1.0))
        out[i:i + hop] = last
    if n % hop:
        out[(n // hop) * hop:] = last
    return out


@dataclass
class Variant:
    name: str
    latch_bias: bool = False
    music_latch: bool = False
    meter_veto: bool = False
    f0_veto: bool = False
    # 1.5 s + 4.5 s * musicCtx of consecutive scoreEnv >= 0.55 to enter.
    ctx_section_engage: bool = False
    # Don't collapse the post-song mod engage hold unless syllabic occupancy
    # is actually high (held sung vowels look like a missing bed).
    occ_bed: bool = False
    # Idea 1: smooth the scoreEnv attack when music context is elevated.
    att_smooth: bool = False
    att_tau: float = 1.5       # attack time constant (s) at full music context
    att_ctx_lo: float = 0.10   # music_ctx where smoothing begins
    att_ctx_hi: float = 0.30   # music_ctx where the full tau applies
    # Idea 3: veto dialog evidence when envelope valleys are shallow.
    gap_gate: bool = False
    gap_lo: float = 0.78       # gap_depth <= lo fully vetoes raw
    gap_hi: float = 0.92       # gap_depth >= hi leaves raw untouched
    gap_ctx_only: bool = True  # apply the veto only in music context
    # Only veto when the bed is absent (speech_frac high). Speech over a pad
    # (voice_pad keep) has shallow valleys too, but its bed keeps
    # bed_present high; bed-absent shallow valleys = held sung vowels.
    gap_need_nobed: bool = True
    # How scoreEnv becomes bias while a section is held.
    # linear — v1.0.4 and earlier: bias = knob * scoreEnv (mid score → mid meter)
    # square — bias = knob * scoreEnv^2
    # step   — Hermite smoothstep between bias_lo and bias_hi (0 below, 1 above).
    #          Shipped C++ uses step 0.50/0.60 (dark below unsure, full at sure).
    bias_map: str = "linear"
    bias_lo: float = 0.50
    bias_hi: float = 0.60
    # Section early-exits. Defaults match shipped C++.
    band_onset_sf: float = 0.74
    band_onset_lufs: float = -25.0
    # 1 s ambiguous exit also requires speechFrac below this,
    # and loudness above ambiguous_lufs_min (same floor as band-onset).
    ambiguous_sf_max: float | None = 0.80
    ambiguous_lufs_min: float | None = -25.0


VARIANTS = (
    Variant("current"),
    Variant("latch", latch_bias=True, music_latch=True),
    Variant("meter", meter_veto=True),
    Variant("f0", f0_veto=True),
    Variant("latch+meter", latch_bias=True, music_latch=True, meter_veto=True),
    Variant("latch+meter+f0", latch_bias=True, music_latch=True,
            meter_veto=True, f0_veto=True),
)


def extract_features(x, sr, pitch=True):
    """Full-rate extractors + 1 ms grid used by every variant.

    pitch=False skips YIN / meter (not used by current or ctx_engage).
    """
    x = np.asarray(x, dtype=np.float64)
    if x.ndim == 1:
        x = np.column_stack([x, x])
    elif x.shape[1] == 1:
        x = np.column_stack([x[:, 0], x[:, 0]])
    nch = x.shape[1]

    ms_coef = np.exp(-1.0 / (sr * 0.600))
    gate_ms_coef = np.exp(-1.0 / (sr * 0.004))
    hp_coef = np.exp(-2.0 * np.pi * 200.0 / sr)
    lp_coef = np.exp(-2.0 * np.pi * 4000.0 / sr)
    hp_det_coef = np.exp(-2.0 * np.pi * 500.0 / sr)
    sub_lp_coef = np.exp(-2.0 * np.pi * 80.0 / sr)
    hi_hp_coef = np.exp(-2.0 * np.pi * 5000.0 / sr)
    hf_hp_coef = np.exp(-2.0 * np.pi * 4000.0 / sr)
    band_ms_coef = np.exp(-1.0 / (sr * 0.250))
    env_fast_coef = np.exp(-1.0 / (sr * 0.020))
    mod_slow_coef = np.exp(-1.0 / (sr * 0.250))
    mod_var_coef = np.exp(-1.0 / (sr * 0.250))
    mod_avg_coef = np.exp(-1.0 / (sr * 0.300))
    sub_frac_slow_coef = np.exp(-1.0 / (sr * 1.5))
    hf_mean_coef = np.exp(-1.0 / (sr * 1.0))

    sos = kweight_sos(sr)
    k = np.column_stack([signal.sosfilt(sos, x[:, c]) for c in range(nch)])
    ms_inst = np.sum(k * k, axis=1)
    env_ms = ema(ms_inst, ms_coef)
    gate_env_ms = ema(ms_inst, gate_ms_coef)

    bp = np.empty_like(k)
    for c in range(nch):
        bp[:, c] = onepole_lp(onepole_hp(k[:, c], hp_coef), lp_coef)
    bp_ms = ema(np.sum(bp * bp, axis=1), ms_coef)
    lbp, rbp = bp[:, 0], bp[:, 1]
    mbp = 0.5 * (lbp + rbp)
    sbp = 0.5 * (lbp - rbp)
    mbp_ms = ema(mbp * mbp, band_ms_coef)
    sbp_ms = ema(sbp * sbp, band_ms_coef)

    det_mono_abs = np.zeros(len(k))
    for c in range(nch):
        det_c = onepole_lp(onepole_hp(k[:, c], hp_det_coef), lp_coef)
        det_mono_abs += np.abs(det_c)
    env_fast = ema(det_mono_abs, env_fast_coef)
    mod_slow_env = ema(env_fast, mod_slow_coef)
    ac = env_fast - mod_slow_env
    mod_var_avg = ema(ac * ac, mod_var_coef)
    mod_rms = np.sqrt(np.maximum(mod_var_avg, 0.0))
    mod_index = mod_rms / np.maximum(mod_slow_env, 1e-9)
    mod_avg = ema(mod_index, mod_avg_coef)

    sub_ms_inst = np.zeros(len(x))
    hi_ms_inst = np.zeros(len(x))
    hf_abs = np.zeros(len(x))
    for c in range(nch):
        sub_ms_inst += onepole_lp(x[:, c], sub_lp_coef) ** 2
        hi_ms_inst += onepole_hp(x[:, c], hi_hp_coef) ** 2
        hf_abs += np.abs(onepole_hp(x[:, c], hf_hp_coef))
    sub_ms = ema(sub_ms_inst, band_ms_coef)
    hi_ms = ema(hi_ms_inst, band_ms_coef)
    sub_ms_cls = ema(sub_ms_inst, ms_coef)
    hi_ms_cls = ema(hi_ms_inst, ms_coef)
    hf_env_fast = ema(hf_abs, env_fast_coef)
    hf_mean_env = ema(hf_env_fast, hf_mean_coef)

    nper = 1 << int(round(np.log2(sr / (48000.0 / 2048.0))))
    hop_n = nper // 2
    _f, t_f, z_f = signal.stft(x.mean(axis=1), fs=sr, nperseg=nper,
                               noverlap=nper - hop_n)
    band = (_f >= 500) & (_f <= 4000)
    pb = np.abs(z_f[band, :]) ** 2 + 1e-20
    flat_frame = np.exp(np.mean(np.log(pb), axis=0)) / np.mean(pb, axis=0)
    frame_pow = np.mean(pb, axis=0)
    hop_s = hop_n / sr
    a_e, a_f, a_s, a_c = (np.exp(-hop_s / 1.5), np.exp(-hop_s / 0.25),
                          np.exp(-hop_s / 2.0), np.exp(-hop_s / 1.0))
    a_p = np.exp(-hop_s / 30.0)
    reprime = int(np.ceil(3.0 / hop_s))
    warmup = int(np.ceil(4.0 / hop_s))
    fconv_n = int(np.ceil(1.5 / hop_s))
    a_fc = np.exp(-hop_s / 0.3)
    n_fr = len(flat_frame)
    flat_ema = np.empty(n_fr)
    contr_ema = np.empty(n_fr)
    fe = fa = sl = ct = None
    pk, held_n, act_n = 1e-20, 0, 0
    for i in range(n_fr):
        pk = max(frame_pow[i], pk * a_p)
        if frame_pow[i] > pk * 1e-6 and frame_pow[i] > 1e-15:
            f = flat_frame[i]
            if fe is None or held_n > reprime:
                fe, fa, sl, ct = f, f, f, 0.0
                act_n = 0
            else:
                a = a_fc if act_n <= fconv_n else a_e
                fe = a * fe + (1 - a) * f
                fa = a_f * fa + (1 - a_f) * f
                sl = a_s * sl + (1 - a_s) * f
                act_n += 1
                if act_n > warmup:
                    ct = a_c * ct + (1 - a_c) * abs(fa - sl)
            held_n = 0
        else:
            held_n += 1
        flat_ema[i] = 1.0 if fe is None else fe
        contr_ema[i] = 0.0 if ct is None else ct
    t_samp = np.arange(len(x)) / sr
    flatness = np.interp(t_samp, t_f, flat_ema)
    contrast = np.interp(t_samp, t_f, contr_ema)

    sub_frac_inst = sub_ms / np.maximum(sub_ms + bp_ms + hi_ms, 1e-12)
    sub_frac_slow = ema(sub_frac_inst, sub_frac_slow_coef)
    lufs = -0.691 + 10.0 * np.log10(np.maximum(env_ms, 1e-12))
    gate_lufs = -0.691 + 10.0 * np.log10(np.maximum(gate_env_ms, 1e-12))

    step = max(1, int(round(sr * 0.001)))
    step_s = step / sr
    idx = np.arange(0, len(x), step)

    # Gap depth (idea 3): trailing-window valley/peak of the syllabic
    # envelope on the 1 ms grid. Speech gaps drop toward silence (deep
    # valleys, gap_depth -> 1); held vowels, room tail, and beds keep the
    # floor up (gap_depth -> 0). NOTE: this must stay a true sliding
    # window — decay-tracker approximations were tested and destroy the
    # speech/sung separation (sermon slides into the veto range). The C++
    # port uses a 1 ms-grid ring buffer for the same math.
    env_1k = env_fast[idx]
    gwin = max(2, int(round(1.5 / step_s)))
    gorg = -((gwin - 1) // 2)  # shift so the window trails the current sample
    gap_valley = ndimage.minimum_filter1d(env_1k, size=gwin, mode="nearest",
                                          origin=gorg)
    gap_peak = ndimage.maximum_filter1d(env_1k, size=gwin, mode="nearest",
                                        origin=gorg)
    gap_raw = 1.0 - gap_valley / np.maximum(gap_peak, 1e-12)
    gap_depth = ema(gap_raw, np.exp(-step_s / 1.0))

    if pitch:
        f0, f0_hop = yin_f0(x, sr)
        f0_stable = f0_stable_series(f0, f0_hop, len(idx), step_s)
        meter = meter_strength_series(env_fast[idx], step_s)
    else:
        f0_stable = np.zeros(len(idx))
        meter = np.zeros(len(idx))

    return {
        "sr": sr,
        "step_s": step_s,
        "t": idx / sr,
        "gate_lufs": gate_lufs[idx],
        "sub_frac_slow": sub_frac_slow[idx],
        "mod_avg": mod_avg[idx],
        "bp_ms": bp_ms[idx],
        "sub_ms": sub_ms[idx],
        "hi_ms": hi_ms[idx],
        "sub_ms_cls": sub_ms_cls[idx],
        "hi_ms_cls": hi_ms_cls[idx],
        "mbp_ms": mbp_ms[idx],
        "sbp_ms": sbp_ms[idx],
        "lufs": lufs[idx],
        "flatness": flatness[idx],
        "contrast": contrast[idx],
        "hf_env": hf_env_fast[idx],
        "hf_mean": hf_mean_env[idx],
        "meter": meter,
        "f0_stable": f0_stable,
        "gap_depth": gap_depth,
    }


def run_variant(feat, variant: Variant):
    """Section / score / bias time series for one policy on extracted features."""
    step_s = feat["step_s"]
    g_l = feat["gate_lufs"]
    s_fr_slow = feat["sub_frac_slow"]
    m_avg = feat["mod_avg"]
    bp_d, sub_d, hi_d = feat["bp_ms"], feat["sub_ms"], feat["hi_ms"]
    sub_cls, hi_cls = feat["sub_ms_cls"], feat["hi_ms_cls"]
    mbp_d, sbp_d = feat["mbp_ms"], feat["sbp_ms"]
    lu_d = feat["lufs"]
    flat_d, contr_d = feat["flatness"], feat["contrast"]
    hf_env_d, hf_mean_d = feat["hf_env"], feat["hf_mean"]
    meter = feat["meter"]
    f0_st = feat["f0_stable"]
    gap_d = feat["gap_depth"]

    music_ctx_coef = np.exp(-step_s / 30.0)
    score_rel_coef = np.exp(-step_s / 1.5)
    hf_peak_rel = np.exp(-step_s / 1.0)
    harm_gate_coef = np.exp(-step_s / 0.4)
    bias_att = np.exp(-step_s / 1.3)
    bias_rel = np.exp(-step_s / 2.5)
    occ_coef = np.exp(-step_s / 4.0)

    hold_steps = int(0.250 / step_s)
    sec_engage_steps = int(2.5 / step_s)  # AgcLoop.h kSectionEngageHoldSec
    sec_release_steps = int(20.0 / step_s)
    music_engage_steps = int(2.0 / step_s)
    music_leave_steps = int(1.5 / step_s)

    gated = False
    gated_steps = 0
    gated_run = 0
    mod_warmup = int(1.0 / step_s)
    collapsed = False
    music_ctx = 0.0
    syll_occ = 0.0
    mod_active = False
    mod_above = 0
    score_env = 0.0
    section = False
    sec_engage = 0
    sec_decay = 0
    music_section = False
    music_engage = 0
    music_decay = 0
    hf_peak = 1e-6
    harm_gate = 0.0
    bias = 0.0

    n = len(g_l)
    out_section = np.zeros(n, dtype=bool)
    out_score = np.zeros(n)
    out_bias = np.zeros(n)
    out_raw = np.zeros(n)
    out_music = np.zeros(n, dtype=bool)
    out_sf = np.zeros(n)
    out_ctx = np.zeros(n)
    out_occ = np.zeros(n)

    for i in range(n):
        hf_peak = hf_env_d[i] if hf_env_d[i] > hf_peak else hf_peak_rel * hf_peak
        gl = g_l[i]
        if gated:
            if gl < -45.0 + 3.0:
                gated_run = min(gated_run + 1, int(25.0 / step_s))
            if gated_steps < hold_steps:
                gated_steps += 1
            elif gl > -45.0 + 3.0:
                gated = False
                if gated_run >= int(20.0 / step_s):
                    section = False
                    sec_decay = 0
                if gated_run >= int(1.0 / step_s):
                    mod_warmup = int(1.0 / step_s)
                gated_run = 0
        else:
            if gl < -45.0:
                gated = True
                gated_steps = 0

        if collapsed:
            if s_fr_slow[i] < 0.55:
                collapsed = False
        else:
            if s_fr_slow[i] > 0.75:
                collapsed = True

        speech_frac = 0.0
        if not gated and not collapsed:
            speech_frac = bp_d[i] / max(bp_d[i] + sub_d[i] + hi_d[i], 1e-12)
            speech_frac_cls = bp_d[i] / max(bp_d[i] + sub_cls[i] + hi_cls[i], 1e-12)
            looks_music = m_avg[i] < 0.20
            music_ctx = (music_ctx_coef * music_ctx
                         + (1 - music_ctx_coef) * (1.0 if looks_music else 0.0))
            syll_occ = (occ_coef * syll_occ
                        + (1 - occ_coef) * (1.0 if m_avg[i] > 0.35 else 0.0))
            bed_present = np.clip((0.86 - speech_frac) / (0.86 - 0.74), 0.0, 1.0)
            if variant.occ_bed:
                bed_present = max(bed_present, 1.0 - syll_occ)
            engage_hold = int((0.5 + 12.0 * music_ctx * bed_present) / step_s)
            warmup_blocking = mod_warmup > 0 and not section
            if mod_warmup > 0:
                mod_warmup -= 1
                if warmup_blocking:
                    mod_above = 0
            if mod_active:
                if m_avg[i] < 0.28:
                    mod_active = False
                    mod_above = 0
            else:
                if m_avg[i] > 0.35 and not warmup_blocking:
                    if mod_above < engage_hold:
                        mod_above += 1
                    else:
                        mod_active = True
                elif m_avg[i] <= 0.35:
                    mod_above = 0

            mod_floor = 0.28 if mod_active else 0.35
            mod_norm = (np.clip((m_avg[i] - mod_floor) / (0.45 - mod_floor), 0.0, 1.0)
                        if mod_active else 0.0)
            music_gate = np.clip((speech_frac_cls - 0.55) / 0.20, 0.0, 1.0)
            center_dom = mbp_d[i] / max(mbp_d[i] + sbp_d[i], 1e-12)
            center_gate = np.clip((center_dom - 0.85) / 0.10, 0.0, 1.0)
            center_weight = 0.5 + 0.5 * center_gate
            hf_crest = hf_peak / max(hf_mean_d[i], 1e-12)
            flat_gate = np.clip((flat_d[i] - 0.025) / 0.025, 0.0, 1.0)
            crest_gate = np.clip((hf_crest - 1.8) / 1.0, 0.0, 1.0)
            contr_gate = np.clip((contr_d[i] - 0.010) / 0.012, 0.0, 1.0)
            harm_gate = (harm_gate_coef * harm_gate
                         + (1 - harm_gate_coef) * max(flat_gate, crest_gate * contr_gate))
            raw = mod_norm * music_gate * center_weight * harm_gate
            if variant.meter_veto:
                # One-way: strong beat-scale lock turns the score down.
                meter_gate = 1.0 - np.clip((meter[i] - 0.35) / 0.30, 0.0, 1.0)
                raw *= meter_gate
            if variant.f0_veto:
                # Start the veto above spoken's parked-score (~0.48 on the
                # irregular fixture) so only clearly parked pitch (sung ~
                # 0.77, guitar ~0.94) is cut.
                f0_gate = 1.0 - np.clip((f0_st[i] - 0.60) / 0.20, 0.0, 1.0)
                raw *= f0_gate
            if variant.gap_gate:
                g = np.clip((gap_d[i] - variant.gap_lo)
                            / max(variant.gap_hi - variant.gap_lo, 1e-6),
                            0.0, 1.0)
                veto_w = 1.0
                if variant.gap_ctx_only:
                    veto_w *= np.clip((music_ctx - 0.15) / 0.20, 0.0, 1.0)
                if variant.gap_need_nobed:
                    veto_w *= 1.0 - bed_present
                g = 1.0 - veto_w * (1.0 - g)
                raw *= g
            hi_frac = hi_d[i] / max(bp_d[i] + sub_d[i] + hi_d[i], 1e-12)
            applause = (speech_frac < 0.45) and (hi_frac > 0.30)
            if raw >= score_env:
                if variant.att_smooth:
                    ctx_w = np.clip((music_ctx - variant.att_ctx_lo)
                                    / max(variant.att_ctx_hi - variant.att_ctx_lo,
                                          1e-6), 0.0, 1.0)
                    tau = variant.att_tau * ctx_w
                    if tau > step_s:
                        a = math.exp(-step_s / tau)
                        score_env = a * score_env + (1.0 - a) * raw
                    else:
                        score_env = raw
                else:
                    score_env = raw
            elif not applause:
                score_env = score_rel_coef * score_env + (1 - score_rel_coef) * raw
            out_raw[i] = raw

            if variant.music_latch:
                if music_section:
                    # Leave only on confident, non-metrical (or unmeasured) voice
                    # with the bed gone — sung verses stay held.
                    meter_ok = (not variant.meter_veto) or meter[i] < 0.40
                    if score_env >= 0.55 and speech_frac >= 0.80 and meter_ok:
                        music_decay += 1
                        if music_decay >= music_leave_steps:
                            music_section = False
                            music_decay = 0
                    else:
                        music_decay = 0
                else:
                    if (not section) and score_env < 0.25 and speech_frac_cls < 0.70:
                        music_engage += 1
                        if music_engage >= music_engage_steps:
                            music_section = True
                            music_engage = 0
                    else:
                        music_engage = 0

            if section:
                band_onset = ((not applause)
                              and (speech_frac < variant.band_onset_sf)
                              and (lu_d[i] > variant.band_onset_lufs))
                ambiguous = ((music_ctx >= 0.25) and (not applause)
                             and (0.25 <= score_env < 0.55))
                if variant.ambiguous_sf_max is not None:
                    ambiguous = ambiguous and (speech_frac < variant.ambiguous_sf_max)
                if variant.ambiguous_lufs_min is not None:
                    ambiguous = ambiguous and (lu_d[i] > variant.ambiguous_lufs_min)
                rel_hold = (int(0.75 / step_s) if band_onset
                            else int(1.0 / step_s) if ambiguous
                            else sec_release_steps)
                if score_env >= 0.55 and not band_onset:
                    sec_decay = 0
                else:
                    sec_decay += 1
                    if sec_decay >= rel_hold:
                        section = False
                        sec_decay = 0
            else:
                blocked = variant.music_latch and music_section
                if score_env >= 0.55 and not blocked:
                    sec_engage += 1
                    need = sec_engage_steps
                    if variant.ctx_section_engage:
                        need = max(1, int((1.5 + 4.5 * music_ctx) / step_s))
                    if sec_engage >= need:
                        section = True
                        sec_engage = 0
                        sec_decay = 0
                else:
                    sec_engage = 0

        if variant.latch_bias:
            target = KNOB_LU if section else 0.0
        else:
            conf = score_env
            if variant.bias_map == "square":
                conf = score_env * score_env
            elif variant.bias_map == "step":
                span = max(variant.bias_hi - variant.bias_lo, 1e-6)
                t = min(1.0, max(0.0, (score_env - variant.bias_lo) / span))
                conf = t * t * (3.0 - 2.0 * t)
            target = KNOB_LU * conf * (1.0 if section else 0.0)
        coef = bias_att if target > bias else bias_rel
        bias = coef * bias + (1.0 - coef) * target

        out_section[i] = section
        out_score[i] = score_env
        out_bias[i] = bias
        out_music[i] = music_section
        out_sf[i] = speech_frac
        out_ctx[i] = music_ctx
        out_occ[i] = syll_occ

    return {
        "section": out_section,
        "score": out_score,
        "bias": out_bias,
        "raw": out_raw,
        "music_section": out_music,
        "speech_frac": out_sf,
        "music_ctx": out_ctx,
        "syll_occ": out_occ,
    }


def window_metrics(feat, run, t0, t1):
    t = feat["t"]
    w = (t >= t0) & (t <= t1)
    if not np.any(w):
        return None
    section = run["section"][w]
    score = run["score"][w]
    bias = run["bias"][w]
    edges = np.diff(section.astype(np.int8), prepend=int(section[0]))
    n_eng = int(np.sum(edges == 1) + (1 if section[0] else 0))
    lag = max(1, int(round(0.4 / max(feat["step_s"], 1e-6))))
    score_full = run["score"]
    idx = np.flatnonzero(w)
    lagged = np.where(idx >= lag, score_full[idx - lag], score_full[idx])
    in_section = section.astype(bool)
    mid_score = (score >= 0.35) & (score < 0.80)
    release_mid = in_section & mid_score & (lagged >= 0.80)
    parked_mid = in_section & mid_score & (lagged < 0.80)
    attack_mid = in_section & mid_score & (lagged < 0.35)
    parked_mid = parked_mid & ~attack_mid
    return {
        "section_frac": float(np.mean(section)),
        "n_engages": n_eng,
        "ambiguous_frac": float(np.mean((score >= 0.25) & (score < 0.55))),
        "score_median": float(np.median(score)),
        "score_p90": float(np.quantile(score, 0.90)),
        "bias_mean": float(np.mean(bias)),
        "bias_std": float(np.std(bias)),
        "bias_p90": float(np.quantile(bias, 0.90)),
        "bias_visible": float(np.mean(bias >= 1.0)),
        "high_frac": float(np.mean(in_section & (score >= 0.80))),
        "parked_mid_frac": float(np.mean(parked_mid)),
        "release_mid_frac": float(np.mean(release_mid)),
        "attack_mid_frac": float(np.mean(attack_mid)),
        "mid_bias_frac": float(np.mean(in_section & (bias >= 1.5) & (bias <= 5.0))),
        "meter_median": float(np.median(feat["meter"][w])),
        "f0_stable_median": float(np.median(feat["f0_stable"][w])),
        "mod_median": float(np.median(feat["mod_avg"][w])),
        "flat_median": float(np.median(feat["flatness"][w])),
    }
