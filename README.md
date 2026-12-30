# Freaky Tweaker

> **非公式モジュール / Unofficial module** — Schwung 用のサードパーティ製モジュールです。Ableton 社とは無関係で、
> Ableton による承認・サポートはありません。「Ableton」「Move」は Ableton AG の商標です。
> This is an unofficial third-party module for Schwung. It is not affiliated with, endorsed by, or supported by Ableton.
> "Ableton" and "Move" are trademarks of Ableton AG.
>
> Author: **Yebisu303** / License: **MIT** (`LICENSE`) / 他者の著作物の表記 / Third-party notices: `THIRD_PARTY_NOTICES.md`
> ヘルプ画像のフォント: k8x12 (門真 なむ 氏 / Little Limit, https://littlelimit.net/k8x12.htm) / Help images use the k8x12 font by Num Kadoma.
> 開発には Anthropic の Claude の支援を受けています。 / Developed with assistance from Anthropic's Claude.

> **v0.57 で「Quad Morph FX」から改名。** モジュールID・フォルダ名も `fxmorph` → `freakytweaker` に変更。
> ソース内の `fxm_` 接頭辞と `dsp/fxmorph.c` は内部名として残している(変更範囲が広く利点がないため)。
> **既存のパッチ・シーケンスは `fxmorph/patches/` `fxmorph/sequences/` から手動でコピーすること。**
> 旧フォルダを残すと2つのモジュールが並ぶので、移行後は削除する。 — Schwung overtake module for Ableton Move

最大4系統のFXを、右端エンコーダ「**FX Amount**」の位置ひとつでモーフィングする
**単体動作(Overtake)エフェクター**。Moveの通常UIを完全に乗っ取って動作する。

> 現在のバージョン: **v1.14.0** (`module.json`)。FX は 32 種 (Insert 22 / Send 4 / Sound Generator 3 / MIDI Tool 3)。
> ほかに非表示の FX が 1 つ (Noise Gate。v1.9.0 で選択画面から外した。コードと登録は残してある)。

> **⚠ 使う前に: Schwung の設定 Shortcuts → Open With を `Shift+Vol` にしてください。**
> 既定の `Both` のままだと、**Shift + STEP13 (パターン 13 の選択) を押した瞬間にモジュールが終了する**。
> Schwung 本体の「Shift + STEP13 = Tools メニューを開く」ショートカットが、ボタンがモジュールに届く前に押下を取るため
> (モジュール側では止められない)。`Shift+Vol` にすると Tools は Shift + Volume + STEP13 で開くようになり、
> Shift + STEP13 はパターン選択として使える (ユーザーが実機で解決を確認)。Shift + STEP2 の長押し (Schwung の設定) も同様。
> Manual の「Patch Mode (Seq再生中)」の頁にも記載している

**Move本体で鳴らした音にFXがかかる。** 外部入力も、Move の Sampling 画面でモニターを On にしておけば
Move 本体の音として最終ミックスに入るので、そのままFXがかかる (v1.9.28)。モニターを使わなくても、System Settings の
**Line In** が On (v1.11.0 から既定) ならモジュールが取り込む。**モニターを On にするときは Line In を Off にする** (同じ音が二重に入る)。

パッドで「どのノブ位置から、どのノブ位置まで、どのパラメータをどう動かすか」を決めておき、
本番ではノブ1本を回すだけで複数のFXが同時に、狙ったカーブで変化する。

---

## 目次

- [全体像](#全体像)
- [コントロールマップ](#コントロールマップ)
- [System Settings](#system-settings-shift--mute--v13)
- [Patch Bank](#patch-bank-v1100)
- [ステップシーケンサ](#ステップシーケンサ)
- [Looper](#looper-v11)
- [画面の表記](#画面の表記)
- [画面モード](#画面モード)
- [FX一覧](#fx一覧)
- [シグナルフロー](#シグナルフロー)
- [パッチ](#パッチ)
- [ヘルプ画面](#ヘルプ画面-v099-で画面ごとに分割)
- [スプラッシュ画面](#スプラッシュ画面)
- [データの保存形式](#データの保存形式)
- [LED表示](#led表示)
- [BPM / 同期](#bpm--同期)
- [ビルドとインストール](#ビルドとインストール)
- [開発者向けメモ](#開発者向けメモ)

説明動画用のレジュメは [`docs/VIDEO_SCRIPT.md`](docs/VIDEO_SCRIPT.md) にあります。

---

## 全体像

### 4つの行 (Row)

パッドの各段が1つの「行」に対応する。最上段が Row1、最下段が Row4。

- **Row1** は原音の行。FXを割り当てなければ、そのままエンコーダ1が原音の音量になる
- **Row1〜4 すべてに FX を割り当てられる**
- FXを割り当てていない行は「無いもの」として完全にスキップされる

### FX Amount と範囲マッピング

各行には **開始位置** と **終了位置** がある(パッドで指定)。

- パッド左端 = FX Amount **0%**、右端 = **100%**、その間は等間隔
- FX Amount が開始位置に届くまでは「開始位置の値」、終了位置を超えたら「終了位置の値」
- その間は線形補間

つまり **開始位置と終了位置でそれぞれパラメータを作り込み、間はノブが繋いでくれる**。

### ファイル構成

```
freakytweaker/
├── LICENSE                  … MIT (Yebisu303)
├── release.json             … Schwung のモジュールカタログ用 (version と Release の添付ファイル URL)
├── help.json                … Schwung のヘルプ画面用の文章 (v1.14.0。`scripts/make_help_json.py` が docs/help_en から作る。手で編集しない)
├── .github/workflows/release.yml … タグ v* を push すると Debian bookworm でクロスビルドして Release に tarball を添付 (v1.14.0)
├── THIRD_PARTY_NOTICES.md   … Schwung のヘッダ (MIT) / k8x12 フォント / Freeverb の定数
├── module.json              … id / version / author、component_type: "overtake"、ui.js + dsp.so
├── ui.js                    … 画面描画 / MIDIブリッジ / LED送出 / 定数注入 (QuickJS)
├── dsp/
│   ├── fxmorph.c            … 本体: audio_fx_api_v2 / ルーティング / 操作ロジック / パッチ。最大のファイル
│   ├── subfx.h              … サブFXインターフェース (vtable)。ここに機能を足すと全FXへ波及
│   ├── subfx_registry.c     … FX登録テーブル (並び順 = 選択画面の順) + 拍長テーブル
│   ├── subfx_filter.c       … Filter
│   ├── subfx_bitcrush.c     … BitCrush
│   ├── subfx_codec.c        … Lo-Fi Codec
│   ├── subfx_delay.c        … Delay(Send) / Delay(Insert)
│   ├── subfx_reverb.c       … Reverb(Send) / Reverb(Insert)
│   ├── subfx_shimmer.c      … Shimmer(Send) / Shimmer(Insert)
│   ├── subfx_tapeecho.c     … TapeEcho(Send) / TapeEcho(Insert)
│   ├── subfx_mod.c          … Chorus / Phaser / NoiseGate (v1.9.0 で非表示) / Saturator
│   ├── subfx_eq3.c          … 3Band EQ (v1.9.32)
│   ├── subfx_flanger.c      … Flanger
│   ├── subfx_effgate.c      … Gate (旧 EffectiveGate)
│   ├── subfx_pitchshift.c   … PitchShifter
│   ├── subfx_resynth.c      … ReSynth (v1.11.0)
│   ├── subfx_particulizer.c … Particulizer (グラニュラー)
│   ├── subfx_roll.c         … Roll / BeatRepeat
│   ├── subfx_rhythm.c       … RhythmicGate / Reverse
│   ├── subfx_tapestop.c     … TapeStop (+ Release Echo、v1.9.32)
│   ├── subfx_warp.c         … Warp
│   ├── subfx_dubsiren.c     … DubSiren (OSC)
│   ├── subfx_euclidsampler.c… Sampler (OSC)
│   ├── subfx_noise.c        … NoiseGenerator (OSC)
│   ├── subfx_midinote.c     … MIDI Note (MIDI Tool)
│   ├── subfx_midicc.c       … Control Change (MIDI Tool)
│   ├── subfx_midipc.c       … Program Change (MIDI Tool)
│   ├── pvoc.c/.h            … 位相ボコーダ (Shimmer / PitchShifter)
│   ├── blur.c/.h            … 短い窓の位相スミア (Lo-Fi Codec の Blur、v1.10.0)
│   ├── view.c/.h            … Patch Mode の表示用データ (View > Mode: Loudness / Oscilloscope / Spectrum / Waveform、v1.12.0)
│   ├── octaver.c/.h         … サブバンド分割 + 位相倍化 / 半減 (PitchShifter の Tight A、±1 オクターブ専用)
│   ├── fdn.c/.h             … 8次 FDN リバーブ (Shimmer)
│   ├── focus.c/.h           … FX Focus (行ごとの帯域分割、LR4)
│   ├── looper.c/.h          … Looper (本体の固定機能)
│   ├── tstretch.c/.h        … SOLA タイムストレッチ (Looper の Stretch モード)
│   ├── autobpm.c/.h         … オートBPMカウンター
│   ├── seq.c/.h             … ステップシーケンサ
│   ├── mapping.c/.h         … 行モデルと Amount→パラメータ補間
│   ├── clock.c/.h           … 外部MIDIクロック(24ppqn) BPM推定 + 内部BPM
│   ├── patches.c/.h         … パッチの永続化 (<バンク>/patches/NN.txt, キー名ベース)
│   ├── bank.c/.h            … Patch Bank (v1.10.0): バンクの置き場所 / 一覧 / コピー / 名前の検査 / 起動時の解決
│   ├── leds.c/.h            … パッドLED (グラデーション/カーソル/点滅)
│   ├── palette_rgb.c/.h     … LEDパレットの実RGB値 + OKLCH 階調 (fxm_shade_ramp)
│   ├── audio_fx_api_v2.h / schwung_api.h / plugin_api_v1.h / host/
│   │                        … 本家ヘッダの vendor コピー (ABI保証。更新時は再コピー)
├── docs/VIDEO_SCRIPT.md     … 説明動画用レジュメ
├── docs/HELP_JA.md          … ヘルプ画像の日本語原稿 (旧・1 枚時代)
├── docs/help_ja/ja_*.txt    … ヘルプ画像の日本語原稿 (画面別 7 枚。7 = System Settings、v1.10.0)
├── docs/help_en/en_*.txt    … ヘルプ画像の英語原稿 (同上の英訳、v1.8.12)
├── img/                     … 画像はすべてここ (v1.8.7 で直下から移動。実機でも freakytweaker/img/)
│   ├── help_<画面>_<en|ja>.png … ヘルプ画像 (7画面 × 2言語 = 14枚。v1.9.9〜 scripts/render_help.py で原稿から生成)
│   ├── splash.png           … 起動時スプラッシュ (これと help_*.png だけを配布する)
├── CHANGELOG.md             … 変更履歴 (v1.9.28 で追加。リリースノートの元)
├── samples/                 … ファクトリーサンプル (Sampler の factory/。build.sh が dist へコピー)
├── banks/Factory/           … Factory バンク (v1.10.0。読み取り専用。build.sh が dist へコピー。banks/User は配布しない)
├── test/test_main.c         … DSPロジックテスト (1291件)
├── test/ui/harness.mjs      … ui.js スモークテスト (全画面状態を描画して例外を検出)
├── scripts/
│   ├── build.sh             … test / クロスビルド
│   ├── check_imports.py     … ui.js の import 検証 (存在しないシンボルの import を検出)
│   ├── deploy.ps1           … 実機へ転送 (Windows)
│   ├── Dockerfile           … クロスビルド環境
│   └── parse_led_capture.py … 実機LEDキャプチャの解析ツール
└── transcripts/             … 開発セッションの会話記録 (journal.txt に各回の要約)
```

### アーキテクチャ

- **DSP (C, audio_fx_api_v2)**: オーディオ処理、全操作ロジック、LED色の決定、パッチ永続化。
  `end_of_chain` を宣言しているため、**Move本体の音 + 外部入力を合成した最終ミックス**が
  `process_block` にin-placeで渡される(詳細は開発者向けメモ)
- **ui.js**: 画面描画、LED送出、MIDIブリッジ、定数注入
- **MIDI配送**:
  - パッド(ノート d1≥10) → shimがDSPの `on_midi` へ**直接**配送
  - CC類(ノブ/トラック/Shift/ジョグ/COPY/DELETE)とノブタッチ(note<10) → ui.jsにしか届かないため、
    **ui.jsがバッチして `set_param("midi", "s,d1,d2;...")` でDSPへ転送**
  - 外部USB MIDI → shimがDSPへ直接配送
- 終了はSchwung標準: **Shift + Volタッチ + ジョグ押込み**

---

## コントロールマップ

### 演奏

| 操作 | 機能 |
|---|---|
| **ノブ8 (右端)** | FX Amount 0–100% (v1.9.38 で Shift 併用の微調整を廃止。Shift + ノブ8 は将来の機能用に空けてある)。v1.9.42 からパッチごとに Slot を **ノブ5〜8** へ振り分けられる ([ノブアサイン](#ノブアサイン-v1942)) |
| **Up (+) / Down (−)** (ノブに触れていないとき) | OSC / Sample の音量オフセット −16〜+9dB (1dB 刻み)。[OSC 音量オフセット](#osc-音量オフセット-v1938) |
| ノブ8 (FX Amount のノブ) を**タッチ** | ノブ位置をパッドに表示(離すとフェードアウト) |
| **トラックボタン 単押し** | その行をミュート/解除 (点灯=有効、消灯=ミュート) |
| **Session&Note (CC50) を押している間 + パッド** | パッチ切替 (パッド位置 = パッチ1–32) |
| パッドAを押したままパッドB | Bへ切替。**Bを離すとAへ戻る**(押下中のパッドをスタックで管理) |
| **Play** / 外部MIDI Start | シーケンサの走行/停止 |
| 外部MIDI CC (既定 CC1〜CC4) | ノブ5〜8 の FX Amount を絶対値で制御 (v1.9.42。以前は K8 = CC1、今は K8 = CC4) |

### 音作り

| 操作 | 機能 |
|---|---|
| **トラックボタン 1秒長押し** → ジョグで選択 → ジョグ押込み or 同トラックボタン | その行のFX選択 |
| **トラックボタン ホールド + パッド2回** (1回目=開始、2回目=それより右) | その行の範囲設定 |
| 開始/終了パッドを押す | エンドポイント編集モード(点滅)。エンコーダ1–7でパラメータ編集。再押下で解除+自動保存 |
| 編集中にノブを**タッチ** | そのパラメータをハイライト表示 |
| **COPY + 開始パッド → 終了パッド** | 開始位置のパラメータを終了位置へコピー(逆も可) |
| **COPY + Track (または開始/終了パッド) → 別の行の Track (またはその行のどのパッドでも)** | 行ごとコピー (v1.9.10)。FX / 範囲 / Morph の開始・終了値 / Common / Amt Curve / FX Focus。Mute は実行時の状態なのでコピーしない。貼り付け先は確認なしで上書き (Undo なし)。FX の無い行をコピー元にしても何もしない |
| **DELETE + Track (または開始/終了パッド)** | その行の FX をクリア (FX Select で None と同じ。v1.9.10)。Amt Curve → Lin / FX Focus → Flat、row0 は原音の音量を 100% に戻す |

**Edit Mode の Copy / Delete + Track は、ミュート切替も長押しの FX Select も起こさない。**
**Delete を押した瞬間に鳴っているパッチを強制 OFF にする「非常口」(v1.4.3) は、v1.9.10 から Patch Mode / Patch Select (走行中を含む) のときだけ。**
Edit Mode では Delete を修飾キーに使うので切らない。Delete + FX Amount のノブのタッチでのオートメーション消去はどのモードでも効く。

### パッチ操作 (PATCH MODE)

| 操作 | 機能 |
|---|---|
| **Session&Note 短押し** (250ms以内に離す) | PATCH MODE をラッチ / 解除 |
| **Mute** | ヘルプ画面を開く/閉じる (ラッチ式)。表示中は Mute が点滅。**Common 画面でも閉じずに開ける** |
| **Back** | PATCH MODE 中: Behaviour (Toggle ↔ Punch-In) を切り替える |
| **ヘルプ表示中の左右** | 表示言語を切り替える (左 = English / 右 = 日本語) |
| パッド | パッチ選択 |
| **パッド押しながら エンコーダ2/3/4** | パッドの色をR/G/Bで変更 (K1 は Looper Mix に使うため 1 つ右へ) |
| **K1** (Looper に録音がある間) | Looper の Mix (原音 ⇄ ループ)。Shift 押下中も同じ |
| パッドAを押したままパッドB → Bを離す | Aへ復帰 (TOGGLE / MOMENTARY 共通) |
| **COPY + パッドA → パッドB** | パッチAをBへ複製 |
| **DELETE + パッド** | そのパッチを未編集状態へ戻す |
| **Session&Note** | PATCH MODE を抜ける |

### BPM

| 操作 | 機能 |
|---|---|
| **ジョグを回す** | 内部BPMを20–300で変更 (**ジョグを押し込みながら回すと0.1刻み**、v1.9.38) |
| **ジョグを連続タップ** | タップテンポ (直近4区間の平均、2秒空くと数え直し) |

デフォルト画面 / PATCH SELECT / PATCH MODE で有効。外部MIDIクロック受信中はそちらが優先される。

**int / auto (ジョグ長押しで切り替え)**: **既定は auto (v1.11.0、ユーザー仕様。それまでは毎回 int で起動)**。auto は入力のキックから検出したテンポを使い、
まだ検出できていない間は内部 BPM で動く。auto 中にジョグを回すと、そのときのテンポを引き継いで int になる。
**起動時の内部 BPM は 140** (v1.13.7、ユーザー指定。それまでは 120。BPM の値そのものは保存しない。`g_default_bpm`、テストは `fxm_default_bpm_set_test(120)` で 120 にして動かす)。
**状態は `settings.txt` の `bpm_auto` に覚える** (切り替えた直後に UI スレッドで書く。`bank` の行より前)。

### Looper

| 操作 | 機能 |
|---|---|
| **Loop** | 録音開始 (走行中は次にシーケンスが頭へ戻ったとき)。Loop Length ぶん録れたらループ再生へ |
| **Shift + Loop** | Looper Settings 画面 (K1 Loop Len / K2 Mode / K3 Fade) を開く/閉じる |
| **Delete + Loop** | 録音済みのループを消す |
| **Patch Mode (または Shift) + K1** | 原音とループのバランス (Mix) |

詳細は [Looper](#looper-v11) の章。

### その他

| 操作 | 機能 |
|---|---|
| **Shift + Track** | その行の Common パラメータ編集画面 (FX Focus など) |
| **Shift + Mute** | System Settings |
| **Back + メインエンコーダ** (走行中、Step Rec / Punch-In Rec) | シーケンスを 1 STEP ずつ前後にずらす (ゲート長は保つ) |
| **Shift + Vol タッチ + ジョグ押込み** | モジュール終了 (Schwung 標準) |

---

**ノブタッチのカーソルは Common / System Settings / Looper Settings にも出る** (v1.6.3)。
Morph Edit と同じく、K1〜7 に触れている行を枠線で囲む。

## System Settings (Shift + Mute) — v1.3

**v1.10.0 で 2 階層に (Patch Bank の追加に伴う変更)**: 最上段は **File / Audio / MIDI / Sequencer** の 4 カテゴリ。
操作はジョグだけで、ノブは使わない。

| 操作 | 動作 |
|---|---|
| ジョグを回す | 項目を選ぶ (編集中は値を変える) |
| ジョグを押す | 下の階層へ / 値のある項目は編集の開始と確定 (編集中は値が白黒反転) |
| Back | 1 つ上の階層へ。最上段では閉じる |
| Delete + ジョグ押し | その項目を既定値へ |
| Mute | System Settings のヘルプ (v1.10.0) |
| それ以外のボタン | 閉じる (ノブ / Delete / Shift では閉じない) |

| カテゴリ | 項目 |
|---|---|
| File | Patch Bank Load / Patch Bank Save / Patch Bank Rename / Patch Bank Delete (下記「Patch Bank」) |
| Audio | Line In |
| MIDI | MIDI Clock Out / MIDI Clock Delay |
| Sequencer | Seq Mode / Punch-In Quantize / Automation Slew |

**Shift + Mute はどの画面からでも System Settings へ移る** (v1.10.0、ユーザー仕様)。FX Select / Morph Param Edit / Common /
Looper Settings を開いていた場合、その画面は閉じ、System Settings を閉じても戻らない (Edit Mode / Patch Mode の別は保つ)。
以前は元の画面を開いたまま重ねていて、その項目名と値 (原音行の Volume など) が System Settings の枠に出ていた。
各項目の意味と値の動き方は v1.9.51 までと同じ (下の表の「ノブ」の列は v1.9.51 までの割り当て)。

| 項目 | 選択肢 | 既定 | 意味 |
|---|---|---|---|
**v1.9.43 で並べ替え (ユーザー指定)**: K1 Seq Mode / K2 Line In / K3 MIDI Clock Out / K4 MIDI Clock Delay / K5 Punch-In Quantize /
K6 Automation Slew。「Punch-In Qntz」は「Punch-In Quantize」に。下の「any button: close」は削除し、6 行が収まるよう行を 2 ドット上 (y=14〜54) へ。
値は触れている行の枠 (x=127) に重ならないよう 2 ドット左 (Knob Assign / Looper Settings も同じ)

| ノブ | 項目 | 選択肢 | 既定 | 意味 |
|---|---|---|---|---|
| K1 | **Seq Mode** | Standard / Direct Jump | Standard | パターン切替のタイミング。Standard は**今のパターンが 1 周してから**、Direct Jump は**走行位置を保ったまま即時**。**Shift+STEP と Undo+STEP (1 周再生) の両方に効く** (v1.4.3) |
| K2 | **Line In** (v1.9.31) | On / Off | On (v1.11.0〜。それまでは Off) | 外部入力 (入力メールボックス) をモジュールで取り込んで原音に足すか。**Move の Sampling 画面でモニターを On にしているときは Off にする** (同じ音が二重に入る)。On でもケーブル未検出の間は足さない (下記「外部入力 (Line In)」) |
| — | **Line-In Gate** (v1.11.0、Audio。当初の名称は Noise Gate) | 下のページへ | Threshold Off | **Line In の音だけ**にかけるノイズゲート (Move 内部の音にはかけない)。Audio の一覧で押し込むと 1 階層下のページに入る: Threshold (Off、-60.0〜0.0dB、0.1dB 刻み。既定 Off = ゲートを通さない) / Attack (0.1〜100ms、既定 0.2ms) / Hold (0〜500ms、既定 100ms) / Release (1〜1000ms、既定 16ms)。処理は非表示の FX「NoiseGate」(`subfx_mod.c`) をそのまま使う。settings.txt の `ng_thresh` (0 = Off、1〜601) / `ng_attack` / `ng_hold` / `ng_release` (0〜200 段)。status の `sys` の 5 つ目が 1 のときこのページ (題は Line-In Gate) |
| — | **View > Mode** (v1.12.0) | FX Name / Loudness / Oscilloscope / Spectrum / Waveform (画面での並びは A-Z 順。保存する番号は 0 FX Name / 1 Waveform / 2 Oscilloscope / 3 Spectrum / 4 Loudness のまま = `view_mode_step`) | FX Name (当初の名称は Normal。内部では VIEW_NORMAL) | Patch Mode (と Session を押している間) の画面で、Behaviour の行より下 (y=25〜63、128x39 ドット) に何を出すか。FX Name 以外では行の FX 名・Looper の Mix ゲージ・`M: Manual`・`!Not saved!` を出さない (ユーザー指定)。**白黒反転** (ユーザー指定 2026-12-12): 絵 (列ごとの上端〜下端) は黒のまま残し、そこから 3 ドット以内 (dx² + dy² ≤ 10) だけを白く塗る (`drawViewInverted`)。Oscilloscope はパッチが ON (`patch_active`) の間、全体を反転。Waveform は**押してから離すまでの区間だけ**を反転: `view_feed` が列ごとに「その間にパッチが ON だったか」を記録し (`colflag`)、W のデータの後ろに 128 列ぶんの印 ('0' / '1') を付ける。縁は印のある列どうしの間でだけ広げる。境目の縁は徐々に変える (`viewRimRadii`): 入り際は区間の最初の列から 1 → 2 → 3 ドット、終わり際はパッチが OFF になった後の 3 列を 3 → 2 → 1 ドットの縁で描いてからふつうの描き方に戻る (画面の左端で始まっている区間は入り際の扱いをしない)。Spectrum は変えない。Behaviour が白黒反転 (Punch-In / Punch-In Rec) のときは、反転の箱と絵の間を 1 ドット空けるため一番上の行 (y=25) を描かない (倍率は変えない。ユーザー指定)。表示するのは FX を通った後の出力 (クリップ後、L+R の平均)。**Waveform**: 横 128 列 = 1 小節 (BPM 連動)、列ごとに最大 / 最小、右端が今。**Oscilloscope**: 直近 2048 サンプル (46ms) を 128 点、立ち上がりのゼロクロスで揃える。**Waveform と Oscilloscope の縦は等倍** (0dBFS で上下いっぱい。自動倍率 → 固定 2 倍と試した後、ユーザー指定で等倍に戻した 2026-12-12)。**Loudness** (ユーザー仕様 2026-12-12): LUFS (BS.1770 の K 特性 = 高域シェルフ + 38Hz ハイパスをサンプルレートに合わせて作る。左右のパワーの合計、-0.691 のオフセット。左右とも 0dBFS の 1kHz = 0.0 LUFS)。左 = Short-term (直近 **3 秒** = 規格どおり。v1.12.0 は 300ms だったが、ユーザー指定で v1.12.1 から 3 秒。10ms のチャンク 300 個の平均で、溜まるまではある分だけ)、右 = Integrated (Mode を Loudness に切り替えた瞬間から数え直す累計。400ms のブロックを 100ms ごと、-70 LUFS の絶対ゲートと平均 -10 LU の相対ゲート。0.1 LU 刻み 1000 本のヒストグラムで持つ)。計算は Mode が Loudness の間だけ (`view_loud_feed`)。データは `L<Short-term x10>,<Integrated x10>` (-9999 = 出せない → 画面は `-inf` / `---`)。画面 (v1.12.2 のレイアウト、ユーザー指定): エリア全体を 1 ドットの白枠 (0,26)-(127,63) で囲む (y=25 は Behaviour の反転の箱と接しないよう常に空ける)。その中に名前 (y=28)、2 倍の数字 (`bigText`、y=37〜50)、仕切りの点線 (x=64)、最下部に枠なしのメーター (x=3〜125 の 123 ドットが -36〜0 LUFS = v1.12.4。それまでは x=2〜125 が -60〜0。バーは y=55〜60 の 6 ドット。長さ = Short-term、Integrated までは白塗り、それより上は白黒交互の網掛け。Integrated が無い間は全部白。Integrated の位置に y=54〜61 の縦線、その左右 1 ドットは黒 = v1.12.3)。パッドが ON でも Punch-In でも同じ表示。**Looper の Mix ゲージ (v1.13.0)**: FX Name 以外でも、Looper が録音中か録音済みなら FX Name のときと同じゲージを y=57〜63 に出す (`drawLoopMix`)。その間、Waveform / Oscilloscope / Spectrum は 39 行を 31 行 (y=25〜55、y=56 は空き) に比例で縮め (`VIEW_H_LOOP`、DSP が送る座標は 39 行のまま)、Loudness は枠 y=26〜55、名前 y=28、数字 y=36〜49、メーター y=51〜53 (3 ドット、縦線も同じ高さ) に詰める。Loudness のデータだけは 80ms ごとに読む (`LOUD_POLL_MS`。数字が 20ms ごとに変わると読めないため。ユーザー指定)。**Spectrum**: 4096 点 FFT (Hann)、20Hz〜20kHz を対数で 128 本、-60〜0dBFS を 39 ドット、バーは 20 ドット / 秒で落ち、ピークは 2 秒ホールド。実装は `dsp/view.c`。音声スレッドはリングと列の更新だけで、FFT は `get_param("view")` (ui.js が status と同じ間隔 = 20ms ごとに読む。v1.11.0 で 80 → 20ms) の中で行う。データは 1 文字 = 1 値 (`'0'` + 値)、先頭が種類 (W / O / S)。status の `view` は Normal のとき出さない。settings.txt の `view_mode` (0〜3)。カテゴリの並びは File / Audio / View / MIDI / Sequencer |
| — | **View > Refresh Rate** (v1.12.0) | 25fps / 50fps | 50fps | 画面側 (ui.js) が status と View のデータを読んで描き直す間隔。50fps = 20ms、25fps = 40ms (v1.10.0 までは 80ms 固定)。settings.txt の `refresh_ms` (20 / 40)。25fps のときだけ status に `poll: 40` を出し、ui.js の `poll()` がその間隔で読む |
| — | **View > Level Offset** (v1.12.0。v1.12.0 での名称は Loudness Offset、v1.12.1 で改名) | -24〜+24dB (1dB 刻み) | 0dB | Loudness の Short-term と Integrated の表示 (とメーター) に足す値。再生機 → Line In の間でレベルが下がるぶんを戻して、元の曲の LUFS と同じ数字で読むためのもの (ユーザー指定 2026-12-12)。計測そのものは変えない。**Waveform / Oscilloscope の縦にも同じ dB を掛ける** (`view_format` で 10^(dB/20) 倍。0dB で等倍。Spectrum には掛けない)。settings.txt の `loud_offset` |
| K3 | **MIDI Clock Out** (v1.9.27) | On / Off | On | MIDI クロック (と Start / Stop) を送出するか。**On でも、Move 本体が MIDI クロックを送出している間は送らない** (下記) |
| K4 | **MIDI Clock Delay** (v1.9.23) | -100〜+100ms (1 ノッチ 1ms、速く回すと最大 4ms) | +0ms | 送出する MIDI クロックの位相をずらす。+ で遅く、- で早く (下記) |
| K5 | **Punch-In Quantize** | Off / 1/16 / 1/8 / 1/4 / 1/2 / 1bar | Off | 走行中の手動パンチインをその刻みにクォンタイズする |
| K6 | **Automation Slew** (v1.9.43) | 0〜400% (0 付近が細かい 2 乗カーブ) | 0% | 記録した FX Amount のオートメーションをなめらかにする (下記) |

**Automation Slew (v1.9.43、ユーザー仕様)**: オートメーションの記録があるステップに来たら、**ステップの頭で、いまの値
(1 つ前の値。移動中ならその途中の値) からそのステップの値へ、1 ステップの x% の時間をかけて直線で着く**。0% は従来どおり階段状。
100% でちょうど 1 ステップ、400% は 4 ステップぶんの傾きで動き、途中で次のステップが来たらその位置から次の値へ向かう。
- ノブは 0〜200 段、x = 400 × (段/200)² (100 段 = 100%、71 段 ≒ 50%、10 段 = 1%)。表示は 10% 未満だけ小数 1 桁。settings.txt の `auto_slew` (段)
- 移動はステップの頭でだけ始める (`step_serial`)。手で回す・外部 CC が来るとそのノブの移動は止まる。Sampling + ノブで記録中のノブも止まる
- 実測 (テスト、120 BPM、K8 の記録を 0 / 100% と交互に置いたパターン、0 → 100% のステップ): 0% = 頭で 1.000 /
  50% = +25% の位置で 0.507、+50% で 1.000 / 100% = 前のステップの終わり 0.002 → +25% 0.257 / +50% 0.512 / +75% 0.743 /
  400% = 0.404〜0.570 の間を行き来 (理論値 0.43〜0.57)

**設定は保存される** (v1.4.3)。`<module_dir>/settings.txt` に 1 行 1 項目で書き、
起動時に読み戻す。変えた瞬間に書くので、電源を切っても残る。
キーは `seq_mode` / `punch_quantize` / `clock_delay` / `clock_out` / `line_in` / `auto_slew` (v1.9.43)。
**既定値は必ず読み込みの前に置く** — v1.9.27〜30 は `clock_out_user = 1` を読み込みの後に書いていたため、
MIDI Clock Out を Off で保存しても再起動で On に戻っていた (v1.9.31 で修正、テストあり)。

> **Shift + STEP13 でモジュールが終了する件 (v1.9.24 で調査)**: Schwung 本体のショートカット
> (Shift + STEP13 = Tools メニューを開く、長押しで最後のツールを再開) が、モジュールより先に押下を取って
> オーバーテイクを抜けている (`schwung_shim.c` の `Shift+Step13 without Vol — immediate tools shortcut`)。
> モジュールにはボタンが届かないので、モジュール側では止められない。Schwung の設定 **Shortcuts → Open With** を
> 既定の `Both` から `Shift+Vol` にすると、Shift + STEP13 単独では反応しなくなる (Shift + Volume + STEP13 で Tools)。
> 同じく Shift + STEP2 の長押し (Schwung の設定を開く) も `Shift+Vol` で止まる。

**【撤去】MIDI Sync Dly** (v1.3.2 で入れ、v1.3.4 で外した)。
累積器へオフセットを足す方式では、同期のズレが少しずつ大きくなる症状が出た。

**MIDI Clock Delay (v1.9.23 で再追加)**。v1.9.21 で走行中のクロックをシーケンスの位置から作るようにしたので、
「クロックの位置 = シーケンスの位置 − Delay」として作り直した。差は何分走らせても Delay のまま (累積しない)。

- **+** … Play でシーケンスが先に走り、Delay ぶん経ってから Start と頭の F8 を送る (外部機器が遅れて走る)
- **−** … Play でまず Start と F8 を送り (プリロール)、Delay ぶん経ってからシーケンスが走る (外部機器が先に走る)。
  プリロール中にもう一度 Play で取り消し (Stop を送る)。Rec + Play も同じく、走り出すときに Punch-In Rec へ入る
- **Move の小節に合わせて走るとき (Move 再生中の Play = 外部クロック → Move で同期しているとき) と追従モードでは使わない**
- 走行中に値を変えるとその場で効く (+ へ回すと tick が少し止まり、− へ回すと数 tick まとめて出る)。停止は即時に Stop
- 実測 (テスト、120 BPM / Swing 58%、3 分): 0 / +50 / −50 / +100 / −100ms → クロックとシーケンスの差の平均 +0.0 / +50.0 / −50.0 / +100.0 / −100.0ms、
  ばらつき 1 ブロック (2.9ms) 以内。Move の小節に合わせたときは −100ms でも Start とシーケンスが同じブロック

K1 / K4 / K5 は 2 択なので 1 ノッチ回すだけで切り替わる (右 = On、左 = Off)。
**Delete + ノブタッチでその項目を初期値へ戻す** (v1.9.28。Morph / Common 画面と同じ操作)。
そのため **Delete では画面を閉じない** (以前は Delete でも閉じていて、初期値へ戻す操作ができなかった)。
M (ヘルプ) 以外のボタンで閉じる。停止中の Shift+STEP は Seq Mode に関わらず即時。

**画面名は System Settings** (v1.4.3 で System Menu から改名)。
**開くのは Shift + Mute** (v1.3.1)。当初 Shift + STEP2 にしたが、
パターン 2 を Shift+STEP で選べなくなるので移した。
Mute 単押しはヘルプ、Shift を押しながらだと System Menu。

**Punch-In Qntz は「キューイング」**。境界が来たとき
**「いま指はどうなっているか」**でその周期の扱いを決める (v1.4.1)。

| 境界までに溜まったキュー | 動作 |
|---|---|
| ON だけ | 次の境界で **ON** |
| OFF だけ | 次の境界で **OFF** |
| ON → OFF | 次の境界で **ON**、その次で **OFF** |
| OFF → ON | 次の境界で **ON** (ON が勝つ) |

**ON が最優先**で、OFF は 1 周期繰り延べる。こうすると、境界の直前に離しても
空振りせず、必ず 1 周期ぶん鳴る。押しっぱなしなら鳴り続ける。

押した**回数**を順に追うのではなく**最後の状態**で決めるので、
連打しても遅れが溜まらない。状態は `punch_q_want` (次の境界での状態)、
`punch_q_off_next` (鳴らしたあと止めるか)、`punch_q_on` (いま鳴っているか) の 3 つ。

**ゲート型 FX の再トリガー** (v1.4.2): Sampler や Dub Siren は
「ゲートの立ち上がり (OFF→ON)」で発音する。すでに鳴っている状態で
新しい ON のキューを消化するとき、`patch_active` が 1 のままだと
立ち上がりが伝わらず、**連打しても 1 回しか鳴らない**。
そこで `retrigger_gate_fx()` でいったん `set_gate(0)` を送り、
そのうえで ON にし直す。実測: `set_gate(1)` を 5 回続けると 1 発、
間に 0 を挟むと 5 発。

キューが残っている間と鳴っている間は、シーケンスに制御を渡さない。
渡すと空ステップで `patch_active` が 0 に上書きされ、鳴らない。
**Off にしたらキューは捨てる** (持ち越すと、Off なのに鳴り続ける)。

**Rec=OFF の走行中は、停止中と同じ Behaviour (Toggle / Punch-In) を使う** (v1.3)。
空のステップに来たときの扱いは Behaviour で変わる (v1.3.7):

| Behaviour | 空ステップ |
|---|---|
| Punch-In | 素通しへ戻る |
| **Toggle** | **ユーザーが ON にした状態を保つ** |

v1.3.6 までは一律で解除していたため、Toggle を選んでも Punch-In と同じ挙動になっていた。
判定には `toggle_user_on` (ユーザー自身が ON にしたか) を使う。
シーケンスが鳴らしたパッチは対象外で、Play/Stop や Punch-In への切替で落ちる。

**`toggle_user_on` はシーケンスのゲートが鳴らした時点でも落ちる** (v1.9.0)。
以前は立ったままだったので、Toggle で何か ON にしたあとにゲートのあるステップを通ると、
その後の空ステップで**シーケンスが鳴らしたパッチ**が ON のまま居座った
(`cur_patch` はシーケンスのパッチに切り替わっているのに、`toggle_user_on` が 1 なので解除されない)。
空のシーケンスで Toggle → Undo+STEP (1 周再生) → 空のシーケンスへ復帰、で原音が戻らなかったのはこれ。
実測 (1 周再生の Step13 に TapeStop、FX Amount 100%、入力 440Hz 振幅 8000):
復帰後の出力 RMS が 旧 = 0 (無音のまま) → 新 = 5573 (原音 5572 と同等)、`patch_active` 1 → 0。
ゲートの無いシーケンスを 1 周再生しただけなら、ユーザーの Toggle はそのまま保たれる。
Rec 点灯中 (Step Rec / Punch-In Rec) は従来どおり Punch-In 固定。

## Patch Bank (v1.10.0)

パッチ 32 個 + シーケンス 16 個 + サンプルを **バンク (フォルダ)** 単位で持ち、System Settings > File で切り替える。

```
Factory (読み取り専用): <module_dir>/banks/Factory/<名前>/
User                  : /data/UserData/UserLibrary_base/Schwung/FreakyTweaker/banks/User/<名前>/
    patches/NN.txt   … 1 個以上あればバンクとみなす
    sequences/NN.txt
    samples/         … そのバンクが使うサンプル (Sampler の bank/)
```

- **起動時**: `settings.txt` の最後の行 `bank <root>/<名前>` のバンクを開く。記録が無ければ最初の User バンク、
  User バンクが 1 つも無ければ Factory01 を `User<年月日>` としてコピーして開く
- **自動保存**: 編集は最後の操作の 1.5 秒後に今のバンクへ書く (1 回の status 呼び出しにつき 1 ファイル、UI スレッド)。
  パッチ切り替え・バンク切り替え・終了のときも書く。バンク切り替えでは切り替え前のバンクの 32 パッチすべてを書く
- **Load**: 一覧 (Factory → User、名前順。今のバンクに `*`) から選ぶ。停止中は次のブロックで、走行中は次の小節の頭で切り替える
  (それまで `Bank load queued`)。ファイルの読み込みは UI スレッド、オーディオスレッドはメモリ上の入れ替えだけ。
  Factory を選ぶと確認 (`This bank is / Protected. Save as / a User bank?`) → OK で名前を付けて User バンクへ保存して開く。
  Cancel / Back は一覧へ戻る (Factory を直接は開かない)
- **Save**: 今の内容を別の User バンクへ (`<Save to New>` で新規、既存は上書き確認)。保存先が今のバンクになる
- **Rename / Delete**: User バンクのみ。今のバンクは消せない (`Load another bank first.`)
- **完了の表示**: `Bank Loaded!` / `Bank Saved!` / `Bank Renamed!` / `Bank Deleted!` を 1 秒 (ボタンを押すと消える)
- **名前**: 20 文字まで。先頭のドット・空白と `/ \ : * ? " < > |` は使えない。大文字小文字だけ違う名前は同じとみなす
- **命名画面**: 画面のキーが 32 パッドに対応 (8 列 × 4 段)。文字は白、`...` (文字種 abc / ABC / 123 / 記号) は緑、space は黄、
  `<-` は青、OK は赤。ジョグで選んで押し込みでも入力できる (Shift + ジョグ = 文字種)。Back で取り消し
- **`!Not saved!`**: 書き込めないバンクを開いている間、Edit Mode / Patch Mode の右下 (y=57) に出す

### サンプルの置き場所 (Sampler)

一覧は **bank/ → user/ → factory/** の順 (最大 256 個)。

| 表示 | 実体 |
|---|---|
| bank/ | 今のバンクの `samples/` |
| user/ | `/data/UserData/UserLibrary/Samples/Schwung/FreakyTweaker` |
| factory/ | `<module_dir>/samples` |

user/ か factory/ のサンプルを選ぶと、最後の操作の 1.5 秒後にそのファイルを今のバンクの `samples/` へコピーし (同名は上書き)、
パッチの参照を bank/ に付け替える。バンクを別名で保存するときも、参照しているサンプルをコピー先へ取り込む
(バンクのフォルダだけで完結する)。取り込みに失敗したら `Sample load err!`。
一覧の作り直しは起動時・バンクのロード時・取り込み時だけ (ファイルを足したらバンクを読み直す)。

## ステップシーケンサ

**停止中 (Rec 消灯) の STEP ボタンは「パターン一覧」を表示する** (v1.2.1)。
走行中に Shift を押したときと同じ見え方で、どのパターンにデータがあるかが分かる。
パターンの**中身** (どのステップに何が入っているか) を見るには Rec を点ける。
以前は Behaviour が Punch-In のときだけ一覧、Toggle だと中身、と分かれていて
紛らわしかった。


16ステップ × 16シーケンス。各ステップに「どのパッチを有効化するか」を仕込み、
**ステップに何も入っていない区間は素通し**(外部入力やMove本体の音がそのまま出る)。

| 操作 | 機能 |
|---|---|
| **Play** / 外部MIDI Start | 走行開始・停止 (Startは頭出しも行う) |
| **Step + パッチパッド** | そのステップにパッチを仕込む |
| **Step 単押し** | そのステップのトリガーを削除 (伸長分も一緒に消える) |
| (ステップボタンは **CC 16-31 と Note 16-31 の両方**を受け付ける) | |
| **Step A を押したまま Step B** | ゲートを A..B へ伸長 (**循環する**: 15→16→1→2 も可) |
| **DELETE + Step** | そのステップのゲートを消す (伸長分も一緒に消える) |
| (削除済み) DELETE 押しっぱなし | 以前は走行位置が通過したゲートを消していたが、Delete + FX Amount タッチ (オートメーション消去) と押し方がぶつかるため撤去。個別は Delete + Step、全体は Shift + Delete |
| **Shift + Step** | シーケンス切替 (16個) |
| **Undo + Step** | 現在のパターンを最後まで鳴らしてから、そのシーケンスを**1周だけ**鳴らし、終わったら元へ戻る |
| **Shift + メインエンコーダ** | Swing (50% = ストレート 〜 75%)。**1ノッチ = 1%**。**Shiftを押している間**はBPMの表示位置に `Swing: 75%` を出す |
| **Rec** (走行中) | リアルタイム録音の待機/解除。待機中は Rec ボタンが**赤点滅** |

### 編集対象パッチ (sel_patch)

シーケンス走行中は「鳴っているパッチ」と「編集しているパッチ」が別になりうる。
そのため編集系の処理はすべて `edit_target()` を経由する
(範囲設定・エンドポイント編集・パラメータ編集・FXアサイン・FX SELECTの初期値・
画面表示・パッドLED)。

**分岐するのは `seq_owns_transport()` が真の間だけ。** 常時 `sel_patch` を見ると
シーケンス停止後も古い選択が残り、通常編集が別のパッチに書き込まれてしまう
(v0.30で「違うFXの編集画面が出る」「FX SELECTが効かない」原因になっていた)。

FXアサイン確定時に `engine_apply_patch()` を呼ぶのは、
**編集対象が鳴っているパッチと同じときだけ**。別パッチを編集中に呼ぶと
鳴っている音のFXが差し替わってしまう。

### リアルタイム録音

走行中に **Rec** を押すと録音待機になる(Recボタンが赤点滅)。
この状態で**パッドを押してパンチインすると、押していた長さがそのまま1本のゲートとして
記録される**。押した瞬間の位置を起点にし、ステップが進むたびにゲートを伸ばして、
離した時点で確定する。手で置いたゲート伸長とまったく同じデータになるので、
録音後に Step 単押しでまとめて消せる。

パンチイン先を押し替えると、そこから新しいゲートが始まる。
停止すると録音待機も解除される。

**ゲートが覆った範囲にあった既存の入力は消える。** `seq_set_gate()` は先頭を書くだけでなく
通過する範囲のステップをクリアするので、既存パターンに録音を重ねても新旧が混在しない。

### 履歴系FXの連続配置

Reverse / TapeStop / Roll / BeatRepeat を**隙間なく並べても毎回発火する**。

`release()` を呼ぶ条件は3つ:

1. パッチが解除された(素通しに戻った)
2. 別のパッチへ切り替わった
3. **ゲートの先頭に入った**

3が無いと、同じパッチを隣接ステップに並べたときに `patch_active` も `cur_patch` も
変わらないため Trigger が再度立ち上がらず、2つ目以降が無反応になる
(v0.32で実際に発生)。ゲート頭で演奏状態だけリセットするので、
入力履歴は保持したまま毎回頭から効く。

### 手動パンチイン

シーケンス走行中でも**パッドを押している間は手動が優先**される(離すとシーケンスへ復帰)。

**表示対象(view_patch)はシーケンスに追従しない。** 画面左上のパッチ番号 `P**` も
これを表示する(鳴っているパッチ `status.patch` を出すとステップ毎に番号が暴れる)。 鳴っているパッチはステップ毎に
変わるので、画面やパッド表示をそれに追従させるとデフォルト画面でも編集画面でも
表示が目まぐるしく切り替わって操作できない。更新されるのは**ユーザーがパッドで
選んだとき**だけ。
そのパッチが置かれているステップは、パッドと同じく点滅する。将来リアルタイム入力をステップへ記録できるようにするため、
この優先順位にしてある。

### 歩進はサンプルクロック基準

**ステップの歩進は必ずオーディオのサンプル数で行い、ホストの拍位置は
「ゆっくり引き込むための基準」としてのみ使う(PLL的)。**

`get_beat_position()` を毎ブロック読んでそこから位置を直接求める実装だと、
操作が激しいときにAPIの取得が滞り、**そのまま歩進が遅れてマスターとズレていく**
(v0.30で実際に発生。音は正常なのにシーケンスだけ遅れる、という症状)。

現在の実装:

- 位置 `seq_pos` は `frames / ステップ長` で毎ブロック加算(サンプル基準・厳密)
- `get_beat_position()` は**8ブロックに1回**だけ読む
- 誤差が1ステップ未満なら `err * 0.02` で緩やかに引き込み、大きくずれたら即座に合わせる
- スイング使用時は許容誤差を広げる(意図的に拍からずらすため)

これによりノブ操作の激しさに関わらず歩進が狂わない。回帰テストでは
FX Amountを連打しながら5秒走らせ、ちょうど2.5周することを確認している。

### MIDIクロック送信 (マスター動作)

**既定で有効** (`ui.js` の `SEQ_CLOCK_OUT = true`)。**24ppqn の MIDI Clock と Start/Stop を
外部へ送出**して外部機器をスレーブにできる。Move をマスターにするのが最も安定する運用。テンポは内部BPM
(ジョグで変更 / ジョグ連打でタップテンポ / Shift+ジョグでSwing)。

- 有効にすると `SEQ_FOLLOW_HOST` は自動的に無効化される。自分が基準になるので、
  ホストの拍位置に追従すると基準が二重になって揺れるため。
  v1.9.13 から DSP 側で **追従 = `SEQ_FOLLOW_HOST` かつ クロック送出なし** (`update_follow()`) として決める。送る順序には依存しない。
  ui.js は `clock_out` → `seq_follow_host` の順に送る。**逆順だと、追従 ON からクロック送出 ON までの数ブロックの間に
  Move の再生を検知して勝手に走り出していた** (set_param とオーディオは非同期。v1.9.12 までの実機不具合)。
  追従が切れたときは拍の原点を捨て、追従が始めた走行なら止める
- 送出は `host->midi_send_external()`。ロックフリーのリングバッファなので
  オーディオスレッドから安全に呼べる(`schwung_shim.c` の
  `overtake_midi_send_external` のコメント参照)
- **パケットのヘッダは `(cable << 4) | CIN` で、外部ポートはケーブル2**。
  ケーブル0で送るとMove内部宛てになり、外部には出ない(v0.32で出なかった原因)。
  既存モジュールも `2 << 4 | 0x0b` の形で送っている(`src/modules/controller/ui.js`)
- **クロックは走行に関わらず常時送出**する。一般的なクロックマスターの挙動で、
  停止中でも外部機器がテンポを掴んでおける。Start/Stop はシーケンサの走行に連動
- **走行中の tick はシーケンス自身の位置から作る** (v1.9.21)。スイングを外した位置 (`seq_straight_pos()`) が
  n/6 ステップを越えたブロックで n 番目の F8 を送る。停止中だけ従来どおりサンプル数で自走する。
  位置は「16 ステップの周回数 (整数) × 16 + 周内の位置」で毎回作り直す (差分を足し込むと数時間で丸め誤差が溜まり、
  小節の頭の tick が 1 ブロック遅れることがあった)。位置が 1 tick 以上飛んだとき (Move の小節へ合わせ直した等) は溜め込まずに捨てる
- **Start の直後に 0 番目の F8 を同じブロックで送る** (v1.9.21)。多くの機器は Start 後の最初の F8 を頭として数えるので、
  v1.9.20 までは外部機器が 1 tick (120 BPM で 20.8ms) 遅れて走っていた

> **【v1.9.21 の修正】Swing をかけると、送出クロックと内部シーケンスが少しずつずれた** (ユーザーが TR-909 / Digitakt で確認。Swing 58%。50% ではずれない)。
> 原因は 2 つ。(1) シーケンスは「ブロック先頭のステップの長さ」でブロック全体を進めていたため、スイング中はステップの境目を
> またぐたびに次のステップを違う長さで進め、その誤差が補正されずに溜まっていた。ブロックを境目で分けて進めるよう修正
> (`seq_advance`)。(2) 走行中もクロックを独立したサンプル累積で作っていたので、シーケンス側だけがずれると差がそのまま開いた
> (Move の小節に合わせ続ける host_lock 中も、Move の拍の速さと get_bpm が違えば同じことが起きる)。位置から作る方式へ変更。
> 実測 (仮想ホスト): 120 BPM / Swing 60% で 10 分後 +878ms → ずれなし。Swing 58% の 4 分間で小節の頭の tick のずれ −19 tick (約 396ms) → 0。
> Move の拍 120.05 / get_bpm 120.0 の host_lock で 10 分後 +244ms → ずれなし。送出クロックの間隔はスイング中も 7〜8 ブロックのまま (スイングしない)
- `module.json` に `midi_out: true` が必要
- **MIDI Clock Out (System Settings K3 (v1.9.42 までは K4)、v1.9.27)**: On / Off (settings.txt の `clock_out`、既定 On)。
  **On でも、Move 本体の MIDI Clock Out が有効な間は送らない**。Move の `/data/UserData/settings/Settings.json` の
  `"midiClockMode"` を get_param (UI スレッド) の中で 1 秒ごとに読み、`output` なら止める (読めない・キーが無い・
  `input` / `off` なら送る = 従来どおり)。表示は On / Off だけにした (ユーザー決定: 「Auto」と書いて何が自動なのかを考えさせない)
  - 【v1.9.26 までの不具合】Move の Clock Out を ON にして外部機器を同期させた状態で起動すると、外部機器のテンポが 2 倍になった。
    Move と Freaky Tweaker の両方が同じ外部ポートへ F8 を送り、外部機器が 1 拍 48 tick を数えていた
  - 送出を止めても**追従モードにはならない** (Play の挙動は変えない。追従は ui.js の SEQ_CLOCK_OUT = `clock_out_req` で決める)。
    送出中に Move 側が output になったら Stop を送って黙る
  - 実測 (テスト): midiClockMode output / input / off / ファイル無し → 2 秒の F8 が 0 / 96 / 96 / 96。
    走行中に output へ変えると 653ms 後に Stop、以後 F8 は 0
- 以前は送出中に画面へ `MCLK` と出していたが、現在の画面には出していない

### 同期の計測

`ui.js` の `SHOW_SYNC_DEBUG = true` でフッタに実測値が出る。

```
e-0.12 mx0.45 fps344
```

| 値 | 意味 |
|---|---|
| `e` | 自走位置とホスト拍位置の誤差 (16分単位。+ならホストが先行) |
| `mx` | 直近の最大誤差 |
| `fps` | 1秒あたりの `process_block` 呼び出し回数 (正常なら約344) |

誤差は `seq_pos` の周期(16ステップ)で折り返して計算する。
折り返さないと `target` だけが増え続け、**1周ごとに16ずつ誤差が開いて見える**
(v0.31.1の計測バグ)。

### クロックとトランスポート

**FXモードでは realtime メッセージ(0xF8/0xFA/0xFC)がDSPへ配送されない。**
`schwung_shim.c` はこれらを `overtake_dsp_gen`(generator)にしか渡しておらず、
`overtake_dsp_fx` には渡さない。そのため MIDIクロック同期は使えない。

代わりに **`host->get_beat_position()`** を使う。走行中は経過拍数、停止中は負値を返すので、
**走行状態・テンポ・位相がまとめて取れる**。これによりホストのトランスポート
(外部MIDI Startで動くMove側トランスポートを含む)に追従して走行する。

`ui.js` の `SEQ_FOLLOW_HOST = false` にすると追従をやめ、Playボタン専用の自走モードになる。
走行状態は画面を切り替えても保持される。

### Move 再生中の Play は Move の次の小節の頭から (v1.9.12)

既定の設定 (クロック送出 ON = 追従 OFF) で、Move 側が再生中に Play を押すと、**すぐには走らず Move の次の小節の頭で
ステップ 1 から走り出す**。小節は `get_beat_position()` (Move の再生開始からの拍数) を 4 拍ずつ区切ったもの (4/4 前提)。

- 押した位置が小節の頭を過ぎた直後でも、**厳密に次の小節まで待つ** (ユーザー確認済み)
- 待機中は拍位置を毎ブロック読み、小節の頭に一番近いブロックで走り出す (ずれは最大で半ブロック ≈ 1.5ms)
- 待機中は **Play が赤点滅**。**もう一度 Play (Rec+Play も) で取り消し**。**待機中に Move が止まったら取り消し**
- **Rec+Play** も Move 再生中だけ待つ (走り出すときに Punch-In Rec へ入る)。Move が止まっていれば従来どおり即座
- 走り出した後は `host_lock`: Move が走っている間、既存の追従と同じ引き込み (8 ブロックごと、誤差の `seq_lock` = 2%) で
  Move の小節に位相を合わせ続ける。外部へのクロック送出はそのまま。Move が止まったら自走に戻る (止まらない)
- 実測 (テスト): 拍 9.004 で押す → 拍 11.999 のブロックで開始 (小節 12.0 に対し −0.52ms)。
  get_bpm を 0.4% ずらしても 8 小節後の誤差 +1.8ms (合わせないと約 66ms ずれる)

**【v1.9.12 まで】Move 再生中にモジュールを起動すると、勝手に走り出してずれたまま自走していた。**
ui.js が「追従 ON」→「クロック送出 ON (= 追従 OFF)」の順に送り、その間にもオーディオのブロックが走るため、
その数ブロックで Move の再生を検知して走り出していた。v1.9.12 は DSP の既定を 0 にしただけで、この隙間は残っていた。
さらに追従が切れても `seq_have_beat` と拍の原点が残り、**Play で Move の小節から走らせても残った原点へ引き込まれて
STEP 6 や 11 から始まった** (起動のたびに変わる)。v1.9.13 で `update_follow()` と送信順の入れ替えで解決。
追従モード (`SEQ_CLOCK_OUT = false`) の「Move が走ったら頭出し / 止まったら停止」は従来どおり。

### Play ボタンLED

シーケンサ走行中は Play ボタンが**赤点灯**する。

### Move標準シーケンサとの関係

`button_passthrough` を持たないので、**Playボタンは Move 本体に届かない**。
Freaky Tweaker のシーケンサだけが走る (`midi_out: true` は外部 MIDI ポートへのクロック送出用で、
Move 本体のトランスポートには影響しない)。

ただし**外部MIDIクロックを受けたときに Move 本体が同期して走り出すのは止められない**。
Move自身の同期動作であり、shim も「ハードウェアmmapのMIDI_IN領域に書くと Move のプロセスが
落ちる」として触れていない(`shim_block_cable2_in_sh_midi` のコメント参照)。
外部同期を使わずMove側を止めたい場合は、Move の設定で MIDI Clock In を切り、
Playボタン + タップテンポで走らせる。

### ステップLED

| 表示 | 意味 |
|---|---|
| パッチの色 | ゲートの先頭 |
| 同じ色を大きく落とした輝度 | ゲートの伸長部分 (先頭と見分けがつくよう `FXM_GATE_TAIL_DIM` = 0.15) |
| 白 | 現在の再生位置 |
| Shift / Undo 押下中 | シーケンス選択 (使用中 = 薄い白 / **再生中のもの = 点滅**) |
| 点滅 | 編集対象に選んでいるパッチが置かれたステップ |

色は毎回パッチから引いているので、**パッチの色を変えるとステップの色も自動で追従する**。

### 保存

シーケンスは今のバンクの `sequences/NN.txt` に **1シーケンス1ファイル**で保存する (v1.10.0〜。それまでは `<module_dir>/sequences/`)。

### 実装上の注意

シーケンサはオーディオスレッドで進むため、そこからのパッチ切替は
**メモリ確保もファイルI/Oも行わない** `request_patch_switch_rt()` を使う。
**確保済みでないパッチには切り替わらない**ので、必要なFXインスタンスは
先にMIDI/UIスレッド側で確保しておく必要がある。確保のタイミングは3つ:

1. **起動時** — 現在のシーケンスが参照する全パッチ(`prepare_sequence_pool`)。
   これが無いと「起動直後にクロックを受けて走り出したとき、確保済みの1種類しか
   トリガーされない」ことになる
2. **シーケンス切替時 / ステップ編集時** — 同上
3. **保険** — RT切替が確保待ちで弾かれたら `seq_pending_prepare` に記録し、
   次の `get_param`(ui.jsから定期的に呼ばれる=UIスレッド)で確保する

### EDIT画面の行配置

- 最上段は `P**` + ゲージ。編集端点(St/En)はパッドの点滅で分かるので出さず、
  ゲージを右端まで広げている。BPM は出さない
- 7行のとき最下行が1ドット見切れていたので、先頭を1ドット上へ詰めた
  (6行以下は y=9 始まり、7行は y=8 始まり)
- **タッチ中のエンコーダに対応する行は白い枠線で囲む**(フォント上下2ドットの
  余白を含む高さ11px。上下1ドットだと窮屈に見えたため広げた)。本来は白黒反転にしたかったが、ホストの `print()` は色引数を
  受け付けず白文字しか描けないため、白帯の上では文字が消えてしまう。
  黒で文字を描く手段が無いので、枠線で代替している
  (**v1.9.14 追記**: 2026-01 以降の Schwung のソースでは `print()` の色は `set_pixel` にそのまま渡り、0 で黒い文字が描ける。
  この観察は古いホストのものか、別の原因だった可能性がある。v1.9.14 で実機でも黒い文字が描けることを確認した)

**Punch-In の表示 (v1.9.15〜17)**: Patch Mode 画面で Behaviour が **Punch-In / Punch-In Rec** のときだけ、
`Behaviour: ` の後ろのモード名を白黒反転する (文字 + 周囲 1 ドットを白で塗り、文字を黒で描く)。Toggle・Step Rec は反転しない。
v1.9.14 では画面全体を反転したが、**実機の液晶に縦横の線が出た**ため取りやめた (文字の黒描画自体は実機で確認できた)。

- **Schwung の画面フォントは文字ごとに幅を詰めたプロポーショナル** (`scripts/generate_font.py` の 5x7 を実幅に詰め、字間 1 ドット)。
  位置と箱の幅は `text_width()` の実幅で決める。1 文字 6 ドットで数えると右の余白が 4〜5 ドットになった (v1.9.15 の実機)
- モード名は `2 + text_width("Behaviour: ") - 4` から描く (v1.9.18。`:` の右の空きが 3 ドット)
- 録音中の表示は `Punch-In Rec` (v1.9.17 まで `PunchInRec`)。ふつうの空白 (字間込み 7 ドット) だと右端から 3 ドットはみ出すので、
  `Punch-In` と `Rec` を別々に描いて間を 4 ドットに詰めている (箱の右端がちょうど x=127)
- UI スモークテストは実機の文字幅表 (`GLYPH_W`) で `text_width` とはみ出しを測る (v1.9.17)。「反転する / しない」の 6 ケース

**文字の位置 (v1.9.18、ユーザー指定)**: 行サマリ (Patch Mode / Edit Mode の `1:FX名`) と、Morph Edit / Common Param Edit の
パラメータ名は 1 ドット字下げ (x=3)。**1 行目 (`1:`) だけ x=5**。`1` の字幅が 3 ドットと他の数字より 2 ドット細く、
`:` 以降が左へずれるため。Mute と値の位置は変えていない。
System Settings の項目名から `K1` などの接頭辞を外した。

FX Select で **None** を選ぶと、FX と一緒に**範囲設定も消える**
(残すとFXが無いのにパッドにグラデーションが出続ける)。

## Looper (v1.1)

**FX ではなく本体の固定機能。** FX の行・パッチ・シーケンスとは独立して動き、
それらを切り替えても影響を受けない (Insert FX として作ったが、シーケンス再生との
噛み合わせが悪かったため v1.1 で本体機能へ移した)。

- **Loop ボタン**で録音を始める。停止中は即座に、**走行中は次にシーケンスが頭へ戻ったとき**に
  始まる (それまでは「予約」状態)。Loop Length ぶん溜まったらループ再生へ移る。
  録音中は原音を素通しする
- 録音の長さは **Loop Len** (1 / 2 / 4 / 8 bar、既定 4 bar) と**録音開始時の BPM** で決まる。
  録音後に Loop Len や BPM を変えても、鳴っているループの長さは変わらない
  (`rec_bars` / `rec_bpm` に録音時の値を保持)
- **Mix** (原音のみ ⇄ ループのみ) は Patch Mode または Shift を押しながら **K1**。
  録音がある間だけ効く。原音とループは無相関なので**等パワー (cos/sin)** で混ぜる
  (線形だと中間で約 3dB 凹む)
- **Delete + Loop** で消去。**Shift + Loop** で Looper Settings 画面

### Looper Settings (Shift + Loop)

| ノブ | 項目 | 選択肢 | 既定 |
|---|---|---|---|
| K1 | Loop Len | 1 / 2 / 4 / 8 bar | 4 bar |
| K2 | Mode | Repitch / Stretch | Repitch |
| K3 | Fade | 継ぎ目のクロスフェード 0〜100% (ループ長に対する比) | 0% |

- **Repitch** … 録音時と現在の BPM の比で再生速度を変える (テンポを変えるとピッチも変わる)
- **Stretch** … SOLA タイムストレッチ (`dsp/tstretch.c`、danigb/timestretch の方式。
  シーケンス長 100ms / オーバーラップ 20ms / 継ぎ目探索窓 15ms) でピッチを保ったまま
  テンポに追従する。位相ボコーダも試したが、比が 1.0 から少し外れただけで位相の
  食い違いが目立ったため SOLA にした。探索窓が無いと 440Hz の純音でも -20dB の倍音が乗った
- **Mode の切替は再生中なら 1 周の区切りで反映**する (途中で切り替えると位置が飛ぶため)。
  それまでは画面に予約した値を出す
- Loop ボタンの LED: 未録音 = 点灯 / 予約中 = 200ms 点滅 / 録音中 = 80ms 点滅 / 録音済み = 400ms 点滅

シグナルフロー上は **FX の行より前 (原音の段階)** に入る。Looper の出力 (原音 + ループ) が
そのまま各行の入力になるので、ループにも FX がかかる。録音バッファは 32 秒
(8bar を BPM 60 で収められる長さ)。

## 画面の表記

- `AMT` という表記は使わない。ゲージの左には `P**`(パッチ番号)を置く
- **Shift(MoveShift)を押している間**、BPMの位置に `Swing: 75%` を出す。
  `status.shift` は Session&Note ボタン(画面切替用の旧名)なので、
  Swing表示には本物の Shift を示す `status.shift_key` を使う
- BPM は全画面で `rightX()` により**右端ぴったり**に揃える。フォントは1文字
  「5px + 右1pxの間隔」なので、`128 - len*6` だと末尾の間隔ぶんが1ドット空く。
  +1 して詰めている
- Behaviour は常に `Behaviour: ` を付けて表示する。長いモード名では右端が見切れるが、
  画面ごとに表記が変わるほうが紛らわしいので統一を優先する
- **単語の頭だけ大文字**にする(`Patch Mode`, `Step Rec`, `Punch-In Rec`)。
  ただし `FX` `RGB` `AMT` `BPM` のような略語は全て大文字のまま
- **操作説明は常時表示しない。** **Mute** でヘルプ画面を開く(ラッチ式、v1.0 で Back から移動)。
  通常画面の最下段には導線として `M: Manual` だけを置く (v1.8.6。それまで `Back: help` のまま残っていた)。
  Patch Mode 画面も、Looper を使っていない (Mix ゲージを出していない) ときは左下に `M: Manual` (v1.9.43、ユーザー指定)。
  位置は (2, 57) (v1.9.44。行一覧の 4 行目が y=55 で終わるので 1 ドット空ける。Looper のゲージと同じ高さ)。
- **「N:名前」の行はコロンの位置を揃える (ユーザー指定、今後の同じような表示にも適用)**: 1 ドット字下げ (x=3) で、
  "1" だけ字幅が 3 ドットと細いので "1:" の行だけ x=5 (`numberedRowX()`)。Edit Mode / Patch Mode の行一覧、
  Morph / Common Edit のパラメータ一覧、Knob Assign (v1.9.44) で使う。コロンは全行 x=9
  ヘルプは**1行1操作**で、**開いた画面に応じて内容が差し替わる** (v0.99)。
  スクロールの下限は**最終行が画面下端に来る位置**まで。
  画像の高さ (`HELP_IMG`) から `ui.js` が算出して DSP に渡すので、内容を増減しても自動で追従する
- RGB値や `(thru)` は**パッドを見れば分かる**ので画面には出さない
- BPMは常に**小数第一位**まで表示する

画面は128x64px、1文字6px。UIスモークテストが**全画面の固定文字列の幅と縦位置を検査**し、
はみ出しがあればテストが落ちる(実機だと文字が切れるだけで気づきにくいため)。

## 起動直後の画面

**Patch Mode で始まる** (v1.2.1)。演奏の入口はパッチ選択なので、
Edit Mode から Session を押す手間を省いた。Session でいつでも Edit Mode へ戻れる。

## 画面モード

| モード | 条件 | 表示 |
|---|---|---|
| **デフォルト** | 通常時 | パッチ番号 / BPM / AMTゲージ / 各行のFX名とミュート状態 |
| **EDIT** | 開始/終了パッド押下中 | 最上段にAMTゲージ / 1行1パラメータで名前と値 |
| **PATCH SELECT** | Session&Note押下中 | `P**` + ゲージ / Behaviour / 各行のFX名 + Mute。画面タイトルは `Patch Mode` (v1.8.8 で統一) |
| **PATCH MODE** | Session&Note短押しでラッチ | 同上。Session&Note LED が点灯 (Toggle) / 点滅 (Punch-In) |
| **ヘルプ** | Mute でラッチ | 操作説明 (画面ごとに内容が変わる)。表示中は Mute が点滅 |
| **FX SELECT** | トラックボタン1秒長押し | FX一覧(カテゴリ別、各カテゴリ内はA-Z順、ジョグで選択) |
| **Common Param Edit** | Shift + Track | Amt Curve + FX Focus + その FX の Common パラメータ |
| **System Settings** | Shift + Mute | Seq Mode / Line In / MIDI Clock Out / MIDI Clock Delay / Punch-In Quantize / Automation Slew (v1.9.43 の並び) |
| **Looper Settings** | Shift + Loop | Loop Len / Mode / Fade |

**別の画面へ遷移する操作は、今の画面を即座にキャンセルして優先される。**
例えば FX SELECT 中に Shift を押すと、FX選択はキャンセルされて PATCH 画面に切り替わる。
FX SELECT に入るとパッドの表示も通常表示に戻る。

---

## FX一覧

全 32 種。FX SELECT 画面はこのカテゴリ順 (`subfx_registry.c` の `g_registry[]` の順) に並び、
各カテゴリ内は名称の A-Z 順。**太字** = Common パラメータ (モーフィングしない単一値)。
全 FX の Common 画面の先頭に **Amt Curve** が、Insert / Send 系ではその次に **FX Focus** が付く (下記)。

### Insert FX (直前の行にインサート)

| FX | パラメータ (エンコーダ1 → 順に) |
|---|---|
| 3Band EQ (v1.9.32、id `eq3`) | Low / Mid / Hi (Morph、-26〜+6dB) / **FreqLow** / **FreqMid** / **FreqHi** (Common。並びは v1.11.0 で逆にした)。Q は 0.71 固定 (v1.9.33)。InGain / OutGain / Mix / FX Focus なし |
| BeatRepeat | Rate / Interval / Trigger / Mix / OutGain / **Triplet** (Rate のみ切替。Interval は混在テーブルのまま) |
| BitCrush | Bits(16→1bit) / Rate(1→64x) / Mix / OutGain |
| Chorus | Rate / Depth / Mix / OutGain |
| Delay(Insert) | Time(sync可) / **Type** (v1.9.45) / **Sync** / Fdbk / Tone / Mix / OutGain / **Triplet** |
| Filter | Cutoff / Resonance / Type(LP↔BP↔HP連続) / Drive / InGain / OutGain / **Env Amt** / **Env Attack** / **Env Release** / **Env Smooth** (v1.9.35) |
| Flanger | Rate / Depth / Feedback / Mix / OutGain |
| Gate (旧 EffectiveGate。id は `effgate`) | Amount / Attack / Hold / Release / OutGain |
| Lo-Fi Codec | Bitrate / Warble / HF Cut / Blur / Mix / OutGain |
| Particulizer | Rate(sync可) / Size / **Pitch** / Spray / Reverse / Mix / OutGain / **Stereo Width** / **Sync** / **Triplet** (v1.9.20 で Sync を Width の後ろへ) |
| Phaser | Rate / Depth / Feedback / Mix / OutGain |
| PitchShifter | Pitch / LFO Rate / LFO Amount / LFO Trig / Mix / OutGain / **Bend(Rise)** / **Bend(Fall)** |
| ReSynth (v1.11.0) | OSC Shape / Portamento / Attack / Release / Mix / OSC Volume (OutGain なし) / **Scan (HPF)** / **Scan (LPF)** / **OSC Type** / **Octave** / **Voice**。FX Focus なし |
| Reverb(Insert) | Time / Damp / PreDelay / Tone / Mix / OutGain |
| Reverse | Rate / Trigger / Mix / OutGain / **Triplet** |
| RhythmicGate | Rate(1/32以上) / Trigger / Amount / Duty / Smooth / OutGain / **Triplet** |
| Roll | Rate / Trigger / Mix / OutGain / **Triplet** |
| Saturator | Drive / Tone / Mix / InGain / OutGain / **Chara**(Tube↔Tape、v1.9.32 で Common へ) |
| Shimmer(Insert) | Time / **Pitch** / Shimmer / Damp / Tone / Mix / OutGain |
| TapeEcho(Insert) | **Mode** / RptRate(sync可) / **Sync** / Intensity / Bal / Mix / OutGain / **Triplet** |
| TapeStop | StopSpeed(sync可) / **Sync** / Trigger / **Curve** (v1.9.34 で Common) / OutGain / **Release Echo** (v1.9.32) |
| Warp | LoopLen (sync可、v1.9.45) / Stretch / Trigger / **Reset** (v1.9.34 で Common) / Fade / OutGain / **Sync** / **Triplet** (v1.9.45) |

### Send FX (原音と並列に混ぜる)

| FX | パラメータ |
|---|---|
| Delay(Send) | Send / Time(sync可) / **Type** (v1.9.45) / **Sync** / Fdbk / Tone / Return / **Triplet** |
| Reverb(Send) | Send / Time / Damp / PreDelay / Tone / Return |
| Shimmer(Send) | Send / Time / **Pitch** / Shimmer / Damp / Tone / Return |
| TapeEcho(Send) | Send / **Mode** / RptRate(sync可) / **Sync** / Intensity / Bal / Return / **Triplet** |

**Send / Return の単位は全 Send FX で %** (v1.9.34、ユーザー指示)。どれもホストが 0〜1 倍で掛ける (`fxmorph.c` の送り・戻し。
Return は FX が `out_gain` を持たないので線形)。Shimmer(Send) / TapeEcho(Send) は以前 dB で表示していて、
**Return は OutGain 用の 0〜2 倍の式で dB にしていたため、実際より +6dB 大きく出ていた** (既定 50% が「0.0dB」、最大 100% が「+6.0dB」と表示。
実際は -6dB / 0dB)。表示だけの修正で音は変わらない。実測 (テスト): Send 50% / Return 50% はどちらも 100% に対して -6.02dB
(TapeEcho の Send は内部の飽和で -5.72dB)。Shimmer(Send) / TapeEcho(Send) の Return の既定は 50% のまま (Delay / Reverb は 100%)

### Sound Generator (OSC: 原音を通したまま音を足す)

| FX | パラメータ |
|---|---|
| DubSiren | Pitch / **OSC Shape** / Decay / **LFO Shape** / LFO Depth / LFO Rate / Volume / **Low Cut** (v1.9.41) |
| Sampler | **Sample** / **Mode** / Pitch / Decay / Rate / Steps / Events / Rotate / Volume / **Seq Trig Dly** / **Triplet** (Mode で表示されるパラメータが変わる。Triplet は Roll のときだけ) |
| NoiseGenerator | Filter / Delay Time / Delay Fdbk / Volume / **Shape** / **Delay Send** / **Triplet** (Shape と Delay Send は v1.9.33 で Common) |

### MIDI Tool (音を出さず外部 MIDI へ送る)

| FX | パラメータ |
|---|---|
| Control Change | **MIDI Ch** / **CC1 No** / **CC2 No** / **CC3 No** / **CC4 No** / CC1 Value / CC2 Value / CC3 Value / CC4 Value |
| MIDI Note | **MIDI Ch** / **Key** / **Scale** / **Mode** / Note No / Velocity / Gate Time / Rate / Steps / Events / Rotate / **Seq Trig Dly** / **Triplet** (Gate Time にも効くので常時表示) |
| Program Change | **MIDI Ch** / **Bank No** / **Pgm No** / Trigger / **Seq Trig Dly** |

**FX 名は単語間のスペースを詰める** (`TapeEcho(Send)` / `DubSiren`)。
行サマリでは Mute 表記が右端に固定されるので、名前が短いほど間延びしない。
`Lo-Fi Codec` と MIDI Tool の 3 つ (`MIDI Note` / `Control Change` / `Program Change`) は
読みにくくなるのでそのまま。

`SFX_MAX_PARAMS = 14` (Control Change が 11 個あるため v1.6 で 10 から 12 へ、MIDI Note が 13 個になった v1.9.20 で 14 へ拡張)、`FXM_N_SLOTS = 14`。
**v1.9.9 まで `FXM_N_SLOTS` は 10 のままで、MIDI Note (12 個) の Rotate / Seq Trig Dly が行の枠外へ書かれていた**
(モーフィングでは 0 扱い、保存もされない。さらに MIDI Note をアサインすると下の行の FX が消えていた)。fxmorph.c に「`FXM_N_SLOTS >= SFX_MAX_PARAMS`」の静的アサートを置いた。

### Amt Curve (Common 画面の K1、v1.9.9)

全 FX が持つ、**FX Amount に対するパラメータの変化カーブ**。行の設定 (`fxm_row_t.amt_curve`、-1〜+1) で、
FX Focus と同じくホストが持つ (FX のパラメータではない)。
(v1.9.32 の 3Band EQ だけは暫定で最後 = K7 だった。v1.9.33 で Q を外して先頭に戻した。`curve_last` の仕組みは残してあるが使っていない)。
Common 画面の並びは表示・ノブ・Delete・一覧すべて `common_target()` を通る (v1.9.32 で status の一覧もこれを使うようにした)。

- 表示は `Exp 100` … `Lin` … `Log 100` (1 ノッチ = 1)。右 = Log (回し始めで大きく変化)、左 = Exp (回し終わりで大きく変化)
- 範囲内の位置 t (0〜1) を `y = (e^{kt} − 1) / (e^k − 1)`、k = −5 × curve で曲げてから Start → End を補間する
  (`fxm_curve()`、mapping.c)。1/100 に丸めてから使うので、`Lin` のときは厳密にリニア
- Log 100: 範囲の 25% で変化量の 72% (50% で 92%) / Exp 100: 25% で 1.7% (50% で 7.6%)。両端 (Start / End の値) は変わらない
- ON/OFF 型 (`fxm_map_switch`、Trigger など) には効かない (終端で切り替わるのは同じ)
- 保存は行の `curve <値>`。**Lin なら書かない**ので、Lin のままのパッチは旧版でも読める。Delete + K1 で Lin へ

### ノブに触れて + / − (v1.9.9)

Morph Param Edit / Common Param Edit / System Settings で、**K1〜K7 に触れたまま Up (+) / Down (−)** を押すと、
その値を最小単位で 1 つ動かす。押し続けると 400ms 後から 60ms ごとにリピート。FX Amount (K8) には効かない。

- 「最小単位」= **表示値が 1 つ変わるところまで**。ノブ 1 ノッチ (加速なし) を、表示が変わるか端に着くまで繰り返す。
  MIDI Ch (1 ノッチ = 1/200) のように 1 ノッチでは表示が変わらないパラメータでも、1 回押せば 1 つ進む
- ノブの処理は `handle_knob_delta()` に切り出してあり、ボタンもノブと同じ経路を通る (刻み・加速の例外も同じ)
- ノブに触れていないときの Up / Down は、Edit Mode (Morph Edit を含む) / Patch Mode では [OSC 音量オフセット](#osc-音量オフセット-v1938)、
  ヘルプではスクロール。System Settings / Common / Looper Settings では従来どおり「画面を閉じるだけ」(音量は変えない)。
  「どのボタンでも閉じる」は、ノブに触れている間の Up / Down だけ除外する
- v1.9.37 までの「Down + ジョグ = BPM 0.1 刻み」は v1.9.38 で「ジョグを押し込みながら回す」に移した
- ノブから指を離す・画面が変わると、押しっぱなしのリピートも止まる

### パラメータロック (v1.9.46、v1.9.49 でゲート単位に)

**Rec ON (Punch-In Rec ではない) で STEP を押さえながら FX Amount のノブ (K5〜K8 のうち今のパッチが使っているもの) を回すと、
そのステップのゲートに値を記録する** (ユーザー仕様)。走行中でも停止中でもよい。

- **鳴っている値は変えない** (Elektron 方式)。値はそのゲートのロックから (無ければ今のノブの値から) 動き始める。
  押さえている間はゲージと LED にロック値を出す (`amt_display()`)
- **ロックはゲートの頭のステップにだけ記録する** (v1.9.49、ユーザー指定)。`seq_step_t.lock[4]` (K5〜K8、-1 = なし)。
  オートメーション (`amount` / `xamt`) とは別のデータ。ファイルは `step 3 patch 1 len 4 lock -1 -1 -1 388` (ゲートの頭の行だけ。旧版は読み飛ばす)。
  ゲートの途中の STEP を押さえたときも、そのゲートの頭へ書く。**ゲートの無い STEP には記録しない** (ノブも動かない)
- **ゲートの間 (頭から最後まで) はロック値を保ち、ゲートが終わるとロック前の値に戻る** (v1.9.49、ユーザー指定)。
  `gate_lock_update()` が毎ブロック、シーケンスが鳴らしているゲートの頭のロックを `lk_act[]` に置き、`row_amt()` / `amt_display()` がそれで上書きする。
  `kamt[]` (ノブ・オートメーションの値) は触らないので、ゲートの途中にオートメーションがあっても鳴るのはロック値、
  終わった後は `kamt` (その間にオートメーションが動かしていればその値) に戻る。手動のパッドで上書きしている間と停止中は掛けない。
  ロックの切り替わりは即時 (Automation Slew はオートメーションだけ)
- **ゲートを伸ばせばロックも伸びる** (頭にあるので自然にそうなる)。**ゲートを消すとロックも消える** (`seq_clear_gate`。
  短押しの削除・Delete + STEP・別のゲートに飲み込まれたとき)。Copy + STEP → STEP ではゲートと一緒にロックもコピーする
- 押さえている STEP が複数なら、それぞれのゲートの頭に同じ値を書く (ただしゲートのある STEP を押さえたまま別の STEP を押すとゲートの伸長になる)
- Delete + ノブのタッチは、そのノブのオートメーションとロックを両方消す。ノブ LED の点滅 (記録あり) はロックも含む
- v1.9.48 は「押さえた STEP からゲートの最後までオートメーションとして同じ値を書く」だった (途中の記録で値が変わる不具合への対処)。
  v1.9.49 でゲートの頭のロックに置き換えた。v1.9.46〜48 で書いた値はオートメーションとして残る
- 実測 (テスト): ゲート 3〜6 (途中のオートメーション 100 / 700 / 300 / 900)、7 に 500、9 に 250 → STEP3 + K8 でゲートの頭に 68、
  途中の STEP5 + K8 で頭が 388 (ステップ 5 にはロックなし)、オートメーションは変わらず。STEP13 (単発) にロック 0 → STEP15 まで伸ばす。
  再生の K8 はステップ 3〜16 で 0.388 0.388 0.388 0.388 / 0.500 0.500 / 0.250 0.250 0.250 0.250 / 0.000 0.000 0.000 / 0.250
  (ゲートの間はロック、終わるとオートメーションの値に戻る、伸ばした 13〜15 もロック)。STEP13 を短押しで削除 → 13〜15 もロックも消え、9 の 250 は残る。
  作り直して別の編集で保存し直してもロック 388 が残る
- **消し方**: STEP を押して何もせず**すぐ (200ms 未満で)** 離す (ゲートを消す操作) で、ゲートとそのロック、そのステップのオートメーションも消す。
  Delete + ノブのタッチはパターン全体のそのノブの記録 (オートメーションとロック) を消す
- **停止中の試聴** (v1.9.47、ユーザー指定): 停止中に Rec ON で STEP を押さえている間、そのステップにゲートがあれば、
  そのパッチを**そのゲートのロック値で**鳴らす (ロックの無いノブはそのステップのオートメーション、それも無ければ今の値)。離すと元のパッチと ON/OFF に戻す。
  押さえたままノブを回すと、ロックを書きながらその音を聴ける。**走行中は音を変えない** (シーケンスが鳴らしている)。
  `step_preview_update()` (毎ブロック、オーディオスレッド) が `pv_step` / `pv_lanes` を持ち、`row_amt()` が試聴中はロック値を返す。
  複数押さえたときは番号の小さい STEP (ゲージの表示と同じ)。Shift / Copy / Undo / Delete を押している間は試聴しない。
  試聴中にパッドなどで元の状態が変わったら、戻す先もそれに合わせる。押さえたまま Play で走り出したら、以後はシーケンスに任せる
  - **200ms 以上押さえてから離したときはゲートを消さない** (v1.9.48、ユーザー指定。聴くだけで離しても消えない)。200ms 未満は従来どおり削除。
    停止中・走行中とも同じ。`step_press_at[]` に押した時刻 (`now_samples`) を覚え、離したときに比べる。
    実測 (テスト): 100ms で離す → 削除、300ms / 1 秒 → 残る、195ms → 削除
  - 実測 (テスト、2kHz の正弦 RMS): 元 = パッチ 2 (フィルター閉) ON で 1 → STEP3 (パッチ 1、ロック K8 = 1.000) を押さえる間 10710、
    離すとパッチ 2 / ON / 1 に戻る。ロック 0 で押さえると 1。走行中、ステップ 9 で STEP3 を押さえても patch_active 0 のまま
- 実測 (テスト、停止中 + Rec ON): K8 = 0.504 のまま STEP3 (ゲートあり) を押さえて K8 を 10 ノッチ → 押さえている間のゲージ 0.652、離した後も 0.504、
  ゲート 3 のロック 652。STEP12 (空) → STEP5 → STEP7 を押さえて K5 / K8 → ゲート 5 と 7 に K5 116 / K8 467。再生でステップ 5 に来ると K8 = 0.467

### ノブアサイン (v1.9.42)

**Knob Assign 画面で、パッチごとに各 Slot (行) の FX Amount をどのノブ (K5〜K8) で動かすかを決める** (ユーザー仕様)。
既定と既存のパッチは全 Slot = K8 (従来と同じ 1 本のノブ)。

- **開き方**: Patch Mode (または Session を押している間) に **Shift + パッド** → そのパッチの Knob Assign 画面。
  FX の ON/OFF とパッチは変わらない。Edit Mode ではパッドがモーフの位置なので開かない
- **画面**: 最上段 = そのパッチの番号とゲージ、見出し `Knob Assign`、行 `1:Filter` … `4:-`、値 `K5`〜`K8` (右寄せ)、
  下に `any button: close`。**K1〜K4 で Slot1〜4** (右へ回すと番号が上がる、K5〜K8 で止まる)。
  ノブに触れて + / − で 1 つずつ、Delete + タッチで K8 へ。K5〜K8 はこの画面でも FX Amount。
  Shift + 別のパッドで対象のパッチを切り替え。**Shift なしのパッドは、どれを押しても画面を閉じて通常の動作**
  (FX の ON/OFF・パッチの選択。v1.9.43、ユーザー指定。v1.9.42 は画面を開いたままだった)。
  それ以外のボタン (+ / − を含む) は閉じるだけ
- **値はノブごとに 1 つ、全パッチ共通** (ユーザー決定)。パッチを切り替えたりアサインを変えたりしても、各ノブの値はそのまま。
  各 Slot はアサインされたノブの値を使う。起動時は全ノブ 0%
- **画面の項目が優先**: Morph Edit / Common Edit ではパラメータのあるノブはパラメータの編集、
  System Settings の K1〜K6 (v1.9.43)、Looper Settings の K1〜K3、ヘルプの K1〜K7 (スクロール)、Knob Assign の K1〜K4 も同様。
  ぶつからない FX Amount のノブだけ動く (`knob_is_amount()`)。Shift + FX Amount のノブは何もしない (Shift + K8 と同じ)
- **ゲージ**: 使っているノブの数 (1〜4) で分割し、左から K5 → K8 の順 (`drawAmtGauges()`)。

  | 本数 | 寸法 | 目盛り |
  |---|---|---|
  | 1 | 従来どおり x=24、幅 100 (Morph / Common 画面は 102) | 8 分割 |
  | 2 | 幅 50 × 2、間 1 ドット (x=23〜123) | 4 分割 |
  | 3 | 幅 35 × 3、間 1 ドット (x=20〜126) | 中央に 1 本 (内側 33 の真ん中 = 左右 16 ドットずつ) |
  | 4 | 幅 26 × 4、間 1 ドット (x=20〜126) | 中央に 1 本 |

  "P32" の文字は x=18 まで (x=19 が空き)
- **ノブの LED** (CC 71〜78 は RGB。送る値は Move の 128 色パレットの番号):
  FX Amount として動くノブ (`status.amask`) だけ点灯し、**0% 青 → 50% 紫 → 100% 赤** の 7 段
  (パレット 125 / 21 / 22 / 23 / 26 / 25 / 127、値 × 6 を四捨五入)。このパターンにオートメーションの記録があるノブは
  **Loop の録音中と同じ 80ms で点滅**。Morph / Common Edit のパラメータのノブは Schwung 本体と同じ白の 5 段
  (124 / 123 / 118 / 122 / 120)。**v1.9.41 までは白の明るさ (8〜124) のつもりで送っていたため、値によって
  パレットの別の色になり、色がランダムに見えていた** (ユーザー報告)
- **オートメーション**: ノブごとに記録する (Sampling + ノブ。複数のノブを同時に記録できる)。再生もノブごと。
  Delete + ノブのタッチでそのノブの記録だけ消す。シーケンスのファイルは `step N patch P len L amount A8 knobs A5 A6 A7`
  (K5〜K7 に記録がある行だけ `knobs` を足す。旧版はここまでしか読まないので K8 だけ使われる)。旧ファイルの `amount` は K8
- **外部 MIDI CC**: K5〜K8 = CC1〜CC4 (`ext_cc` を先頭に 4 つ)。`set_param("amount")` は全ノブ、`get_param("amount")` は K8
- **保存**: パッチの行に `knob N` (5〜8)。K8 (既定) は書かないので、K8 だけのパッチは旧版でも読める。
  値は `fxm_row_t.amt_knob` (end_pos の後ろの詰め物の 1 バイトに置いたので構造体の大きさは変わらない。0 などは K8 扱い)。
  行コピー (Copy + Track) では貼り付け先のアサインを保つ (Slot の設定なので)
- 実測 (テスト): Slot1 の Filter (Cutoff 0 → 1) を K5 に割り当て、5kHz のサイン: K5 0% / K8 100% → −165.1dB、
  K5 100% / K8 0% → −0.0dB (K8 には従わない)。外部 CC1〜4 = 127 / 64 / 32 / 0 → K5〜K8 = 1.000 / 0.504 / 0.252 / 0.000。
  K5 と K8 を同時に記録 → 記録ビット 9 (K5 + K8)、Delete + K5 → 8 (K8 だけ残る)

### OSC 音量オフセット (v1.9.38)

**ノブに触れずに Up (+) / Down (−)** を押すと、モジュール全体の **Sound Generator (OSC カテゴリ = DubSiren / Sampler / NoiseGenerator) の音量**を
1dB ずつ上げ下げする (ユーザー指定)。

- 範囲 **−16dB〜+9dB** (v1.13.1 で上限を +6 → +9。ユーザー指定)、初期値 0dB。**モジュールを起動するたびに 0dB へ戻る** (パッチにも設定にも保存しない)
- **全パッチ・全行の OSC** にかかる (パッチを切り替えても同じオフセット)
- 有効な画面: **Edit Mode (Morph Edit を含む) と Patch Mode** だけ。System Settings / Common / Looper Settings / FX Select
  では Up / Down は従来どおり画面を閉じるだけで音量は変えない。ヘルプを開いている間はスクロール。Shift を押している間は何もしない
- ノブ (K1〜K7) に触れている間の Up / Down は従来どおりパラメータの最小単位送り (優先)
- 押し続けると 400ms 後から 60ms ごとにリピート (ノブの + / − と同じ)
- 変えると画面中央に `OSC / Sample` / `Volume Adjust: +3dB` の 2 行を **1 秒**出す (黒 → 白 → 黒の 3 重枠)。
  表記は `0dB` / `+3dB` / `-5dB`
- 枠の幅と 2 行目の位置は、とりうる値 (−16〜+9dB) のうち最も幅の広い文字列に合わせて固定し、値はラベルの直後に左詰めで描く
  (v1.9.39。v1.9.38 は値の文字数で枠が 107〜117px に変わり、`Volume Adjust:` の左端が x=8〜13 で動いていた)。
  いまは全 26 値で白枠 (5, 20) 117×23、`Volume Adjust:` x=8、`OSC / Sample` x=29 (テストで確認)
- かけ方: OSC の行は「入力 + 発音」を出すので、**発音した分 (出力 − 入力) だけ**に `10^(dB/20)` を掛ける。
  外部入力や前段の行の音は OSC 行をそのまま通り、音量は変わらない。ゲインは 5ms で追従 (ジッパーノイズ防止)
- 実測 (テスト、DubSiren → Filter 全開、0dB 基準 −21.8dBFS rms): −6 / −16 / +6dB → **−5.97 / −15.97 / +5.92dB**。
  外部入力 1kHz を OSC 行へ通したとき −16 / +6dB で **+0.00 / +0.00dB** (変化なし)
- ステータス JSON の `osc_vol` (dB) と `osc_vol_seq` (変更のたびに +1)。UI は `osc_vol_seq` の変化で表示を出す

### FX Focus (Common 画面の 2 番目)

Insert / Send 系の全 FX が持つ、**FX を適用する帯域を切り分ける**設定 (`dsp/focus.c`)。
OSC と MIDI Tool は持たない。値は行ごとの Common パラメータ `fx_focus` としてパッチに保存される。

- Common 画面の **K2** (v1.9.9 で先頭に Amt Curve が入り K1 → K2)。中央 = Flat。右へ回すと **HPF (最大 8kHz)**、左へ回すと **LPF (最低 250Hz)**。
  表示は `flat` / `LP1.2k` / `HP800` のように出る。Delete + K2 で Flat へ戻す
- **通過帯域だけが FX へ入り、阻止帯域は原音のまま出力へ合流する**。
  例: HPF 側にすると低域はそのまま残り、上だけに FX がかかる
- 足し戻して元の音に戻るよう **Linkwitz-Riley 4次** (Butterworth 2次を2段) を使う。
  単純な 1 次で分けて足すとカットオフ付近で位相がずれて音が凹む。
  LR4 は LPF + HPF = 入力 (全域で振幅平坦、位相は回る)
- Flat ⇄ フィルタの乗り換えは **20ms** でクロスフェードする。切替の瞬間に「入力そのもの」から
  「状態が空のフィルタ出力」へ 1 サンプルで飛ぶと、低域の「モコッ」として聞こえるため

### パラメータの規約

- **出力ゲイン(Return / OutGain)は必ず最後**
- **InGain を持つのは Filter と Saturator だけ**。この2つは入力レベルで歪み方が変わるため
  意味があるが、他のFXは内部に Mix / wet を持つので InGain は OutGain と冗長になる。
  持つ場合も使用頻度が低いので **OutGain の1つ前**に置く
- send タイプの Send は従来どおりエンコーダ1
- **OutGain は norm 0.5 が 0dB、最大で +6dB** (表示はdB)
- Delay/Reverb/Shimmer の (Insert) 版は入力を常に100%通すため InGain を持たない
- **FX名は略さずフル表記**。新FXを追加するときも指定された名称をそのまま使う
- **Mix の等パワー化 (v1.9.9)**: Reverse / Roll / BeatRepeat / PitchShifter / Shimmer(Insert) / Reverb(Insert) の Mix は
  `sfx_eqpow()` (subfx.h、cos/sin) で原音と混ぜる。これらは wet が原音と無相関に近く、直線クロスフェードだと
  Mix 50% で約 3dB 凹んでいた。実測 (白色雑音、両端のパワー平均比): −3.0dB (BeatRepeat −1.2dB) → 0.0dB。
  両端 (0% / 100%) は厳密に dry / wet のまま。
  **BitCrush / Lo-Fi Codec / Chorus / Flanger / Phaser / Saturator は直線のまま**
  (wet が原音と相関が高く、等パワーにすると中間で膨らむ。凹みも −0.3〜−2.7dB と小さい)

### Trigger を持つFX

**TapeStop / Roll / BeatRepeat / Reverse / RhythmicGate / Warp** (および PitchShifter の LFO Trig、Program Change の Trigger) は `Trigger` が **1.0 に達したときだけ**作動する。
FX Amount の中間位置で意図せず発動しないよう、閾値は0.5ではなく1.0。

範囲を「50%〜100%」にして開始位置を OFF、終了位置を ON にすると、
ノブを右に振り切る操作でトリガーがかかる。

### Delay の Type: Normal / PingPong (v1.9.45)

Delay (Insert / Send) の Common に **Type** (Normal / PingPong、既定 Normal、ユーザー指定)。Common の 3 番目 (FX Focus の下) に出すため、
パラメータ表で Sync の前に置いた (パッチはキーで保存しているので表の順を変えても読める。旧パッチは Normal)。
**PingPong**: 入力の左右を 1 つにまとめ、**1 回目の繰り返しは左**、以降は左右交互 (左のフィードバックを右へ、右を左へ渡す)。
間隔・フィードバック・Tone は Normal と同じで、原音は変えない。
実測 (テスト、左だけのクリック、100ms、Fdbk 50%): Normal = 左 0.0 / −7.1dB (右は無音)、
PingPong = 1 回目 左 −6.0dB → 2 回目 右 −13.2 → 3 回目 左 −20.2 → 4 回目 右 −27.3dB (反対側は無音。左だけの入力なので 1 回目は −6dB)。Send 版も同じ

### Sync 中の Time は連続にモーフィングする (v1.9.10: Delay ×2 / TapeEcho ×2 / Warp の LoopLen (v1.9.45))

Sync ON のとき、Delay の Time と TapeEcho の RptRate は**開始・終了の値を音符の格子点に揃え、その間を連続に変える**。

- v1.9.9 までは補間した値を 18 段の音符に丸めていたため、1/8 → 1/4 なら 1/8 → 1/4T → 1/8D → 1/4 と段階的に切り替わっていた
  (1 段ごとに 30ms のグライドで「カクッ」と聞こえた)
- ホスト: `syncable == 2` のパラメータは、行の Common の Sync が ON なら `fxm_map_value_grid()` で開始・終了を格子 (`i/11`、Triplet ON なら `i/7`。v1.9.20) に揃えてから補間
  (保存値が格子からずれていても、両端は表示どおりの音符ちょうどになる)
- FX: `sfx_div_q_smooth()` (v1.9.19 までは `sfx_division_quarters_smooth()`) で、隣り合う 2 つの音符の長さを対数補間 (格子点では一覧と厳密に一致)
- 途中の Time は音符からずれる。Time が連続に変わるあいだはディレイ音のピッチが上下する (テープディレイでつまみを回したときと同じ。ユーザー確認済み)
- 実測 (120BPM、1/8 → 1/4、FX Amount 0〜100% を 1% 刻み): 切り替わり 3 回・最大 125ms の段差 → 100 回・最大 4.3ms。
  ホスト経由の実測でエコー位置 0% 250.0ms / 50% 354.0ms (旧版は 1/8D の 375ms) / 100% 500.0ms
  (v1.9.20 の一覧では 1/8 と 1/4 の間に 1/8D が 1 段あるので、50% はちょうど 1/8D = 375ms。1/8D〜1/4 の中間で 433.0ms を実測)
- TapeStop の StopSpeed / Particulizer の Rate / MIDI Note の Gate Time は対象外 (段階のまま)

### Sync は全 FX で Common (v1.8.12)

`Sync` (Delay ×2 / TapeEcho ×2 / TapeStop / Particulizer / Warp (v1.9.45)) は **Common パラメータ**で、
開始と終了で共通の単一値を持つ。Shift + Track の Common 画面で切り替える。

- v1.8.11 までは Delay / TapeEcho / TapeStop の Sync が Morph 側にあり、開始と終了で別々に
  設定できた (`fxm_map_switch()` で終端に達した時点で切り替え)。ON/OFF の途中値に意味がなく、
  「ノブの途中で拍長表示に切り替わる」挙動が分かりにくかったため Common へ移した
- **旧パッチの扱い**: `p sync <開始> <終了>` は**開始側の値を採用**して読み込み、次の保存で
  `c sync <値>` に書き換わる (`patches.c` の既存処理)。実測: `p sync 1 0` → start=end=1.0、
  保存後 `c sync 1.000000`。開始 OFF / 終了 ON で組んでいたパッチは OFF 固定になるので、
  Common 画面で設定し直すこと
- `fxm_map_switch()` と端点表示用の `mode_slots` (key が `sync` の値を端点ごとに流し込む) は
  残してあるが、Common は `start_val` をそのまま使う分岐が先に効くので、現在は実質同じ値になる
- Delay Time や Repeat Rate 自体は通常どおり滑らかに補間される

### Triplet は Common で拍長の一覧を切り替える (v1.9.20)

Rate / Time が拍指定の FX に **Triplet (Off / On)** を Common の末尾に足した。対象は
Delay ×2 / TapeEcho ×2 / BeatRepeat (Rate のみ) / Roll / Reverse / RhythmicGate / Particulizer / NoiseGenerator /
Sampler (Roll の Rate) / MIDI Note (Rate と Gate Time)。

- Off = 三連符を含まない 12 段 (1/128〜8bar、1/8D 込み)、On = 三連符だけの 8 段 (1/24〜12/3)。
  一覧は「拍長テーブル」の項を参照。**Rate / Time の値 (0〜1) はそのままで、指す一覧が変わる**
  (`sfx_div_idx(norm, triplet, min_idx)` で `norm × (段数−1)` を四捨五入)
- **Sync を持つ FX では Sync が OFF のとき Triplet を隠す** (`param_visible`)。隠しても他のノブがずれないよう、
  Sync を Common の末尾 (Triplet の直前) に置く。Particulizer だけは Sync が Stereo Width より前にあったので
  Width / Sync / Triplet の順へ入れ替えた (パッチは key で保存されるので旧パッチはそのまま読める)
- Sampler は Roll のとき (Rate と一緒に)、MIDI Note は Gate Time が全モードで効くので常に表示
- BeatRepeat の Interval / TapeStop の StopSpeed / PitchShifter の LFO Rate は対象外 (旧 18 段テーブルのまま)
- **既定値とプリセットの norm は、一覧が変わっても同じ音符を指すよう振り直した**
  (Roll / BeatRepeat 1/32 = 0.1818、Reverse / Particulizer 1/16 = 0.2727、RhythmicGate 1/8 = 0.2222、NoiseGenerator 1/8D = 0.4、
  MIDI Note Rate 1/16 = 0.2727)。**Delay ×2 / TapeEcho ×2 の Time / RptRate は Sync OFF の ms 既定 (63.7ms / 109ms) を優先して
  0.35 のまま**なので、Sync ON の既定は 1/16 → 1/8 になる。Sampler の Roll Rate の既定は 1/8 (旧テーブルでは 0.5 = 1/24)、
  MIDI Note の Gate Time の既定は 1/16 (旧 1/16T。三連符は別の一覧になったため)
- **既存パッチは変換しない** (ユーザー確認済み)。v1.9.19 以前に保存した Rate / Time の norm は 18 段の位置なので、
  読み込むと別の音符を指す (例: 旧 1/8 = 8/17 = 0.47 → 新一覧では 1/8D)。三連符を使っていたパッチは Triplet を On にして選び直す
- Sync 中の連続モーフィング (`syncable == 2`) の格子も一覧に合わせて `i/11` (Triplet ON は `i/7`)
- 実測 (120 BPM): Roll 1/12 = 1/3 拍、MIDI Note Gate Time 1/12 + Triplet On で Note Off が 168ms 後 (1/3 拍 = 166.7ms、ブロック粒度 2.9ms)、
  Delay(Insert) Sync + Triplet On の Morph 画面で Time が 1/24 から 1 ノッチで 1/12 へ

### カテゴリ (subfx_class_t.category)

| category | 判定 | 意味 |
|---|---|---|
| `SFX_CAT_DEFAULT` | `out_gain` の有無で insert / send を決める | 従来どおり |
| `SFX_CAT_OSC` | 常に insert 位置 | 原音を通したまま音を足す。`set_gate()` で有効/無効を受け取る |

### FX選択時の初期値

スロットに FX を割り当てた瞬間の開始/終了値は `subfx_class_t.load_preset` で決まる。
**v0.69 で、実機で作り込んだパッチ (patches/NN.txt) の値を当時の全 FX に反映した** (v0.68 では一部しか書き換わっていなかった)。以後に追加した FX も同じ方式で `load_preset` を持つ。
更新するときは同じ手順でよい: パッチファイルの `p <key> <start> <end>` を
そのFXの `load_preset` へ書き写す。



**FXを選んだ時点では音が変化しない**ことを原則にしている。
ただし FX によっては「ロードしたらこう効いてほしい」という定番があるので、
`subfx_class_t.load_preset` で**開始位置と終了位置に別々の値**を入れられる
(`def_norm` は両端に同じ値が入るため、それだけでは効果のあるマッピングが作れない)。

| FX | 開始位置 | 終了位置 |
|---|---|---|
| Filter | Cutoff 20Hz / Type HPF | Cutoff 250Hz / Type HPF |
| BitCrush | Bits 16bit / Rate 1.0x | Bits 12bit / Rate 16.0x |
| Chorus | Depth 100% / Mix 0% | Depth 100% / Mix 100% |
| Saturator | Drive 1.0x | Drive 12.0x |
| TapeStop | StopSpd 1/4 / Sync ON / Trigger RUN / Curve Exp | 同左 / Trigger STOP |
| Roll | Rate 1/16 / Trigger OFF | Rate 1/16 / Trigger ROLL |
| BeatRepeat | Rate 1/4 / Interval 1/2 / Trigger ON / Mix 0% | Rate 1/16 / Interval 1/8 / Trigger ON / Mix 100% |
| Reverse | Rate 1/16 / Trigger REV / Mix 0% | Rate 1/16 / Trigger REV / Mix 100% |
| Warp | LoopLen 40ms / Stretch x4 / Trigger OFF | 同左 / Trigger ON |

いずれも「ロードしてノブを回すだけで、そのFXらしい効果が得られる」値。
正規化値は実装の変換式から逆算しており、`format_value()` を通した実際の表示が
上表と一致することをテストで検証している。



| FX | 初期値 |
|---|---|
| Saturator | Drive = 1.0x (最小) |
| Filter | Cutoff = 18.0kHz (全開) |
| Chorus / Phaser | Rate = 1.00Hz / Depth = 100% / **Mix = 0%** |
| Delay (Insert) / Reverb (Insert) / Shimmer (Insert) | **Mix = 0%** |
| Trigger を持つFX | Trigger = OFF |
| **Mix を持つFX** | **開始 0%% → 終了 100%%**(ノブを回すほど効果に置き換わる) |

またFXをアサインすると**範囲が自動的に左端〜右端に設定される**。
すでに範囲が設定されている行では、その範囲を引き継いでFXだけが差し替わる。

### 各FXの補足

**Filter** — Type は LP↔BP↔HP の連続モーフ。開始位置をLP、終了位置をHPにすると
ノブ1本でローパスからハイパスへ滑らかに移行する。

**Filter のエンベロープフォロワー (Common、v1.9.35、ユーザー仕様)** — Filter に入ってくる音 (この行の入力。前の行に FX があればその出力) の
振幅で Cutoff を動かす (オートワウ)。
- **Env Amt** -100〜+100% (既定 ±0% = 動かさない、1% 刻み)。エンベロープ最大のとき、100% で Cutoff の全範囲 (20Hz〜18kHz、ノブ位置で 0〜1) を動かす。
  **±0 付近を細かく調整できるよう効きは 2 乗** (表示はノブの値。50% で全範囲の 25%、10% で 1%)。Cutoff ノブ位置 + 効き × エンベロープ を 0〜1 に丸める
  (Cutoff の既定 18kHz 全開ではプラス側は頭打ち)
- **Env Attack** 0〜100ms (既定 1ms、1ms 刻み) / **Env Release** 0〜3000ms (既定 250ms、10ms 刻み): ピーク検出 (L/R の大きいほう) の追従。0 = 即座
- **Env Smooth** 0〜100% (既定 10%、1% 刻み): エンベロープの後ろの 1 極ローパス。100% = 時定数 200ms (ユーザー決定 4-A)
- **振幅 → 0〜100% は「BPM 基準で過去 1 小節の下限〜上限」** (ユーザー案。Gate の 1 小節基準と同じ考え方。Gate は 1 小節の RMS 平均を基準にする)。
  エンベロープを dB にし、1024 サンプルごとの区間の最大値を 1 小節ぶん持って、その最小〜最大で割り当てる (区間の終わりにだけ計算)。
  書きかけの区間も上下限に含める (無音の後の鳴り始めが最大 23ms 遅れていた)。上下の差は最低 12dB、上限が -50dBFS 未満 (無音) なら 0%
  - 方式の比較 (試作、キック + ハット、Attack 1ms / Release 250ms / Smooth 20ms 相当、5〜95 パーセンタイルの幅):
    固定の -48〜0dBFS では -3 / -18 / -30dBFS で幅 26% (平均 76 / 45 / 20% と音量で位置が変わる)、1 小節の下限〜上限では 82% (平均 54% で一定)。
    ±3dB で揺れるパッドは 13% → 54%、4 小節ごとに -20dB 変わるループは 65% → 93%
  - 実装の実測 (テスト): キック + ハットで幅 87% (-3 / -18 / -30dBFS とも同じ、平均 52%)、±3dB のパッド 54%、無音 0%
- 実測 (テスト): 一定音でエンベロープが最大のとき、Cutoff 20Hz + Env Amt +50% = Cutoff 25% (1kHz が -38.86 / -38.85dB)、
  18kHz + -50% = 75% (-0.23 / -0.23dB)、+10% = Cutoff 1% (-67.29dB)。時定数 (63%): Attack 1 / 100ms → 1.0 / 100.0ms、
  Release 250 / 3000ms → 250 / 2994ms、Smooth 0 / 100% → 0.0 / 200ms。負荷 (x86、1 ブロック): 4.72µs → 6.17µs (Env Amt 0%) / 6.86µs (100%)
- 旧パッチには env_* の行が無い → patches.c の `LATE_KEYS` で既定値を入れる (特に Env Amt は 0 で読むと -100% になるため)

**Saturator** — 実測から求めた平坦化テーブルで出力レベルを一定にし、その上に
`-10dB × drive` の減衰を掛けている。**Drive 0 で 0dB、最大(40x)で -10dB の直線的な減衰**
になるので、Drive を動かしても音量が暴れない。

**TapeStop** — `Trigger` で減速開始、戻すとスピンアップ。速度低下に伴いピッチも下がる。
`StopSpd` は**無音になるまでの時間**(10ms〜20秒、sync可)で、`Curve` の設定に依らず
指定どおりになるよう正規化してある。`Curve` を Exp 側にすると減速の後半がゆるやかになる。

**TapeStop の Release Echo (Common、既定 Off、v1.9.32)** — ユーザー仕様:
- On のとき、**Tape Stop が効き始めた瞬間** (Trigger が STOP になった / STOP のままパンチインした) に発動し、
  **止まっていく音 (TapeStop の出力、ピッチが下がる音)** を **1/8D (BPM 基準、Triplet に関係なく固定)** で繰り返す
- フィードバック 0.35、wet は発動時 0.30 (10ms で立ち上がり) → 時定数 0.6 秒で減衰、0.001 未満で 0。
  v1.9.31 までホストが全 FX に掛けていた遷移ディレイと同じ値 (ユーザー指定「今と同じ」)
- **Trigger が STOP なら FX Amount に関係なく鳴り、RUN では鳴らさない** (RUN に戻したら 10ms で消す)。
  旧・遷移ディレイの「FX Amount 12.5% 超」の条件は無い
- パッドを離して解除すると、他の Insert と同じく一緒に止まる (release で wet を 0 に)
- ディレイへは**発動中だけ書き込む**ので、止める前の普通の音は繰り返さない。鳴っていないところからの発動では
  ディレイを空にしてから始める (前回の残りを繰り返さない)。バッファは 20 BPM の 1/8D (2.25 秒) ぶん
- 実測 (テスト、440Hz、StopSpeed 200ms): 1 回目の繰り返しは発動の 375ms 後 (120 BPM) / 500ms 後 (90 BPM)、
  止まっていく音に対して 1 回目 −17.2dB / 2 回目 −31.7dB、3.6 秒後には 0。Off / RUN のままでは出力が Off と完全に一致
- Common 画面の名前「Release Echo」は `4:` 込みで 14 文字。値が 7 文字以下の画面では名前の列を 14 文字まで広げる (下記「パラメータ名」)

**3Band EQ (Insert、v1.9.32)** — ハイシェルフ / ピーク / ローシェルフの直列 (RBJ Audio EQ Cookbook の双二次)。
- Morph: Low / Mid / Hi = 各バンドのゲイン -26〜+6dB (既定 0dB、0.1dB 刻み = 320 段)
- Common: FreqLow 50Hz〜5kHz (既定 303Hz) / FreqMid 30Hz〜20kHz (既定 909Hz) / FreqHi 200Hz〜18kHz (既定 2.5kHz)。対数軸
- 画面の並びは v1.11.0 で Hi / Mid / Low から Low / Mid / Hi へ逆にした (Morph も Common も)。パッチのファイルは key で読むので、既存のパッチの値はずれない
  - ユーザー原案は FreqHi 50〜5kHz (303Hz) / FreqLow 200〜1.8kHz (2.5kHz) だったが、既定値が範囲外なので
    **Hi と Low を入れ替え、1.8kHz は 18kHz と解釈** (ユーザー承認)
  - **Q は 3 バンドとも 0.71 固定** (`EQ_Q`)。v1.9.32 では QHi / QMid / QLow (0.1〜18.0) を一時的に Common に出して実機で調整し、
    ユーザーが「全て初期値の 0.71 で OK」と決めたので v1.9.33 で外した。v1.9.32 のパッチの `c q_* ...` 行は読み飛ばされる
    (知らない key は無視)。Amt Curve は他の FX と同じく Common の先頭
- ロード時は Low だけ 0dB → -26dB (ユーザー指定)。Hi / Mid は 0dB のまま
- InGain / OutGain / Mix / FX Focus は持たない (ユーザー指定のパラメータのみ)。Insert の判定は通常 out_gain の有無なので、
  `subfx_class_t` に `force_insert` / `no_focus` (と、今は使っていない `curve_last`) を足した
- 係数は 16 サンプルごとに作り直し、その間パラメータは目標へ 5ms で追従 (FX Amount でモーフしてもジッパーが出ない)。
  0dB のときは係数が恒等になるので、既定のままなら入力と完全に同じ
- 実測 (テスト): 全バンド 0dB で |出力−入力| の最大 0。Low -26dB → 30Hz -26.00 / 303Hz -13.00 / 10kHz +0.00dB。
  Hi +6dB → 50Hz -0.00 / 2.5kHz +3.00 / 15kHz +6.00dB。Mid -26dB (Q 0.71) → 909Hz -26.00 / 1.1kHz -22.05 / 100Hz -1.73 / 9kHz -1.15dB。
  ホスト経由でロード直後に FX Amount 100% → 50Hz -25.96dB / 5kHz ±0.00dB

**NoiseGenerator の Shape / Delay Send (Common、v1.9.33、ユーザー指示)** — Shape (White↔Pink↔Brown) は Morph から Common へ
(旧パッチで開始と終了が違うときは開始の値)。**Delay Send** (0〜100%、1% 刻み、既定 100%) はノイズをディレイへ送る量で、
100% がそれまでの送り量 (`dly = v × send + d × fb`。直接音は変わらない)。
**旧パッチには `dsend` の行が無いので、読み込みで既定値 100% を入れる** (patches.c の `LATE_KEYS`)。
パッチの読み込みは「行の無いパラメータは 0」のままなので、既定値が 0 ではないパラメータを後から足すときはここに書くこと
(書かないと旧パッチで 0% = ディレイが消える)。
実測 (テスト、Volume 最大でゲート 0.5 秒): 直接音は 100 / 50 / 0% とも -22.44dB、ゲートを切った後の余韻は -26.35 / -32.38dB / 無音 (50% で -6.03dB)

**Roll / BeatRepeat** — `Trigger` を受けた**その瞬間から** Rate長ぶんを録り込み、
埋まってから繰り返しに入る(録り込み中は素通し)。Rate は繰り返し中に変更しても即座に反映される。
BeatRepeat は `Interval` が1周するごとにスライスを掴み直し、Rateの再生位置も先頭に戻す:

```
in : あいうえかきくけたちつてさしすせなにぬねはひふへまみむめやゆよヨ
out: あいうあいうあいたちつたちつたちなにぬなにぬなにまみむまみむまみ
        (Rate=1/8D, Interval=1/2)
```

**Reverse** — Trigger時点から Rate ぶん遡った区間を逆再生する。Roll と違い同じ区間を
繰り返さず、**Rate が1周するたびに対象区間も更新される**。

**Pitch Shifter** — 出来るだけナチュラルにピッチを変える。内部は2段構成。

- `Pitch` … -1200〜+1200ct。中央0を細かく触れる3乗カーブ。
  **文献 (AckieSound「タイムストレッチ、ピッチシフトのアルゴリズム」) の
  クロスフェード方式**で実装している。
  - 50ms を目安にブロックを切り出し、2本を半周ずらして重ね、**線形**で
    クロスフェードする (同じ音を読む2本は相関が高く、等パワーだと中間で1.41倍に膨らむ)
  - 各ブロックは頭からの経過に応じて遅延が ratio 倍速でずれ、切れ目で基準へ戻る。
    これが「ブロック内だけ速度が違う = ピッチが変わる」の正体
  - **ブロック長は入力の基本周期の整数倍に合わせる** (文献の「区切り位置の探索」)。
    2本の遅延差が周期の整数倍になれば位相が揃い、重ね合わせで打ち消し合わない。
    これを入れる前は下げ方向で振幅が 92% も脈動し、ロール/スタッターのように聞こえた
  - 周期推定はゼロクロス間隔の平滑値。推定が安定するまで (3ブロック) は固定長を使い、
    長さの変更は A の切れ目でのみ行う。B は自分の切れ目で乗り換えるので遅延が飛ばない
  - **Pitch の変更は ratio を 20ms で追従させる。** 即座に変えると両ブロックの遅延位置が
    その場で飛び、ノブを回している間ずっとプツプツ鳴る
  - 実測: 音程誤差 ±1% 以内、振幅の脈動 0〜5%、クリック 0 (全域・ノブ操作中も)
- `Bend(Rise)` (**Common**, v1.9.2。v1.9.7 で Bend Time から改名) … **パッドを押してから Pitch が指定量に達するまでの時間**。
  0〜1000ms (リニア、1 ノッチ 5ms)。既定 0ms = 押した瞬間から指定量。
  **保存名 (`key`) は `bend_time` のまま**なので、既存パッチはそのまま読める。
  - ON の検出は `set_gate` (ホストが毎ブロック渡す `patch_active`)。ON の立ち上がりから
    **セント上で直線** (= 音程として等速) に上げる。OFF の間は裏で 0ct にして待機する。
    ただし **Rise = 0ms かつ Fall = 0ms のときは、OFF の間も指定の Pitch のままにしておく**。
    0ct にすると、パンチインの瞬間に ratio の 20ms 追従が「ヒュッ」と聞こえる
    (実測: 押してから 50ms の平均が 880Hz → 720Hz になった)。v1.9.6 までと同じ挙動
    パンチインし直すたび、Toggle で入れ直すたび、**シーケンスのゲート頭ごと** (`release` 経由) に頭からやり直す
  - 対象は `Pitch` だけ。`LFO` には掛からない。Bend 中に Pitch をモーフィングしても、その時点の Pitch × 進み具合になる
  - `set_gate` を一度も送らないホスト (単体テスト) では曲げない
  - **実装上の要点 2 つ**。どちらも「ratio が動き続ける」Bend で初めて表面化した:
    1. ブロック内の遅延のずれを `pa × grain × drift` (今の drift が頭から続いた仮定) から
       **毎サンプル drift を足す累積 (`off_a` / `off_b`)** に変えた。ratio 一定なら同じ値。動いている間は
       旧式だと drift の変化が pa 倍されてピッチが余計に動く
    2. **基準遅延はブロックごとに頭で決め、途中では変えない (`base_a` / `base_b`、v1.9.3)**。
       基準遅延は Pitch が深いほど大きい (0ct 付近 51ms、+1200ct で 151ms)。v1.9.1 以前は毎サンプル
       「今の drift」から計算していたので、Pitch が動いている間は基準も動き続け、そのぶんピッチがずれた
       (1 秒で +1200ct なら約 -10%。旧式のまま Bend を測ると、500ms の Bend で 260ms 時点が +427ct (理論 +624ct)、
       100ms の Bend では序盤に -688ct と逆へ振れた)。
       **v1.9.2 はこれを「最終的な Pitch で固定」して避けたが、Bend の頭からいきなり 151ms 遅れた音になり、
       パンチインの瞬間に拍がずれて聞こえた (実機で指摘)。** v1.9.3 は浅いところから深くしていく鳴り方
       (= FX Amount で Pitch を手でモーフィングしたときと同じ) に戻し、取り直しを切れ目 (窓の重み 0) に限ることで
       ピッチのずれも出ないようにした。Bend 中は 1 ブロック先の drift を先読みして深さを決める
    Bend 中は ratio の追従を 20ms → 2ms にしている (目標自体が滑らかなので。20ms だと到達がそのぶん遅れる)
- `Bend(Fall)` (**Common**, v1.9.7) … **パッドを離してから原音のピッチへ戻るまでの時間**。0〜1000ms。既定 0ms = 即座に戻る。
  - 戻りはホストの素通しフェード (3ms) より遅いので、**ホストに待ってもらう仕組みが要る**。
    vtable に `hold_release()` を足した (`subfx.h`): 解除された行の FX がこれを返している間、ホストは
    **パッチ全体を有効なときと同じに扱う** (`fxmorph.c`。`audio_active = patch_active || hold`。ブロックごとに 1 回、
    `apply_mapped_params` の直後に判定)。素通しへのクロスフェードを待つだけでなく、
    **余韻を持つ行 (has_tail / Send / OSC) の入力を 0 にしない**ことが要る (v1.9.8)。
    v1.9.7 は待たせるだけだったので、Bend(Fall) 中の行と繋がった位置にそういう行があると
    (例: PitchShifter の後ろに Delay(Insert)) チェーンごと無音になった。
    実機で「Fall の時間ぶん無音になり、戻り切ってから音が出る」と報告された不具合
    PitchShifter は「Fall の最中」と「その直後にグラニュラーが原音へ戻り切るまで (`shift_gain` の 8ms 追従)」
    の間 1 を返す。**必ず有限時間で 0 を返すこと** (返し続けると素通しへ戻れない)
  - `release()` での出力フェードアウト (3ms) も、Fall が設定されているときだけ飛ばす。掛けると戻りが聞こえない
  - **Fall の最中に押し直したら、今いる高さから上げ直す** (0 へ戻すとピッチが飛ぶ)。
    Rise = 0ms なら、その瞬間に指定のピッチへ飛ばす (`cur_ratio` も追従後の値へ)
  - ±1200ct から離れるので、Fall の間はサブバンド変換ではなく**グラニュラーで鳴る** (Rise と同じ)
  - **Fall = 0ms では v1.9.6 までと 1 サンプルも変わらない**。`hold_release` は常に 0 を返し、
    FX は指定のピッチを出し続け、原音へ戻すのはホストの素通しフェードの仕事
  - 実測 (220Hz に +1200ct、Rise 0ms、Fall 500ms、後段に Delay(Insert) を置いたパッチ、ホスト経由。入力 rms 5657):
    離してから 50ms で 397Hz / rms 5198、250ms で 298Hz (理論 311Hz = +600ct) / rms 5245、700ms で 220Hz / rms 5573。
    Fall 0ms では離した直後から 220Hz。v1.9.7 では 50ms 以降の rms が 0 だった (上記の不具合)
  - **パンチイン直後の遅れ**の実測 (+1200ct / Bend 1000ms、ON からの各時点にクリックを入れ、出力の重心の遅れを測定):

    | ON からの時間 | 10ms | 110ms | 310ms | 510ms | 810ms | 1010ms 以降 |
    |---|---|---|---|---|---|---|
    | 参考: v1.8.12 で Pitch を 1000ms かけて手動モーフィング | 31ms | 60ms | 73ms | 89ms | 118ms | 124ms |
    | v1.9.2 | **106ms** | **147ms** | 143ms | 138ms | 130ms | 123ms |
    | v1.9.3 | 47ms | 68ms | 83ms | 100ms | 129ms | 123ms |

  - 実測 (440Hz、±1200ct、ゼロクロスで測定。理論値は 50% = Bend の半分、95% = Bend × 0.95):

    | Bend | +1200ct: 50% / 95% 到達 | -1200ct: 50% / 95% 到達 |
    |---|---|---|
    | 0ms | 5ms / 5ms | 22ms / 22ms |
    | 100ms | 53ms / 97ms | 61ms / 96ms |
    | 250ms | 129ms / 239ms | 101ms / 238ms |
    | 500ms | 241ms / 474ms | 236ms / 448ms |
    | 1000ms | 505ms / 952ms | 477ms / 1070ms |

    下げ方向は周期が長く (220Hz)、ゼロクロス 8 周期平均の測定窓が 36ms あるので誤差が大きい。
    Bend 中の隣接サンプル差の最大は 0.125 (880Hz 正弦波の理論最大と同じ = クリックなし)。
    ホスト経由のパンチイン: 押して 20〜70ms は 480Hz、600〜800ms で 880〜885Hz。2 回目も同じ
- **Bend / 掃引中に 2 本のヘッドが打ち消し合わない** (v1.9.50、ユーザー報告「オクターブ上 + Bend(Rise) で、Rise 中だけ
  リズムがヨレる」)。グラニュラーの 2 本の読み出しヘッドは、読み出し位置の差が入力周期の整数倍のとき打ち消し合わない。
  v1.9.49 まではブロック長を周期の倍数に合わせることで揃えていたが、Bend / FX Amount の掃引でピッチが動いている間は
  切れ目ごとに drift も基準遅延も違うため差が周期の端数になり、半周期ずれた区間で打ち消し合っていた
  (実測、+1200ct Rise 1000ms、正弦波の 10ms RMS: 80Hz で最小 0.19・−3dB 以下が 95 区間中 27、220Hz で 0.33・19、880Hz で 0.21・22)。
  v1.9.50 からは、新しいブロックを始めるヘッドの基準遅延を「もう一方のヘッドの今の読み出し位置との差が周期の整数倍」に
  切り上げる (`ps_gr_step` の `PS_ALIGN_A/B`)。以後 2 本は同じ drift で動くので差は保たれる。安定状態でブロック長の合わせが
  効いているときは差が 0 で何も変わらない。切り上げなので遅れが最大 1 周期ぶん増える (220Hz で 4.5ms)。
  周期推定が無い (無音・雑音) ときは従来どおり
  - 実測 (テスト、+1200ct、Rise 500 / 1000ms + Fall 500ms、80 / 220 / 440 / 880Hz): 10ms RMS の最小 0.82〜0.99、−3dB 以下の区間 0。
    Fall 中の凹み (0.31〜0.42 まで落ちる区間があった) も消えた。離して 50ms の rms 5266 → 5652 (入力 5657)。
    安定状態でも一部のピッチで揃えきれていなかった揺れが減る (Pitch 0.8 の 110Hz: 20ms RMS の最大/最小 1.67 → 1.03)。
    タイミング (Rise 中の遅れの伸び) はこの修正では変わらない (方式上、遅延がピッチの変化量に比例するため) → v1.9.51 で下記
- **ブロック長をピッチの変化量で縮める** (v1.9.51、ユーザー指示「念のため 2 も」)。グラニュラーの遅れは「ブロック長 × |drift| / 2」で
  決まるので、Rise 中は 0 → 約 20ms (正弦波で 30ms) まで伸び、到達でサブバンド (2〜11ms) へ戻っていた。Tight のブロック長を
  `PS_TIGHT_GD_MS (25ms) / |drift|` にして積を一定に (25〜50ms に制限。+700ct 以下は従来の 50ms のまま)。2 本のヘッドの位相合わせに
  要る「周期 ≤ ブロック長 × |drift| / 2 = 12.5ms」(80Hz 以上) もピッチによらず同じになる。
  あわせて Bend の先読み (基準遅延の深さ) を Gmax (目安の 2 倍) からそのブロック自身の長さに (Gmax だと遠い先の drift で深くしすぎていた)
  - 実測 (テスト、+1200ct Rise 1000ms、ドラム風を 125ms ごと): 各発の遅れ 0.5 / 1.8 / 4.5 / 7.5 / 10.2 / 11.7 / 13.4 / 15.1 / 13.3ms
    (v1.9.50: 0.5 / 3.0 / 6.6 / 9.4 / 11.9 / 13.5 / 15.2 / 15.8 / 16.9ms)。Rise 500ms: 最大 20.0 → 17.5ms。Rise 300ms: 20.8 → 18.6ms。
    到達直前の正弦波の平均遅れ 30 → 19ms。クリック: 最大 20.5 → 16.0ms。到達後 (サブバンド) は変わらず 11ms (ドラム風) / 2ms (クリック)
  - 音量の揺れは増えない (55〜880Hz、Pitch 0.5〜0.98 の 20ms RMS の最大/最小: 変化なし)。Rise 中の −3dB 以下の区間 0 のまま。
    Fall の開始直後 (サブバンド → グラニュラーの乗り換え) の一瞬の凹みも 0.55 → 0.92〜1.00 (110 / 220 / 440Hz)
  - 伸びはなくせない (25ms より短いブロックは 80Hz 以下が揃わない)。+700ct より上の安定状態もブロックが短くなる (遅れが減る)
- **エンジン** … v1.9.7 で **Tight A に固定**した (Mode パラメータは廃止)。実機で 3 種を聴き比べた結果
  「Tight A 一択。フルミックスでの自然さは歴然」との判断。**3 種のコードはすべて残してある**ので、
  `subfx_pitchshift.c` の `PS_MODE` を変えれば切り替えられる (パラメータとして出し直す手順もそこに書いてある)。
  - **Smooth** (`PS_MODE 0`) … 従来の音。基準遅延が深く、+1200ct で Wet が 127ms 遅れる。リズムの激しい曲だと拍がずれて聞こえる
  - **Tight B** (`PS_MODE 2`、v1.9.5) … 低遅延グラニュラー + 包絡の差し替え。実機評価「リズムへの追従は申し分ない。ピッチシフトの品質は多少落ちる」
    - グラニュラーは Smooth と同じアルゴリズムで、**基準遅延だけ必要最小限**にしたもの。上げ方向は「|drift| × そのブロック自身の長さ × 1.05 + 48 サンプル」、
      下げ方向は 48 サンプルだけ (Smooth は `|drift| × 100ms + 50ms + 64` と、どの Pitch でも 50ms 以上の固定分を持つ)。
      Wet の遅れは +1200ct で 127 → 29ms、+700ct で 89 → 15ms。B ブロックの長さは「今の A と次の A の平均」になる点に注意 (`len_b`)。
      周期推定の追従も速い (ゼロクロス約 7 回。Smooth は約 2200 回 = 440Hz で 5 秒。**Smooth の既存の弱点**だが音を変えないため触っていない)。
      Pitch を掃引している間は、行き先の動く速さ (`rt_slope`) ぶん深さを上乗せする。
      読み出しが書き込みに追いつきそうになったら 4 サンプルで止める「最後の砦」に当たった回数は `ps_clamp_hits_test()` で読める (テストで 0)
    - **包絡の差し替え**: `出力 = Wet × (原音の包絡 ÷ Wet の包絡)`。レイテンシぶん遅れて付いている Wet 自身の音量変化を打ち消し、原音の包絡を掛け直す。
      包絡は「瞬時に立ち上がり、25ms 保持してから 10ms で下降」(`ps_env_step`。保持が無いと波形の 1 周期ごとの山谷を拾って低音が歪む)。
      持ち上げは最大 +24dB、Wet の包絡の下限は -60dB。**出力の瞬時値が原音の包絡を超えたらその場でゲインを下げる**
      (遅れていた Wet のアタックが届いた瞬間にピークが +10dB 出たため)。L/R は同じゲイン。
      **確保直後の 150ms は持ち上げない** (`ev_warm`): グラニュラーのバッファが空で Wet が無音のうちに最大まで巻き上がると、
      音が出た瞬間に段差になる (実測 0.395 = 880Hz 正弦の自然な傾き 0.125 の 3 倍 → 0.130)
  - **Tight A** (`PS_MODE 1`、既定、v1.9.6) … **Tight B と同じ。ただし Pitch がちょうど ±1200ct のときだけ、
    サブバンド分割 + 位相倍化 / 半減 (`octaver.c`) に切り替わる**
    - 原理: 解析信号 `a = A·e^{jφ}` に対して `a²/|a|` で位相 2 倍 = 1 オクターブ上、`sqrt` で位相半分 = 1 オクターブ下。振幅に手を入れないので
      音量の形は帯域ごとに原音のまま。グレインを使わないので遅れはフィルタの群遅延だけ。和音の相互変調を避けるため ERB スケールの
      狭帯域フィルタバンク (複素ガンマトーン 4 次。出力がそのまま解析信号になるので Hilbert 変換器は不要) で分けてから変換する。
      参考: E. Thuillier "Real-Time Polyphonic Octave Doubling for the Guitar" (Aalto 2016)。**設計の詳細と実測は `octaver.c` の先頭**
    - 帯域幅は「和音の濁り」と「遅れ」の綱引き。上げ 0.7 ERB / 下げ 0.5 ERB (下げは 1 帯域に 2 音入ったときの崩れが大きい)、
      100Hz 以下は 1.3 ERB、4kHz 以上は 1.0 ERB。帯域数 上げ 47 / 下げ 61
    - 帯域の境目の打ち消し (v1.9.4 の 2 帯域分割が失敗した問題) は、上げ = 4 次・刻み 0.85 倍だと位相差の 2 倍がほぼ 360 度で自然に揃う、
      下げ = 隣との位相差の半分を累積した回転で揃える、で解決。下げの ± 符号は時間方向の連続性 + 隣の帯域との整合で決める
    - **乗り換え**: 行き先が ±1200ct になった時点でフィルタバンクを回し始め (Bend の最中から温めておく)、Pitch が到達して落ち着き、
      かつ 40ms 以上回してから 15ms でクロスフェード。行き先が ±1200ct を離れたら 15ms で戻す。
      **Bend / FX Amount で動いている間はグラニュラー (Tight B) の音で、到達点で音色が変わる**。サブバンド側には包絡の差し替えを掛けない
    - `build.sh` の CFLAGS に `-fno-math-errno` を足した (v1.9.6)。無いと下げ方向のループが自動ベクトル化されず負荷が 2 倍以上になる。
      数値結果は変わらず、errno を見ているコードも無い
  - **実測** (+1200ct。音量変化のずれ = 5ms 窓の RMS どうしの相互相関、包絡の誤差 = その dB 差の平均):

    | 素材 (130BPM の 16 分) | 音量変化のずれ | 包絡の誤差 |
    |---|---|---|
    | ドラム + ベース + パッド | 15ms | 2.8dB |
    | ドラムのみ (ヒットの間は無音) | 15ms | 2.5dB |

    15ms はキックの胴 (低域の群遅延)。クリックの遅れは +1200ct (サブバンド) 2.6ms / +700ct (グラニュラー) 15.4ms
    (参考: Smooth は 126.9ms / 89.3ms)。
    単音: 220Hz → 440.0Hz (誤差 0ct、+0.4dB) / 110.0Hz (0ct、-0.5dB)。A3 の三和音のうち狙いの 3 音にある割合: 上げ 95% / 下げ 100%。
    無音を挟むランダムな単音 300 発 (下げ): 平均 -0.2dB、最悪 -3.7dB。定常音 +700ct の脈動: 55Hz 1.1% / 110Hz 1.4% / 440Hz 5.4% (誤差はいずれも 0ct)。
    負荷 (この開発機、128 サンプルあたり): グラニュラー 7μs、サブバンド 上げ 37μs / 下げ 92μs
  - **廃止した方式**: (v1.9.4 の Tight) アタックを検出して原音へ切り替える → 実機で「入力音量の差で効きがばらつき、±1 オクターブでは原音とほとんど変わらない」。
    (v1.9.5 の Tight A) Smooth のピッチシフト + 包絡の差し替え → 実機で「ピッチシフトの効果がほとんど得られない」。127ms 遅れた音に包絡を掛けても、
    元々ほとんど鳴っていない区間を持ち上げるだけだった
  - **試して捨てた案**: グラニュラーのブロックを 22ms に縮め、低域 (50ms) と高域 (22ms) に分けて別々に変換する。分割周波数の前後 1/3 オクターブの音が
    両方の帯域に入り、別々の遅延で変換された 2 つが干渉して**音量が 90% 脈動**した。分割せずブロックだけ縮めると約 90Hz 以下のピッチが動かない
- `LFO` … **遅延変調方式**のビブラート。サイン波で「下がって戻る」を往復するので
  読み出し位置が元に戻り、バッファの端に当たらない。こちらは非常にナチュラル
- `LFO Rate` … 1/64〜8bar (拍数指定のみ)
- `LFO Amount` … 0〜100%。0付近を細かく触れる2乗カーブ。
  100% で **-1200〜約+700ct** を往復する (遅延変調は下げ側と上げ側が非対称)。
  ピッチ振幅は 2πA/T (A=遅延振幅, T=周期) なので、**遅い周期ほど深く振るには
  長い遅延が要る**。1000ms まで使えるようにしてあり、1bar(120BPM=2s) までは
  フルレンジが出る。2bar で約±1000ct、8bar で約±300ct が上限 (方式上の限界)
- `LFO Trig` … 1.0 到達で作動、**その瞬間に位相を0へ戻す**ので必ず「下がり」から始まる。
  ON/OFF は 8ms でクロスフェードし、Amount は 30ms でスムージングするのでプツッと鳴らない。
  LFO は Pitch 段の出力に掛けるので、**LFO ON 中も Pitch が効く**
- **Pitch=0 で LFO だけ使うのが最も自然。** Pitch を大きく動かすとグラニュラー特有の
  わずかなざらつきが出る

**Lo-Fi Codec** — 極端に低いビットレートの MP3 や、昔の低速回線のネットラジオで
聞こえる「シュワシュワ」した劣化感。実際のコーデックで起きていることを簡易に再現する。

- 帯域を4バンド(〜300 / 〜1.2k / 〜4k / それ以上)に分け、各バンドを
  **フレーム(26ms)ごとに決まる粗さで量子化**する。粗さはビットレートと
  そのバンドの信号量で決まり、乱数を少し混ぜてフレームごとに揺らす。
  定常な入力でも誤差が2.8倍の幅で揺れ、これが「シュワシュワ」の正体
- 上のバンドほどビットを削られやすく、ビットレートが低いと最上位バンドは丸ごと落ちる
- `Bitrate` … 8〜320kbps (対数、低い側を細かく)。**320kbps は 16bit 相当 = 無加工**、
  128kbps ≒ 9bit 相当、8kbps ≒ 3bit 相当。上限は v1.8.2 で 128 → 320 に広げた
  (128kbps だと 9bit 相当の量子化が残り、全パラメータを低くしても原音と違って聞こえた)
- `Warble` … 高域だけを短い可変遅延でふらつかせ、位相の揺れ感を足す
- `HF Cut` … 2k〜44.1kHz のローパス (ビットレート不足で高域が落ちる感じ)。44.1kHz = 無加工
- `Blur` (v1.8.2) … Wet を**位相ボコーダ**に通し、**合成位相をランダムにずらす (位相スミア)** ことで
  濁らせる。周波数は触らないのでピッチは変わらず、ビン同士の位相関係だけが崩れる。
  0% = 素通し (ボコーダをバイパス、レイテンシも乗らない)、100% = 明らかに壊れた音。
  **v1.10.0: 遅れを 58ms → 11.6ms に** (ユーザー要望「Blur を上げると原音に対する遅れが気になる」)。それまでは pvoc (窓 2048) を比 1.0 で
  通していて、窓 + ホップ = 2560 サンプル遅れていた。Blur は比 1.0 固定なので、伸縮と読み戻しを省いた専用の短い窓の STFT (`dsp/blur.c`、
  窓 512 / ホップ 128、位相の扱いは pvoc.c と同じ) に替えた。遅れ = 窓 - 1 サンプル。窓 64 / 128 / 256 / 512 を実機で聴き比べて 512 に決定。
  短い窓ほど低い単音に効かない (ピーク検出がビン 2 以上: 512 で約 172Hz 未満が素通し)。Shimmer / PitchShifter の pvoc は変えていない。
  実測 (5ms のバースト、Blur 100%): 57.4 → 11.1ms。440Hz の純度 Blur 25/50/75/100%: -3.3/-4.7/-12.1/-20.0 → -3.3/-4.4/-10.6/-26.6dB
  効きは「濁った音と元の Wet のブレンド量」で付ける (位相ボコーダは比が 1.0 から 0.5% 外れただけで
  -40dB 濁るので、ずれの量では「徐々に」にならない)。
  元ネタは Looper の旧アルゴリズム (v1.0.1) で「BPM を 0.1 変えただけで濁る」と評された音。
  比を離す方式 (v1.8.1) は 50% を超えると音程の変化が聞こえ、振幅まで乱す案 (v1.8.3) は
  音の変わり方が好ましくなかったので、位相だけを乱す方式に落ち着いた (v1.8.4)
- ロード時は 320kbps/44.1kHz (無加工) → 64kbps/5kHz、Blur 0→60%、Mix 0→100 で、ノブを回すほど劣化する

**ReSynth** (v1.11.0、ユーザー仕様) — 入力のスペクトルを半音単位で調べ、強い成分の音程にオシレータを重ねる Insert FX。

| | パラメータ | 内容 |
|---|---|---|
| Common | Scan (HPF) / Scan (LPF) | 55Hz〜4kHz。**分析の対象にする帯域** (既定は全域)。FX Focus の代わり (この FX だけ FX Focus を出さない)。原音は絞らず、オシレータにも帯域の制限はかけない |
| Common | OSC Type | Basic / Sine / Warm / Tri / Hollow / SoftSaw / Organ / Square / Pulse / Saw / VoxEe / VoxAh / Thin / Bell / Buzz / Metal / Noise (17 個) |
| Common | Octave | -2〜+2 (オシレータの音程をオクターブ単位でずらす) |
| Common | Voice | 1〜64 (同時に鳴らすオシレータの数。既定 4。上限 64 はユーザーが実機で確認: 50 を下回ると帯域ごとに声の取り合いが起き、原音を再合成し切るには 64 が適切) |
| Morph | OSC Shape | 128 段階。OSC Type が Basic: Sin → Tri → Sqr → Saw → Noise を連続にモーフィング。波形を選んだとき: **Sine からその波形へモーフィング** (0% = Sine、100% = その波形) |
| Morph | Portamento | 0〜2000ms (値の 2 乗) |
| Morph | Attack | 1ms〜1s (対数) |
| Morph | Release | 10ms〜4s (対数) |
| Morph | Mix | 等パワー。0% = 原音のみ、100% = オシレータのみ |
| Morph | OSC Volume | オシレータだけの音量。-inf〜+6dB (50% = 0dB)。原音には掛からない。**OutGain は無い** (性格が OSC に近いため、ユーザー指示。Insert の判定は `force_insert`) |

- **分析**: L+R のモノラルを窓 4096 (93ms) の Hann で FFT し、512 サンプル (11.6ms) ごとに更新。55Hz (A1)〜約 4kHz のピークを
  放物線補間で周波数にして最寄りの半音へ丸め、強い順に Voice 個を選ぶ。**基音の推定はしない** (倍音にもオシレータが付く)。
  拾うのは一番強い成分の -28dB 以上かつ -60dBFS 以上。原音は遅らせない (オシレータの音程と音量が数十 ms 遅れて付いていく)
- **声の割り当て**: 鳴らし続けている半音は同じ声が持つ (選ぶときに 1.4 倍して比べ、ちらつきを抑える)。新しい半音は空いている声へ。
  鳴らし終えかけの声と同じ半音がまた現れたら、その声を続ける (鳴らし直しにしない)
- **Portamento**: deck-jam-synth の VOICE「P CLASSIC」に準拠。音程 (半音) を時定数 = 時間 / 3 の 1 次遅れで目標へ寄せる。
  **新しく鳴らす声は必ず「直前に鳴らした音」から滑り始める** (同じ分析フレームで鳴り始める声は全部「その前の音」から)。最初の音は滑らない
- **音量**: 成分の振幅を目標に、上がるときは Attack、下がるときは Release の 1 次遅れ
- **波形**: Basic の Sqr / Saw は polyBLEP。16 種の波形は加算合成で作った 1024 点 × 9 段 (倍音の上限 256〜1) を音程で使い分ける。
  並びは倍音の少ない順 (実測のスペクトル重心)。音量は段ごとに RMS を揃える (ピークは 2.0 まで)。
  Shape のモーフィングは Sine のテーブルとの直線の混ぜ合わせ (基音が打ち消し合わないよう、全テーブルの基音の位相を sin に揃えてある)。
  最初の試作 (OSC Type = Basic / Wavetable、Shape で 16 種を切り替え) からユーザー指示で変更 (2026-12-05)
- オシレータが 10kHz を超える場合はオクターブ単位で下げる。解除後は入力 0 で Release の余韻を鳴らし切る (`has_tail`)
- 実測 (テスト): 440Hz 0.5 → 440.00Hz・振幅 0.497 / Octave -2〜+2 = 110 / 220 / 440 / 880 / 1760Hz / Mix 0% は入力と完全一致、50% は
  原音 0.354・オシレータ 0.351 / 和音 0.3・0.2・0.1 を Voice 1〜3 で 1〜3 音ずつ / 450Hz → 440Hz / 55Hz・3951Hz も追従 /
  220 → 440Hz の切り替え後の音程 (半音 57 → 69): Portamento 0ms は 150ms 後に 69.0、500ms は 62.4 → 65.4 (250ms) → 68.9 (800ms) /
  Attack 1ms・Release 10ms でも立ち上がり 57ms・減衰 68ms (分析の窓のぶん)

**Saturator (v1.11.0: 入力レベルによらない歪み量と音量)** — それまでは Drive が絶対的なゲインで、音量の補正も -12dBFS の正弦波での実測表だったので、
小さい入力は歪まず原音より大きく、大きい入力は強く歪んで小さくなった (220Hz 正弦、Drive 12x: -42dBFS で +4.8dB / THD 0.5%、-3dBFS で -11.1dB / 36.7%)。
Gate と同じ「過去 1 小節の RMS」を基準にする (ユーザー要望):
1. 入力を 1 小節の RMS で割って基準 (-12dBFS の正弦波の RMS = 0.1768) に揃えてから Drive を掛ける (持ち上げは +40dB まで)。1 小節の平均なのでコンプレッサのようには働かない
2. 歪ませた音と原音の 1 小節の RMS を測り続け、歪ませた音を原音の RMS に合わせる (始めの 1 小節は来たぶん全部の平均)
- 以前の実測表と「Drive 最大で -10dB」の減衰はやめた。基準の初期値はホストの 1 小節平均 (`set_input_level`、Gate と同じ)
- 実測 (テスト、Drive 12x、220Hz 正弦 -42 / -24 / -12 / -3dBFS): 原音との差 0.00dB、THD 24.5% で一定。Drive 1x / 20.5x / 40x で THD 1.3 / 32.1 / 37.7%、音量差 0.00dB。
  ドラム的な素材 (減衰するノイズ) でも +0.1〜0.3dB (以前は -9.8〜+7.2dB)

**Sampler** (旧 Euclid Sampler) — WAV のワンショットを鳴らす OSC 型 FX。
Dub Siren と同じくゲート型で、パッチが有効な間だけ鳴る。

- `Mode` (Common) … **1Shot / Roll / Euclid**。Mode によって表示される Morph パラメータが変わる:
  1Shot = Pitch / Decay / Volume、Roll = Pitch / Decay / Rate / Volume、
  Euclid = Pitch / Decay / Steps / Events / Rotate / Volume。Common (Sample / Mode / Seq Trig Dly) は常に表示、
  Triplet (Common) は Roll のときだけ
- **1Shot / Roll は押した瞬間に 1 発目を鳴らす**。Euclid はゲートの頭をパターンの 1 ステップ目として数え、そこが当たりなら頭で鳴る (v1.9.47)
- `Rate` (Roll) … 共通の拍長一覧 (v1.9.20: Triplet OFF = 1/128〜8bar の 12 段、ON = 1/24〜12/3 の 8 段。
  v1.9.19 までは 2 の倍数系 6 段 + トリプレット系 6 段を 1 本に並べた専用テーブル)。
  Swing はシーケンサと共通で、**走行中だけ**、裏の 16 分に来たトリガーをずらす (v1.9.47)
- **Rate / Steps をどう変えても、格子はゲートの頭が基準** (v1.13.2、ユーザー指定)。トリガー k の位置は常に「頭 + k × 間隔」。間隔を変えたら、
  新しい間隔の格子のうち「いまより後で、最後に鳴らした位置より後」の最初の点から鳴らす (`sfx_rhy_rebase`。過ぎた点は飛ばすので連打しない)。
  Rate を変えて元に戻すと、発音位置は変えなかった場合と完全に同じ格子に戻る (v1.9.48 は最後に鳴らした位置から数え直していたので、戻しても格子がずれた)。
  停止中も 16 分単位で数えるので、テンポが変わっても位置は連続。Euclid の Steps も同じ時計 (パターンの位置 = 頭からの格子の番号)
  - 実測 (テスト、Sampler / MIDI Note × 停止 / 走行 × 1/8D・1/4・1/8D→1/4→1/32 の 12 通り): 1/16 に戻した後の発音がすべて「変えなかった場合」と同じ位置。
    1/8D の間は頭 + 3n ステップから 0.0023 ステップ以内
- (v1.9.48 の記録) **押さえたまま Rate / Steps を変えても鳴り続ける**。v1.9.47 の時計は「頭 + k × 間隔」で次の位置を出していたため、
  間隔を変えると次の位置が遠い先へ飛んだり過去へ戻ったりした (パッドで押さえて Rate を上げて戻すと無音、または連打)。
  **間隔 (停止中はテンポも) が変わったら、最後に鳴らした位置から新しい間隔で数え直す**。数え直した位置がもう過ぎていたら、
  過ぎたぶんは飛ばしていまより後の最初の格子点から鳴らす (`sfx_rhy_rebase`)。シーケンスのゲートで起きにくかったのは、ゲートが短く頭で数え直すため
  - 実測 (テスト、1/16 で押さえる → 1/4 または 1/64 → 1/16 に戻す、Sampler / MIDI Note × 走行 / 停止の 8 通り):
    戻した後 8 ステップの発数 v1.9.47 = 0 発 (1/64 経由) / 12 発で間隔 0ms の連打 (1/4 経由) → v1.9.48 = すべて 8 発。
    最短間隔は 1/4 経由 116.1ms (走行中、スイングで短い側) / 124.8ms (停止中)、1/64 経由 26.1ms / 29.0ms (1/64 = 31.25ms、ブロック粒度)
- **Roll / Euclid はゲートの頭から数える** (v1.9.47、ユーザー指定)。パッドで押した瞬間・シーケンスのゲートの頭を 1 発目
  (パターンの 1 ステップ目) にして、そこから Rate / ステップの間隔で打つ。v1.9.46 までは小節の頭からの格子で数えていたため、
  裏で押すと 2 発目以降が表拍の格子に戻り、Euclid はゲートの頭で鳴らなかった。MIDI Note も同じ
  - 時計は `sfx_rhy_t` (subfx.h、Sampler / MIDI Note 共通)。k 発目の位置 = 頭 + k × 間隔 (16 分単位の音楽上の位置)。
    走行中は、ホストの位置 (スイング後) を積算した位置からスイングを外した値が、k 発目の位置からスイングを外した値に達したら鳴らす。
    **スイングはトリガーごとの位置で決まる** (ユーザー指定): 裏の 16 分 (奇数ステップ) に来た発だけがスイングぶん遅れる。
    例: Rate 1/8D を 3 ステップ目 (1/4 の裏) で ON → 1 発目 (位置 2) はスイングなし、2 発目 (位置 5) はスイングぶん後ろ、3 発目 (位置 8) はなし
  - 頭の位置: 押したときの位置がステップの境目から 0.1 ステップ以内なら境目に揃える (シーケンスのゲートはちょうど境目)。
    先読み (`prefire`、Seq Trig Dly がマイナス) では次の境目を頭にする
  - **停止中はスイングなし**。押した瞬間からサンプル数で数える。走行 ⇄ 停止が変わったら、その場から数え直す (鳴らさない)
  - 実測 (テスト、120 BPM / Swing 58%): 3 ステップ目で ON、Roll 1/8D → 2.5 / 397.3 / 751.4 / 1146.1 / 1500.2ms
    (期待 0 / 395 / 750 / 1145 / 1500ms、差 +0.2〜+2.5ms = 1 ブロック以内。2 発目のスイング +22.3ms、期待 +20.0ms)。
    パッド・シーケンスのゲート、Sampler・MIDI Note の 4 通りとも同じ。
    Euclid 4/16 を 4 ステップ目 (裏) で ON → 頭で 1 発 + 4 ステップごと (2.6 / 501.9 / 1001.1 / 1500.3ms)。
    停止中の Roll 1/8D (Swing 58%) → 間隔 374.4ms で一定 (375ms、ブロック粒度)
- **タイミングは自前で数えない。** 走行中は `set_phase` でホストの `seq_pos` (16分単位の連続値) を
  受け取り、それに従って発音する (v1.3.5)。以前は自前の累積器で数えていたため、同じ BPM でも
  シーケンサと位相が揃わず、長く鳴らすほどズレが開いた
- `Seq Trig Dly` (Common) … シーケンスのトリガーに対する発音タイミングを -100〜+100ms でずらす。
  **v1.9.22 から表示どおり (内部オフセット 0)**。v1.9.21 までは表示 0ms = 内部 +30ms だった
  (送出クロックが 1 tick 遅れて始まっていたぶん、外部機器に合わせて遅らせていた。v1.9.21 でクロックを直したら逆に遅れて聞こえた)。
  発音を予約してサンプル単位で消化する。離したら予約は捨てる。
  **Seq Trig Dly はシーケンスに置かれたトリガーにだけ掛かる** (v1.9.26、ユーザー決定。名前どおり)。
  手動 (パッド、Punch-In Quantize のキュー、Toggle で自分で ON にしたもの) と停止中は、+ でも − でも**押したタイミングで鳴らす**。
  ホストが毎ブロック `set_seq_trig(from_seq)` で渡す (`gate_from_seq` = シーケンスが有効なパッチを決めていて、そのステップにゲートがある)。
  MIDI Note / Program Change も同じ。
  実測 (テスト): 停止中にパッドで +50ms の MIDI Note → 押したブロックで Note On (v1.9.25 までは 50ms 後)。
  走行中に Roll 1/8 (−50ms) をパッドで押さえる → 8 分の格子との差 +0〜+4ms (早めない)
  **マイナス側は「先読みできるものだけ」早める**。MIDI Note も同じ。
  - **シーケンスに入力されたゲートは、頭の 1 発目も含めて早める** (v1.9.25、ユーザー決定)。ホストが先のステップを見て、
    ゲートの頭まで |Delay| ms を切ったブロックで FX の `prefire()` を呼ぶ (`seq_prefire`)。FX はそこで頭の 1 発を鳴らし、
    直後の set_gate(1) では鳴らし直さない (来なければ 250ms で印を捨てる)。1Shot / Roll / Euclid のどれでも
  - 走行中の Roll / Euclid の 2 発目以降は、位相を |Delay| ぶん先読みして鳴らす (`sfx_trig_lead16`、v1.9.24)
  - **手動 (パッド) と停止中は即時** (v1.9.26 からは + の遅らせも掛けない)。STEP の一時再生も即時
  - 頭のパッチが別のパッチのとき: 直前が空きステップ (素通し) なら、そのパッチへ |Delay| ぶん先に切り替えてから鳴らす
    (素通し中なので音は変わらない。前のパッチの余韻が |Delay| ぶん早く切れる)。**別のパッチが隙間なく鳴っている最中から
    移るときは先読みしない** (切り替えると前のパッチが早く切れるため。頭で即時)
  - 実測 (テスト、120 BPM、MIDI Note): Roll 1/8 × ゲート長 16 / −50ms → 1 小節 8 発すべて −49〜−51ms (頭も)。
    1Shot を空きステップを挟んで / −30ms → 全部 −29〜−31ms。同じパッチを隙間なく 4 つ → 4 つとも −29〜−31ms。
    別のパッチから隙間なく → +5ms (パッチ切替のフェード 3ms ぶん。従来どおり)
  - 同じパッチを隙間なく並べたとき、MIDI Note がゲートの頭で鳴り直さなかった (release が無かった。Sampler は鳴り直す) → v1.9.25 で揃えた
  - 鳴っているパッチから隙間なく Sampler / MIDI Note のパッチへ移ると、3ms 後にもう 1 発鳴っていた
    (切替の release が次のブロックで走り、set_gate(1) が 2 回届いていた) → release を切替 (swap) の時点へ移した
  v1.9.21 まではオフセットが +30ms だったので、表示 −30ms より左は全部同じ (即時) だった
- **走行中の Roll / Euclid はスイングを外した位置から数える** (v1.9.24。v1.9.47 からはゲートの頭から数える時計 `sfx_rhy_t` の中で同じことをする)。ホストから届く `pos16` (seq_pos) は
  スイングしたステップ番号なので、そのまま使うと FX 自身のスイングと二重にかかり、Swing 58% で裏の 16 分が
  約 17ms (最大 19.7ms) 遅れていた。`sfx_unswing_pos16()` で戻してから使う。
  実測 (テスト、Euclid 16/16、Swing 58%): シーケンサのステップの頭との差 平均 +9.9ms / 最大 +19.7ms → 平均 +1.4ms / 最大 +2.7ms (1 ブロック以内)。
  Seq Trig Dly −50 / −100ms では 2 発目以降がちょうどその分早く鳴る (差 最大 +2.8ms)。Particulizer の Sync は従来どおり

- **サンプルの置き場所は 2 か所** (v1.9.28)。どちらも 2 階層下まで走査し、`.wav` を集める (合わせて最大 256。v1.10.0 で 64 から引き上げ)。無ければ `(none)`
  | 種別 | 場所 | 入れ方 |
  |---|---|---|
  | user | `/data/UserData/UserLibrary_base/Samples/Schwung/FreakyTweaker/` | Move のファイルブラウザ、`http://move.local/files/Samples/Schwung/FreakyTweaker` |
  | factory | `<module_dir>/samples/` (= `.../modules/overtake/freakytweaker/samples/`) | モジュールに同梱する (tar に含める) |
  - 一覧は **user を先、factory を後**に並べ、それぞれの中は相対パス順。見出しには `user/`、`user/snare/`、
    `factory/kick/` のようにフォルダの道筋を出す (v1.9.27 までは末尾のフォルダ名だけだった)
  - `<module_dir>` はホストが `create_instance` で渡す場所。`sfx_set_module_dir()` (subfx_registry.c) で覚えておき、Sampler が読む
  - **パッチにはサンプルの名前で保存する** (v1.9.29、ユーザー仕様)。`c sample <0〜1>` に加えて
    `file sample user/snare/sn.wav` の行を書き、読むときは名前を優先して一覧の何番目かを引き直す。
    ファイルを足し引きしても同じサンプルを指す
  - **名前のサンプルが無いとき**は、user の一番上を選ぶ。user が空なら factory の一番上 (= どちらも一覧の先頭)。
    自動保存は変更したパッチだけなので、パッチを触らなければファイルには元の名前が残り、サンプルを戻せば元に戻る
  - 旧パッチ (`file` 行が無い) は値のまま読み、次に保存したときに名前が付く
  - 実装: `subfx_class_t.list_key` / `list_norm` (インスタンスに依らない。Sampler は最後の走査結果を持っておき、
    インスタンスを作るたびに同じ走査で揃える)。`patches.c` が保存・読み込みで呼ぶ
  - 同梱 (v1.9.36、ユーザー提供の 12 個): CHH_1 / CLAP_1〜4 / KICK_1 / OHH_1 / RIDE_1 / SNARE_1〜4 (.wav、全て 44.1kHz モノラル、
    16bit・24bit・32bit float が混在。JUNK チャンクや data の後ろに余分なバイトがあるファイルもあるが読める。テストで全部鳴ることを確認)。
    v1.9.29〜35 の `sd_ab99.wav` は **SNARE_4.wav に改名された** (中身は同じ、md5 465c4811…)。`factory/sd_ab99.wav` を名前で持つパッチは
    見つからないので user の一番上、user が空なら factory の一番上 (CHH_1) に切り替わる。**`scripts/build.sh` が `samples/` の .wav を `dist/freakytweaker/samples/` へコピーする**
    (v1.9.28 はコピーしておらず、factory のサンプルが実機へ入らない状態だった)
  - Common 画面の値 (10 文字) では `user/` / `factory/` を外して表示する
  - **一覧画面 (v1.9.30 で修正)**: フォルダの変わり目に見出し行を挟むので、ファイルの番号と画面の行は一致しない。
    ホストが行で数えて 7 行を切り出し、選択中の行を `sel` で UI へ渡す (ui.js は `sel` の行に枠を描く)。
    v1.9.29 までは UI が「first + 行番号 == cur」で枠を描いており、見出しがあると枠が見出しや別のファイルに当たって、
    選んだものと鳴るものが違って見え、カーソルがファイルを飛ばすように見えた。見出しの末尾の "/" も二重 (`user/snare//`) だった
- **WAV 対応**: 16/24bit・32bit float、mono/stereo、任意のサンプルレート。
  読み込み時に float ステレオ 44.1kHz へ変換するので、再生処理はフォーマット非依存
- `Sample` … ファイル名を表示。`.wav` を落とし、10文字を超えたら「先頭5文字 + `..` + 末尾3文字」。
  **切替は次のトリガー(ユークリッドのヒット、またはゲートON)まで待つ。**
  再生中に差し替えると鳴っている音が途中で変わって不自然なため、新しいサンプルは
  保留に読み込んでおき、トリガー時に入れ替える
- `Pitch` … 0.125x〜8x (対数)。再生速度の変更で実現
- `Decay` … 再生する長さ = 全長 × Decay。100% で最後まで、末尾 5ms はフェード
- `Steps` … 1小節の分割数。**12 / 24 / 16 / 32** の順(トリプレット系と4分系を隣接させ、
  同系統内で密度をモーフィングしやすくしている)
- `Events` … E(Events, Steps) のユークリッド配置。0 で無音、Steps と同数で全ステップ連打。
  **先頭ステップに必ずヒットが来る**形 (E(4,16) = x...x...x...x...)
- `Rotate` … 配置を後ろへ最大16ステップずらす
- 同時発音は1。連打では前の音を切って頭から鳴らし直す
- ゲートONの瞬間に小節の頭へ戻る

**Dub Siren** — 原音はそのまま通し、内部オシレータの音を**足す**。
シグナルフロー上は insert と同じ位置だが、原音を加工しないので
**「OSC」カテゴリ**として insert / send と区別する(画面の mode は `osc`)。

- **トリガーを持たない。** パッチが有効な間(PUNCH INで押している間)は音量100%で鳴り、
  無効になった瞬間から `Decay` で減衰する(ゲート動作)。ホストが `set_gate()` で
  有効/無効を伝える。**ゲートONの瞬間にLFOを位相0へ戻す**ので、押すたびに同じ鳴り出しになる
- `Pitch` … 50Hz〜10kHz (対数)
- `OSC Shape` … Sine / Tri / Sqr / Saw / Saw- の5種を**滑らかにモーフィング**。
  ロード時は Square → Saw
- `Decay` … 最小で余韻なし、最大8秒。短い側を細かく触れる2乗カーブ
- `LFO Shape` … Sine / TriLog / TriLin / TriExp / Sqr / Saw / Saw- / S&H の8種を
  モーフィング。ロード時は Square → Saw。S&H は LFO Rate の周期で値を引く
- `LFO Depth` … ピッチと LPF の両方に効く。ピッチは Depth 100% で ±2oct。
  LPF は 18kHz(=かかっていない状態)〜500Hz を LFO で揺らし、Depth 0% で上限張り付き
- `LFO Rate` … 10ms〜5s。速い側を細かく触れる対数カーブ
- `Volume` … -inf 〜 0dB。ロード時は -inf → 0dB
- `Low Cut` (Common、v1.9.41、ユーザー指定) … **OFF / 25〜100Hz** (1Hz 刻み、77 段)、初期値 OFF。
  サイレンの音だけに掛けるハイパス (原音はそのまま)。**12dB/oct** (2 次 Butterworth)。旧パッチは OFF で読み込む。
  OFF ⇄ On は 5ms のクロスフェード、周波数も 5ms で追従 (クリックなし)。
  実測 (テスト、サイン波、OFF 比): 50Hz の音 → 25Hz −0.26 / 50Hz −3.01 / 100Hz −12.31dB、
  100Hz 設定で 70.7Hz −6.99 / 200Hz −0.26 / 1kHz −0.00dB (理論値と一致)。入力 40Hz は 100Hz でも変化なし (差 0)

実測: Pitch 440Hz 設定で 452Hz、Depth 100% + TriLin で 151〜1529Hz を往復、
Decay 2s でゲートOFF後1秒で 0.70 → 0.43 に減衰。

**Shimmer / FFT Shimmer** — 文献 (Zhang, "Shimmer Audio Effect: A Harmonic Reverberator",
CCRMA 2018) の構成に基づく。旧 Shimmer は品質不足のため置き換えた。

```
入力 ─┬─ Pitch Shift ─→ Branch FDN (大空間, T60 長め) ─→ PreDelay ─┐
      └──────────────────────────────────────────────→ + ─→ Master FDN (中空間) ─→ 出力
```

- 倍音を Branch で長く伸ばし、PreDelay (文献: 275ms) で少し遅れて立ち上がらせ、
  原音と合流して Master で響かせる。実測で倍音 (+1oct) が約 0.8 秒遅れて立ち上がり、
  原音より長く残ることを確認
- リバーブは **8次 FDN** (`dsp/fdn.c`、Hadamard 行列で交差結合)。Schroeder 型より密度が高く
  金属的なリングが出にくい。Branch と Master で遅延長のスケールを変えている
- **v0.70 で「シルキー」な質感のため3点を追加** (定数は `fdn.c` 冒頭):
  - **A. 遅延線のモジュレーション** … 各線を互いに素な周期 (0.13〜0.47Hz) の LFO で 1.0ms 揺らす (1.5 / 2.0 も試したが、倍音のオクターブ感を優先して 1.0 に確定)。
    固定長の共鳴が積み重なる金属感が消える。実測で共鳴ピーク比 17.1 → 10.0 (1.5ms では 6.7 だが倍音がオクターブから僅かにずれて聞こえた)
    (深いほど効くが、2.5ms を超えるとコーラス的なピッチ揺れが出る)
  - **B. 入力拡散** … FDN に入れる前にオールパス 4段 (4.7〜18.1ms、g=0.62) を直列に通し、
    初期の粗さを消す (Dattorro のプレートリバーブと同じ手法)。
    あわせて最短遅延を 97ms → 23ms に短くし、初期密度を上げた
  - **E. ステレオ出力** … 8本を左右で異なる重みで足す (奇数番 L 寄り、偶数番 R 寄り)。
    L/R 相関 1.00 (モノ) → 0.55。重み合計が下がるぶん出力ゲインで補正
- `Pitch` … 半音単位で 0〜+24 (最大 2 オクターブ)。12/24 は `+1oct` / `+2oct` と表示
- ピッチシフトは文献どおりの**位相ボコーダ** (`dsp/pvoc.c`、FFT 2048、Hann 75% overlap、
  peak locking)。単体テストで全 ratio 誤差 0・振幅揺れ 0%。レイテンシ約 46ms。
  (ブロック方式も試作したが、位相ボコーダの方が明らかに良かったので一本化した)
- `Tone` … **リバーブに入れる直前**に掛ける帯域カット (Reverb と同じ位置・触り心地)。
  0.5 素通し / 左 LPF (18k→300Hz) / 右 HPF (20Hz→3k)。
  ピッチシフト直後に置いた版も試したが、効きが分かりにくかった
- `PreDelay` は削除した (効果が微細だったため。内部は 0ms 固定)

**Flanger** — Chorus と同じ構造で、遅延が短く (0.5〜6ms) **Feedback** (±95%) を持つ。
短い遅延のコムが LFO で動くジェット音。L/R の LFO を少しずらしてある。

**Noise Generator** — ビルドアップ/ライザー用の OSC。原音はそのまま通しノイズを足す。
- `Shape` … White / Pink / Brown を連続モーフィング (Pink は Paul Kellet 法)
- `Filter` … 左で LPF (下限 100Hz)、中央素通し、右で HPF (上限 8kHz)。Q 固定の 2次
- `Delay Time` … **拍数指定のみ** (1/64〜8bar、BPM 同期。Triplet (Common) ON で 1/24〜12/3) / `Delay Fdbk` … 内蔵ディレイの余韻。
  ゲートを離してもディレイは回り続けるので余韻が残る
- `Volume` … -inf〜0dB。**緩やかな指数カーブ**。
  1.5乗だと中央付近で音量が膨らんで感じられたため
  (0.5 の位置で -9dB → -16.6dB)。無音から上げていく使い方で自然になる

**Effective Gate** — パフォーマンス用ゲート。Threshold を絶対値でなく
**過去 1小節 (BPM 基準) の RMS (実効値) の移動平均に対する相対値**で決めるので、入力レベルが
変わっても Amount の効き方が一定。ピーク基準だとキック1発で張り付くので RMS にした。
窓を小節単位にしたのは、フレーズの繰り返しに対して基準が安定するため
(固定の3秒だとテンポによって小節の区切りとずれ、ムラが出ていた)。
`EG_WINDOW_BARS` で小節数を変えられる。
- `Amount` … 0% で素通し、50% で Threshold = RMS (小さい音が切れ始める)、100% で RMS×2.1。
  窓が短くなったぶん平均が直近の大きい音に引きずられやすく、3秒窓のときの 2.2倍だと
  完全無音になったので 2.0倍にした。
  **上半分 (50〜100%) は Log カーブ**。線形だと 75〜100% の変化が急すぎたので、
  深く切る領域を細かく調整できるようにした (75%→1.81倍、90%→2.01倍、100%→2.10倍)
- 実測 (振幅比 5:1 の大小交互の信号、120BPM): 小さい音の残りが 100%→42%(25%)→32%(50%)→11%(100%)。
  100% で大きい音は 74% 残る
- 従来の Gate は **Noise Gate** に改名 (ノイズ除去用。設定がシビア)
- **v1.9.0: 表示名を「Gate」に変更** (id は `effgate` のまま。既存パッチはそのまま読める)。
  同時に **Noise Gate は FX 選択画面から外した**。`subfx_mod.c` の実装も `g_registry[]` への登録も
  残してあり、Noise Gate を使った既存パッチは従来どおり鳴る。復活させるには `subfx_registry.c` で
  `&subfx_gate` を Insert の A-Z の位置へ戻し、`SFX_N_HIDDEN` を 0 にする
- **v1.9.0: パンチインした瞬間から効く**。以前は平均 (1 小節窓) を FX の中だけで測っていたので、
  パンチイン直後 (インスタンス確保直後 / パッチ切替の reset 直後) は平均が 0 から始まり、
  Threshold が低すぎて最初の数秒は何も切れなかった。ホスト (`fxmorph.c`) が **FX の有無に関係なく
  入力の 1 小節平均を常時測り** (`in_mean_sq`)、`set_input_level` で FX へ渡して平均の初期値にする。
  種として使うのは最初の 1 回だけで、以後は FX 自身の入力で測る (Insert の 2 段目以降や FX Focus
  使用時は、実際の入力が原音と違うため)。
  実測 (120BPM、250ms ごとに 16000/8000 を繰り返す素材、Amount 50%、小さい区間の頭でパンチイン):
  小さい区間の出力ピークは、旧 = 1.2 秒後 8850 / 2.7 秒後 7928 (入力 7999 がほぼ素通し。切れ始めるのは約 3 秒後)、
  新 = 1.2 秒後 1032 / 2.7 秒後 92 (残っているのはパッチ切替の transition delay の残響のみ。transition delay は v1.9.32 で削除)。
  FX 単体では、最初の 250ms の出力 RMS が 0.1415 (種なし = 素通し) → 0.0013 (種あり)

**Roll** に `Mix` を追加 (リニア)。ロード時は 100% 固定 (Trigger の OFF→ROLL でモーフィングするため)。

**Tape Echo** — BOSS RE-201 (Space Echo) をモデルにしたテープエコー + スプリングリバーブ。

- `Mode` … 再生ヘッドの組み合わせ7段階 (H1 / H2 / H3 / H1+2 / H2+3 / H1+3 / H123)。
  ヘッド間の比率は 1:2:3 で固定、`RptRate` (テープ速度) で全ヘッドが連動する
- `RptRate` … 40〜700ms。Sync でBPM同期
- `Intensity` … フィードバック。**最大で自己発振する**(実機の特徴)。
  サチュレーションに**ゲイン補正**を掛けてあるので、上げても音量の膨らみは穏やかで
  歪みだけが深くなる (実測: 0%→100% で出力ピーク 0.661→0.906)
- `Bal` … Echo / Reverb の配合。左端 Echo のみ、右端 Reverb のみ、中央で両方
- テープらしさ: ワウフラッター(遅延時間の微小な揺れ)、フィードバック経路の帯域劣化
  (LP 3.2kHz + HP 90Hz)、ソフトクリップ。定数は `subfx_tapeecho.c` 冒頭にまとめてある
- **Rate を変えるとピッチが「ぐにゃり」と動く。** 遅延時間を一気に飛ばさず
  モーターの時定数(`TE_MOTOR_MS` = 180ms)で目標へ追従させる。読み出し位置が
  連続的に動く間、自然にピッチが変わる(実機のテープ速度が変わる挙動)。
  実測: 440Hz を入れて Rate を伸ばすと、エコーが 237Hz まで下がってから
  新しい速度に落ち着くにつれて 440Hz へ戻る
- スプリングリバーブは互いに素な長さの並列遅延4本の簡易モデル

実測: 300ms / H123 でインパルスが 100 / 200 / 300ms に現れ、Intensity 100% で
自己発振しつつ振幅は 0.93 に収まる。

**Warp** — オールドサンプラーのタイムストレッチ風。トリガー地点から `LoopLen` ぶんの
範囲を繰り返しつつ、そのループ窓自体をバッファ上でゆっくり前進させる。
窓の中は等速で読むので**ピッチは変わらず、原音の進行だけが 1/Stretch になる**。

- `LoopLen` … 10〜300ms、**2ms刻み**。**Sync ON (Common、v1.9.45) では BPM 基準の拍長 1/128〜1/4**
  (Triplet Off: 1/128 / 1/64 / 1/32 / 1/16 / 1/8 / 1/8D / 1/4 の 7 段、On: 1/24 / 1/12 / 1/6 の 3 段。どちらも 1/4 まで。ユーザー指定)。
  1 ノッチ = 1 段。モーフィングは Delay の Time と同じく開始・終了を音符に揃え、間は連続 (syncable 2)。
  ホストの格子は `subfx_class_t.sync_div_straight_n / sync_div_triplet_n` (7 / 3) で一覧の一部に絞る。
  Triplet は Sync ON のときだけ出て、LoopLen だけに効く (Reset は変えない)。Common の並びは Reset / Sync / Triplet
  (Triplet が末尾に出入りするだけで Reset のノブは動かない)。旧パッチは Sync OFF。
  実測 (テスト、窓 1 周の長さ): 120 BPM で 1/16 = 5512.1 / 1/8 = 11025.3 / 1/4 = 22049.5 / 1/12 = 7349.8 サンプル、
  90 BPM の 1/16 = 7349.8 (理論値 5512.5 / 11025 / 22050 / 7350 / 7350)
- `Stretch` … x1〜x64 を対数で**連続**に持つ (v1.8.11)。ノブは `step_count` で x1 / x2 / x4 / x8 / x16 / x32 / x64 の 7 段に止まるが、
  開始〜終了のモーフィング中は間の値 (x1.4 など、画面にも小数で出る) を滑らかに通る。
  以前は FX 側で 7 段に量子化していたため中間地点で x1 → x2 と飛んでいた。x1 は原音そのまま。
  実測: 開始 x1 / 終了 x2 の中間で実効ストレッチ x1.41 (理論値 √2)。
  **注意**: v1.8.10 以前のパッチで Stretch を 200 刻みのノブで設定していた場合、値が 7 段の格子に乗っていないと
  再解釈される (例: 旧 x2 = norm 0.125 → x1.7)。該当パッチは Stretch を Delete+ノブで初期化してから設定し直す
- **解除 (`release` / Trigger OFF) では出力を即断しない。** 以前は `engaged=0` で
  1 サンプル後に原音へ切り替わり、ホストのバイパスフェード (10ms) より手前で不連続が起きて
  プツッと鳴っていた (x64 では「かなり過去の音」を再生しているので差が大きい)。
  出力は続けたままホストのフェードで原音へ移し、次のトリガーで頭から始め直す。
  Roll/Reverse/TapeStop 等も同じ構造だが、切替幅が小さく目立たないので現状のまま
- **窓の起点は「トリガーの瞬間 (今)」**。v0.77 で「トリガーの瞬間から LoopLen ぶん前」
  (直前の音を掴んで伸ばす) も試したが、押す前の音が使われるため元に戻した。
  小刻みな ON/OFF でバッファがズレることはない (`widx` は常に等速、蓄積しない)
- `LoopLen` の変更は**窓の切れ目でだけ**反映する (v0.76.2 の方式)。再生の途中で窓長を変えると
  読み出し位置と継ぎ目の計算が飛んでプツッと鳴るため。
  「フェード直前に反映」「1周あたり25%制限」も試したが、実機の感触で v0.76.2 に戻した
- `Reset` … OFF / 1/16 / 1/8 / 1/4 / 1/2 / 1bar / 2bar / 4bar / 8bar。トリガー保持中に窓を「今の位置」へ
  引き戻す周期(BPMに追従)。OFF なら引き戻さず、20秒を消費しきった時点で凍結する。
  凍結して張り付いたままにせず、一定周期で掴み直したいときに使う。
  凍結中でも作動し、そこで書き込みを再開する。
  **BPMが遅いと1周期が20秒を超えるが、その場合は先に凍結が効き、次のReset時点まで待つ**
- `Fade` … ループの継ぎ目のクロスフェード量(窓長の最大50%)。
  窓が一周する `xf` サンプル手前から「次の窓の rem だけ手前」を重ね、
  一周した瞬間 (phase=0, base += advance) と位相が連続するようにしている。
  等パワー(cos/sin)で混ぜるのでフェード中に音圧が凹まない。
  Fade=0% でもクリック防止に最低32サンプルは重ねる
- バッファは TapeStop と同じ20秒。再生は原音より遅れていくので、遅れが20秒に達したら
  **書き込みを止めてバッファを凍結**し、窓はその場で同じ内容をループし続ける。
  トリガーを解除すると書き込みが再開して素通しに戻る

  凍結せずに窓を書き込み位置へ追従させると、窓が実時間で引きずられて
  **ストレッチが実質 x1 に戻り、20秒遅れのディレイのように振る舞う**(v0.38の挙動)。
  また窓を固定するだけでは、書き込みが続く以上その領域がやがて上書きされてしまう。
  同じ音をループさせるには書き込み自体を止める必要がある

**Particulizer** (v1.8.8) — グラニュラー。`Rate` で決めた周期で共有入力履歴から
グレイン (短い断片) を切り出し、Hann 窓を掛けて重ねる。断片は過去 20 秒の履歴から読むので、
パンチインした瞬間から直前の音が粒になる。Trigger は持たず、Mix 0→100 で効き始める常時動作型。

- `Rate` … 生成周期。**Sync (Common) ON** なら拍長テーブル (1/128〜8bar)、OFF なら 10〜2000ms (対数)。
  Sync ON で走行中は `set_phase` のシーケンサ位相に従い拍の頭で出す (自前で数えない)。
  停止中 / Sync OFF は自前の累積器。Rate の変更は次の粒から効く
- `Size` … 粒 1 個の長さ 5〜1000ms (対数、v1.8.10 で 500 → 1000ms に拡張)。Rate より短いと粒の間に隙間、長いと重なって滑らかになる。
  同時発音は最大 16。足りなければ最古の粒を奪う
- `Pitch` (Common, v1.8.10 で Morph から移動) … 粒の再生速度 -12〜+12 半音 (1 ノッチ = 1 半音、`step_count`)。
  実測: -12〜+12 の全域で音程誤差 1.5% 以内。Morph 側 (K1〜6) は Rate / Size / Spray / Reverse / Mix / OutGain
- `Spray` … 切り出し位置のランダムなばらつき。0% = 常に直近、100% = 最大 1 秒前まで
- `Reverse` … **各粒を逆再生する確率**。0% = 全て順、100% = 全て逆、50% でランダムに混在。
  実測: 50% で 1002 粒中 514 (51.3%) が逆。逆再生は粒を後ろから読むだけ (追加コストなし)
- `Mix` … 等パワー (粒は原音と相関が低い)。20ms でスムージング
- `Stereo Width` (Common, v1.8.9) … **粒ごとにランダムなパン**を振る幅。0% = 全てセンター (L = R、従来どおり)、
  100% = 左右いっぱいまで。等パワー (センター 1/1、端 √2/0) なので振っても音量感が変わらない。
  L/R は同じ断片を読むので原音のステレオ感は保たれ、粒だけが散る。
  実測 (モノ入力、Size 30ms / Rate 10ms): L/R 相関 0% → 1.000、25% → 0.986、50% → 0.945、100% → 0.778。
  合計パワーの変化は 100% でも −0.5dB
- 粒の読み出し: 生成時刻の「今」を anchor として、Spray ぶん過去へずらした位置 D から
  順再生は `[anchor − D − Size×ratio, anchor − D]` を前へ、逆再生は `anchor − D` から後ろへ読む
  (ratio = 2^(Pitch/12))。常に過去を読むので履歴の範囲 (最大 1s + 1s×2 = 3s < 20s) に収まる
- Size / Pitch / Spray / Reverse は**粒の生成時に確定**し、鳴っている粒は変えない (ジッパーノイズ防止)
- `release()` は累積器だけ戻し、鳴っている粒はホストのバイパスフェードに任せる。
  再有効化の瞬間に 1 粒目が出る。`reset()` も大きな memset はしない (粒の状態 16 個だけ)
- 実測: 440Hz 正弦、Spray 50% / Reverse 50% で隣接差分の最大 0.063 (正弦自体と同じ = クリック無し)。
  CPU は最悪 16 粒同時で 1 ブロック (128 サンプル) あたり 19μs (開発機)
- ロード時: Sync ON / Rate 1/16 / Size 80ms / Pitch 0 で、開始→終了は Spray 0→25% / Reverse 0→50% / Mix 0→100%

**Rhythmic Gate** — DJ機材でいう Trans Gate。`Trigger` が1.0に達した瞬間に
**矩形波が先頭(音が鳴る側)からリスタート**するので拍に合わせて踏み直せる。
`Amount` 0%で原音そのまま、100%で「原音レベル ↔ 無音」。`Duty` で明暗比、
`Smooth` で角の鈍らせ具合(最低0.5msでクリック防止)。

---

## シグナルフロー

- **FX未アサインの行は完全にスキップ**される
- **insertタイプ**(`out_gain` を持つFX)は**直前の有効な行の出力にインサート**する。
  インサート先の行はミックスから外れ、insertを通った信号だけが出力される。
  Row1のinsertは常に原音にインサートする
- **sendタイプ**(`return` を持つFX)は常に原音から分岐し、ミックスに加算される

```
例) Row1=Filter, Row2=BitCrush, Row3=TapeStop
    → 原音 → Filter → BitCrush → TapeStop → 出力 (直列)

例) Row2=Delay(Send), Row3=Filter
    → 原音はそのまま出力 + 原音→Delay→Filter→出力
      (Filterを通っていない素のDelayは出力されない)
```

**どの行も出力しない構成**(insert FXを全てミュートなど)になった場合は、原音をそのまま出力する。

**Slot 1 (row 0) に Send を置いた場合**: row 0 は本来「原音 (DRY)」を担う行なので、
そのままだと原音がミックスから消えて無音になる。Send は原音を残して重ねるものなので、
row 0 が Send のときは**原音を別途足す** (Slot 2〜4 に置いたときと同じ聞こえ方になる)。
Insert なら原音を加工した結果が出るので足さない。

### ミュートの扱い

行の種類でシグナルフローの変化が異なる。

| ミュートした行 | 挙動 |
|---|---|
| insertタイプ | その行を**バイパス**。信号は素通りして次段へ流れる |
| sendタイプ | その行の出力が**無音**になる。そこにインサートしている行にも無音が渡る |
| DRY行 (FX未アサイン) | **入力をそのまま素通し**する(等倍)。無音にはしない |

DRY行のミュートは「音量マッピングを外す」という意味にしてある。
無音にすると原音が消えてしまい、素通しさせたいのに何も聞こえなくなるため。

```
例) Row1=Filter, Row2=BitCrush, Row3=TapeStop で Row2 をミュート
    → Row1 → Row3 と通った結果が出力される

例) Row2=Delay(Send), Row3=Filter で Row2 をミュート
    → Send元の信号が消えるので Row2/Row3 とも無音
```


### 共有入力履歴

ホストは**行ごとに**入力履歴(ステレオ20秒)を書き続け、履歴を使う FX に
貸し出す(`subfx_class_t.set_history`)。

**行ごとに持つ理由**: Insert 行の入力は「直前の produced な行の出力」であって
原音とは限らない。原音だけの共有履歴を渡すと、Delay の Wet が
「チェーン上流の音」ではなく「原音」の遅延音になってしまい、
Mix の dry 側と食い違って Wet が聞こえなくなる。
行がスキップされる場合 (空行・ミュート・素通し) でも履歴の時間軸は止めない。対応 FX は自前の入力バッファを持たず、ここから
過去の原音を読む。

**効果**: パンチインした瞬間から「直前の音」が使える。以前は自前バッファに
溜まるまで無音だった (Delay の Time 1/2 なら、パンチイン後にその長さぶん待たされた)。

| FX | 共有履歴 | 自前に残るもの |
|---|---|---|
| Delay (Insert) | 入力の遅延音 | フィードバック成分 |
| Tape Echo (Insert) | 3ヘッドの入力読み出し | フィードバック成分 |
| **Send 版 (Delay / Tape Echo)** | **使わない** | 原音を残して重ねる使い方なので、パンチインしてから送る方が自然 |

| Roll / BeatRepeat | 録り込み元 | なし |
| Reverse | 逆再生元 | なし |
| TapeStop | 減速再生元 | なし (Release Echo のディレイだけは自前、v1.9.32) |
| Warp | **対象外** | 「20秒到達で凍結」がホスト常時書き込みと両立しないため |
| Reverb / Shimmer | 対象外 | 入力履歴を持たない / 内部状態が主 |

**無効化時**: `send` を 0 にするだけでは足りない。共有履歴はホストが常時書き続けるので、
履歴経由の音が鳴り続けてしまう (Delay の Wet が解除後も残った)。
`set_history_gain(0)` で**履歴からの取り込みも止める**(10ms でフェード)。

**制約**: フィードバックの2発目以降は溜まっていない。パンチイン前から鳴っていたかの
ように全ての繰り返しが揃う状態にはならない (内部状態は共有できない)。
Feedback 0 で拍ずらし的に使う用途では、1発目が即座に出れば十分。

`reset()` は内部状態のみクリアし、共有履歴はクリアしない。
共有履歴が無い環境(単体テスト)では各 FX が自前バッファで代用する。

**【v1.9.32 で修正】履歴は起動時の FX 確保より前に作る**。TapeStop / Reverse / Roll は `set_history` の時点で
履歴の長さを覚える。v1.9.31 までは `create_instance` で起動時のパッチ (と走行中シーケンスのパッチ) の FX を確保した**後**に
履歴を作っていたので、起動時に確保された FX は長さ 0 を覚えていた。TapeStop は読み出し位置が壊れ、
**止まっていく音が原音の約 -21dB で揺れて出ていた** (Trigger が RUN でも。後から確保された FX は正常で、
モジュールを起動し直すまで直らない)。Release Echo の実パッチでの確認中に見つけた。
実測 (テスト、起動時に確保された TapeStop、原音 RMS 5657): 497 → 5664。

### 起動しなかった件 (v0.78 → v0.78.3 で解決)

原因は 3 つあり、すべて v0.78 で入れた変更だった。

1. **`ui.js` が存在しない定数 `MoveSession` を import していた。** これが直接の原因。
   存在しないシンボルを import すると ES モジュールの読み込みが失敗し、モジュールが起動しない。
   Session&Note (CC 50) の正しい名前は **`MoveMenu`**。
   再発防止に `scripts/check_imports.py` を追加し、build.sh から呼ぶ
   (`SCHWUNG_SRC=/path/to/schwung/src ./scripts/build.sh` で検証、未指定ならスキップ)
2. `on_midi` 側にも全 FX 一括確保が入っていた (置換ミス)。status ごとに 1 パッチずつに変更
3. **pthread の使用。** クロスビルドでは `pthread_create@GLIBC_2.34` を要求するが
   Move の glibc はそれより古く、`dlopen` に失敗する

保存の方式は最終的に「**status のたびに 1 パッチだけ同期で書く**」に落ち着いた。
pthread は 3 の理由で使えず、fork もオーディオを扱うプロセスでは音声デバイスや
リングバッファのハンドルが子に複製されて危険なので使わない。
1 回の I/O を 32 分の 1 (約 300 バイト) に抑えることで、`get_param` 中に
オーディオが止まる時間を無視できる長さにしている。

`stat()` (GLIBC_2.33) も `access()` に置き換えた。build.sh はクロスビルド後に
要求 GLIBC バージョンを表示する (現在は 2.29 が最大)。
**Move 本体の glibc は 2.35** (2026-12-04 に `ssh ableton@move.local "/lib/libc.so.6"` で確認。`ldd` は本体に入っていない)。
上の「2.34 を要求して起動しなかった」記録とは合わない (当時のファームが古かったか、原因が別だったかは未確認)。
古いファームでも動くよう、要求は 2.29 以下のまま保つ。

Move は BusyBox 環境で `ldd` が無い。

### 保存のタイミング (v0.73)

**パッチファイルの書き込みはオーディオスレッドでは行わない。**
パッドはシムから DSP の `on_midi` へ直接届き、これはオーディオスレッド上で処理される。
以前はパッドを離すたびに `save_now()` がその場で fopen/fprintf/fclose (同期 I/O、約10KB)
を行っており、オーディオが 1 ブロック欠落して**「プツッ」と鳴っていた**。
FX の有無や Behaviour (Toggle/Punch-In) に関係なく、パッドを離すたびに鳴っていた原因はこれ。

対策: `save_now()` は保存要求フラグ (`save_pending`) を立てるだけにし、実際の書き込みは
UI スレッドが `status` を取得するとき (`save_pending_flush`、80ms ごと) に行う。
パッチ切替時の「dirty なら保存」も同じく遅延化した。終了時 (`destroy`) には確実に書き出す。

### 起動時 (Loading...) に Move の再生音が 1 秒ほど途切れる (v1.9.11 で解決)

PitchShifter の `create` が、オクターブ変換 (octaver.c) の出力ゲイン較正で 8.4 秒ぶんの音を内部で回していた (開発機 377ms)。
FX の確保は UI スレッドで行うが、この実機では UI スレッドの処理中もオーディオが止まるため、その間音が切れた。
較正結果はサンプルレートだけで決まるので、44.1k / 48k は Move 向けビルドで計算した値を埋め込んだ (他のレートは初回だけ較正)。
起動直後 60 回の status の合計 1101.6ms → 4.9ms。**FX の create に重い処理を置かないこと。**

### Delay / Tape Echo / Pitch Shifter のパンチイン時クリック (v0.78 で解決)

Mix 0% でも、Sync/Feedback/Time に関係なく鳴っていた。原因は **FX の `reset()` が
パッチ切替の swap (オーディオスレッド) で大きな memset を行っていた**こと。
この開発機で Delay 679μs、Pitch Shifter 376μs (Reverb は 3μs)。Move の CPU では
ブロック (2.9ms) を超えてドロップアウトになる。「Reverb では鳴らない」現象と一致。

対策: reset ではバッファを memset せず、フィードバック成分の読み出しゲイン (`fb_gain`) を
0 から 20ms で立ち上げ直す (古い内容を消す代わりに読まない)。Pitch Shifter は出力フェードが
0 から立ち上がるので memset 自体を削除。swap 時に reset される FX はすべて 64μs 以下にした。
(`keeps_history=1` の Roll/Warp/TapeStop 等は swap で reset されないので影響しない)

あわせて **起動直後の最初の status で全パッチの FX を一括確保** (`pool_prewarmed`)。
FX の create (Delay 1.4MB、Shimmer 数MB の calloc) をパンチイン時に走らせないため。

また、余韻系 Insert の入力ゲート (`row_gate`) を 5ms で追従させた
(以前は send を 0↔1 で瞬時に切り替えていた)。

### パッド操作時のクリック (v0.76 で解決 → v0.78.3 で方式変更)

> **注意**: ここで入れた書き込み専用スレッド (pthread) は、クロスビルドで `GLIBC_2.34` を要求して
> Move で `dlopen` に失敗するため **v0.78.3 で撤去**した。現行の保存方式は
> 「起動しなかった件 (v0.78 → v0.78.3 で解決)」の項にある **status ごとに 1 パッチだけ同期で書く**方式。
> `-lpthread` も不要になっている。以下は原因究明の記録として残す。

**正体はパッチファイルの書き込みによる約 34ms のドロップアウト。**
実機録音の解析で、飛んだ直後の波形が本来 34.4ms 後に来るはずの音と完全一致 (相関 1.000) した。
v0.75 で書き込みを「1.5 秒アイドル後」に遅らせたところ、ノイズも 1.5 秒後へ移動したので確定。
**この実機では `get_param` (UI スレッド) の実行中もオーディオが止まる**ことが判明した。

対策 (v0.76):
1. **書き込み専用スレッド** (`save_thread_main`) を DSP 内に持ち、ファイル I/O は
   オーディオとも UI とも独立して行う。UI スレッドはスナップショットを取って
   スレッドを起こすだけ (`save_pending_flush`)。前回の書き込み中なら trylock で待たずに戻る
2. **変更のあったパッチだけ書く** (`save_dirty[]`、パッチ単位)。以前は毎回 32 パッチ全部
   (約10KB) を書いていた
3. 1.5 秒アイドル後に書く条件 (`SAVE_IDLE_MS`) はそのまま。終了時は同期で必ず書く

ThreadSanitizer でデータ競合が無いことを確認していた (当時。上記のとおりスレッド方式は撤去済み)。

あわせて v0.74 の 2 点 (遷移ディレイの wet を 10ms で追従、swap をブロック先頭で行う) は
シミュレーションで実際に不連続を生んでいたので残している。

### パンチインのクロスフェード

- **バイパス**: **パンチイン 1ms、解除 3ms**。カーブは**パッチの FX で自動選択**:
  - Wet が原音の加工 (Filter/Saturator 等、相関が高い) だけなら**線形**
    (等パワーだと中間で約 3dB 膨らむ)
  - **Delay / Reverb / Tape Echo / Send 系 / 履歴系 (has_tail・Send・keeps_history のいずれか)**
    が 1 つでもあれば**等パワー**
    (線形だと中間で約 3dB 凹み、パンチイン/解除で「引っ込む」ノイズになる。
    Delay/Tape Echo のパンチイン時ノイズの原因はこれ)
  - `update_fade_curve()` でパッチ適用時と FX 割り当て時に評価。status の `fade_ep` で確認できる
- **パッチ切替**: 3ms、線形 (全体を一度 0 へ落とすので相関は関係ない)
- ゼロクロス切替は検討したが採用しなかった。パンチインで入れ替えるのは
  「FX 処理音」と「原音」という別々の信号で、片方がゼロクロスの瞬間に
  もう片方が振幅の途中なら不連続になる。両方同時のゼロクロスを待つと
  位相のずれた FX (Pitch Shifter / Shimmer) で何百 ms も待つことになる

### MIDI Tool (v1.6)

音を出さず、**外部 MIDI ポート (クロックと同じケーブル 2)** へメッセージを送るカテゴリ。
行の音声は素通し (OSC と同じ経路に乗せる)。**FX Focus は持たない**
(Common 画面にも出ない。v1.6.2 で表示側の除外漏れを直した)。
**行を Mute すると送出も止まる** (`set_mute`)。

| FX | Common | Morph |
|---|---|---|
| **MIDI Note** | MIDI Ch / Key / Scale / Mode / Seq Trig Dly / Triplet | Note No / Velocity / Gate Time / Rate / Steps / Events / Rotate |
| **Control Change** | MIDI Ch / CC1〜4 No | CC1〜4 Value |
| **Program Change** | MIDI Ch / Bank No / Pgm No / Seq Trig Dly | Trigger (Off / Send) |

**Seq Trig Dly** (v1.6.4): Sampler と同じく、シーケンスの Trigger に対する送出タイミングを
-100〜+100ms でずらす。**v1.9.23 から表示どおり** (v1.9.22 までは表示 0ms = 内部 +30ms。Sampler と同じく 0 に戻した)。
MIDI Note は発音を予約してサンプル単位で消化、Program Change は Send の送出を、それぞれ遅らせる。パラメータは各 FX の末尾。
**Control Change からは v1.9.9 で外した** (CC を送るタイミングをずらす意義が無いため)。有効化時の一括送出は
`CC_TRIGDLY_MS` で固定 (v1.9.23 から 0 = 即時。それまでは 30ms)。旧パッチの `c trigdly` は知らない key として読み飛ばされる。

- **MIDI Note** のリズム (1Shot / Roll / Euclid) は Sampler と同じ。走行中はシーケンサの位相に従う。
  **Note No は Key と Scale でスケール上の音だけを辿る** (C メジャーペンタなら C→D→E→G→A…)。
  表示は `60:C3` のように番号と名前を `:` で繋ぐ。Gate Time と Rate は Delay の Time と同じ一覧 (Triplet で三連符側へ。v1.9.19 までの Rate は Sampler と同じ 6+6 段の専用テーブル)。
  Gate Time が尽きる前にパッチが OFF になったら即 Note Off
- **Control Change** (4 系統) は値が変わったときだけ送る。パッチが有効になった瞬間に現在値を全部送り、
  受け側を同期させる
- **Program Change** は Trigger が Off → Send に**切り替わった瞬間に 1 回**送る
  (Bank MSB = CC0、Bank LSB = CC32、Program Change の順)。Off へ戻して再び Send にすれば、また送る
- CC 番号・値・Bank・Program はすべて **0〜127**

`SFX_MAX_PARAMS` を 10 → 12 に上げた (Control Change が 11 個のため)。v1.9.20 で MIDI Note が 13 個になり 14 へ。

**【v1.6.1】同じパッチを OFF → ON したとき、ゲート型 FX に立ち上がりが届かなかった。**
`request_patch_switch` は「同じパッチなら何もしない」ので `apply_mapped_params` が走らず、
`set_gate(1)` が呼ばれない。オーディオスレッドで `patch_active` の立ち上がりを見て
`set_gate(1)` を送るようにした。MIDI Note だけでなく Sampler / Dub Siren にも効く
(Toggle で OFF → ON したときに鳴り直す)。
MIDI Tool の出口 (`set_midi_out`) は **FX を確保した瞬間に渡す**。
`apply_mapped_params` を待つと、最初の `set_gate` が送出関数より先に来て取りこぼす。

### Common パラメータ (v0.72)

モーフィングする意味のないパラメータ (種類・モードの選択など) を **Common** として
切り離した。Common は開始/終了の区別が無い**単一値**で、FX Amount で変化しない。

| FX | Common にしたパラメータ |
|---|---|
| (全 FX) | **Amt Curve** (Common 画面の K1。ホスト側が持つ行の設定。v1.9.9) |
| (Insert / Send 系すべて) | **FX Focus** (Common 画面の K2。ホスト側が持つ行の設定) |
| Shimmer (Insert/Send) | Pitch |
| Delay (Insert/Send) | Type (v1.9.45) / Sync / Triplet |
| TapeEcho (Insert/Send) | Mode / Sync |
| TapeStop | Sync / Curve (v1.9.34) / Release Echo (v1.9.32) |
| Warp | Reset (v1.9.34) / Sync / Triplet (v1.9.45) |
| Saturator | Chara (v1.9.32) |
| 3Band EQ | FreqLow / FreqMid / FreqHi (v1.9.32。並びは v1.11.0 で逆にした) |
| NoiseGenerator | Shape / Delay Send (v1.9.33) |
| DubSiren | OSC Shape / LFO Shape / Low Cut (v1.9.41) |
| Sampler | Sample / Mode / Seq Trig Dly |
| MIDI Note | MIDI Ch / Key / Scale / Mode / Seq Trig Dly |
| Control Change | MIDI Ch / CC1〜4 No |
| Program Change | MIDI Ch / Bank No / Pgm No / Seq Trig Dly |
| Particulizer | Pitch / Sync / Stereo Width |
| Filter | Env Amt / Env Attack / Env Release / Env Smooth (v1.9.35) |

- **Shift + Track** で Common 編集画面を開く (もう一度で閉じる)。
  **Delete + K1〜7 でそのパラメータを初期値へ戻せる** (Morph 画面と同じ操作。
  Delete は Common 画面を閉じない)。
  **他のどのボタン・パッドを押しても閉じる** (そのボタン自体の動作はしない)。
  **例外 (v1.9.33、ユーザー指示): Edit Mode の開始・終了パッドを押すと、閉じてそのまま その行・その端点の Morph Edit を開く**
  (以前は 1 回目で閉じるだけで、もう 1 回押す必要があった)。Delete / Copy / Shift / Session を押している間は従来どおり閉じるだけ
  (Delete + 開始パッド = 行のクリア を Common 画面から誤って起こさないため)。Patch Mode では従来どおり
  Track も同様に「閉じるだけ」: 押した時点で閉じ、離してもミュートしない
  (以前は Track だけ通常処理へ流していたため、離した時点でミュートがかかった)。
  Common 画面中はミュートや開始〜終了の範囲選択はできない (Morph 画面でのみ)
- Common 画面では K1〜 が「Common パラメータの並び順」に対応する
- 画面レイアウトは Morph 画面と同じ (`P**` + AMT ゲージ)。2段目にタイトル:
  `Morph Edit (Start)` / `Morph Edit (End)` / `Common Param Edit`。
  Morph 画面は Common 化で最大 6行になったので、タイトル行 (y=8) を入れても
  行を y=16 から 8 刻みで並べれば最下行の下端が 62 で収まる
- **EDIT 画面 (Start/End) からは Common が消え**、K1〜 は残りのパラメータの並び順に対応する
  (例: Shimmer の EDIT は Time / Shimmer / Damp / Tone / Mix / OutGain の 6行)
- 保存形式は `c key value` の1値 (モーフィングするものは従来どおり `p key start end`)。
  旧ファイルで Common が `p` で書かれていても読め、start を採用して自動変換する
- FX 割り当て時の初期値も、Common は load_preset の start を採用する
- 実装: `sfx_param_desc_t.common` フラグ。ホストは Common を `start_val` からそのまま渡す

### パッチ無効時の余韻

パッチを無効にした(パンチインの指を離した)とき、行の種類で挙動が違う。

| 行の種類 | 無効化したとき |
|---|---|
| **Insert (即時系)** Filter / BitCrush / Saturator など | 即座にバイパス(原音へ) |
| **Insert (空間系)** Delay / Reverb / Shimmer / Tape Echo の Insert版 | **入力を 0 にして、溜まった余韻を鳴らし切る** |
| **Send** | **送りを 0 にして、溜まった余韻を鳴らし切る** |
| **OSC** (Dub Siren など Sound Generator) | ゲートOFF → **Decay で減衰しながら鳴り続ける**。後ろの Insert を通したまま (v1.9.37、下記) |

余韻を残す行の出力は `tailL/tailR` に別途集め、素通し側の信号を
「原音 + 余韻」にすることで実現している。
空間系 Insert は `subfx_class_t.has_tail` で区別する。内部に Mix を持つので、
入力を 0 にすれば wet 成分だけが出て、そのまま余韻になる。
別のパッチを選ぶと従来どおりフェードで切り替わる。

**OSC の余韻は後ろの Insert を通したまま鳴らす (v1.9.37、ユーザー指示)**。
以前は OSC 行の生の出力を余韻として素通し側へ足していたので、OSC の後ろの Filter などは離した瞬間に外れ、
余韻は Filter を通らない音で鳴っていた (ノコギリ波の角が急に戻り、離した瞬間の 2 次差分のピークが押している間の 284 倍)。
- **OSC 由来のチェーン** (`derived[]`): OSC (カテゴリ OSC) の行と、その出力を入力に受ける行 (Insert の連なり)。
  パッチ無効中は OSC 行へ入る外部入力が 5ms で 0 に絞られるので、チェーンを流れるのは OSC の余韻だけ
- チェーンの最後の出力 (`derL/R`) はクロスフェードせず常にそのまま出す (有効中は FX の音の一部、無効中は余韻を FX に通した音)。
  残りの FX の音は従来どおり `g_fx`、原音と他の余韻は `g_dry`。OSC 行の生の出力は `tailL/R` に入れない (二重になるため)
- 外部入力は離した瞬間に素通しへ戻る (OSC より前の Insert も、外部入力しか通らないので即座に外れる)
- チェーン内の空間系 Insert (Delay 等) は入力を絞らず、余韻を受け続ける (余韻のエコーが鳴る。ユーザー決定 2-A)
- **チェーン内の Trigger 系** ("trigger" パラメータを持つ Insert = Roll / BeatRepeat / Reverse / TapeStop / Warp / RhythmicGate) は、
  パッチ無効中は **5ms で素通しへ寄せる** (ユーザー決定 1-B。解除で演奏状態が戻り、TapeStop がもう一度止まり始めるなど故障に見えるため)。
  OutGain は掛かったまま
- 対象: Punch-In で離す / Toggle で OFF / シーケンスの空ステップ (パッチの有効・無効で決まるので全部同じ。4-A)。別のパッチへの切替は従来どおり 3ms で切り替わる
- 「無音になったら」の判定 (3-A) は、1-B で Trigger 系を即座に止めるので不要になった (FX は常に動いているので、余韻が消えれば自然に無音)
- 実測 (テスト、DubSiren ノコギリ波 + Filter LP 427Hz、外部入力 200Hz / 5kHz): 余韻の明るさ (1 次差分のエネルギー比)
  -13.0dB (Filter なしと同じ) → -27.5dB (押している間と同じ)。外部入力 5kHz は押している間 -58.1dB、離した 10ms 後から -15.3dB (元と同じ)。
  Roll / TapeStop の後ろ: 離した 20〜500ms の余韻と「OSC だけ」の差 -300 / -44.9dB (= 素通し)。Delay 500ms: 離した 550〜750ms 後 -54.8dB → -17.0dB (余韻のエコー)。
  離した前後の 2 次差分のピーク / 押している間: Filter 283.59 → 1.04、Delay 1.23 → 1.05。押したときは 1.28 / 0.50

**注意する構成**: 空間系 Insert の後段に即時系 Insert をインサートしている場合
(例: Delay → Filter)、無効化時は後段が即バイパスされるため、
Delay の余韻は Filter を通らずそのまま出る。余韻自体は残る。

---

## パッチ

32個。**変更は自動保存**される(編集解除時 / FX確定時 / パッチ切替時 / 終了時)。

### 有効/無効と選択の挙動

PATCH MODE中に **Back** で切り替える (v1.0。それ以前は左右カーソル → Mute と移ってきた)。
状態は画面の `Behaviour:` と Session&Note ボタンの LED (Toggle = 点灯 / Punch-In = 点滅) に表示される。

| 挙動 | 内容 |
|---|---|
| **TOGGLE** (既定) | パッドでパッチを選択。**選択中のパッドをもう一度押すと解除**され、外部入力の素通しになる |
| **PUNCH IN** | 通常は全パッチ未選択(素通し)。**パッドを押している間だけ**そのパッチが有効になる |

### モードは Play と Rec の組み合わせで決まる

| 走行 | Rec | Behaviour | 画面表示 | STEPボタンの働き |
|---|---|---|---|---|
| 走行中 | ON | — | **Step Rec** | ゲート編集 (Step+パッド / 単押しで消去 / A+Bで伸長) |
| 走行中 | OFF | — | Toggle / Punch-In | ゲート編集 |
| 停止中 | — | **Punch-In** | **Punch-In (Audit)** | **押している間だけそのシーケンスを走らせる**(離すと即停止) |
| 停止中 | — | Toggle | Toggle | ゲート編集 |

パターン切替は常に **Shift + STEP**。

Audition可能な状態(停止中 & Punch-In)では、STEP LEDがパターン一覧表示になる:
**未作成 = 消灯 / 作成済み = 点灯 / 再生中 = 点滅**。

**Audition中は、走行位置で鳴っているパッチのパッドが 25ms ごとに on/off する高速点滅**になり、
シーケンスのどこを再生中かを示す。離すとシーケンスが切り替えたパッチのままにせず、
**Audition前に選んでいたパッチへ戻る**(有効化はせず素通しのまま)。

- **複数のSTEPを押した場合**は押下スタックで管理する。最後に押したパターンが
  先頭から鳴り、離すとその直前に押していたパターンを**先頭から再生し直す**
- **Copy を押しながら STEP → STEP** でパターンを複製できる(PATCH MODE のパッチ複製と同じ操作)
Shift/Undo押下中も同じ表示(切替・1周再生の対象を選ぶため)。

**Rec を押しながら Play で `Punch-In Rec`。** 弾いた操作がそのままシーケンスへ記録される。
走行中/停止中どちらから入っても良い。解除は**Playで停止**するか**Rec単押し**。
この間は Rec ボタンが**赤点滅**する(Step Rec のときは点灯)。

Audition中は**MIDIクロックを送出しない**。短いStart/Stopが連発されると
外部機器が混乱するため。



録音の可否とパッドの効き方が別々に決まると分かりにくいので、一本化してある。
どちらの場合も、パッドを押している間は手動がシーケンスより優先され、
離すとシーケンスの制御に戻る。押したパッチは編集対象としても固定されるので、
鳴っているパッチが切り替わっても画面と編集内容は動かない。

**走行中は「何も仕込まれていないステップ = 素通し」を徹底する。** パターンが空でも
例外にしない。以前は「空パターンなら手動を邪魔しない」としていたが、その場合 TOGGLE で
選んだFXが走行中ずっと鳴り続けてしまう(v0.40の不具合)。

無効時はFX自体は回し続けたまま出力だけを10msでクロスフェードして素通しに切り替える
(テイルの整合を保ち、クリックノイズを防ぐため)。

**PATCH MODE を抜けると自動的に TOGGLE に戻る**が、**パッチは自動でONにしない**。
OFFにしたFXが勝手に鳴り出すのは事故のもとなので、有効化は明示的なパッド操作に委ねている。

### 切替のレイテンシ

リズム系FXはパッチを選んだ瞬間に効き始める必要があるため、切替経路を短くしてある。

- 変更のないパッチからの切替では**保存のファイルI/Oを行わない**
- 素通し中(bypass)は**フェードせず即座に差し替える**
- フェードは3ms。swap直後に同ブロック内でパラメータを反映し、トリガーが1ブロック遅れないようにする

### パッチ切替の遷移ディレイ (v1.9.32 で削除)

v1.9.31 までは、**パッドの手動操作でパッチを切り替えると** (`request_patch_switch`。シーケンスの切替は対象外)、
切替の瞬間の FX Amount が 12.5% を超えていれば、最終ミックスに 350ms 固定・フィードバック 0.35 のディレイを足していた
(`tdly_process`。wet 0.30 → 時定数 0.6 秒で減衰、約 3.4 秒で 0)。ディレイには FX 側のミックスが常に流れ込んでいたので、
切替直後の繰り返しは**直前のパッチの音**だった。FX 側だけに掛かるため素通し中は聞こえないが、素通しのまま切り替えても
wet は立ったので、3 秒以内に ON にすると聞こえた。Tape Stop や Rhythmic Gate が作る無音の瞬間に浮き出て、
「余韻を残すエコー」として報告された。README にもほぼ記載の無い初期の機能だった。
ユーザー指示で**全 FX に掛ける機能としては削除**し、Tape Stop の **Release Echo** (Common、既定 Off) として作り直した (上記「各FXの補足」)。
実測 (テスト、音の出るパッチ → 音量 0 のパッチへパッドで切替、FX Amount 100%): 切替 50ms〜3 秒後の出力 RMS 604.8 / ピーク 3280 → 0 / 0。

---

## ヘルプ画面 (v0.99 で画面ごとに分割)

**Mute でどの画面からでも開ける。内容は開いた画面に応じて差し替わる** (`helpKind()`)。
**ヘルプ表示中に左右カーソルで言語を切り替える** (左 = English / 右 = 日本語、既定は日本語)。
切り替えてもヘルプは閉じない。

| 画面 | 内容 | 行数 |
|---|---|---|
| Edit Mode / メイン | ノブ・Track・テンポ操作、各画面への行き方 | 19 |
| FX Select | 選び方、リストの並び、確定 | 12 |
| Morph Edit (Start/End) | K1〜7 の編集、端点の意味、Delete で初期値 | 14 |
| Common Param Edit | 単一値であること、FX Focus の説明 | 15 |
| Patch Mode (停止中) | パッチ操作、シーケンサーの打ち込み | 22 |
| Patch Mode (再生中) | 3 モード (Rec off / Step Rec / Punch-In Rec) ごとの操作 | 24 |
| System Settings (v1.10.0) | ジョグでの操作、File (Patch Bank)、名前の入力、Audio / MIDI / Sequencer の各項目 | 18 |

各表は「その画面でできる操作」+ **「他の画面への行き方」** で締める。
1 行は 21 文字まで (128px / 6px)。全表がこの幅に収まっていることを確認済み。

画像は **画面 × 言語 で 14 枚** (v1.10.0 で System Settings を追加)。`help_<画面>_<en|ja>.png` (128px 幅の縦長 2 値 PNG、黒背景・白文字) を
モジュールフォルダの **`img/`** へ置き (`ui.js` の `HELP_DIR`)、**高さを `ui.js` の `HELP_IMG` に書く**
(画像から高さを取れないため。差し替えたら必ず更新すること。v1.9.49 時点で `main` 1624/1540、`fxsel` 520/532、
`morph` 748/712、`common` 1708/1612、`patch` 2008/2020、`playing` 1468/1480 の順に en/ja)。
画像が無ければテキスト版 (`HELP_MAIN` などの配列) へ落ちる。差し替えにビルドは不要。
日本語ビットマップフォントの制約 (英字4px / 日本語8px、1行=日本語16文字) は `docs/HELP_JA.md` の原稿に反映済み。

スクロール: ジョグ 1 ノッチ = 8 ドット / K1〜7 1 ノッチ = 1 ドット (加速あり) / Up・Down = 8 ドット
(押しっぱなしで連続、最初 400ms 待ってから)。**K8 はヘルプ中も FX Amount のまま**。
Up/Down・左右・ジョグ・K1〜8・Mute 以外のボタンを押すとヘルプが閉じる (そのボタンの動作は行わない)。
スクロール位置は閉じても保持し、再び開くと続きから読める (起動時は先頭)。
描画は `draw_image()` の y をずらすだけで、画面外は自動でクリップされる。
ヘルプ表示中は常に再描画する (しないとスクロールしても画面が更新されない)。
DSP 側の `help_max_scroll` は 100000 まで受け付ける (以前は 2000 で弾いていて画像版がスクロールできなかった)。

**スクロールバー (v1.9.40、ユーザー仕様)**: 画像版のヘルプを開いている間は常に、画面の右端 **x=127 に幅 1・高さ 8 ドットの白いバー**
(v1.9.41 で 3 → 8) だけを描き (レールなし)、いま見ている位置を示す (`drawHelpScrollbar()`)。位置は `y = round(help_scroll / help_max_scroll × 56)`
で、一番上 y=0〜7、一番下 y=56〜63。テキスト版 (画像が無いとき) には出さない。

- 本文・ヘッダのインクは **x=125 まで**にする (x=126 が 1 ドットの隙間)。`render_help.py` が x=126 以降にかかる行と
  ヘッダを OVERFLOW として止める (v1.9.39 までは x=127 まで許していたが、実際の最大は全 12 枚で x=125 だった)
- 実測 (harness): 12 枚 × 5 位置 = 60 通りで x=127 / 1×8 / 先頭 y=0 / 末尾 y=56 / 中央 y=28。下限を超えても y=56。
  ジョグ 1 ノッチ (8 ドット) で動くのは画像の短い FX Select / Morph Edit (y=1) だけで、長い画面は 3〜4 ノッチで 1 ドット

**【v1.0 でボタンを入れ替えた】** ヘルプの開閉は **Mute**、
PATCH MODE の Behaviour 切替は **Back**。
ヘルプ表示中は Mute が点滅する (以前は Back)。

画面ごとに行数が違うので、**スクロール下限が縮んだらスクロール位置も詰める**
(長い画面から短い画面へ移ったとき、何も無い領域が出ないように)。

## スプラッシュ画面

起動直後に `splash.png` を **2秒表示** (`ui.js` の `SPLASH_MS = 2000`) してから Patch Mode 画面へ移る。

- 画像は `.../freakytweaker/img/splash.png` (`ui.js` の `SPLASH_PATH`。v1.8.7 で直下から `img/` へ移動)
- **128x64px の2値PNG**。明るいピクセルが点灯するので、背景を黒・文字を白にする
- `draw_image()` が使えない環境や画像が無い場合は自動的に飛ばすので、
  同梱しなくても動作に影響しない
- 差し替えるときは `img/splash.png` を置き換えるだけ。ビルドし直す必要はない

## データの保存形式

```
<module_dir>/
├── patches/01.txt … 32.txt     32パッチ (1パッチ1ファイル)
└── sequences/01.txt … 16.txt   16シーケンス (1シーケンス1ファイル)
```

**1ファイル1パッチ**にしてあるので、他の人と個別に共有できる。
1つ編集したときの書き込み量も小さい。読み書きは起動時と編集確定時だけで、
オーディオ処理とは無関係なのでパフォーマンスに影響しない。

### 値は key で保存する

```
row 0
  fx filter
  range 0 7
  p cutoff 0.250000 0.750000
  p reso 0.000000 0.000000
```

パラメータは**スロット番号ではなく `key`** で書く。これにより:

- **パラメータの並びを変えても値が追従する**
- **表示名(`name`)を自由に変えられる**(保存には使わないため)
- FXからパラメータが減っても、**知らない key は読み飛ばす**ので壊れない

以前はスロット順に並べたバイナリだったため、InGain の削除・移動で
既存パッチが別の意味になってしまった。同じ事故を防ぐための形式。

旧 `patches.dat` / `sequences.dat` があれば、初回起動時に読み込んで
新形式へ自動移行する。

## LED表示

**選択中のパッドは、鳴っているかどうかで見え方が変わる** (v1.4.5):

| 状態 | 見え方 |
|---|---|
| ON (鳴っている) | 点灯 ⇄ 消灯 (従来の点滅) |
| 選択されているが OFF | **「元の色 ⇄ 白」を 8 段階で揺らす** (点滅の **4 倍**の長さ = 1 周期 1 秒) |

揺らぎをゆっくりにしているのは、8 段階あるぶん 1 段階が短くなりすぎて
階調が見えないまま通り過ぎてしまうため (v1.4.8)。
1 秒で往復するので 1 段階あたり約 62ms。

走行中はどちらも点滅していて見分けが付かなかった。

**なぜ「暗くする」ではなく「白へ寄せる」のか。**
パレットの 128 色は明度の階段として並んでいない。特に**暗部は色数が少なく間隔が粗い**ので、
RGB を一律に 0.7 倍・0.5 倍…としても最近傍が同じ index に潰れる
(赤は 2 段階しか取れなかった)。明るい側はパステル調が豊富なので、
白へ寄せる方向なら全色で 8 段階が確保できる。

`fxm_shade_ramp()` は「線の近くに**実在する**パレット色」を集め、
知覚輝度の順に並べてから等間隔に拾う。掛け算で狙って最近傍を取る方式より確実。

**色調優先の OKLCH 方式** (v1.5.1)。文献 (CSS Color 4 / Ottosson の Oklab) に倣い、
**色相を固定して明度だけ動かす**。これが色調の変化を最も抑える定石。

- 元の色を Oklab へ変換し、色相角 h と彩度 C を取る
- 白へ向かう各段で「明度 L を上げ、彩度 C を線形に 0 へ落とす」目標色を作る
  (黒へ向かうカーソルでは彩度を保つ。暗い色は彩度が高くても色相が保たれる)
- 各目標色に **Oklab 距離が最小**のパレット色を取る。距離が 0.12 を超えたら
  その段は捨てる (無理に遠い色を拾うと色相が変わって見える)
- 取れた色が 8 に満たなければ、均等に引き伸ばして配る (4 色なら各 2 回)

結果 (最大の色相ブレ / 段階数):

| 色 | RGB 方式 (v1.5) | **OKLCH 方式** |
|---|---|---|
| 赤 | 16° / 8 | **14° / 5** |
| 黄 | 21° / 8 | **6° / 4** |
| 橙 | 29° / 7 | **6° / 3** |
| 水色 | 16° / 6 | 16° / 3 |
| 紫 | 4° / 4 | 16° / 4 |
| 緑 | 35° / 8 | 34° / 4 |
| 青 | 30° / 8 | 27° / 8 |

段階数は減るが、色は変わって見えない。緑・青が 30° 前後なのは、
パレット内でその色相の色が飛び飛びにしか無いため (アルゴリズムでは超えられない)。

v1.5.2 で「暗い側も使って段階数を稼ぐ」方式 (8 段階) を試したが、
色相ブレが戻って高速点滅に見える色が出たため、v1.5.3 でこちらへ戻した。

**FX Amount カーソルも 8 段階** (v1.4.6。以前は 4 段階の量子化だった)。
同じ `fxm_shade_ramp()` を「その色 → 暗い」方向で使う。
毎フレーム呼ばれるので結果をキャッシュしている
(1 回 2.2us、LED 描画 1 回ぶんで 6.6us。60Hz でも負荷 0.04%)。


### パッド (デフォルト / EDIT画面)

- **開始位置** = 青 (#0000FF)、**終了位置** = 赤 (#FF0000)
- 間はグラデーション(**減光表示**)
- 範囲外は消灯
- 編集中のエンドポイントは点滅

### FX Amount カーソル

**FX Amountノブをタッチしている間だけ**、ノブ位置に対応するパッドが点灯する
(デフォルト画面と編集画面のみ)。

- 範囲内 … その位置の色 / 範囲外 … 白
- 隣接する2列に明るさを配分し、**8段階** (`fxm_shade_ramp()` の「その色 → 暗い」方向、v1.4.6。以前は4段階) に量子化して滑らかに動かす
- ノブを離すと約225msかけて**フェードアウト**

### パッド (SHIFT中 / PATCH MODE)

- 変更を加えたパッチ: そのパッチの色で点灯
- 点滅は「今どのパッチを編集しているか」を示す。
  シーケンス走行中は鳴っているパッチが目まぐるしく変わるので、
  **選んだパッチ(view_patch)を点滅させ続ける**。
  そうしないと「シーケンスを鳴らしながらパラメータを編集する」ときに
  どれを編集中か分からなくなる。停止中は有効なパッチだけを点滅させる
- 初期状態のまま: 消灯
- **初めて編集したときの色は、編集済みの他パッチと被らない色を自動で選ぶ** (v1.9.0。`fxm_pick_distinct_color()`)。
  以前は HSV の色相を乱数で決めていたが、パッドに出るのは最近傍のパレット色で、彩度の高い色相環 360° が
  実際には **17 色**にしか分かれない (しかも幅が不均等)。8 パッチ作ると 89% の確率で同じ色が出ていた (実測)。
  新方式は候補を「明るく彩度のあるパレット色そのもの」にし、各候補について編集済みパッチの表示色との
  **Oklab 距離 (明度差は半分に割り引く) の最小値**を求め、それが最大の候補 = どの色からも一番遠い色を選ぶ。
  最良の 85% 以上の候補が複数あれば乱数で選ぶので、毎回同じ並びにはならない。
  候補は 3 群: 鮮やか → (それで距離 0.10 を確保できなくなったら) 淡い色 → (ほぼ同色しか残らなくなったら) やや暗い色。
  実測 (2000 回の試行): 同じ表示色のペアができる確率は 8 パッチで 89.4% → 0%、16 パッチで 100% → 0%、
  32 パッチ全部でも 0%。最も近い 2 色の距離は 8 パッチで 0.005 → 0.125、16 パッチで 0.000 → 0.075
  (参考: 赤 1 と橙 8 = 0.22、橙 8 と黄 7 = 0.04、緑 10 と 13 = 0.03)。
  比べる相手は `modified` のパッチだけ (未編集は消灯なので)。保存するのは選んだパレット色の RGB で、
  後から R/G/B を手で変えられるのは従来どおり。既存パッチの色は変えない
- PATCH MODE中にパッドを押したままエンコーダ2/3/4でR/G/Bを調整(離すと保存)。Shift 併用で 1 刻み

### ボタン

- **トラックボタン**: 点灯=有効 / 消灯=ミュート
- **エンコーダLED (CC71-78)**: 編集中のみ、パラメータ値に応じた輝度で白色点灯。
  値が最小でも消灯せず暗点灯し、最大で最大輝度。対応するパラメータが無いエンコーダは消灯
- **Session&Note LED**: PATCH MODE (ラッチ) 中に点灯 (Toggle) / 点滅 (Punch-In)。それ以外は消灯
  (以前は Shift を点滅させていたが、PATCH MODE への遷移が Session&Note なので揃えた)
- **Mute LED**: ヘルプ表示中は点滅
- **Play LED**: シーケンサ走行中は赤点灯 / **Rec LED**: Step Rec = 点灯、Punch-In Rec・録音待機 = 赤点滅
- **Loop LED**: 未録音 = 点灯 / 予約中 = 200ms 点滅 / 録音中 = 80ms 点滅 / 録音済み = 400ms 点滅

---

## BPM / 同期

> **外部機器の MIDI クロックに合わせるには (v1.9.13 で実機確認済み)**: Move の設定で MIDI Clock In を有効にして
> Move を外部機器に同期させ、Move が走っている間にこのモジュールの Play を押す。Move の次の小節の頭から走り出し、
> 以後は Move の小節に位相を合わせ続ける (「Move 再生中の Play は Move の次の小節の頭から」参照)。
> モジュールが MIDI クロックを直接受け取ることはできない (FX モードでは realtime メッセージが DSP に届かない)。

外部MIDIクロック受信中はそれに追従する(画面に `SYNC 128.0`)。受信していないときは
内部BPM(`int 120.0`)か、オートBPM(`auto 128.0`)を使う。

### オートBPMカウンター (v1.2 で全面的に作り直した)

**入力音からテンポを自動検出する。** メインエンコーダの長押しで切り替える。
探索範囲は **98〜195 BPM**。まず 0.5 刻みで探し、そのあと拍ごとの山の時刻から **0.1 BPM 単位**まで精密化する (v1.9.19)。

> **【v1.9.19 の修正】**
> - **Line In の音を聞いていなかった**: 解析 (`fxm_autobpm_process`) が Line In を混ぜる処理より前にあり、
>   Line In につないだ外部の音では検出できず、auto にしても初期 BPM のまま動かなかった。
>   Line In を混ぜた後 (Looper の前) へ移した。Move 本体の音と Line In の両方を聞く
> - **0.1 BPM まで合うようにした**: 0.5 刻みの探索 + 10ms の格子のため、最大 0.5 ずれていた (128 → 127.5、140 → 139.5)。
>   粗い答えで拍の位置を決め、各拍の近くの山の時刻を「前後 3 ホップの強さの重心 + ホップ内の重心」で 10ms より細かく求め、
>   拍番号との直線の傾きから 1 拍の長さを出す (外れた拍は取り除く)。山の位置は長期平均で割る前の強さ (`hist_raw`) で求める
>   (割った後の値は馴染むまで 8 で頭打ちになり、山が潰れて速めに出た)。探す範囲が履歴の端で切れる拍は使わない。
>   表示は直近 3 回の精密な答えの平均を 0.1 に丸める
> - 実測 (合成キック 14 テンポ × 4 種の素材): 表示が正しい 0.1 の値になった割合 18/56 → **56/56**、最大誤差 0.5 → 0.0 BPM。
>   確定後の表示の変化 2 回 → 0 回。人の演奏のような ±3 / ±8ms の揺れ 0/10 → 10/10。
>   テンポ変更 (128 → 174) への追従 6 秒 → 7 秒、ブレイク・無音・正弦波・ノイズの扱いは同じ。処理負荷はほぼ同じ

1. **オンセット検出**: 6 帯域に分けて包絡の「増加分」を合計する (spectral flux の簡易版)。
   全帯域を見るので、キックだけでなくスネアやハットの立ち上がりも拾う。
   **旧実装は 150-300Hz のバンドパスだけ**で、その帯域にキックが無い曲では
   何も検出できなかった
2. **しきい値は相対値**。Effective Gate と同じ考え方で、長期の移動平均に対する
   超過分を使う。固定しきい値だと静かな曲で無反応・大きい曲で誤検出だらけになる
3. **テンポは自己相関で決める**。オンセットの強さを 10ms 刻みで 8 秒ぶん並べ、
   各テンポ候補で「拍の位置に山が来ているか」を採点し、最大のものを採る。位相は総当たり。
   間隔を 1 つずつ見て平均する旧方式は、1 発の誤検出で崩れて安定しなかった
4. **安定重視**: 1 秒ごとに採点し直し、**同じ答えが 3 回続いたときだけ**表示を更新する

**平坦な入力では採点しない。** オンセットが無いと履歴が平坦になり、
どのテンポでも同じ点になって探索範囲の下端 (98) が選ばれてしまう。
「山がどれだけ立っているか」(最大値と平均の比) を見て、平坦なら諦める。

合成したリズム (20 秒) での実測:

| 条件 | 結果 |
|---|---|
| 100 / 120 / 128 / 140 / 150 / 174 / 190 BPM | 全て誤差 1 BPM 未満 |
| kick のみ / +hat / +subbass / +snare | 4 パターンとも同じ精度 |
| 音量 64 倍差 | 同じ答え (127.5) |
| 検出までの時間 | 約 4 秒 |
| 曲の変わり目 (128 → 174) | 約 7 秒で追従 |
| 無音・正弦波の持続音・ノイズ | 検出しない (0) |

ブレイク中はオンセットが止まるので、直前の BPM が保持される。

サブベースが鳴り続けている曲での実測(128BPM):

```
サブベース無し      検出 128.0  初回表示まで 0.94秒
サブベース大 (0.6)  検出 128.0  初回表示まで 0.20秒
サブベース特大(0.9) 検出 127.6  初回表示まで 0.20秒
```

**auto中にエンコーダを回すと、そのとき出ているテンポを引き継いで int へ切り替わる。**
引き継がないと回した瞬間に前回のint値へ飛んでしまうため。

`Sync` パラメータを持つFXや、Rate/Interval が拍指定のFXはこのBPMに同期する。

拍長の一覧 (短い順)。v1.9.20 からは **Triplet (Common) で 2 本の一覧を切り替える**
(`sfx_div_straight_*` / `sfx_div_triplet_*`、`subfx_registry.c`):

```
Triplet OFF (12): 1/128, 1/64, 1/32, 1/16, 1/8, 1/8D, 1/4, 1/2, 1bar, 2bar, 4bar, 8bar
Triplet ON  (8):  1/24, 1/12, 1/6, 1/3, 2/3, 4/3, 8/3, 12/3
```

ノブを右に回すほど長くなる。1 ノッチ = 1 段 (`step_count`)。三連符の名前は「1 小節の何分の 1 か」の分数
(1/12 = 8 分 3 連、1/6 = 4 分 3 連、4/3 = 2 拍 3 連 × 4 = 1 小節 1/3 拍余り…)。`1/8D` (付点 8 分) は OFF 側の 1/8 と 1/4 の間に残す。
Rhythmic Gate は OFF 側を 1/32 以上 (10 段)、Noise Generator は 1/64 以上 (11 段) に制限 (ON 側は 8 段のまま)。

**旧テーブル (`sfx_division_quarters`、18 段・三連符混在) は BeatRepeat の Interval / TapeStop / PitchShifter の LFO Rate が引き続き使う**:

```
1/128, 1/96, 1/64, 1/48, 1/32, 1/16T, 1/16, 1/8T, 1/8, 1/4T, 1/8D,
1/4, 1/2T, 1/2, 1bar, 2bar, 4bar, 8bar
```

1/48 と 1/32T、1/96 と 1/64T は同じ長さなので、重複しないよう短い側は分数表記に統一している。

### パラメータ名は「N:」込みで 12 文字まで (v1.9.8)。値が短い画面では 14 文字 (v1.9.32)

EDIT / Common 画面の 1 行は `2:Bend(Rise)` のように **"ノブ番号 + : + 名前"**。1 文字 6px で、値の列は既定 x=72
(名前 11 文字ぶん)。12 文字の名前が 1 つでもあるときだけ値の列を x=74 へ寄せて 12 文字入れる (`drawEdit` の `VALUE_X`)。
`Bend(Rise)` を足したとき、閉じ括弧が切れて `Bend(Rise` と表示されたため。
値側は 128-74 = 54px = 9 文字ぶん残るので、最長の値 (`+1200ct` = 7 文字) でも収まる。
UI スモークテストは `print()` が 129px を超えたらその場で失敗するので、はみ出しは検出される
(シナリオ `common_longname`)。**FX の表示名は 10 文字以内**という `subfx.h` の規約はそのまま。
v1.9.32: その画面の値の最長 × 6px が右端に収まるときだけ、名前を 14 文字まで広げる (`4:Release Echo`。
値の最長 7 文字なら値の列は x=86)。シナリオ `common_relecho_name` で切れず値と重ならないことを確かめている。

### FX Amount の解像度

内部値は float なので段階数の制限は無い。刻み幅は `ui.js` 冒頭の定数で決まる。

```js
const AMOUNT_STEPS = 1016;  // 127 = v0.7相当 / 254 / 508 / 1016 と半分ずつ遅くなる
const PARAM_STEPS  = 200;
```

刻み幅 = `delta × 加速 ÷ steps`。加速は直前のティックからの間隔で 6x / 3x / 1.5x / 1x
(Shift併用で0.25x。**ノブ8 (FX Amount) は v1.9.38 から対象外**で、Shift + ノブ8 は何もしない)。値を大きくするほど端まで回すのに必要な回転量が増える(DSPは32–8192を受付)。

外部MIDI CCからの制御は仕様上128段階。

パラメータ単位で分解能を変えることもできる(`sfx_param_desc_t.knob_steps`)。
例: Gate の Thresh は 60dB を 600分割して 0.1dB刻み。

---

## ビルドとインストール

### ビルド

Move本体にコンパイラは無いので、**Mac/PC側でクロスコンパイル**する。ターゲットは aarch64。

```sh
# ロジックテストのみ (Docker不要、gccがあれば動く)
./scripts/build.sh test

# Move向けビルド (Docker)
docker run --rm --platform linux/amd64 -v "${PWD}:/work" -w /work debian:bookworm \
  sh -c "apt-get update && apt-get install -y gcc-aarch64-linux-gnu file && \
         CROSS_PREFIX=aarch64-linux-gnu- ./scripts/build.sh && file dist/freakytweaker/dsp.so"
```

`dist/freakytweaker/` に `dsp.so` / `module.json` / `ui.js` と `img/` (splash.png + help_*.png) が出力される。
`file` の出力が **ARM aarch64** であることを必ず確認する。

**`dsp.so` には実行権限が必要**(`dlopen` が失敗する)。build.sh が `chmod +x` を
行っているが、転送方法によっては権限が落ちるので、デバイス側でも確認する。

### 転送

```sh
cd dist
tar -czf freakytweaker-module.tar.gz freakytweaker
tar -tzf freakytweaker-module.tar.gz     # 先頭が freakytweaker/ であること

scp freakytweaker-module.tar.gz ableton@move.local:/tmp/
ssh ableton@move.local "mkdir -p /data/UserData/schwung/modules/overtake && \
  tar xzf /tmp/freakytweaker-module.tar.gz -C /data/UserData/schwung/modules/overtake && \
  ls -la /data/UserData/schwung/modules/overtake/freakytweaker/"
```

`dist/freakytweaker` を直接 `scp -r` してもよい。
Windows からは `scripts/deploy.ps1 <配布tarball> [-Install]` で「展開 → ビルド → dist を tarball 化 →
(-Install で) scp」まで行える。起動時に `deploy.ps1 v<N>` とスクリプト自身のバージョンを表示するので、
挙動がおかしいときは古いスクリプトを実行していないかをまず確認する
(相対パスの tarball を一時フォルダへコピーして再実行する際にパス解決で失敗した件は v2 で解消済み)。

**deploy.ps1 v4 (v1.13.8)**: `freakytweaker\docs\*.pdf` (説明書などの PDF。tarball には入れていない) を、展開の前に一時フォルダへ退避して展開の後に戻す。
v3 まではインストールのたびに PDF が消えていた。

**deploy.ps1 v3 (v1.9.1)**: 展開前の掃除を「`freakytweaker\` をフォルダごと削除」から
「**フォルダ本体は残し、中身だけ削除**」に変えた。フォルダを別のプロセスが開いていると
(Claude デスクトップアプリの接続フォルダ、エクスプローラー、エディタなど)、v2 は中身を全部消した
あとで本体の削除に失敗し、**空のフォルダだけ残ってビルドが止まった** (v1.9.0 の配布時に実際に発生)。
v3 は消せない項目があっても止めず、件数と先頭 5 件を警告表示して進む (tar が上書きするので
ビルドには影響しない。`build.sh` はソースを明示的に列挙しており、古いファイルが残っても拾わない)。
検証 (Linux の pwsh 7.4.6 + ダミーの docker): 古いファイルは消える / 削除不能にしたファイル 1 件は
警告が出て処理続行 / フォルダの inode は前後で同一 (813183) / 終了コード 0。
Windows 実機でのロック状態そのものは再現できていない。

最後の `ls` で **dsp.so が存在し、実行権限が付いていること**を必ず確認してから起動する。
落ちていたら付け直す:

```sh
ssh ableton@move.local "chmod -R a+rwX /data/UserData/schwung/modules/overtake/freakytweaker"
```

### ui.js はコンパイル不要

`ui.js` はテキストなので、デバイス上で直接編集してモジュールを開き直すだけで反映される。
色や解像度の調整はこちらで試すのが速い。

```sh
ssh ableton@move.local
vi /data/UserData/schwung/modules/overtake/freakytweaker/ui.js
```

---


### リリース (Schwung のモジュールカタログ)

Schwung の FAQ の手順: リポジトリに `release.json` を置き、GitHub で Release を公開し、Schwung 本体リポジトリの
`module-catalog.json` にエントリを追加する PR を出す。

`release.json` (リポジトリ直下):

```json
{
  "version": "1.9.13",
  "download_url": "https://github.com/yebisu303/schwung-freaky-tweaker/releases/download/v1.9.13/freaky-tweaker-fx-module.tar.gz"
}
```

- **`version` は `module.json` の `version` と揃える**。`download_url` のタグ (`v1.9.13`) も同じ番号にする
- 添付ファイルは deploy.ps1 が作る `freaky-tweaker-fx-module.tar.gz` (中身は `freakytweaker/` フォルダ:
  `dsp.so` / `module.json` / `ui.js` / `img/` / `LICENSE` / `THIRD_PARTY_NOTICES.md`)。Release のタグ名は `v<version>`
- 新しい版を出すたびに `module.json` → `ui.js` の `MODULE_VERSION` → `release.json` の順に番号を上げ、
  同じ番号のタグで Release を作ってこのファイルを添付する
- カタログのエントリ例 (初回だけ PR で追加。`asset_name` は上の添付ファイル名):

```json
{
  "id": "freakytweaker",
  "name": "Freaky Tweaker",
  "description": "Dry + up to 3 FX rows morphed by a single FX Amount encoder, with a patch sequencer",
  "author": "Yebisu303",
  "component_type": "overtake",
  "github_repo": "yebisu303/schwung-freaky-tweaker",
  "default_branch": "main",
  "asset_name": "freaky-tweaker-fx-module.tar.gz"
}
```

## 開発者向けメモ

ここから先は実機デバッグで判明した仕様と、実装上の注意点。

### 配布物にはビルド成果物が必要

配布tarballには**ソースのみ**が入っている。デバイスに置くのは `scripts/build.sh` の
クロスビルド成果物 `dist/freakytweaker/` (= `module.json` + `ui.js` + **`dsp.so`**)。
ソースツリーをそのままコピーすると `dsp.so` が存在せず、ホストは
JSだけロードして「DSP無し」状態になる(画面は "ping:null" のまま)。

```sh
# デバイス側で必ず確認
ls -la /data/UserData/schwung/modules/*/freakytweaker/dsp.so
file    /data/UserData/schwung/modules/*/freakytweaker/dsp.so   # ARM向けであること
```


### マスターVolノブ (CC79) は使えない — 調査済み

`docs/API.md` には `claims_master_knob: true` で CC79 をモジュールに渡せると
書かれているが、**実機のovertakeでは使えない**。実機で検証済み
(FX Amount と Move の音量が同時に動く)。

- このフラグを解釈しているのは `src/host/module_manager.c`(standalone host runtime)と
  `src/schwung_host.c` だけで、**実機のovertakeを動かす `schwung_shim.c` には実装が無い**
  (`docs/MODULES.md` も「module_manager.c が parse するのは
  `claims_master_knob` / `raw_midi` / `raw_ui` のみ」と書いている)
- さらに shim は overtake mode 2 で **CC79 を明示的に素通しさせている**
  (Moveの音量オーバーレイを出すため)。`button_passthrough` は「素通しさせる」方向にしか
  効かないので、モジュール側から止める手段が無い

FX Amount は**エンコーダ8 (CC78)** を使う。将来 shim が `claims_master_knob` を
解釈するようになれば移行を検討する余地はあるが、現状は不可。

### 音の入り口 — end_of_chain と Line In

#### Move本体の音

`module.json` の `capabilities.end_of_chain` を宣言し、DSPを
**generator (`move_plugin_init_v2` / `render_block`) ではなく
FX (`move_audio_fx_init_v2` / `process_block`)** として実装している。

- generator方式だと `host->mapped_memory + audio_in_offset` から Line In しか読めず、
  **Move本体の音にはFXがかからない**
- `end_of_chain` を宣言した overtake FX は、shim が
  「Move の音 + ME バスを合成した最終ミックス」を `process_block` にin-placeで渡す
  (`schwung_shim.c` の `overtake_fx_eoc`)。Link Audio のルーティングは不要
- 参考実装: charlesvestal/schwung-performance-fx

#### 外部入力 (Line In) — System Settings の Line In (v1.9.31。既定は v1.11.0 から On、それまでは Off)

外部入力を取り込む道は 2 つある。**両方を同時に使うと同じ音が二重に入る (約 +5dB) ので、どちらか一方にする**。
(1) Move の Sampling 画面でモニターを On にする: 外部入力は Move 本体の音として
最終ミックスに入り、end_of_chain FX (本モジュール) に渡ってくるので、そのまま FX がかかる。このときは Line In を Off にする。
(2) **System Settings K2 (v1.9.42 までは K5) の Line In を On にすると、モジュールが入力メールボックスを
自前で読んで原音に足す** (v1.9.28 で削除し、v1.9.31 でユーザー指示により設定として戻した)。

- 合流の条件: `line_in_user` (System Settings、settings.txt の `line_in`、既定 1。v1.10.0 までは 0) **かつ** `line_in_ok`
  (ui.js が `host_line_in_connected()` を 1 秒ごとに読んで set_param `line_in_ok` で送る)。
  ケーブル未接続時の `audio_in` は内蔵マイクなので、On でも足さない (スピーカーとのフィードバック防止)
- 足す位置は Auto BPM の解析より前 (Line In の音でもテンポを検出できる) で、ゲインは 1.0 固定
  (v1.9.27 までの `line_in_gain` / `LINE_IN_ENABLED` / `LINE_IN_FORCE` は戻していない)。
  status の `line_in` は実際に足しているか (= `line_in_user && line_in_ok`)
- **モニター On と Line In On を両方にすると同じ音が 2 回入る** (下記の v1.9.27 までの問題そのもの)。Manual にも記載
- 実測 (テスト): 入力メールボックスに −12 dBFS の正弦波、Move 側は無音で、既定 (Off) → 無音、K5 On → ±0.00 dB、
  On でケーブル未検出 → 無音、Delete + K5 → Off に戻り無音、On を保存して再起動 → ±0.00 dB。
  Auto BPM は Line In の 128 / 140 BPM のキックを 128.0 / 140.0 と検出

- **【v1.9.27 まで】入力メールボックス (`audio_in`) を自前で読んで合流させていた**。Schwung では Line In は
  独立した sound generator モジュール (`modules/sound_generators/linein`) で、Signal Chain に組んで初めて
  ME バスに乗るため、「渡ってくるミックスには外部入力が含まれない」と考えたのが理由
- **実際には Move 本体のモニターで入ってくる**ので、合流させると同じ音が 2 回足されていた。
  実測 (ユーザーの実機録音、TR-909 を入力): 静かな区間で +5.1 dB (ほぼ全帯域で一様)、
  大きい区間は出口のソフトクリップで頭打ちになり +0.9 dB。全体の RMS で +2.0 dB
- **出口のクリップ (v1.9.30)**: 最後の float → int16 で、以前は全体に `tanh` を掛けていた。素通しの音でも大きいほど削れ、
  正弦波のピーク −6 / −3 / −1 dBFS で RMS −0.52 / −0.98 / −1.48 dB。大きく入ってくる Line In (TR-909) だけが
  モジュールを起動すると約 −2 dB 小さく聞こえた (ユーザーの実機)。**−1 dBFS までは素通し、その上だけを
  傾き 1 でつないで 0 dBFS へ漸近させる** `out_clip()` に変えた。実測: −24〜−1 dBFS で ±0.00 dB、0 dBFS で −0.06 dB。
  FX で 0 dBFS を超えた音は、以前より狭い範囲 (1 dB) で丸まるので、やや硬く聞こえる可能性がある (ユーザー了承済みで試験導入。戻すなら tanhf に)
- v1.9.28〜30 は合流ごと (ケーブル検出のポーリングも) 削除していた。v1.9.31 で上記の設定付きで戻した

#### エントリポイントの宣言

なお本家の `audio_fx_api_v2.h` には**エントリポイントの宣言が無い**。
宣言せずに呼ぶと暗黙宣言となり、戻り値がintに切り詰められてクラッシュするため、
vendorしたヘッダに `move_audio_fx_init_v2` の宣言を追記してある。

#### ロードされないとき (`ping:null`) の切り分け

画面が `ping:null` のままなら DSP がロードされていない。原因は次のいずれか。

1. **`dsp.so` に実行権限が無い** — `dlopen` は実行権限を要求する。最も起きやすい
2. **`dsp.so` が転送されていない** — 配布tarballはソースのみ。置くのはビルド成果物
3. **アーキテクチャ違い** — `file dsp.so` が ARM aarch64 であること
4. **ホストがFXモード非対応** — 古い Schwung の場合(下記フォールバック参照)

```sh
grep -i "Overtake DSP" <ログ>
#   "loaded FX from ..."                → FXモードでロード成功
#   "loaded generator from ..."         → generatorモードでロード成功
#   "no V2 generator or FX entry point" → シンボルが見つからない
#   "failed to load ...: <dlerror>"     → dlopen失敗 (権限/アーキ/未解決シンボル)
```

#### 古い Schwung 向けのフォールバック

`end_of_chain` と overtake のFXモードは `docs/MODULES.md` に記載が無い新しめの機能で、
**古い Schwung には存在しない**。その環境では dsp.so がロードされず、画面が
`ping:null` のままになる。

```sh
# 判別: このログが出ていなければ、FXモードに対応していない可能性が高い
grep -i "Overtake DSP" <ログ>
#   "loaded FX from ..."        → FXモードでロード成功
#   "loaded generator from ..." → generatorモードでロード成功
#   "no V2 generator or FX entry point" → シンボルが見つからない
#   "failed to load ...: <dlerror>"     → dlopen自体が失敗
```

回避策として generator モードでビルドできる。**ただし Line In しか処理できず、
Move本体の音にはFXがかからない。**

```sh
FXM_GENERATOR_MODE=1 CROSS_PREFIX=aarch64-linux-gnu- ./scripts/build.sh
```

### ABIに関する注意

`plugin_api_v2_t` は本体ヘッダ `src/host/plugin_api_v1.h` の定義と完全一致が必須。
特に `get_param` と `render_block` の**間に `get_error` がある**。v0.3以前は
これが欠落しておりABI不一致だった。現在は本体ヘッダを `dsp/host/` にvendorしている
(更新時は再コピーすること)。


### LEDの制御方法

#### トラックボタンLED

CC (40〜43) に値を書く方式 (`TRACK_LED_MODE = 0`、動作実績のある madeinspace/move-juno-controller と同じ経路)。
当初は `constants.mjs` の白色LED定数 `WhiteLedBright` (0x7C = 124) を使っていたが、
**トラックボタンは RGB LED で CC 値は「パレット番号」として扱われる**ため、
124 はパレットでは rgb(20,20,20) のほぼ黒になり、点灯しているのに暗く見えた。
現在は**パレットで最も明るい白 = 120 (255,255,255)** を使う:

```js
const TRACK_LED_ON  = 120;              // パレット 120 = 純白
const TRACK_LED_OFF = WhiteLedOff;      // ミュート時は消灯 (0)
```

(v0.9〜v0.13 で 126 / 120 / 1 が点かなかったのは、当時は送出経路の問題だった。
`ui.js` 冒頭のコメントには古い経緯が残っているので、定数の値の方を正とする。)

##### 色を付けたい場合 (TRACK_LED_MODE = 1)

Move実機はCCの直後にRGB sysexも送っており、色を付けること自体は可能:

```
1) CC <idx> = 122
2) F0 00 21 1D 01 01 3B 10 <idx> <r_lo> <r_hi> <g_lo> <g_hi> <b_lo> <b_hi> F7
```

各色は8bitを7bit x2に分割 (`lo = v & 0x7F`, `hi = v >> 7`)。実機のトラックカラーは
キャプチャから復元済みで、`TRACK_LIT_RGB` に既定値として入れてある
(43=青(53,99,252) / 42=マゼンタ(255,43,212) / 41=橙(201,59,0) / 40=黄(250,220,58))。

ただし**sysexは80バイトしかないMIDI_OUTを直接消費し、CC/NoteのLEDキューを
圧迫する**ため、既定では送らない(`TRACK_LED_MODE = 0`)。

#### sysexは1ティック1コマンドまで

sysexは `host_queue_led()` のレート制限キューを**通らない**。
`src/host/shadow_midi.c` の `shadow_inject_ui_midi_out()` は、ノート/CCのLEDだけを
キューへ回し、それ以外(sysexを含む)は **80バイト(20スロット)しかない MIDI_OUT 領域へ
直接書き込み、埋まった時点で break する**。

RGB LED 1個 = 6パケット = 24バイトなので、**4個まとめて送ると96バイトで確実に溢れ、
sysexがコマンド途中で切り捨てられる**。切れたsysexはハードウェアのパーサを壊すため、
点灯しないだけでなく表示ごと固まることがある(シム側にも
"interleaved sysex on the same cable corrupts the hardware's sysex parser" の警告がある)。

対策として ui.js は sysex を **1ティックにつき1コマンド**に制限し、パッドLEDの
一斉更新も1ティック8本までに絞っている。

調整用の定数 (`ui.js` 冒頭、**コンパイル不要**なのでデバイス上で直接編集できる):

```js
const TRACK_LED_MODE  = 0;      // 0 = CC のみ (推奨) / 1 = CC + RGB sysex / 2 = 無効
const TRACK_LIT_RGB   = [...];  // MODE=1 のときの色。Move 純正トラックカラー 4 色 (実機キャプチャより)
const TRACK_RGB_14BIT = false;  // 色の分割方法。実機は 8bit 分割 (キャプチャで確定)
const SHOW_LED_DEBUG  = false;  // フッタに mode / TRACK_LED_ON を表示
const SYSEX_CMDS_PER_TICK = 1;  // sysex は 1 ティック 1 コマンドまで
```

```sh
ssh ableton@move.local
vi /data/UserData/schwung/modules/overtake/freakytweaker/ui.js
```


Shadow UI は overtake 起動直後に**数ティックかけて全LEDをクリア**する
(`shadow_ui.js` の candidates に CC40–43 / CC49 / パッドが含まれる)。
起動時に一度だけ点灯を送るとこの掃引で消され、JS側キャッシュが「送信済み」と
覚えているため復帰しない。そのため ui.js は `LED_REFRESH_MS`(既定3000ms)ごとに
キャッシュを無効化して全LEDを送り直している。


### ui.js のスモークテスト

`ui.js` の関数定義漏れや undefined 参照は、実機では**「起動直後に落ちる」**という形でしか
現れない(ホストはJSの例外を検出するとovertakeを終了する)。原因の切り分けが難しいので、
`./scripts/build.sh test` が全画面状態を描画するスモークテストを自動実行する:

デフォルト / EDIT / EDIT+ノブタッチ / SHIFT / PATCH MODE / FX SELECT /
内部BPM / 外部SYNC / ミュートあり

node が入っていない環境ではスキップされる。ui.js を編集したら必ず走らせること。


### TapeStop / Warp の連打時の効き (v0.83)

**連打しても毎回同じ StopSpeed で減速する。** 以前は、解除時の `resync` (遅延 `lag` を
クロスフェードでゼロへ戻す処理) が完了する前に次のトリガーが来ると `lag` が残ったまま
次の減速が始まり、連打するほどピッチダウンが深くなっていた。
実測 (StopSpeed 長め、20 ブロック後の周波数):

| | 1回目 | 2回目 | 3回目 | 4回目 |
|---|---|---|---|---|
| v0.82 (連打) | 417Hz | 392Hz | 368Hz | 344Hz |
| v0.83 (連打) | 417Hz | 416Hz | 417Hz | 417Hz |

対策: トリガーの立ち上がりで `lag = 0` / `rate = 1` に戻す (`set_param` の case 2)。
捨てた遅延ぶんの飛びは `gate` の短いフェードで隠す。
Warp も同様に、トリガーのたびに窓の位相をゼロへ戻す。

なお「バッファを分離する」案は不要だった。TapeStop は共有履歴から**読むだけ**で、
バッファの内容は書き換えていない。原因は `lag` の持ち越しだった。

### TapeStop の開始位置がリセットされない (v0.98 で解決)

**別の FX から TapeStop へ戻ってくるたび、前回の減速途中から続いてしまう。**
StopSpeed を最長にすると分かりやすく、回を追うごとにピッチが下がり続け、
最後は停止したまま固定される。シーケンサーでも重ね押しでも同じ。

原因: `release()` は `released` を立てるだけで、実際のリセットを
**「trigger の立ち上がり」で行っていた**。ところがパッチが切り替わっても
TapeStop の trigger は 1 のまま保持される (別パッチの FX なので
`apply_mapped_params` の対象外) ため立ち上がりが起きず、
前回の `rate` / `lag` を引き継いでいた。

対策: `release()` から `reset_pending` を立て、**次に engage された最初の process で
リセットする** (trigger の立ち上がりを待たない)。
解除の瞬間には何もしないので、出力が飛んでプツッと鳴ることもない。

実測 (StopSpeed 最長、1秒ずつ交互):

| 回 | 修正前 | 修正後 |
|---|---|---|
| 1 | 402Hz | 402Hz |
| 2 | 389Hz | 411Hz |
| 3 | 376Hz | 420Hz |
| 4 | 355Hz | 420Hz |

v0.95 / v0.96 で試したホスト側の対処 (trigger を 1 ブロック待つ、全 FX をリセットする) は
どちらも的外れだったので撤去済み。

### 重ね押し時の FX リセット (v0.96 で入れ、撤去済み)

別のパッドを押しっぱなしのまま次のパッチを重ねると TapeStop が掛からず無音になる、
という報告に対し、重ね押し時に全 FX を `release_all_fx` で解除状態へ戻す対処を入れたが、
シミュレーションで元の不具合を再現できず、実機でも効果が確認できなかったため撤去した。
「trigger を 1 ブロック待つ」(v0.95) も同様に撤去。TapeStop の本当の原因は
「TapeStop の開始位置がリセットされない (v0.98 で解決)」の項を参照。

### 履歴系 FX の解除時ノイズ (v0.82 で全FX対応)

トリガーの ON / 解除の直後 1 ブロックの隣接差分 (440Hz 正弦、自体の差分は 0.063)。

| FX | ON直後 | 解除直後 (v0.81 まで) | 解除直後 (v0.82) |
|---|---|---|---|
| TapeStop | 0.063 | 0.039 | 0.039 |
| Warp | 1.905 | 0.063 | 0.063 |
| Roll | 1.423 → **0.073** (v0.85) | 1.364 | **0.063** |
| BeatRepeat | 1.423 → **0.063** (v0.85) | 1.364 | **0.063** |
| Reverse | 0.997 | 1.797 | **0.063** |

原因はどれも同じで、`release()` や Trigger OFF で演奏状態 (再生位置・ゲート・速度) を
**その場で初期値へ戻していた**こと。1 サンプルで出力が飛ぶと、ホストのバイパスフェードは
その後段なので消せない。

対策 (全FX共通): `released` フラグを立てるだけにして、**次のトリガー (engage) で初期化する**。
Trigger OFF も同じ扱い (`if (!on) { released = 1; return; }`)。

**Roll / BeatRepeat の ON 側も v0.85 で解消した。** 原因は「素通し (録り込み中) から
繰り返し再生へ移る瞬間」と「Interval が 1 周して再録り込みへ戻る瞬間」で、
出力が入力とスライスの間を 1 サンプルで飛んでいたこと。
両方向に短いクロスフェード (`enter_xf` / `leave_xf`、ROLL_XFADE ぶん) を入れた。

Warp の ON 側 (1.905) は仕様上の変化として残している。トリガーの瞬間に窓の起点へ
飛ぶのは、この FX の効果そのもの。

### 履歴系FX (TapeStop / Roll / BeatRepeat / Reverse)

これらは「過去の入力」を使うため、選択された瞬間にバッファが空だと効果がかからない。

- **パッチ切替時に reset しない**(`keeps_history` フラグ)
- **選択されていない間も、確保済みインスタンスに原音を流し込み続ける**(出力は捨てる)
- **パッチが無効(素通し)の間は `trigger` パラメータを立てない**
- **パッチが解除された瞬間に `release()` を呼び、演奏状態だけ定常へ戻す**

3点目が無いと裏でRollなどが回り続け、パッチを有効にした瞬間にループの途中から鳴る。

4点目は特にTapeStopで効く。素通し中もFXは回り続けるため、停止途中で解除しても
スピンアップに `StopSpd` ぶんの時間がかかる。その途中で選び直すと中間状態から
始まってしまい、選択・解除を繰り返すたびにピッチが下がり続ける
(実測: 344Hz → 252 → 159 → 80)。`release()` は**入力履歴を保持したまま**
再生速度と遅延だけ即座に戻すので、毎回同じ状態から始まる。
`reset()` と使い分けているのは、バッファを消すと選び直した瞬間に効果が
かからなくなるため。

### FXインスタンスの確保

全FX×全行を事前確保するとメモリが大きくなりすぎるため(TapeStopだけで1インスタンス2.6MB)、
実際に使うものだけ**遅延確保**する。ただし確保は必ずMIDI/UIスレッド側で行い、
オーディオスレッドでは行わない(パッチ切替は要求時点で確保し、swap時には確保済みにする)。

### FX SELECT の並び

`subfx_registry.c` の `g_registry[]` の順がそのまま画面の並びになる。
**カテゴリ順 (Insert → Send → Sound Generator → MIDI Tool)、各カテゴリ内は名称の A-Z 昇順**で並べること。
`ui.js` はカテゴリが変わるところに見出し行 (`FX_CAT_NAMES`) を挟む。
パッチにはFX idが文字列で保存されるので、順序を変えても既存パッチは壊れない。
パラメータも `key` で保存しているので、並び順を変えても値は追従する (「データの保存形式」参照)。

**非表示の FX (v1.9.0)**: `g_registry[]` の**末尾**に置き、`SFX_N_HIDDEN` にその数を書く。
`subfx_visible_count()` (= 総数 − 非表示数) より前だけが選択画面 (`fx_list` / ジョグの範囲) に出る。
プールの確保やパッチの読込は `subfx_count()` (総数) を使うので、非表示の FX を使ったパッチも鳴る。
現在の非表示は Noise Gate (`gate`) のみ。

### サブFXの追加方法

1. `dsp/subfx_*.c` に `subfx_class_t` を実装する
   - `set_param` は正規化値 0..1 を受け取る。実値への変換はFX側の責務
   - 入力ゲインは先頭、出力ゲインは末尾。insertなら `out_gain`、sendなら `return` のキーを使う
   - `process` 内でパラメータ変化を平滑化する(しないとジッパーノイズが出る)
   - 過去の入力を使うFXは `keeps_history = 1` を立てる
   - `Trigger` を持つFXは `release()` も実装する
     (パッチ解除時に演奏状態だけ定常へ戻す。バッファは消さない)
2. `subfx_registry.c` の extern宣言と `g_registry[]` に、カテゴリ内の A-Z 順で追加
3. `scripts/build.sh` の `SRCS` にファイルを追加
4. `./scripts/build.sh test` で全テストが通ることを確認

### 拍長テーブル

テーブルの要素数と `SFX_N_DIVISIONS` の不一致は `_Static_assert` でコンパイル時に弾く
(ずれると配列外参照になり、名前がNULLになってクラッシュする)。

### テスト

```sh
./scripts/build.sh test
```

DSPロジックテスト (1107 件) → `check_imports.py` → ui.js スモークテストの順に走る
(`SCHWUNG_SRC=/path/to/schwung/src` を指定すると import 検証が有効になる)。
DSP テストが落ちるとそこで止まり、UI テストまで到達しないので注意。メモリ安全性の確認は:

```sh
gcc -g -O0 -fsanitize=address -std=gnu99 -D_GNU_SOURCE -Idsp \
    dsp/*.c test/test_main.c -o /tmp/asan -lm
cd /tmp && rm -rf patches sequences settings.txt && ./asan
```

`patches/` `sequences/` `settings.txt` を消してから走らせるのは、前回のテストが残した
ファイルを読み込んで結果が変わるのを防ぐため。
