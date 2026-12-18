# OSC

[Home](Home.md) · [Architecture](Architecture.md)

`source/OscBridge.h`. Owned by the processor, so the surface stays up when the editor closes. Built for Bitfocus Companion on the same machine.

| Direction | Port | Bind |
|-----------|------|------|
| Inbound | UDP 9000 | 127.0.0.1 only |
| Outbound | UDP 9001 | 127.0.0.1 |

A second plugin instance will fail to bind 9000 and silently drop inbound. Outbound still sends, because UDP send does not need the listen port. Addresses stay `/ll/1/…` so a future instance index does not break existing Companion modules.

## Outbound

| Address | When | Payload |
|---------|------|---------|
| `/ll/1/agc/gr` | 10 Hz | Signed dB. Positive is cut, negative is boost. |
| `/ll/1/meter/lufsS` | 10 Hz | Short-term LUFS |
| `/ll/1/meter/limGr` | 10 Hz | Limiter GR, ≥ 0 |
| `/ll/1/license/state` | on change | Legacy compatibility field — always emits `licensed` in default open-source builds |
| `/ll/1/alarm/agc` | on change | 0 or 1. Limiter engaged ≥ 2 s cumulative inside 10 s. |
| `/ll/1/knob/<name>` | on change | Real parameter value, not 0…1 |

Knob names: `inTrim`, `target`, `voiceBias`, `floor`, `truePeak`. `truePeak` is a ceiling from −1.0 to −6.0 in half-dB steps; values are dB in both modes, and the editor shows dBFS in Zero Latency mode and dBTP in True Peak mode. The limiter mode itself is not exposed over OSC.

## Inbound

`/ll/1/bypass` as int 0/1 or float 0…1.

`/ll/1/knob/<name>` writes the same addresses it reads, clamped to the parameter range. The setter runs on the message thread.

There is no setting yet for a Companion machine that is not localhost.
