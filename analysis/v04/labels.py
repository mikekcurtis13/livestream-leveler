#!/usr/bin/env python3
"""
Compute feature stats for labeled segments and tabulate side-by-side.

Labels: hand-confirmed by Michael on the Mosaic PRE capture, 2026-05-02.
"""

import argparse
import csv
from pathlib import Path

import numpy as np


# (label, t_seconds, half_window_s, class_name)
LABELS = [
    ("Window A: pastor over pads (5:04-7:20)", 5 * 60 + 30, 60, "intimate"),
    ("Worship pastor / pads (5:20)",           5 * 60 + 20, 5,  "intimate"),
    ("Handheld announcements (2:56)",          2 * 60 + 56, 5,  "handheld_anno"),
    ("Big chorus (11:04)",                    11 * 60 +  4, 5,  "chorus"),
    ("Big chorus (17:06)",                    17 * 60 +  6, 5,  "chorus"),
    ("Down chorus, keys+vocals (19:02)",      19 * 60 +  2, 5,  "down_chorus"),
    ("Tender acoustic+vocals+strings (25:16)",25 * 60 + 16, 5,  "tender_acoustic"),
    ("Projected sermon (30:01)",              30 * 60 +  1, 5,  "projected"),
    ("Window B raw window (28:00-28:50)",     28 * 60 + 25,25,  "projected"),
]


FEATURES = [
    ("centroid_hz_s",    "Cen(Hz)",    "{:>7.0f}"),
    ("centroid_kw_hz_s", "CenKW(Hz)",  "{:>9.0f}"),
    ("bandwidth_hz_s",   "BW(Hz)",     "{:>7.0f}"),
    ("hf_ratio_s",       "HF>4k",      "{:>6.3f}"),
    ("crest_bb_db_s",    "Crst.BB",    "{:>7.2f}"),
    ("crest_sb_db_s",    "Crst.SB",    "{:>7.2f}"),
    ("lufs_st_3s",       "LUFS",       "{:>7.1f}"),
]


def load_csv(path):
    rows = list(csv.DictReader(open(path)))
    cols = {}
    for k in rows[0].keys():
        cols[k] = np.array([float(r[k]) for r in rows])
    return cols


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("csv", help="features csv")
    args = ap.parse_args()

    cols = load_csv(args.csv)
    t = cols["time_s"]

    # Header
    hdr = f"{'label':45s} {'class':18s}"
    for _, h, _ in FEATURES:
        hdr += f"  {h:>7s}"
    print(hdr)
    print("-" * len(hdr))

    rows_for_class = {}

    for label, t_center, half, cls in LABELS:
        mask = (t >= t_center - half) & (t <= t_center + half)
        if not mask.any():
            print(f"{label:45s} {cls:18s}  EMPTY")
            continue
        line = f"{label:45s} {cls:18s}"
        for key, _, fmt in FEATURES:
            v = float(np.median(cols[key][mask]))
            line += "  " + fmt.format(v)
            rows_for_class.setdefault(cls, []).append((key, v))
        print(line)

    print()
    # Compact class summary: median across observations of that class
    print("Class medians (across labeled moments):")
    print(f"{'class':18s}", end="")
    for _, h, _ in FEATURES:
        print(f"  {h:>7s}", end="")
    print()
    for cls, items in rows_for_class.items():
        line = f"{cls:18s}"
        for key, _, fmt in FEATURES:
            vals = [v for k, v in items if k == key]
            if vals:
                line += "  " + fmt.format(float(np.median(vals)))
            else:
                line += "       -"
        print(line)


if __name__ == "__main__":
    main()
