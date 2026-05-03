#!/usr/bin/env python3
"""
Find candidate moments in the capture matching presence-class signatures.

Outputs a list of timestamps for the user to spot-check by listening:
- Intimate: low centroid, low speech-band crest, audible level
- Animated speech: mid-high centroid, high speech-band crest
- Full chorus: high bandwidth, high broadband crest, hot LUFS
- Mastered/canned: low broadband crest, broad bandwidth, audible level
- Solo acoustic: high broadband crest, narrower bandwidth, mid centroid

For each class we look for sustained regions (≥3 s) where smoothed features
sit in the target range, then report the strongest 5 candidates.
"""

import argparse
import csv
import sys
from pathlib import Path

import numpy as np


def load_csv(path):
    rows = list(csv.DictReader(open(path)))
    cols = {}
    for k in rows[0].keys():
        cols[k] = np.array([float(r[k]) for r in rows])
    return cols


def fmt_time(s):
    m = int(s // 60)
    sec = s - 60 * m
    return f"{m:02d}:{sec:05.2f}"


def find_sustained(mask, min_run_hops):
    """Return (start_idx, end_idx) intervals where mask is True for >= min_run_hops."""
    runs = []
    i = 0
    n = len(mask)
    while i < n:
        if mask[i]:
            j = i
            while j < n and mask[j]:
                j += 1
            if (j - i) >= min_run_hops:
                runs.append((i, j))
            i = j
        else:
            i += 1
    return runs


def report_class(label, runs, t, score, top=5):
    print(f"\n=== {label} ({len(runs)} sustained regions) ===")
    if not runs:
        print("  (none)")
        return
    # Score each region by mean score within
    region_scores = []
    for s, e in runs:
        mean_s = float(np.mean(score[s:e]))
        region_scores.append((mean_s, s, e))
    region_scores.sort(key=lambda r: r[0], reverse=True)
    for k, (sc, s, e) in enumerate(region_scores[:top]):
        t0, t1 = t[s], t[e - 1]
        print(f"  [{k+1}] {fmt_time(t0)}–{fmt_time(t1)}  "
              f"({t1 - t0:.1f}s)  score={sc:.2f}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("csv", help="features csv")
    ap.add_argument("--min-run-s", type=float, default=3.0)
    args = ap.parse_args()

    cols = load_csv(args.csv)
    t = cols["time_s"]
    hop = float(np.median(np.diff(t)))
    min_run_hops = max(1, int(round(args.min_run_s / hop)))

    centroid = cols["centroid_hz_s"]
    bandwidth = cols["bandwidth_hz_s"]
    crest_bb = cols["crest_bb_db_s"]
    crest_sb = cols["crest_sb_db_s"]
    lufs = cols["lufs_st_3s"]

    # Percentile thresholds derived from the active-hop distribution.
    active = lufs > -50.0
    def pct(arr, p): return float(np.percentile(arr[active], p))

    cen_p25, cen_p50, cen_p75, cen_p90 = pct(centroid, 25), pct(centroid, 50), pct(centroid, 75), pct(centroid, 90)
    bw_p50, bw_p75, bw_p90 = pct(bandwidth, 50), pct(bandwidth, 75), pct(bandwidth, 90)
    cbb_p10, cbb_p50, cbb_p75, cbb_p90 = pct(crest_bb, 10), pct(crest_bb, 50), pct(crest_bb, 75), pct(crest_bb, 90)
    csb_p25, csb_p75, csb_p90 = pct(crest_sb, 25), pct(crest_sb, 75), pct(crest_sb, 90)
    lufs_p25, lufs_p75 = pct(lufs, 25), pct(lufs, 75)

    print(f"Percentile thresholds (active hops):")
    print(f"  centroid p25/p50/p75/p90 = {cen_p25:.0f}/{cen_p50:.0f}/{cen_p75:.0f}/{cen_p90:.0f} Hz")
    print(f"  bandwidth p50/p75/p90    = {bw_p50:.0f}/{bw_p75:.0f}/{bw_p90:.0f} Hz")
    print(f"  crest_bb p10/p50/p75/p90 = {cbb_p10:.2f}/{cbb_p50:.2f}/{cbb_p75:.2f}/{cbb_p90:.2f} dB")
    print(f"  crest_sb p25/p75/p90     = {csb_p25:.2f}/{csb_p75:.2f}/{csb_p90:.2f} dB")
    print(f"  lufs_st p25/p75          = {lufs_p25:.1f}/{lufs_p75:.1f} LUFS")

    # === Intimate dialog ===
    # Low centroid AND low speech-band crest (less articulation reach), audible
    intimate_mask = (
        (centroid < cen_p25) & (crest_sb < csb_p25) & (lufs > -50.0) & (lufs < lufs_p25 + 5.0)
    )
    intimate_score = (cen_p50 - centroid) / 500.0 + (csb_p25 - crest_sb)

    # === Animated / projected speech ===
    # High centroid AND high speech-band crest, mid-to-hot LUFS
    animated_mask = (
        (centroid > cen_p75) & (crest_sb > csb_p75) & (lufs > lufs_p25)
    )
    animated_score = (centroid - cen_p50) / 500.0 + (crest_sb - csb_p75)

    # === Full chorus ===
    # Broad bandwidth, hot LUFS, broadband crest healthy
    chorus_mask = (
        (bandwidth > bw_p75) & (lufs > lufs_p75) & (crest_bb > cbb_p50)
    )
    chorus_score = (bandwidth - bw_p50) / 500.0 + (lufs - lufs_p25) / 3.0

    # === Mastered / canned music ===
    # Low broadband crest (limited), broad bandwidth, audible
    canned_mask = (
        (crest_bb < cbb_p10) & (bandwidth > bw_p50) & (lufs > -35.0)
    )
    canned_score = (cbb_p10 - crest_bb) + (bandwidth - bw_p50) / 500.0

    # === Solo acoustic + vocal (the v0.3.x confusable) ===
    # High broadband crest (strumming/picking transients), moderate bandwidth
    solo_mask = (
        (crest_bb > cbb_p90) & (bandwidth < bw_p75) & (centroid > cen_p25)
        & (centroid < cen_p75) & (lufs > lufs_p25)
    )
    solo_score = crest_bb - cbb_p75

    # === Sparse prayer (cadence gaps) ===
    # Like intimate but allow brief drops, look for periods where median lufs
    # is low and there's bimodality. Skip — needs different approach.

    classes = [
        ("Intimate dialog (low centroid, low SB-crest)", intimate_mask, intimate_score),
        ("Animated/projected speech (high centroid, high SB-crest)", animated_mask, animated_score),
        ("Full chorus (broad bandwidth, hot LUFS)", chorus_mask, chorus_score),
        ("Mastered/canned music (low BB-crest, broad bandwidth)", canned_mask, canned_score),
        ("Solo acoustic+vocal (high BB-crest, narrower bandwidth)", solo_mask, solo_score),
    ]

    for label, mask, score in classes:
        runs = find_sustained(mask, min_run_hops)
        report_class(label, runs, t, score)


if __name__ == "__main__":
    main()
