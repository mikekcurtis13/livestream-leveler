#!/usr/bin/env python3
"""
Threshold derivation for the v0.9.1 detector changes. Prototypes three
candidate behaviors offline (same methodology as analysis/v04: measure on
labeled real material BEFORE any C++):

  1. Silence-held spectral flatness — frames whose 500-4k band power sits
     >60 dB under a slow-decaying running peak don't update the flatness
     EMA (hold last); after >3 s of held frames the next active frame
     re-primes the EMA directly. Kills the "silence reads broadband ->
     flatGate pinned open at content onset" artifact.

  2. Flatness contrast — EMA(~1 s) of |fastFlat(0.25 s) - slowFlat(2 s)|.
     Speech alternates voiced (tonal-low) and unvoiced (broadband-high)
     frames at syllabic rate, so its frame flatness swings; a fingerpicked
     guitar or solo piano is statically tonal; percussion and whisper are
     statically broadband. Candidate gate for the harmonicity-gate crest
     path: harmTarget = max(flatGate, crestGate * contrastGate).

  3. Classification-grade speechFrac — sub/hi out-of-band smoothed at
     600 ms (matching bpMs) instead of 250 ms, for the musicGate only.
     Percussion alternates sub-heavy and bp-heavy at hit rate; the
     mismatched fast denominators let speechFrac spike through the
     musicGate per hit, and the instant-attack scoreEnv latches the
     spikes. The matched ratio reads the duty-weighted mean instead.

Prints per-window percentiles for: held flatness, old flatness, contrast,
speechFrac fast/slow, hfCrest, modAvg. Run with the analysis venv python
(needs soundfile).
"""

import sys
from pathlib import Path

import numpy as np
import soundfile as sf
from scipy import signal

ADV = Path(__file__).parent / "out"
DRIVE = ("/Users/michaelcurtis/Library/CloudStorage/"
         "GoogleDrive-michael@producedbymkc.com/My Drive/01 Projects/"
         "Livestream Leveler")
MOSAIC = f"{DRIVE}/Mosaic Recordings/Mosaic_Pre Leveler.wav"

# (label, path, t0, t1) — 10 s pre-roll is added automatically for EMA warmup
WINDOWS = [
    ("corpus guitar (fingerpicked)", ADV / "CASE_01_GUITAR_48k.wav", 5, 45),
    ("corpus piano",                 ADV / "CASE_02_PIANO_48k.wav", 5, 45),
    ("corpus percussion",            ADV / "CASE_03_PERCUSSION_48k.wav", 5, 45),
    ("corpus remote voice",          ADV / "CASE_04_REMOTE_VOICE_48k.wav", 2, 40),
    ("corpus flute (post-entrance)", ADV / "CASE_05_FLUTE_SILENCE_48k.wav", 4, 35),
    ("corpus whisper  [SAFETY]",     ADV / "CASE_06_WHISPER_PRAYER_48k.wav", 2, 33),
    ("corpus cont: speech half",     ADV / "CASE_07_CONTINUITY_48k.wav", 1, 18),
    ("corpus cont: guitar half",     ADV / "CASE_07_CONTINUITY_48k.wav", 20, 50),
    ("Mosaic handheld annc [SAFETY]", MOSAIC, 96, 272),
    ("Mosaic intimate prayer [SAFETY]", MOSAIC, 304, 435),
    ("Mosaic song (build/drop/big)", MOSAIC, 449, 660),
    ("Mosaic big chorus 11:04",      MOSAIC, 659, 669),
    ("Mosaic big chorus 17:06",      MOSAIC, 1021, 1031),
    ("Mosaic down chorus 19:02",     MOSAIC, 1137, 1147),
    ("Mosaic prechorus 23:02",       MOSAIC, 1382, 1413),
    ("Mosaic tender acoustic 25:16", MOSAIC, 1511, 1521),
    ("Mosaic 2-pastor exch [SAFETY]", MOSAIC, 1700, 1745),
    ("Mosaic sermon 30:01  [SAFETY]", MOSAIC, 1796, 1806),
]


def ema_coef(sr_like, seconds):
    return np.exp(-1.0 / (sr_like * seconds))


def onepole_lp(x, coef):
    return signal.lfilter([1.0 - coef], [1.0, -coef], x)


def onepole_hp(x, coef):
    return signal.lfilter([coef, -coef], [1.0, -coef], x)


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


def analyze(path, t0, t1, preroll=10.0):
    info = sf.info(str(path))
    sr = info.samplerate
    f0 = max(0, int((t0 - preroll) * sr))
    n = min(int(t1 * sr), info.frames) - f0
    x, _ = sf.read(str(path), start=f0, frames=n, dtype="float32",
                   always_2d=True)
    x = x.astype(np.float64)
    nch = x.shape[1]
    t_off = f0 / sr

    # ---- flatness frames (2048/1024 at 48k; sr-scaled like the C++ fix) ----
    nper = 1 << int(round(np.log2(sr / (48000.0 / 2048.0))))
    hop = nper // 2
    fF, tF, ZF = signal.stft(x.mean(axis=1), fs=sr, nperseg=nper,
                             noverlap=nper - hop)
    band = (fF >= 500) & (fF <= 4000)
    Pb = np.abs(ZF[band, :]) ** 2 + 1e-20
    frameFlat = np.exp(np.mean(np.log(Pb), axis=0)) / np.mean(Pb, axis=0)
    framePow = np.mean(Pb, axis=0)

    hop_s = hop / sr
    a_ema = np.exp(-hop_s / 1.5)     # existing 1.5 s flatness EMA
    a_fast = np.exp(-hop_s / 0.25)
    a_slow = np.exp(-hop_s / 2.0)
    a_ctr = np.exp(-hop_s / 1.0)
    a_peak = np.exp(-hop_s / 30.0)   # running-peak decay
    reprime_frames = int(3.0 / hop_s)
    warmup_frames = int(np.ceil(4.0 / hop_s))  # contrast: slow ref converges first
    fconv_frames = int(np.ceil(1.5 / hop_s))   # fresh flatness converges fast
    a_fconv = np.exp(-hop_s / 0.3)

    nF = len(frameFlat)
    flat_old = np.empty(nF)   # current behavior: every frame updates
    flat_new = np.empty(nF)   # silence-held
    contrast = np.empty(nF)
    eo = en = fastF = slowF = ctr = None
    peak = 1e-20
    silent_run = 0
    active_run = 0
    for i in range(nF):
        f = frameFlat[i]
        eo = f if eo is None else a_ema * eo + (1 - a_ema) * f
        flat_old[i] = eo

        peak = max(framePow[i], peak * a_peak)
        active = framePow[i] > peak * 1e-6 and framePow[i] > 1e-15
        if active:
            if en is None or silent_run > reprime_frames:
                en, fastF, slowF, ctr = f, f, f, 0.0
                active_run = 0
            else:
                a_e = a_fconv if active_run <= fconv_frames else a_ema
                en = a_e * en + (1 - a_e) * f
                fastF = a_fast * fastF + (1 - a_fast) * f
                slowF = a_slow * slowF + (1 - a_slow) * f
                active_run += 1
                if active_run > warmup_frames:
                    ctr = a_ctr * ctr + (1 - a_ctr) * abs(fastF - slowF)
            silent_run = 0
        else:
            silent_run += 1
        flat_new[i] = 1.0 if en is None else en
        contrast[i] = 0.0 if ctr is None else ctr

    # ---- speechFrac fast (250 ms sub/hi) vs classification (600 ms) ----
    sos = kweight_sos(sr)
    k = np.column_stack([signal.sosfilt(sos, x[:, c]) for c in range(nch)])
    hpC = np.exp(-2 * np.pi * 200.0 / sr)
    lpC = np.exp(-2 * np.pi * 4000.0 / sr)
    subC = np.exp(-2 * np.pi * 80.0 / sr)
    hiC = np.exp(-2 * np.pi * 5000.0 / sr)
    bp2 = np.zeros(len(x))
    for c in range(nch):
        bp2 += onepole_lp(onepole_hp(k[:, c], hpC), lpC) ** 2
    sub2 = np.zeros(len(x))
    hi2 = np.zeros(len(x))
    for c in range(nch):
        sub2 += onepole_lp(x[:, c], subC) ** 2
        hi2 += onepole_hp(x[:, c], hiC) ** 2
    bpMs = onepole_lp(bp2, ema_coef(sr, 0.600))
    sub250 = onepole_lp(sub2, ema_coef(sr, 0.250))
    hi250 = onepole_lp(hi2, ema_coef(sr, 0.250))
    sub600 = onepole_lp(sub2, ema_coef(sr, 0.600))
    hi600 = onepole_lp(hi2, ema_coef(sr, 0.600))
    sfFast = bpMs / np.maximum(bpMs + sub250 + hi250, 1e-12)
    sfSlow = bpMs / np.maximum(bpMs + sub600 + hi600, 1e-12)

    # ---- hfCrest + modAvg (context, unchanged behavior) ----
    hfC = np.exp(-2 * np.pi * 4000.0 / sr)
    hfAbs = np.zeros(len(x))
    for c in range(nch):
        hfAbs += np.abs(onepole_hp(x[:, c], hfC))
    hfEnv = onepole_lp(hfAbs, ema_coef(sr, 0.020))
    hfMean = onepole_lp(hfEnv, ema_coef(sr, 1.0))
    rel = np.exp(-1.0 / (sr * 1.0))
    hfPeak = np.empty(len(x))
    p = 1e-6
    for i in range(0, len(x)):
        e = hfEnv[i]
        p = e if e > p else p * rel
        hfPeak[i] = p
    hfCrest = hfPeak / np.maximum(hfMean, 1e-12)

    detAbs = np.zeros(len(x))
    hpD = np.exp(-2 * np.pi * 500.0 / sr)
    for c in range(nch):
        detAbs += np.abs(onepole_lp(onepole_hp(k[:, c], hpD), lpC))
    envF = onepole_lp(detAbs, ema_coef(sr, 0.020))
    modS = onepole_lp(envF, ema_coef(sr, 0.250))
    ac = envF - modS
    modV = onepole_lp(ac * ac, ema_coef(sr, 0.250))
    modI = np.sqrt(np.maximum(modV, 0)) / np.maximum(modS, 1e-9)
    modA = onepole_lp(modI, ema_coef(sr, 0.300))

    # ---- stats over the report window, on a 10 ms grid ----
    tFr = tF + t_off
    wF = (tFr >= t0) & (tFr <= t1)
    step = max(1, int(sr * 0.01))
    idx = np.arange(0, len(x), step)
    tS = t_off + idx / sr
    wS = (tS >= t0) & (tS <= t1)

    def pct(a, w):
        v = a[w]
        return (np.percentile(v, 25), np.median(v), np.percentile(v, 75))

    return {
        "flat_new": pct(flat_new, wF),
        "flat_old": pct(flat_old, wF),
        "contrast": pct(contrast, wF),
        "sf_fast": pct(sfFast[idx], wS),
        "sf_slow": pct(sfSlow[idx], wS),
        "hfCrest": pct(hfCrest[idx], wS),
        "modAvg": pct(modA[idx], wS),
    }


def main():
    cols = ["flat_new", "flat_old", "contrast", "sf_fast", "sf_slow",
            "hfCrest", "modAvg"]
    print(f"{'window':34s}" + "".join(f"  {c:>21s}" for c in cols))
    for label, path, t0, t1 in WINDOWS:
        if not Path(path).exists():
            print(f"{label:34s}  MISSING: {path}")
            continue
        r = analyze(path, t0, t1)
        line = f"{label:34s}"
        for c in cols:
            p25, med, p75 = r[c]
            line += f"  {p25:6.3f}/{med:6.3f}/{p75:6.3f}"
        print(line)
        sys.stdout.flush()


if __name__ == "__main__":
    main()
