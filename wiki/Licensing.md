# Licensing and trial (dormant legacy path)

[Home](Home.md) · [Architecture](Architecture.md)

> **Default open-source builds (`STREAM_LEVELER_ENABLE_LICENSING=OFF`, `STREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF`) do NOT use any of the machinery below.** The plugin starts immediately unlocked (`licensed = true`), skips `getMachineId()` and trial disk writes, compiles out the network activation workers in `source/PluginProcessor.cpp`, and requires no license key or internet connection.
>
> The documentation below is retained only as a reference for the dormant `#if STREAM_LEVELER_ENABLE_LICENSING` code still present in the repository (and exercised by `StreamLevelerTests`).

Audio processing never waits on the network. When compiled with `STREAM_LEVELER_ENABLE_LICENSING=ON`, activation and deactivation run on off-audio worker threads, and until a machine is licensed or a trial is started, the chain is the dry passthrough in [Signal chain](Signal-Chain.md).

```mermaid
stateDiagram-v2
    [*] --> Dry: install, trial not started
    Dry --> Trial: Start 14-day trial
    Trial --> Dry: 14 days, or clock rollback
    Dry --> Licensed: MKCL- activate succeeds
    Trial --> Licensed: MKCL- activate succeeds
    Licensed --> Dry: deactivate succeeds
```

## Trial

`source/TrialConfig.h`. Wall clock, 14 days, opt-in. The stamp is `startMs|lastSeenMs` in Application Support (`trial.state`), plus a `trial.started` marker. A last-seen watermark treats more than one hour of clock rollback as tampering and expires the trial. A malformed non-empty file is tampering, not a fresh trial. `touch` runs on use so Sunday-service runtimes still move the watermark.

Test builds skip disk (`return` before any trial write) so a developer machine's stamp is left alone.

## Two key formats

`source/LicenseGate.h`.

**MKCL-** is the paid key. RSA-2048 over a padded SHA-256 of the slug. The plugin holds only the public key in `RsaPublicKey.h` (exponent 5 — issued keys are signed against that, not 65537). The server holds the private exponent. These keys do not expire.

**SLVL-** is the legacy beta key. Symmetric. Anyone with the binary can forge one, which was acceptable for a closed beta. `STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS` defaults to the beta-expiry switch. A paid build (expiry off) refuses SLVL- keys. The symmetric code stays compiled so `StreamLevelerKeygen` and tests can still exercise it.

`validate()` tries the prefix it recognizes. Slugs are uppercase ASCII alphanumeric, 20 characters max.

## Activation

`source/ActivationConfig.h` holds the keyserver base URL, product key `leveler`, and a 10 s timeout.

`startActivation` checks the key locally on the calling thread (instant feedback for a typo, and SLVL- never hits the network). An MKCL- key POSTs from a detached worker: key plus a hashed machine id. The worker does not touch processor state. Completion is marshalled to the message thread. `applyActivationResult` is what sets `licensed` and writes `license.key` plus `activation.token`. A closed editor cannot drop a success that already hit disk — the processor commits, the editor only updates UI.

`parseActivationResponse` is the pure stage tests drive with hostile bodies. Seat fields must be finite and in 0…10000. The token must match the local slug, nonce, and machine id. The raw JSON is not shown to the user.

Deactivation (`startDeactivation`) releases the seat, then clears local files. Network or server failure leaves disk and memory licensed. The machine id sent to the server is the one embedded in the stored token, which covers a legacy id format.

Files live under Application Support `StreamLeveler/`.

## Beta expiry

`STREAM_LEVELER_ENABLE_BETA_EXPIRY` defaults **off**. On, and past the date in `BetaConfig.h`, the processor forces passthrough and the Activate field is not the paid path. CI and the package scripts pass off explicitly. An old `build/` cache that still has the flag on will fail DSP tests once that date has passed, because the chain is dry.

`StreamLevelerInitKeys` writes an RSA keypair for a keyserver and prints the public components for `RsaPublicKey.h`. It is a one-shot tool, not part of the plugin.
