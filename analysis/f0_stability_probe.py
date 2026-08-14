#!/usr/bin/env python3
"""
Offline probe: F0 stability vs the current AgcLoop voice score.

Question: does parked pitch (low cents-jitter, long stable runs) catch
solo tonal instruments that impersonate voice — flute, bowed string,
portamento lead, poky synth — without vetoing real dialog?

Does not ship. Writes the poky-synth clip under analysis/f0_stability/out/.
"""

import sys
from pathlib import Path

import numpy as np
import soundfile as sf
from scipy import signal as sp_signal

ROOT = Path(__file__).resolve().parent
ADV = ROOT / "adversarial" / "out"
PROBE = ROOT / "adversarial" / "probe"
DRIVE = (
    "/Users/michaelcurtis/Library/CloudStorage/"
    "GoogleDrive-michael@producedbymkc.com/My Drive/01 Projects/"
    "Livestream Leveler"
)
MOSAIC = Path(DRIVE) / "Mosaic Recordings" / "Mosaic_Pre Leveler.wav"
OUT = ROOT / "f0_stability" / "out"

sys.path.insert(0, str(ROOT))
from decode_prior_probe import detector_score  # noqa: E402


def make_poky_synth(sr, duration=20.0, seed=91):
    """Staccato saw blips at syllabic rate, pitches in the speech F0 band."""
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
    peak = np.max(np.abs(audio))
    audio *= (10.0 ** (-3.0 / 20.0)) / max(peak, 1e-12)
    return np.column_stack([audio, audio]).astype(np.float32)


def yin_f0(x, sr, fmin=70.0, fmax=800.0, hop=256, wsize=2048, thresh=0.15):
    """Frame-wise YIN. Returns f0 (Hz, nan if unvoiced) and CMND trough."""
    x = np.asarray(x, dtype=np.float64)
    if x.ndim == 2:
        x = np.mean(x, axis=1)
    n = len(x)
    tau_min = max(2, int(sr / fmax))
    tau_max = min(int(sr / fmin), wsize // 2 - 1)
    n_frames = 1 + max(0, (n - wsize) // hop)
    f0 = np.full(n_frames, np.nan)
    cmnd_min = np.ones(n_frames)
    nfft = 1 << int(np.ceil(np.log2(2 * wsize)))
    win = np.hanning(wsize)
    for i in range(n_frames):
        frame = x[i * hop : i * hop + wsize] * win
        # YIN difference via autocorrelation
        spec = np.fft.rfft(frame, nfft)
        r = np.fft.irfft(np.abs(spec) ** 2, nfft)[: wsize]
        energy = np.cumsum(frame * frame)
        # d[tau] ≈ energy[W-1] + energy[W-1-tau] wait: use 2*(r[0]-r[tau])
        d = np.maximum(r[0] - r[: tau_max + 1], 0.0)
        d[0] = 0.0
        csum = np.cumsum(d)
        tau = np.arange(tau_max + 1)
        cmnd = d.copy()
        cmnd[1:] = d[1:] * tau[1:] / np.maximum(csum[1:], 1e-20)
        # first trough below thresh
        below = np.nonzero(cmnd[tau_min:] < thresh)[0]
        if len(below) == 0:
            t0 = tau_min + int(np.argmin(cmnd[tau_min:]))
            if cmnd[t0] > 0.45:
                continue
        else:
            t0 = tau_min + int(below[0])
        if t0 <= 0 or t0 >= tau_max:
            continue
        # parabolic interpolation
        c0, c1, c2 = cmnd[t0 - 1], cmnd[t0], cmnd[t0 + 1]
        denom = 2.0 * (c0 - 2.0 * c1 + c2)
        shift = 0.0 if abs(denom) < 1e-12 else (c0 - c2) / denom
        tau_hat = t0 + np.clip(shift, -1.0, 1.0)
        f0[i] = sr / tau_hat
        cmnd_min[i] = c1
    return f0, cmnd_min, hop / sr


def f0_metrics(f0, hop_s, park_cents=20.0, local_s=0.100):
    voiced = np.isfinite(f0)
    n = len(f0)
    if n < 4 or not np.any(voiced):
        return {
            "voiced_frac": 0.0,
            "jitter_cents": float("nan"),
            "parked_frac": 0.0,
            "local_std_cents": float("nan"),
            "run_ms": 0.0,
            "stable": 0.0,
        }
    vf = float(np.mean(voiced))
    cents = 1200.0 * np.log2(np.clip(f0, 1.0, None))
    dcent = np.diff(cents)
    pair = voiced[:-1] & voiced[1:]
    if np.any(pair):
        jitter = float(np.median(np.abs(dcent[pair])))
        parked = float(np.mean(np.abs(dcent[pair]) < park_cents))
    else:
        jitter = float("nan")
        parked = 0.0

    w = max(3, int(round(local_s / hop_s)))
    local_stds = []
    for i in range(n - w + 1):
        sl = cents[i : i + w]
        m = voiced[i : i + w]
        if np.mean(m) < 0.8:
            continue
        local_stds.append(float(np.std(sl[m])))
    local_std = float(np.median(local_stds)) if local_stds else float("nan")

    runs = []
    run = 0
    for v in voiced:
        if v:
            run += 1
        elif run:
            runs.append(run)
            run = 0
    if run:
        runs.append(run)
    run_ms = float(np.median(runs) * hop_s * 1000.0) if runs else 0.0

    # High = instrument-like parked pitch. Zero when unvoiced (whisper).
    jitter_term = 0.0 if not np.isfinite(jitter) else float(
        np.clip(1.0 - jitter / 40.0, 0.0, 1.0)
    )
    local_term = 0.0 if not np.isfinite(local_std) else float(
        np.clip(1.0 - local_std / 30.0, 0.0, 1.0)
    )
    stable = vf * 0.5 * (jitter_term + local_term) * parked

    return {
        "voiced_frac": vf,
        "jitter_cents": jitter,
        "parked_frac": parked,
        "local_std_cents": local_std,
        "run_ms": run_ms,
        "stable": float(stable),
    }


WINDOWS = [
    ("handheld_anno",   "speech",      MOSAIC, 166.0, 186.0),
    ("intimate_prayer", "speech",      MOSAIC, 315.0, 335.0),
    ("two_pastor",      "speech",      MOSAIC, 1710.0, 1730.0),
    ("sermon",          "speech",      MOSAIC, 1791.0, 1811.0),
    ("remote_tts",      "speech_tts",  ADV / "CASE_04_REMOTE_VOICE_48k.wav", 5.0, 25.0),
    ("whisper_prayer",  "unvoiced",    ADV / "CASE_06_WHISPER_PRAYER_48k.wav", 5.0, 25.0),
    ("flute",           "instrument",  ADV / "CASE_05_FLUTE_SILENCE_48k.wav", 8.0, 28.0),
    ("guitar",          "instrument",  ADV / "CASE_01_GUITAR_48k.wav", 10.0, 30.0),
    ("piano",           "instrument",  ADV / "CASE_02_PIANO_48k.wav", 10.0, 30.0),
    ("bowed_string",    "instrument",  PROBE / "PROBE_BOWED_STRING_48k.wav", 4.0, 28.0),
    ("portamento",      "falsifier",   PROBE / "PROBE_PORTAMENTO_48k.wav", 4.0, 28.0),
    ("wah_guitar",      "falsifier",   PROBE / "PROBE_WAH_GUITAR_48k.wav", 4.0, 28.0),
    ("poky_synth",      "instrument",  OUT / "POKY_SYNTH_48k.wav", 2.0, 18.0),
    ("prechorus",       "sung",        MOSAIC, 1382.0, 1402.0),
]


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    poky_path = OUT / "POKY_SYNTH_48k.wav"
    if not poky_path.exists():
        sf.write(str(poky_path), make_poky_synth(48000), 48000, subtype="PCM_24")
        print(f"wrote {poky_path.name}")

    missing = [w for w in WINDOWS if not Path(w[2]).exists()]
    if missing:
        print("missing audio:")
        for row in missing:
            print(f"  {row[0]}: {row[2]}")
        sys.exit(1)

    print(f"{'label':18s} {'class':11s} {'voice':>6s} {'sect%':>5s} "
          f"{'voiced':>6s} {'jitter':>7s} {'park%':>6s} {'locStd':>7s} "
          f"{'runMs':>6s} {'stable':>6s}")
    print("-" * 98)

    rows = []
    for label, cls, path, t0, t1 in WINDOWS:
        info = sf.info(str(path))
        sr = info.samplerate
        f0s = int(t0 * sr)
        n = min(int((t1 - t0) * sr), info.frames - f0s)
        x, _ = sf.read(str(path), start=f0s, frames=n, dtype="float32", always_2d=True)
        f0, _, hop_s = yin_f0(x, sr)
        m = f0_metrics(f0, hop_s)
        print(f"detector {label}...", flush=True)
        det = detector_score(path, t0, t1)
        rows.append((label, cls, det, m))
        j = m["jitter_cents"]
        ls = m["local_std_cents"]
        print(
            f"{label:18s} {cls:11s} {det['score_median']:6.3f} "
            f"{100.0 * det['section_frac']:4.0f}% "
            f"{100.0 * m['voiced_frac']:5.0f}% "
            f"{(j if np.isfinite(j) else float('nan')):7.1f} "
            f"{100.0 * m['parked_frac']:5.0f}% "
            f"{(ls if np.isfinite(ls) else float('nan')):7.1f} "
            f"{m['run_ms']:6.0f} {m['stable']:6.3f}",
            flush=True,
        )

    print()
    print("class medians:")
    by = {}
    for label, cls, det, m in rows:
        by.setdefault(cls, []).append((det, m))
    for cls, items in by.items():
        voice = float(np.median([d["score_median"] for d, _ in items]))
        stable = float(np.median([m["stable"] for _, m in items]))
        jitter = float(np.nanmedian([m["jitter_cents"] for _, m in items]))
        parked = float(np.median([m["parked_frac"] for _, m in items]))
        print(f"  {cls:11s}  voiceScore={voice:.3f}  f0Stable={stable:.3f}  "
              f"jitter={jitter:.1f}¢  parked={100*parked:.0f}%")

    speech_s = [m["stable"] for _, cls, _, m in rows if cls == "speech"]
    inst_s = [m["stable"] for _, cls, _, m in rows if cls == "instrument"]
    if speech_s and inst_s:
        gap = float(np.median(inst_s) - np.median(speech_s))
        print()
        print(f"instrument−speech f0Stable gap: {gap:+.3f}  "
              f"(need large positive; overlap means it cannot veto instruments)")
        print("speech f0Stable:", ", ".join(f"{v:.3f}" for v in speech_s))
        print("instrument f0Stable:", ", ".join(f"{v:.3f}" for v in inst_s))

    print()
    print("residual hole check (instrument/falsifier with voiceScore > 0.25):")
    holes = [(l, c, d, m) for l, c, d, m in rows
             if c in ("instrument", "falsifier") and d["score_median"] > 0.25]
    if not holes:
        print("  none — current harmonicity gate already zeros these clips")
    else:
        for l, c, d, m in holes:
            print(f"  {l:18s} voice={d['score_median']:.3f}  "
                  f"f0Stable={m['stable']:.3f}  jitter={m['jitter_cents']:.1f}¢")


if __name__ == "__main__":
    main()
