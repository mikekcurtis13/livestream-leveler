"""Causal Depthwise-Separable 1D-CNN (DS-TCN) for real-time voice classification.

Strictly causal (left-only zero padding, zero lookahead, no GRU/RNN):
  - Input C_in = 35: 32 log-mel bands + M/S center_ratio + 500-4000 Hz flatness + contrast
  - 5 dilated causal DS-TCN blocks: dilations [1, 2, 4, 8, 16], kernel_size=4
  - Receptive field: 1 + (4 - 1) * (1 + 2 + 4 + 8 + 16) = 94 frames = 2.005 s @ 46.875 Hz
  - Channel width C = 48, inverted-bottleneck expansion 1.5x (hidden 72)
  - 3 multi-label logits [speech, singing, applause] -> independent sigmoids
  - BatchNorm folding (fold_batchnorm) + stateful per-hop StreamingNeuralVad with
    zero-initialized per-block causal ring buffers (0-frame cold-start parity).
"""

from __future__ import annotations

import copy
import time
from typing import Sequence

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

from features import HOP_SEC


def _fold_conv1d_bn(conv: nn.Conv1d, bn: nn.BatchNorm1d) -> nn.Conv1d:
    """Fold an eval-mode BatchNorm1d cleanly into the preceding Conv1d."""
    folded = nn.Conv1d(
        in_channels=conv.in_channels,
        out_channels=conv.out_channels,
        kernel_size=conv.kernel_size[0],
        stride=conv.stride[0],
        padding=conv.padding[0],
        dilation=conv.dilation[0],
        groups=conv.groups,
        bias=True,
    )
    with torch.no_grad():
        scale = bn.weight / torch.sqrt(bn.running_var + bn.eps)
        folded.weight.copy_(conv.weight * scale.view(-1, 1, 1))
        b_orig = conv.bias if conv.bias is not None else torch.zeros_like(bn.running_mean)
        folded.bias.copy_((b_orig - bn.running_mean) * scale + bn.bias)
    return folded


class CausalDepthwiseSeparableBlock(nn.Module):
    """Residual causal DS-TCN block: DWConv(k, d) -> PW(C -> H) -> ReLU -> PW(H -> C)."""

    def __init__(
        self,
        channels: int = 48,
        hidden_channels: int = 72,
        kernel_size: int = 4,
        dilation: int = 1,
        dropout: float = 0.05,
    ) -> None:
        super().__init__()
        self.left_pad = (kernel_size - 1) * dilation
        self.dilation = dilation
        self.kernel_size = kernel_size
        self.dw = nn.Conv1d(
            channels,
            channels,
            kernel_size=kernel_size,
            dilation=dilation,
            groups=channels,
            bias=True,
        )
        self.bn1 = nn.BatchNorm1d(channels)
        self.pw1 = nn.Conv1d(channels, hidden_channels, kernel_size=1, bias=True)
        self.bn2 = nn.BatchNorm1d(hidden_channels)
        self.pw2 = nn.Conv1d(hidden_channels, channels, kernel_size=1, bias=True)
        self.bn3 = nn.BatchNorm1d(channels)
        self.drop = nn.Dropout(dropout) if dropout > 0.0 else nn.Identity()

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        h = F.pad(x, (self.left_pad, 0))
        h = self.bn1(self.dw(h))
        h = F.relu(self.bn2(self.pw1(h)))
        h = self.drop(h)
        h = self.bn3(self.pw2(h))
        return x + h


class CausalDSBlockFolded(nn.Module):
    """BatchNorm-free folded residual causal DS-TCN block."""

    def __init__(self, dw: nn.Conv1d, pw1: nn.Conv1d, pw2: nn.Conv1d, dilation: int, kernel_size: int) -> None:
        super().__init__()
        self.dw = dw
        self.pw1 = pw1
        self.pw2 = pw2
        self.dilation = dilation
        self.kernel_size = kernel_size
        self.left_pad = (kernel_size - 1) * dilation

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        h = F.pad(x, (self.left_pad, 0))
        h = self.dw(h)
        h = F.relu(self.pw1(h))
        h = self.pw2(h)
        return x + h


class NeuralVadTCNFolded(nn.Module):
    """BN-free folded DS-TCN ready for static C++ export and exact streaming inference."""

    def __init__(
        self,
        in_channels: int,
        channels: int,
        hidden_channels: int,
        kernel_size: int,
        dilations: tuple[int, ...],
        num_classes: int,
        stem_conv: nn.Conv1d,
        blocks: list[CausalDSBlockFolded],
        head1: nn.Conv1d,
        head2: nn.Conv1d,
    ) -> None:
        super().__init__()
        self.in_channels = in_channels
        self.channels = channels
        self.hidden_channels = hidden_channels
        self.kernel_size = kernel_size
        self.dilations = tuple(dilations)
        self.num_classes = num_classes
        self.stem_conv = stem_conv
        self.blocks = nn.ModuleList(blocks)
        self.head1 = head1
        self.head2 = head2

    @property
    def receptive_field_frames(self) -> int:
        return 1 + sum((self.kernel_size - 1) * d for d in self.dilations)

    @property
    def receptive_field_sec(self) -> float:
        return self.receptive_field_frames * HOP_SEC

    def forward(self, x_bct: torch.Tensor) -> torch.Tensor:
        """Explicit (B, C_in, T) -> (B, 3, T) logits forward."""
        if x_bct.ndim != 3 or x_bct.shape[1] != self.in_channels:
            raise ValueError(f"Expected (B, {self.in_channels}, T), got {tuple(x_bct.shape)}")
        h = F.relu(self.stem_conv(x_bct))
        for blk in self.blocks:
            h = blk(h)
        return self.head2(F.relu(self.head1(h)))

    def forward_bt(self, x_btc: torch.Tensor) -> torch.Tensor:
        """Explicit (B, T, C_in) -> (B, T, 3) logits forward."""
        if x_btc.ndim != 3 or x_btc.shape[2] != self.in_channels:
            raise ValueError(f"Expected (B, T, {self.in_channels}), got {tuple(x_btc.shape)}")
        return self.forward(x_btc.transpose(1, 2)).transpose(1, 2)


class NeuralVadTCN(nn.Module):
    """Causal DS-TCN outputting 3 multi-label logits: [speech, singing, applause]."""

    def __init__(
        self,
        in_channels: int = 35,
        channels: int = 48,
        hidden_channels: int = 72,
        kernel_size: int = 4,
        dilations: tuple[int, ...] = (1, 2, 4, 8, 16),
        num_classes: int = 3,
        dropout: float = 0.05,
    ) -> None:
        super().__init__()
        self.in_channels = in_channels
        self.channels = channels
        self.hidden_channels = hidden_channels
        self.kernel_size = kernel_size
        self.dilations = tuple(dilations)
        self.num_classes = num_classes

        self.stem = nn.Sequential(
            nn.Conv1d(in_channels, channels, kernel_size=1, bias=True),
            nn.BatchNorm1d(channels),
            nn.ReLU(),
        )
        self.blocks = nn.ModuleList(
            [
                CausalDepthwiseSeparableBlock(
                    channels=channels,
                    hidden_channels=hidden_channels,
                    kernel_size=kernel_size,
                    dilation=d,
                    dropout=dropout,
                )
                for d in self.dilations
            ]
        )
        self.head = nn.Sequential(
            nn.Conv1d(channels, 32, kernel_size=1, bias=True),
            nn.ReLU(),
            nn.Conv1d(32, num_classes, kernel_size=1, bias=True),
        )

    @property
    def receptive_field_frames(self) -> int:
        return 1 + sum((self.kernel_size - 1) * d for d in self.dilations)

    @property
    def receptive_field_sec(self) -> float:
        return self.receptive_field_frames * HOP_SEC

    def forward(self, x_bct: torch.Tensor) -> torch.Tensor:
        """Explicit (B, C_in, T) -> (B, 3, T) logits forward."""
        if x_bct.ndim != 3 or x_bct.shape[1] != self.in_channels:
            raise ValueError(f"Expected (B, {self.in_channels}, T), got {tuple(x_bct.shape)}")
        h = self.stem(x_bct)
        for blk in self.blocks:
            h = blk(h)
        return self.head(h)

    def forward_bt(self, x_btc: torch.Tensor) -> torch.Tensor:
        """Explicit (B, T, C_in) -> (B, T, 3) logits forward."""
        if x_btc.ndim != 3 or x_btc.shape[2] != self.in_channels:
            raise ValueError(f"Expected (B, T, {self.in_channels}), got {tuple(x_btc.shape)}")
        return self.forward(x_btc.transpose(1, 2)).transpose(1, 2)


def fold_batchnorm(model: NeuralVadTCN) -> NeuralVadTCNFolded:
    """Convert an eval NeuralVadTCN into an exact BN-free NeuralVadTCNFolded."""
    m = copy.deepcopy(model).cpu().eval()
    stem_conv = _fold_conv1d_bn(m.stem[0], m.stem[1])  # type: ignore[arg-type]
    folded_blocks: list[CausalDSBlockFolded] = []
    for blk in m.blocks:
        assert isinstance(blk, CausalDepthwiseSeparableBlock)
        folded_blocks.append(
            CausalDSBlockFolded(
                dw=_fold_conv1d_bn(blk.dw, blk.bn1),
                pw1=_fold_conv1d_bn(blk.pw1, blk.bn2),
                pw2=_fold_conv1d_bn(blk.pw2, blk.bn3),
                dilation=blk.dilation,
                kernel_size=blk.kernel_size,
            )
        )
    head1 = copy.deepcopy(m.head[0])  # type: ignore[arg-type]
    head2 = copy.deepcopy(m.head[2])  # type: ignore[arg-type]
    folded = NeuralVadTCNFolded(
        in_channels=m.in_channels,
        channels=m.channels,
        hidden_channels=m.hidden_channels,
        kernel_size=m.kernel_size,
        dilations=m.dilations,
        num_classes=m.num_classes,
        stem_conv=stem_conv,
        blocks=folded_blocks,
        head1=head1,
        head2=head2,
    )
    folded.eval()
    return folded


class StreamingNeuralVad:
    """Stateful per-hop streaming DS-TCN using folded weights and zero-initialized per-block rings.

    Exact 1-to-1 mirror of C++ hop-by-hop ring-buffer runtime (0-frame cold-start parity).
    """

    def __init__(self, model: NeuralVadTCN | NeuralVadTCNFolded) -> None:
        folded = model if isinstance(model, NeuralVadTCNFolded) else fold_batchnorm(model)
        self.folded = folded.cpu().eval()
        self.in_channels = folded.in_channels
        self.channels = folded.channels
        self.hidden_channels = folded.hidden_channels
        self.kernel_size = folded.kernel_size
        self.dilations = folded.dilations
        self.num_classes = folded.num_classes

        with torch.no_grad():
            self.stem_w = folded.stem_conv.weight.squeeze(-1).numpy().astype(np.float32, copy=True)  # (C, C_in)
            self.stem_b = folded.stem_conv.bias.numpy().astype(np.float32, copy=True)
            self.head1_w = folded.head1.weight.squeeze(-1).numpy().astype(np.float32, copy=True)
            self.head1_b = folded.head1.bias.numpy().astype(np.float32, copy=True)
            self.head2_w = folded.head2.weight.squeeze(-1).numpy().astype(np.float32, copy=True)
            self.head2_b = folded.head2.bias.numpy().astype(np.float32, copy=True)

            self.blk_params = []
            for blk in folded.blocks:
                self.blk_params.append(
                    {
                        "dilation": blk.dilation,
                        "left_pad": blk.left_pad,
                        "ring_len": blk.left_pad + 1,
                        # (C, K) reversed-ready? Keep k=0 oldest .. k=K-1 newest
                        "dw_w": blk.dw.weight.squeeze(1).numpy().astype(np.float32, copy=True),
                        "dw_b": blk.dw.bias.numpy().astype(np.float32, copy=True),
                        "pw1_w": blk.pw1.weight.squeeze(-1).numpy().astype(np.float32, copy=True),
                        "pw1_b": blk.pw1.bias.numpy().astype(np.float32, copy=True),
                        "pw2_w": blk.pw2.weight.squeeze(-1).numpy().astype(np.float32, copy=True),
                        "pw2_b": blk.pw2.bias.numpy().astype(np.float32, copy=True),
                    }
                )
        self.reset()

    def reset(self) -> None:
        self.rings = [
            np.zeros((self.channels, bp["ring_len"]), dtype=np.float32)
            for bp in self.blk_params
        ]
        self.ring_pos = [0 for _ in self.blk_params]
        self._chunk_tails = [
            torch.zeros((1, self.channels, bp["left_pad"]), dtype=torch.float32)
            for bp in self.blk_params
        ]

    def step(self, feat_t: np.ndarray) -> np.ndarray:
        """Process a single feature frame (C_in,) -> returns float32 probs (3,)."""
        h = self.stem_w @ feat_t + self.stem_b
        np.maximum(h, 0.0, out=h)

        k_sz = self.kernel_size
        for i, bp in enumerate(self.blk_params):
            ring = self.rings[i]
            pos = self.ring_pos[i]
            rlen = bp["ring_len"]
            dil = bp["dilation"]
            ring[:, pos] = h

            dw_w = bp["dw_w"]
            dw_acc = bp["dw_b"].copy()
            for k in range(k_sz):
                tap_idx = (pos - (k_sz - 1 - k) * dil) % rlen
                dw_acc += dw_w[:, k] * ring[:, tap_idx]

            self.ring_pos[i] = (pos + 1) % rlen

            mid = bp["pw1_w"] @ dw_acc + bp["pw1_b"]
            np.maximum(mid, 0.0, out=mid)
            h = h + (bp["pw2_w"] @ mid + bp["pw2_b"])

        h1 = self.head1_w @ h + self.head1_b
        np.maximum(h1, 0.0, out=h1)
        logits = self.head2_w @ h1 + self.head2_b
        return (1.0 / (1.0 + np.exp(-np.clip(logits, -40.0, 40.0)))).astype(np.float32)

    def process_chunk(self, feats_tc: np.ndarray) -> np.ndarray:
        """Exact stateful chunked streaming forward equivalent to sequential step() hops.

        Uses folded Conv1d + exact per-block left_pad tail continuity (no zero-feature prepending).
        """
        t_len = feats_tc.shape[0]
        if t_len == 0:
            return np.zeros((0, self.num_classes), dtype=np.float32)
        with torch.no_grad():
            xt = torch.from_numpy(feats_tc.T[None, :, :].astype(np.float32, copy=False))
            h = F.relu(self.folded.stem_conv(xt))
            for i, blk in enumerate(self.folded.blocks):
                lp = blk.left_pad
                h_cat = torch.cat([self._chunk_tails[i], h], dim=2)
                self._chunk_tails[i] = h_cat[:, :, -lp:].clone()
                d_out = blk.dw(h_cat)
                mid = F.relu(blk.pw1(d_out))
                h = h + blk.pw2(mid)
            logits = self.folded.head2(F.relu(self.folded.head1(h)))
            probs = torch.sigmoid(logits).squeeze(0).transpose(0, 1).numpy().astype(np.float32)
        return probs


def count_parameters(model: nn.Module, folded_bn: bool = True) -> int:
    """Count float32 parameters; with folded_bn=True, excludes BatchNorm stats folded at export."""
    if not folded_bn:
        return sum(p.numel() for p in model.parameters())
    total = 0
    for m in model.modules():
        if isinstance(m, nn.Conv1d):
            total += m.weight.numel()
            total += m.bias.numel() if m.bias is not None else m.out_channels
    return total


def estimate_macs_per_hop(model: nn.Module) -> int:
    """Exact Conv1d multiply-accumulate operations per 21.33 ms streaming hop (BN folded)."""
    macs = 0
    for m in model.modules():
        if isinstance(m, nn.Conv1d):
            macs += m.kernel_size[0] * (m.in_channels // m.groups) * m.out_channels
    return macs


def verify_causality_and_specs() -> dict[str, float | int | bool]:
    torch.manual_seed(0)
    model = NeuralVadTCN()
    # Initialize non-trivial BN stats to exercise fold_batchnorm thoroughly
    model.train()
    _ = model.forward_bt(torch.randn(4, 128, model.in_channels) * 2.5 + 0.7)
    model.eval()

    raw_params = count_parameters(model, folded_bn=False)
    folded = fold_batchnorm(model)
    folded_params = count_parameters(folded, folded_bn=False)
    assert folded_params == count_parameters(model, folded_bn=True)
    macs = estimate_macs_per_hop(folded)
    rf_frames = model.receptive_field_frames
    rf_sec = model.receptive_field_sec

    # 1. Causality check under future perturbation
    x1 = torch.randn(2, 160, model.in_channels)
    x2 = x1.clone()
    t_split = 95
    x2[:, t_split + 1 :, :] = torch.randn(2, 160 - t_split - 1, model.in_channels) * 50.0
    with torch.no_grad():
        y1 = model.forward_bt(x1)[:, : t_split + 1, :]
        y2 = model.forward_bt(x2)[:, : t_split + 1, :]
    causal_diff = float((y1 - y2).abs().max().item())
    assert causal_diff < 1e-6, f"Causality violated: diff={causal_diff}"

    # 2. Full 12 s scene parity (562 frames): forward_bt == folded.forward_bt == StreamingNeuralVad.step() from frame 0
    x_scene = torch.randn(1, 562, model.in_channels)
    with torch.no_grad():
        p_raw = torch.sigmoid(model.forward_bt(x_scene)).squeeze(0).numpy()
        p_fold = torch.sigmoid(folded.forward_bt(x_scene)).squeeze(0).numpy()
    fold_diff = float(np.max(np.abs(p_raw - p_fold)))
    assert fold_diff < 1e-5, f"Fold parity diff={fold_diff}"

    streamer = StreamingNeuralVad(folded)
    x_np = x_scene.squeeze(0).numpy()
    p_step = np.stack([streamer.step(x_np[t]) for t in range(len(x_np))], axis=0)
    step_diff = float(np.max(np.abs(p_raw - p_step)))
    assert step_diff < 1e-5, f"Streaming step vs forward_bt parity diff={step_diff}"

    streamer.reset()
    p_chunk = np.concatenate(
        [streamer.process_chunk(x_np[i : i + 100]) for i in range(0, len(x_np), 100)],
        axis=0,
    )
    chunk_diff = float(np.max(np.abs(p_raw - p_chunk)))
    assert chunk_diff < 1e-5, f"Streaming chunk vs forward_bt parity diff={chunk_diff}"

    # 3. Single-frame streaming latency (sequential step() hops)
    streamer.reset()
    for t in range(100):
        _ = streamer.step(x_np[t])
    n_bench = 2000
    t0 = time.perf_counter()
    for t in range(n_bench):
        _ = streamer.step(x_np[t % len(x_np)])
    single_hop_us = (time.perf_counter() - t0) * 1e6 / n_bench

    return {
        "in_channels": model.in_channels,
        "raw_params": raw_params,
        "folded_params": folded_params,
        "macs_per_hop": macs,
        "receptive_field_frames": rf_frames,
        "receptive_field_sec": rf_sec,
        "causal_max_diff": causal_diff,
        "fold_max_diff": fold_diff,
        "step_vs_batch_max_diff": step_diff,
        "chunk_vs_batch_max_diff": chunk_diff,
        "python_single_hop_us": round(single_hop_us, 2),
    }


if __name__ == "__main__":
    specs = verify_causality_and_specs()
    print("NeuralVadTCN specs & parity:", specs)
