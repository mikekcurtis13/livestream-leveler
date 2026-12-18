# Architecture

[Home](Home.md) · [Signal chain](Signal-Chain.md)

`LivestreamLevelerProcessor` (`source/PluginProcessor.h`) owns the audio path, presets, OSC bridge, and the editor. DSP classes live as values on the processor. `OscBridge` is a `unique_ptr` so the processor header can forward-declare it. (In default open-source builds, `STREAM_LEVELER_ENABLE_LICENSING=OFF`, so the processor starts unlocked with no trial or network activation.)

```mermaid
flowchart TB
    subgraph host [Host]
        APVTS[APVTS — five operator params]
    end
    subgraph proc [LivestreamLevelerProcessor]
        Internal[internalParams — engine knobs]
        Chain[processInternalChunk]
        Presets[FactoryPresets + .slvp user presets]
        OSC[OscBridge]
    end
    subgraph dsp [source/dsp]
        Flat[SpectralFlatness + NeuralVad]
        AGC[AgcLoop]
        VC[VariComp]
        VS[VariSaturator]
        Lim[ZeroLatencyLimiter or TruePeakLimiter]
        Meters[LoudnessMeter x3 + input short-term]
    end
    Editor[LivestreamLevelerEditor + PresetBar]
    APVTS --> Chain
    Internal --> Chain
    Presets --> APVTS
    Chain --> Flat --> AGC --> VC --> VS --> Lim
    Lim --> Meters
    Chain --> Editor
    OSC --> APVTS
    proc --> Editor
```

## Two parameter lists

Hosts such as Gig Performer list every `AudioProcessor` parameter, even when `isAutomatable()` is false. Engine knobs therefore never join the processor parameter list.

**Host APVTS** (`createLayout`) — the operator surface:

| ID | Name | Range | Default |
|----|------|-------|---------|
| `inTrim` | Input Trim | −24 … +24 dB | 0 |
| `target` | Target LUFS | −32 … −8 | −14 |
| `floor` | Floor | −60 … −20 LUFS | −40 |
| `voiceBias` | Voice Offset | 0 … 10 | 7 |
| `truePeak` | Ceiling | −1 … −6 dB (mode-dependent dBFS/dBTP), 0.5 steps | −1 |

**Internal** (`createInternalParams`) — saved in the session, not listed by the host:

| ID | Default | What the chain does with it |
|----|---------|------------------------------|
| `speed` | 5 | AGC attack/release |
| `agcRange` | 10 | Max boost ×2.0 dB, max cut ×2.4 dB |
| `pull` | 8 | AGC depth 0.80 |
| `outTrim` | 0 | Gain before the limiter, −12 … +12 dB |
| `variComp` | 5 | Compressor amount 0.50 |
| `variSat` | 3 | Saturator amount 0.30 |
| `bypass` | off | 50 ms wet/dry crossfade |
| `variMode` | Auto | Kept for old sessions. The chain ignores it and always auto-detects. |
| `contentMode` | Mixed | Same. Voice Offset is the only voice control. |
| `limiterMode` | True Peak | 0 = Zero Latency, 1 = True Peak. Session-scoped (preserved across user/factory presets); pre-v3 sessions restore as True Peak. |

`findParameter` searches APVTS first, then `internalParams`.

Session XML is stamped `stateVersion` 3. Saves older than 2 reset the engine IDs above to factory defaults so a removed preset cannot keep a pulled-down range or compressor. Pre-v3 session saves without a `limiterMode` PARAM restore as True Peak; user `.slvp` presets leave the active session's `limiterMode` untouched. Restore refuses blobs over 64 KB and XML nested deeper than 512, before JUCE parses them. When `setStateInformation` restores a different `limiterMode` after `prepareToPlay` has already run, the processor notifies the host via `setLatencySamples` and hands the transition off atomically on the audio thread (using the preallocated dry delay buffer).

## Process entry

`processBlock` and `processBlockBypassed` both call `processInternal`. Host bypass keeps the detectors running and outputs the mode-aligned dry signal: same-sample in Zero Latency, delay-matched in True Peak, so coming out of bypass does not re-attack the AGC from unity.

`processInternal` sanitizes non-finite samples, then chunks the buffer to the dry-delay scratch size and calls `processInternalChunk`. The chunk is the real chain. See [Signal chain](Signal-Chain.md).

Reported latency is 0 in Zero Latency mode. In True Peak mode it equals the true-peak limiter (`4×` oversampling plus 1 ms lookahead), and a dry delay of that length is what bypass crossfades against. `prepareToPlay` always preallocates the True Peak dry delay buffer so session restore or menu mode switches update `setLatencySamples` and transition atomically on the audio thread with zero allocations.

## Editor

`PluginEditor.cpp` is the meters, the three knobs, Learn, Show Mode, `PresetBar`, standalone input mute, and (only when `STREAM_LEVELER_ENABLE_LICENSING=ON`) the dormant trial/activate overlay. Unit tests compile the processor with `STREAM_LEVELER_PROCESSOR_TEST`, and `createEditor()` returns null in that build.

## Standalone

On all platforms, CMake runs `scripts/patch_juce_standalone.py` against JUCE's fetched `juce_StandaloneFilterWindow.h` so Audio/MIDI Settings calls `mkc::launchStandaloneAudioSettings` (`source/StandaloneAudioSettings.cpp`). That panel is mono-aware: one input and one output when Mono is on. `source/StandaloneDeviceLock.h` pins the chosen I/O device and logs device events to `~/Library/Logs/Livestream Leveler/io-lock.log`. The standalone app starts with input muted. On macOS, post-build copies a hand-built `Icon.icns` and ad-hoc signs the bundle so microphone permission sticks.
