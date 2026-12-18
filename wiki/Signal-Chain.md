# Signal chain

[Home](Home.md) · [Architecture](Architecture.md) · [AGC and voice](AGC.md)

`processInternalChunk` in `source/PluginProcessor.cpp` is the whole wet path. Order matters: trim is before the AGC sees the signal, output trim is before the limiter, meters are after the bypass crossfade.

```mermaid
flowchart TD
    A[Sanitize input] --> C[Capture dry for bypass]
    C --> D[Input Trim ramp]
    D --> E[Input short-term LUFS]
    E --> F[SpectralFlatness + NeuralVad]
    F --> G[AgcLoop]
    G --> H[LF surge detector]
    H --> I[Vari Comp]
    I --> J[Vari Sat]
    J --> K[Output Trim ramp]
    K --> L[Limiter: Zero Latency or True Peak]
    L --> M[50 ms bypass crossfade]
    M --> N[Sanitize output]
    N --> O[Peak hold + M / S / integrated LUFS]
```

## Passthrough

In default open-source builds (`STREAM_LEVELER_ENABLE_LICENSING=OFF`, `STREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF`), the plugin is always unlocked and never enters license/trial passthrough.

If built with the dormant legacy licensing or beta-expiry flags turned `ON`, audio is dry when the beta date in `BetaConfig.h` has passed or the 14-day trial is not active/expired. In that legacy mode, the cheap memcpy path runs only after the 50 ms bypass ramp has landed on dry, and `wetChainStale` resets and pre-rolls the chain on activation. Host bypass never takes the stale-chain path — the wet detectors stay warm so un-bypassing does not re-attack the AGC from unity.

## Stages

**Input Trim.** Static gain, −24 … +24 dB, ramped across the block. Dry input is captured before it, so bypass is the untrimmed input. The input short-term meter taps here, post-trim and pre-AGC, which is the IN half of the LUFS bar.

**Spectral flatness & Neural VAD** (`SpectralFlatness`, `NeuralVad`) run on the pre-gain-into-AGC buffer and push spectral flatness plus `NeuralVad` speech/music/singing probabilities into `AgcLoop` before `process`. A pure tone reads collapsed; speech reads flatter. The offline renderer computes both from real audio. Unit tests can also inject flatness directly.

**AGC** (`AgcLoop`). K-weighted detector, smoothed mean-square, dB ballistics, gain. Speed 0 is about 5 s attack / 8 s release. Speed 10 is about 200 ms / 700 ms. Default speed 5 sits on that log map. Floor freezes the integrator below `gateLufs` so room tone is not lifted. Detail is [AGC and voice](AGC.md).

**Dialog mix into the color stages.** `dbiasNorm` (stored for the UI as `variDialogMix`) is 1 when a voice section is latched, otherwise the live bias in dB divided by 5 and clamped. A kick/sub surge forces it to 0 in about 10 ms. Engaging voice ramps over 300 ms. Releasing to music ramps over 150 ms.

The surge needs all three: LF peak at least 12 dB over a 1.5 s baseline, LF peak above −15 dBFS, and LF energy at least 0.35 of the wideband peak. The detector is a 2-pole 60 Hz lowpass so a male voice fundamental does not look like a kick.

**Vari Comp** (`VariComp`). One compressor. `dbiasNorm` moves the sidechain between a music endpoint and a dialog endpoint. Threshold is `targetLufs` plus an offset, so changing Target does not retune how hard the comp grabs. Amount 0 is effectively bypass. Default 5 is about 4 dB of gain reduction on dense program. Makeup is a slow average of the gain reduction, so the knob does not also change loudness.

**Vari Sat** (`VariSaturator`). After the comp, before the limiter. Asymmetric 2nd-harmonic residue so bass still reads on a phone. Amount 0 is a short-circuit. Default 3 is a light assist. The same `dbiasNorm` backs the shaper off on voice. Drive scales with Target so a hotter target is not automatically more distorted.

**Output Trim.** −12 … +12 dB, ramped, applied before the limiter so the operator can buy headroom the limiter will still respect.

**Limiter.** The internal `limiterMode` parameter selects one of two limiters (session-scoped; preserved across preset recalls). Switching modes or restoring session state updates `setLatencySamples` and hands the transition off atomically at the top of `processInternal` with zero audio-thread allocations (`dryDelayBuf` is preallocated in `prepareToPlay`). **True Peak** (default, `TruePeakLimiter`) is 4× linear-phase oversampling with 1 ms lookahead and 60 ms release, and reports oversampler latency plus lookahead (about 3.5 ms at 48 kHz). **Zero Latency** (`ZeroLatencyLimiter`) is a strictly causal, stereo-linked, instant-attack sample-peak clamp with a 60 ms exponential release. It reports 0 samples of latency, adds no delay, is block-size invariant, and guarantees `|output| <= ceiling` at every sample; inter-sample peaks are not bounded. In both modes the ceiling is one of the discrete values in `TruePeakCeilings` (−1.0 down to −6.0 dB): a sample-peak ceiling in dBFS in Zero Latency mode, a true-peak ceiling in dBTP in True Peak mode.

**Bypass crossfade.** 50 ms linear mix against the mode-aligned dry copy: same-sample in Zero Latency, delayed by the limiter latency in True Peak. When the ramp has already landed, the per-sample loop is skipped.

**Meters.** One K-weight pass feeds momentary (400 ms), short-term (3 s), and gated integrated. Output peak is a sample peak with instant attack and about 1 dB/s release. These atomics are what the editor and OSC read. They are not the audio.
