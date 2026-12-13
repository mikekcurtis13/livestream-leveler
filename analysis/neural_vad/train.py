"""Train causal DS-TCN voice classifier under silence-frozen EMA normalization (Phase 2b).

Saves checkpoints and fitted training-set NormStats under:
  /Users/michaelcurtis/.gemini/antigravity/brain/81ec3e5e-8a73-49f3-997c-464152f7d578/scratch/neural_vad_data/checkpoints/
"""

from __future__ import annotations

import argparse
import json
import time

import numpy as np
import torch
import torch.nn as nn
from torch.utils.data import DataLoader, TensorDataset

from dataset import CKPT_DIR, build_or_load_split_cache, download_public_corpus
from features import NormMode, fit_norm_stats, normalize_features
from model import NeuralVadTCN, count_parameters, estimate_macs_per_hop, fold_batchnorm


def _binary_auroc_ap(y_true: np.ndarray, y_score: np.ndarray) -> tuple[float, float]:
    """Compute exact tie-safe ROC-AUC and Average Precision (PR-AUC) in pure NumPy."""
    pos = y_true > 0.5
    n_pos = int(np.sum(pos))
    n_neg = int(len(y_true) - n_pos)
    if n_pos == 0 or n_neg == 0:
        return 0.0, 0.0
    order = np.argsort(-y_score, kind="mergesort")
    y_sorted = pos[order].astype(np.float64)
    s_sorted = y_score[order]
    distinct = np.r_[np.nonzero(np.diff(s_sorted) != 0.0)[0], len(s_sorted) - 1]
    tp = np.cumsum(y_sorted)[distinct]
    fp = (1 + distinct).astype(np.float64) - tp
    tpr = np.r_[0.0, tp / n_pos]
    fpr = np.r_[0.0, fp / n_neg]
    auroc = float(np.trapezoid(tpr, fpr))
    rec = tp / n_pos
    prec = tp / np.maximum(tp + fp, 1e-12)
    delta_rec = np.diff(np.r_[0.0, rec])
    ap = float(np.sum(prec * delta_rec))
    return auroc, ap


def evaluate_predictions(
    probs: np.ndarray,
    labels: np.ndarray,
    active: np.ndarray,
    scenarios: list[str],
) -> dict[str, object]:
    """Evaluate active-frame metrics and hard-negative false-positive diagnostics."""
    names = ["speech", "singing", "applause"]
    flat_act = active.reshape(-1)
    p_act = probs.reshape(-1, 3)[flat_act]
    y_act = labels.reshape(-1, 3)[flat_act]

    per_class: dict[str, dict[str, float]] = {}
    f1s = []
    for c, name in enumerate(names):
        yt = y_act[:, c]
        yp = p_act[:, c]
        auroc, ap = _binary_auroc_ap(yt, yp)
        pred = yp >= 0.5
        true = yt >= 0.5
        tp = int(np.sum(pred & true))
        fp = int(np.sum(pred & ~true))
        fn = int(np.sum(~pred & true))
        prec = tp / max(tp + fp, 1)
        rec = tp / max(tp + fn, 1)
        f1 = 2 * prec * rec / max(prec + rec, 1e-12)
        f1s.append(f1)
        per_class[name] = {
            "roc_auc": round(auroc, 4),
            "pr_auc": round(ap, 4),
            "f1@0.5": round(f1, 4),
            "prec@0.5": round(prec, 4),
            "rec@0.5": round(rec, 4),
            "pos_rate": round(float(np.mean(true)), 4),
        }

    by_scen: dict[str, list[int]] = {}
    for i, sc in enumerate(scenarios):
        by_scen.setdefault(sc, []).append(i)

    scen_stats: dict[str, dict[str, float]] = {}
    for sc, idxs in sorted(by_scen.items()):
        m = active[idxs]
        if not np.any(m):
            continue
        ps = probs[idxs][m]
        ys = labels[idxs][m]
        scen_stats[sc] = {
            "n_scenes": len(idxs),
            "mean_p_speech": round(float(np.mean(ps[:, 0])), 4),
            "mean_p_singing": round(float(np.mean(ps[:, 1])), 4),
            "mean_p_applause": round(float(np.mean(ps[:, 2])), 4),
            "speech_gt0.5": round(float(np.mean(ps[:, 0] >= 0.5)), 4),
            "true_speech": round(float(np.mean(ys[:, 0])), 4),
            "true_singing": round(float(np.mean(ys[:, 1])), 4),
        }

    hn_speech_scens = [
        "inst_guitar", "inst_sax_brass_quintet", "inst_band_or_pad",
        "inst_flute_winds", "inst_piano", "ambient_nonvoice",
        "singing_over_bed", "choir_over_bed", "singing_articulated_over_bed",
    ]
    hn_vals = [float(scen_stats[s]["mean_p_speech"]) for s in hn_speech_scens if s in scen_stats]
    hard_neg_sp = float(np.mean(hn_vals)) if hn_vals else 0.0

    app_neg_scens = ["speech_dry_or_trans", "speech_over_bed", "ambient_nonvoice", "inst_band_or_pad"]
    app_vals = [float(scen_stats[s]["mean_p_applause"]) for s in app_neg_scens if s in scen_stats]
    nat_app_fp = float(np.mean(app_vals)) if app_vals else 0.0

    macro_f1 = float(np.mean(f1s))
    sel_score = macro_f1 - 0.35 * hard_neg_sp - 0.15 * nat_app_fp

    return {
        "macro_f1": round(macro_f1, 4),
        "hard_neg_speech_fp": round(hard_neg_sp, 4),
        "nat_applause_fp": round(nat_app_fp, 4),
        "selection_score": round(sel_score, 4),
        "per_class": per_class,
        "by_scenario": scen_stats,
    }


def train_one_mode(
    mode: NormMode,
    train_raws: list[dict[str, np.ndarray]],
    train_labels: np.ndarray,
    val_raws: list[dict[str, np.ndarray]],
    val_labels: np.ndarray,
    val_scenarios: list[str],
    epochs: int = 40,
    batch_size: int = 32,
    lr: float = 2.5e-3,
    seed: int = 42,
) -> dict[str, object]:
    torch.manual_seed(seed)
    np.random.seed(seed)

    t0 = time.time()
    print(f"\n[train:{mode}] Fitting training-set normalization stats...", flush=True)
    stats = fit_norm_stats(train_raws, mode)
    CKPT_DIR.mkdir(parents=True, exist_ok=True)
    stats_path = CKPT_DIR / f"norm_{mode}.json"
    stats.save(stats_path)

    x_train = np.stack([normalize_features(r, stats, include_ms=True) for r in train_raws], axis=0)
    x_val = np.stack([normalize_features(r, stats, include_ms=True) for r in val_raws], axis=0)
    act_train = np.stack([r["active"] for r in train_raws], axis=0)
    act_val = np.stack([r["active"] for r in val_raws], axis=0)

    # Mask inactive/below-gate frames strictly to 0.0 loss weight
    w_train = act_train.astype(np.float32)

    y_act = train_labels[act_train]
    pos_counts = np.sum(y_act > 0.5, axis=0).astype(np.float64)
    neg_counts = len(y_act) - pos_counts
    pos_w = np.clip(np.sqrt(neg_counts / np.maximum(pos_counts, 1.0)), 1.0, 2.0).astype(np.float32)
    pos_w[0] = 1.0
    pos_w[1] = min(float(pos_w[1]), 1.6)
    pos_w[2] = min(float(pos_w[2]), 1.25)
    print(f"[train:{mode}] pos_weight={np.round(pos_w, 3).tolist()} x_train={x_train.shape}", flush=True)

    device = torch.device("mps" if torch.backends.mps.is_available() else "cpu")
    print(f"[train:{mode}] Using device={device}", flush=True)

    ds_tr = TensorDataset(
        torch.from_numpy(x_train),
        torch.from_numpy(train_labels),
        torch.from_numpy(w_train),
    )
    dl_tr = DataLoader(ds_tr, batch_size=batch_size, shuffle=True, drop_last=False)

    model = NeuralVadTCN(in_channels=x_train.shape[-1]).to(device)
    opt = torch.optim.AdamW(model.parameters(), lr=lr, weight_decay=1e-4)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=epochs, eta_min=1e-4)
    pos_w_t = torch.from_numpy(pos_w).to(device)
    bce = nn.BCEWithLogitsLoss(pos_weight=pos_w_t, reduction="none")

    x_val_t = torch.from_numpy(x_val).to(device)

    best_score = -1e9
    best_metrics: dict[str, object] = {}
    ckpt_path = CKPT_DIR / f"model_{mode}.pt"

    for ep in range(1, epochs + 1):
        model.train()
        tot_loss = 0.0
        n_items = 0
        for xb, yb, wb in dl_tr:
            xb = xb.to(device)
            yb = yb.to(device)
            wb = wb.to(device)
            opt.zero_grad(set_to_none=True)
            logits = model.forward_bt(xb)
            loss_raw = bce(logits, yb).mean(dim=-1)  # (B, T)
            loss = (loss_raw * wb).sum() / torch.clamp(wb.sum(), min=1.0)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 2.0)
            opt.step()
            tot_loss += float(loss.item()) * len(xb)
            n_items += len(xb)
        sched.step()

        if ep % 5 == 0 or ep == epochs:
            model.eval()
            with torch.no_grad():
                val_probs = torch.sigmoid(model.forward_bt(x_val_t)).cpu().numpy()
            metrics = evaluate_predictions(val_probs, val_labels, act_val, val_scenarios)
            pc = metrics["per_class"]
            sel = float(metrics["selection_score"])
            print(
                f"  ep {ep:02d}/{epochs} loss={tot_loss/n_items:.4f} "
                f"sel={sel:.4f} macroF1={metrics['macro_f1']:.4f} "
                f"hnSP={metrics['hard_neg_speech_fp']:.3f} natAP={metrics['nat_applause_fp']:.3f} | "
                f"sp(F1={pc['speech']['f1@0.5']:.3f},AP={pc['speech']['pr_auc']:.3f}) "
                f"sg(F1={pc['singing']['f1@0.5']:.3f},AP={pc['singing']['pr_auc']:.3f}) "
                f"ap(F1={pc['applause']['f1@0.5']:.3f},AP={pc['applause']['pr_auc']:.3f})",
                flush=True,
            )
            if sel > best_score:
                best_score = sel
                best_metrics = metrics
                folded = fold_batchnorm(model)
                torch.save(
                    {
                        "mode": mode,
                        "in_channels": x_train.shape[-1],
                        "channels": model.channels,
                        "hidden_channels": model.hidden_channels,
                        "kernel_size": model.kernel_size,
                        "dilations": model.dilations,
                        "num_classes": model.num_classes,
                        "state_dict": model.state_dict(),
                        "folded_state_dict": folded.state_dict(),
                        "folded_params": count_parameters(folded, folded_bn=False),
                        "macs_per_hop": estimate_macs_per_hop(folded),
                        "receptive_field_sec": model.receptive_field_sec,
                    },
                    ckpt_path,
                )

    best_metrics["train_time_s"] = round(time.time() - t0, 2)
    (CKPT_DIR / f"val_metrics_{mode}.json").write_text(json.dumps(best_metrics, indent=2))
    print(f"[train:{mode}] Saved best checkpoint -> {ckpt_path} (sel={best_score:.4f})", flush=True)
    return best_metrics


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--modes", nargs="+", default=["ema"], choices=["ema", "fixed"])
    ap.add_argument("--train-scenes", type=int, default=2200)
    ap.add_argument("--val-scenes", type=int, default=440)
    ap.add_argument("--epochs", type=int, default=40)
    ap.add_argument("--force-regen", action="store_true")
    args = ap.parse_args()

    manifest = download_public_corpus()
    train_raws, train_labels, _ = build_or_load_split_cache(
        manifest, "train", n_scenes=args.train_scenes, seed=42, force=args.force_regen
    )
    val_raws, val_labels, val_scenarios = build_or_load_split_cache(
        manifest, "val", n_scenes=args.val_scenes, seed=1337, force=args.force_regen
    )

    for mode in args.modes:
        train_one_mode(
            mode=mode,
            train_raws=train_raws,
            train_labels=train_labels,
            val_raws=val_raws,
            val_labels=val_labels,
            val_scenarios=val_scenarios,
            epochs=args.epochs,
        )


if __name__ == "__main__":
    main()
