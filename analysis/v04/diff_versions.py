#!/usr/bin/env python3
"""
Compare LUFS-ST at labeled segments across multiple capture versions.

Usage: diff_versions.py <csv1> <csv2> [<csv3> ...]
"""

import argparse
import csv
import sys
from pathlib import Path

import numpy as np


LABELS = [
    ("Window A pastor/pads (5:04-7:20)", 5 * 60 + 30, 60, "intimate"),
    ("Worship pastor (5:20)",            5 * 60 + 20, 5,  "intimate"),
    ("Handheld announcements (2:56)",    2 * 60 + 56, 5,  "handheld"),
    ("Big chorus (11:04)",              11 * 60 +  4, 5,  "chorus"),
    ("Big chorus (17:06)",              17 * 60 +  6, 5,  "chorus"),
    ("Down chorus (19:02)",             19 * 60 +  2, 5,  "down_chorus"),
    ("Tender acoustic (25:16)",         25 * 60 + 16, 5,  "tender"),
    ("Projected sermon (30:01)",        30 * 60 +  1, 5,  "projected"),
    ("Window B (28:00-28:50)",          28 * 60 + 25, 25, "projected"),
]


def load_csv(path):
    rows = list(csv.DictReader(open(path)))
    cols = {}
    for k in rows[0].keys():
        cols[k] = np.array([float(r[k]) for r in rows])
    return cols


def median_lufs(cols, t_center, half):
    t = cols["time_s"]
    mask = (t >= t_center - half) & (t <= t_center + half)
    if not mask.any():
        return float("nan")
    return float(np.median(cols["lufs_st_3s"][mask]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("csvs", nargs="+")
    args = ap.parse_args()

    csvs = [(Path(p).stem, load_csv(p)) for p in args.csvs]

    # Header
    name_col = 38
    hdr = f"{'segment':{name_col}s} {'class':12s}"
    for name, _ in csvs:
        hdr += f"  {name[-20:]:>20s}"
    if len(csvs) >= 2:
        ref_name = csvs[0][0][-20:]
        for name, _ in csvs[1:]:
            hdr += f"  {'Δ vs '+ref_name[-12:]:>20s}"
    print(hdr)
    print("-" * len(hdr))

    for label, t_center, half, cls in LABELS:
        line = f"{label:{name_col}s} {cls:12s}"
        vals = []
        for _, cols in csvs:
            v = median_lufs(cols, t_center, half)
            vals.append(v)
            line += f"  {v:>20.2f}"
        if len(csvs) >= 2:
            for v in vals[1:]:
                d = v - vals[0]
                line += f"  {d:>+20.2f}"
        print(line)


if __name__ == "__main__":
    main()
