---
title: Temporal hardening does not separate sung and spoken dialog-bias entries
date: 2026-08-18
category: design-patterns
module: Dialog-bias detector
problem_type: design_pattern
component: testing_framework
severity: medium
applies_when:
  - Tuning dialog-bias rejection for sung vocals in mixed program material
tags: [audio-dsp, dialog-bias, sung-vocals, speech-detection, gap-depth, regression-testing]
---

# Temporal hardening does not separate sung and spoken dialog-bias entries

> **Historical design note (pre-v1.1.0):** Recorded before the `NeuralVad` (`PhysicsHybrid`) classifier was added in v1.1.0 (`source/dsp/NeuralVad.h`). Kept as a record of why heuristic temporal entry gates were rejected in `source/dsp/AgcLoop.h`.

## Context

The Mixed-mode detector can classify some a-cappella singing as dialog. That
applies dialog bias to material that should retain music treatment. The
existing detector deliberately favors speech continuity, including the first
announcement or prayer after music, so a fix must reject singing without
delaying or suppressing those transitions.

The class-fixture results in
`analysis/dialog_bias_bakeoff_scorecard.txt` cover the earlier meter, parked-F0,
and latch variants. This follow-up tested four temporal policies against the
a-cappella failure, a sermon transition, the TMM presenter transition, verified
post-song speech in Mosaic, and the existing synthetic and real-capture
regression windows.

The folded checkout also contains the v1.0.4 gap-depth veto. That change is
outside this document's rejected set: it adds independent envelope-shape
evidence from a trailing valley/peak window instead of delaying detector state.

## Guidance

Do not add any of these four policies to `source/dsp/AgcLoop.h`:

1. **Syllabic-occupancy entry gate.** Requiring sustained occupancy removed the
   a-cappella entries, but delayed the sermon by 3.42 seconds and the TMM
   presenter by 5.39 seconds. A sweep of 135 rise, fall, and threshold
   combinations found no acceptable separation; the best candidate that kept
   the a-cappella and sermon results still delayed TMM by 3.76 seconds. Applying
   the gate globally also regressed prayer, whisper, remote, and wide speech.

2. **Ambiguous-exit re-entry cooldown.** A 90-second cooldown with escape after
   one second of raw score at or above 0.95 initially looked successful:
   a-cappella entries fell from six to zero, mean bias fell from 1.93 LU to
   0.004 LU, the sermon moved only 0.32 seconds later, and the TMM presenter
   moved 0.5 seconds earlier. Full-capture comparison exposed the failure:
   detector state differed over 0.64% of TMM and 3.75% of Mosaic, including
   real post-song speech. Tiny and Base Whisper both confirmed spoken content
   at Mosaic 19:33 ("We are children of God...") and 27:52 ("All right. Thank
   you..."). The cooldown therefore recreates the missed-announcement behavior
   the current detector is designed to avoid.

3. **Held-vowel event memory.** Strong settings removed all a-cappella entries,
   but delayed the sermon by about seven seconds and completely missed the
   verified post-song speech at Mosaic 27:52. Weaker settings preserved more
   speech but still allowed 4-5 LU a-cappella bias bursts.

4. **Post-music bias confirmation.** Delaying only bias, rather than section
   detection, for four seconds reduced mean a-cappella bias to 0.52 LU, but one
   5 LU burst remained and post-song speech fell below the established keep
   threshold. Longer confirmation periods worsened speech behavior.

Keep the folded v1.0.4 gap-depth detector as the current direction; do not layer
these temporal policies on top. Retuning them is not a useful next step: sung
and spoken vocals overlap in the temporal cues available here. Further work
requires materially independent evidence, such as another envelope-shape cue or
a semantic vocal-mode classifier, or a product policy that explicitly accepts
missed first-sentence speech.

## Why This Matters

The current section machine enters after sustained confidence and holds through
speech gaps so presenters do not walk up in level sentence by sentence.
Temporal vetoes improve sung-vocal rejection by weakening that continuity
guarantee. The real-capture checks showed that this is not merely a threshold
tradeoff: the same post-music patterns occur in legitimate announcements,
prayer, and conversational speech.

The gap-depth veto is the useful counterexample. Its trailing 1.5-second
valley/peak measure distinguishes held vowels and room tail from articulated
speech before the section policy runs. It adds evidence rather than making
speech wait longer to prove itself.

Documenting the negative results prevents repeated tuning of policies that
appear successful on the target a-cappella clip but fail when whole services
and verified transition content are inspected.

## When to Apply

- When a future detector change proposes occupancy, cooldown, event memory, or
  delayed-bias logic to distinguish singing from speech.
- When evaluating a target-window improvement that may remove short detections
  elsewhere in a complete service.
- When deciding whether an acoustic cue is independent enough to justify
  another experiment.

## Examples

A candidate is not acceptable merely because it removes all a-cappella entries.
It must also preserve:

- first-sentence timing on the sermon and TMM presenter transitions;
- Mosaic post-song speech around 19:33 and 27:52;
- the keep/reject criteria defined in
  `analysis/dialog_bias_bakeoff_scorecard.txt`; and
- full-capture behavior, with removed spans audited for content rather than
  assumed to be singing.

All four policies above were implemented only in the Python bench and removed
after evaluation. No C++ detector changes resulted from those tests. The
separate gap-depth veto was folded in from the checkout and is not one of the
rejected temporal policies.

## Related

- `source/dsp/AgcLoop.h`
- `source/dsp/NeuralVad.h` (v1.1.0 neural voice classifier that superseded scalar temporal heuristics)
