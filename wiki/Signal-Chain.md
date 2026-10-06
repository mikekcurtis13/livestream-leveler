# Signal chain

[Home](Home.md) · [Architecture](Architecture.md) · [AGC and voice](AGC.md)

`processInternalChunk` in `source/PluginProcessor.cpp` is the whole wet path. Order matters: trim is before the AGC sees the signal, output trim is before the limiter, meters are after the bypass crossfade.

```mermaid
flowchart TD
    A[Sanitize input] --> B{Licensed or active trial?}
    B -->|no, ramp already dry| P[Memcpy latency-matched dry and return]
    B -->|yes, or still fading| C[Capture dry delay]
    C --> D[Input Trim ramp]
    D --> E[Input short-term LUFS]
    E --> F[Spectral flatness]
    F --> G[AgcLoop]
    G --> H[LF surge detector]
    H --> I[Vari Comp]
    I --> J[Vari Sat]
    J --> K[Output Trim ramp]
    K --> L[True-peak limiter]
    L --> M[50 ms bypass crossfade]
    M --> N[Sanitize output]
    N --> O[Peak hold + M / S / integrated LUFS]
```

## Passthrough

Audio is dry when any of these is true:

- A beta build is past the date in `BetaConfig.h` (paid builds compile this gate off).
- Unlicensed and the 14-day trial was never started.
- Unlicensed and the trial has expired or the clock was rolled back.

The cheap memcpy path runs only after the 50 ms bypass ramp has landed on dry. Expiry mid-stream fades out instead of jumping. While that fade runs, the wet chain still processes. Once the memcpy path is taken, `wetChainStale` is set. The next activation resets AGC, flatness, comp, sat, and limiter, pre-rolls about 0.5 s with the output held dry, then fades in. Host bypass does not take this path — the chain stays warm.

## Stages

**Input Trim.** Static gain, −24 … +24 dB, ramped across the block. Dry delay is captured before it, so bypass is the untrimmed input. The input short-term meter taps here, post-trim and pre-AGC, which is the IN half of the LUFS bar.

**Spectral flatness** (`SpectralFlatness`) runs on the pre-gain-into-AGC buffer and is pushed into `AgcLoop::setSpectralFlatness` before `process`. A pure tone reads collapsed; speech reads flatter. The offline renderer computes this from real audio. Unit tests can inject it.

**AGC** (`AgcLoop`). K-weighted detector, smoothed mean-square, dB ballistics, gain. Speed 0 is about 5 s attack / 8 s release. Speed 10 is about 200 ms / 700 ms. Default speed 5 sits on that log map. Floor freezes the integrator below `gateLufs` so room tone is not lifted. Detail is [AGC and voice](AGC.md).

**Dialog mix into the color stages.** `dbiasNorm` (stored for the UI as `variDialogMix`) is 1 when a voice section is latched, otherwise the live bias in dB divided by 5 and clamped. A kick/sub surge forces it to 0 in about 10 ms. Engaging voice ramps over 300 ms. Releasing to music ramps over 150 ms.

The surge needs all three: LF peak at least 12 dB over a 1.5 s baseline, LF peak above −15 dBFS, and LF energy at least 0.35 of the wideband peak. The detector is a 2-pole 60 Hz lowpass so a male voice fundamental does not look like a kick.

**Vari Comp** (`VariComp`). One compressor. `dbiasNorm` moves the sidechain between a music endpoint and a dialog endpoint. Threshold is `targetLufs` plus an offset, so changing Target does not retune how hard the comp grabs. Amount 0 is effectively bypass. Default 5 is about 4 dB of gain reduction on dense program. Makeup is a slow average of the gain reduction, so the knob does not also change loudness.

**Vari Sat** (`VariSaturator`). After the comp, before the limiter. Asymmetric 2nd-harmonic residue so bass still reads on a phone. Amount 0 is a short-circuit. Default 3 is a light assist. The same `dbiasNorm` backs the shaper off on voice. Drive scales with Target so a hotter target is not automatically more distorted.

**Output Trim.** −12 … +12 dB, ramped, applied before the brickwall so the operator can buy headroom the limiter will still respect.

**True-peak limiter** (`TruePeakLimiter`). 4× linear-phase oversampling, 1 ms lookahead, 60 ms release. Ceiling is one of the discrete values in `TruePeakCeilings` (−1.0 down to −6.0 dBTP). Latency reported to the host is oversampler latency plus lookahead.

**Bypass crossfade.** 50 ms linear mix against the dry delay. When the ramp has already landed, the per-sample loop is skipped.

**Meters.** One K-weight pass feeds momentary (400 ms), short-term (3 s), and gated integrated. Output peak is a sample peak with instant attack and about 1 dB/s release. These atomics are what the editor and OSC read. They are not the audio.
