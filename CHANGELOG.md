# Changelog

Freaky Tweaker (Ableton Move / Schwung overtake module) の変更履歴。
新しいものが上。番号は `module.json` / `release.json` の version と同じ。
変更を加えるたびに番号を上げる (機能の追加は 2 桁目、小さい修正は 3 桁目)。

## v1.14.0

Schwung のモジュールカタログへ掲載するための対応 (Schwung の `CONTRIBUTING.md` / `docs/MODULES.md` の条件)。音と操作は v1.13.9 と同じ。

- **`help.json` を同梱**: Schwung のヘルプ画面 (Global Settings > System > Help > Modules) で読める英語の説明。モジュール内のヘルプ (Mute) と同じ内容を、
  Schwung のフォントの幅に合わせて折り返したもの (39 項目)。`scripts/make_help_json.py` が `docs/help_en/*.txt` から作る
- **スクリーンリーダー対応**: 画面が変わったとき、カーソルが動いたとき、値が変わったとき (ノブは止まってから) に、その内容を読み上げ用に送る。
  Schwung で読み上げを有効にしているときだけ声になる
- `module.json` に `min_host_version` 1.10.0 (動作を確認している Schwung の版)
- `.github/workflows/release.yml`: タグ `v*` を push すると、`deploy.ps1` と同じ Debian bookworm でビルドして Release に tarball を添付する

## v1.13.9

- `THIRD_PARTY_NOTICES.md` から「4. Logo images — NOT covered by the MIT License」の章を削除 (作者の指示)。
  それに合わせて冒頭と README の「ロゴを含む画像は対象外」の一文も削除し、Factory samples の章を 4 に繰り上げた。モジュール本体の動作は変更なし

## v1.13.8

- `scripts/deploy.ps1` (v4): `freakytweaker\docs\` に置いた PDF を、インストールのたびに消さないようにした (展開の前に退避して、展開の後に戻す)。
  モジュール本体の動作は v1.13.7 と同じ

## v1.13.7

- **起動時の BPM を 120 → 140 に** (auto でテンポを検出できていない間と、int に切り替えた直後の値)
- 説明書・FX Reference・Factory パッチ一覧から β 版の表記を外した (PDF。リポジトリには含めていない)

## v1.13.6

- **Factory01 を更新** (2026-12-30 の実機の User バンクの内容)。パッチ 14 個を調整 (04 / 05 / 06 / 07 / 12 / 13 / 14 / 15 / 20 / 23 / 24 / 28 / 29 / 31。
  29 は 4 行目に Filter を追加)、**Sequence 02〜16 を同梱** (これまで Factory01 の Sequence は空だった)

## v1.13.5

- **Rec が消えている再生中も、再生位置のステップに入っているパッチのパッドを速く点滅** (50ms 周期。v1.13.3 の Step Rec と同じ)。
  Punch-In Rec の間は対象外

## v1.13.4

- **Audition (停止中に STEP を押さえて試聴) の速い点滅を、正しく 50ms 周期に**。これまでは点灯 / 消灯をステップが進むときなどにしか
  決め直していなかったので、テンポによって点滅の速さが変わっていた。Step Rec の速い点滅 (v1.13.3) と同じ仕組みにした

## v1.13.3

- **再生中の Step Rec (Rec 点灯) で、再生位置のステップに入っているパッチのパッドを速く点滅** (50ms 周期 = 25ms ごとに点灯 / 消灯)。
  ゲートが続いている間ずっと。選んでいるパッチのいつもの点滅はそのままで、同じパッドのときは速い点滅を優先。空のパッチは白で点滅

## v1.13.2

- **Sampler / MIDI Note の Roll: Rate をどう変えても、発音の格子はトリガーオンの瞬間が基準**。Rate を変えて元に戻すと、
  発音位置は変える前と同じに戻る (これまでは最後に鳴らした位置から数え直していたので、戻すたびにずれた)。Euclid の Steps も同じ
- **Delete + STEP: Rec が消えている間は、その番号の Sequence を丸ごと消す** (確認なしで即座に消して保存。再生中の Sequence も消せる)。
  Rec が点いている間はこれまでどおり、そのステップのゲートだけ消す

## v1.13.1

- **OSC / Sample の Volume Adjust の上限を +6dB → +9dB に** (範囲 -16〜+9dB)

## v1.13.0

- **View が FX Name 以外のときも、Looper の Mix ゲージ (クロスフェーダー) を出す**。FX Name のときと同じもの・同じ位置 (画面の一番下)。
  その間、Waveform / Oscilloscope / Spectrum は縦 39 ドットを 31 ドットに縮めて表示する。
  Loudness は名前・数字・メーターを詰める (メーターは縦 3 ドット)。Looper を使っていない間はこれまでどおり

## v1.12.4

- **Loudness のメーターの範囲を -36〜0 LUFS に** (これまでは -60〜0)。1 LU が約 2 ドット → 約 3.4 ドットになり、Integrated の周辺が細かく見える。
  数字の表示は変わらない (Short-term が -60 より小さいと `-inf`)
- メーターの左端を 1 ドット空けた (x=2 → x=3 から)

## v1.12.3

- **Loudness のメーターに Integrated の縦線を追加**: Integrated の位置に 8 ドットの縦線を立て、その左右 1 ドットは黒で抜く。
  バーの縦幅は 8 → 6 ドットに (縦線が上下に 1 ドットずつはみ出す)

## v1.12.2

- **Loudness のレイアウトを変更**: エリア全体を 1 ドットの白枠で囲む。メーターは枠なしで、Integrated までは白塗り、
  Integrated より上 (Short-term まで) は白黒交互の網掛け。仕切りの点線を 1 ドット右へ

## v1.12.1

- **Loudness の Short-term を直近 3 秒に** (v1.12.0 は 300ms)。規格 (ITU-R BS.1770 / EBU R128) の Short-term と同じ長さ
- **View > Loudness Offset を「Level Offset」に改名**。Loudness の数字だけでなく、Waveform と Oscilloscope の縦にも掛かるため。保存済みの値はそのまま

## v1.12.0

- **System Settings に「View」を追加** (Audio の次)。項目「Mode」で、Patch Mode の Behaviour の行より下に出すものを切り替える:
  FX Name (4 行の FX 名。これまでどおり) / Waveform (流れる波形。横幅 = 1 小節) / Oscilloscope (直近 46ms) /
  Spectrum (20Hz〜20kHz を対数で 128 本、縦 -60〜0dB、ピークホールド 2 秒)。FX を通った後の音を表示する。
  View > Loudness Offset (-24〜+24dB、1dB 刻み) で、Loudness の表示に補正を足せる (Line In で下がったレベルを戻して読むため)。
  同じ値で Waveform と Oscilloscope の縦も拡大・縮小する (0dB で等倍)。Loudness の数字は 1 秒に約 12 回の更新。
  Oscilloscope はパッチが ON の間、Waveform はパッチが ON だった区間 (押してから離すまで) だけ、白黒反転する (白は絵から 3 ドットの縁だけ。Waveform の区間の境目では縁を 1 → 2 → 3 / 3 → 2 → 1 ドットと徐々に変える)。
  **Loudness** (LUFS、ITU-R BS.1770): 左に Short-term (直近 300ms)、右に Integrated (Mode を Loudness に切り替えてからの累計。
  規格どおりのゲート付きで、無音になっても値は下がらない)、最下部に -60〜0 LUFS のメーター (バー = Short-term、縦線 = Integrated)。
  Mode の並びは A-Z 順 (FX Name / Loudness / Oscilloscope / Spectrum / Waveform)。
  FX Name 以外では行の FX 名、Looper の Mix ゲージ、`M: Manual`、`!Not saved!` は出さない
- **画面の更新を 80ms → 20ms ごとに** (1 秒に約 12 回 → 50 回)。ゲージや View の表示がなめらかに動く。
  System Settings > View > Refresh Rate で 50fps (20ms、初期値) / 25fps (40ms) を切り替えられる

## v1.11.0

- **新しい Insert FX「ReSynth」**: 入力のスペクトルを半音単位で調べ、強い成分の音程にオシレータを重ねる。
  Common: Scan (HPF) / Scan (LPF) (音程を拾う帯域) / OSC Type (Basic + 波形 16 種) / Octave (-2〜+2) / Voice (1〜64)。Morph: OSC Shape / Portamento / Attack / Release / Mix / OSC Volume。
  Basic は Sin → Tri → Sqr → Saw → Noise を連続にモーフィング、波形を選んだときは Sine からその波形へモーフィング。
  Portamento は直前に鳴らした音から必ず滑る方式 (deck-jam-synth の P CLASSIC と同じ)
- **BPM は auto が既定に**。int / auto の状態を覚えるようにした (これまでは起動のたびに int)
- **Saturator: 入力のレベルによらず、同じ Drive で同じ歪み方・原音と同じ音量に**。過去 1 小節の音量を基準にする (Gate と同じ仕組み)。
  これまでは小さい入力で原音より大きく、大きい入力で小さくなっていた
- **3Band EQ: パラメータの並びを Low / Mid / Hi、FreqLow / FreqMid / FreqHi に** (これまでは Hi / Mid / Low の順)。既存のパッチの値はそのまま
- **System Settings の Line In の初期値を On に** (これまでは Off)。設定を保存済みの場合はその値のまま。
  Move の Sampling 画面でモニターを On にしているときは Off にする (同じ音が二重に入る)
- **System Settings > Audio に「Line-In Gate」を追加**。Line In の音だけにかけるノイズゲート (Move 内部の音にはかけない)。
  押し込むと Threshold (Off、-60.0〜0.0dB) / Attack (0.1〜100ms) / Hold (0〜500ms) / Release (1〜1000ms) のページに入る。
  初期値は Off / 0.2ms / 100ms / 16ms。全バンク共通で保存する

## v1.10.0

- **Patch Bank**: パッチ 32 個 + シーケンス 16 個 + サンプルをバンク (フォルダ) 単位で持ち、切り替えられるようにした。
  Factory バンク (同梱、読み取り専用) と User バンク (`UserLibrary_base/Schwung/FreakyTweaker/banks/User/`)。
  初回起動時は Factory01 を `User<年月日>` としてコピーして開く
- **System Settings を 2 階層に**: File / Audio / MIDI / Sequencer。操作はジョグ (回す・押す) と Back。
  File に Patch Bank Load / Save / Rename / Delete。走行中の Load は次の小節の頭で切り替わる (`Bank load queued`)
- **命名画面**: 32 パッド = 画面のキー。abc / ABC / 123 / 記号の 4 ページ、20 文字まで
- **自動保存**: 編集は最後の操作の 1.5 秒後に今のバンクへ保存 (これまではパッチ切り替え時と終了時)。
  Delete + パッド / Copy + パッド / 色の変更が、バンクを読み直すと元に戻ることがあった不具合もこれで解消
- **Sampler のサンプルを 3 か所から**: bank/ (今のバンク) → user/ → factory/ の順。user/ と factory/ のサンプルは選ぶと
  今のバンクへコピーされる。一覧の上限を 256 個に
- Shift + Mute はどの画面 (FX Select / Morph Param Edit / Common / Looper Settings) からでも System Settings へ移る。元の画面は閉じ、System Settings を閉じても戻らない
- **Lo-Fi Codec: Blur の遅れを 58ms → 約 12ms に**。Blur 専用の短い窓 (512) の処理に替えた。100% 付近は以前より強く壊れる
- ヘルプに System Settings のページを追加 (System Settings を開いて Mute)。Edit Mode / Patch Mode / Common のページも更新
- 書き込めないバンクを開いている間は右下に `!Not saved!`

## v1.9.51

- **PitchShifter: Rise 中の遅れの伸びを抑える**。ピッチの変化量が大きいほどグラニュラーのブロックを短くする (+1200ct で 25ms、
  +700ct 以下は従来の 50ms)。+1200ct Rise 1000ms でドラムの遅れの最大 17 → 15ms、到達直前の正弦波の平均遅れ 30 → 19ms。
  Bend(Fall) の開始直後の一瞬の凹みも減る

## v1.9.50

- **PitchShifter: Bend / 掃引中の音量の凹みを修正**。ピッチが動いている間、グラニュラーの 2 本のヘッドが位相の端数で
  打ち消し合い、10ms ごとに −7〜−14dB の凹みが入っていた (オクターブ上 + Bend(Rise) で「Rise 中だけリズムがヨレる」)。
  新しいブロックを始めるヘッドの基準遅延を、もう一方のヘッドとの差が入力周期の整数倍になるよう取り直す。
  Bend(Fall) 中と、一部のピッチの安定状態の揺れも減る

## v1.9.49

- **パラメータロックをゲート単位に**: STEP + ノブのロックはゲートの頭にだけ記録し、ゲートが鳴っている間 (頭から最後まで) その値を保つ。
  ゲートが終わるとロック前の値 (ノブ・オートメーション) に戻る。ゲートを伸ばせばロックも伸び、ゲートを消せばロックも消える。
  ゲートの途中の STEP を押さえてもそのゲートの頭に書く。ゲートの無い STEP には記録しない
- シーケンスのファイルに `lock a5 a6 a7 a8` (ゲートの頭の行だけ)

## v1.9.48

- **Sampler / MIDI Note の Roll / Euclid**: 押さえたまま Rate (Euclid は Steps) を変えて戻すと鳴らなくなる (または連打になる) 不具合を修正。
  間隔が変わったら、最後に鳴らした位置から新しい間隔で数え直す
- **STEP を 200ms 以上押さえてから離したときはゲートを消さない** (試聴だけで離しても消えない)。200ms 未満は従来どおり削除
- **パラメータロックはゲートの終わりまで同じ値**: 押さえた STEP からそのゲートの最後のステップまで、同じ 1 つの値を書く
  (ゲートの途中に前の記録が残っていて、途中で値が変わっていた)

## v1.9.47

- **Sampler / MIDI Note の Roll / Euclid をゲートの頭から数えるように**: パッドを押した瞬間・シーケンスのゲートの頭を 1 発目にして、
  そこから Rate / ステップの間隔で打つ。これまでは小節の頭からの格子で数えていたため、裏で押すと 2 発目以降が表拍の格子に揃い、
  Euclid はゲートの頭で鳴らなかった
- **Swing は走行中だけ、トリガーごとに**: 裏の 16 分に来た発だけをスイングぶん遅らせる (例: Rate 1/8D を 3 ステップ目で ON →
  1 発目はそのまま、2 発目はスイングぶん後ろ)。停止中はスイングなし
- **停止中の Step Rec で STEP を押さえると試聴**: Rec ON で STEP を押さえている間、そのステップのパッチをそのステップのロック値で鳴らす。
  離すと元に戻る。走行中は音を変えない


- **パラメータロック**: Rec ON (停止中・走行中) で STEP を押さえながら FX Amount のノブ (K5〜K8) を回すと、そのステップだけに値を記録する。
  鳴っている値は変わらない。複数の STEP を押さえると全部に書く。STEP を押して何もせず離す (削除の操作) で記録も消える

## v1.9.45

- **Warp に Sync / Triplet** (Common): Sync ON で LoopLen を BPM 基準の拍長に (1/128〜1/4。Triplet On で 1/24〜1/6)。
  Common の並びは Reset / Sync / Triplet (Triplet は Sync ON のときだけ)。旧パッチは Sync OFF
- **Delay (Insert / Send) に Type** (Common の 3 番目): Normal / PingPong。PingPong は繰り返しが左 → 右 → 左 … と交互に跳ねる。旧パッチは Normal

## v1.9.44

- Knob Assign 画面の行を Patch Mode と同じ並びに (1 ドット字下げ、1 行目だけさらに 2 ドット右でコロンの位置を揃える)
- Patch Mode の「M: Manual」を 1 ドット下へ (上の行と 1 ドット空ける)

## v1.9.43

- **System Settings の並べ替え**: Seq Mode / Line In / MIDI Clock Out / MIDI Clock Delay / Punch-In Quantize / Automation Slew (K1〜K6)。
  「Punch-In Qntz」を「Punch-In Quantize」に。下の「any button: close」を削除
- **Automation Slew** (System Settings K6、0〜400%、初期値 0%): 記録したオートメーションのステップの頭で、前の値から
  そのステップの値へ「1 ステップの x%」の時間をかけて直線で動く。0% はこれまでどおりの階段状。0 付近が細かく調整できる
- Knob Assign 画面で Shift なしのパッドを押すと、画面を閉じて Patch Mode へ戻る (パッドの動作はそのまま行う)
- Knob Assign / System Settings / Looper Settings の値を 2 ドット左へ (触れたときの枠と重なっていた)
- Patch Mode で Looper を使っていないときは、左下に「M: Manual」を出す

## v1.9.42

- **ノブアサイン (Knob Assign)**: パッチごとに、Slot1〜4 の FX Amount をどのノブ (K5〜K8) で動かすか決められるように。
  Patch Mode で **Shift + パッド** → そのパッチの Knob Assign 画面 (K1〜K4 で Slot1〜4)。FX の ON/OFF は変わらない。
  既存のパッチは全 Slot が K8 (これまでと同じ)。値はノブごとに 1 つで全パッチ共通
- ゲージは使っているノブの数 (1〜4 本) に分かれる。Morph / Common Edit などでパラメータに使っているノブは、その画面ではパラメータが優先
- **ノブの LED**: FX Amount のノブは値で 青 → 紫 → 赤 に。オートメーションの記録があるノブは点滅。
  Morph / Common Edit のパラメータのノブは白の明るさ 5 段 (これまで色がランダムに見えていたのを修正)
- オートメーションはノブごとに記録 (複数のノブを同時に記録できる)。Delete + ノブのタッチでそのノブの記録だけ消す
- 外部 MIDI CC は K5〜K8 = CC1〜CC4 (**K8 は CC1 → CC4 に変わった**)

## v1.9.41

- **DubSiren に Low Cut** (Common): OFF / 25〜100Hz (1Hz 刻み)、初期値 OFF。サイレンの音だけの 12dB/oct ハイパス。旧パッチは OFF で読み込む
- ヘルプのスクロールバーの高さを 3 → 8 ドットに

## v1.9.40

- **ヘルプ画面にスクロールバー**: 右端に 1×3 ドットのバーを出し、いま全体のどこを見ているかを示す (一番上で上端、一番下で下端)。
  ヘルプ画像が無いときの文字だけの表示には出さない

## v1.9.39

- **OSC / Sample 音量表示の枠と「Volume Adjust:」の位置を固定**。これまでは表示する dB の文字数で枠の幅と文字の位置が少し動いていた。
  いちばん幅の広い値に合わせた幅で固定し、値はラベルの直後に左詰めで出す

## v1.9.38

- **OSC / Sample の音量オフセット**: Edit Mode (Morph Edit を含む) と Patch Mode で、ノブに触れずに Up (+) / Down (−) を押すと、
  OSC (DubSiren / Sampler / NoiseGenerator) の音量を 1dB ずつ変える (−16〜+6dB、初期値 0dB)。全パッチ共通で、
  モジュールを起動するたびに 0dB へ戻る。変えると画面中央に `OSC / Sample` / `Volume Adjust: +3dB` を 1 秒表示。
  押し続けると連続で変わる。外部入力の音量は変わらない。ノブに触れているときは従来どおりパラメータの最小単位送り。
  System Settings / Common / Looper Settings では Up / Down は画面を閉じるだけ
- **BPM の 0.1 刻みは「ジョグを押し込みながら回す」に** (これまでの Down + ジョグから変更)。押し込んで回したあと、
  離さずにいてもオート BPM は切り替わらない
- **Shift + ノブ8 (FX Amount の微調整) を廃止**。Shift + ノブ8 は何もしない (今後の機能のため空けてある)
- 日本語ヘルプ (FX Select) の 1 行が画面幅を 2px はみ出していたのを折り返した

## v1.9.37

- **OSC (Sound Generator) の余韻に、後ろのスロットの Insert FX がかかり続けるように**。パッチを OFF にしても、
  外部入力はすぐ素通しに戻り、OSC の余韻だけは Filter などを通したまま消えるまで鳴る。後ろの Delay などには余韻が入り続ける。
  Roll / TapeStop などの Trigger 系は OFF で止まり、余韻はそのまま通る

## v1.9.36

- **ファクトリーサンプルを 12 個に** (CHH_1 / CLAP_1〜4 / KICK_1 / OHH_1 / RIDE_1 / SNARE_1〜4)。
  これまでの `sd_ab99.wav` は `SNARE_4.wav` に名前が変わった (中身は同じ)

## v1.9.35

- **Filter にエンベロープフォロワー** (Common): Env Amt (-100〜+100%、±0 付近が細かい 2 乗カーブ) / Env Attack (0〜100ms) /
  Env Release (0〜3000ms) / Env Smooth (0〜100%)。Filter に入ってくる音の大きさで Cutoff を動かす。
  音の大きさは過去 1 小節 (BPM 基準) の最小〜最大を 0〜100% にするので、入力の音量に関係なく同じように動く。
  旧パッチは Env Amt 0% (動かない) で読み込む

## v1.9.34

- **TapeStop の Curve と Warp の Reset を Common へ**。旧パッチで開始と終了が違う場合は開始の値を使う
- **Shimmer(Send) / TapeEcho(Send) の Send / Return を % 表示に** (Delay / Reverb と揃えた)。音は変わらない。
  以前の Return の dB 表示は実際より +6dB 大きかった (既定 50% が「0.0dB」、100% が「+6.0dB」と出ていた)

## v1.9.33

- **3Band EQ の Q を固定 (0.71)**。QHi / QMid / QLow を Common 画面から外し、Amt Curve を他の FX と同じく先頭に戻した
- **NoiseGenerator: Shape を Common へ / Delay Send (Common、0〜100%、既定 100%) を追加**。100% がこれまでの送り量で、
  旧パッチは 100% で読み込む
- **Common Param 画面で Edit Mode の開始・終了パッドを押すと、直接 Morph Edit 画面へ移る**
  (以前は一度 Edit Mode に戻り、もう一度押す必要があった)

## v1.9.32

- **【削除】パッチ切替時の遷移ディレイ**。パッドでパッチを切り替えると (FX Amount 12.5% 超)、最終ミックスに
  350ms / フィードバック 0.35 のディレイを約 3.4 秒足していた。Tape Stop などの無音部分で直前のパッチの音が繰り返されて聞こえた
- **Tape Stop に Release Echo (Common、On / Off、既定 Off)**。Tape Stop が効き始めた瞬間から、止まっていく音を
  1/8D (BPM 基準) で繰り返す。フィードバック・音量・消え方は旧・遷移ディレイと同じ。Trigger が STOP のときだけ鳴り、
  RUN に戻すか解除すると止まる
- **新 Insert FX「3Band EQ」**。Morph: Hi / Mid / Low (-26〜+6dB)。Common: FreqHi / FreqMid / FreqLow / QHi / QMid / QLow。
  ロード時は Low だけ 0 → -26dB。Q は調整用の暫定表示で、Common の Amt Curve は暫定で 7 行目 (画面の外、K7)
- **Saturator の Chara を Common へ**。旧パッチで開始と終了が違う場合は開始の値を使う
- **【修正】起動時に確保された Tape Stop の音が約 -21dB で揺れていた**。入力履歴を作る前に起動時のパッチの FX を
  確保していたため (Reverse / Roll も同じ理由で履歴の長さを 0 と覚えていた)。モジュールを起動し直すまで直らなかった
- Common / Morph 画面で、値が短いときは名前を 14 文字まで表示 (「Release Echo」)

## v1.9.31

- **System Settings に Line In (On / Off、既定 Off) を追加** (K5)。v1.9.28 で削除した Line In の合流を、設定付きで戻した。
  On にすると、モジュールが入力メールボックス (`audio_in`) を読んで原音に足す。ケーブル未検出の間は足さない
  (`host_line_in_connected()` の 1 秒ポーリングを ui.js に戻した)。Move の Sampling 画面でモニターを On にしているときは
  Off のまま使う (同じ音が 2 回入る)。settings.txt の `line_in`、Delete + K5 で Off に戻る。status の `line_in` も復活
- **【修正】MIDI Clock Out を Off で保存しても、再起動すると On に戻っていた** (v1.9.27〜30)。既定値の代入が
  settings.txt の読み込みより後にあった
- 出口のクリップ (v1.9.30 の試験導入) はそのまま

## v1.9.30

- **出口のクリップを変更 (試験導入)**。−1 dBFS までは一切触らず、それを超えた部分だけを丸める。
  以前は素通しの音にも `tanh` が掛かっており、大きい音ほど削れていた (Line In の TR-909 がモジュール起動で約 −2 dB)
- **Sample の一覧画面を修正**: 見出しの `/` が二重 (`user/snare//`) だった / 枠が見出し行や別のファイルに当たり、
  選んだものと鳴るものが違って見えた / カーソルがファイルを飛ばすように見えた

## v1.9.29

- **Sampler のサンプルをパッチに名前で保存する**。サンプルを足し引きしても、パッチは同じサンプルを指す。
  名前のサンプルが無いときは user の一番上、user が空なら factory の一番上を選ぶ。旧パッチはそのまま読める
- **ファクトリーサンプル `sd_ab99.wav` を同梱**。`scripts/build.sh` が `samples/` を配布物へコピーするようにした
  (v1.9.28 ではコピーしておらず、factory サンプルが実機に入らなかった)
- Common 画面のサンプル名から `user/` / `factory/` を外して表示

## v1.9.28

- **【削除】Line In の合流**。モジュールが入力メールボックス (`audio_in`) を自前で読んで原音に足す処理を消した。
  外部入力は **Move の Sampling 画面でモニターを On** にすれば Move 本体の音として入ってくるので、
  足すと同じ音が 2 回混ざる。実測で静かな区間 +5.1 dB / 全体 +2.0 dB 大きくなり、出口のソフトクリップで潰れていた。
  ケーブル未接続時に内蔵マイクが混ざる危険 (`host_line_in_connected()` のポーリング) も無くなった。
  set_param の `line_in` / `line_in_ok` / `line_in_gain`、status の `line_in`、ui.js の `LINE_IN_*` 定数も削除
- **Sampler のサンプルを 2 か所から読む**。user (`/data/UserData/UserLibrary_base/Samples/Schwung/FreakyTweaker/`) と
  factory (`<module_dir>/samples/`)。一覧は user → factory の順で、見出しに `user/`、`factory/kick/` のようにフォルダの道筋を出す
- **System Settings で Delete が画面を閉じなくなった**。代わりに **Delete + ノブタッチでその項目を初期値へ戻す**
  (K1 Standard / K2 Off / K3 +0ms / K4 On)

## v1.9.27

- System Settings に **MIDI Clock Out (On / Off)** を追加。On でも **Move 本体の MIDI Clock Out が有効な間は送らない**
  (Move の `Settings.json` の `midiClockMode` を 1 秒ごとに見る)。両方が送っていた間は外部機器のテンポが 2 倍になっていた

## v1.9.26

- **Seq Trig Dly はシーケンスに置かれたトリガーにだけ掛かる**。手動 (パッド、Punch-In Quantize、Toggle) と停止中は、
  + でも − でも押したタイミングで鳴る

## v1.9.25

- **シーケンスのゲートの頭も先読みする**。マイナスの Seq Trig Dly で、1 発目から指定ぶん早く鳴る (Sampler / MIDI Note)
- MIDI Note が、同じパッチを隙間なく並べたときにゲートの頭で鳴り直すようになった (Sampler と同じ)
- 鳴っているパッチから隙間なく別のパッチへ移ると 3ms 後にもう 1 発鳴っていたのを修正
- Shift + STEP13 で終了してしまう件 (Schwung のショートカット) を README とマニュアルに記載

## v1.9.24

- **マイナスの Seq Trig Dly**: 走行中の Roll / Euclid の 2 発目以降を、その分だけ先読みして早く鳴らす
- **スイングの二重掛けを修正**。走行中の Roll / Euclid が、シーケンサのスイングにさらに自分のスイングを重ねていた
  (Swing 58% で裏の 16 分が最大 19.7ms 遅れていた)

## v1.9.23

- MIDI Note / Program Change / Control Change の内部オフセット +30ms を 0 に
- System Settings に **MIDI Clock Delay (-100〜+100ms)** を追加。+ で送出クロックを遅らせ、− で早める

## v1.9.22

- Sampler の Seq Trig Dly の内部オフセット +30ms を 0 に (表示どおりのタイミングで鳴る)

## v1.9.21

- **Swing 中に送出クロックと内部シーケンスがずれる不具合を修正**。ステップの境目でブロックを分けて進めるようにした
  (120 BPM / Swing 60% で 10 分後 +878ms → ずれなし)
- 走行中のクロックはシーケンス自身の位置から作る。Start と同じブロックで頭の F8 を送る (以前は 1 tick 遅れていた)

## v1.9.20

- **Triplet (Common)** を追加。Rate / Time の拍長一覧を「三連符なし 12 段」と「三連符だけ 8 段」で切り替える。
  対象は Delay ×2 / TapeEcho ×2 / BeatRepeat (Rate) / Roll / Reverse / RhythmicGate / Particulizer /
  NoiseGenerator / Sampler (Roll) / MIDI Note (Rate・Gate Time)

## v1.9.19 以前

- v1.9.19: Auto BPM が Line In の音を聞いていなかった問題を修正 + 0.1 BPM 精度
- v1.9.14〜18: Punch-In の表示、公開用の LICENSE / THIRD_PARTY_NOTICES / release.json、ヘルプ画像
- v1.9.13: 起動時の自動スタートと「STEP 6 / 11 から始まる」を修正
- v1.9.12: Move 再生中の Play を Move の次の小節の頭から
- v1.9.11: 起動時 (Loading...) の音切れ対策
- v1.9.10: Sync 中の Time を連続モーフィング / 行コピー・クリア
- v1.9.9: 等パワー Mix / ノブに触れて + − / Amt Curve / 保存枠 12 化
- v1.9.0〜1.9.8: PitchShifter のエンジンと Bend、パラメータ表示幅、Noise Gate を非表示に
