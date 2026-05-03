# v0.4 Spectral Feature Analysis

Offline characterization of the spectral signatures used by the v0.4 presence
index. We extract features from existing captures, label segments by listening,
then derive thresholds before any C++ work.

## Captures used

Located in
`/Users/michaelcurtis/Library/CloudStorage/GoogleDrive-michael@producedbymkc.com/My Drive/01 Projects/Stream Leveler/Mosaic Recordings/`:

- `Mosaic_Pre Leveler.wav` — 31:57 unprocessed source (PRE).
- `Mosaic Service_VBIAS 7_Adherence 7_v0.3.0.wav` — v0.3.0 reference (POST).

## Features extracted (per 100 ms hop)

- **Spectral centroid** — magnitude-weighted mean frequency.
- **Spectral bandwidth** — magnitude-weighted std-dev frequency (spread).
- **Broadband crest factor** — 20·log10(peak/rms) on the analysis window.
- **Speech-band crest factor** — 200–4000 Hz, mirrors current AGC det-band crest.
- **Short-term LUFS** — 3 s sliding K-weighted gating, for context.

EMA-smoothed at ~500 ms to match the proposed C++ presence-index time constant.

## Files

- `extract_features.py` — reads a WAV, writes `out/<name>.csv` and time-series plots.
- `plot_features.py` — overlays multiple captures, marks windows of interest.
- `out/` — CSVs and PNGs (gitignored).

## Run

```
.venv/bin/python extract_features.py "/path/to/Mosaic_Pre Leveler.wav"
```

## Known windows of interest

| Window | Time | Description | Expected presence class |
|---|---|---|---|
| A | 5:04–7:20 | Worship pastor prayer w/ pads | Intimate (low) |
| B | 28:16     | Pastor projected speech       | Animated (mid-high) |
| —  | varies    | Solo acoustic + vocal intro   | Should NOT read intimate |
| —  | varies    | Walk-in mastered canned music | Should NOT read intimate |
| —  | full chorus | Dense full-band              | High (~1.0) |
| —  | sparse prayer | Cadence gaps 5–10 s        | Stable through gaps |
