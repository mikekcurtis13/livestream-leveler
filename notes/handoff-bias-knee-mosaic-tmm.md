---
artifact_contract: "ce-handoff/v1"
created_at: "2026-08-19T12:31:38Z"
title: "Run the 0.50-0.60 dialog-bias knee on Mosaic and TMM"
summary: "Cloud session shipped a decisive bias smoothstep but could not see the Google Drive captures; a local session must bench it against Mosaic and TMM."
keywords: ["bias-knee", "mosaic", "tmm", "dialog-bias", "meter-trust"]
cwd: "/workspace"
resume_focus: "Bench v1.0.4 linear bias vs the 0.50-0.60 knee on Mosaic and TMM. Success = confident speech stays fast and fully on; ambiguous/mid hangs go dark or snap rather than park at half-scale. Do not change the detector. Retune the knee only if a keep window regresses."
repository: "mikekcurtis13/livestream-leveler"
repo_root_sha: "f94bc1287c6109907fc17ee5fe059d9460e0b362"
branch: "cursor/decisive-dialog-bias-77df"
head: "b458a7d"
---

# Bias knee vs Mosaic / TMM

This file was written on a **cloud VM** that cannot see Google Drive. Resume it on the Mac that has the Mosaic and TMM wavs.

## Objective

Michael wants the dialog-bias **meter to be trustworthy**: stay dark when the detector is unsure, snap on when it actually knows. The detector stays at **v1.0.4** (gap-depth veto). This branch only changes how `scoreEnv` becomes bias LU.

Do **not** port the re-entry cooldown. Do **not** add occupancy / F0 / meter vetoes. Those are closed in `docs/solutions/design-patterns/dialog-bias-temporal-hardening-limits.md`.

## Checkout

```bash
cd ~/Git/mkc/livestream-leveler
git fetch origin cursor/decisive-dialog-bias-77df
git checkout cursor/decisive-dialog-bias-77df
```

HEAD should be `b458a7d` (or a later commit on this branch). Worktrees, if you use one: `~/Git/mkc/worktrees/cursor/decisive-dialog-bias-77df`.

## What already landed

In `source/dsp/AgcLoop.h`:

```text
kBiasUnsureScore = 0.50
kBiasSureScore   = 0.60
biasConf = smoothstep01(scoreEnv, 0.50, 0.60)
biasTargetDb = effDialogBias * biasConf * sectionGate
```

Same curve on Learn's `lastBiasAsymptoteDb`. Detector / section machine / gap veto unchanged.

Python bench: `analysis/dialog_detector_gapatt.py` (`bias_map="step"`, defaults `bias_lo=0.50`, `bias_hi=0.60`). Default `bias_map` is still `"linear"` so A/B is explicit.

C++ tests (`testAgcDialogBiasIsDecisiveOnConfidentSpeech` plus existing walk-on/presenter) passed on the cloud box. Class fixtures passed. **Captures were not run.**

## Product rule (authoritative)

From Michael, 18 Aug 2026: don't flutter / hang at half-scale when unsure. A 1–2 dB weighting trade is fine. Move quickly when it really knows. Judge **meter behavior** (engages, mid-bias time, visible LU) as much as audio. See machine-local project memory if present: `~/.cursor/memory/projects/-Users-michaelcurtis-Git-mkc-livestream-leveler/memory/dialog-bias-meter-trust.md`.

Binary **section** latch is rejected (scorecard: inherited guitar tail gets full-knob duck). This knee gates on **score**, not on section-held.

## Where mid-hang actually is (class fixtures, already measured)

Linear `DBIAS * scoreEnv` parks the meter when a section is held and score sits mid:

| case | what it is |
| whisper | parked mid (score median 0.64, 48% of window in 1.5–5 LU) |
| speech→guitar | leftover mid score on a 20 s inherited section (p90 0.34) |
| wide spoken | mix of parked mid + release tails |
| dry sung | **not** a mid hang — score ~1.0; a curve cannot dim a confident false positive |

Knee 0.50–0.60 on those fixtures: spoken unchanged at 5.07 LU; whisper 3.24→3.81 LU and less parked; wide spoken 5.40→5.99 LU; guitar tail 1.61→1.38 LU. Sung stays fully on.

A first cloud pass used 0.55–0.85 and **failed** C++ walk-on/presenter tests (speech-like score ~0.68 never reached “sure”). Do not go back to a high `bias_hi` without re-running those tests.

## Machine-local captures (Mac)

Google Drive (needed):

- Mosaic: `/Users/michaelcurtis/Library/CloudStorage/GoogleDrive-michael@producedbymkc.com/My Drive/01 Projects/Livestream Leveler/Mosaic Recordings/Mosaic_Pre Leveler.wav`
- TMM: `/Users/michaelcurtis/Library/CloudStorage/GoogleDrive-michael@producedbymkc.com/My Drive/01 Projects/Livestream Leveler/TMM Raw with Nats.wav`

Optional Aug 15 cuts (if `analysis/dialog_bias_bakeoff/out/` exists locally): `mosaic_aug15_a.wav` / `_b.wav` / `_c.wav`.

Env: `analysis/.venv/bin/python`. Feature cache: **`/tmp/gapatt_cache`** (windowed gap depth). Do **not** use `/tmp/gapatt_cache2` (stale tracker-form features).

## Match shipped C++ gap veto in Python

`Variant` defaults do **not** match `AgcLoop.h`. For every capture run:

```python
GAP = dict(gap_gate=True, gap_lo=0.82, gap_hi=0.92, gap_need_nobed=False)
linear = Variant("linear", **GAP, bias_map="linear")
knee   = Variant("knee",   **GAP, bias_map="step", bias_lo=0.50, bias_hi=0.60)
```

`gap_need_nobed=True` is a Python-only extra and is **not** in C++.

## Windows to measure

Keep vs reject from `analysis/dialog_bias_bakeoff.py` `MOSAIC_WINDOWS`, plus TMM and the two Mosaic spots that decided the cooldown rejection.

**Keep (must stay fast and on):**

- Mosaic handheld 166–186, intimate prayer 315–335, two_pastor 1710–1730, sermon 1791–1811
- TMM walk-on 580–640, presenter 650–700 (linear first-on edges were about 595.5 and 655.9)
- Aug 15 scripture/sermon 128–180 on `mosaic_aug15_b.wav` if present

**Reject / meter-trust:**

- Mosaic chorus 659–669, down chorus 1137–1147, prechorus 1382–1402, tender acoustic 1511–1521
- Aug 15 a cappella 58–128 on `mosaic_aug15_b.wav` if present (v1.0.4 gap still allows one brief engage; the knee should not make that blip *larger*)

**Unsure spots (score/raw mid; dark is in-policy):**

- Mosaic 19:33 → window 1168–1185. Prior linear: raw p90 ~0.50, section 76%, 3.5 LU. Cooldown zeroed it; knee should **dim** the mid hold, not necessarily match cooldown.
- Mosaic 27:52 → window 1668–1685. Prior linear: raw p90 ~0.52, section 100%, ~4.4 LU, 18% ambiguous; with gap, 65% ambiguous / 3.5 LU. This is the held-unsure hang. Knee should collapse bias while score < 0.50 and snap if score clears 0.60.

Report per window, linear vs knee: `section_frac`, `n_engages`, `bias_mean`, `bias_std`, `bias_visible` (≥1 LU), `mid_bias_frac` (section and 1.5–5 LU), `ambiguous_frac`, `parked_mid_frac`, first-on delay vs linear (LOST / seconds).

Then a **full-capture occupancy** pass on both wavs (chunked, 120 s preroll, like `/tmp/gapatt_fullscan.py` if it still exists locally): fraction of time with mid-bias, fraction with section-on and score in 0.25–0.55. Audit any new LOST keep-like spans by listening, especially Mosaic 19:33 and 27:52.

## Suggested runner

Write a one-off at `/tmp/bias_knee_captures.py` (do not add a new repo script unless Michael asks). Reuse `extract_features` / `run_variant` / `window_metrics` from `analysis/dialog_detector_gapatt.py`. Cache npz under `/tmp/gapatt_cache` with keys `{stem}_{start:.1f}_{end:.1f}.npz`. `pitch=False`. Preroll 120 s on Mosaic/TMM windows so cache keys can match earlier gapatt extracts if present.

Verdict bars from the bakeoff (`keep`: section ≥ 0.40 and bias_mean ≥ 3.0; `reject`: section < 0.25 and bias_mean < 2.0) are **guide rails**, not product law. A keep window that stays engaged with slightly lower mean LU but much less mid-park can still be a win. A keep window that **loses** first-sentence timing or goes dark while `raw` p90 ≥ 0.95 is a fail.

## Pass / fail for this session

Pass:

- TMM walk-on / presenter and Mosaic sermon / prayer / handheld: first-on delay vs linear within ~0.3 s, still clearly on (bias_mean not collapsed)
- 27:52 mid-bias time drops (the hang dies)
- Full-capture mid-bias occupancy drops; any newly dark spans are unsure (raw p90 < 0.95), not missed announcements
- No C++ change required if that holds — **stop and report**

Fail / retune only the knee (not the detector):

- Confident speech (raw p90 ≥ 0.95) goes dark or late
- A cappella / sung meter gets *more* mid-park or more engages

If you retune, stay in a **narrow** smoothstep around 0.55 (width ~0.10). Re-run `StreamLevelerTests` after any C++ constant change (`CC=gcc CXX=g++` only matters on the Linux cloud image; on the Mac the default toolchain is fine). Do not bump the version.

Optional if numbers look good and the wavs are handy: `StreamLevelerRender` on a short Mosaic excerpt for listening. Not required to close the bench.

## Authoritative pointers

- `source/dsp/AgcLoop.h` — `kBiasUnsureScore` / `kBiasSureScore`, `updateEffectiveTarget`
- `analysis/dialog_detector_gapatt.py` — `Variant.bias_map`, `window_metrics`
- `analysis/dialog_bias_bakeoff.py` — `MOSAIC_WINDOWS`
- `docs/solutions/design-patterns/dialog-bias-temporal-hardening-limits.md` — do not reopen cooldown / occupancy / event memory
- `tests/StreamLevelerTests.cpp` — `testAgcDialogBiasIsDecisiveOnConfidentSpeech`
- Class-fixture log (cloud-only artifact, not on the Mac): `/opt/cursor/artifacts/bias_knee_bench.log`
