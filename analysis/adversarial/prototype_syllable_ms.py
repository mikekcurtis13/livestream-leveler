#!/usr/bin/env python3
"""
Offline prototype of syllable-gated M/S center-dominance, the one detector
idea with a demonstrated hole (PROBE_WIDE_VOICE: dry centred speech + stereo
reverb sections only 27% because the decorrelated tail drags centerDom below
the gate).

Idea: the direct (centred) sound dominates during syllable ONSETS; the
decorrelated reverb tail dominates between them. So accumulate the speech-band
M/S only while the detector envelope is RISING (envFast > k*modSlowEnv) — a
syllable onset — and hold otherwise. centerDom then measures the direct sound.

This prints, per labeled window, both the current continuous centerDom and the
syllable-gated centerDom, so we can confirm:
  - PROBE_WIDE_VOICE      gated centerDom rises toward 1.0 (hole closed)
  - Mosaic dialog          stays high (no breakage)
  - Mosaic chorus / music  stays low OR is irrelevant (musicGate vetoes) — a
                           center-panned lead must NOT gain a section path
  - dry corpus voice       unchanged (already centred/mono)

Run with the analysis venv python.
"""

import sys
from pathlib import Path

import numpy as np
import soundfile as sf
from scipy import signal

ADV = Path(__file__).parent
DRIVE = ("/Users/michaelcurtis/Library/CloudStorage/"
         "GoogleDrive-michael@producedbymkc.com/My Drive/01 Projects/"
         "Livestream Leveler")
MOSAIC = f"{DRIVE}/Mosaic Recordings/Mosaic_Pre Leveler.wav"

WINDOWS = [
    ("PROBE wide voice [HOLE]", ADV / "probe/PROBE_WIDE_VOICE_48k.wav", 14, 40),
    ("corpus remote (dry) [keep]", ADV / "out/CASE_04_REMOTE_VOICE_48k.wav", 2, 40),
    ("corpus whisper (dry) [keep]", ADV / "out/CASE_06_WHISPER_PRAYER_48k.wav", 2, 33),
    ("Mosaic intimate prayer [keep]", MOSAIC, 304, 435),
    ("Mosaic projected sermon [keep]", MOSAIC, 1696, 1904),
    ("Mosaic big chorus [music]", MOSAIC, 659, 669),
    ("Mosaic down chorus [music]", MOSAIC, 1137, 1147),
    ("Mosaic prechorus [music]", MOSAIC, 1382, 1413),
    ("Mosaic tender acoustic [music]", MOSAIC, 1511, 1521),
]


def kweight_sos(sr):
    f0, G, Q = 1681.974450955533, 3.999843853973347, 0.7071752369554196
    K = np.tan(np.pi * f0 / sr); Vh = 10 ** (G / 20); Vb = Vh ** 0.4996667741545416
    a0 = 1 + K / Q + K * K
    sos1 = [(Vh + Vb * K / Q + K * K) / a0, 2 * (K * K - Vh) / a0,
            (Vh - Vb * K / Q + K * K) / a0, 1.0, 2 * (K * K - 1) / a0,
            (1 - K / Q + K * K) / a0]
    f0, Q = 38.13547087602444, 0.5003270373238773
    K = np.tan(np.pi * f0 / sr); a0 = 1 + K / Q + K * K
    sos2 = [1.0 / a0, -2.0 / a0, 1.0 / a0, 1.0, 2 * (K * K - 1) / a0,
            (1 - K / Q + K * K) / a0]
    return np.array([sos1, sos2])


def onepole_hp(x, c): return signal.lfilter([c, -c], [1.0, -c], x)
def onepole_lp(x, c): return signal.lfilter([1.0 - c], [1.0, -c], x)
def ema(x, c): return signal.lfilter([1.0 - c], [1.0, -c], x)


def analyze(path, t0, t1, preroll=10.0):
    info = sf.info(str(path)); sr = info.samplerate
    f0 = max(0, int((t0 - preroll) * sr))
    nread = min(int(t1 * sr), info.frames) - f0
    x, _ = sf.read(str(path), start=f0, frames=nread, dtype="float32", always_2d=True)
    x = x.astype(np.float64); nch = x.shape[1]; t_off = f0 / sr
    if nch < 2:
        x = np.column_stack([x[:, 0], x[:, 0]])

    sos = kweight_sos(sr)
    k = np.column_stack([signal.sosfilt(sos, x[:, c]) for c in range(2)])
    hpC = np.exp(-2 * np.pi * 200.0 / sr); lpC = np.exp(-2 * np.pi * 4000.0 / sr)
    hpD = np.exp(-2 * np.pi * 500.0 / sr)
    bandMs = np.exp(-1.0 / (sr * 0.250))
    envFastC = np.exp(-1.0 / (sr * 0.020)); modSlowC = np.exp(-1.0 / (sr * 0.250))

    bp = np.column_stack([onepole_lp(onepole_hp(k[:, c], hpC), lpC) for c in range(2)])
    Lbp, Rbp = bp[:, 0], bp[:, 1]
    M = 0.5 * (Lbp + Rbp); S = 0.5 * (Lbp - Rbp)

    # detector-band envelope -> syllable-onset gate (envFast rising over slow ref)
    detAbs = np.abs(onepole_lp(onepole_hp(k[:, 0], hpD), lpC)) + \
             np.abs(onepole_lp(onepole_hp(k[:, 1], hpD), lpC))
    envFast = ema(detAbs, envFastC); modSlow = ema(envFast, modSlowC)
    onset = envFast > (1.15 * modSlow)   # syllable-onset instants

    # continuous (current) center-dominance
    MbpMs = ema(M * M, bandMs); SbpMs = ema(S * S, bandMs)
    cdCont = MbpMs / np.maximum(MbpMs + SbpMs, 1e-12)

    # syllable-gated: only update the M/S EMAs during onsets, hold otherwise
    coef = bandMs
    msq = M * M; ssq = S * S
    Mg = np.empty(len(M)); Sg = np.empty(len(S))
    em = es = 1e-12
    for i in range(len(M)):
        if onset[i]:
            em = coef * em + (1 - coef) * msq[i]
            es = coef * es + (1 - coef) * ssq[i]
        Mg[i] = em; Sg[i] = es
    cdGate = Mg / np.maximum(Mg + Sg, 1e-12)

    t = t_off + np.arange(len(x)) / sr
    w = (t >= t0) & (t <= t1)
    return (float(np.median(cdCont[w])), float(np.median(cdGate[w])),
            float(np.mean(onset[w])))


def main():
    print(f"{'window':34s} {'cd_cont':>8s} {'cd_gated':>9s} {'onset%':>7s}  "
          f"{'centerGate 0.85->0.95':>22s}")
    print("-" * 92)
    for label, path, t0, t1 in WINDOWS:
        if not Path(path).exists():
            print(f"{label:34s}  MISSING {path}"); continue
        cont, gate, onf = analyze(path, t0, t1)

        def g(v): return np.clip((v - 0.85) / (0.95 - 0.85), 0, 1)
        print(f"{label:34s} {cont:8.3f} {gate:9.3f} {100*onf:6.1f}%  "
              f"gate {g(cont):.2f} -> {g(gate):.2f}")
        sys.stdout.flush()


if __name__ == "__main__":
    main()
