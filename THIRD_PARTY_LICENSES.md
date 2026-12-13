# Third-Party Licenses & Notices

Livestream Leveler is licensed under the **GNU Affero General Public License v3.0 (AGPLv3)** (see [`LICENSE`](LICENSE)). It incorporates or builds upon the following third-party components:

---

## 1. JUCE 8 (GNU AGPLv3)

Livestream Leveler is built with the [JUCE](https://juce.com/) framework (fetched via CMake `FetchContent`), used under the GNU Affero General Public License v3.0.

---

## 2. Airwindows DSP Adaptations (MIT License)

Portions of the DSP code in `source/dsp/` are adapted from the Airwindows plugin collection by Chris Johnson, used under the MIT License:

- Copyright (c) Chris Johnson / Airwindows
- https://github.com/airwindows/airwindows
- https://www.patreon.com/airwindows

Specifically:
- **`source/dsp/VariComp.h`**
  - A/B-flip envelope smoothing pair (alternating-update GR envelopes whose average is the applied gain reduction) — adapted from *ButterComp2*.
  - Vari-mu RMS-release coefficient evolution (`newMuSpd = muSpd - 1 + (drive * adjSpd) / muSpd`, bounded to `[adjSpd, 2*adjSpd]`) — adapted from *Pressure6* / *PurestSquish*.
- **`source/dsp/VariSaturator.h`**
  - 4-tap half-sample interpolator with the `(√2 − 1)` coefficient, cross-coupled ATA filter pair (`0.915965594177219`), and residue reconstruction `(current + half-step + previous-half) / 1.187` — adapted from *Density2*'s structural skeleton.
  - Asymmetric sqrt-bend waveshaper (`x -= x * |x| * (1 ± √|x|) * 0.25`) — adapted from *Tube2*'s asymmetric stage.

---

## 3. Embedded Fonts (SIL Open Font License 1.1)

This software embeds the following fonts under the SIL Open Font License, Version 1.1:
- **DM Sans** (`DMSansRegular.ttf`, `DMSansMedium.ttf`, `DMSansBold.ttf`) — Copyright 2014–2017 Indian Type Foundry (Reserved Font Name 'Poppins'); Copyright 2019 Google LLC.
- **DM Mono** (`DMMonoRegular.ttf`, `DMMonoMedium.ttf`) — Copyright 2020 The DM Mono Project Authors (https://github.com/googlefonts/dm-mono).
- **Cormorant Garamond** (`CormorantGaramond.ttf`) — Copyright 2015 The Cormorant Project Authors (https://github.com/CatharsisFonts/Cormorant).
