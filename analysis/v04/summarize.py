#!/usr/bin/env python3
"""
Summarize spectral-feature CSVs from extract_features.py.

Prints:
- Global percentile distribution of each smoothed feature.
- Per-window stats for known segments (windows A, B).
- Quick separability hints between window A and window B.
"""

import argparse
import csv
import sys
from pathlib import Path

import numpy as np


def load_csv(path):
    rows = list(csv.DictReader(open(path)))
    n = len(rows)
    cols = {}
    for k in rows[0].keys():
        cols[k] = np.array([float(r[k]) for r in rows])
    return cols


def slice_window(cols, t0, t1):
    t = cols["time_s"]
    mask = (t >= t0) & (t <= t1)
    return {k: v[mask] for k, v in cols.items()}


def stats(values):
    return {
        "n": len(values),
        "p10": float(np.percentile(values, 10)),
        "p25": float(np.percentile(values, 25)),
        "p50": float(np.percentile(values, 50)),
        "p75": float(np.percentile(values, 75)),
        "p90": float(np.percentile(values, 90)),
        "mean": float(np.mean(values)),
    }


def fmt_stats(label, s):
    return (f"  {label:24s}  n={s['n']:5d}  "
            f"p10={s['p10']:>10.2f}  p25={s['p25']:>10.2f}  "
            f"p50={s['p50']:>10.2f}  p75={s['p75']:>10.2f}  "
            f"p90={s['p90']:>10.2f}")


FEATURES = [
    ("centroid_hz_s", "Centroid (Hz)"),
    ("bandwidth_hz_s", "Bandwidth (Hz)"),
    ("crest_bb_db_s", "Crest BB (dB)"),
    ("crest_sb_db_s", "Crest SB (dB)"),
    ("lufs_st_3s", "LUFS-ST 3s"),
]


WINDOWS = [
    ("Window A: prayer/pads", 5 * 60 + 4, 7 * 60 + 20),
    ("Window B: projected sermon", 28 * 60 + 0, 28 * 60 + 50),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("csv", help="features csv")
    args = ap.parse_args()

    cols = load_csv(args.csv)
    duration = cols["time_s"][-1]
    print(f"loaded {len(cols['time_s'])} hops, duration {duration:.1f}s ({duration/60:.1f}min)\n")

    # Filter out silence/very low RMS for global stats — those will pollute
    # the centroid distribution especially. Threshold at LUFS-ST > -50 LUFS.
    active_mask = cols["lufs_st_3s"] > -50.0
    active_cols = {k: v[active_mask] for k, v in cols.items()}
    print(f"Global stats (active hops only, LUFS-ST > -50 LUFS, "
          f"n={int(active_mask.sum())}):")
    for key, label in FEATURES:
        print(fmt_stats(label, stats(active_cols[key])))
    print()

    for win_label, t0, t1 in WINDOWS:
        seg = slice_window(cols, t0, t1)
        if len(seg["time_s"]) == 0:
            print(f"\n[{win_label} {t0}-{t1}s]  EMPTY")
            continue
        print(f"\n[{win_label}]  t={t0}-{t1}s  ({len(seg['time_s'])} hops)")
        for key, label in FEATURES:
            print(fmt_stats(label, stats(seg[key])))

    # Separability: how different are windows A and B?
    print("\n=== Window-A vs Window-B separability (smoothed features) ===")
    a = slice_window(cols, *WINDOWS[0][1:])
    b = slice_window(cols, *WINDOWS[1][1:])
    for key, label in FEATURES:
        a_med = float(np.median(a[key]))
        b_med = float(np.median(b[key]))
        a_iqr = float(np.percentile(a[key], 75) - np.percentile(a[key], 25))
        b_iqr = float(np.percentile(b[key], 75) - np.percentile(b[key], 25))
        # Simple separability: difference of medians divided by mean IQR
        delta = b_med - a_med
        scale = max((a_iqr + b_iqr) / 2.0, 1e-6)
        sep = delta / scale
        print(f"  {label:20s}  A.med={a_med:>10.2f}  B.med={b_med:>10.2f}  "
              f"delta={delta:>10.2f}  sep={sep:>+6.2f}")


if __name__ == "__main__":
    main()
