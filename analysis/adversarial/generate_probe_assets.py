#!/usr/bin/env python3
"""
Probe assets for the v0.9.x detector-robustness ideas. Each targets a
specific hypothesised hole in the v0.9.1 detector; the point is to find out,
by tracing them through detector_trace.py, whether the hole is real before
writing any C++. Three ideas under test:

  centroid movement   — does a tonal instrument that passes flatness+crest+
                        contrast still get caught by spectral-centroid motion,
                        and does wah/filter-sweep (a centroid FALSIFIER) wrongly
                        trip it?
  F0 contour          — same residual-tonal hole, pitch-glide axis.
  syllable-gated M/S  — does dry centred dialog + stereo reverb (a real PA
                        case) wrongly fail to enter a dialog section because
                        the reverb tail drags centerDom below the gate?

Assets (48k + 96k, 24-bit, -3 dBFS, same format as the corpus):

  PROBE_WIDE_VOICE     real TTS speech + decorrelated stereo plate reverb.
                       Hypothesis: should read as dialog, currently may not.
  PROBE_BOWED_STRING   sustained bowed-string (violin-ish) with bow noise +
                       light vibrato. HF bow noise may open crest; bow-grain
                       may give flatness alternation -> residual tonal hole.
  PROBE_WAH_GUITAR     filter-swept sustained chord. Centroid sweeps at
                       musical rate -> the explicit FALSIFIER for a centroid
                       feature (must NOT read as dialog).
  PROBE_PORTAMENTO     a lead synth gliding pitch continuously (fake speech-
                       like F0 glide) -> the FALSIFIER for an F0-contour
                       feature (must NOT read as dialog).

Reuses the corpus generator's I/O + TTS helpers.
"""

import sys
from pathlib import Path

import numpy as np
from scipy import signal

sys.path.insert(0, str(Path(__file__).parent))
from generate_corpus import (  # noqa: E402
    write_wav24, peak_normalize, rms_normalize, tts, SPEECH_TEXT_LONG, RATES,
)


# ---------------------------------------------------------------------------
# stereo plate reverb (Schroeder: 4 combs + 2 allpass, decorrelated L/R)
# ---------------------------------------------------------------------------

def _comb(x, delay, g):
    y = np.zeros_like(x)
    buf = np.zeros(delay)
    bi = 0
    for n in range(len(x)):
        d = buf[bi]
        buf[bi] = x[n] + g * d
        y[n] = d
        bi = (bi + 1) % delay
    return y


def _allpass(x, delay, g):
    y = np.zeros_like(x)
    buf = np.zeros(delay)
    bi = 0
    for n in range(len(x)):
        d = buf[bi]
        v = x[n] + (-g) * d
        buf[bi] = v
        y[n] = d + g * v
        bi = (bi + 1) % delay
    return y


def plate(x, sr, combs, ap):
    acc = np.zeros_like(x)
    for dms, g in combs:
        acc += _comb(x, max(1, int(sr * dms * 1e-3)), g)
    acc /= len(combs)
    for dms, g in ap:
        acc = _allpass(acc, max(1, int(sr * dms * 1e-3)), g)
    return acc


def make_wide_voice(sr):
    dry = rms_normalize(tts(SPEECH_TEXT_LONG, "Samantha", sr), -20.0)
    # two decorrelated plates (different prime-ish delays) for a wide tail
    combsL = [(29.7, 0.84), (37.1, 0.82), (41.1, 0.80), (43.7, 0.78)]
    combsR = [(31.3, 0.84), (35.9, 0.82), (39.3, 0.80), (45.1, 0.78)]
    wetL = plate(dry, sr, combsL, [(5.0, 0.7), (1.7, 0.7)])
    wetR = plate(dry, sr, combsR, [(6.1, 0.7), (2.3, 0.7)])
    wetL = rms_normalize(wetL, -26.0)
    wetR = rms_normalize(wetR, -26.0)
    # dry centred, wet wide: ~40% wet (a hall-ish PA send)
    L = dry + wetL
    R = dry + wetR
    return np.column_stack([L, R])


# ---------------------------------------------------------------------------
# bowed string: sawtooth-ish harmonic stack + bow noise + slow vibrato
# ---------------------------------------------------------------------------

def make_bowed_string(sr, duration=33.0, seed=71):
    rng = np.random.default_rng(seed)
    nrng = np.random.default_rng(seed + 1)
    n = int(sr * duration)
    audio = np.zeros(n)
    # a slow melodic line, longish notes (sustained bowing)
    scale = [293.66, 329.63, 392.00, 440.00, 493.88, 587.33]  # D-ish
    t = 0.5
    while t < duration - 1.5:
        f0 = scale[rng.integers(0, len(scale))]
        dur = rng.uniform(1.2, 2.2)
        nn = int(sr * dur)
        tt = np.arange(nn) / sr
        vib = 1.0 + 0.006 * np.sin(2 * np.pi * 5.5 * tt) * np.clip(tt / 0.4, 0, 1)
        phase = 2 * np.pi * np.cumsum(f0 * vib) / sr
        # sawtooth via harmonic sum (1/k), in-band partials fill 500-4k
        tone = np.zeros(nn)
        for k in range(1, 18):
            if k * f0 >= sr * 0.45:
                break
            tone += (1.0 / k) * np.sin(k * phase)
        # bow noise: band-limited 1.5-6 kHz, amplitude tracks a slow grain
        grain = 0.5 + 0.5 * np.abs(np.sin(2 * np.pi * 7.0 * tt))  # ~7 Hz bow grain
        b, a = signal.butter(2, [1500 / (sr / 2), min(6000 / (sr / 2), 0.99)], "band")
        bow = signal.lfilter(b, a, nrng.normal(0, 1, nn)) * 0.06 * grain
        env = np.minimum(tt / 0.08, 1.0) * np.minimum((dur - tt) / 0.1, 1.0)
        seg = (tone / np.max(np.abs(tone)) + bow) * np.clip(env, 0, 1)
        i0 = int(t * sr)
        end = min(i0 + nn, n)
        audio[i0:end] += seg[: end - i0]
        t += dur * rng.uniform(0.96, 1.05)
    return np.column_stack([audio, audio])


# ---------------------------------------------------------------------------
# wah guitar: sustained chord through a swept band-pass (centroid falsifier)
# ---------------------------------------------------------------------------

def make_wah_guitar(sr, duration=33.0, seed=73):
    rng = np.random.default_rng(seed)
    n = int(sr * duration)
    t = np.arange(n) / sr
    # static chord (sawtooth stack), then sweep a resonant BP across it
    chord = [196.0, 246.94, 392.0, 493.88]
    src = np.zeros(n)
    for f0 in chord:
        ph = 2 * np.pi * f0 * t
        for k in range(1, 14):
            if k * f0 >= sr * 0.45:
                break
            src += (1.0 / k) * np.sin(k * ph)
    src /= np.max(np.abs(src))
    # wah: center sweeps 400->2200 Hz at ~1.2 Hz, applied as time-varying BP
    # via overlap of two static BPs is messy; approximate with a slow LFO on a
    # state-variable BP implemented sample-wise (cheap, mono).
    out = np.zeros(n)
    fc = 400 + 900 * (1 + np.sin(2 * np.pi * 1.2 * t))  # 400..2200
    q = 3.0
    lp = bp = 0.0
    for i in range(n):
        f = 2.0 * np.sin(np.pi * fc[i] / sr)
        hp = src[i] - lp - (1.0 / q) * bp
        bp += f * hp
        lp += f * bp
        out[i] = bp
    out /= np.max(np.abs(out))
    return np.column_stack([out, out])


# ---------------------------------------------------------------------------
# portamento lead: continuous pitch glide (F0-contour falsifier)
# ---------------------------------------------------------------------------

def make_portamento(sr, duration=33.0, seed=79):
    rng = np.random.default_rng(seed)
    n = int(sr * duration)
    audio = np.zeros(n)
    notes = [330, 392, 440, 494, 587, 494, 440, 392]
    t = 0.3
    prev = notes[0]
    idx = 0
    while t < duration - 1.0:
        tgt = notes[idx % len(notes)]
        dur = rng.uniform(0.6, 1.1)
        nn = int(sr * dur)
        tt = np.arange(nn) / sr
        # glide from prev to tgt over the first 40% (portamento), then hold
        gl = np.clip(tt / (0.4 * dur), 0, 1)
        f = prev * (tgt / prev) ** gl
        phase = 2 * np.pi * np.cumsum(f) / sr
        tone = np.sin(phase) + 0.4 * np.sin(2 * phase) + 0.15 * np.sin(3 * phase)
        env = np.minimum(tt / 0.03, 1.0) * np.minimum((dur - tt) / 0.05, 1.0)
        seg = tone * np.clip(env, 0, 1)
        i0 = int(t * sr)
        end = min(i0 + nn, n)
        audio[i0:end] += seg[: end - i0]
        prev = tgt
        idx += 1
        t += dur * rng.uniform(0.97, 1.03)
    return np.column_stack([audio, audio])


PROBES = [
    ("PROBE_WIDE_VOICE", make_wide_voice),
    ("PROBE_BOWED_STRING", make_bowed_string),
    ("PROBE_WAH_GUITAR", make_wah_guitar),
    ("PROBE_PORTAMENTO", make_portamento),
]


def main():
    outdir = Path(__file__).parent / "probe"
    outdir.mkdir(parents=True, exist_ok=True)
    for sr in RATES:
        tag = f"{sr // 1000}k"
        for name, fn in PROBES:
            x = peak_normalize(fn(sr))
            ch = 1 if x.ndim == 1 else x.shape[1]
            write_wav24(outdir / f"{name}_{tag}.wav", sr, x)
            dur = (x.shape[0] if x.ndim > 1 else len(x)) / sr
            print(f"  {name}_{tag}: {dur:.1f}s {ch}ch")
    print("done.")


if __name__ == "__main__":
    main()
