#!/usr/bin/env python3
"""
Dialog-bias hardening bake-off.

Measures the current AgcLoop detector against three proposed policies,
on Linux-safe class fixtures (and optional Mosaic windows):

  1. latch        — no partial bias; music-section hold
  2. meter        — beat-scale envelope-lock veto
  3. f0           — parked-pitch veto
  + combinations

No C++. Prints a feature-separation table (do meter / F0 even discriminate?)
and a policy table (does the variant keep speech and reject the rest?).

Usage:
  python3 analysis/dialog_bias_bakeoff.py
  python3 analysis/dialog_bias_bakeoff.py --mosaic /path/to/Mosaic_Pre\\ Leveler.wav
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

import numpy as np
import soundfile as sf

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))

from dialog_bias_bakeoff_assets import generate_all  # noqa: E402
from dialog_detector import (  # noqa: E402
    VARIANTS,
    extract_features,
    run_variant,
    window_metrics,
)

# (label, class, want, path_or_key, t0, t1)
# path_or_key is a generated stem, or "mosaic" when --mosaic is set.
SYNTH_WINDOWS = [
    ("spoken",           "speech",      "keep",   "spoken",           8.0, 22.0),
    ("whisper",          "speech",      "keep",   "whisper",          8.0, 22.0),
    ("remote",           "speech",      "keep",   "remote",           8.0, 22.0),
    ("wide_spoken",      "speech",      "keep",   "wide_spoken",      8.0, 22.0),
    ("spoken_over_pad",  "speech",      "keep",   "spoken_over_pad",  8.0, 22.0),
    ("sung",             "sung",        "reject", "sung",             8.0, 22.0),
    ("sung_over_pad",    "sung",        "reject", "sung_over_pad",    8.0, 22.0),
    ("harmonica",        "impersonator","reject", "harmonica",        8.0, 22.0),
    ("dense_chorus",     "music",       "reject", "dense_chorus",     8.0, 22.0),
    ("guitar",           "instrument",  "reject", "guitar",           8.0, 22.0),
    ("piano",            "instrument",  "reject", "piano",            8.0, 22.0),
    ("percussion",       "instrument",  "reject", "percussion",       8.0, 22.0),
    ("flute",            "instrument",  "reject", "flute",            8.0, 26.0),
    ("bowed_string",     "instrument",  "reject", "bowed_string",     8.0, 22.0),
    ("wah_guitar",       "falsifier",   "reject", "wah_guitar",       8.0, 22.0),
    ("portamento",       "falsifier",   "reject", "portamento",       8.0, 22.0),
    ("poky_synth",       "instrument",  "reject", "poky_synth",       6.0, 18.0),
    ("cont_speech",      "speech",      "keep",   "continuity",       4.0, 16.0),
    ("cont_guitar",      "instrument",  "reject", "continuity",      22.0, 38.0),
]

MOSAIC_WINDOWS = [
    ("handheld_anno",    "speech",      "keep",   166.0, 186.0),
    ("intimate_prayer",  "speech",      "keep",   315.0, 335.0),
    ("two_pastor",       "speech",      "keep",   1710.0, 1730.0),
    ("sermon",           "speech",      "keep",   1791.0, 1811.0),
    ("big_chorus_11:04", "music",       "reject", 659.0, 669.0),
    ("down_chorus",      "music",       "reject", 1137.0, 1147.0),
    ("prechorus",        "sung",        "reject", 1382.0, 1402.0),
    ("tender_acoustic",  "sung",        "reject", 1511.0, 1521.0),
]


def verdict(want, m):
    if m is None:
        return "n/a"
    if want == "keep":
        return "PASS" if (m["section_frac"] >= 0.40 and m["bias_mean"] >= 3.0) else "FAIL"
    return "PASS" if (m["section_frac"] < 0.25 and m["bias_mean"] < 2.0) else "FAIL"


def load_clip(path, t0, t1, preroll=8.0):
    info = sf.info(str(path))
    sr = info.samplerate
    start = max(0.0, t0 - preroll)
    end = min(info.frames / sr, t1 + 1.0)
    f0 = int(start * sr)
    n = min(int((end - start) * sr), info.frames - f0)
    x, _ = sf.read(str(path), start=f0, frames=n, dtype="float32", always_2d=True)
    return x.astype(np.float64), sr, start


def fmt_row(cols, widths):
    return "  ".join(str(c).ljust(w) if not isinstance(c, float)
                     else f"{c:{w}.3f}" if w >= 6 else f"{c:.2f}"
                     for c, w in zip(cols, widths))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--outdir", type=Path,
                    default=ROOT / "dialog_bias_bakeoff" / "out")
    ap.add_argument("--mosaic", type=Path, default=None)
    ap.add_argument("--skip-generate", action="store_true")
    args = ap.parse_args()
    args.outdir.mkdir(parents=True, exist_ok=True)

    if not args.skip_generate:
        print("generating fixtures...", flush=True)
        generate_all(args.outdir)

    windows = []
    for label, cls, want, stem, t0, t1 in SYNTH_WINDOWS:
        windows.append((label, cls, want, args.outdir / f"{stem}.wav", t0, t1, 8.0))

    mosaic_note = "not provided"
    if args.mosaic and args.mosaic.exists():
        mosaic_note = str(args.mosaic)
        for label, cls, want, t0, t1 in MOSAIC_WINDOWS:
            windows.append((label, cls, want, args.mosaic, t0, t1, 45.0))
    elif args.mosaic:
        print(f"warning: mosaic path missing: {args.mosaic}", flush=True)

    # Cache features per file+preroll range
    cache = {}
    rows = []
    feature_rows = []
    print(f"\nrunning {len(VARIANTS)} variants × {len(windows)} windows...",
          flush=True)

    for label, cls, want, path, t0, t1, preroll in windows:
        if not path.exists():
            print(f"  skip missing {path.name}", flush=True)
            continue
        key = (str(path), round(t0, 2), round(t1, 2), round(preroll, 2))
        if key not in cache:
            print(f"  extract {label}...", flush=True)
            x, sr, t_off = load_clip(path, t0, t1, preroll)
            feat = extract_features(x, sr)
            feat["t"] = feat["t"] + t_off
            cache[key] = feat
        feat = cache[key]
        # Feature table uses the current (no-veto) extractors
        feature_rows.append({
            "label": label,
            "class": cls,
            "want": want,
            "meter": float(np.median(feat["meter"][(feat["t"] >= t0) & (feat["t"] <= t1)])),
            "f0": float(np.median(feat["f0_stable"][(feat["t"] >= t0) & (feat["t"] <= t1)])),
            "mod": float(np.median(feat["mod_avg"][(feat["t"] >= t0) & (feat["t"] <= t1)])),
            "flat": float(np.median(feat["flatness"][(feat["t"] >= t0) & (feat["t"] <= t1)])),
        })
        for variant in VARIANTS:
            run = run_variant(feat, variant)
            m = window_metrics(feat, run, t0, t1)
            if m is None:
                continue
            rows.append({
                "label": label,
                "class": cls,
                "want": want,
                "variant": variant.name,
                **m,
                "verdict": verdict(want, m),
            })

    lines = []
    def emit(s=""):
        print(s)
        lines.append(s)

    emit(f"Dialog-bias bake-off")
    emit(f"Mosaic: {mosaic_note}")
    emit()
    emit("=== feature separation (median over report window; independent of policy) ===")
    emit(f"{'label':18s} {'class':12s} {'want':6s} {'meter':>7s} {'f0Stab':>7s} "
         f"{'modAvg':>7s} {'flat':>7s}")
    emit("-" * 72)
    by_class = {}
    for r in feature_rows:
        emit(f"{r['label']:18s} {r['class']:12s} {r['want']:6s} "
             f"{r['meter']:7.3f} {r['f0']:7.3f} {r['mod']:7.3f} {r['flat']:7.3f}")
        by_class.setdefault(r["class"], []).append(r)
    emit()
    emit("class medians:")
    for cls, items in by_class.items():
        emit(f"  {cls:12s}  meter={np.median([i['meter'] for i in items]):.3f}  "
             f"f0={np.median([i['f0'] for i in items]):.3f}  "
             f"mod={np.median([i['mod'] for i in items]):.3f}  "
             f"flat={np.median([i['flat'] for i in items]):.3f}")

    def class_gap(a, b, key):
        av = [i[key] for i in by_class.get(a, [])]
        bv = [i[key] for i in by_class.get(b, [])]
        if not av or not bv:
            return None
        return float(np.median(bv) - np.median(av))

    emit()
    emit("gaps (reject-class minus speech; want large + for meter/f0 on instruments,")
    emit("      large + for meter on sung; overlap means that cue cannot veto):")
    for cls in ("sung", "impersonator", "music", "instrument", "falsifier"):
        gm = class_gap("speech", cls, "meter")
        gf = class_gap("speech", cls, "f0")
        if gm is None:
            continue
        emit(f"  speech→{cls:12s}  Δmeter={gm:+.3f}  Δf0={gf:+.3f}")

    emit()
    emit("=== policy table ===")
    emit(f"{'variant':16s} {'label':18s} {'want':6s} {'sect%':>6s} {'nEng':>4s} "
         f"{'amb%':>6s} {'biasμ':>6s} {'biasσ':>6s} {'verdict':>6s}")
    emit("-" * 88)
    for r in rows:
        emit(f"{r['variant']:16s} {r['label']:18s} {r['want']:6s} "
             f"{100*r['section_frac']:6.1f} {r['n_engages']:4d} "
             f"{100*r['ambiguous_frac']:6.1f} {r['bias_mean']:6.2f} "
             f"{r['bias_std']:6.2f} {r['verdict']:>6s}")

    emit()
    emit("=== pass counts by variant ===")
    emit(f"{'variant':16s} {'keep':>10s} {'reject':>10s} {'teeter↓':>10s} {'speech hurt':>12s}")
    current = [r for r in rows if r["variant"] == "current"]
    current_teeter = {r["label"]: r["n_engages"] + r["ambiguous_frac"] for r in current}
    current_keep = {r["label"]: r["verdict"] for r in current if r["want"] == "keep"}
    for name in [v.name for v in VARIANTS]:
        sub = [r for r in rows if r["variant"] == name]
        keep = [r for r in sub if r["want"] == "keep"]
        rej = [r for r in sub if r["want"] == "reject"]
        n_keep = sum(r["verdict"] == "PASS" for r in keep)
        n_rej = sum(r["verdict"] == "PASS" for r in rej)
        teeter_improved = 0
        teeter_total = 0
        for r in sub:
            if r["want"] != "reject":
                continue
            teeter_total += 1
            prev = current_teeter.get(r["label"], 0)
            now = r["n_engages"] + r["ambiguous_frac"]
            if now < prev - 1e-6:
                teeter_improved += 1
        hurt = 0
        for r in keep:
            if current_keep.get(r["label"]) == "PASS" and r["verdict"] == "FAIL":
                hurt += 1
        emit(f"{name:16s} {n_keep:4d}/{len(keep):<4d} {n_rej:4d}/{len(rej):<4d} "
             f"{teeter_improved:4d}/{teeter_total:<4d} {hurt:12d}")

    emit()
    emit("PASS keep  = section≥40% and mean bias≥3 LU")
    emit("PASS reject= section<25% and mean bias<2 LU")
    emit("teeter↓    = fewer engages + less time in the 0.25–0.55 score band vs current")
    emit("speech hurt= a keep-window the current detector passed that this variant fails")

    scorecard = args.outdir / "scorecard.txt"
    scorecard.write_text("\n".join(lines) + "\n")
    print(f"\nwrote {scorecard}", flush=True)


if __name__ == "__main__":
    main()
