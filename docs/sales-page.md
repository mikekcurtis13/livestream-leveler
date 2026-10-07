---
title: Livestream Leveler — Sales page copy
description: Copy on docs/index.html. Written with Spiral (session 86af5b55-abbe-4a87-94e8-f1dd03081c8b) and checked against the v1.0 manual. Edit here, then re-sync the HTML.
---

# Livestream Leveler — sales page

Layout follows the mkc Audio Toolkit (paper, Fraunces, Mulish, teal, coral) with a product frame, numbered chain, and a single price card. Screenshot and demo slots are empty on purpose until final assets land.

Hero image today: `docs/screenshots/main-ui.jpg`. Swap that file when the final UI shot is ready. The demo block under it is an empty slot. Two dashed frames in Features are the same kind of slot.

Spiral draft: https://app.writewithspiral.com/chat/86af5b55-abbe-4a87-94e8-f1dd03081c8b?draft=e729b2ec-8e79-9640-9b04-f90198611946

---

## Hero

Eyebrow: AU · VST3 · Standalone

# The stream feed is a separate mix for a separate audience.

*Livestream Leveler holds its loudness while you hold the room.*

When you're mixing FOH, the listener at home doesn't hear what you hear. They can't feel the room, can't compensate for a dynamic moment, can't tell you when the feed swings 12 dB across a two-hour show. Livestream Leveler keeps the stream feed inside a workable loudness range so you can stay focused on the room. Think bumper bowling. It keeps the feed off the edges. It's not a fix-everything. It keeps a good gain structure intact from soundcheck to the last song.

[Start free trial] [Read the manual]

14 days of the full chain. The clock starts when you click Start 14-day trial in the plugin. No key. No card.

---

## The job

What it does

### The feed has to survive the whole show.

You know the swings. A medium chorus sits nothing like a quiet pastoral prayer. A walk-on stinger hits different than the silence before a keynote drops. The level discipline that gets you through the first set doesn't always survive the back half, and the viewer at home has no context for why the feed just jumped 10 dB. Livestream Leveler watches the feed continuously and makes small, transparent corrections so the listener stays in range. You stay on the room. The feed doesn't fend for itself.

- Get Turnt Church Music → quiet pastoral prayer
- Corporate keynote pin-drop → Enter Sandman walk-on stinger
- WAY TOO EXCITED ANNOUNCEMENT GIRL → way too many charts guy

---

## Under the hood

Signal chain

### Five stages, in order, each doing one job.

Input Trim sets the level. The AGC drives toward target. The adaptive compressor shapes the character. Saturation keeps the low end readable. The limiter catches what gets through. That's the whole chain.

- **Input Trim.** Static gain at the front. Learn listens on a medium chorus at show level for about 10 seconds and sets it. Hands off the trim knob while it listens.
- **AGC.** Drives the feed toward your target. It tells a person out front from the music, and a harmonicity gate keeps a flute line or a sustained synth from being read as voice. It stops chasing in dead silence, so it does not pull the noise floor up to target.
- **Adaptive compressor.** Vari-mu. It shifts between a music character and a voice character. Punch on the chorus, presence on the voice.
- **Saturation.** Blends in subtle harmonics so the low end still reads on phones, laptops, and car dashboards.
- **True-peak limiter.** The brickwall. Loud snare hits, presenters clapping into their lavs, dropped mics. Nothing gets past it.

Loudness to ITU-R BS.1770-4. True peak with Annex 2 inter-sample detection.

---

## Where it fits

The room is the priority. The stream is its own audience.

- Church services
- Corporate keynotes and conferences
- Sports broadcasts
- Large-format productions
- Festival and concert streams
- Podcast and sermon dialog buses

---

## Features

### Three knobs and Learn

Input Trim, Target LUFS, and Voice Offset. That's the panel. Learn listens on a medium chorus at show level for about 10 seconds and sets Input Trim. Land that chorus in the coral zone, and let a bigger bridge sit a couple dB over. Target LUFS is where the AGC drives. −14 is the default, and you can drag the coral TRGT line on the meter. Once trim is set, the rest of the chain handles the show.

### Voice Offset

A voice at the same LUFS reads louder than the band. Voice Offset holds the voice reading a set number of LU under the target. Default is 7. Range is 0 to 10. The meter goes down on purpose.

### Content mode

Cycles Mixed, Voice, and Music. Mixed is voice plus music, and Voice Offset stays live. Voice moves a voice-only source to the loudness target. Music is music-only. Voice Offset is pinned off outside Mixed, because it doesn't apply.

### True-peak safety

The limiter catches what the rest of the chain misses. A snare that would clip the bus. A presenter whose lav just caught a full palm clap. A dropped mic. Annex 2 catches inter-sample peaks a sample-peak meter would pass.

### Metering

Split IN/OUT short-term LUFS bar, draggable coral TRGT line, dashed sage VOICE line, and a Floor (default −40 LUFS). Drag Floor and the leveler stops chasing below it. SHORT TERM is the live 3-second read. INTEGRATED is gated BS.1770-4. Click INTEGRATED at stream start. At the end of the night it's your proof of delivery.

### Show Mode

Freezes every control so a bumped knob can't take down a live feed. Bypass passes audio through untouched. If the trial hasn't started, or it's expired, audio still passes through unprocessed. The stream doesn't go silent.

---

## Origin

### I mix the room. The feed was the afterthought.

I mix corporate shows. I design systems for churches and theaters. I teach on YouTube.

The rooms can sound great. For a long time, the stream feed was the afterthought. The client was happy in the room, front of house was dialed, and somewhere backstage a volunteer was watching a feed that had swung 10 dB across the show. It wasn't broken. It was just last on the list.

Livestream Leveler started as the thing I wished I could put in a chain and stop thinking about. Not a replacement for a good mix. Just something to keep the stream in range while the mix stays the mix.

mkc

---

## Testimonial

"Your plugin is kind of brilliant and replaces my normal chain of 3 sometimes 4 plugins. Also it sounds good."

Zach Anthony, A1 Mixer

---

## Pricing

### One price. Done.

Open the plugin and click Start 14-day trial. The clock starts then. No key, no card. Long enough for a Sunday service. License it when you're ready. No subscription, no renewal reminder, no expiration date to track.

**$147** one-time. Perpetual license. Free updates. Two machines.

Buy link: https://www.producedbymkc.com/offers/cxf2H26n

---

## Final

### The room's not going to mix itself. Neither is the feed.

Put Livestream Leveler in the chain, run Learn on a chorus, and get back to the room.

---

## Footer

Holds your stream feed's loudness while you mix the room.
