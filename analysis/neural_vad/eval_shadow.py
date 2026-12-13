"""Offline Phase 2b shadow evaluation harness against exact C++ AgcLoop.h.

NEVER trains, validates, tunes thresholds, or fits normalization stats on any
Google Drive capture, ceremony1.webm, or analysis/adversarial/ asset.

Uses stateful per-hop StreamingNeuralVad (BN-folded weights, zeroed per-block
causal ring buffers) and per-hop (21.33 ms) C++ shadow_eval binary traces.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path
from typing import Any

import numpy as np
import soundfile as sf
import torch

from dataset import CKPT_DIR, DATA_ROOT
from features import HOP_SIZE, NormStats, SAMPLE_RATE, StreamingFeatureExtractor
from model import NeuralVadTCN, StreamingNeuralVad, fold_batchnorm

FFMPEG = "/opt/homebrew/bin/ffmpeg"
SHADOW_BIN = Path(
    "/Users/michaelcurtis/.gemini/antigravity/brain/"
    "81ec3e5e-8a73-49f3-997c-464152f7d578/scratch/shadow_harness/shadow_eval"
)
DRIVE_DIR = Path(
    "/Users/michaelcurtis/Library/CloudStorage/"
    "GoogleDrive-michael@producedbymkc.com/My Drive/01 Projects/Livestream Leveler"
)
CEREMONY1 = Path(
    "/Users/michaelcurtis/.gemini/antigravity/brain/"
    "81ec3e5e-8a73-49f3-997c-464152f7d578/scratch/ceremony1.webm"
)
ADV_DIR = Path(__file__).resolve().parent.parent / "adversarial"
EVAL_CACHE = DATA_ROOT / "eval_cache"

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from aug15_bless_windows import AUG15_WINDOWS  # noqa: E402

BLESS_WINDOWS = [(lbl, want, t0, t1) for (lbl, _cls, want, t0, t1, _note) in AUG15_WINDOWS]

MOSAIC_WINDOWS = [
    ("prayer 5:04-7:15", "keep", 304.0, 435.0),
    ("verse 9:01-9:34", "reject", 541.0, 574.0),
    ("chorus 9:34-10:05", "reject", 574.0, 605.0),
    ("down_chorus 13:24-14:24", "reject", 804.0, 864.0),
    ("piano_vocal 14:08-15:28", "reject", 848.0, 928.0),
    ("sung_verse 14:28-15:18", "sung", 868.0, 918.0),
    ("sermon 28:00-35:00", "keep", 1680.0, 2100.0),
]

CEREMONY_WINDOWS = [
    ("walkin_sax 0:00-12:00", "reject", 0.0, 720.0),
    ("speech 12:00-16:00", "keep", 720.0, 960.0),
    ("proc_sax 16:00-20:00", "reject", 960.0, 1200.0),
    ("choir 21:05-22:25", "sung", 1265.0, 1345.0),
    ("speech 28:00-40:00", "keep", 1680.0, 2400.0),
    ("recess_sax 2:24-2:28", "reject", 8640.0, 8880.0),
]

ADVERSARIAL_CASES = [
    ("CASE_01_GUITAR", ADV_DIR / "out/CASE_01_GUITAR_48k.wav", "reject", 5.0, 45.0),
    ("CASE_02_PIANO", ADV_DIR / "out/CASE_02_PIANO_48k.wav", "reject", 5.0, 45.0),
    ("CASE_03_PERCUSSION", ADV_DIR / "out/CASE_03_PERCUSSION_48k.wav", "reject", 5.0, 45.0),
    ("CASE_04_REMOTE_VOICE", ADV_DIR / "out/CASE_04_REMOTE_VOICE_48k.wav", "keep", 2.0, 40.0),
    ("CASE_05_FLUTE_SILENCE", ADV_DIR / "out/CASE_05_FLUTE_SILENCE_48k.wav", "reject", 3.5, 35.0),
    ("CASE_06_WHISPER_PRAYER", ADV_DIR / "out/CASE_06_WHISPER_PRAYER_48k.wav", "keep", 2.0, 33.0),
    ("CASE_07_CONT_SPEECH", ADV_DIR / "out/CASE_07_CONTINUITY_48k.wav", "keep", 1.0, 18.0),
    ("CASE_07_CONT_GUITAR", ADV_DIR / "out/CASE_07_CONTINUITY_48k.wav", "reject", 20.0, 50.0),
    ("PROBE_BOWED_STRING", ADV_DIR / "probe/PROBE_BOWED_STRING_48k.wav", "reject", 5.0, 32.0),
    ("PROBE_PORTAMENTO", ADV_DIR / "probe/PROBE_PORTAMENTO_48k.wav", "reject", 5.0, 32.0),
    ("PROBE_WAH_GUITAR", ADV_DIR / "probe/PROBE_WAH_GUITAR_48k.wav", "reject", 5.0, 32.0),
    ("PROBE_WIDE_VOICE", ADV_DIR / "probe/PROBE_WIDE_VOICE_48k.wav", "reject", 2.0, 38.0),
]

# Binary float32 row layout emitted per 1024-sample hop by shadow_eval
# 0: t
# 1..6:   b_bias, b_sec, b_gated, b_app, b_score, b_gr
# 7..12:  v_bias, v_sec, v_gated, v_app, v_score, v_gr
# 13..18: f_bias, f_sec, f_gated, f_app, f_score, f_gr
# 19..24: p_bias, p_sec, p_gated, p_app, p_score, p_gr
# 25..27: p_sp, p_sg, p_ap
MODE_COLS = {
    "b": (1, "v1.0.26"),
    "v": (7, "HybridVeto"),
    "f": (13, "FE-SpeechOnly"),
    "p": (19, "PhysicsHybrid"),
}


def load_streamer_and_stats(mode: str) -> tuple[StreamingNeuralVad, NormStats]:
    ckpt = torch.load(CKPT_DIR / f"model_{mode}.pt", map_location="cpu", weights_only=False)
    stats = NormStats.load(CKPT_DIR / f"norm_{mode}.json")
    model = NeuralVadTCN(
        in_channels=ckpt["in_channels"],
        channels=ckpt["channels"],
        hidden_channels=ckpt["hidden_channels"],
        kernel_size=ckpt["kernel_size"],
        dilations=tuple(ckpt["dilations"]),
        num_classes=ckpt["num_classes"],
    )
    model.load_state_dict(ckpt["state_dict"])
    model.eval()
    folded = fold_batchnorm(model)
    return StreamingNeuralVad(folded), stats


def _ffmpeg_cmd(audio_path: Path, max_sec: float | None = None) -> list[str]:
    cmd = [FFMPEG, "-v", "error"]
    if max_sec is not None:
        cmd.extend(["-t", f"{max_sec:.3f}"])
    cmd.extend(["-i", str(audio_path), "-ac", "2", "-ar", str(SAMPLE_RATE), "-f", "f32le", "-"])
    return cmd


def compute_probs_streaming(
    audio_path: Path,
    streamer: StreamingNeuralVad,
    stats: NormStats,
    gain_db: float = 0.0,
    max_sec: float | None = None,
    chunk_hops: int = 4096,
) -> np.ndarray:
    """Decode audio with ffmpeg and run stateful per-block StreamingNeuralVad from frame 0."""
    ext = StreamingFeatureExtractor(stats, include_ms=True)
    streamer.reset()
    gain_lin = float(10.0 ** (gain_db / 20.0))

    bytes_per_chunk = chunk_hops * HOP_SIZE * 2 * 4
    proc = subprocess.Popen(_ffmpeg_cmd(audio_path, max_sec=max_sec), stdout=subprocess.PIPE)
    probs_chunks: list[np.ndarray] = []

    assert proc.stdout is not None
    try:
        while True:
            raw = proc.stdout.read(bytes_per_chunk)
            if not raw:
                break
            rem = len(raw) % 8
            if rem:
                raw = raw[: len(raw) - rem]
            if not raw:
                break
            samples = np.frombuffer(raw, dtype="<f4").reshape(-1, 2)
            if gain_db != 0.0:
                samples = samples * gain_lin
            feats = ext.process_chunk(samples)
            if len(feats) == 0:
                continue
            pr = streamer.process_chunk(feats)
            probs_chunks.append(pr)
    finally:
        proc.stdout.close()
        ret = proc.wait()
        if ret != 0:
            raise RuntimeError(f"ffmpeg failed ({ret}) on {audio_path}")

    return np.concatenate(probs_chunks, axis=0) if probs_chunks else np.zeros((0, 3), dtype=np.float32)


def run_shadow_harness(
    audio_path: Path,
    probs: np.ndarray,
    tag: str,
    voice_bias: float = 5.0,
    gain_db: float = 0.0,
    max_sec: float | None = None,
) -> np.ndarray:
    """Run exact C++ AgcLoop + shadow modes at per-hop (21.33 ms) resolution -> float32 (N_hops, 28)."""
    EVAL_CACHE.mkdir(parents=True, exist_ok=True)
    probs_path = EVAL_CACHE / f"{tag}_probs.f32"
    probs.astype(np.float32).tofile(probs_path)

    ff = subprocess.Popen(_ffmpeg_cmd(audio_path, max_sec=max_sec), stdout=subprocess.PIPE)
    assert ff.stdout is not None
    sh = subprocess.Popen(
        [str(SHADOW_BIN), str(probs_path), f"{voice_bias:.3f}", "0.0", f"{gain_db:.3f}", "bin"],
        stdin=ff.stdout,
        stdout=subprocess.PIPE,
    )
    ff.stdout.close()
    assert sh.stdout is not None
    raw_bytes = sh.stdout.read()
    sh.stdout.close()
    sh.wait()
    ff.wait()
    if sh.returncode != 0:
        raise RuntimeError(f"shadow_eval failed ({sh.returncode}) on {tag}")
    n_floats = len(raw_bytes) // 4
    n_rows = n_floats // 28
    return np.frombuffer(raw_bytes[: n_rows * 28 * 4], dtype="<f4").reshape(n_rows, 28).copy()


def score_window(
    trace: np.ndarray,
    t0: float,
    t1: float,
    want: str,
    prefix: str,
) -> dict[str, Any] | None:
    base_col, _ = MODE_COLS[prefix]
    w = trace[(trace[:, 0] >= t0) & (trace[:, 0] <= t1)]
    if len(w) == 0:
        return None
    u = w[w[:, base_col + 2] < 0.5]  # ungated hops

    # All-frame (fixed-time) metrics
    all_bias = w[:, base_col]
    all_app = w[:, base_col + 3]
    all_lit = all_bias > 0.5
    all_flickers = int(np.sum(all_lit & np.concatenate([[True], ~all_lit[:-1]])))
    all_b05_pct = float(100.0 * np.mean(all_lit))
    all_avg_b = float(np.mean(all_bias))
    all_app_pct = float(100.0 * np.mean(all_app > 0.5))

    if len(u) == 0:
        return {
            "n": 0,
            "all_n": int(len(w)),
            "ungated_pct": 0.0,
            "b05_pct": None,
            "b15_pct": None,
            "avg_b": None,
            "sec_pct": None,
            "app_pct": None,
            "flickers": 0,
            "acq": None,
            "avg_gr": None,
            "all_b05_pct": round(all_b05_pct, 1),
            "all_avg_b": round(all_avg_b, 2),
            "all_app_pct": round(all_app_pct, 1),
            "all_flickers": all_flickers,
            "p_sp": round(float(np.mean(w[:, 25])), 3),
            "p_sg": round(float(np.mean(w[:, 26])), 3),
            "p_ap": round(float(np.mean(w[:, 27])), 3),
        }

    bias = u[:, base_col]
    sec = u[:, base_col + 1]
    app = u[:, base_col + 3]
    gr = u[:, base_col + 5]
    lit = bias > 0.5
    flickers = int(np.sum(lit & np.concatenate([[True], ~lit[:-1]])))

    # Acquisition time iterated strictly over ungated frames u
    acq = None
    if want == "keep":
        hits = np.nonzero(bias > 1.5)[0]
        if len(hits) > 0:
            acq = float(u[hits[0], 0] - t0)
    elif want == "reject":
        hits = np.nonzero(bias < 0.5)[0]
        if len(hits) > 0:
            acq = float(u[hits[0], 0] - t0)

    return {
        "n": int(len(u)),
        "all_n": int(len(w)),
        "ungated_pct": round(100.0 * len(u) / len(w), 1),
        "b05_pct": round(float(100.0 * np.mean(lit)), 1),
        "b15_pct": round(float(100.0 * np.mean(bias > 1.5)), 1),
        "avg_b": round(float(np.mean(bias)), 2),
        "sec_pct": round(float(100.0 * np.mean(sec > 0.5)), 1),
        "app_pct": round(float(100.0 * np.mean(app > 0.5)), 1),
        "flickers": flickers,
        "acq": round(acq, 2) if acq is not None else None,
        "avg_gr": round(float(np.mean(gr)), 2),
        "all_b05_pct": round(all_b05_pct, 1),
        "all_avg_b": round(all_avg_b, 2),
        "all_app_pct": round(all_app_pct, 1),
        "all_flickers": all_flickers,
        "p_sp": round(float(np.mean(u[:, 25])), 3),
        "p_sg": round(float(np.mean(u[:, 26])), 3),
        "p_ap": round(float(np.mean(u[:, 27])), 3),
    }


def summarize_suite(
    title: str,
    trace: np.ndarray,
    windows: list[tuple[str, str, float, float]],
) -> dict[str, Any]:
    modes = [("b", "v1.0.26"), ("v", "HybridVeto"), ("f", "FE-SpeechOnly"), ("p", "PhysicsHybrid")]
    print(f"\n=== {title} (per-hop 21.3 ms) ===", flush=True)
    hdr = (
        f"{'Window':24s} | {'Want':6s} | "
        + " | ".join(f"{name:17s}" for _, name in modes)
        + " | p(sp/sg/ap)"
    )
    print(hdr)
    print("-" * len(hdr))
    out: dict[str, Any] = {}
    for label, want, t0, t1 in windows:
        per_m: dict[str, Any] = {}
        parts = []
        probs_str = "   -/-/-"
        for pfx, name in modes:
            st = score_window(trace, t0, t1, want, pfx)
            per_m[name] = st
            if st is None or st["n"] == 0:
                parts.append(f"{'(gated)':17s}")
            else:
                parts.append(f"{st['b05_pct']:4.1f}%/{st['avg_b']:4.2f}/{st['flickers']:2d}f")
                probs_str = f"{st['p_sp']:.2f}/{st['p_sg']:.2f}/{st['p_ap']:.2f}"
        print(f"{label:24s} | {want:6s} | " + " | ".join(parts) + f" | {probs_str}")
        out[label] = {"want": want, "metrics": per_m}
    return out


def run_silence_pause_test(
    streamer: StreamingNeuralVad,
    stats: NormStats,
) -> dict[str, Any]:
    """Tier 3 silence-pause freeze test: 3 s, 10 s, 30 s digital silence between speech and resume."""
    bless_mp3 = DRIVE_DIR / "Who Are We_  B.L.E.S.S  August 15, 2026.mp3"

    def read_seg(path: Path, t0: float, dur: float) -> np.ndarray:
        cmd = [FFMPEG, "-v", "error", "-ss", f"{t0:.2f}", "-t", f"{dur:.2f}",
               "-i", str(path), "-ac", "2", "-ar", str(SAMPLE_RATE), "-f", "f32le", "-"]
        raw = subprocess.check_output(cmd)
        return np.frombuffer(raw, dtype="<f4").reshape(-1, 2)

    sp_head = read_seg(bless_mp3, 240.0, 20.0)
    sp_resume = read_seg(bless_mp3, 265.0, 20.0)
    flute_seg, _ = sf.read(str(ADV_DIR / "out/CASE_05_FLUTE_SILENCE_48k.wav"), dtype="float32", always_2d=True)
    flute_seg = flute_seg[48000 * 4 : 48000 * 24]
    guitar_seg, _ = sf.read(str(ADV_DIR / "out/CASE_01_GUITAR_48k.wav"), dtype="float32", always_2d=True)
    guitar_seg = guitar_seg[: 48000 * 20]
    sax_seg = read_seg(CEREMONY1, 60.0, 25.0)

    resumes = {
        "speech_resume": ("keep", sp_resume),
        "flute_resume": ("reject", np.column_stack([flute_seg[:, 0], flute_seg[:, 0]]) if flute_seg.shape[1] == 1 else flute_seg),
        "guitar_resume": ("reject", np.column_stack([guitar_seg[:, 0], guitar_seg[:, 0]]) if guitar_seg.shape[1] == 1 else guitar_seg),
        "sax_resume": ("reject", sax_seg),
    }

    results: dict[str, Any] = {}
    print("\n=== Tier 3 Silence-Pause Freeze Test (speech -> N sec silence -> resume) ===", flush=True)
    for pause_s in (3.0, 10.0, 30.0):
        sil = np.zeros((int(pause_s * SAMPLE_RATE), 2), dtype=np.float32)
        for rname, (want, seg) in resumes.items():
            full = np.concatenate([sp_head, sil, seg], axis=0)
            tmp_wav = EVAL_CACHE / f"pause2b_{int(pause_s)}s_{rname}.wav"
            EVAL_CACHE.mkdir(parents=True, exist_ok=True)
            sf.write(str(tmp_wav), full, SAMPLE_RATE, subtype="FLOAT")
            probs = compute_probs_streaming(tmp_wav, streamer, stats)
            tr = run_shadow_harness(tmp_wav, probs, f"pause2b_{int(pause_s)}s_{rname}")
            t_res = 20.0 + pause_s
            w1 = tr[(tr[:, 0] >= t_res) & (tr[:, 0] <= t_res + 1.5)]
            w3 = tr[(tr[:, 0] >= t_res) & (tr[:, 0] <= t_res + 5.0)]
            w_all = tr[(tr[:, 0] >= t_res) & (tr[:, 0] <= t_res + 18.0)]
            max_psp_15 = float(np.max(w1[:, 25])) if len(w1) else 0.0
            mean_psp_5 = float(np.mean(w3[:, 25])) if len(w3) else 0.0
            b_base = float(np.mean(w_all[:, 1])) if len(w_all) else 0.0
            b_veto = float(np.mean(w_all[:, 7])) if len(w_all) else 0.0
            b_fe = float(np.mean(w_all[:, 13])) if len(w_all) else 0.0
            b_phys = float(np.mean(w_all[:, 19])) if len(w_all) else 0.0
            tmp_wav.unlink(missing_ok=True)
            key = f"{int(pause_s)}s:{rname}"
            results[key] = {
                "want": want,
                "max_p_speech_1.5s": round(max_psp_15, 3),
                "mean_p_speech_5s": round(mean_psp_5, 3),
                "avg_bias_base": round(b_base, 2),
                "avg_bias_veto": round(b_veto, 2),
                "avg_bias_fe": round(b_fe, 2),
                "avg_bias_phys": round(b_phys, 2),
            }
            print(
                f"  pause={int(pause_s):2d}s {rname:14s} ({want:6s}) | "
                f"max_psp(0..1.5s)={max_psp_15:.3f} mean_psp(0..5s)={mean_psp_5:.3f} | "
                f"avgBias(base={b_base:.2f}, veto={b_veto:.2f}, fe={b_fe:.2f}, phys={b_phys:.2f})",
                flush=True,
            )
    return results


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--primary-mode", default="ema", choices=["ema", "fixed"])
    ap.add_argument("--skip-tmm", action="store_true")
    ap.add_argument("--skip-ceremony", action="store_true")
    ap.add_argument("--skip-trim", action="store_true")
    args = ap.parse_args()

    all_results: dict[str, Any] = {"primary_mode": args.primary_mode}
    streamer, stats = load_streamer_and_stats(args.primary_mode)

    # 1. Aug 15 B.L.E.S.S.
    bless_path = DRIVE_DIR / "Who Are We_  B.L.E.S.S  August 15, 2026.mp3"
    probs_bless = compute_probs_streaming(bless_path, streamer, stats)
    trace_bless = run_shadow_harness(bless_path, probs_bless, f"bless2b_{args.primary_mode}")
    all_results["bless"] = summarize_suite(f"Aug 15 B.L.E.S.S. ({args.primary_mode})", trace_bless, BLESS_WINDOWS)

    # 2. Mosaic Board Mix Raw
    mosaic_path = DRIVE_DIR / "Mosaic Board Mix Raw.wav"
    probs_mosaic = compute_probs_streaming(mosaic_path, streamer, stats)
    trace_mosaic = run_shadow_harness(mosaic_path, probs_mosaic, f"mosaic2b_{args.primary_mode}")
    all_results["mosaic"] = summarize_suite(f"Mosaic Board Mix Raw ({args.primary_mode})", trace_mosaic, MOSAIC_WINDOWS)

    # 3. TMM Raw with Nats (first 60 min)
    if not args.skip_tmm:
        tmm_path = DRIVE_DIR / "TMM Raw with Nats.wav"
        probs_tmm = compute_probs_streaming(tmm_path, streamer, stats, max_sec=3600.0)
        trace_tmm = run_shadow_harness(tmm_path, probs_tmm, f"tmm2b_{args.primary_mode}", max_sec=3600.0)
        tmm_windows = [
            (f"{m0:02d}:00-{m0+5:02d}:00", "keep" if m0 >= 10 and m0 != 25 else "mixed", m0 * 60.0, (m0 + 5) * 60.0)
            for m0 in range(0, 60, 5)
        ]
        all_results["tmm_5min"] = summarize_suite(f"TMM Raw with Nats 60m ({args.primary_mode})", trace_tmm, tmm_windows)
        tmm_agg = {}
        for pfx, (_, name) in MODE_COLS.items():
            tmm_agg[name] = score_window(trace_tmm, 0.0, 3600.0, "keep", pfx)
        all_results["tmm_agg"] = tmm_agg
        print(
            "\nTMM 60m aggregate (per-hop):",
            json.dumps(
                {k: {"b05%": v["b05_pct"], "flk": v["flickers"], "app%": v["app_pct"], "avgB": v["avg_b"], "avgGR": v["avg_gr"]}
                 for k, v in tmm_agg.items()},
                indent=2,
            ),
        )

    # 4. Commencement Ceremony #1
    if not args.skip_ceremony:
        probs_cer = compute_probs_streaming(CEREMONY1, streamer, stats)
        trace_cer = run_shadow_harness(CEREMONY1, probs_cer, f"cer2b_{args.primary_mode}")
        all_results["ceremony1"] = summarize_suite(f"Commencement Ceremony #1 ({args.primary_mode})", trace_cer, CEREMONY_WINDOWS)

    # 5. Adversarial Corpus + Probe WAVs
    adv_out: dict[str, Any] = {}
    modes = [("b", "v1.0.26"), ("v", "HybridVeto"), ("f", "FE-SpeechOnly"), ("p", "PhysicsHybrid")]
    print(f"\n=== analysis/adversarial/ ({args.primary_mode}, per-hop 21.3 ms) ===", flush=True)
    print(f"{'Case':24s} | {'Want':6s} | " + " | ".join(f"{name:17s}" for _, name in modes) + " | p(sp/sg/ap)")
    for cname, cpath, want, t0, t1 in ADVERSARIAL_CASES:
        pr = compute_probs_streaming(cpath, streamer, stats)
        tr = run_shadow_harness(cpath, pr, f"adv2b_{cname}_{args.primary_mode}")
        parts = []
        per_m: dict[str, Any] = {}
        pstr = "   -/-/-"
        for pfx, name in modes:
            st = score_window(tr, t0, t1, want, pfx)
            per_m[name] = st
            if st is None or st["n"] == 0:
                parts.append(f"{'(gated)':17s}")
            else:
                parts.append(f"{st['b05_pct']:4.1f}%/{st['avg_b']:4.2f}/{st['flickers']:2d}f")
                pstr = f"{st['p_sp']:.2f}/{st['p_sg']:.2f}/{st['p_ap']:.2f}"
        print(f"{cname:24s} | {want:6s} | " + " | ".join(parts) + f" | {pstr}")
        adv_out[cname] = {"want": want, "metrics": per_m}
    all_results["adversarial"] = adv_out

    # 6. Tier 3 +/-12 dB Trim-Invariance Check (EMA): HybridVeto & PhysicsHybrid (all-frame + ungated)
    if not args.skip_trim:
        trim_res: dict[str, Any] = {}
        print("\n=== Tier 3 +/-12 dB Trim-Invariance Check (EMA): HybridVeto & PhysicsHybrid ===", flush=True)
        for cap_name, cap_path, wins in [
            ("bless", bless_path, BLESS_WINDOWS),
            ("mosaic", mosaic_path, MOSAIC_WINDOWS),
        ]:
            trim_res[cap_name] = {"HybridVeto": {}, "PhysicsHybrid": {}}
            probs_by_trim: dict[int, np.ndarray] = {}
            for gdb in (-12.0, 0.0, 12.0):
                gdb_i = int(gdb)
                if gdb == 0.0:
                    pr_t = probs_bless if cap_name == "bless" else probs_mosaic
                    tr_t = trace_bless if cap_name == "bless" else trace_mosaic
                else:
                    pr_t = compute_probs_streaming(cap_path, streamer, stats, gain_db=gdb)
                    tr_t = run_shadow_harness(cap_path, pr_t, f"trim2b_{cap_name}_{gdb_i}", gain_db=gdb)
                probs_by_trim[gdb_i] = pr_t
                for pfx, mname in [("v", "HybridVeto"), ("p", "PhysicsHybrid")]:
                    win_map = {}
                    for lbl, want, t0, t1 in wins:
                        win_map[lbl] = score_window(tr_t, t0, t1, want, pfx)
                    trim_res[cap_name][mname][str(gdb_i)] = win_map

            p0 = probs_by_trim[0]
            raw_deltas: dict[str, dict[str, float]] = {}
            for gdb_i in (-12, 12):
                ps = probs_by_trim[gdb_i]
                n_min = min(len(p0), len(ps))
                diff_sp = np.abs(p0[:n_min, 0] - ps[:n_min, 0])
                raw_max_sp = float(np.max(diff_sp)) if n_min > 0 else 0.0
                raw_mean_sp = float(np.mean(diff_sp)) if n_min > 0 else 0.0
                raw_deltas[str(gdb_i)] = {
                    "raw_max_abs_dp_sp": round(raw_max_sp, 6),
                    "raw_mean_abs_dp_sp": round(raw_mean_sp, 6),
                }
            trim_res[cap_name]["raw_deltas"] = raw_deltas

            for mname in ("HybridVeto", "PhysicsHybrid"):
                base_w = trim_res[cap_name][mname]["0"]
                m_deltas: dict[str, dict[str, float]] = {}
                for gdb_i in (-12, 12):
                    sh_w = trim_res[cap_name][mname][str(gdb_i)]
                    d_u_b05 = [abs(sh_w[k]["b05_pct"] - base_w[k]["b05_pct"])
                               for k in base_w if base_w[k] and sh_w[k] and base_w[k]["b05_pct"] is not None and sh_w[k]["b05_pct"] is not None]
                    d_u_avg = [abs(sh_w[k]["avg_b"] - base_w[k]["avg_b"])
                               for k in base_w if base_w[k] and sh_w[k] and base_w[k]["avg_b"] is not None and sh_w[k]["avg_b"] is not None]
                    d_a_b05 = [abs(sh_w[k]["all_b05_pct"] - base_w[k]["all_b05_pct"]) for k in base_w if base_w[k] and sh_w[k]]
                    d_a_avg = [abs(sh_w[k]["all_avg_b"] - base_w[k]["all_avg_b"]) for k in base_w if base_w[k] and sh_w[k]]
                    m_deltas[str(gdb_i)] = {
                        "all_max_d_b05_pct": round(max(d_a_b05, default=0.0), 1),
                        "all_max_d_avgB": round(max(d_a_avg, default=0.0), 2),
                        "ungated_max_d_b05_pct": round(max(d_u_b05, default=0.0), 1),
                        "ungated_max_d_avgB": round(max(d_u_avg, default=0.0), 2),
                    }
                    rd = raw_deltas[str(gdb_i)]
                    print(
                        f"  cap={cap_name:6s} mode={mname:13s} trim={gdb_i:+4d} dB | "
                        f"raw max|Δp_sp|={rd['raw_max_abs_dp_sp']:.6f} mean={rd['raw_mean_abs_dp_sp']:.6f} | "
                        f"allFrames max|Δb05%|={m_deltas[str(gdb_i)]['all_max_d_b05_pct']:4.1f}% max|ΔB|={m_deltas[str(gdb_i)]['all_max_d_avgB']:.2f} | "
                        f"ungated max|Δb05%|={m_deltas[str(gdb_i)]['ungated_max_d_b05_pct']:4.1f}% max|ΔB|={m_deltas[str(gdb_i)]['ungated_max_d_avgB']:.2f}",
                        flush=True,
                    )
                trim_res[cap_name][mname]["summary_deltas"] = m_deltas
        all_results["trim_invariance"] = trim_res

    # 7. Tier 3 Silence-Pause Freeze Test
    all_results["silence_pause"] = run_silence_pause_test(streamer, stats)

    out_json = EVAL_CACHE / "phase2b_results.json"
    out_json.write_text(json.dumps(all_results, indent=2))
    print(f"\nSaved Phase 2b evaluation JSON -> {out_json}", flush=True)


if __name__ == "__main__":
    main()
