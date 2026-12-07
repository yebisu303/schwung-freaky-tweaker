# Third-Party Notices

Freaky Tweaker itself is released under the MIT License (see `LICENSE`), **except for the logo images (section 4)**.
This file lists material from other authors that is included in, or was used to produce, this repository.

---

## 1. Schwung plugin API headers (MIT)

The following files are copied from Schwung (https://github.com/charlesvestal/schwung)
so that the module can be built outside the Schwung source tree:

- `dsp/plugin_api_v1.h`
- `dsp/audio_fx_api_v2.h`
- `dsp/host/plugin_api_v1.h`
- `dsp/host/audio_fx_api_v2.h`

```
MIT License

Copyright (c) 2025-2026 Charles Vestal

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

## 2. k8x12 font (free software) — used to render the help images

The help images `img/help_*.png` were rendered with the 8×12 dot Japanese font
**k8x12** by 門真 なむ (Num Kadoma, Little Limit) (https://littlelimit.net/k8x12.htm).
The font file itself is **not** included in this repository.

License (from https://littlelimit.net/font.htm):

> These fonts are free software. Unlimited permission is granted to use, copy, and distribute them,
> with or without modification, either commercially or noncommercially.
>
> これらのフォントはフリー（自由な）ソフトウエアです。あらゆる改変の有無に関わらず、
> また商業的な利用であっても、自由にご利用、複製、再配布することができます

To regenerate the images, obtain `k8x12.ttf` from the site above and run
`python3 scripts/render_help.py /path/to/k8x12.ttf`.

## 3. Freeverb tuning constants (public domain)

`dsp/subfx_reverb.c` uses the comb / all-pass delay lengths of **Freeverb** by Jezar at Dreampoint,
which was released into the public domain. The implementation in this repository is original.

## 4. Logo images — NOT covered by the MIT License

The "FREAKY TWEAKER" logo was made with the font **モバイルディスコ (Mobile Disco)** by Flop Design
(https://www.flopdesign.com/font3/mobiledisco.html). The logo appears in:

- `img/splash.png`
- `scripts/help_header.png`
- the header of every help image `img/help_*.png` (rendered from `scripts/help_header.png`)

These images are **excluded from the MIT License** of this repository. They are included only so that the module
works as distributed, and their use is subject to the font's terms of use (non-commercial use).
Do not reuse them commercially; if you fork this project for commercial purposes, replace them with your own images.

ロゴ (「FREAKY TWEAKER」) は Flop Design のフォント「モバイルディスコ」で作成しています。
ロゴを含む画像 (`img/splash.png`、`scripts/help_header.png`、ヘルプ画像 `img/help_*.png` の上端) は
本リポジトリの MIT ライセンスの対象外で、フォントの利用条件 (非商用) に従います。

## 5. Factory samples — original recordings (MIT)

The samples in `samples/*.wav` are **not third-party material**: they were recorded by the author (Yebisu303)
from the author's own hardware, and are distributed under the MIT License of this repository.

`samples/*.wav` は作者 (Yebisu303) が自身の機材から録音したもので、本リポジトリの MIT ライセンスで配布します。

---

"Ableton" and "Move" are trademarks of Ableton AG. This project is not affiliated with,
endorsed by, or supported by Ableton.
