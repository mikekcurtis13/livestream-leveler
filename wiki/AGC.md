# AGC and voice

[Home](Home.md) · [Signal chain](Signal-Chain.md)

`source/dsp/AgcLoop.h` is a single broadband leveler:

K-weighted detector → smoothed mean-square → dB ballistics → gain.

A noise gate freezes that gain when K-weighted loudness is under `gateLufs` (the Floor parameter, default −40 LUFS), with hysteresis. That is what stops the loop from lifting room tone between cues.

Voice Offset (parameter `voiceBias`, default 7, range 0…10) is the maximum dialog bias in LU. On speech the effective target sits that far under the music target, so a person does not jump out of the band at the same LUFS reading. Zero means leave the voice on the music target. The knob does not switch the compressor back to music ballistics — a latched voice section still takes the voice compressor.

## What counts as voice

Since v1.1.0, voice detection combines a causal pure-C++20 1D-TCN classifier (`source/dsp/NeuralVad.h`, static weights in `source/dsp/NeuralVadWeights.h`, trained via `analysis/neural_vad/`) with the scalar acoustic detector (`PhysicsHybrid` inside `source/dsp/AgcLoop.h`). `SpectralFlatness` computes both the 35-feature frame for `NeuralVad` and spectral flatness, pushing probabilities and flatness into `AgcLoop` before `process()`. At ultrasonic sample rates (352.8/384 kHz), `NeuralVad` falls back gracefully to the scalar detector.

The scalar detector is modulation and spectrum, not level. Quiet speech still scores as voice. Unit tests that drive `AgcLoop` directly can inject spectral flatness via `AgcLoop::setSpectralFlatness` (~0.15 reads as speech, ~0.01 as a tone).

Speech-band crest factor is not part of the voice score. It only scales how deep a music bed is allowed to go. A high-crest sine will not take the dialog path. Harmonicity also suppresses sustained tones, so a flute or a hum gets almost no lift: no Voice Bias, no dialog floor, and the music-quiet reductions still apply.

Useful corners inside `AgcLoop` (all on `scoreEnv` unless noted):

| Corner | Value | Role |
|--------|-------|------|
| Section engage | 0.55, held 2.5 s | Latch a dialog section. The hold blocks short sung bursts over a pad. |
| Ride voice-active | 0.45 | Ride and floor still want current voice evidence. |
| Bias unsure → sure | 0.50 → 0.60 | Smoothstep. Below unsure the bias meter stays dark. Spoken score sits above 0.60 and snaps on. |
| Gap depth | 0.82 sung, 0.92 spoken | Articulated speech vs held vowels. |
| Band onset | speech fraction 0.74 and loudness | A real song start can dump the section. A pad under prayer should not. |

## The score freezes more often than it decays

`scoreEnv` attacks instantly and releases over 1.5 s, but the detector update runs only when the signal is above the floor and not spectrally collapsed. Applause detection freezes the score on top of that. The release runs on live, above-floor, non-applause content that scores low as voice — music arriving. Anything quiet holds the score.

That hold is what keeps dialog ballistics armed through a pause between sentences. If the score were free to decay, it would cross the engage corner in roughly 0.6 s and every sentence would have to re-earn the 2.5 s arming hold. `testAgcSpokenRideSurvivesSilentPause` asserts this.

Three fixtures look like a pause and are not:

- Quiet `fillSpeechLike` still scores as voice. The score reads modulation, not level.
- Flat white noise reads as applause (low speech fraction, HF-rich, spectrally flat) and freezes the score.
- Low-passed rumble reads as spectrally collapsed and skips the detector.

`spokenRideEnv` updates after the section-gap / applause early return, so it can hold a stale value while the gain integrator is stalled. Nothing rides during a stall. A measurement window that is too long will read that freeze as a ramp.

## Range and pull

Range (internal, default 10) sets max boost to `range × 2.0` dB (20 dB at default) and max cut to `range × 2.4` dB (24 dB). Pull (internal, default 8) is depth 0…1. The knob reads 8.0 and the loop uses 0.80.

Tests can override max boost with `offlineMaxBoostDb` when `STREAM_LEVELER_PROCESSOR_TEST` is set. The shipping plugin does not.
