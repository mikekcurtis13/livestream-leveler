"""Export folded Phase 2b NeuralVad weights & normalization stats to C++20 headers.

Reads:
  - model_ema.pt + norm_ema.json (and raw/manifest_v5.json or manifest_v4.json for provenance)

Generates:
  - source/dsp/NeuralVadWeights.h     (static constexpr float weights, 39,755 params)
  - tests/NeuralVadParityFixture.h    (deterministic stereo signals + Python reference probs)
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path

import numpy as np
import torch

from dataset import CKPT_DIR, DATA_ROOT
from features import HOP_SIZE, NormStats, SAMPLE_RATE, StreamingFeatureExtractor
from model import (
    NeuralVadTCN,
    StreamingNeuralVad,
    count_parameters,
    estimate_macs_per_hop,
    fold_batchnorm,
)

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
DEFAULT_WEIGHTS_OUT = REPO_ROOT / "source" / "dsp" / "NeuralVadWeights.h"
DEFAULT_FIXTURE_OUT = REPO_ROOT / "tests" / "NeuralVadParityFixture.h"


def _fmt_float(val: float) -> str:
    s = f"{float(val):.9g}"
    if "e" not in s and "E" not in s and "." not in s:
        s += ".0"
    return s + "f"


def _format_float_array(arr: np.ndarray, cols: int = 8, indent: str = "        ") -> str:
    flat = np.asarray(arr, dtype=np.float32).reshape(-1)
    lines: list[str] = []
    for i in range(0, len(flat), cols):
        chunk = ", ".join(_fmt_float(float(v)) for v in flat[i : i + cols])
        lines.append(indent + chunk)
    return ",\n".join(lines)


def _format_2d_block_array(arrays: list[np.ndarray], cols: int = 8) -> str:
    blocks = []
    for arr in arrays:
        blocks.append("        {\n" + _format_float_array(arr, cols=cols, indent="            ") + "\n        }")
    return ",\n".join(blocks)


def _load_manifest_summary(manifest_path: Path) -> str:
    if not manifest_path.exists():
        v4_path = manifest_path.parent / "manifest_v4.json"
        if v4_path.exists():
            manifest_path = v4_path
    if not manifest_path.exists():
        return (
            "// Provenance: commercial_only=True (manifest not found at export time)\n"
            "// Sources: LibriSpeech (CC-BY-4.0), FSD50K (verified CC0/CC-BY-3.0, NC/Sampling+ purged),\n"
            "//   VocalSet (CC-BY-4.0), GuitarSet (CC-BY-4.0), TinySOL (CC-BY-4.0), programmatic DSP synth."
        )
    m = json.loads(manifest_path.read_text(encoding="utf-8"))
    items = m.get("items", [])
    n_train = sum(1 for it in items if it.get("split") == "train")
    n_val = sum(1 for it in items if it.get("split") == "val")
    sources = m.get("sources", {})
    fsd_skipped = sources.get("fsd50k", {}).get("skipped_non_commercial", 7818)
    lines = [
        f"// Training provenance: manifest_v{m.get('version', 5)}.json "
        f"(commercial_only={m.get('commercial_only', True)}, {len(items)} items: {n_train} train / {n_val} val)",
        f"// Zero CC-BY-NC / CC-BY-SA / Sampling+ / copyrighted public audio ({fsd_skipped} NC/Sampling+ FSD50K clips purged):",
        "//   - LibriSpeech (ltuncay/chime-librispeech): CC-BY-4.0, https://openslr.org/12/",
        "//   - FSD50K (ltuncay/chime-fsd50k): CC0-1.0 / CC-BY-3.0 (per-clip verified)",
        "//   - VocalSet (ltuncay/chime-vocalset): CC-BY-4.0, https://huggingface.co/datasets/ltuncay/chime-vocalset",
        "//   - GuitarSet (ltuncay/chime-guitarset): CC-BY-4.0, https://huggingface.co/datasets/ltuncay/chime-guitarset",
        "//   - TinySOL (dronefreak/TinySOL): CC-BY-4.0, https://huggingface.co/datasets/dronefreak/TinySOL",
        "//   - Programmatic DSP synthesis (analysis/neural_vad/dataset.py)",
    ]
    owned = sources.get("owned_stems", {})
    if owned.get("present"):
        lines.extend(
            [
                f"//   - Proprietary-Owned studio stems (train split ONLY; {owned.get('total_items', 0)} active/sync slices):",
                "//       * Ghosts dry mic vocals: Kevin v3, Harmony Vox 2.1, Harmony Vox 2.2 (Proprietary-Owned)",
                "//       * Storm Tamer wet vocals: LV Elle, LV Taylor (Proprietary-Owned, post-EQ/comp/reverb)",
                "//       * Storm Tamer worship stems (17): SY Pads/Plucks, KY Nord/Verby/Delay Piano, EL Palm Mute/Swells/Spacey/Bridge/e1/e2, DR, BA, PR (Proprietary-Owned)",
            ]
        )
    return "\n".join(lines)


def generate_weights_header(
    ckpt_path: Path,
    norm_path: Path,
    manifest_path: Path,
    out_path: Path,
) -> tuple[StreamingNeuralVad, NormStats]:
    ckpt = torch.load(ckpt_path, map_location="cpu", weights_only=False)
    stats = NormStats.load(norm_path)
    if stats.mode != "ema":
        raise ValueError(f"Expected 'ema' norm stats, got '{stats.mode}'")

    model = NeuralVadTCN(
        in_channels=int(ckpt["in_channels"]),
        channels=int(ckpt["channels"]),
        hidden_channels=int(ckpt["hidden_channels"]),
        kernel_size=int(ckpt["kernel_size"]),
        dilations=tuple(int(d) for d in ckpt["dilations"]),
        num_classes=int(ckpt["num_classes"]),
    )
    model.load_state_dict(ckpt["state_dict"])
    model.eval()
    folded = fold_batchnorm(model)

    # Verify fresh fold matches saved folded_state_dict bit-for-bit / within 1e-7
    saved_folded = ckpt["folded_state_dict"]
    max_fold_ckpt_diff = 0.0
    for k, v in folded.state_dict().items():
        diff = float((v - saved_folded[k].cpu()).abs().max().item())
        max_fold_ckpt_diff = max(max_fold_ckpt_diff, diff)
    assert max_fold_ckpt_diff < 1e-6, f"Folded state mismatch: {max_fold_ckpt_diff}"

    n_params = count_parameters(folded, folded_bn=False)
    macs = estimate_macs_per_hop(folded)
    assert n_params == 39755, f"Expected 39755 folded params, got {n_params}"

    streamer = StreamingNeuralVad(folded)

    # Transpose depthwise weights (C, K) -> (K, C) so C++ loops over C contiguously per tap
    dw_w_blocks = [bp["dw_w"].T.copy() for bp in streamer.blk_params]
    dw_b_blocks = [bp["dw_b"] for bp in streamer.blk_params]
    pw1_w_blocks = [bp["pw1_w"] for bp in streamer.blk_params]
    pw1_b_blocks = [bp["pw1_b"] for bp in streamer.blk_params]
    pw2_w_blocks = [bp["pw2_w"] for bp in streamer.blk_params]
    pw2_b_blocks = [bp["pw2_b"] for bp in streamer.blk_params]

    dilations_str = ", ".join(str(d) for d in streamer.dilations)
    provenance_comment = _load_manifest_summary(manifest_path)

    header = f"""// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Michael Curtis (Produced by mkc)
#pragma once

// Auto-generated by analysis/neural_vad/export_weights.py — do not hand-edit.
// Model: NeuralVadTCN (BN-folded, causal DS-TCN, EMA-normalized)
// Folded float32 parameters: {n_params} (~{n_params * 4 / 1024.0:.1f} KB)
// MACs/hop (21.33 ms @ 48 kHz): {macs}
// Receptive field: {folded.receptive_field_frames} frames ({folded.receptive_field_sec:.3f} s @ 48 kHz)
{provenance_comment}

namespace mkc::dsp
{{
struct NeuralVadWeights
{{
    static constexpr int kInChannels     = {streamer.in_channels};
    static constexpr int kNumMelBands    = 32;
    static constexpr int kChannels       = {streamer.channels};
    static constexpr int kHiddenChannels = {streamer.hidden_channels};
    static constexpr int kKernelSize     = {streamer.kernel_size};
    static constexpr int kNumBlocks      = {len(streamer.blk_params)};
    static constexpr int kHeadHidden     = {streamer.head1_w.shape[0]};
    static constexpr int kNumClasses     = {streamer.num_classes};
    static constexpr int kParamCount     = {n_params};
    static constexpr int kDilations[kNumBlocks] {{ {dilations_str} }};

    static constexpr float normMean[kNumMelBands] = {{
{_format_float_array(stats.mean)}
    }};

    static constexpr float normStd[kNumMelBands] = {{
{_format_float_array(stats.std)}
    }};

    static constexpr float flatMean     = {_fmt_float(stats.flat_mean)};
    static constexpr float flatStd      = {_fmt_float(stats.flat_std)};
    static constexpr float contrastMean = {_fmt_float(stats.contrast_mean)};
    static constexpr float contrastStd  = {_fmt_float(stats.contrast_std)};

    static constexpr float stemW[kChannels * kInChannels] = {{
{_format_float_array(streamer.stem_w)}
    }};

    static constexpr float stemB[kChannels] = {{
{_format_float_array(streamer.stem_b)}
    }};

    // Depthwise weights laid out [block][k * kChannels + channel] for contiguous SIMD MACs.
    static constexpr float blockDwW[kNumBlocks][kKernelSize * kChannels] = {{
{_format_2d_block_array(dw_w_blocks)}
    }};

    static constexpr float blockDwB[kNumBlocks][kChannels] = {{
{_format_2d_block_array(dw_b_blocks)}
    }};

    static constexpr float blockPw1W[kNumBlocks][kHiddenChannels * kChannels] = {{
{_format_2d_block_array(pw1_w_blocks)}
    }};

    static constexpr float blockPw1B[kNumBlocks][kHiddenChannels] = {{
{_format_2d_block_array(pw1_b_blocks)}
    }};

    static constexpr float blockPw2W[kNumBlocks][kChannels * kHiddenChannels] = {{
{_format_2d_block_array(pw2_w_blocks)}
    }};

    static constexpr float blockPw2B[kNumBlocks][kChannels] = {{
{_format_2d_block_array(pw2_b_blocks)}
    }};

    static constexpr float head1W[kHeadHidden * kChannels] = {{
{_format_float_array(streamer.head1_w)}
    }};

    static constexpr float head1B[kHeadHidden] = {{
{_format_float_array(streamer.head1_b)}
    }};

    static constexpr float head2W[kNumClasses * kHeadHidden] = {{
{_format_float_array(streamer.head2_w)}
    }};

    static constexpr float head2B[kNumClasses] = {{
{_format_float_array(streamer.head2_b)}
    }};
}};
}} // namespace mkc::dsp
"""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(header, encoding="utf-8")
    print(f"Wrote {out_path} ({n_params} params, max_fold_ckpt_diff={max_fold_ckpt_diff:.2e})")
    return streamer, stats


def _next_lcg_sample(state: int) -> tuple[int, float]:
    state = (state * 1664525 + 1013904223) & 0xFFFFFFFF
    val = np.float32(float((state >> 8) & 0x00FFFFFF) / 8388607.5 - 1.0)
    return state, float(val)


def _generate_signal1() -> np.ndarray:
    """8.5 s @ 48 kHz: silence -> speech -> 3.3s silence (reprime) -> speech -> anti-phase speech."""
    n_total = int(8.5 * SAMPLE_RATE)
    out = np.zeros((n_total, 2), dtype=np.float32)
    state = 0x13572468
    two_pi = 2.0 * math.pi

    for n in range(n_total):
        in_seg1 = 24000 <= n < 105600
        in_seg2 = 264000 <= n < 336000
        in_seg3 = 336000 <= n < n_total
        if not (in_seg1 or in_seg2 or in_seg3):
            continue

        state, noise = _next_lcg_sample(state)
        t = float(n) / float(SAMPLE_RATE)
        syl = math.fmod(4.2 * t, 1.0)
        if syl < 0.22:
            env = math.exp(-syl / 0.10)
            s = 0.08 * 0.55 * env * noise
        else:
            vpos = (syl - 0.22) / 0.78
            syllable = 0.15 + 0.85 * math.sin(math.pi * vpos)
            carrier = (
                0.45 * math.sin(two_pi * 700.0 * t)
                + 0.30 * math.sin(two_pi * 1350.0 * t)
                + 0.18 * math.sin(two_pi * 2700.0 * t)
                + 0.07 * math.sin(two_pi * 5200.0 * t)
            )
            s = 0.08 * syllable * (carrier + 0.06 * noise)

        x = np.float32(s)
        out[n, 0] = x
        out[n, 1] = np.float32(-x) if in_seg3 else x
    return out


def _generate_signal2() -> np.ndarray:
    """4.5 s @ 48 kHz: vibrato singing + stereo wash -> applause bursts."""
    n_total = int(4.5 * SAMPLE_RATE)
    out = np.zeros((n_total, 2), dtype=np.float32)
    state = 0x24681357
    two_pi = 2.0 * math.pi
    clap_period = int(SAMPLE_RATE * 0.050)
    clap_burst = int(SAMPLE_RATE * 0.010)

    for n in range(n_total):
        t = float(n) / float(SAMPLE_RATE)
        if n < 96000:
            state, n_l = _next_lcg_sample(state)
            state, n_r = _next_lcg_sample(state)
            vib = 1.0 + 0.012 * math.sin(two_pi * 5.2 * t)
            f0 = 261.63 * vib
            harm = (
                0.55 * math.sin(two_pi * f0 * t)
                + 0.28 * math.sin(two_pi * 2.0 * f0 * t)
                + 0.12 * math.sin(two_pi * 3.0 * f0 * t)
            )
            out[n, 0] = np.float32(0.12 * (harm + 0.08 * n_l))
            out[n, 1] = np.float32(0.12 * (harm * 0.85 + 0.18 * n_r))
        else:
            pos = (n - 96000) % clap_period
            clap_env = math.exp(-float(pos) / (float(SAMPLE_RATE) * 0.0025)) if pos < clap_burst else 0.0
            env = 0.20 * (0.18 + clap_env)
            state, n_l = _next_lcg_sample(state)
            state, n_r = _next_lcg_sample(state)
            out[n, 0] = np.float32(env * n_l)
            out[n, 1] = np.float32(env * n_r)
    return out


def _run_python_streaming(
    stereo: np.ndarray,
    streamer: StreamingNeuralVad,
    stats: NormStats,
    gain_db: float = 0.0,
) -> np.ndarray:
    ext = StreamingFeatureExtractor(stats, include_ms=True)
    streamer.reset()
    x = stereo
    if gain_db != 0.0:
        x = (stereo * np.float32(10.0 ** (gain_db / 20.0))).astype(np.float32)

    probs = []
    # Process in irregular chunks (e.g. 512) to match JUCE host block streaming
    for i in range(0, len(x), 512):
        feats = ext.process_chunk(x[i : i + 512])
        if len(feats) > 0:
            probs.append(streamer.process_chunk(feats))
    return np.concatenate(probs, axis=0) if probs else np.zeros((0, 3), dtype=np.float32)


def generate_parity_fixture(
    streamer: StreamingNeuralVad,
    stats: NormStats,
    out_path: Path,
) -> None:
    sig1 = _generate_signal1()
    sig2 = _generate_signal2()

    probs_sig1_0 = _run_python_streaming(sig1, streamer, stats, gain_db=0.0)
    probs_sig1_m12 = _run_python_streaming(sig1, streamer, stats, gain_db=-12.0)
    probs_sig1_p12 = _run_python_streaming(sig1, streamer, stats, gain_db=12.0)
    probs_sig2_0 = _run_python_streaming(sig2, streamer, stats, gain_db=0.0)

    trim_diff = max(
        float(np.max(np.abs(probs_sig1_0 - probs_sig1_m12))),
        float(np.max(np.abs(probs_sig1_0 - probs_sig1_p12))),
    )
    assert trim_diff < 2e-5, f"Python EMA trim parity unexpectedly drifted: {trim_diff}"

    header = f"""// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Michael Curtis (Produced by mkc)
#pragma once

// Auto-generated by analysis/neural_vad/export_weights.py — do not hand-edit.
// Golden parity fixture generated by Python StreamingFeatureExtractor + StreamingNeuralVad.
// Python +/-12 dB EMA trim invariance max |dp| on Signal 1: {trim_diff:.3e}

#include <cmath>
#include <cstdint>

namespace mkc::dsp::test_fixture
{{
constexpr int kSampleRate = {SAMPLE_RATE};
constexpr int kHopSize    = {HOP_SIZE};

constexpr int kSig1Samples = {len(sig1)};
constexpr int kSig1Hops    = {len(probs_sig1_0)};
constexpr int kSig2Samples = {len(sig2)};
constexpr int kSig2Hops    = {len(probs_sig2_0)};

// Spot-check sample checksums to verify identical deterministic synthesis in C++.
constexpr float kSig1CheckA = {_fmt_float(float(sig1[25000, 0]))};
constexpr float kSig1CheckB = {_fmt_float(float(sig1[350000, 1]))};
constexpr float kSig2CheckA = {_fmt_float(float(sig2[10000, 0]))};
constexpr float kSig2CheckB = {_fmt_float(float(sig2[150000, 1]))};

inline float nextLcg (std::uint32_t& state) noexcept
{{
    state = state * 1664525u + 1013904223u;
    return (float) ((double) ((state >> 8) & 0x00ffffffu) / 8388607.5 - 1.0);
}}

// Mirrors export_weights.py::_generate_signal1():
//   0.0-0.5s silence -> 0.5-2.2s speech-like -> 2.2-5.5s silence (>3s reprime)
//   -> 5.5-7.0s speech-like -> 7.0-8.5s anti-phase speech-like (L = -R)
inline void fillSignal1 (float* outL, float* outR) noexcept
{{
    std::uint32_t state = 0x13572468u;
    constexpr double twoPi = 2.0 * 3.14159265358979323846;
    constexpr double pi    = 3.14159265358979323846;

    for (int n = 0; n < kSig1Samples; ++n)
    {{
        const bool inSeg1 = (n >= 24000  && n < 105600);
        const bool inSeg2 = (n >= 264000 && n < 336000);
        const bool inSeg3 = (n >= 336000 && n < kSig1Samples);
        if (! (inSeg1 || inSeg2 || inSeg3))
        {{
            outL[n] = 0.0f;
            outR[n] = 0.0f;
            continue;
        }}

        const double noise = (double) nextLcg (state);
        const double t = (double) n / (double) kSampleRate;
        const double syl = std::fmod (4.2 * t, 1.0);
        double s = 0.0;
        if (syl < 0.22)
        {{
            const double env = std::exp (-syl / 0.10);
            s = 0.08 * 0.55 * env * noise;
        }}
        else
        {{
            const double vpos = (syl - 0.22) / 0.78;
            const double syllable = 0.15 + 0.85 * std::sin (pi * vpos);
            const double carrier =
                0.45 * std::sin (twoPi * 700.0 * t)
                + 0.30 * std::sin (twoPi * 1350.0 * t)
                + 0.18 * std::sin (twoPi * 2700.0 * t)
                + 0.07 * std::sin (twoPi * 5200.0 * t);
            s = 0.08 * syllable * (carrier + 0.06 * noise);
        }}

        const float x = (float) s;
        outL[n] = x;
        outR[n] = inSeg3 ? -x : x;
    }}
}}

// Mirrors export_weights.py::_generate_signal2():
//   0.0-2.0s vibrato singing + stereo wash -> 2.0-4.5s applause bursts
inline void fillSignal2 (float* outL, float* outR) noexcept
{{
    std::uint32_t state = 0x24681357u;
    constexpr double twoPi = 2.0 * 3.14159265358979323846;
    constexpr int clapPeriod = (int) (kSampleRate * 0.050);
    constexpr int clapBurst  = (int) (kSampleRate * 0.010);

    for (int n = 0; n < kSig2Samples; ++n)
    {{
        const double t = (double) n / (double) kSampleRate;
        if (n < 96000)
        {{
            const double nL = (double) nextLcg (state);
            const double nR = (double) nextLcg (state);
            const double vib = 1.0 + 0.012 * std::sin (twoPi * 5.2 * t);
            const double f0 = 261.63 * vib;
            const double harm =
                0.55 * std::sin (twoPi * f0 * t)
                + 0.28 * std::sin (twoPi * 2.0 * f0 * t)
                + 0.12 * std::sin (twoPi * 3.0 * f0 * t);
            outL[n] = (float) (0.12 * (harm + 0.08 * nL));
            outR[n] = (float) (0.12 * (harm * 0.85 + 0.18 * nR));
        }}
        else
        {{
            const int pos = (n - 96000) % clapPeriod;
            const double clapEnv = (pos < clapBurst)
                ? std::exp (-(double) pos / ((double) kSampleRate * 0.0025))
                : 0.0;
            const double env = 0.20 * (0.18 + clapEnv);
            const double nL = (double) nextLcg (state);
            const double nR = (double) nextLcg (state);
            outL[n] = (float) (env * nL);
            outR[n] = (float) (env * nR);
        }}
    }}
}}

// Interleaved [p_speech, p_singing, p_applause] per hop (Signal 1, 0 dB trim).
inline constexpr float kSig1ExpectedProbs[kSig1Hops * 3] = {{
{_format_float_array(probs_sig1_0, cols=9)}
}};

// Interleaved [p_speech, p_singing, p_applause] per hop (Signal 1, -12 dB trim).
inline constexpr float kSig1ExpectedProbsM12[kSig1Hops * 3] = {{
{_format_float_array(probs_sig1_m12, cols=9)}
}};

// Interleaved [p_speech, p_singing, p_applause] per hop (Signal 1, +12 dB trim).
inline constexpr float kSig1ExpectedProbsP12[kSig1Hops * 3] = {{
{_format_float_array(probs_sig1_p12, cols=9)}
}};

// Interleaved [p_speech, p_singing, p_applause] per hop (Signal 2, 0 dB trim).
inline constexpr float kSig2ExpectedProbs[kSig2Hops * 3] = {{
{_format_float_array(probs_sig2_0, cols=9)}
}};
}} // namespace mkc::dsp::test_fixture
"""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(header, encoding="utf-8")
    print(f"Wrote {out_path} (sig1_hops={len(probs_sig1_0)}, sig2_hops={len(probs_sig2_0)}, trim_diff={trim_diff:.2e})")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--ckpt", type=Path, default=CKPT_DIR / "model_ema.pt")
    ap.add_argument("--norm", type=Path, default=CKPT_DIR / "norm_ema.json")
    ap.add_argument("--manifest", type=Path, default=DATA_ROOT / "raw" / "manifest_v5.json")
    ap.add_argument("--out-weights", type=Path, default=DEFAULT_WEIGHTS_OUT)
    ap.add_argument("--out-fixture", type=Path, default=DEFAULT_FIXTURE_OUT)
    args = ap.parse_args()

    streamer, stats = generate_weights_header(args.ckpt, args.norm, args.manifest, args.out_weights)
    generate_parity_fixture(streamer, stats, args.out_fixture)


if __name__ == "__main__":
    main()
