"""Acoustic feature extraction matching source/dsp/SpectralFlatness.h & DspSafety.h.

48 kHz, 2048-pt normalized Hann FFT (matching juce::dsp::WindowingFunction::hann),
50% overlap (1024-sample / 21.33 ms hop), +-8.0 detector clamp (DspSafety.h),
anti-phase mono fallback (sumMid2 < 0.05 * max(sumL2, sumR2) -> louder channel),
-60 dB peak-relative + 1e-15 absolute silence hold, 32 log-mel bands (80 Hz-8 kHz),
compact M/S center-ratio feature, plus exact 500-4000 Hz spectral flatness and
flatness-contrast EMAs (C_in = 35 total channels).

Supports two causal feature normalization modes:
  - 'ema':   silence-frozen ~3 s broadband-energy EMA baseline (trim-invariant),
             re-primed after > 3 s held silence (matching SpectralFlatness.h).
  - 'fixed': fixed training-set per-band mean and std.
"""

from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path
from typing import Literal

import numpy as np

SAMPLE_RATE = 48000
FFT_SIZE = 2048
HOP_SIZE = 1024
HOP_SEC = HOP_SIZE / SAMPLE_RATE  # 0.021333333... s (46.875 Hz)

N_MELS = 32
MEL_FMIN = 80.0
MEL_FMAX = 8000.0
DETECTOR_CLAMP = 8.0  # source/dsp/DspSafety.h kMaxDetectorSample

# Exact SpectralFlatness.h constants at 48 kHz / 2048-pt FFT
FLAT_BIN_LO = max(1, int(np.floor(500.0 * FFT_SIZE / SAMPLE_RATE)))   # 21
FLAT_BIN_HI = min(FFT_SIZE // 2, int(np.ceil(4000.0 * FFT_SIZE / SAMPLE_RATE)))  # 171
FLAT_EMA_COEF = float(np.exp(-HOP_SEC / 1.5))
FLAT_FAST_COEF = float(np.exp(-HOP_SEC / 0.25))
FLAT_SLOW_COEF = float(np.exp(-HOP_SEC / 2.0))
CONTRAST_COEF = float(np.exp(-HOP_SEC / 1.0))
PEAK_DECAY_COEF = float(np.exp(-HOP_SEC / 30.0))
REPRIME_FRAMES = int(np.ceil(3.0 / HOP_SEC))     # 141 frames (~3.008 s)
WARMUP_FRAMES = int(np.ceil(4.0 / HOP_SEC))      # 188 frames (~4.011 s)
FAST_CONV_FRAMES = int(np.ceil(1.5 / HOP_SEC))   # 71 frames (~1.515 s)
FAST_CONV_COEF = float(np.exp(-HOP_SEC / 0.3))
EMA_BASE_COEF = float(np.exp(-HOP_SEC / 3.0))    # ~3 s broadband EMA baseline

NormMode = Literal["ema", "fixed"]


def _hz_to_mel(hz: np.ndarray | float) -> np.ndarray | float:
    return 2595.0 * np.log10(1.0 + np.asarray(hz, dtype=np.float64) / 700.0)


def _mel_to_hz(mel: np.ndarray | float) -> np.ndarray | float:
    return 700.0 * (10.0 ** (np.asarray(mel, dtype=np.float64) / 2595.0) - 1.0)


def build_hann_window() -> np.ndarray:
    """DC-normalized symmetric Hann window matching juce::dsp::WindowingFunction::hann."""
    i = np.arange(FFT_SIZE, dtype=np.float64)
    raw = 0.5 - 0.5 * np.cos(2.0 * np.pi * i / float(FFT_SIZE - 1))
    factor = float(FFT_SIZE) / float(np.sum(raw))
    return (raw * factor).astype(np.float32)


def build_mel_filterbank(
    sr: int = SAMPLE_RATE,
    n_fft: int = FFT_SIZE,
    n_mels: int = N_MELS,
    fmin: float = MEL_FMIN,
    fmax: float = MEL_FMAX,
) -> np.ndarray:
    """Area-normalized triangular HTK mel filterbank of shape (n_mels, n_fft // 2 + 1)."""
    n_bins = n_fft // 2 + 1
    freqs = np.arange(n_bins, dtype=np.float64) * (sr / float(n_fft))
    m_lo = _hz_to_mel(fmin)
    m_hi = _hz_to_mel(fmax)
    mel_pts = np.linspace(m_lo, m_hi, n_mels + 2)
    hz_pts = _mel_to_hz(mel_pts)

    fb = np.zeros((n_mels, n_bins), dtype=np.float64)
    for m in range(n_mels):
        f_l, f_c, f_r = hz_pts[m], hz_pts[m + 1], hz_pts[m + 2]
        up = (freqs - f_l) / max(f_c - f_l, 1e-12)
        down = (f_r - freqs) / max(f_r - f_c, 1e-12)
        tri = np.maximum(0.0, np.minimum(up, down))
        s = tri.sum()
        if s <= 0.0:
            nearest = int(np.argmin(np.abs(freqs - f_c)))
            tri[nearest] = 1.0
            s = 1.0
        fb[m] = tri / s
    return fb.astype(np.float32)


_HANN_WIN = build_hann_window()
_MEL_FB = build_mel_filterbank()


@dataclass
class NormStats:
    """Normalization statistics fitted strictly on training-set active frames."""

    mode: NormMode
    mean: np.ndarray        # shape (32,)
    std: np.ndarray         # shape (32,)
    flat_mean: float = 0.0
    flat_std: float = 1.0
    contrast_mean: float = 0.0
    contrast_std: float = 1.0

    def save(self, path: str | Path) -> None:
        Path(path).write_text(
            json.dumps(
                {
                    "mode": self.mode,
                    "mean": self.mean.tolist(),
                    "std": self.std.tolist(),
                    "flat_mean": float(self.flat_mean),
                    "flat_std": float(self.flat_std),
                    "contrast_mean": float(self.contrast_mean),
                    "contrast_std": float(self.contrast_std),
                },
                indent=2,
            )
        )

    @classmethod
    def load(cls, path: str | Path) -> "NormStats":
        d = json.loads(Path(path).read_text())
        return cls(
            mode=d["mode"],
            mean=np.asarray(d["mean"], dtype=np.float32),
            std=np.asarray(d["std"], dtype=np.float32),
            flat_mean=float(d.get("flat_mean", 0.0)),
            flat_std=float(d.get("flat_std", 1.0)),
            contrast_mean=float(d.get("contrast_mean", 0.0)),
            contrast_std=float(d.get("contrast_std", 1.0)),
        )


def _sanitize_stereo(audio: np.ndarray) -> np.ndarray:
    """Convert audio to contiguous float32 shape (N, 2) matching sanitizeDetectorSample (+-8.0 clamp)."""
    x = np.asarray(audio, dtype=np.float32)
    if x.ndim == 1:
        x = np.column_stack([x, x])
    elif x.shape[1] == 1:
        x = np.column_stack([x[:, 0], x[:, 0]])
    elif x.shape[1] > 2:
        x = x[:, :2]
    x = np.where(np.isfinite(x), x, 0.0)
    x = np.clip(x, -DETECTOR_CLAMP, DETECTOR_CLAMP)
    return np.ascontiguousarray(x, dtype=np.float32)


class _FlatnessTracker:
    """Shared state machine implementing exact SpectralFlatness.h dynamics."""

    def __init__(self) -> None:
        self.reset()

    def reset(self) -> None:
        self.running_peak = 1e-20
        self.held_frames = 0
        self.active_frames = 0
        self.primed = False
        self.flatness = 1.0
        self.fast_flat = 1.0
        self.slow_flat = 1.0
        self.contrast = 0.0

    def step(self, total_lr: float, frame_pow: float, frame_flat: float) -> tuple[bool, bool, float, float]:
        if total_lr <= 0.0:
            self.running_peak = max(1e-20, self.running_peak * PEAK_DECAY_COEF)
            if self.held_frames <= REPRIME_FRAMES:
                self.held_frames += 1
            return False, False, self.flatness, self.contrast

        self.running_peak = max(frame_pow, self.running_peak * PEAK_DECAY_COEF)
        is_act = (frame_pow > self.running_peak * 1e-6) and (frame_pow > 1e-15)
        if not is_act:
            if self.held_frames <= REPRIME_FRAMES:
                self.held_frames += 1
            return False, False, self.flatness, self.contrast

        reprime = (not self.primed) or (self.held_frames > REPRIME_FRAMES)
        if reprime:
            self.flatness = frame_flat
            self.fast_flat = frame_flat
            self.slow_flat = frame_flat
            self.contrast = 0.0
            self.active_frames = 0
            self.primed = True
        else:
            fc = FAST_CONV_COEF if self.active_frames <= FAST_CONV_FRAMES else FLAT_EMA_COEF
            self.flatness = fc * self.flatness + (1.0 - fc) * frame_flat
            self.fast_flat = FLAT_FAST_COEF * self.fast_flat + (1.0 - FLAT_FAST_COEF) * frame_flat
            self.slow_flat = FLAT_SLOW_COEF * self.slow_flat + (1.0 - FLAT_SLOW_COEF) * frame_flat
            self.active_frames = min(self.active_frames + 1, WARMUP_FRAMES + 1)
            if self.active_frames > WARMUP_FRAMES:
                self.contrast = CONTRAST_COEF * self.contrast + (1.0 - CONTRAST_COEF) * abs(
                    self.fast_flat - self.slow_flat
                )
        self.held_frames = 0
        return True, reprime, self.flatness, self.contrast


def _compute_fft_frame_quantities(frames: np.ndarray) -> tuple[
    np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray
]:
    """Compute per-frame mel_db, center_ratio, total_lr, frame_pow, frame_flat."""
    l = frames[:, :, 0].astype(np.float64)
    r = frames[:, :, 1].astype(np.float64)
    m = 0.5 * (l + r)

    sum_l2 = np.sum(l * l, axis=1)
    sum_r2 = np.sum(r * r, axis=1)
    sum_mid2 = np.sum(m * m, axis=1)

    total_lr = sum_l2 + sum_r2
    mid_collapsed = sum_mid2 < 0.05 * np.maximum(sum_l2, sum_r2)
    louder = np.where((sum_l2 >= sum_r2)[:, None], l, r)
    src = np.where(mid_collapsed[:, None], louder, m).astype(np.float32)

    denom = np.maximum(0.5 * total_lr, 1e-20)
    center_ratio = np.where(total_lr > 0.0, np.clip(sum_mid2 / denom, 0.0, 1.0), 0.5).astype(np.float32)

    spec = np.fft.rfft(src * _HANN_WIN[None, :], axis=1)
    power = (spec.real.astype(np.float64) ** 2 + spec.imag.astype(np.float64) ** 2) + 1e-20

    band_pow = power[:, FLAT_BIN_LO : FLAT_BIN_HI + 1]
    frame_pow = np.mean(band_pow, axis=1)
    frame_flat = np.exp(np.mean(np.log(band_pow), axis=1)) / np.maximum(frame_pow, 1e-20)

    mel_pow = np.maximum(power.astype(np.float32) @ _MEL_FB.T, 1e-18)
    mel_db = (10.0 * np.log10(mel_pow)).astype(np.float32)
    return mel_db, center_ratio, total_lr, frame_pow, frame_flat


def extract_raw_frames(audio_48k: np.ndarray) -> dict[str, np.ndarray]:
    """Compute exact SpectralFlatness-aligned raw features.

    Returns dict with:
      - mel_db:       float32 (T, 32) unnormalized 10*log10(mel_pow)
      - center_ratio: float32 (T,) in [0, 1], sumMid2 / (0.5 * (sumL2 + sumR2))
      - flatness:     float32 (T,) SpectralFlatness.h smoothed 500-4000 Hz flatness
      - contrast:     float32 (T,) SpectralFlatness.h flatness contrast EMA
      - active:       bool    (T,) SpectralFlatness -60 dB peak-relative + 1e-15 gate
      - reprime_edge: bool    (T,) True on first active frame or after >3 s held silence
      - frame_pow:    float32 (T,) 500-4000 Hz mean bin power
      - frame_flat:   float32 (T,) instantaneous per-frame spectral flatness
      - t_sec:        float64 (T,) causal hop completion time in seconds
    """
    x = _sanitize_stereo(audio_48k)
    n_frames = x.shape[0] // HOP_SIZE
    if n_frames == 0:
        return {
            "mel_db": np.zeros((0, N_MELS), dtype=np.float32),
            "center_ratio": np.zeros((0,), dtype=np.float32),
            "flatness": np.zeros((0,), dtype=np.float32),
            "contrast": np.zeros((0,), dtype=np.float32),
            "active": np.zeros((0,), dtype=bool),
            "reprime_edge": np.zeros((0,), dtype=bool),
            "frame_pow": np.zeros((0,), dtype=np.float32),
            "frame_flat": np.zeros((0,), dtype=np.float32),
            "t_sec": np.zeros((0,), dtype=np.float64),
        }

    padded = np.zeros((n_frames * HOP_SIZE + HOP_SIZE, 2), dtype=np.float32)
    padded[HOP_SIZE:] = x[: n_frames * HOP_SIZE]
    s0, s1 = padded.strides
    frames = np.lib.stride_tricks.as_strided(
        padded,
        shape=(n_frames, FFT_SIZE, 2),
        strides=(HOP_SIZE * s0, s0, s1),
    )
    mel_db, center_ratio, total_lr, frame_pow, frame_flat = _compute_fft_frame_quantities(frames)

    active = np.zeros(n_frames, dtype=bool)
    reprime_edge = np.zeros(n_frames, dtype=bool)
    flatness = np.empty(n_frames, dtype=np.float32)
    contrast = np.empty(n_frames, dtype=np.float32)

    tracker = _FlatnessTracker()
    for t in range(n_frames):
        is_act, rep, fl_t, ct_t = tracker.step(float(total_lr[t]), float(frame_pow[t]), float(frame_flat[t]))
        active[t] = is_act
        reprime_edge[t] = rep
        flatness[t] = fl_t
        contrast[t] = ct_t

    t_sec = (np.arange(1, n_frames + 1, dtype=np.float64) * HOP_SIZE) / float(SAMPLE_RATE)
    return {
        "mel_db": mel_db,
        "center_ratio": center_ratio,
        "flatness": flatness,
        "contrast": contrast,
        "active": active,
        "reprime_edge": reprime_edge,
        "frame_pow": frame_pow.astype(np.float32),
        "frame_flat": frame_flat.astype(np.float32),
        "t_sec": t_sec,
    }


def compute_ema_relative_mel(raw: dict[str, np.ndarray]) -> np.ndarray:
    """Silence-frozen ~3 s broadband-energy EMA subtraction (strictly trim-invariant)."""
    mel_db = raw["mel_db"]
    active = raw["active"]
    reprime_edge = raw["reprime_edge"]
    n_frames = mel_db.shape[0]
    rel_db = np.empty_like(mel_db)
    if n_frames == 0:
        return rel_db

    frame_levels = np.mean(mel_db, axis=1)
    ema_level = 0.0
    primed = False
    for t in range(n_frames):
        if active[t]:
            lvl = float(frame_levels[t])
            if (not primed) or reprime_edge[t]:
                ema_level = lvl
                primed = True
            else:
                ema_level = EMA_BASE_COEF * ema_level + (1.0 - EMA_BASE_COEF) * lvl
            rel_db[t] = np.clip(mel_db[t] - ema_level, -60.0, 30.0)
        else:
            if primed:
                rel_db[t] = np.clip(mel_db[t] - ema_level, -60.0, 30.0)
            else:
                rel_db[t] = -60.0
    return rel_db


def normalize_features(
    raw: dict[str, np.ndarray],
    stats: NormStats,
    include_ms: bool = True,
) -> np.ndarray:
    """Normalize raw features into model input tensor of shape (T, C), float32.

    C = 35 when include_ms=True:
      [0..31] 32 normalized log-mel bands
      [32]    center_ratio in [-1, +1] (0.0 during silence)
      [33]    normalized 500-4000 Hz spectral flatness EMA
      [34]    normalized 500-4000 Hz flatness contrast EMA
    """
    n_frames = raw["mel_db"].shape[0]
    c_out = N_MELS + (3 if include_ms else 2)
    if n_frames == 0:
        return np.zeros((0, c_out), dtype=np.float32)

    if stats.mode == "ema":
        base = compute_ema_relative_mel(raw)
    elif stats.mode == "fixed":
        base = raw["mel_db"]
    else:
        raise ValueError(f"Unknown norm mode: {stats.mode}")

    norm_mel = (base - stats.mean[None, :]) / np.maximum(stats.std[None, :], 1e-4)
    norm_mel = np.clip(norm_mel, -10.0, 10.0).astype(np.float32)

    norm_flat = np.clip(
        (raw["flatness"] - stats.flat_mean) / max(stats.flat_std, 1e-4),
        -10.0,
        10.0,
    ).astype(np.float32)
    norm_flat = np.where(raw["active"], norm_flat, 0.0).astype(np.float32)
    norm_cont = np.clip(
        (raw["contrast"] - stats.contrast_mean) / max(stats.contrast_std, 1e-4),
        -10.0,
        10.0,
    ).astype(np.float32)
    norm_cont = np.where(raw["active"], norm_cont, 0.0).astype(np.float32)

    if not include_ms:
        return np.concatenate([norm_mel, norm_flat[:, None], norm_cont[:, None]], axis=1)

    cr = (2.0 * raw["center_ratio"] - 1.0).astype(np.float32)
    cr = np.where(raw["active"], cr, 0.0).astype(np.float32)
    return np.concatenate([norm_mel, cr[:, None], norm_flat[:, None], norm_cont[:, None]], axis=1)


def fit_norm_stats(
    raw_list: list[dict[str, np.ndarray]],
    mode: NormMode,
) -> NormStats:
    """Fit mean/std strictly across active frames of training mixtures."""
    mel_chunks = []
    flat_chunks = []
    cont_chunks = []
    for raw in raw_list:
        act = raw["active"]
        if not np.any(act):
            continue
        if mode == "ema":
            vals = compute_ema_relative_mel(raw)[act]
        elif mode == "fixed":
            vals = raw["mel_db"][act]
        else:
            raise ValueError(f"Unknown norm mode: {mode}")
        mel_chunks.append(vals.astype(np.float64))
        flat_chunks.append(raw["flatness"][act].astype(np.float64))
        cont_chunks.append(raw["contrast"][act].astype(np.float64))

    all_mels = np.concatenate(mel_chunks, axis=0)
    all_flat = np.concatenate(flat_chunks, axis=0)
    all_cont = np.concatenate(cont_chunks, axis=0)
    return NormStats(
        mode=mode,
        mean=np.mean(all_mels, axis=0).astype(np.float32),
        std=np.maximum(np.std(all_mels, axis=0), 1e-3).astype(np.float32),
        flat_mean=float(np.mean(all_flat)),
        flat_std=float(max(np.std(all_flat), 1e-3)),
        contrast_mean=float(np.mean(all_cont)),
        contrast_std=float(max(np.std(all_cont), 1e-3)),
    )


class StreamingFeatureExtractor:
    """Chunked causal extractor mathematically identical to extract_raw_frames + normalize_features."""

    def __init__(self, stats: NormStats, include_ms: bool = True) -> None:
        self.stats = stats
        self.include_ms = include_ms
        self.tracker = _FlatnessTracker()
        self.reset()

    def reset(self) -> None:
        self.prev_tail = np.zeros((HOP_SIZE, 2), dtype=np.float32)
        self.sample_rem = np.zeros((0, 2), dtype=np.float32)
        self.tracker.reset()
        self.primed = False
        self.ema_level = 0.0

    def process_chunk(self, audio_48k: np.ndarray) -> np.ndarray:
        x = _sanitize_stereo(audio_48k)
        if len(self.sample_rem) > 0:
            x = np.concatenate([self.sample_rem, x], axis=0)
        n_frames = x.shape[0] // HOP_SIZE
        self.sample_rem = x[n_frames * HOP_SIZE :].copy()
        c_out = N_MELS + (3 if self.include_ms else 2)
        if n_frames == 0:
            return np.zeros((0, c_out), dtype=np.float32)

        usable = x[: n_frames * HOP_SIZE]
        padded = np.concatenate([self.prev_tail, usable], axis=0)
        self.prev_tail = usable[-HOP_SIZE:].copy()

        s0, s1 = padded.strides
        frames = np.lib.stride_tricks.as_strided(
            padded,
            shape=(n_frames, FFT_SIZE, 2),
            strides=(HOP_SIZE * s0, s0, s1),
        )
        mel_db, center_ratio, total_lr, frame_pow, frame_flat = _compute_fft_frame_quantities(frames)

        active = np.zeros(n_frames, dtype=bool)
        flatness = np.empty(n_frames, dtype=np.float32)
        contrast = np.empty(n_frames, dtype=np.float32)

        if self.stats.mode == "ema":
            base = np.empty_like(mel_db)
            frame_levels = np.mean(mel_db, axis=1)
        else:
            base = mel_db

        for t in range(n_frames):
            is_act, reprime, fl_t, ct_t = self.tracker.step(
                float(total_lr[t]), float(frame_pow[t]), float(frame_flat[t])
            )
            active[t] = is_act
            flatness[t] = fl_t
            contrast[t] = ct_t

            if self.stats.mode == "ema":
                if is_act:
                    lvl = float(frame_levels[t])
                    if (not self.primed) or reprime:
                        self.ema_level = lvl
                        self.primed = True
                    else:
                        self.ema_level = EMA_BASE_COEF * self.ema_level + (1.0 - EMA_BASE_COEF) * lvl
                    base[t] = np.clip(mel_db[t] - self.ema_level, -60.0, 30.0)
                else:
                    if self.primed:
                        base[t] = np.clip(mel_db[t] - self.ema_level, -60.0, 30.0)
                    else:
                        base[t] = -60.0

        norm_mel = (base - self.stats.mean[None, :]) / np.maximum(self.stats.std[None, :], 1e-4)
        norm_mel = np.clip(norm_mel, -10.0, 10.0).astype(np.float32)
        norm_flat = np.clip(
            (flatness - self.stats.flat_mean) / max(self.stats.flat_std, 1e-4),
            -10.0,
            10.0,
        ).astype(np.float32)
        norm_flat = np.where(active, norm_flat, 0.0).astype(np.float32)
        norm_cont = np.clip(
            (contrast - self.stats.contrast_mean) / max(self.stats.contrast_std, 1e-4),
            -10.0,
            10.0,
        ).astype(np.float32)
        norm_cont = np.where(active, norm_cont, 0.0).astype(np.float32)

        if not self.include_ms:
            return np.concatenate([norm_mel, norm_flat[:, None], norm_cont[:, None]], axis=1)

        cr = (2.0 * center_ratio - 1.0).astype(np.float32)
        cr = np.where(active, cr, 0.0).astype(np.float32)
        return np.concatenate([norm_mel, cr[:, None], norm_flat[:, None], norm_cont[:, None]], axis=1)


def run_self_test() -> None:
    """Verify streaming/batch parity, reset(), +-12 dB EMA invariance, and anti-phase mono fallback."""
    rng = np.random.default_rng(123)
    sr = SAMPLE_RATE
    t = np.arange(sr * 8) / float(sr)
    # 2 s tone (+ tiny -80 dBFS preamp floor) -> 3.5 s silence -> 2.5 s broadband noise (warmup + reprime)
    tone = 0.08 * np.sin(2.0 * np.pi * 440.0 * t[: sr * 2]) + 1e-4 * rng.normal(0.0, 1.0, sr * 2)
    sil = np.zeros(int(sr * 3.5), dtype=np.float32)
    noise = 0.04 * rng.normal(0.0, 1.0, sr * 8 - len(tone) - len(sil)).astype(np.float32)
    sig = np.concatenate([tone, sil, noise]).astype(np.float32)
    stereo = np.column_stack([sig, sig])

    raw = extract_raw_frames(stereo)
    stats = fit_norm_stats([raw], mode="ema")
    batch = normalize_features(raw, stats, include_ms=True)
    assert batch.shape[1] == 35, f"Expected 35 channels, got {batch.shape}"

    ext = StreamingFeatureExtractor(stats, include_ms=True)
    chunks1 = [ext.process_chunk(stereo[i : i + 777]) for i in range(0, len(stereo), 777)]
    stream1 = np.concatenate(chunks1, axis=0)
    assert stream1.shape == batch.shape
    diff1 = float(np.max(np.abs(batch - stream1)))
    assert diff1 < 1e-6, f"Streaming parity diff {diff1}"

    ext.reset()
    chunks2 = [ext.process_chunk(stereo[i : i + 2049]) for i in range(0, len(stereo), 2049)]
    stream2 = np.concatenate(chunks2, axis=0)
    diff2 = float(np.max(np.abs(batch - stream2)))
    assert diff2 < 1e-6, f"Reset/chunk-size parity diff {diff2}"

    max_tdiff = 0.0
    for gdb in (-12.0, 12.0):
        shifted = normalize_features(extract_raw_frames(stereo * (10.0 ** (gdb / 20.0))), stats, include_ms=True)
        tdiff = float(np.max(np.abs(batch - shifted)))
        max_tdiff = max(max_tdiff, tdiff)
        assert tdiff < 2e-5, f"EMA trim invariance diff at {gdb} dB: {tdiff}"

    anti = np.column_stack([sig, -sig])
    raw_anti = extract_raw_frames(anti)
    assert int(np.sum(raw_anti["active"])) == int(np.sum(raw["active"]))
    assert float(np.mean(raw_anti["center_ratio"][raw_anti["active"]])) == 0.0
    print(f"features.py self-test PASSED (channels={batch.shape[1]}, stream_diff={diff1:.2e}, trim_diff={max_tdiff:.2e})")


if __name__ == "__main__":
    run_self_test()
