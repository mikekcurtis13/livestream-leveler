# Third-Party Licenses & Notices

Livestream Leveler (the plugin as a whole and its distributed binaries) is licensed under the **GNU Affero General Public License v3.0 (AGPLv3)** (see [`LICENSE`](LICENSE)), as required when linking against JUCE 8 under AGPLv3. The author's DSP source files in [`source/dsp/`](source/dsp/LICENSE) are independently licensed under the **MIT License**. It incorporates or builds upon the following third-party components and datasets:

---

## 1. JUCE 8 (GNU AGPLv3)

Livestream Leveler is built with the [JUCE](https://juce.com/) framework (fetched via CMake `FetchContent` at tag `8.0.18-security`), used under the GNU Affero General Public License v3.0.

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

```text
MIT License

Copyright (c) Chris Johnson / Airwindows

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 3. Neural VAD Training Datasets (CC-BY / CC0)

The static model weights in `source/dsp/NeuralVadWeights.h` (exported by `analysis/neural_vad/export_weights.py`) were trained exclusively on programmatic DSP synthesis plus permissive, commercial-safe public audio datasets (all NonCommercial, ShareAlike, and Sampling+ clips were excluded):

- **LibriSpeech** (`train-clean-100`) — Panayotov et al., CC-BY-4.0 (https://www.openslr.org/12/)
- **FSD50K** (CC0-1.0, CC-BY-3.0, and CC-BY-4.0 subset only; all NC/Sampling+ clips excluded) — Fonseca et al., Universitat Pompeu Fabra (https://zenodo.org/records/4060432)
- **VocalSet** — Wilkins et al., Northwestern University Interactive Audio Lab, CC-BY-4.0 (https://zenodo.org/records/1193957)
- **GuitarSet** — Xi et al., Music and Audio Research Lab (NYU), CC-BY-4.0 (https://zenodo.org/records/3371780)
- **TinySOL** — Cella et al., IRCAM / NYU, CC-BY-4.0 (https://zenodo.org/records/3685367)

No raw audio from any of these datasets is distributed with Livestream Leveler; only the trained float32 neural network weights are embedded in `source/dsp/NeuralVadWeights.h`.

---

## 4. Embedded Fonts (SIL Open Font License 1.1)

This software embeds the following fonts under the SIL Open Font License, Version 1.1:
- **DM Sans** (`DMSansRegular.ttf`, `DMSansMedium.ttf`, `DMSansBold.ttf`) — Copyright 2014–2017 Indian Type Foundry (Reserved Font Name 'Poppins'); Copyright 2019 Google LLC.
- **DM Mono** (`DMMonoRegular.ttf`, `DMMonoMedium.ttf`) — Copyright 2020 The DM Mono Project Authors (https://github.com/googlefonts/dm-mono).
- **Cormorant Garamond** (`CormorantGaramond.ttf`) — Copyright 2015 The Cormorant Project Authors (https://github.com/CatharsisFonts/Cormorant).

```text
SIL OPEN FONT LICENSE Version 1.1 - 26 February 2007

PREAMBLE
The goals of the Open Font License (OFL) are to stimulate worldwide
development of collaborative font projects, to support the font creation
efforts of academic and linguistic communities, and to provide a free and
open framework in which fonts may be shared and improved in partnership
with others.

The OFL allows the licensed fonts to be used, studied, modified and
redistributed freely as long as they are not sold by themselves. The
fonts, including any derivative works, can be bundled, embedded,
redistributed and/or sold with any software provided that any reserved
names are not used by derivative works. The fonts and derivatives,
however, cannot be released under any other type of license. The
requirement for fonts to remain under this license does not apply
to any document created using the fonts or their derivatives.

DEFINITIONS
"Font Software" refers to the set of files released by the Copyright
Holder(s) under this license and clearly marked as such. This may
include source files, build scripts and documentation.

"Reserved Font Name" refers to any names specified as such after the
copyright statement(s).

"Original Version" refers to the collection of Font Software components as
distributed by the Copyright Holder(s).

"Modified Version" refers to any derivative made by adding to, deleting,
or substituting -- in part or in whole -- any of the components of the
Original Version, by changing formats or by porting the Font Software to a
new environment.

"Author" refers to any designer, engineer, programmer, technical
writer or other person who contributed to the Font Software.

PERMISSION & CONDITIONS
Permission is hereby granted, free of charge, to any person obtaining
a copy of the Font Software, to use, study, copy, merge, embed, modify,
redistribute, and sell modified and unmodified copies of the Font
Software, subject to the following conditions:

1) Neither the Font Software nor any of its individual components,
in Original or Modified Versions, may be sold by itself.

2) Original or Modified Versions of the Font Software may be bundled,
redistributed and/or sold with any software, provided that each copy
contains the above copyright notice and this license. These can be
included either as stand-alone text files, human-readable headers or
in the appropriate machine-readable metadata fields within text or
binary files as long as those fields can be easily viewed by the user.

3) No Modified Version of the Font Software may use the Reserved Font
Name(s) unless explicit written permission is granted by the corresponding
Copyright Holder. This restriction only applies to the primary font name as
presented to the users.

4) The name(s) of the Copyright Holder(s) or the Author(s) of the Font
Software shall not be used to promote, endorse or advertise any
Modified Version, except to acknowledge the contribution(s) of the
Copyright Holder(s) and the Author(s) or with their explicit written
permission.

5) The Font Software, modified or unmodified, in part or in whole,
must be distributed entirely under this license, and must not be
distributed under any other license. The requirement for fonts to
remain under this license does not apply to any document created
using the Font Software.

TERMINATION
This license becomes null and void if any of the above conditions are
not met.

DISCLAIMER
THE FONT SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO ANY WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT
OF COPYRIGHT, PATENT, TRADEMARK, OR OTHER RIGHT. IN NO EVENT SHALL THE
COPYRIGHT HOLDER BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
INCLUDING ANY GENERAL, SPECIAL, INDIRECT, INCIDENTAL, OR CONSEQUENTIAL
DAMAGES, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE FONT SOFTWARE.
```

---

## 5. Steinberg VST3 SDK (MIT License)

VST3 plugin builds incorporate the Steinberg VST3 SDK headers bundled with JUCE (`modules/juce_audio_processors_headless/format_types/VST3_SDK`), used under the MIT License.

- VST is a trademark of Steinberg Media Technologies GmbH, registered in Europe and other countries.
- https://www.steinberg.net/developers/

```text
MIT License

Copyright (c) 2025, Steinberg Media Technologies GmbH

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
