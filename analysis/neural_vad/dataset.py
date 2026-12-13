"""Commercial-safe public + proprietary-owned corpus builder & multi-label mixer.

Stores all downloaded raw audio, sliced owned stems, and generated train/val feature
caches OUTSIDE the git repository under:
  /Users/michaelcurtis/.gemini/antigravity/brain/81ec3e5e-8a73-49f3-997c-464152f7d578/scratch/neural_vad_data/

STRICT CORPUS & VALIDATION POLICY (Phase 3b, manifest_v5.json):
  1. Zero CC-BY-NC, Zero CC-BY-SA / ShareAlike, Zero Sampling+, Zero copyrighted public excerpts:
     - ltuncay/chime-librispeech (CC-BY-4.0, https://openslr.org/12/) — speaker-disjoint splits
     - ltuncay/chime-fsd50k (per-clip verified CC0 / CC-BY-3.0, 44.1 kHz) — official dev/eval
     - ltuncay/chime-vocalset (CC-BY-4.0, 44.1 kHz, 20 singers) — official singer-disjoint split
     - ltuncay/chime-guitarset (CC-BY-4.0, 44.1 kHz, 6 players) — performer-disjoint (00-03 vs 04-05)
     - dronefreak/TinySOL (CC-BY-4.0, 44.1 kHz, Sax/Brass/Flute/Strings) — fold-disjoint (0-3 vs 4)
  2. Proprietary copyright-owned studio stems (split="train" ONLY — validation stays 100% public &
     speaker/source-disjoint; zero leakage into val or held-out eval captures):
     - Ghosts (dry unprocessed mic vocals: Kevin v3, Harmony Vox 2.1, Harmony Vox 2.2)
     - Storm Tamer (wet post-EQ/comp/reverb vocals: LV Elle, LV Taylor + 17 worship instrument stems)

Supplemented with 48 kHz programmatic synthesis for chorused worship pads, Hammond organ,
concert piano, band grooves, solo flute, plucked/wah guitar negatives, consonant-articulated
singing phrases, and longer legato/vibrato saxophone/brass phrases.
"""

from __future__ import annotations

import io
import json
import math
import urllib.parse
import urllib.request
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from typing import Any

import numpy as np
import soundfile as sf
from huggingface_hub import hf_hub_download, hf_hub_url
from scipy import signal

from features import HOP_SIZE, SAMPLE_RATE, extract_raw_frames

DATA_ROOT = Path(
    "/Users/michaelcurtis/.gemini/antigravity/brain/"
    "81ec3e5e-8a73-49f3-997c-464152f7d578/scratch/neural_vad_data"
)
RAW_DIR = DATA_ROOT / "raw"
OWNED_DIR = RAW_DIR / "owned_stems"
MIX_DIR = DATA_ROOT / "mixtures"
CKPT_DIR = DATA_ROOT / "checkpoints"

GHOSTS_DIR = Path("/Users/michaelcurtis/Local Audio Projects/Good Endeavor_Local/Ghosts/Assets/Tuned, Not Timed")
STORM_TAMER_DIR = Path(
    "/Users/michaelcurtis/Library/CloudStorage/"
    "GoogleDrive-michael@producedbymkc.com/My Drive/04 Archives/Project Archive/"
    "Storm Tamer_GPC Studio/Deliverables/Storm Tamer_Stems"
)

GHOSTS_VOCAL_SPECS = [
    ("kevin_v3", "Kevin v3_Tune_Pre Time.wav", "owned_dry_lead"),
    ("harm_2_1", "Harmony Vox 2.1_Tune_Pre Time.wav", "owned_dry_harm"),
    ("harm_2_2", "Harmony Vox 2.2_Tune_Pre Time.wav", "owned_dry_harm"),
]

STORM_TAMER_VOCAL_SPECS = [
    ("lv_elle", "LV Elle_Storm Tamer.wav", "owned_wet_lead"),
    ("lv_taylor", "LV Taylor_Storm Tamer.wav", "owned_wet_harm"),
]

STORM_TAMER_INST_SPECS = [
    ("sy_pads", "SY Pads_Storm Tamer.wav", "owned_pad"),
    ("sy_plucks", "SY Plucks_Storm Tamer.wav", "owned_pad"),
    ("ky_nord", "KY Nord Piano_Storm Tamer.wav", "owned_piano"),
    ("ky_verby", "KY Verby Octave Piano_Storm Tamer.wav", "owned_piano"),
    ("ky_delay", "KY Delay Backbeat Piano_Storm Tamer.wav", "owned_piano"),
    ("el_palm", "EL Palm Mute V2_Storm Tamer.wav", "owned_egtr"),
    ("el_swells_v1", "EL Swells V1+Tape Swim BR_Storm Tamer.wav", "owned_egtr"),
    ("el_swells_v2", "EL Swells V2_Storm Tamer.wav", "owned_egtr"),
    ("el_spacey", "EL Spacey V1_Storm Tamer.wav", "owned_egtr"),
    ("el_bridge", "EL 8ths Picky Bridge_Storm Tamer.wav", "owned_egtr"),
    ("el_e1", "EL e1 Lead_Storm Tamer.wav", "owned_egtr"),
    ("el_e2", "EL e2 10ths_Storm Tamer.wav", "owned_egtr"),
    ("dr_drums", "DR Drums_Storm Tamer.wav", "owned_rhythm"),
    ("ba_j_bass", "BA J Bass_Storm Tamer.wav", "owned_rhythm"),
    ("ba_arp_bass", "BA Arp 80's Bass_Storm Tamer.wav", "owned_rhythm"),
    ("pr_shakers", "PR Shakers_Storm Tamer.wav", "owned_rhythm"),
    ("pr_tambo", "PR Tambo_Storm Tamer.wav", "owned_rhythm"),
]

COMMERCIAL_LICENSES = {
    "http://creativecommons.org/publicdomain/zero/1.0/",
    "https://creativecommons.org/publicdomain/zero/1.0/",
    "http://creativecommons.org/licenses/by/3.0/",
    "https://creativecommons.org/licenses/by/3.0/",
    "http://creativecommons.org/licenses/by/4.0/",
    "https://creativecommons.org/licenses/by/4.0/",
}


def _fetch_json(url: str, timeout: int = 45, retries: int = 4) -> dict[str, Any]:
    last_err: Exception | None = None
    for attempt in range(retries):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                return json.loads(resp.read())
        except Exception as e:
            last_err = e
            import time
            time.sleep(1.5 * (attempt + 1))
    raise RuntimeError(f"Failed fetching {url}: {last_err}")


def _download_audio_48k(
    src_url: str,
    out_wav: Path,
    byte_range: tuple[int, int] | None = None,
    timeout: int = 45,
    retries: int = 4,
) -> bool:
    if out_wav.exists() and out_wav.stat().st_size > 1000:
        return True
    import time
    for attempt in range(retries):
        try:
            headers = {"User-Agent": "Mozilla/5.0"}
            if byte_range is not None:
                off, length = byte_range
                headers["Range"] = f"bytes={off}-{off + length - 1}"
            req = urllib.request.Request(src_url, headers=headers)
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                raw_bytes = resp.read()
            x, sr = sf.read(io.BytesIO(raw_bytes), dtype="float32", always_2d=True)
            if len(x) == 0:
                return False
            mono = np.mean(x, axis=1)
            if sr != SAMPLE_RATE:
                g = math.gcd(int(sr), SAMPLE_RATE)
                mono = signal.resample_poly(mono, SAMPLE_RATE // g, int(sr) // g).astype(np.float32)
            out_wav.parent.mkdir(parents=True, exist_ok=True)
            sf.write(str(out_wav), mono, SAMPLE_RATE, subtype="PCM_16")
            return True
        except Exception:
            time.sleep(1.0 * (attempt + 1))
    return False


def _parallel_download(jobs: list[tuple[str, Path, tuple[int, int] | None]], max_workers: int = 12) -> int:
    ok = 0
    done = 0
    total = len(jobs)
    with ThreadPoolExecutor(max_workers=max_workers) as ex:
        futs = {ex.submit(_download_audio_48k, url, path, br): path for url, path, br in jobs}
        for fut in as_completed(futs):
            done += 1
            if fut.result():
                ok += 1
            if done % 200 == 0 or done == total:
                print(f"  downloaded {ok}/{done} (total {total})", flush=True)
    return ok


def _ensure_public_v4_manifest(force: bool = False) -> dict[str, Any]:
    """Download/load compact commercial-safe (CC0/CC-BY), disjoint public audio manifest_v4.json."""
    RAW_DIR.mkdir(parents=True, exist_ok=True)
    manifest_path = RAW_DIR / "manifest_v4.json"
    if manifest_path.exists() and not force:
        manifest = json.loads(manifest_path.read_text())
        if manifest.get("version") == 4:
            return manifest

    manifest: dict[str, Any] = {"version": 4, "commercial_only": True, "sources": {}, "items": []}
    jobs: list[tuple[str, Path, tuple[int, int] | None]] = []
    items: list[dict[str, Any]] = []

    def add_item(
        url: str,
        rel_path: str,
        cls: str,
        split: str,
        group_id: str,
        license_url: str,
        provenance_url: str,
        meta: str = "",
        byte_range: tuple[int, int] | None = None,
    ) -> None:
        if license_url not in COMMERCIAL_LICENSES:
            raise ValueError(f"Non-commercial/unverified license rejected: {license_url}")
        p = RAW_DIR / rel_path
        jobs.append((url, p, byte_range))
        items.append(
            {
                "path": str(p),
                "cls": cls,
                "split": split,
                "group": group_id,
                "license_url": license_url,
                "provenance_url": provenance_url,
                "meta": meta,
            }
        )

    # 1. LibriSpeech (CC-BY-4.0, speaker-disjoint train vs validation/test)
    print("[dataset] Indexing chime-librispeech (CC-BY-4.0 clean speech, speaker-disjoint)...", flush=True)
    p_ls = hf_hub_download("ltuncay/chime-librispeech", "manifest.jsonl", repo_type="dataset")
    ls_by_spk_split: dict[tuple[str, str], list[dict[str, Any]]] = {}
    for line in open(p_ls):
        r = json.loads(line)
        lu = str(r.get("metadata", {}).get("license_url", ""))
        if lu not in COMMERCIAL_LICENSES:
            continue
        sp = "val" if r.get("split") in ("validation", "test", "val") else "train"
        dur = r["audio"]["frames"] / max(r["audio"]["sample_rate"], 1)
        if dur < 2.0 or dur > 14.0:
            continue
        grp = str(r.get("metadata", {}).get("group", ""))
        ls_by_spk_split.setdefault((sp, grp), []).append(r)

    ls_counts = {"train": 0, "val": 0}
    train_spks: set[str] = set()
    val_spks: set[str] = set()
    for sp, cap_spks, per_spk in [("train", 75, 3), ("val", 25, 3)]:
        spk_list = sorted(g for (s, g) in ls_by_spk_split if s == sp)
        step = max(1, len(spk_list) // cap_spks)
        chosen = spk_list[::step][:cap_spks]
        for grp in chosen:
            if sp == "train":
                train_spks.add(grp)
            else:
                val_spks.add(grp)
            rows_u = ls_by_spk_split[(sp, grp)]
            for r in rows_u[:per_spk]:
                u = hf_hub_url("ltuncay/chime-librispeech", r["shard"], repo_type="dataset")
                br = (int(r["audio_offset"]), int(r["audio"]["stored_bytes"]))
                lu = str(r["metadata"]["license_url"])
                add_item(
                    u,
                    f"librispeech/{sp}/{r['key']}.wav",
                    "speech",
                    sp,
                    grp,
                    lu,
                    "https://openslr.org/12/",
                    meta="librispeech",
                    byte_range=br,
                )
                ls_counts[sp] += 1
    assert train_spks.isdisjoint(val_spks), "LibriSpeech speaker leakage across splits!"
    manifest["sources"]["librispeech"] = {
        "license": "CC-BY-4.0",
        "license_url": "https://creativecommons.org/licenses/by/4.0/",
        "provenance_url": "https://huggingface.co/datasets/ltuncay/chime-librispeech",
        "sr": 16000,
        **ls_counts,
    }

    # 2. FSD50K strictly filtered per-clip to CC0 / CC-BY-3.0 (44.1 kHz, official dev/eval split)
    print("[dataset] Indexing chime-fsd50k (strictly CC0 / CC-BY-3.0 clips only)...", flush=True)
    p_fsd = hf_hub_download("ltuncay/chime-fsd50k", "manifest.jsonl", repo_type="dataset")
    speech_lbls = {
        "Speech", "Male_speech_and_man_speaking", "Female_speech_and_woman_speaking",
        "Child_speech_and_kid_speaking", "Conversation",
    }
    sing_lbls = {"Singing", "Female_singing", "Male_singing"}
    voice_bad = speech_lbls | sing_lbls | {"Whispering", "Laughter", "Screaming"}
    inst_bad = voice_bad | {"Applause", "Cheering", "Clapping", "Crowd", "Chatter"}
    amb_tags = {
        "Paper", "Tearing", "Rustling_leaves", "Wind", "Rain", "Water", "Stream",
        "Waves_and_surf", "Crowd", "Hubbub_and_speech_noise_and_speech_babble",
        "Chatter", "Pink_noise", "White_noise", "Bell", "Church_bell",
    }
    fsd_caps = {
        ("speech", "train"): 220, ("speech", "val"): 70,
        ("speech_whisper", "train"): 75, ("speech_whisper", "val"): 35,
        ("singing", "train"): 170, ("singing", "val"): 60,
        ("applause", "train"): 180, ("applause", "val"): 50,
        ("amb_nat_noise", "train"): 160, ("amb_nat_noise", "val"): 50,
        ("inst_guitar", "train"): 180, ("inst_guitar", "val"): 50,
        ("inst_brass", "train"): 130, ("inst_brass", "val"): 40,
        ("inst_wind", "train"): 110, ("inst_wind", "val"): 35,
        ("inst_bowed", "train"): 90, ("inst_bowed", "val"): 30,
        ("inst_organ", "train"): 80, ("inst_organ", "val"): 25,
        ("inst_piano", "train"): 90, ("inst_piano", "val"): 25,
        ("inst_drums", "train"): 80, ("inst_drums", "val"): 25,
    }
    fsd_counts: dict[tuple[str, str], int] = {k: 0 for k in fsd_caps}
    skipped_nc = 0
    for line in open(p_fsd):
        r = json.loads(line)
        lu = str(r.get("metadata", {}).get("license_url", ""))
        if lu not in COMMERCIAL_LICENSES:
            skipped_nc += 1
            continue
        sp = "val" if r.get("split") in ("test", "eval", "val") else "train"
        dur = r["audio"]["frames"] / max(r["audio"]["sample_rate"], 1)
        if dur < 1.0 or dur > 14.0:
            continue
        lbls = set(r.get("metadata", {}).get("targets", {}).get("labels", []))
        cls_out = None
        if "Whispering" in lbls and not (lbls & (sing_lbls | {"Music", "Applause", "Cheering", "Clapping", "Crowd", "Musical_instrument"})):
            cls_out = "speech_whisper"
        elif (lbls & speech_lbls) and not (lbls & (sing_lbls | {"Music", "Applause", "Cheering", "Clapping", "Crowd", "Musical_instrument", "Laughter"})):
            cls_out = "speech"
        elif (lbls & {"Applause", "Cheering", "Clapping"}) and not (lbls & (voice_bad | {"Music", "Musical_instrument"})):
            cls_out = "applause"
        elif (lbls & sing_lbls) and not (lbls & (speech_lbls | {"Whispering", "Applause", "Cheering", "Clapping", "Crowd", "Music", "Musical_instrument"})):
            # Strictly unaccompanied singing clips only
            cls_out = "singing"
        elif (lbls & {"Guitar", "Acoustic_guitar", "Electric_guitar"}) and not (lbls & inst_bad):
            cls_out = "inst_guitar"
        elif (lbls & {"Brass_instrument", "Trumpet"}) and not (lbls & inst_bad):
            cls_out = "inst_brass"
        elif (lbls & {"Wind_instrument_and_woodwind_instrument", "Harmonica"}) and not (lbls & inst_bad):
            cls_out = "inst_wind"
        elif "Bowed_string_instrument" in lbls and not (lbls & inst_bad):
            cls_out = "inst_bowed"
        elif (lbls & {"Organ", "Accordion"}) and not (lbls & inst_bad):
            cls_out = "inst_organ"
        elif "Piano" in lbls and not (lbls & inst_bad):
            cls_out = "inst_piano"
        elif (lbls & {"Drum_kit", "Drum", "Snare_drum", "Bass_drum"}) and not (lbls & (inst_bad | {"Guitar", "Piano", "Brass_instrument"})):
            cls_out = "inst_drums"
        elif (lbls & amb_tags) and not (lbls & (voice_bad | {"Music", "Musical_instrument", "Applause", "Cheering", "Clapping"})):
            cls_out = "amb_nat_noise"
        if cls_out is None:
            continue
        key = (cls_out, sp)
        if fsd_counts[key] >= fsd_caps[key]:
            continue
        fsd_counts[key] += 1
        u = hf_hub_url("ltuncay/chime-fsd50k", r["shard"], repo_type="dataset")
        br = (int(r["audio_offset"]), int(r["audio"]["stored_bytes"]))
        grp = str(r.get("metadata", {}).get("group", r["key"]))
        src_id = str(r.get("metadata", {}).get("groups", {}).get("source", "")).replace("freesound:", "")
        prov = f"https://freesound.org/s/{src_id}/" if src_id else "https://huggingface.co/datasets/ltuncay/chime-fsd50k"
        add_item(u, f"fsd50k/{sp}/{cls_out}_{r['key']}.wav", cls_out, sp, grp, lu, prov, ",".join(sorted(lbls)), byte_range=br)
    manifest["sources"]["fsd50k"] = {
        "license": "CC0-1.0 / CC-BY-3.0 (filtered per-clip; NC/Sampling+ dropped)",
        "license_url": "https://creativecommons.org/licenses/by/3.0/",
        "provenance_url": "https://huggingface.co/datasets/ltuncay/chime-fsd50k",
        "skipped_non_commercial": skipped_nc,
        "sr": 44100,
        "counts": {f"{k[0]}_{k[1]}": v for k, v in fsd_counts.items()},
    }

    # 3. VocalSet (CC-BY-4.0, 44.1 kHz, official singer-disjoint split)
    print("[dataset] Indexing chime-vocalset (CC-BY-4.0, 44.1 kHz singing)...", flush=True)
    p_vs = hf_hub_download("ltuncay/chime-vocalset", "manifest.jsonl", repo_type="dataset")
    vs_counts = {"train": 0, "val": 0}
    by_singer: dict[str, list[dict[str, Any]]] = {}
    for line in open(p_vs):
        r = json.loads(line)
        singer = str(r.get("metadata", {}).get("singer", "unk"))
        by_singer.setdefault(singer, []).append(r)
    for singer, rows_s in sorted(by_singer.items()):
        step = max(1, len(rows_s) // 10)
        for r in rows_s[::step][:10]:
            sp = "val" if r.get("split") in ("test", "eval", "val") else "train"
            u = hf_hub_url("ltuncay/chime-vocalset", r["shard"], repo_type="dataset")
            br = (int(r["audio_offset"]), int(r["audio"]["stored_bytes"]))
            tech = r.get("metadata", {}).get("targets", {}).get("technique", "")
            add_item(
                u,
                f"vocalset/{sp}/{singer}_{r['key']}.wav",
                "singing",
                sp,
                f"vs:{singer}",
                "https://creativecommons.org/licenses/by/4.0/",
                "https://huggingface.co/datasets/ltuncay/chime-vocalset",
                tech,
                byte_range=br,
            )
            vs_counts[sp] += 1
    manifest["sources"]["vocalset"] = {
        "license": "CC-BY-4.0",
        "license_url": "https://creativecommons.org/licenses/by/4.0/",
        "provenance_url": "https://huggingface.co/datasets/ltuncay/chime-vocalset",
        "sr": 44100,
        **vs_counts,
    }

    # 4. GuitarSet (CC-BY-4.0, 44.1 kHz, performer-disjoint 00-03 train / 04-05 val)
    print("[dataset] Indexing chime-guitarset (CC-BY-4.0, 44.1 kHz acoustic guitar)...", flush=True)
    p_gs = hf_hub_download("ltuncay/chime-guitarset", "manifest.jsonl", repo_type="dataset")
    gs_counts = {"train": 0, "val": 0}
    by_gs_perf: dict[str, list[dict[str, Any]]] = {}
    for line in open(p_gs):
        r = json.loads(line)
        orig = str(r.get("metadata", {}).get("original_relative_path", ""))
        if "_mic." not in orig and "_mix." not in orig:
            continue
        grp = str(r.get("metadata", {}).get("group", "gs:00"))
        by_gs_perf.setdefault(grp, []).append(r)
    for grp, rows_g in sorted(by_gs_perf.items()):
        perf = grp.split(":")[-1]
        sp = "val" if perf in ("04", "05") else "train"
        step = max(1, len(rows_g) // 24)
        for r in rows_g[::step][:24]:
            u = hf_hub_url("ltuncay/chime-guitarset", r["shard"], repo_type="dataset")
            br = (int(r["audio_offset"]), int(r["audio"]["stored_bytes"]))
            add_item(
                u,
                f"guitarset/{sp}/{perf}_{r['key']}.wav",
                "inst_guitar",
                sp,
                grp,
                "https://creativecommons.org/licenses/by/4.0/",
                "https://huggingface.co/datasets/ltuncay/chime-guitarset",
                "guitar",
                byte_range=br,
            )
            gs_counts[sp] += 1
    manifest["sources"]["guitarset"] = {
        "license": "CC-BY-4.0",
        "license_url": "https://creativecommons.org/licenses/by/4.0/",
        "provenance_url": "https://huggingface.co/datasets/ltuncay/chime-guitarset",
        "sr": 44100,
        **gs_counts,
    }

    # 5. TinySOL (CC-BY-4.0, 44.1 kHz, fold-disjoint 0-3 train / 4 val)
    print("[dataset] Indexing TinySOL (CC-BY-4.0, 44.1 kHz sax/flute/brass/strings)...", flush=True)
    import time
    seen_ts: set[str] = set()
    ts_counts = {"train": 0, "val": 0}
    for q, sub_cls in [
        ("Alto Saxophone", "sax"),
        ("Flute", "flute"),
        ("French Horn", "brass"),
        ("Trumpet", "brass"),
        ("Violin", "bowed"),
        ("Violoncello", "bowed"),
    ]:
        time.sleep(1.2)
        enc = urllib.parse.quote(q)
        url = (
            "https://datasets-server.huggingface.co/search"
            f"?dataset=dronefreak/TinySOL&config=default&split=train&query={enc}&offset=0&length=45"
        )
        try:
            d = _fetch_json(url)
        except Exception as e:
            print(f"  TinySOL query {q} skipped ({e})", flush=True)
            continue
        for r in d["rows"]:
            row = r["row"]
            p_key = row["path"]
            if p_key in seen_ts:
                continue
            seen_ts.add(p_key)
            fold = int(row["fold"])
            sp = "val" if fold == 4 else "train"
            src = row["audio"][0]["src"]
            fname = p_key.replace("/", "_")
            add_item(
                src,
                f"tinysol/{sp}/{sub_cls}_{fname}",
                f"inst_{sub_cls}",
                sp,
                f"ts:{fold}",
                "https://creativecommons.org/licenses/by/4.0/",
                "https://huggingface.co/datasets/dronefreak/TinySOL",
                row["instrument"],
            )
            ts_counts[sp] += 1
    manifest["sources"]["tinysol"] = {
        "license": "CC-BY-4.0",
        "license_url": "https://creativecommons.org/licenses/by/4.0/",
        "provenance_url": "https://huggingface.co/datasets/dronefreak/TinySOL",
        "sr": 44100,
        **ts_counts,
    }

    print(f"[dataset] Downloading/verifying {len(jobs)} commercial-safe audio clips...", flush=True)
    ok_n = _parallel_download(jobs, max_workers=12)
    print(f"[dataset] Downloaded/verified {ok_n}/{len(jobs)} clips.", flush=True)

    manifest["items"] = [it for it in items if Path(it["path"]).exists() and Path(it["path"]).stat().st_size > 1000]
    manifest_path.write_text(json.dumps(manifest, indent=2))
    return manifest


def _read_stereo_48k(wav_path: Path) -> np.ndarray:
    x, sr = sf.read(str(wav_path), dtype="float32", always_2d=True)
    if x.shape[1] == 1:
        x = np.column_stack([x[:, 0], x[:, 0]])
    elif x.shape[1] > 2:
        x = x[:, :2]
    if sr != SAMPLE_RATE:
        g = math.gcd(int(sr), SAMPLE_RATE)
        up, dn = SAMPLE_RATE // g, int(sr) // g
        l = signal.resample_poly(x[:, 0], up, dn).astype(np.float32)
        r = signal.resample_poly(x[:, 1], up, dn).astype(np.float32)
        x = np.column_stack([l, r])
    return np.ascontiguousarray(x, dtype=np.float32)


def _active_win_db(x_st: np.ndarray, win_sec: float = 0.25) -> np.ndarray:
    nw = max(1, int(round(win_sec * SAMPLE_RATE)))
    n_wins = len(x_st) // nw
    if n_wins == 0:
        return np.zeros((0,), dtype=np.float32)
    trimmed = x_st[: n_wins * nw].reshape(n_wins, nw, 2)
    rms_lr = np.sqrt(np.mean(trimmed.astype(np.float64) ** 2, axis=1) + 1e-18)
    max_rms = np.max(rms_lr, axis=1)
    return (20.0 * np.log10(np.maximum(max_rms, 1e-9))).astype(np.float32)


def _compute_stem_thr_db(win_db: np.ndarray, mode: str) -> float:
    valid = win_db[win_db > -85.0]
    if len(valid) < 4:
        return 0.0  # signal empty track
    ref_db = float(np.percentile(valid, 95))
    if mode == "dry_vocal":
        return max(-52.0, ref_db - 15.0)
    if mode == "wet_vocal":
        return max(-56.0, ref_db - 16.0)
    return max(-72.0, ref_db - 18.0)


def _find_active_spans(
    win_db: np.ndarray,
    thr_db: float,
    total_samples: int,
    win_sec: float = 0.25,
    max_gap_wins: int = 2,
    min_len_s: float = 2.8,
    max_len_s: float = 10.0,
    target_split_s: float = 7.5,
) -> list[tuple[int, int]]:
    if thr_db >= -1.0 or len(win_db) == 0:
        return []
    mask = (win_db >= thr_db).copy()
    # Bridge brief pauses between adjacent active windows
    n_w = len(mask)
    i = 0
    while i < n_w:
        if mask[i]:
            j = i + 1
            while j < n_w and not mask[j] and (j - i - 1) <= max_gap_wins:
                j += 1
            if j < n_w and mask[j] and (j - i - 1) > 0:
                mask[i:j] = True
            i = j
        else:
            i += 1

    spans: list[tuple[int, int]] = []
    nw = int(round(win_sec * SAMPLE_RATE))
    pad_samp = int(0.12 * SAMPLE_RATE)
    i = 0
    while i < n_w:
        if not mask[i]:
            i += 1
            continue
        j = i
        while j < n_w and mask[j]:
            j += 1
        act_frac = float(np.mean(win_db[i:j] >= thr_db))
        dur_s = (j - i) * win_sec
        if dur_s >= min_len_s and act_frac >= 0.45:
            s0 = max(0, i * nw - pad_samp)
            s1 = min(total_samples, j * nw + pad_samp)
            chunk_dur = (s1 - s0) / SAMPLE_RATE
            if chunk_dur > max_len_s:
                k = max(2, int(math.ceil(chunk_dur / target_split_s)))
                step = (s1 - s0) // k
                for p_idx in range(k):
                    c0 = s0 + p_idx * step
                    c1 = s1 if p_idx == k - 1 else s0 + (p_idx + 1) * step
                    w0 = c0 // nw
                    w1 = max(w0 + 1, c1 // nw)
                    if (c1 - c0) / SAMPLE_RATE >= min_len_s and float(np.mean(win_db[w0:w1] >= thr_db)) >= 0.40:
                        spans.append((c0, c1))
            else:
                spans.append((s0, s1))
        i = j
    return spans


def _write_stereo_slice(arr: np.ndarray, out_wav: Path) -> None:
    out_wav.parent.mkdir(parents=True, exist_ok=True)
    y = arr.copy()
    fade = min(int(0.010 * SAMPLE_RATE), len(y) // 4)
    if fade > 0:
        ramp = np.linspace(0.0, 1.0, fade, dtype=np.float32)[:, None]
        y[:fade] *= ramp
        y[-fade:] *= ramp[::-1]
    sf.write(str(out_wav), np.clip(y, -0.999, 0.999), SAMPLE_RATE, subtype="PCM_16")


def ingest_owned_stems(force: bool = False) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    """Slice active regions & aligned song blocks from Michael's owned studio stems (split='train' ONLY)."""
    owned_meta_path = OWNED_DIR / "owned_manifest.json"
    if owned_meta_path.exists() and not force:
        cached = json.loads(owned_meta_path.read_text())
        cached_items = cached.get("items", [])
        if cached_items and all(Path(it["path"]).exists() for it in cached_items):
            return cached_items, cached.get("summary", {})

    if not GHOSTS_DIR.exists() and not STORM_TAMER_DIR.exists():
        print("[dataset] Owned stem directories absent; falling back to public corpus only.", flush=True)
        return [], {"present": False}

    OWNED_DIR.mkdir(parents=True, exist_ok=True)
    items: list[dict[str, Any]] = []
    solo_counts: dict[str, int] = {}
    sync_counts: dict[str, int] = {"ghosts": 0, "storm_tamer": 0}
    win_sec = 0.25
    nw = int(round(win_sec * SAMPLE_RATE))

    def process_song(
        song_name: str,
        src_dir: Path,
        specs: list[tuple[str, str, str, str, int]],
        sync_step_s: float,
        sync_win_s: float,
    ) -> None:
        if not src_dir.exists():
            print(f"[dataset] Skipping missing owned dir: {src_dir}", flush=True)
            return
        loaded: dict[str, tuple[np.ndarray, np.ndarray, float, str, str]] = {}
        min_len = 1 << 60
        for stem_key, fname, cls_name, mode, max_gap_w in specs:
            src_wav = src_dir / fname
            if not src_wav.exists():
                print(f"[dataset] Missing stem {src_wav}, skipping.", flush=True)
                continue
            x = _read_stereo_48k(src_wav)
            wdb = _active_win_db(x, win_sec=win_sec)
            thr = _compute_stem_thr_db(wdb, mode)
            loaded[stem_key] = (x, wdb, thr, cls_name, mode)
            min_len = min(min_len, len(x))

            # 1. Solo contiguous active slices (3-10 s)
            spans = _find_active_spans(wdb, thr, len(x), win_sec=win_sec, max_gap_wins=max_gap_w)
            for idx, (s0, s1) in enumerate(spans):
                seg = x[s0:s1]
                if _rms(seg) < 3e-5:
                    continue
                out_wav = OWNED_DIR / song_name / "solo" / f"{stem_key}_{idx:03d}.wav"
                _write_stereo_slice(seg, out_wav)
                solo_counts[cls_name] = solo_counts.get(cls_name, 0) + 1
                items.append(
                    {
                        "path": str(out_wav),
                        "cls": cls_name,
                        "kind": "solo",
                        "song": song_name,
                        "stem_key": stem_key,
                        "dry_or_wet": "dry" if mode == "dry_vocal" else "wet",
                        "keep_stereo": True,
                        "split": "train",
                        "group": f"owned:{song_name}:{stem_key}",
                        "license": "Proprietary-Owned",
                        "license_url": "proprietary-owned",
                        "provenance_url": f"local://{song_name}/{fname}",
                        "meta": fname,
                    }
                )

        if not loaded:
            return

        # 2. Time-aligned 12.0 s timeline blocks (preserve musical lockstep & harmony timing)
        block_len = int(round(sync_win_s * SAMPLE_RATE))
        step_samp = int(round(sync_step_s * SAMPLE_RATE))
        n_wins_blk = block_len // nw
        starts = list(range(0, max(1, min_len - block_len + 1), step_samp))
        if min_len >= block_len and (not starts or starts[-1] + block_len < min_len - SAMPLE_RATE):
            starts.append(min_len - block_len)

        for b_idx, s0 in enumerate(starts):
            s1 = s0 + block_len
            w0 = s0 // nw
            w1 = w0 + n_wins_blk
            active_in_blk: dict[str, tuple[np.ndarray, str, str]] = {}
            for stem_key, (x, wdb, thr, cls_name, mode) in loaded.items():
                if thr >= -1.0 or w1 > len(wdb):
                    continue
                act_frac = float(np.mean(wdb[w0:w1] >= thr))
                min_frac = 0.16 if "vocal" in mode else 0.22
                if act_frac >= min_frac and _rms(x[s0:s1]) >= 3e-5:
                    active_in_blk[stem_key] = (x[s0:s1], cls_name, mode)

            if song_name == "ghosts":
                if "kevin_v3" not in active_in_blk:
                    continue
                # Ensure lead has substantial singing in block
                _, wdb_k, thr_k, _, _ = loaded["kevin_v3"]
                if float(np.mean(wdb_k[w0:w1] >= thr_k)) < 0.40:
                    continue
                if len(active_in_blk) < 2:
                    continue
            else:
                # Storm Tamer: keep blocks that have at least one active instrument stem
                inst_act = [k for k in active_in_blk if k not in ("lv_elle", "lv_taylor")]
                if not inst_act:
                    continue

            sync_counts[song_name] = sync_counts.get(song_name, 0) + 1
            for stem_key, (seg, cls_name, mode) in active_in_blk.items():
                out_wav = OWNED_DIR / song_name / "sync" / f"blk_{b_idx:02d}_{stem_key}.wav"
                _write_stereo_slice(seg, out_wav)
                items.append(
                    {
                        "path": str(out_wav),
                        "cls": cls_name,
                        "kind": "sync",
                        "song": song_name,
                        "block_id": b_idx,
                        "stem_key": stem_key,
                        "dry_or_wet": "dry" if mode == "dry_vocal" else "wet",
                        "keep_stereo": True,
                        "split": "train",
                        "group": f"owned:{song_name}:blk{b_idx:02d}",
                        "license": "Proprietary-Owned",
                        "license_url": "proprietary-owned",
                        "provenance_url": f"local://{song_name}/blk_{b_idx:02d}",
                        "meta": f"{song_name}_blk_{b_idx:02d}_{stem_key}",
                    }
                )

    print("[dataset] Slicing Michael's owned studio stems (split='train' ONLY)...", flush=True)
    ghosts_specs = [(k, f, c, "dry_vocal", 2) for k, f, c in GHOSTS_VOCAL_SPECS]
    process_song("ghosts", GHOSTS_DIR, ghosts_specs, sync_step_s=8.0, sync_win_s=12.0)

    st_specs = [(k, f, c, "wet_vocal", 2) for k, f, c in STORM_TAMER_VOCAL_SPECS] + [
        (k, f, c, "instrument", 3) for k, f, c in STORM_TAMER_INST_SPECS
    ]
    process_song("storm_tamer", STORM_TAMER_DIR, st_specs, sync_step_s=12.0, sync_win_s=12.0)

    summary = {
        "present": bool(items),
        "license": "Proprietary-Owned (100% copyright-owned by Michael Curtis; train split ONLY)",
        "ghosts_dir": str(GHOSTS_DIR),
        "storm_tamer_dir": str(STORM_TAMER_DIR),
        "solo_slices": solo_counts,
        "sync_12s_blocks": sync_counts,
        "total_items": len(items),
    }
    owned_meta_path.write_text(json.dumps({"summary": summary, "items": items}, indent=2))
    print(f"[dataset] Owned stems ingested: {json.dumps(summary)}", flush=True)
    return items, summary


def download_public_corpus(force: bool = False, include_owned: bool = True) -> dict[str, Any]:
    """Load/download commercial-safe public corpus and attach optional owned stems -> manifest_v5.json."""
    v4 = _download_v4_or_load(force=force)
    manifest_v5_path = RAW_DIR / "manifest_v5.json"
    if not include_owned:
        return v4

    owned_items, owned_summary = ingest_owned_stems(force=force)
    manifest = {
        "version": 5,
        "commercial_only": True,
        "owned_stems_included": bool(owned_items),
        "sources": {
            **v4["sources"],
            "owned_stems": owned_summary,
        },
        "items": list(v4["items"]) + owned_items,
    }
    manifest_v5_path.write_text(json.dumps(manifest, indent=2))
    return manifest


def _download_v4_or_load(force: bool = False) -> dict[str, Any]:
    return _ensure_public_v4_manifest(force=force)


# ---------------------------------------------------------------------------
# DSP Augmentations & Programmatic Synthesis (48 kHz)
# ---------------------------------------------------------------------------

def _rms(x: np.ndarray) -> float:
    return float(np.sqrt(np.mean(np.square(x)) + 1e-18))


def _set_rms_db(x: np.ndarray, db: float) -> np.ndarray:
    r = _rms(x)
    if r <= 1e-9:
        return x
    return x * ((10.0 ** (db / 20.0)) / r)


def _comb_filter_fast(x: np.ndarray, delay: int, feedback: float) -> np.ndarray:
    n = len(x)
    y = np.zeros(n, dtype=np.float64)
    for start in range(delay, n, delay):
        end = min(start + delay, n)
        k = end - start
        y[start:end] = x[start - delay : start - delay + k] + feedback * y[start - delay : start - delay + k]
    return y


def _schroeder_reverb(mono: np.ndarray, rng: np.random.Generator, rt60_s: float = 0.8, wet: float = 0.25) -> np.ndarray:
    n = len(mono)
    out = np.zeros((n, 2), dtype=np.float32)
    out[:, 0] = mono
    out[:, 1] = mono
    if wet <= 1e-4:
        return out
    comb_ms_l = [29.7, 37.1, 41.1, 43.7]
    comb_ms_r = [31.3, 35.9, 39.3, 45.1]
    mono64 = mono.astype(np.float64)
    b_lp, a_lp = signal.butter(1, rng.uniform(3500.0, 7500.0) / (SAMPLE_RATE * 0.5), "low")
    for ch, delays in enumerate([comb_ms_l, comb_ms_r]):
        acc = np.zeros(n, dtype=np.float64)
        for d_ms in delays:
            d = max(16, int(d_ms * 0.001 * SAMPLE_RATE))
            g = min(0.92, float(10.0 ** (-3.0 * (d / SAMPLE_RATE) / max(rt60_s, 0.15))))
            acc += _comb_filter_fast(mono64, d, g)
        acc = signal.lfilter(b_lp, a_lp, acc * 0.25)
        out[:, ch] = (1.0 - wet) * mono + wet * acc.astype(np.float32)
    return out


def _apply_foh_chain(
    x: np.ndarray,
    rng: np.random.Generator,
    telephone: bool = False,
    sibilant_boost: bool = False,
) -> np.ndarray:
    """Apply realistic FOH EQ, optional telephone 300-3400 Hz bandpass, sibilance boost, and compression."""
    y = x.astype(np.float64, copy=True)
    if telephone:
        lo = rng.uniform(250.0, 380.0)
        hi = rng.uniform(3000.0, 3600.0)
        sos_hp = signal.butter(4, lo / (SAMPLE_RATE * 0.5), "high", output="sos")
        sos_lp = signal.butter(4, hi / (SAMPLE_RATE * 0.5), "low", output="sos")
        for c in range(y.shape[1]):
            y[:, c] = signal.sosfilt(sos_lp, signal.sosfilt(sos_hp, y[:, c]))
    else:
        if rng.random() < 0.7:
            hp = rng.uniform(65.0, 140.0)
            sos = signal.butter(2, hp / (SAMPLE_RATE * 0.5), "high", output="sos")
            for c in range(y.shape[1]):
                y[:, c] = signal.sosfilt(sos, y[:, c])
        if rng.random() < 0.25:
            lp = rng.uniform(6000.0, 12000.0)
            sos = signal.butter(3, lp / (SAMPLE_RATE * 0.5), "low", output="sos")
            for c in range(y.shape[1]):
                y[:, c] = signal.sosfilt(sos, y[:, c])
        if sibilant_boost:
            # Bright lapel / FOH sibilance (+4 to +8 dB > 3.5 kHz) — negative for applause!
            sos_hf = signal.butter(2, rng.uniform(3200.0, 4800.0) / (SAMPLE_RATE * 0.5), "high", output="sos")
            hf_gain = float(10.0 ** (rng.uniform(4.0, 8.0) / 20.0)) - 1.0
            for c in range(y.shape[1]):
                y[:, c] += hf_gain * signal.sosfilt(sos_hf, y[:, c])

    if rng.random() < 0.6:
        mono_abs = np.max(np.abs(y), axis=1)
        coef = math.exp(-1.0 / (SAMPLE_RATE * 0.025))
        env = signal.lfilter([1.0 - coef], [1.0, -coef], mono_abs)
        thresh = 10.0 ** (rng.uniform(-26.0, -14.0) / 20.0)
        ratio = rng.uniform(2.0, 4.5)
        gain = np.where(env > thresh, (thresh / np.maximum(env, 1e-8)) ** (1.0 - 1.0 / ratio), 1.0)
        y *= gain[:, None]
    return y.astype(np.float32)


def _pan_stereo(mono: np.ndarray, pan: float = 0.0, width: float = 0.0, rng: np.random.Generator | None = None) -> np.ndarray:
    angle = (pan + 1.0) * 0.25 * math.pi
    l = mono * math.cos(angle)
    r = mono * math.sin(angle)
    if width > 0.02 and rng is not None:
        delay = int(rng.uniform(0.004, 0.018) * SAMPLE_RATE)
        r_del = np.concatenate([np.zeros(delay, dtype=np.float32), r[:-delay]])
        r = (1.0 - width) * r + width * r_del
    return np.column_stack([l, r]).astype(np.float32)


def _synth_pad_or_organ(
    n_samples: int,
    rng: np.random.Generator,
    is_organ: bool = False,
    chorused_worship: bool = False,
) -> np.ndarray:
    """Synthesize warm worship synth pad (with optional slow stereo chorus) or drawbar organ bed."""
    t = np.arange(n_samples, dtype=np.float64) / SAMPLE_RATE
    roots = [110.0, 130.81, 146.83, 164.81, 196.0, 220.0]
    n_chords = int(rng.integers(2, 5))
    seg_len = n_samples // n_chords
    l = np.zeros(n_samples, dtype=np.float64)
    r = np.zeros(n_samples, dtype=np.float64)
    for k in range(n_chords):
        i0 = k * seg_len
        i1 = n_samples if k == n_chords - 1 else (k + 1) * seg_len
        tt = t[i0:i1] - t[i0]
        f0 = float(rng.choice(roots))
        chord = [f0, f0 * 1.25, f0 * 1.5, f0 * 2.0]
        if rng.random() < 0.5:
            chord.append(f0 * 1.189)
        if chorused_worship:
            chord.append(f0 * 1.498)
        seg_l = np.zeros(i1 - i0, dtype=np.float64)
        seg_r = np.zeros(i1 - i0, dtype=np.float64)
        for f in chord:
            det = rng.uniform(0.996, 1.004)
            if is_organ:
                for harm, amp in [(0.5, 0.4), (1.0, 1.0), (1.5, 0.5), (2.0, 0.6), (3.0, 0.3), (4.0, 0.2)]:
                    leslie = 1.0 + 0.003 * np.sin(2 * np.pi * rng.uniform(4.5, 6.8) * tt)
                    ph_l = 2 * np.pi * f * harm * np.cumsum(leslie) / SAMPLE_RATE
                    ph_r = 2 * np.pi * f * harm * det * np.cumsum(leslie) / SAMPLE_RATE
                    seg_l += amp * np.sin(ph_l)
                    seg_r += amp * np.sin(ph_r + 0.7)
            elif chorused_worship:
                # Lush detuned stereo chorus + subtle filter shimmer (hard negative for choir/singing!)
                lfo = 1.0 + 0.0045 * np.sin(2 * np.pi * rng.uniform(0.35, 1.4) * tt + rng.uniform(0, 6.28))
                for d_mul, harm_a in [(0.994, 1.0), (1.0, 1.0), (1.006, 0.9), (2.002, 0.35), (3.0, 0.12)]:
                    ph_l = 2 * np.pi * f * d_mul * np.cumsum(lfo) / SAMPLE_RATE + rng.uniform(0, 6.28)
                    ph_r = 2 * np.pi * f * d_mul * det * np.cumsum(2.0 - lfo) / SAMPLE_RATE + rng.uniform(0, 6.28)
                    seg_l += harm_a * np.sin(ph_l)
                    seg_r += harm_a * np.sin(ph_r)
            else:
                for d_mul in (0.997, 1.0, 1.003):
                    seg_l += np.sin(2 * np.pi * f * d_mul * tt + rng.uniform(0, 6.28))
                    seg_r += np.sin(2 * np.pi * f * d_mul * det * tt + rng.uniform(0, 6.28))
        env = np.minimum(tt / 0.45, 1.0) * np.minimum((tt[-1] - tt) / 0.45, 1.0)
        l[i0:i1] += seg_l * np.clip(env, 0.0, 1.0)
        r[i0:i1] += seg_r * np.clip(env, 0.0, 1.0)
    cutoff = rng.uniform(900.0, 2900.0) if chorused_worship else (rng.uniform(700.0, 2200.0) if not is_organ else rng.uniform(1800.0, 4200.0))
    sos = signal.butter(2, cutoff / (SAMPLE_RATE * 0.5), "low", output="sos")
    l = signal.sosfilt(sos, l)
    r = signal.sosfilt(sos, r)
    out = np.column_stack([l, r]).astype(np.float32)
    if chorused_worship:
        rev = _schroeder_reverb(np.mean(out, axis=1), rng, rt60_s=rng.uniform(1.2, 2.2), wet=0.45)
        out = 0.5 * out + 0.5 * rev
    return out


def _synth_piano_sequence(n_samples: int, rng: np.random.Generator) -> np.ndarray:
    out = np.zeros(n_samples, dtype=np.float64)
    beat = 60.0 / rng.uniform(68.0, 118.0)
    midi_pool = [48, 52, 55, 60, 62, 64, 65, 67, 69, 71, 72, 74, 76, 79]
    t_cur = rng.uniform(0.05, 0.4)
    dur_total = n_samples / SAMPLE_RATE
    while t_cur < dur_total - 0.3:
        if rng.random() < 0.2:
            t_cur += beat * float(rng.choice([0.5, 1.0]))
            continue
        m = int(rng.choice(midi_pool))
        f0 = 440.0 * (2.0 ** ((m - 69) / 12.0))
        note_dur = min(1.8, beat * float(rng.choice([1.0, 1.5, 2.0])))
        nn = int(note_dur * SAMPLE_RATE)
        tt = np.arange(nn, dtype=np.float64) / SAMPLE_RATE
        note = np.zeros(nn, dtype=np.float64)
        for p in range(1, 14):
            fp = p * f0 * math.sqrt(1.0 + 0.00035 * p * p)
            if fp >= 12000.0:
                break
            amp = (1.0 / p) * math.exp(-0.14 * (p - 1))
            dec = np.exp(-tt * (1.5 + 0.7 * p))
            note += amp * dec * np.sin(2.0 * np.pi * fp * tt + rng.uniform(0, 6.28))
        hn = min(nn, int(0.006 * SAMPLE_RATE))
        thump = rng.normal(0, 0.12, hn) * np.exp(-np.arange(hn) / (0.0015 * SAMPLE_RATE))
        note[:hn] += thump
        vel = rng.uniform(0.4, 1.0)
        i0 = int(t_cur * SAMPLE_RATE)
        end = min(i0 + nn, n_samples)
        out[i0:end] += note[: end - i0] * vel
        t_cur += beat * float(rng.choice([0.5, 0.5, 1.0]))
    return _schroeder_reverb(out.astype(np.float32), rng, rt60_s=rng.uniform(0.6, 1.4), wet=0.25)


def _synth_band_groove(n_samples: int, rng: np.random.Generator) -> np.ndarray:
    beat = 60.0 / rng.uniform(72.0, 128.0)
    t = np.arange(n_samples, dtype=np.float64) / SAMPLE_RATE
    bass_freqs = [55.0, 65.41, 73.42, 82.41, 98.0]
    f_bass = float(rng.choice(bass_freqs))
    bass = 0.45 * np.sin(2 * np.pi * f_bass * t) + 0.22 * np.sin(2 * np.pi * 2 * f_bass * t)
    drums_l = np.zeros(n_samples, dtype=np.float64)
    drums_r = np.zeros(n_samples, dtype=np.float64)
    t_cur = 0.0
    step = 0
    while t_cur < n_samples / SAMPLE_RATE - 0.1:
        i0 = int(t_cur * SAMPLE_RATE)
        if step % 4 in (0, 2):
            kn = min(n_samples - i0, int(0.14 * SAMPLE_RATE))
            kt = np.arange(kn) / SAMPLE_RATE
            kick = 0.8 * np.sin(2 * np.pi * (50.0 + 60.0 * np.exp(-kt / 0.02)) * kt) * np.exp(-kt / 0.045)
            drums_l[i0 : i0 + kn] += kick
            drums_r[i0 : i0 + kn] += kick
        if step % 4 in (1, 3):
            sn = min(n_samples - i0, int(0.16 * SAMPLE_RATE))
            st = np.arange(sn) / SAMPLE_RATE
            snare = (0.35 * rng.normal(0, 1, sn) + 0.25 * np.sin(2 * np.pi * 195.0 * st)) * np.exp(-st / 0.03)
            drums_l[i0 : i0 + sn] += snare
            drums_r[i0 : i0 + sn] += 0.95 * snare
        hn = min(n_samples - i0, int(0.05 * SAMPLE_RATE))
        ht = np.arange(hn) / SAMPLE_RATE
        b_hp, a_hp = signal.butter(2, 6500.0 / (SAMPLE_RATE * 0.5), "high")
        hat = signal.lfilter(b_hp, a_hp, rng.normal(0, 0.15, hn)) * np.exp(-ht / 0.015)
        drums_l[i0 : i0 + hn] += hat
        drums_r[i0 : i0 + hn] -= 0.9 * hat
        t_cur += beat * 0.5
        step += 1
    pad = _set_rms_db(_synth_pad_or_organ(n_samples, rng, chorused_worship=True), -20.0)
    keys = _set_rms_db(_synth_piano_sequence(n_samples, rng), -22.0)
    mix = np.column_stack([drums_l + bass, drums_r + bass]).astype(np.float32)
    return _set_rms_db(mix, -18.0) + pad + keys


def _synth_flute_melody(n_samples: int, rng: np.random.Generator) -> np.ndarray:
    out = np.zeros(n_samples, dtype=np.float64)
    scale = [523.25, 587.33, 659.25, 739.99, 880.0, 987.77, 1174.66]
    t_cur = rng.uniform(0.1, 0.6)
    dur_total = n_samples / SAMPLE_RATE
    b_br, a_br = signal.butter(2, [1400.0 / (SAMPLE_RATE * 0.5), 5000.0 / (SAMPLE_RATE * 0.5)], "band")
    while t_cur < dur_total - 0.5:
        n_notes = int(rng.integers(5, 11))
        for _ in range(n_notes):
            if t_cur >= dur_total - 0.4:
                break
            f0 = float(rng.choice(scale))
            dur = float(rng.uniform(0.35, 0.95))
            nn = min(n_samples - int(t_cur * SAMPLE_RATE), int(dur * SAMPLE_RATE))
            if nn < 1000:
                break
            tt = np.arange(nn) / SAMPLE_RATE
            vib = 1.0 + 0.004 * np.clip(tt / 0.22, 0, 1) * np.sin(2 * np.pi * 5.2 * tt)
            ph = 2 * np.pi * np.cumsum(f0 * vib) / SAMPLE_RATE
            tone = np.sin(ph) + 0.32 * np.sin(2 * ph) + 0.1 * np.sin(3 * ph)
            breath = signal.lfilter(b_br, a_br, rng.normal(0, 0.03, nn))
            env = np.minimum(tt / 0.04, 1.0) * np.minimum((dur - tt) / 0.05, 1.0)
            i0 = int(t_cur * SAMPLE_RATE)
            out[i0 : i0 + nn] += (tone + breath) * np.clip(env, 0.0, 1.0)
            t_cur += dur - 0.02
        t_cur += float(rng.uniform(0.2, 0.7))
    return _schroeder_reverb(out.astype(np.float32), rng, rt60_s=0.7, wet=0.2)


def _synth_legato_sax_melody(n_samples: int, rng: np.random.Generator) -> np.ndarray:
    """Expressive sustained legato & vibrato sax/horn melody ([0, 0, 0])."""
    scale = [196.0, 220.0, 246.94, 261.63, 293.66, 329.63, 392.0, 440.0, 523.25]
    dur_total = n_samples / SAMPLE_RATE
    f0_curve = np.full(n_samples, 261.63, dtype=np.float64)
    amp_env = np.zeros(n_samples, dtype=np.float64)
    t_cur = rng.uniform(0.05, 0.4)
    last_f = float(rng.choice(scale))
    while t_cur < dur_total - 0.4:
        n_notes = int(rng.integers(3, 8))
        for _ in range(n_notes):
            if t_cur >= dur_total - 0.3:
                break
            f_tgt = float(rng.choice(scale))
            dur = float(rng.uniform(0.65, 2.2))
            i0 = int(t_cur * SAMPLE_RATE)
            nn = min(n_samples - i0, int(dur * SAMPLE_RATE))
            if nn < 2000:
                break
            tt = np.arange(nn, dtype=np.float64) / SAMPLE_RATE
            alpha = np.clip(tt / 0.05, 0.0, 1.0)
            vib = 1.0 + 0.0065 * np.clip((tt - 0.18) / 0.25, 0.0, 1.0) * np.sin(2.0 * np.pi * rng.uniform(4.8, 5.8) * tt)
            f0_curve[i0 : i0 + nn] = ((1.0 - alpha) * last_f + alpha * f_tgt) * vib
            env = np.minimum(tt / 0.05, 1.0) * np.minimum((dur - tt) / 0.08, 1.0)
            amp_env[i0 : i0 + nn] = np.maximum(amp_env[i0 : i0 + nn], np.clip(env, 0.0, 1.0))
            last_f = f_tgt
            t_cur += dur * rng.uniform(0.90, 1.02)
        t_cur += float(rng.uniform(0.25, 0.9))

    ph = 2.0 * np.pi * np.cumsum(f0_curve) / SAMPLE_RATE
    # Warm reed/sax odd+even harmonic body + gentle breath
    sig = np.zeros(n_samples, dtype=np.float64)
    for k, w in [(1, 1.0), (2, 0.78), (3, 0.62), (4, 0.38), (5, 0.25), (6, 0.14), (7, 0.08)]:
        sig += w * np.sin(k * ph)
    b_lp, a_lp = signal.butter(2, rng.uniform(2200.0, 3800.0) / (SAMPLE_RATE * 0.5), "low")
    sig = signal.lfilter(b_lp, a_lp, sig) * amp_env
    return _schroeder_reverb(sig.astype(np.float32), rng, rt60_s=rng.uniform(0.8, 1.6), wet=0.30)


def _synth_plucked_guitar_sequence(
    n_samples: int,
    rng: np.random.Generator,
    with_wah: bool = False,
) -> np.ndarray:
    """Physical-harmonic plucked/strummed acoustic & electric guitar sequence."""
    out = np.zeros(n_samples, dtype=np.float64)
    beat = 60.0 / rng.uniform(68.0, 134.0)
    midi_pool = [40, 43, 45, 47, 48, 50, 52, 55, 57, 59, 60, 62, 64, 67, 69, 71, 72]
    t_cur = rng.uniform(0.02, 0.25)
    dur_total = n_samples / SAMPLE_RATE
    while t_cur < dur_total - 0.15:
        if rng.random() < 0.15:
            t_cur += beat * float(rng.choice([0.5, 1.0]))
            continue
        chord_sz = int(rng.choice([1, 1, 1, 3, 4]))
        base_m = int(rng.choice(midi_pool))
        for k_s in range(chord_sz):
            t_note = t_cur + k_s * rng.uniform(0.012, 0.032)
            if t_note >= dur_total - 0.08:
                break
            m = base_m + ([0, 4, 7, 12][k_s] if chord_sz > 1 else 0)
            f0 = 440.0 * (2.0 ** ((m - 69) / 12.0))
            palm_mute = rng.random() < 0.30
            note_dur = min(1.4, beat * float(rng.choice([0.5, 0.75, 1.25])) if not palm_mute else 0.22)
            nn = min(n_samples - int(t_note * SAMPLE_RATE), int(note_dur * SAMPLE_RATE))
            if nn < 256:
                break
            tt = np.arange(nn, dtype=np.float64) / SAMPLE_RATE
            note = np.zeros(nn, dtype=np.float64)
            max_p = 10 if palm_mute else 15
            for p in range(1, max_p + 1):
                fp = p * f0 * math.sqrt(1.0 + 0.00018 * p * p)
                if fp >= 11000.0:
                    break
                amp = (1.0 / (p ** 1.15)) * math.sin(min(math.pi * 0.9, p * 0.38))
                damp = (11.0 + 4.5 * p) if palm_mute else (2.2 + 0.9 * p)
                note += amp * np.exp(-tt * damp) * np.sin(2.0 * np.pi * fp * tt + rng.uniform(0, 6.28))
            pn = min(nn, int(0.004 * SAMPLE_RATE))
            note[:pn] += rng.normal(0, 0.18, pn) * np.exp(-np.arange(pn) / (0.0012 * SAMPLE_RATE))
            vel = rng.uniform(0.45, 1.0) * (0.75 if chord_sz > 1 else 1.0)
            i0 = int(t_note * SAMPLE_RATE)
            out[i0 : i0 + nn] += note * vel
        t_cur += beat * float(rng.choice([0.25, 0.5, 0.5, 1.0]))

    b_hp, a_hp = signal.butter(2, 85.0 / (SAMPLE_RATE * 0.5), "high")
    out = signal.lfilter(b_hp, a_hp, out)

    if with_wah:
        centers = [420.0, 620.0, 900.0, 1300.0, 1850.0, 2500.0]
        q_val = rng.uniform(3.2, 7.0)
        res_banks = []
        for fc in centers:
            b, a = signal.iirpeak(fc / (SAMPLE_RATE * 0.5), q_val)
            res_banks.append(signal.lfilter(b, a, out))
        stack = np.stack(res_banks, axis=0)
        t = np.arange(n_samples, dtype=np.float64) / SAMPLE_RATE
        env = signal.lfilter([1.0 - math.exp(-1.0 / (0.03 * SAMPLE_RATE))], [1.0, -math.exp(-1.0 / (0.03 * SAMPLE_RATE))], np.abs(out))
        env_norm = np.clip(env / (np.percentile(env, 95) + 1e-6), 0.0, 1.0)
        lfo = 0.5 + 0.5 * np.sin(2.0 * np.pi * rng.uniform(1.6, 5.2) * t + rng.uniform(0, 6.28))
        pos = np.clip((0.55 * env_norm + 0.45 * lfo) * (len(centers) - 1.001), 0.0, len(centers) - 1.001)
        idx = np.floor(pos).astype(np.int64)
        frac = pos - idx
        b0 = np.take_along_axis(stack, idx[None, :], axis=0)[0]
        b1 = np.take_along_axis(stack, (idx + 1)[None, :], axis=0)[0]
        wah_sig = (1.0 - frac) * b0 + frac * b1
        wet = rng.uniform(0.55, 0.85)
        out = (1.0 - wet) * out + wet * wah_sig

    return _schroeder_reverb(out.astype(np.float32), rng, rt60_s=rng.uniform(0.35, 0.9), wet=rng.uniform(0.10, 0.30))


def _synth_articulated_singing(n_samples: int, rng: np.random.Generator) -> np.ndarray:
    """Synthesize lyrical, consonant-articulated pitched singing phrases ([0, 1, 0])."""
    dur_total = n_samples / SAMPLE_RATE
    midi_scale = [53, 55, 57, 59, 60, 62, 64, 65, 67, 69, 71, 72, 74]
    base_shift = int(rng.integers(-6, 6))
    beat = 60.0 / rng.uniform(66.0, 114.0)

    f0_curve = np.full(n_samples, 261.63, dtype=np.float64)
    amp_env = np.zeros(n_samples, dtype=np.float64)
    cons_track = np.zeros(n_samples, dtype=np.float64)
    vowel_idx = np.zeros(n_samples, dtype=np.int64)

    t_cur = rng.uniform(0.05, 0.4)
    last_f = 261.63
    b_cons, a_cons = signal.butter(2, [2200.0 / (SAMPLE_RATE * 0.5), 7500.0 / (SAMPLE_RATE * 0.5)], "band")
    while t_cur < dur_total - 0.35:
        n_syll = int(rng.integers(4, 10))
        for _ in range(n_syll):
            if t_cur >= dur_total - 0.25:
                break
            m = int(rng.choice(midi_scale)) + base_shift
            f_tgt = 440.0 * (2.0 ** ((m - 69) / 12.0))
            dur = float(rng.choice([0.5, 0.75, 1.0, 1.5]) * beat)
            dur = min(1.8, max(0.24, dur))
            i0 = int(t_cur * SAMPLE_RATE)
            nn = min(n_samples - i0, int(dur * SAMPLE_RATE))
            if nn < 1200:
                break
            tt = np.arange(nn, dtype=np.float64) / SAMPLE_RATE
            glide_t = min(0.045, dur * 0.2)
            alpha = np.clip(tt / glide_t, 0.0, 1.0)
            vib = 1.0 + 0.006 * np.clip((tt - 0.14) / 0.22, 0.0, 1.0) * np.sin(2.0 * np.pi * rng.uniform(4.8, 6.0) * tt)
            f0_curve[i0 : i0 + nn] = ((1.0 - alpha) * last_f + alpha * f_tgt) * vib
            env = np.minimum(tt / 0.035, 1.0) * np.minimum((dur - tt) / 0.055, 1.0)
            amp_env[i0 : i0 + nn] = np.maximum(amp_env[i0 : i0 + nn], np.clip(env, 0.0, 1.0))
            vowel_idx[i0 : i0 + nn] = int(rng.integers(0, 5))
            if rng.random() < 0.65:
                cn = min(nn, int(rng.uniform(0.018, 0.045) * SAMPLE_RATE))
                burst = signal.lfilter(b_cons, a_cons, rng.normal(0, 0.20, cn))
                burst *= np.hanning(cn)
                cons_track[i0 : i0 + cn] += burst
            last_f = f_tgt
            t_cur += dur * rng.uniform(0.92, 1.0)
        t_cur += float(rng.uniform(0.25, 0.75))

    ph = 2.0 * np.pi * np.cumsum(f0_curve) / SAMPLE_RATE
    src = np.zeros(n_samples, dtype=np.float64)
    for k in range(1, 14):
        src += (1.0 / (k ** 1.1)) * np.sin(k * ph)
    src += signal.lfilter(b_cons, a_cons, rng.normal(0, 0.035, n_samples))

    vowel_formants = [
        (730.0, 1090.0, 2440.0),
        (530.0, 1840.0, 2480.0),
        (270.0, 2290.0, 3010.0),
        (570.0, 840.0, 2410.0),
        (300.0, 870.0, 2240.0),
    ]
    banks = []
    for f1, f2, f3 in vowel_formants:
        b1, a1 = signal.iirpeak(f1 / (SAMPLE_RATE * 0.5), 6.0)
        b2, a2 = signal.iirpeak(f2 / (SAMPLE_RATE * 0.5), 8.0)
        b3, a3 = signal.iirpeak(f3 / (SAMPLE_RATE * 0.5), 10.0)
        v = 0.55 * signal.lfilter(b1, a1, src) + 0.32 * signal.lfilter(b2, a2, src) + 0.15 * signal.lfilter(b3, a3, src)
        banks.append(v)
    vstack = np.stack(banks, axis=0)
    voiced = np.take_along_axis(vstack, vowel_idx[None, :], axis=0)[0] * amp_env + cons_track
    return _schroeder_reverb(voiced.astype(np.float32), rng, rt60_s=rng.uniform(0.5, 1.3), wet=rng.uniform(0.15, 0.38))


# ---------------------------------------------------------------------------
# Clip Loader & Disjoint Mixer
# ---------------------------------------------------------------------------

class AudioPool:
    """In-memory audio bank for fast deterministic mixing per split."""

    def __init__(self, manifest: dict[str, Any], split: str) -> None:
        self.split = split
        self.by_cls: dict[str, list[np.ndarray]] = {}
        self.owned_solo: dict[str, list[np.ndarray]] = {}
        self.owned_by_stem: dict[str, list[np.ndarray]] = {}
        self.owned_sync: dict[str, dict[int, dict[str, np.ndarray]]] = {}

        for it in manifest["items"]:
            if it["split"] != split:
                continue
            p = Path(it["path"])
            if not p.exists():
                continue
            if it["cls"].startswith("owned_"):
                x, sr = sf.read(str(p), dtype="float32", always_2d=True)
                if x.shape[1] == 1:
                    x = np.column_stack([x[:, 0], x[:, 0]])
                elif x.shape[1] > 2:
                    x = x[:, :2]
                if sr != SAMPLE_RATE:
                    g = math.gcd(int(sr), SAMPLE_RATE)
                    x = np.column_stack(
                        [
                            signal.resample_poly(x[:, 0], SAMPLE_RATE // g, int(sr) // g).astype(np.float32),
                            signal.resample_poly(x[:, 1], SAMPLE_RATE // g, int(sr) // g).astype(np.float32),
                        ]
                    )
                if it.get("kind") == "sync":
                    song = str(it["song"])
                    blk = int(it["block_id"])
                    sk = str(it["stem_key"])
                    self.owned_sync.setdefault(song, {}).setdefault(blk, {})[sk] = np.ascontiguousarray(x, dtype=np.float32)
                else:
                    arr = np.ascontiguousarray(x, dtype=np.float32)
                    self.owned_solo.setdefault(it["cls"], []).append(arr)
                    self.owned_by_stem.setdefault(str(it.get("stem_key", it["cls"])), []).append(arr)
                continue

            x, sr = sf.read(str(p), dtype="float32")
            if x.ndim > 1:
                x = np.mean(x, axis=1)
            if sr != SAMPLE_RATE:
                g = math.gcd(int(sr), SAMPLE_RATE)
                x = signal.resample_poly(x, SAMPLE_RATE // g, int(sr) // g).astype(np.float32)
            pk = float(np.max(np.abs(x)))
            if pk > 1e-6:
                nz = np.nonzero(np.abs(x) > pk * 1e-3)[0]
                if len(nz) > 2000:
                    x = x[max(0, nz[0] - 480) : min(len(x), nz[-1] + 960)]
            if len(x) >= SAMPLE_RATE // 4:
                self.by_cls.setdefault(it["cls"], []).append(x.astype(np.float32))

    def has_owned(self) -> bool:
        return bool(self.owned_solo or self.owned_sync)

    def sample_owned_stereo(
        self,
        keys: list[str],
        n_samples: int,
        rng: np.random.Generator,
        use_stem_keys: bool = False,
        min_gap_s: float = 0.05,
        max_gap_s: float = 0.50,
    ) -> np.ndarray:
        """Concatenate stereo owned clips into (n_samples, 2) preserving true stereo width."""
        bank = self.owned_by_stem if use_stem_keys else self.owned_solo
        pool: list[np.ndarray] = []
        for k in keys:
            pool.extend(bank.get(k, []))
        out = np.zeros((n_samples, 2), dtype=np.float32)
        if not pool:
            return out
        pos = 0
        while pos < n_samples - SAMPLE_RATE // 4:
            clip = pool[int(rng.integers(0, len(pool)))]
            clip = _set_rms_db(clip, rng.uniform(-23.0, -17.0))
            if len(clip) > n_samples - pos:
                st = int(rng.integers(0, len(clip) - (n_samples - pos))) if len(clip) > n_samples - pos + 4800 else 0
                seg = clip[st : st + (n_samples - pos)]
            else:
                seg = clip
            fade = min(480, len(seg) // 4)
            if fade > 0:
                seg = seg.copy()
                ramp = np.linspace(0.0, 1.0, fade, dtype=np.float32)[:, None]
                seg[:fade] *= ramp
                seg[-fade:] *= ramp[::-1]
            out[pos : pos + len(seg)] += seg
            pos += len(seg) + int(rng.uniform(min_gap_s, max_gap_s) * SAMPLE_RATE)
        return out

    def sample_ghosts_vocals(self, n_samples: int, rng: np.random.Generator) -> tuple[np.ndarray, bool]:
        """Mix dry Ghosts mic vocals (solo lead or stacked 2-3 part harmony). Returns (stereo, is_dry_variant)."""
        sync_blks = self.owned_sync.get("ghosts", {})
        stacked = bool(sync_blks) and (rng.random() < 0.55)
        if stacked:
            blk_ids = sorted(sync_blks.keys())
            blk = sync_blks[blk_ids[int(rng.integers(0, len(blk_ids)))]]
            lead = blk["kevin_v3"]
            mix = _set_rms_db(lead[:n_samples], -19.0)
            if len(mix) < n_samples:
                mix = np.pad(mix, ((0, n_samples - len(mix)), (0, 0)))
            h_keys = [k for k in ("harm_2_1", "harm_2_2") if k in blk]
            for h_idx, hk in enumerate(h_keys):
                if h_idx == 1 and rng.random() < 0.25:
                    continue
                h_seg = _set_rms_db(blk[hk][:n_samples], rng.uniform(-27.0, -21.5))
                if len(h_seg) < n_samples:
                    h_seg = np.pad(h_seg, ((0, n_samples - len(h_seg)), (0, 0)))
                pan_l = rng.uniform(0.75, 1.05) if h_idx == 0 else rng.uniform(0.55, 0.85)
                pan_r = rng.uniform(0.55, 0.85) if h_idx == 0 else rng.uniform(0.75, 1.05)
                h_seg[:, 0] *= pan_l
                h_seg[:, 1] *= pan_r
                mix += h_seg
        else:
            pick = ["kevin_v3"] if (rng.random() < 0.72 or not self.owned_by_stem.get("harm_2_1")) else ["harm_2_1", "harm_2_2"]
            mix = self.sample_owned_stereo(pick, n_samples, rng, use_stem_keys=True, min_gap_s=0.10, max_gap_s=0.65)
            mix = _set_rms_db(mix, -19.0)

        dry_variant = bool(rng.random() < 0.30)
        return mix, dry_variant

    def sample_storm_tamer_vocals(self, n_samples: int, rng: np.random.Generator) -> np.ndarray:
        """Mix wet Storm Tamer post-EQ/comp/reverb vocals (solo or aligned duet; NO extra reverb)."""
        sync_st = self.owned_sync.get("storm_tamer", {})
        duet_blks = [
            b for b, st in sync_st.items() if ("lv_elle" in st and "lv_taylor" in st)
        ]
        if duet_blks and rng.random() < 0.45:
            blk = sync_st[duet_blks[int(rng.integers(0, len(duet_blks)))]]
            elle = _set_rms_db(blk["lv_elle"][:n_samples], -19.0)
            tay = _set_rms_db(blk["lv_taylor"][:n_samples], rng.uniform(-24.5, -19.5))
            mix = elle + tay
            if len(mix) < n_samples:
                mix = np.pad(mix, ((0, n_samples - len(mix)), (0, 0)))
            return mix
        pick = ["lv_elle"] if (rng.random() < 0.68 or not self.owned_by_stem.get("lv_taylor")) else ["lv_taylor"]
        return _set_rms_db(
            self.sample_owned_stereo(pick, n_samples, rng, use_stem_keys=True, min_gap_s=0.08, max_gap_s=0.55),
            -19.0,
        )

    def sample_storm_tamer_bed(self, n_samples: int, rng: np.random.Generator, recipe: str) -> np.ndarray:
        """Build real stereo worship bed/submix from Storm Tamer stems (NO double-reverb)."""
        sync_st = self.owned_sync.get("storm_tamer", {})
        recipe_sets = {
            "pads": {"req": {"sy_pads", "sy_plucks"}, "opt": {"sy_pads", "sy_plucks", "el_swells_v1", "el_swells_v2"}},
            "piano": {"req": {"ky_nord", "ky_verby", "ky_delay"}, "opt": {"ky_nord", "ky_verby", "ky_delay"}},
            "piano_pads": {
                "req": {"ky_nord", "ky_verby", "ky_delay"},
                "opt": {"ky_nord", "ky_verby", "ky_delay", "sy_pads", "sy_plucks", "el_swells_v2"},
            },
            "egtr": {
                "req": {"el_palm", "el_swells_v1", "el_swells_v2", "el_spacey", "el_bridge", "el_e1", "el_e2"},
                "opt": {"el_palm", "el_swells_v1", "el_swells_v2", "el_spacey", "el_bridge", "el_e1", "el_e2"},
            },
            "keys_swells": {
                "req": {"sy_pads", "ky_nord", "ky_verby"},
                "opt": {"sy_pads", "sy_plucks", "ky_nord", "ky_verby", "ky_delay", "el_swells_v1", "el_swells_v2", "el_spacey"},
            },
            "band_rhythm": {
                "req": {"dr_drums", "ba_j_bass", "ba_arp_bass"},
                "opt": {"dr_drums", "ba_j_bass", "ba_arp_bass", "pr_shakers", "pr_tambo", "el_palm", "el_e1", "ky_nord"},
            },
            "full_band": {
                "req": {"dr_drums", "ky_nord", "sy_pads"},
                "opt": {k for k, _, _ in STORM_TAMER_INST_SPECS},
            },
        }
        spec = recipe_sets.get(recipe, recipe_sets["full_band"])
        req_keys = spec["req"]
        opt_keys = spec["opt"]

        # Prefer blocks that match core stems AND include pads/piano when requested
        if recipe == "piano_pads":
            cand = [
                b for b, st in sync_st.items()
                if any(k in st for k in ("ky_nord", "ky_verby", "ky_delay")) and any(k in st for k in ("sy_pads", "sy_plucks"))
            ]
        else:
            cand = [b for b, st in sync_st.items() if any(k in st for k in req_keys)]

        if cand:
            blk = sync_st[cand[int(rng.integers(0, len(cand)))]]
            mix = np.zeros((n_samples, 2), dtype=np.float32)
            used = 0
            avail = sorted(k for k in opt_keys if k in blk)
            must_have = [k for k in avail if k in req_keys]
            keep_k = must_have[int(rng.integers(0, len(must_have)))] if must_have else None
            # Balance stems evenly half the time so sparse/quiet layers (plucks, verby, swells, tambo) are audible
            rebalance = rng.random() < 0.55
            for sk in avail:
                if sk != keep_k and rng.random() < 0.25:
                    continue
                seg = blk[sk][:n_samples]
                if rebalance:
                    seg = _set_rms_db(seg, rng.uniform(-27.0, -19.0))
                else:
                    seg = seg * float(10.0 ** (rng.uniform(-3.0, 3.0) / 20.0))
                mix[: len(seg)] += seg
                used += 1
            if used > 0 and _rms(mix) > 1e-6:
                return _set_rms_db(mix, -19.0)

        cls_fallback = {
            "pads": ["owned_pad"],
            "piano": ["owned_piano"],
            "piano_pads": ["owned_piano", "owned_pad"],
            "egtr": ["owned_egtr"],
            "keys_swells": ["owned_piano", "owned_pad", "owned_egtr"],
            "band_rhythm": ["owned_rhythm", "owned_egtr"],
            "full_band": ["owned_piano", "owned_pad", "owned_rhythm"],
        }.get(recipe, ["owned_piano", "owned_pad"])
        return _set_rms_db(self.sample_owned_stereo(cls_fallback, n_samples, rng), -19.0)

    def sample_concat(
        self,
        cls_names: list[str],
        n_samples: int,
        rng: np.random.Generator,
        min_gap_s: float = 0.08,
        max_gap_s: float = 0.85,
        lead_silence_s: float = 0.0,
    ) -> np.ndarray:
        pool = []
        for c in cls_names:
            pool.extend(self.by_cls.get(c, []))
        out = np.zeros(n_samples, dtype=np.float32)
        if not pool:
            return out
        pos = int(lead_silence_s * SAMPLE_RATE)
        while pos < n_samples - SAMPLE_RATE // 4:
            clip = pool[int(rng.integers(0, len(pool)))]
            clip = _set_rms_db(clip, rng.uniform(-23.0, -17.0))
            if len(clip) > n_samples - pos:
                if len(clip) > n_samples - pos + 4800:
                    st = int(rng.integers(0, len(clip) - (n_samples - pos)))
                    seg = clip[st : st + (n_samples - pos)]
                else:
                    seg = clip[: n_samples - pos]
            else:
                seg = clip
            fade = min(480, len(seg) // 4)
            if fade > 0:
                seg = seg.copy()
                seg[:fade] *= np.linspace(0.0, 1.0, fade, dtype=np.float32)
                seg[-fade:] *= np.linspace(1.0, 0.0, fade, dtype=np.float32)
            out[pos : pos + len(seg)] += seg
            gap = int(rng.uniform(min_gap_s, max_gap_s) * SAMPLE_RATE)
            pos += len(seg) + gap
        return out

    def build_tinysol_ensemble(
        self,
        n_samples: int,
        rng: np.random.Generator,
        classes: list[str],
        voices: int = 4,
        articulated: bool = True,
    ) -> np.ndarray:
        """Sequence real TinySOL notes into articulated or sustained/legato ensembles with vibrato."""
        pool = []
        for c in classes:
            pool.extend(self.by_cls.get(c, []))
        mix = np.zeros((n_samples, 2), dtype=np.float32)
        if not pool:
            return mix
        beat = 60.0 / rng.uniform(72.0, 126.0)
        for _ in range(voices):
            track = np.zeros(n_samples, dtype=np.float32)
            t_cur = float(rng.uniform(0.0, 0.5))
            while t_cur < n_samples / SAMPLE_RATE - 0.2:
                if articulated and rng.random() < 0.20:
                    t_cur += beat * float(rng.choice([0.25, 0.5, 1.0]))
                    continue
                note = pool[int(rng.integers(0, len(pool)))]
                dur_s = float(rng.uniform(0.30, 0.90) if articulated else rng.uniform(0.9, 2.5))
                nn = min(len(note), int(dur_s * SAMPLE_RATE))
                seg = _set_rms_db(note[:nn], rng.uniform(-24.0, -18.0)).copy()
                if not articulated:
                    # Subtle vibrato modulation on long held notes
                    tt = np.arange(len(seg), dtype=np.float32) / SAMPLE_RATE
                    seg *= 1.0 + 0.08 * np.sin(2.0 * np.pi * float(rng.uniform(4.8, 5.8)) * tt)
                fade = min(int(0.03 * SAMPLE_RATE), len(seg) // 3)
                if fade > 0:
                    seg[-fade:] *= np.linspace(1.0, 0.0, fade, dtype=np.float32)
                i0 = int(t_cur * SAMPLE_RATE)
                end = min(i0 + len(seg), n_samples)
                track[i0:end] += seg[: end - i0]
                gap_s = float(rng.uniform(0.02, 0.22) if articulated else -0.02)
                t_cur += max(0.05, (end - i0) / SAMPLE_RATE + gap_s)
            pan = rng.uniform(-0.7, 0.7)
            mix += _pan_stereo(track, pan=pan, width=0.2, rng=rng)
        return _schroeder_reverb(np.mean(mix, axis=1), rng, rt60_s=0.9, wet=0.30) * 0.5 + mix * 0.5

    def build_choir(self, n_samples: int, rng: np.random.Generator, n_voices: int = 4) -> np.ndarray:
        pool = self.by_cls.get("singing", [])
        mix = np.zeros((n_samples, 2), dtype=np.float32)
        if not pool:
            return mix
        for _ in range(n_voices):
            tr = self.sample_concat(["singing"], n_samples, rng, min_gap_s=0.05, max_gap_s=0.5)
            ratio = float(2.0 ** (rng.choice([-5, -3, 0, 2, 4, 7]) / 12.0))
            if abs(ratio - 1.0) > 1e-3:
                up = 100
                dn = max(50, int(round(100 * ratio)))
                tr_p = signal.resample_poly(tr, up, dn).astype(np.float32)
                tr = tr_p[:n_samples] if len(tr_p) >= n_samples else np.pad(tr_p, (0, n_samples - len(tr_p)))
            mix += _pan_stereo(tr, pan=rng.uniform(-0.75, 0.75), width=0.25, rng=rng)
        return _schroeder_reverb(np.mean(mix, axis=1), rng, rt60_s=1.3, wet=0.35) * 0.4 + mix * 0.6


def _stem_frame_labels(stem: np.ndarray, hold_frames: int = 10, thresh_db: float = -35.0) -> np.ndarray:
    if stem.ndim == 2:
        mono = 0.5 * (stem[:, 0] + stem[:, 1])
        if np.sum(mono * mono) < 0.05 * max(np.sum(stem[:, 0] ** 2), np.sum(stem[:, 1] ** 2)):
            mono = stem[:, 0] if np.sum(stem[:, 0] ** 2) >= np.sum(stem[:, 1] ** 2) else stem[:, 1]
    else:
        mono = stem
    n_frames = len(mono) // HOP_SIZE
    if n_frames == 0:
        return np.zeros((0,), dtype=np.float32)
    padded = np.zeros(n_frames * HOP_SIZE + HOP_SIZE, dtype=np.float32)
    padded[HOP_SIZE:] = mono[: n_frames * HOP_SIZE]
    s0 = padded.strides[0]
    wins = np.lib.stride_tricks.as_strided(padded, shape=(n_frames, 2048), strides=(HOP_SIZE * s0, s0))
    rms = np.sqrt(np.mean(wins * wins, axis=1) + 1e-18)
    pk = float(np.max(rms))
    if pk < 1e-6:
        return np.zeros((n_frames,), dtype=np.float32)
    held = np.empty(n_frames, dtype=np.float32)
    for t in range(n_frames):
        held[t] = float(np.max(rms[max(0, t - hold_frames + 1) : t + 1]))
    thr = max(1e-5, pk * (10.0 ** (thresh_db / 20.0)))
    return (held > thr).astype(np.float32)


def generate_mixture_scene(
    pool: AudioPool,
    rng: np.random.Generator,
    duration_s: float = 12.0,
) -> tuple[np.ndarray, np.ndarray, str]:
    """Synthesize one multi-label 48 kHz stereo scene and causal frame labels (T, 3)."""
    n_samples = int(duration_s * SAMPLE_RATE)
    n_frames = n_samples // HOP_SIZE
    speech_stem = np.zeros((n_samples, 2), dtype=np.float32)
    sing_stem = np.zeros((n_samples, 2), dtype=np.float32)
    app_stem = np.zeros((n_samples, 2), dtype=np.float32)
    music_stem = np.zeros((n_samples, 2), dtype=np.float32)

    p = float(rng.random())
    has_owned = pool.has_owned()

    def make_music_bed(bed_kind: str | None = None) -> tuple[np.ndarray, bool]:
        if bed_kind is None:
            bed_kind = str(rng.choice(["pad", "chorus_pad", "organ", "piano", "guitar", "band"]))
        if has_owned:
            if bed_kind in ("pad", "chorus_pad") and rng.random() < 0.45:
                rec = "pads" if rng.random() < 0.60 else "piano_pads"
                return pool.sample_storm_tamer_bed(n_samples, rng, rec), True
            if bed_kind == "piano" and rng.random() < 0.48:
                rec = "piano" if rng.random() < 0.55 else "piano_pads"
                return pool.sample_storm_tamer_bed(n_samples, rng, rec), True
            if bed_kind == "guitar" and rng.random() < 0.35:
                return pool.sample_storm_tamer_bed(n_samples, rng, "egtr"), True
            if bed_kind == "band" and rng.random() < 0.50:
                rec = str(rng.choice(["full_band", "band_rhythm", "keys_swells", "piano_pads"]))
                return pool.sample_storm_tamer_bed(n_samples, rng, rec), True
        if bed_kind == "pad":
            return _synth_pad_or_organ(n_samples, rng, is_organ=False, chorused_worship=False), False
        if bed_kind == "chorus_pad":
            return _synth_pad_or_organ(n_samples, rng, is_organ=False, chorused_worship=True), False
        if bed_kind == "organ":
            if pool.by_cls.get("inst_organ") and rng.random() < 0.55:
                org = pool.sample_concat(["inst_organ"], n_samples, rng, min_gap_s=0.02, max_gap_s=0.2)
                return _schroeder_reverb(org, rng, rt60_s=1.0, wet=0.25), False
            return _synth_pad_or_organ(n_samples, rng, is_organ=True), False
        if bed_kind == "piano":
            if pool.by_cls.get("inst_piano") and rng.random() < 0.65:
                pn = pool.sample_concat(["inst_piano"], n_samples, rng, min_gap_s=0.05, max_gap_s=0.35)
                return _schroeder_reverb(pn, rng, rt60_s=0.8, wet=0.2), False
            return _synth_piano_sequence(n_samples, rng), False
        if bed_kind == "guitar":
            if pool.by_cls.get("inst_guitar") and rng.random() < 0.55:
                g = pool.sample_concat(["inst_guitar"], n_samples, rng, min_gap_s=0.05, max_gap_s=0.35)
                return _schroeder_reverb(g, rng, rt60_s=0.6, wet=0.2), False
            return _synth_plucked_guitar_sequence(n_samples, rng, with_wah=(rng.random() < 0.25)), False
        if pool.by_cls.get("inst_drums") and rng.random() < 0.50:
            dr = pool.sample_concat(["inst_drums"], n_samples, rng, min_gap_s=0.02, max_gap_s=0.2)
            pad = _set_rms_db(_synth_pad_or_organ(n_samples, rng, chorused_worship=True), -22.0)
            return _set_rms_db(_pan_stereo(dr, width=0.25, rng=rng), -19.0) + pad, False
        return _synth_band_groove(n_samples, rng), False

    if p < 0.12:
        # 1. Dry / reverberant / transition / PA nat-mic speech [1, 0, 0]
        scenario = "speech_dry_or_trans"
        sp = pool.sample_concat(["speech"], n_samples, rng, min_gap_s=0.12, max_gap_s=1.3)
        if rng.random() < 0.28:
            cut = int(rng.uniform(4.5, 8.0) * SAMPLE_RATE)
            sp[cut:] = 0.0
            bed_raw, _ = make_music_bed()
            bed = _set_rms_db(bed_raw, rng.uniform(-24.0, -15.0))
            music_stem[cut:] = bed[cut:]
            scenario = "speech_to_music"
        sp_st = _schroeder_reverb(sp, rng, rt60_s=rng.uniform(0.25, 1.2), wet=rng.uniform(0.0, 0.35))
        if rng.random() < 0.35:
            m = np.mean(sp_st, axis=1)
            sp_st = np.column_stack([m, m])
        speech_stem = _apply_foh_chain(_set_rms_db(sp_st, -20.0), rng, telephone=False, sibilant_boost=(rng.random() < 0.30))
        if rng.random() < 0.30 and pool.by_cls.get("amb_nat_noise"):
            # Add PA nat-mic / room hubbub / paper rustle under speech (applause=0!)
            nat = _pan_stereo(pool.sample_concat(["amb_nat_noise"], n_samples, rng, min_gap_s=0.0, max_gap_s=0.2), width=0.3, rng=rng)
            music_stem += _set_rms_db(nat, -20.0 - float(rng.uniform(8.0, 18.0)))

    elif p < 0.21:
        # 2. Whisper or Telephone bandpass speech [1, 0, 0]
        is_tele = rng.random() < 0.50
        scenario = "speech_telephone" if is_tele else "speech_whisper"
        cls_src = ["speech"] if is_tele else ["speech_whisper", "speech_whisper", "speech"]
        sp = pool.sample_concat(cls_src, n_samples, rng, min_gap_s=0.12, max_gap_s=1.0)
        sp_st = _pan_stereo(sp, pan=0.0, width=0.0)
        speech_stem = _apply_foh_chain(_set_rms_db(sp_st, rng.uniform(-25.0, -18.0)), rng, telephone=is_tele)
        if rng.random() < 0.40:
            snr = rng.uniform(-6.0, 6.0)
            bed_raw, _ = make_music_bed("chorus_pad")
            music_stem = _set_rms_db(bed_raw, -22.0 - snr)

    elif p < 0.38:
        # 3. Speech over Pads / Music / Walk-on Beds (-12 to +6 dB SNR) [1, 0, 0]
        scenario = "speech_over_bed"
        sp = pool.sample_concat(["speech", "speech", "speech_whisper"], n_samples, rng, min_gap_s=0.15, max_gap_s=1.3)
        sp_st = _schroeder_reverb(sp, rng, rt60_s=rng.uniform(0.3, 1.1), wet=rng.uniform(0.05, 0.25))
        sp_st = _apply_foh_chain(_set_rms_db(sp_st, -20.0), rng, telephone=(rng.random() < 0.15), sibilant_boost=(rng.random() < 0.25))
        snr_db = float(rng.uniform(-12.0, 6.0))
        bed_raw, _ = make_music_bed()
        bed = _set_rms_db(bed_raw, -20.0 - snr_db)
        if rng.random() < 0.25:
            sp_m = np.mean(sp_st, axis=1)
            bd_m = np.mean(bed, axis=1)
            sp_st = np.column_stack([sp_m, sp_m])
            bed = np.column_stack([bd_m, bd_m])
        if rng.random() < 0.25 and pool.by_cls.get("amb_nat_noise"):
            nat = _pan_stereo(pool.sample_concat(["amb_nat_noise"], n_samples, rng, min_gap_s=0.0, max_gap_s=0.2), width=0.3, rng=rng)
            bed += _set_rms_db(nat, -20.0 - float(rng.uniform(8.0, 16.0)))
        speech_stem = sp_st
        music_stem = bed

    elif p < 0.61:
        # 4. Singing (Public VocalSet/FSD, Articulated, Owned Dry Ghosts + Wet Storm Tamer) [0, 1, 0]
        if has_owned and rng.random() < 0.48:
            if rng.random() < 0.50:
                scenario = "singing_owned_dry"
                sg, is_dry = pool.sample_ghosts_vocals(n_samples, rng)
                if is_dry:
                    sg = _set_rms_db(sg, -19.0)
                    if rng.random() < 0.5:
                        sos = signal.butter(2, rng.uniform(70.0, 120.0) / (SAMPLE_RATE * 0.5), "high", output="sos")
                        sg = np.column_stack(
                            [signal.sosfilt(sos, sg[:, 0]), signal.sosfilt(sos, sg[:, 1])]
                        ).astype(np.float32)
                else:
                    sg_rev = _schroeder_reverb(np.mean(sg, axis=1), rng, rt60_s=rng.uniform(0.45, 1.3), wet=rng.uniform(0.15, 0.35))
                    sg = _apply_foh_chain(_set_rms_db(0.5 * sg + 0.5 * sg_rev, -19.0), rng)
            else:
                scenario = "singing_owned_wet"
                # Wet post-EQ/comp/reverb vocals: NO extra reverb or FOH EQ!
                sg = _set_rms_db(pool.sample_storm_tamer_vocals(n_samples, rng), -19.0)
                if rng.random() < 0.20:
                    m = np.mean(sg, axis=1)
                    sg = np.column_stack([m, m])
            if rng.random() < 0.78:
                snr_db = float(rng.uniform(-10.0, 8.0))
                if rng.random() < 0.65:
                    rec = str(rng.choice(["piano_pads", "keys_swells", "full_band", "pads"]))
                    bed_raw = pool.sample_storm_tamer_bed(n_samples, rng, rec)
                else:
                    bed_raw, _ = make_music_bed()
                music_stem = _set_rms_db(bed_raw, -19.0 - snr_db)
                scenario += "_over_bed"
        else:
            r_sg = float(rng.random())
            if r_sg < 0.35:
                scenario = "choir"
                sg = pool.build_choir(n_samples, rng, n_voices=int(rng.integers(3, 6)))
            elif r_sg < 0.65:
                scenario = "singing"
                sg_mono = pool.sample_concat(["singing"], n_samples, rng, min_gap_s=0.08, max_gap_s=0.7)
                sg = _schroeder_reverb(sg_mono, rng, rt60_s=rng.uniform(0.4, 1.4), wet=rng.uniform(0.1, 0.4))
            else:
                scenario = "singing_articulated"
                sg = _synth_articulated_singing(n_samples, rng)
                if rng.random() < 0.35:
                    sg_real = _schroeder_reverb(
                        pool.sample_concat(["singing"], n_samples, rng, min_gap_s=0.08, max_gap_s=0.7),
                        rng, rt60_s=0.9, wet=0.25,
                    )
                    sg = _set_rms_db(sg, -19.0) + _set_rms_db(sg_real, -25.0)
            sg = _apply_foh_chain(_set_rms_db(sg, -19.0), rng)
            if rng.random() < 0.70:
                snr_db = float(rng.uniform(-12.0, 8.0))
                bed_raw, _ = make_music_bed()
                music_stem = _set_rms_db(bed_raw, -19.0 - snr_db)
                scenario += "_over_bed"
        sing_stem = sg
        if rng.random() < 0.06:
            sp = pool.sample_concat(["speech"], n_samples, rng, min_gap_s=0.5, max_gap_s=2.0)
            speech_stem = _set_rms_db(_pan_stereo(sp), -22.0)
            scenario += "+speech"

    elif p < 0.90:
        # 5. Pure Instrumental / Chorused Pads / Worship Stems / Nat-Mic Noise Hard Negatives [0, 0, 0]
        r = float(rng.random())
        skip_foh_reverb = False
        r_sax, r_gtr, r_flt, r_pno = (0.24, 0.46, 0.60, 0.74) if has_owned else (0.26, 0.50, 0.65, 0.76)
        if r < r_sax:
            # Saxophone & Brass solo / quintet (longer sustained/legato + vibrato + TinySOL!)
            scenario = "inst_sax_brass_quintet"
            rsx = float(rng.random())
            if rsx < 0.35:
                music_stem = _pan_stereo(_synth_legato_sax_melody(n_samples, rng).mean(axis=1), pan=rng.uniform(-0.3, 0.3), width=0.25, rng=rng)
            else:
                v_cnt = 1 if rng.random() < 0.45 else int(rng.integers(2, 6))
                music_stem = pool.build_tinysol_ensemble(
                    n_samples, rng, ["inst_sax", "inst_brass"], voices=v_cnt, articulated=(rng.random() < 0.45)
                )
            if rng.random() < 0.40:
                pad_raw, _ = make_music_bed(str(rng.choice(["chorus_pad", "piano", "band"])))
                pad = _set_rms_db(pad_raw, -26.0)
                music_stem = _set_rms_db(music_stem, -19.0) + pad
        elif r < r_gtr:
            # Plucked / acoustic / electric / wah guitar hard negatives
            scenario = "inst_guitar"
            rg = float(rng.random())
            if has_owned and rg < 0.28:
                music_stem = pool.sample_storm_tamer_bed(n_samples, rng, "egtr")
                skip_foh_reverb = True
            elif rg < (0.55 if has_owned else 0.45):
                music_stem, skip_foh_reverb = make_music_bed("guitar")
            elif rg < (0.78 if has_owned else 0.70):
                music_stem = _synth_plucked_guitar_sequence(n_samples, rng, with_wah=False)
            else:
                music_stem = _synth_plucked_guitar_sequence(n_samples, rng, with_wah=True)
        elif r < r_flt:
            # Flute / Winds / Bowed Strings
            scenario = "inst_flute_winds"
            if rng.random() < 0.40:
                music_stem = _synth_flute_melody(n_samples, rng)
            else:
                music_stem = pool.build_tinysol_ensemble(
                    n_samples, rng, ["inst_flute", "inst_wind", "inst_bowed"], voices=int(rng.integers(1, 4)), articulated=(rng.random() < 0.6)
                )
        elif r < r_pno:
            # Piano / Keys / Organ (incl. Storm Tamer Nord/Verby/Delay Piano with NO double-reverb)
            scenario = "inst_piano"
            if has_owned and rng.random() < 0.45:
                rec = "piano" if rng.random() < 0.65 else "piano_pads"
                music_stem = pool.sample_storm_tamer_bed(n_samples, rng, rec)
                skip_foh_reverb = True
            elif pool.by_cls.get("inst_piano") and rng.random() < 0.65:
                music_stem, skip_foh_reverb = make_music_bed("piano")
            elif rng.random() < 0.7:
                music_stem = _synth_piano_sequence(n_samples, rng)
            else:
                music_stem, skip_foh_reverb = make_music_bed("organ")
        elif r < 0.90:
            # Worship Pads / Keys+Swells / Full Worship Band (anti-singing & anti-speech hard negatives!)
            scenario = "inst_band_or_pad"
            if has_owned and rng.random() < 0.55:
                rec = str(rng.choice(["pads", "pads", "piano_pads", "keys_swells", "band_rhythm", "full_band"]))
                music_stem = pool.sample_storm_tamer_bed(n_samples, rng, rec)
                skip_foh_reverb = True
            else:
                music_stem, skip_foh_reverb = make_music_bed(str(rng.choice(["chorus_pad", "chorus_pad", "band", "pad", "organ"])))
                if rng.random() < 0.35:
                    pn = _set_rms_db(_synth_piano_sequence(n_samples, rng), -24.0)
                    music_stem = _set_rms_db(music_stem, -19.0) + pn
        else:
            # PA Nat-Mic / Paper / Room / Broadband Noise negatives (applause = 0!)
            scenario = "ambient_nonvoice"
            amb = pool.sample_concat(["amb_nat_noise"], n_samples, rng, min_gap_s=0.02, max_gap_s=0.25)
            music_stem = _pan_stereo(amb, pan=0.0, width=0.3, rng=rng)

        music_stem = _set_rms_db(music_stem, -19.0)
        if not skip_foh_reverb:
            music_stem = _apply_foh_chain(music_stem, rng)
        elif rng.random() < 0.15:
            m = np.mean(music_stem, axis=1)
            music_stem = np.column_stack([m, m])

    else:
        # 6. Applause / Crowd [0, 0, 1] and Speech + Applause [1, 0, 1]
        scenario = "applause"
        ap1 = pool.sample_concat(["applause"], n_samples, rng, min_gap_s=0.0, max_gap_s=0.15)
        ap2 = pool.sample_concat(["applause"], n_samples, rng, min_gap_s=0.0, max_gap_s=0.2)
        ap = _pan_stereo(ap1, pan=-0.35, width=0.3, rng=rng) + _pan_stereo(ap2, pan=0.35, width=0.3, rng=rng)
        app_stem = _schroeder_reverb(np.mean(ap, axis=1), rng, rt60_s=1.2, wet=0.35) * 0.5 + ap * 0.5
        app_stem = _set_rms_db(app_stem, -19.0)
        if rng.random() < 0.40:
            scenario = "speech_over_applause"
            sp = pool.sample_concat(["speech"], n_samples, rng, min_gap_s=0.2, max_gap_s=1.0)
            snr = float(rng.uniform(-4.0, 9.0))
            speech_stem = _set_rms_db(_pan_stereo(sp), -19.0 + snr)

    # Silence-onset symmetry across ALL classes (16% lead silence, 12% mid pause > 3.01 s)
    psil = float(rng.random())
    if psil < 0.16:
        cut = int(rng.uniform(1.5, 4.5) * SAMPLE_RATE)
        for st in (speech_stem, sing_stem, app_stem, music_stem):
            st[:cut] = 0.0
    elif psil < 0.28:
        t_a = int(rng.uniform(2.2, 4.2) * SAMPLE_RATE)
        t_b = min(n_samples - int(2.0 * SAMPLE_RATE), t_a + int(rng.uniform(3.2, 4.4) * SAMPLE_RATE))
        if t_b > t_a + SAMPLE_RATE:
            # On 50% of pure instrumental scenes with mid-pause, place speech before the pause
            # so the model trains on speech -> >=3s silence -> instrument re-entry transitions.
            if p >= 0.61 and p < 0.90 and rng.random() < 0.55 and pool.by_cls.get("speech"):
                pre_sp = pool.sample_concat(["speech"], n_samples, rng, min_gap_s=0.05, max_gap_s=0.4)
                pre_sp_st = _apply_foh_chain(_set_rms_db(_pan_stereo(pre_sp), -20.0), rng)
                speech_stem[:t_a] = pre_sp_st[:t_a]
                music_stem[:t_a] = 0.0
                scenario += "_after_sp"
            fade = int(0.015 * SAMPLE_RATE)
            for st in (speech_stem, sing_stem, app_stem, music_stem):
                st[t_a - fade : t_a] *= np.linspace(1.0, 0.0, fade, dtype=np.float32)[:, None]
                st[t_a:t_b] = 0.0
                st[t_b : t_b + fade] *= np.linspace(0.0, 1.0, fade, dtype=np.float32)[:, None]

    mix = speech_stem + sing_stem + app_stem + music_stem
    pk = float(np.max(np.abs(mix)))
    if pk > 0.85:
        scale = 0.85 / pk
        mix *= scale
        speech_stem *= scale
        sing_stem *= scale
        app_stem *= scale

    trim_db = float(rng.uniform(-18.0, 18.0))
    trim_lin = 10.0 ** (trim_db / 20.0)
    mix = np.clip(mix * trim_lin, -0.99, 0.99).astype(np.float32)

    y_sp = _stem_frame_labels(speech_stem)
    y_sg = _stem_frame_labels(sing_stem)
    y_ap = _stem_frame_labels(app_stem)
    labels = np.stack([y_sp, y_sg, y_ap], axis=1).astype(np.float32)
    assert labels.shape == (n_frames, 3)
    return mix, labels, scenario


def build_or_load_split_cache(
    manifest: dict[str, Any],
    split: str,
    n_scenes: int,
    seed: int,
    force: bool = False,
) -> tuple[list[dict[str, np.ndarray]], np.ndarray, list[str]]:
    """Precompute raw C_in=35 features & frame labels for a split."""
    cache_path = MIX_DIR / f"{split}_cache_n{n_scenes}_s{seed}_v5.npz"
    meta_path = MIX_DIR / f"{split}_meta_n{n_scenes}_s{seed}_v5.json"
    if cache_path.exists() and meta_path.exists() and not force:
        npz = np.load(cache_path)
        meta = json.loads(meta_path.read_text())
        mel, cr, fl, ct, act, rep = npz["mel"], npz["cr"], npz["fl"], npz["ct"], npz["act"], npz["rep"]
        raws = [
            {
                "mel_db": mel[i],
                "center_ratio": cr[i],
                "flatness": fl[i],
                "contrast": ct[i],
                "active": act[i],
                "reprime_edge": rep[i],
            }
            for i in range(n_scenes)
        ]
        return raws, npz["labels"], meta["scenarios"]

    MIX_DIR.mkdir(parents=True, exist_ok=True)
    pool = AudioPool(manifest, split)
    rng = np.random.default_rng(seed)
    raws: list[dict[str, np.ndarray]] = []
    labels_list: list[np.ndarray] = []
    scenarios: list[str] = []

    print(f"[dataset] Generating {n_scenes} {split} scenes (12 s each, v5, owned={pool.has_owned()})...", flush=True)
    for i in range(n_scenes):
        mix, lbl, scen = generate_mixture_scene(pool, rng, duration_s=12.0)
        raw = extract_raw_frames(mix)
        lbl_masked = lbl * raw["active"][:, None].astype(np.float32)
        raws.append(raw)
        labels_list.append(lbl_masked)
        scenarios.append(scen)
        if (i + 1) % 300 == 0 or (i + 1) == n_scenes:
            print(f"  {split}: {i + 1}/{n_scenes} scenes", flush=True)

    labels_arr = np.stack(labels_list, axis=0).astype(np.float32)
    np.savez(
        cache_path,
        mel=np.stack([r["mel_db"] for r in raws], axis=0),
        cr=np.stack([r["center_ratio"] for r in raws], axis=0),
        fl=np.stack([r["flatness"] for r in raws], axis=0),
        ct=np.stack([r["contrast"] for r in raws], axis=0),
        act=np.stack([r["active"] for r in raws], axis=0),
        rep=np.stack([r["reprime_edge"] for r in raws], axis=0),
        labels=labels_arr,
    )
    meta_path.write_text(json.dumps({"scenarios": scenarios}))
    return raws, labels_arr, scenarios


if __name__ == "__main__":
    m = download_public_corpus()
    print("Downloaded commercial-safe manifest summary:", json.dumps(m["sources"], indent=2))
    print("Total usable verified clips:", len(m["items"]))
