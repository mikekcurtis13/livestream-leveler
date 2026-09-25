# UI copy

Edit the **Current** lines. Leave the IDs alone. When you're done, say apply and I'll put them in the plugin.

Hover delay is 600 ms. Floor is hover-only on the existing sage **FLOOR** label — there is no Floor knob, and there won't be.

---

## Hover tooltips (wired)

### Input Trim

`inTrimKnob`

Current:

> Input Trim — static gain at the front of the chain that sets how hot the source hits the leveler. Land a medium chorus on the coral zone and let a bigger bridge sit a little over. Voice content should hit the teal zone.

### Target LUFS

`targetKnob`

Current:

> Target LUFS — the loudness the automatic gain control drives toward. −14 LUFS is a common streaming target. You can also drag the TRGT dotted line on the loudness meter to set this.



### Voice Offset

`dialogBiasKnob` (param id `voiceBias`)

Current:

> Voice Offset — a voice at the same LUFS sounds louder than the band, so this is how many LU the voice reading sits under the target. The meter goes down on purpose. The VOICE line is that lower reading.



### Floor

`FLOOR` label on the LUFS meter (no knob)

Current:

> Floor — the shaded band is where the leveler stops chasing, so room noise and dead air don't get boosted up to the target. Drag the line to move it. It brightens while it's holding.



### Bypass

`bypassButton`

Current:

> Bypass — passes audio through untouched.



### Show Mode

`showModeButton`

Current:

> Show Mode — locks every interactive control so an operator can't bump a setting mid-show.



### Learn

`learnButton`

Current:

> Learn — listens for 10 seconds and sets Input Trim from typical level in that window. Run it on a medium chorus — not a sparse verse, not the peak bridge. A bigger chorus or bridge a couple of dB over target is what you want. Keep hands off the trim knob. Click again to cancel.



### Content mode

`contentModeButton`

Current:

> Content mode — click to cycle Mixed / Voice / Music. Mixed: voice + music (Voice Offset live). Voice: voice-only, moves voice to loudness target. Music: music-only. Voice Offset is pinned off outside Mixed.



### Activate

`activatePillBtn` (trial only)

Current:

> Activate your license

---



## Hover tooltips (not wired yet)

Write copy here if you want hover on these. They're painted, not knobs, so they work the same way Floor does.

### TRGT

Coral sit-line / drag handle on the LUFS bar.

Current: *(none)*

### VBIAS sit-line

Dashed sage line on the LUFS bar (the live effective target).

Current: *(none)*

### SHORT TERM

Left hero number (3 s loudness, same as the OUT half of the bar).

Current: *(none)*

### INTEGRATED

Right hero number. Click resets the measurement.

Current: *(none)*

### AGC / VBIAS / LIM / PEAK columns

The four thin meters.

Current: *(none)*

### CEILING

`CEILING −1.0 dBTP` on the Gain Activity banner. Click opens the menu.

Current: *(none)*

---



## On-screen labels



### Header


| ID              | Current                 |
| --------------- | ----------------------- |
| Product name    | Livestream Leveler      |
| Version         | v{version}              |
| Licensed tag    | LICENSED / {NAME}       |
| Trial tag       | TRIAL · {N} DAYS LEFT   |
| Seat tag        | … · {n} OF {m} MACHINES |
| Over-limit      | … · OVER LIMIT          |
| Deactivating    | … · DEACTIVATING        |
| Bypass off / on | Bypass / BYPASSED       |
| Show Mode off / on | Show Mode / SHOW MODE |




### Meters panel


| ID              | Current                  |
| --------------- | ------------------------ |
| Banner          | METERS                   |
| Bar heading     | LUFS                     |
| Bar halves      | IN / OUT                 |
| Sit-lines       | TRGT / VBIAS / FLOOR     |
| Columns         | AGC / VBIAS / LIM / PEAK |
| Hero left       | SHORT TERM               |
| Hero right      | INTEGRATED               |
| Silence readout | -inf                     |




### AGC panel


| ID              | Current                               |
| --------------- | ------------------------------------- |
| Banner          | AUTOMATIC GAIN CONTROL                |
| Knob labels     | Input Trim / Target LUFS / Voice Offset |
| Learn idle      | Learn                                 |
| Learn listening | Learn 10s / Learn {n}s                |
| Learn result    | Set +{n} / Set {n}                    |
| Learn abort     | No Signal                             |
| Content pill    | Mixed / Voice / Music                 |
| Trim off-scale  | LOW / HOT                             |
| Trial pill      | ACTIVATE                              |




### Gain Activity panel


| ID           | Current          |
| ------------ | ---------------- |
| Banner       | GAIN ACTIVITY    |
| Ceiling      | CEILING {n} dBTP |
| Lane 1       | AGC + COMP       |
| Lane 2       | LIMITER          |
| Lane 1 scale | BOOST / CUT      |
| Lane 2 scale | 0 / -12          |


---



## Host-visible names (Gig Performer / DAW)

These are the five mapped parameters. Floor shows up here even though the plugin has no Floor knob.


| Param id    | Current name |
| ----------- | ------------ |
| `inTrim`    | Input Trim   |
| `target`    | Target LUFS  |
| `floor`     | Floor        |
| `voiceBias` | Voice Offset |
| `truePeak`  | Ceiling      |


