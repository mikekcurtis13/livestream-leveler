#!/usr/bin/env python3
"""
Extract spectral features from a WAV at 100 ms hop resolution.

Outputs:
  out/<name>.csv  — time, centroid, bandwidth, crest_bb, crest_sb, lufs_st
  out/<name>.png  — time-series plot of all features

Per-window features are EMA-smoothed with ~500 ms TC to match the proposed
v0.4 presence-index time constant.
"""

import argparse
import os
import sys
from pathlib import Path

import numpy as np
import soundfile as sf
from scipy import signal


WIN_MS = 50.0          # analysis window
HOP_MS = 100.0         # output hop
SMOOTH_TC_S = 0.5      # EMA time constant
SPEECH_BAND_HZ = (200.0, 4000.0)
LUFS_BLOCK_S = 0.4     # ITU-R BS.1770 momentary block; we'll compute short-term too
LUFS_ST_S = 3.0


def dialog_tilt_sos(sr):
    """RBJ biquads approximating Neutron 5 Sculptor 'Dialogue' @ strength 40
    on the announcement/pastor mic of the Mosaic capture:
      - Low shelf:  +0.7 dB @ 200 Hz   (chest body)
      - Peak:       -2.0 dB @ 1000 Hz, Q=0.7  (boxy scoop)
      - High shelf: +0.7 dB @ 5000 Hz  (presence/articulation)
    This is the approximate tilt Michael wants the stream feed to already
    have before hitting Stream Leveler.
    """
    def biquad(b0, b1, b2, a0, a1, a2):
        return [b0 / a0, b1 / a0, b2 / a0, 1.0, a1 / a0, a2 / a0]

    def low_shelf(f0, gain_db, Q=0.707):
        A = 10 ** (gain_db / 40.0)
        w0 = 2 * np.pi * f0 / sr
        cw = np.cos(w0)
        sw = np.sin(w0)
        alpha = sw / (2 * Q)
        b0 = A * ((A + 1) - (A - 1) * cw + 2 * np.sqrt(A) * alpha)
        b1 = 2 * A * ((A - 1) - (A + 1) * cw)
        b2 = A * ((A + 1) - (A - 1) * cw - 2 * np.sqrt(A) * alpha)
        a0 = (A + 1) + (A - 1) * cw + 2 * np.sqrt(A) * alpha
        a1 = -2 * ((A - 1) + (A + 1) * cw)
        a2 = (A + 1) + (A - 1) * cw - 2 * np.sqrt(A) * alpha
        return biquad(b0, b1, b2, a0, a1, a2)

    def high_shelf(f0, gain_db, Q=0.707):
        A = 10 ** (gain_db / 40.0)
        w0 = 2 * np.pi * f0 / sr
        cw = np.cos(w0)
        sw = np.sin(w0)
        alpha = sw / (2 * Q)
        b0 = A * ((A + 1) + (A - 1) * cw + 2 * np.sqrt(A) * alpha)
        b1 = -2 * A * ((A - 1) + (A + 1) * cw)
        b2 = A * ((A + 1) + (A - 1) * cw - 2 * np.sqrt(A) * alpha)
        a0 = (A + 1) - (A - 1) * cw + 2 * np.sqrt(A) * alpha
        a1 = 2 * ((A - 1) - (A + 1) * cw)
        a2 = (A + 1) - (A - 1) * cw - 2 * np.sqrt(A) * alpha
        return biquad(b0, b1, b2, a0, a1, a2)

    def peak(f0, gain_db, Q):
        A = 10 ** (gain_db / 40.0)
        w0 = 2 * np.pi * f0 / sr
        cw = np.cos(w0)
        sw = np.sin(w0)
        alpha = sw / (2 * Q)
        b0 = 1 + alpha * A
        b1 = -2 * cw
        b2 = 1 - alpha * A
        a0 = 1 + alpha / A
        a1 = -2 * cw
        a2 = 1 - alpha / A
        return biquad(b0, b1, b2, a0, a1, a2)

    return np.array([
        low_shelf(200.0, 0.7),
        peak(1000.0, -2.0, 0.7),
        high_shelf(5000.0, 0.7),
    ])


def kweight(sr):
    """ITU-R BS.1770 K-weighting filter as a cascade of two biquads.
    Returns (sos)."""
    # Stage 1: pre-filter (high-shelf)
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

    # Stage 2: RLB (high-pass)
    f0 = 38.13547087602444
    Q = 0.5003270373238773
    K = np.tan(np.pi * f0 / sr)
    a0 = 1 + K / Q + K * K
    b0 = 1.0
    b1 = -2.0
    b2 = 1.0
    a1 = 2 * (K * K - 1) / a0
    a2 = (1 - K / Q + K * K) / a0
    sos2 = [b0 / a0, b1 / a0, b2 / a0, 1.0, a1, a2]

    return np.array([sos1, sos2])


def speech_band_filter(x, sr):
    """Bandpass 200–4000 Hz, 4th-order Butterworth."""
    lo, hi = SPEECH_BAND_HZ
    sos = signal.butter(4, [lo, hi], btype="band", fs=sr, output="sos")
    return signal.sosfiltfilt(sos, x)


def ema(values, alpha):
    """Exponential moving average."""
    out = np.empty_like(values, dtype=np.float64)
    if len(values) == 0:
        return out
    s = values[0]
    for i, v in enumerate(values):
        s = alpha * s + (1.0 - alpha) * v
        out[i] = s
    return out


def gated_ema(values, alpha, gate_threshold=-50.0):
    """EMA that only updates when the input is above gate_threshold.
    During gated samples, holds the previous value. Used to track program
    loudness baseline without silence/breath gaps dragging the baseline down."""
    out = np.empty_like(values, dtype=np.float64)
    if len(values) == 0:
        return out
    # Initialize to the first non-gated value (or to threshold if none)
    s = float(values[0]) if values[0] > gate_threshold else gate_threshold
    for i, v in enumerate(values):
        if v > gate_threshold:
            s = alpha * s + (1.0 - alpha) * v
        out[i] = s
    return out


def short_term_lufs(x, sr, block_s=LUFS_ST_S, hop_s=HOP_MS / 1000.0):
    """Sliding 3 s K-weighted mean-square loudness in LUFS, sampled at hop_s.
    No gating (we want continuous, including silence)."""
    sos = kweight(sr)
    if x.ndim == 2:
        # 2-channel sum-of-squares per BS.1770
        kx = np.column_stack([signal.sosfilt(sos, x[:, c]) for c in range(x.shape[1])])
        ms = np.mean(kx ** 2, axis=1)  # mean across channels per sample
    else:
        kx = signal.sosfilt(sos, x)
        ms = kx ** 2

    block = int(block_s * sr)
    hop = int(hop_s * sr)
    n_hops = max(0, (len(ms) - block) // hop + 1)
    lufs = np.empty(n_hops, dtype=np.float64)
    # Cumulative sum trick for sliding mean
    cs = np.concatenate([[0.0], np.cumsum(ms)])
    for i in range(n_hops):
        s = i * hop
        e = s + block
        m = (cs[e] - cs[s]) / block
        lufs[i] = -0.691 + 10.0 * np.log10(max(m, 1e-12))
    return lufs


def kweight_freq_response(freqs):
    """K-weighting magnitude response (linear) at each frequency in `freqs`.
    Combines the BS.1770 pre-filter (high-shelf at 1681 Hz, +4 dB) and RLB
    high-pass at ~38 Hz. Returns linear magnitude per bin."""
    # Pre-filter: high-shelf
    f0 = 1681.974450955533
    G = 3.999843853973347
    # Approximate the shelf as a smooth ramp on log-frequency.
    # Below f0/2: ~0 dB; above 2*f0: ~G dB; smooth transition in between.
    pre_db = G * 0.5 * (1.0 + np.tanh(np.log2(np.maximum(freqs, 1.0) / f0) * 1.5))
    # RLB: 2nd-order high-pass at ~38 Hz, -12 dB/oct below cutoff
    fc_hp = 38.13547087602444
    hp_db = -10.0 * np.log10(1.0 + (fc_hp / np.maximum(freqs, 1.0)) ** 4)
    db = pre_db + hp_db
    return 10.0 ** (db / 20.0)


def per_window_features(x_mono, x_speech, sr):
    """Compute per-window features at HOP_MS hops. Returns dict of arrays."""
    win = int(WIN_MS / 1000.0 * sr)
    hop = int(HOP_MS / 1000.0 * sr)
    n = len(x_mono)
    n_hops = max(0, (n - win) // hop + 1)

    # Hann window for spectral analysis
    w = signal.windows.hann(win, sym=False).astype(np.float64)

    # FFT setup
    nfft = 1
    while nfft < win:
        nfft *= 2
    freqs = np.fft.rfftfreq(nfft, d=1.0 / sr)
    kw_response = kweight_freq_response(freqs)

    centroid = np.empty(n_hops)
    bandwidth = np.empty(n_hops)
    centroid_kw = np.empty(n_hops)        # K-weighted spectral centroid (perceptual)
    hf_ratio = np.empty(n_hops)           # energy above 4 kHz / total energy
    crest_bb = np.empty(n_hops)
    crest_sb = np.empty(n_hops)
    rms_bb = np.empty(n_hops)

    hf_mask = freqs >= 4000.0

    for i in range(n_hops):
        s = i * hop
        e = s + win
        seg = x_mono[s:e]
        seg_sb = x_speech[s:e]

        Xw = np.fft.rfft(seg * w, n=nfft)
        mag = np.abs(Xw)
        msum = np.sum(mag) + 1e-12
        c = float(np.sum(freqs * mag) / msum)
        b = float(np.sqrt(np.sum(((freqs - c) ** 2) * mag) / msum))
        centroid[i] = c
        bandwidth[i] = b

        # K-weighted centroid: weights upper-mids, attenuates sub-bass
        mag_kw = mag * kw_response
        msum_kw = np.sum(mag_kw) + 1e-12
        centroid_kw[i] = float(np.sum(freqs * mag_kw) / msum_kw)

        # HF energy ratio: power above 4 kHz over total power
        pow_total = float(np.sum(mag * mag) + 1e-12)
        pow_hf = float(np.sum(mag[hf_mask] * mag[hf_mask]))
        hf_ratio[i] = pow_hf / pow_total

        # Crest factor — broadband and speech-band
        rms = float(np.sqrt(np.mean(seg ** 2) + 1e-20))
        peak = float(np.max(np.abs(seg)) + 1e-12)
        crest_bb[i] = 20.0 * np.log10(peak / rms)
        rms_bb[i] = rms

        rms_sb = float(np.sqrt(np.mean(seg_sb ** 2) + 1e-20))
        peak_sb = float(np.max(np.abs(seg_sb)) + 1e-12)
        crest_sb[i] = 20.0 * np.log10(peak_sb / rms_sb)

    return dict(
        n_hops=n_hops,
        hop_s=HOP_MS / 1000.0,
        centroid=centroid,
        bandwidth=bandwidth,
        centroid_kw=centroid_kw,
        hf_ratio=hf_ratio,
        crest_bb=crest_bb,
        crest_sb=crest_sb,
        rms_bb=rms_bb,
    )


def smooth(values, hop_s, tc_s=SMOOTH_TC_S):
    # alpha for EMA at hop rate corresponding to TC tc_s
    alpha = float(np.exp(-hop_s / tc_s))
    return ema(values, alpha)


def write_csv(path, t, raw, smoothed, lufs_st, baseline_lufs, delta_lufs):
    n = min(len(t), len(lufs_st), len(baseline_lufs), len(delta_lufs))
    with open(path, "w") as f:
        f.write("time_s,centroid_hz,centroid_hz_s,bandwidth_hz,bandwidth_hz_s,"
                "centroid_kw_hz,centroid_kw_hz_s,hf_ratio,hf_ratio_s,"
                "crest_bb_db,crest_bb_db_s,crest_sb_db,crest_sb_db_s,rms_bb,"
                "lufs_st_3s,baseline_lufs_45s,delta_lufs\n")
        for i in range(n):
            f.write(
                f"{t[i]:.3f},"
                f"{raw['centroid'][i]:.2f},{smoothed['centroid'][i]:.2f},"
                f"{raw['bandwidth'][i]:.2f},{smoothed['bandwidth'][i]:.2f},"
                f"{raw['centroid_kw'][i]:.2f},{smoothed['centroid_kw'][i]:.2f},"
                f"{raw['hf_ratio'][i]:.5f},{smoothed['hf_ratio'][i]:.5f},"
                f"{raw['crest_bb'][i]:.3f},{smoothed['crest_bb'][i]:.3f},"
                f"{raw['crest_sb'][i]:.3f},{smoothed['crest_sb'][i]:.3f},"
                f"{raw['rms_bb'][i]:.6f},{lufs_st[i]:.3f},"
                f"{baseline_lufs[i]:.3f},{delta_lufs[i]:.3f}\n"
            )


def plot_features(path, t, smoothed, lufs_st, title, windows=None):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    n = min(len(t), len(lufs_st))
    t = t[:n]

    fig, axes = plt.subplots(5, 1, figsize=(14, 12), sharex=True)
    axes[0].plot(t / 60.0, smoothed["centroid"][:n], lw=0.6, color="tab:blue")
    axes[0].set_ylabel("Centroid (Hz)")
    axes[0].set_yscale("log")
    axes[0].grid(True, alpha=0.3)

    axes[1].plot(t / 60.0, smoothed["bandwidth"][:n], lw=0.6, color="tab:orange")
    axes[1].set_ylabel("Bandwidth (Hz)")
    axes[1].grid(True, alpha=0.3)

    axes[2].plot(t / 60.0, smoothed["crest_bb"][:n], lw=0.6, color="tab:green",
                 label="broadband")
    axes[2].plot(t / 60.0, smoothed["crest_sb"][:n], lw=0.6, color="tab:red",
                 alpha=0.6, label="speech-band")
    axes[2].set_ylabel("Crest (dB)")
    axes[2].legend(loc="upper right", fontsize=8)
    axes[2].grid(True, alpha=0.3)

    axes[3].plot(t / 60.0, lufs_st[:n], lw=0.6, color="tab:purple")
    axes[3].set_ylabel("LUFS-ST 3s")
    axes[3].set_ylim(-60, -10)
    axes[3].grid(True, alpha=0.3)

    # RMS in dBFS for reference
    rms_db = 20.0 * np.log10(np.maximum(smoothed["rms_bb"][:n], 1e-9))
    axes[4].plot(t / 60.0, rms_db, lw=0.6, color="tab:brown")
    axes[4].set_ylabel("RMS (dBFS)")
    axes[4].set_xlabel("Time (min)")
    axes[4].grid(True, alpha=0.3)

    if windows:
        for ax in axes:
            for (t0, t1, label, color) in windows:
                ax.axvspan(t0 / 60.0, t1 / 60.0, alpha=0.12, color=color)
        # Add legend for windows on top axis
        for (_, _, label, color) in windows:
            axes[0].axvspan(np.nan, np.nan, alpha=0.12, color=color, label=label)
        axes[0].legend(loc="upper right", fontsize=8)

    fig.suptitle(title)
    fig.tight_layout()
    fig.savefig(path, dpi=120)
    plt.close(fig)


KNOWN_WINDOWS = [
    (5 * 60 + 4, 7 * 60 + 20, "Window A: prayer w/ pads", "tab:cyan"),
    (28 * 60 + 16 - 30, 28 * 60 + 16 + 60, "Window B: projected speech", "tab:red"),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("wav", help="input wav")
    ap.add_argument("--out", default=None, help="output dir (default: ./out)")
    ap.add_argument("--dialog-tilt", action="store_true",
                    help="apply Sculptor-equivalent dialog tilt before extracting "
                         "(LSh +0.7@200, peak -2@1k Q=0.7, HSh +0.7@5k)")
    args = ap.parse_args()

    wav_path = Path(args.wav)
    if not wav_path.exists():
        print(f"missing: {wav_path}", file=sys.stderr)
        sys.exit(1)

    out_dir = Path(args.out or (Path(__file__).parent / "out"))
    out_dir.mkdir(parents=True, exist_ok=True)

    name = wav_path.stem.replace(" ", "_")
    if args.dialog_tilt:
        name += "__eqd"
    print(f"reading {wav_path.name} ...")
    x, sr = sf.read(str(wav_path), dtype="float64", always_2d=True)
    print(f"  sr={sr}, shape={x.shape}, duration={x.shape[0] / sr:.1f}s")

    if args.dialog_tilt:
        print("applying dialog tilt EQ ...")
        sos = dialog_tilt_sos(sr)
        x = np.column_stack([signal.sosfilt(sos, x[:, c]) for c in range(x.shape[1])])

    # Mono mix for spectral analysis
    x_mono = np.mean(x, axis=1)

    # Speech-band signal for sb crest
    print("filtering speech band ...")
    x_speech = speech_band_filter(x_mono, sr)

    print("computing per-window features ...")
    raw = per_window_features(x_mono, x_speech, sr)
    n = raw["n_hops"]
    t = np.arange(n) * raw["hop_s"]

    print("smoothing ...")
    smoothed = {
        k: smooth(raw[k], raw["hop_s"]) if k not in ("n_hops", "hop_s") else raw[k]
        for k in raw
    }

    print("computing short-term LUFS ...")
    lufs_st = short_term_lufs(x, sr)

    # Baseline loudness — 45 s gated EMA on LUFS-ST. Tracks recent program
    # activity, holds through silence/breath gaps so brief pauses don't drag
    # the baseline down. Delta (baseline − current) is the v0.5 sparseness
    # signal: high during a quiet prayer following a loud chorus, near zero
    # during sustained sermon at a steady level.
    print("computing baseline LUFS + delta ...")
    baseline_alpha = float(np.exp(-(HOP_MS / 1000.0) / 45.0))
    baseline_lufs = gated_ema(lufs_st, baseline_alpha, gate_threshold=-50.0)
    delta_lufs = baseline_lufs - lufs_st

    csv_path = out_dir / f"{name}.csv"
    png_path = out_dir / f"{name}.png"

    print(f"writing {csv_path} ...")
    write_csv(csv_path, t, raw, smoothed, lufs_st, baseline_lufs, delta_lufs)

    print(f"plotting {png_path} ...")
    plot_features(png_path, t, smoothed, lufs_st, name, windows=KNOWN_WINDOWS)

    print("done.")


if __name__ == "__main__":
    main()
