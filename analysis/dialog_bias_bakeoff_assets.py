#!/usr/bin/env python3
"""
Linux-safe fixtures for the dialog-bias bake-off.

Instrument cases reuse analysis/adversarial/generate_corpus.py (Karplus-Strong
guitar, piano, cajon, flute) and generate_probe_assets.py (bowed / wah /
portamento). Speech, whisper, sung, harmonica, chorus, and beds are
source-filter or mix synths so this environment does not need macOS `say`.

These are class stand-ins for Mosaic windows, not a replacement for them.
Pass --mosaic to dialog_bias_bakeoff.py when Mosaic_Pre Leveler.wav is present.
"""

from __future__ import annotations

import sys
from pathlib import Path

import numpy as np
from scipy import signal

ADV = Path(__file__).resolve().parent / "adversarial"
sys.path.insert(0, str(ADV))
from generate_corpus import (  # noqa: E402
    make_flute,
    make_guitar,
    make_percussion,
    make_piano,
    peak_normalize,
    rms_normalize,
    write_wav24,
)
from generate_probe_assets import (  # noqa: E402
    make_bowed_string,
    make_portamento,
    make_wah_guitar,
    plate,
)

SR = 48000


def fade_in(x, sr, seconds=0.4):
    x = np.array(x, copy=True, dtype=np.float64)
    n = min(len(x), int(sr * seconds))
    ramp = (np.linspace(0.0, 1.0, n) ** 2)
    if x.ndim == 1:
        x[:n] *= ramp
    else:
        x[:n] *= ramp[:, None]
    return x


def _formant_resonators(sr, f1, f2, f3, bw=(90.0, 110.0, 140.0)):
    sos = []
    for f, b in zip((f1, f2, f3), bw):
        r = np.exp(-np.pi * b / sr)
        a = [1.0, -2.0 * r * np.cos(2.0 * np.pi * f / sr), r * r]
        sos.append([1.0, 0.0, 0.0, a[0], a[1], a[2]])
    return np.array(sos)


def _hp90(x, sr):
    b, a = signal.butter(2, 90.0 / (sr * 0.5), "high")
    return signal.lfilter(b, a, x)


def _consonant_noise(n, sr, rng):
    b, a = signal.butter(2, [1800.0 / (sr * 0.5), min(0.98, 5500.0 / (sr * 0.5))], "band")
    return signal.lfilter(b, a, rng.normal(0, 1, n))


def _harmonic_from_f0(sr, f0):
    phase = 2 * np.pi * np.cumsum(f0) / sr
    y = np.zeros_like(f0)
    for k in (1, 2, 3, 4, 5):
        y += (1.0 / k) * np.sin(k * phase)
    peak = np.max(np.abs(y))
    return y / peak if peak > 0 else y


def _articulate(sr, duration, rng, *, metrical=False, bpm=84.0, whisper=False,
                f0_parked=False):
    """Syllabic voice built like the C++ speechLike fixture (noise consonants
    + in-band formant sines, which the harmonicity gate treats as speech),
    plus a harmonic layer so F0 stability is a real cue.

    Spoken: irregular IOIs, intoned/jittered F0.
    Sung: beat-locked IOIs, parked F0 + vibrato, same consonants so the
    *current* detector can still false-trigger — the case we need.
    """
    n = int(sr * duration)
    out = np.zeros(n)
    vowels = [(700.0, 1350.0, 2700.0, 5200.0),
              (430.0, 980.0, 2440.0, 4900.0),
              (570.0, 840.0, 2410.0, 5100.0),
              (300.0, 2290.0, 3010.0, 5300.0)]
    scale = [196.0, 220.0, 246.9, 261.6, 293.7, 329.6]
    beat = 60.0 / bpm
    t = 0.25
    while t < duration - 0.2:
        if metrical:
            syl = beat * float(rng.choice([0.5, 1.0, 1.0]))
            gap = 0.02
        else:
            syl = float(rng.uniform(0.16, 0.28))
            # Occasional breath so 0.5 s ACF is not a free syllable-rate lock.
            gap = float(rng.uniform(0.35, 0.70) if rng.random() < 0.12
                        else rng.uniform(0.02, 0.08))
        i0 = int(t * sr)
        i1 = min(n, int((t + syl) * sr))
        nn = i1 - i0
        if nn <= 8:
            break
        tt = np.arange(nn) / sr
        noise = rng.normal(0, 1, nn)
        cons_frac = 0.55 if whisper else (0.18 if metrical else 0.22)
        c_n = max(1, int(nn * cons_frac))
        cons = _consonant_noise(c_n, sr, rng)
        env = 0.15 + 0.85 * np.sin(np.pi * np.clip(tt / max(syl, 1e-3), 0, 1))
        formants = vowels[int(rng.integers(0, len(vowels)))]
        carrier = np.zeros(nn)
        if not whisper:
            for amp, f in zip((0.45, 0.30, 0.18, 0.07), formants):
                carrier += amp * np.sin(2 * np.pi * f * (t + tt))
            if f0_parked:
                f00 = float(scale[int(rng.integers(0, len(scale)))])
                vib = 1.0 + 0.010 * np.sin(2 * np.pi * 5.6 * tt) * np.clip(tt / 0.1, 0, 1)
                f0 = np.full(nn, f00) * vib
            else:
                f00 = float(rng.uniform(110.0, 170.0))
                drift = 2.0 ** ((rng.uniform(-3.0, 3.0) * tt / max(syl, 1e-3)) / 12.0)
                jitter = 1.0 + 0.018 * rng.normal(0, 1, nn)
                f0 = f00 * drift * jitter
            harmonic = 0.55 * _harmonic_from_f0(sr, f0)
            vowel = env * (carrier + harmonic + 0.12 * noise)
        else:
            # Whisper must stay broadband enough for the flatness path
            # (corpus whisper p25 ≈ 0.167). Formant-shaped noise alone
            # reads tonal-low and the harmonicity gate shuts.
            b, aa = signal.butter(2, [500.0 / (sr * 0.5),
                                      min(0.98, 4000.0 / (sr * 0.5))], "band")
            band = signal.lfilter(b, aa, noise)
            shaped = signal.sosfilt(_formant_resonators(sr, *formants[:3]), noise)
            vowel = env * (0.35 * shaped + 0.85 * band)
        seg = vowel.copy()
        seg[:c_n] = 0.70 * cons * np.exp(-np.arange(c_n) / (sr * 0.035)) + 0.15 * seg[:c_n]
        out[i0:i1] += seg
        t += syl + gap
    out = _hp90(out, sr)
    out = rms_normalize(out, -22.0 if whisper else -18.0)
    return fade_in(np.column_stack([out, out]), sr, 0.35)


def make_spoken(sr, duration=24.0, seed=3, whisper=False):
    rng = np.random.default_rng(seed)
    return _articulate(sr, duration, rng, metrical=False, whisper=whisper,
                       f0_parked=False)


def make_sung(sr, duration=24.0, seed=5, bpm=84.0):
    rng = np.random.default_rng(seed)
    return _articulate(sr, duration, rng, metrical=True, bpm=bpm, whisper=False,
                       f0_parked=True)


def make_harmonica(sr, duration=24.0, seed=7, bpm=96.0):
    """Formant-y reed: syllabic envelope, harmonic stack, metrical."""
    rng = np.random.default_rng(seed)
    n = int(sr * duration)
    audio = np.zeros(n)
    beat = 60.0 / bpm
    notes = [392.0, 440.0, 493.9, 523.3, 587.3, 659.3]
    t = 0.3
    while t < duration - 0.25:
        dur = beat * float(rng.choice([0.5, 0.5, 1.0]))
        if rng.random() < 0.12:
            t += dur
            continue
        i0 = int(t * sr)
        nn = int(sr * dur)
        tt = np.arange(nn) / sr
        f0 = float(notes[int(rng.integers(0, len(notes)))])
        tone = np.zeros(nn)
        for k in range(1, 10):
            if k * f0 >= sr * 0.45:
                break
            tone += (1.0 / k) * np.sin(2 * np.pi * k * f0 * tt)
        tone /= np.max(np.abs(tone))
        # two moving-ish formants via resonant BP — speech-like but tonal
        y = signal.sosfilt(_formant_resonators(sr, 700, 1450, 2400), tone)
        env = np.minimum(tt / 0.012, 1.0) * np.minimum((dur - tt) / 0.03, 1.0)
        end = min(i0 + nn, n)
        audio[i0:end] += (y * np.clip(env, 0, 1))[: end - i0]
        t += dur
    audio = rms_normalize(audio, -18.0)
    return fade_in(np.column_stack([audio, audio]), sr, 0.4)


def make_pad(sr, n, f0=110.0, rms_db=-32.0, seed=9):
    rng = np.random.default_rng(seed)
    t = np.arange(n) / sr
    pad = (0.6 * np.sin(2 * np.pi * f0 * t)
           + 0.25 * np.sin(2 * np.pi * 2 * f0 * t)
           + 0.1 * np.sin(2 * np.pi * 3 * f0 * t))
    b, a = signal.butter(2, 400.0 / (sr * 0.5), "low")
    pad = signal.lfilter(b, a, pad + 0.02 * rng.normal(0, 1, n))
    return rms_normalize(pad, rms_db)


def mix_over_pad(lead, sr, pad_db=-32.0):
    if lead.ndim == 1:
        lead = np.column_stack([lead, lead])
    n = lead.shape[0]
    pad = make_pad(sr, n, rms_db=pad_db)
    out = lead.copy()
    out[:, 0] += pad
    out[:, 1] += 0.97 * pad
    return out


def make_dense_chorus(sr, duration=24.0, seed=13):
    rng = np.random.default_rng(seed)
    n = int(sr * duration)
    t = np.arange(n) / sr
    beat = 0.5
    pos = (np.arange(n) % int(sr * beat)).astype(np.float64)
    pulse = 0.78 + 0.22 * (0.5 + 0.5 * np.sin(2 * np.pi * 2.0 * t)) ** 2
    bass = 0.42 * np.sin(2 * np.pi * 55.0 * t) + 0.18 * np.sin(2 * np.pi * 110.0 * t)
    chord_l = (0.24 * np.sin(2 * np.pi * 220.0 * t)
               + 0.20 * np.sin(2 * np.pi * 330.0 * t)
               + 0.16 * np.sin(2 * np.pi * 554.0 * t)
               + 0.12 * np.sin(2 * np.pi * 880.0 * t)
               + 0.08 * np.sin(2 * np.pi * 1760.0 * t))
    chord_r = (0.22 * np.sin(2 * np.pi * 221.5 * t + 0.3)
               + 0.18 * np.sin(2 * np.pi * 333.0 * t + 0.2)
               + 0.16 * np.sin(2 * np.pi * 557.0 * t + 0.5)
               + 0.10 * np.sin(2 * np.pi * 884.0 * t + 0.1)
               + 0.08 * np.sin(2 * np.pi * 1768.0 * t + 0.4))
    kt = pos / sr
    kick = np.where(pos < sr * 0.070, 0.85 * np.sin(2 * np.pi * 58.0 * kt) * np.exp(-kt / 0.030), 0.0)
    snare_pos = pos - sr * 0.250
    snare = np.where((snare_pos >= 0) & (snare_pos < sr * 0.050),
                     0.30 * rng.normal(0, 1, n) * np.exp(-np.maximum(snare_pos, 0) / (sr * 0.011)),
                     0.0)
    hat = 0.035 * rng.normal(0, 1, n)
    l = bass + pulse * chord_l + kick + snare + hat
    r = 0.92 * bass + pulse * chord_r + 0.95 * kick + snare - hat
    return fade_in(peak_normalize(np.column_stack([l, r])), sr, 0.3)


def make_wide_spoken(sr, duration=24.0, seed=3):
    dry = make_spoken(sr, duration, seed=seed)[:, 0]
    dry = rms_normalize(dry, -20.0)
    combs_l = [(29.7, 0.84), (37.1, 0.82), (41.1, 0.80), (43.7, 0.78)]
    combs_r = [(31.3, 0.84), (35.9, 0.82), (39.3, 0.80), (45.1, 0.78)]
    wet_l = rms_normalize(plate(dry, sr, combs_l, [(5.0, 0.7), (1.7, 0.7)]), -26.0)
    wet_r = rms_normalize(plate(dry, sr, combs_r, [(6.1, 0.7), (2.3, 0.7)]), -26.0)
    return fade_in(peak_normalize(np.column_stack([dry + wet_l, dry + wet_r])), sr, 0.4)


def make_remote_spoken(sr, duration=24.0, seed=3):
    x = make_spoken(sr, duration, seed=seed)[:, 0]
    b, a = signal.butter(4, 300.0 / (sr * 0.5), "high")
    x = signal.lfilter(b, a, x)
    b, a = signal.butter(4, 3400.0 / (sr * 0.5), "low")
    x = signal.lfilter(b, a, x)
    return fade_in(np.column_stack([x, x]), sr, 0.4)


def make_continuity(sr, seed=11):
    speech = make_spoken(sr, duration=18.0, seed=seed)[:, 0]
    speech = rms_normalize(speech, -20.0)
    guitar = make_guitar(sr, duration=22.0, seed=seed, do_fade=False)
    guitar = rms_normalize(guitar, -20.0)
    x = np.concatenate([speech, guitar])
    return np.column_stack([x, x])


def stereoize(x):
    x = np.asarray(x)
    if x.ndim == 1:
        return np.column_stack([x, x])
    if x.shape[1] == 1:
        return np.column_stack([x[:, 0], x[:, 0]])
    return x


def write_case(outdir: Path, name: str, x, sr=SR):
    x = peak_normalize(stereoize(x))
    path = outdir / f"{name}.wav"
    write_wav24(path, sr, x)
    return path, x.shape[0] / sr


def make_poky_synth(sr, duration=20.0, seed=91):
    rng = np.random.default_rng(seed)
    n = int(sr * duration)
    audio = np.zeros(n)
    scale = [196.0, 220.0, 247.0, 262.0, 294.0, 330.0, 349.0, 392.0]
    t = 0.4
    while t < duration - 0.3:
        f0 = float(scale[int(rng.integers(0, len(scale)))])
        dur = float(rng.uniform(0.07, 0.16))
        gap = float(rng.uniform(0.08, 0.22))
        nn = int(sr * dur)
        tt = np.arange(nn) / sr
        phase = 2 * np.pi * f0 * tt
        tone = np.zeros(nn)
        for k in range(1, 12):
            if k * f0 >= sr * 0.45:
                break
            tone += (1.0 / k) * np.sin(k * phase)
        tone /= np.max(np.abs(tone))
        env = np.exp(-tt / 0.045) * np.minimum(tt / 0.004, 1.0)
        i0 = int(t * sr)
        end = min(i0 + nn, n)
        audio[i0:end] += (tone * env)[: end - i0]
        t += dur + gap
    return fade_in(np.column_stack([audio, audio]), sr, 0.3)


def generate_all(outdir: Path):
    outdir.mkdir(parents=True, exist_ok=True)
    cases = [
        ("spoken", lambda: make_spoken(SR)),
        ("whisper", lambda: make_spoken(SR, whisper=True, seed=4)),
        ("remote", lambda: make_remote_spoken(SR)),
        ("wide_spoken", lambda: make_wide_spoken(SR)),
        ("spoken_over_pad", lambda: mix_over_pad(make_spoken(SR), SR, -30.0)),
        ("sung", lambda: make_sung(SR)),
        ("sung_over_pad", lambda: mix_over_pad(make_sung(SR), SR, -30.0)),
        ("harmonica", lambda: make_harmonica(SR)),
        ("dense_chorus", lambda: make_dense_chorus(SR)),
        ("guitar", lambda: make_guitar(SR, duration=24.0)),
        ("piano", lambda: make_piano(SR, duration=24.0)),
        ("percussion", lambda: make_percussion(SR, duration=24.0)),
        ("flute", lambda: make_flute(SR, duration=28.0)),
        ("bowed_string", lambda: make_bowed_string(SR, duration=24.0)),
        ("wah_guitar", lambda: make_wah_guitar(SR, duration=24.0)),
        ("portamento", lambda: make_portamento(SR, duration=24.0)),
        ("poky_synth", lambda: make_poky_synth(SR, duration=20.0)),
        ("continuity", lambda: make_continuity(SR)),
    ]
    written = []
    for name, fn in cases:
        path, dur = write_case(outdir, name, fn())
        written.append((name, path, dur))
        print(f"  {name}: {dur:.1f}s", flush=True)
    return written
