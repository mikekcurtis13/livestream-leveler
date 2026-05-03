#!/usr/bin/env python3
"""
Sanity-check the proposed v0.4 presence-index design.

Checks:
  1. False-positive scan — find sustained regions where HF ratio > 0.10
     that are NOT dialog. If any, the proposed design fails.
  2. Stability — what's the time-series wobble in HF ratio for sustained
     dialog regions vs sustained music regions?
  3. Coverage — what fraction of "voice-likely" hops fall into each
     presence band (intimate, mid, projected)?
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


def fmt_t(s):
    m = int(s // 60); return f"{m:02d}:{s - 60*m:05.2f}"


def find_runs(mask, min_run):
    runs = []
    i, n = 0, len(mask)
    while i < n:
        if mask[i]:
            j = i
            while j < n and mask[j]: j += 1
            if (j - i) >= min_run: runs.append((i, j))
            i = j
        else:
            i += 1
    return runs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("csv")
    args = ap.parse_args()

    cols = load_csv(args.csv)
    t = cols["time_s"]
    hop = float(np.median(np.diff(t)))
    hf = cols["hf_ratio_s"]
    cen_kw = cols["centroid_kw_hz_s"]
    crest_sb = cols["crest_sb_db_s"]
    lufs = cols["lufs_st_3s"]

    print(f"== Coverage / distribution ==")
    active = lufs > -50.0
    n_active = int(active.sum())
    bands = [
        ("HF < 0.015 (no-floor guard)",      hf < 0.015),
        ("HF 0.015–0.03 (deep floor)",       (hf >= 0.015) & (hf < 0.03)),
        ("HF 0.03–0.06 (intimate)",          (hf >= 0.03) & (hf < 0.06)),
        ("HF 0.06–0.10 (standard)",          (hf >= 0.06) & (hf < 0.10)),
        ("HF >= 0.10 (projected)",           hf >= 0.10),
    ]
    for label, m in bands:
        m = m & active
        pct = 100.0 * m.sum() / n_active
        print(f"  {label:36s}  n={int(m.sum()):>5}  {pct:5.1f}%")

    print(f"\n== Top sustained HF >= 0.10 regions (≥ 3 s) — should ALL be dialog ==")
    runs = find_runs((hf >= 0.10) & active, int(round(3.0 / hop)))
    # Score by mean HF
    scored = sorted(((float(np.mean(hf[s:e])), s, e) for s, e in runs), reverse=True)
    for k, (m_hf, s, e) in enumerate(scored[:15]):
        print(f"  [{k+1:2d}] {fmt_t(t[s])}–{fmt_t(t[e-1])}  ({t[e-1]-t[s]:5.1f}s)  "
              f"meanHF={m_hf:.3f}  meanCenKW={float(np.mean(cen_kw[s:e])):.0f}  "
              f"meanCrestSB={float(np.mean(crest_sb[s:e])):.2f}  "
              f"meanLUFS={float(np.mean(lufs[s:e])):.1f}")

    print(f"\n== Lowest HF in 'audible' (LUFS > -25) regions, ≥ 5s ==")
    # If something is loud and has very low HF, it's music (cymbalsless)
    runs = find_runs((hf < 0.005) & (lufs > -25.0), int(round(5.0 / hop)))
    scored = sorted(((float(np.mean(lufs[s:e])), s, e) for s, e in runs), reverse=True)
    for k, (m_l, s, e) in enumerate(scored[:10]):
        print(f"  [{k+1:2d}] {fmt_t(t[s])}–{fmt_t(t[e-1])}  ({t[e-1]-t[s]:5.1f}s)  "
              f"meanHF={float(np.mean(hf[s:e])):.4f}  meanLUFS={m_l:.1f}")


if __name__ == "__main__":
    main()
