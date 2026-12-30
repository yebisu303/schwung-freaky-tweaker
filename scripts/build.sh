#!/bin/sh
# build.sh — FX Morph ビルドスクリプト
#
#   ./scripts/build.sh test    → ネイティブビルド + ロジックテスト実行
#   ./scripts/build.sh         → Move向けクロスコンパイル
#                                 Move は aarch64。デフォルトで aarch64-linux-gnu-gcc
#                                 を使用 (schwung公式Docker環境と同一ターゲット)。
#
# 実機向けは schwung 本体の scripts/build.sh に組み込む場合、以下の1行を追加:
#   "${CROSS_PREFIX}gcc" -g -O3 -shared -fPIC dsp/*.c -o dist/freakytweaker/dsp.so -lm
#
# overtakeモジュール(standalone)は module.json の "dsp" フィールドで指定した
# ファイル名がロードされる。ここでは慣例どおり dsp.so を使う。

set -e
cd "$(dirname "$0")/.."

SRCS="dsp/fxmorph.c dsp/subfx_registry.c dsp/subfx_filter.c dsp/subfx_bitcrush.c dsp/subfx_delay.c dsp/subfx_reverb.c dsp/subfx_tapestop.c dsp/subfx_roll.c dsp/subfx_mod.c dsp/subfx_eq3.c dsp/subfx_shimmer.c dsp/fdn.c dsp/focus.c dsp/pvoc.c dsp/blur.c dsp/view.c dsp/tstretch.c dsp/looper.c dsp/subfx_flanger.c dsp/subfx_noise.c dsp/subfx_effgate.c dsp/subfx_rhythm.c dsp/subfx_warp.c dsp/subfx_tapeecho.c dsp/subfx_dubsiren.c dsp/subfx_codec.c dsp/subfx_resynth.c dsp/subfx_euclidsampler.c dsp/subfx_pitchshift.c dsp/octaver.c dsp/subfx_particulizer.c dsp/subfx_midinote.c dsp/subfx_midicc.c dsp/subfx_midipc.c dsp/mapping.c dsp/clock.c dsp/autobpm.c dsp/patches.c dsp/bank.c dsp/seq.c dsp/leds.c dsp/palette_rgb.c"
# FXM_GENERATOR_MODE=1 を渡すと、古いSchwung向けに generator(Line Inのみ)として
# ビルドする。既定は end_of_chain FX (Move本体の音にもかかる)。
: "${FXM_GENERATOR_MODE:=0}"
# 【重要】-std=c99 と新しい glibc ヘッダの組み合わせで __isoc23_sscanf 等 (GLIBC_2.38) が
# 要求されることがある。Move の glibc は 2.35 (2026-12-04 に実機で確認) なので、-std=gnu99 で C23 の
# リダイレクトを避ける。クロスビルド (Debian bookworm, glibc 2.36) でも同様。
# -fno-math-errno: sqrtf などが errno を立てうる扱いだと、octaver.c の下げ方向のループが自動ベクトル化
# されない (負荷が 2 倍以上)。数値結果は変わらず、errno を見ているコードも無い (v1.9.6)。
CFLAGS="-DFXM_GENERATOR_MODE=${FXM_GENERATOR_MODE} -fno-math-errno -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -std=gnu99 -D_GNU_SOURCE -Idsp"

if [ "$1" = "test" ]; then
    mkdir -p build
    # ui.js の import が Schwung に実在するかを検証する。
    # 存在しない名前を import すると ES モジュールの読み込みが落ち、起動しなくなる
    # (v0.78 で MoveSession という存在しない定数を使い、実際に起動しなかった)。
    # SCHWUNG_SRC が指定されていれば検証、無ければスキップ。
    python3 scripts/check_imports.py "${SCHWUNG_SRC:-}" || exit 1
    gcc $CFLAGS -g $SRCS test/test_main.c -o build/test_fxmorph -lm
    (cd build && ./test_fxmorph) || exit 1

    # ui.js のスモークテスト (node があるときのみ)。
    # 実機だと「起動直後に落ちる」としか分からない undefined 参照を事前に検出する。
    if command -v node >/dev/null 2>&1; then
        echo ""
        echo "--- ui.js smoke test ---"
        sed 's#/data/UserData/schwung/shared/#./shared/#g' ui.js > build/ui_test.mjs
        cp -r test/ui/shared build/ 2>/dev/null || true
        cp test/ui/harness.mjs build/
        (cd build && node harness.mjs ./ui_test.mjs) || exit 1
    else
        echo "(node not found - skipping ui.js smoke test)"
    fi
    exit 0
fi

# cross build
: "${CROSS_PREFIX:=aarch64-linux-gnu-}"
mkdir -p dist/freakytweaker
"${CROSS_PREFIX}gcc" $CFLAGS -g -O3 -shared -fPIC $SRCS -o dist/freakytweaker/dsp.so -lm
# 要求する glibc シンボルの最大バージョンを表示 (Move で dlopen できるかの目安。
# v0.78 では pthread (GLIBC_2.34) を要求した版が起動しなかった。2026-12-04 に確認した Move 本体の
# glibc は 2.35 で、この記録と合わない (当時のファームが古かったか、原因が別だったかは不明)。
# 古いファームでも動くよう、これまでどおり 2.29 以下に保つこと: stat / pthread は使わない)
if command -v "${CROSS_PREFIX}nm" >/dev/null 2>&1; then
    echo "glibc symbols required by dsp.so:"
    "${CROSS_PREFIX}nm" -D dist/freakytweaker/dsp.so | grep -oE 'GLIBC_[0-9.]+' | sort -uV | tail -3
fi
cp module.json ui.js dist/freakytweaker/
# ライセンス表記も配布物に入れる (Schwung のヘッダ (MIT) の表記を含むため)
cp LICENSE THIRD_PARTY_NOTICES.md dist/freakytweaker/
# Schwung のヘルプ画面 (Global Settings > System > Help) 用の文章 (v1.14.0。scripts/make_help_json.py が docs/help_en から作る)
[ -f help.json ] && cp help.json dist/freakytweaker/
# 画像は img/ にまとめてある (実機でも freakytweaker/img/ に置く。ui.js の SPLASH_PATH / HELP_DIR 参照)。
# スプラッシュ画像 (無くても動くので存在すればコピー)
mkdir -p dist/freakytweaker/img
[ -f img/splash.png ] && cp img/splash.png dist/freakytweaker/img/
# 画面ごとのヘルプ画像 (無いものはテキスト版へ落ちる)
for f in img/help_*.png; do
    [ -f "$f" ] && cp "$f" dist/freakytweaker/img/
done
# dlopen には実行権限が必要。付けないとホストが dsp.so を読めず
# 画面が "ping:null" のままになる。
# ファクトリーサンプル (v1.9.28〜)。Sampler が <module_dir>/samples を読む。.wav だけ、2 階層下まで
mkdir -p dist/freakytweaker/samples
( cd samples 2>/dev/null && find . -maxdepth 3 \( -name '*.wav' -o -name '*.WAV' \) -type f | while read -r f; do
    mkdir -p "../dist/freakytweaker/samples/$(dirname "$f")"
    cp "$f" "../dist/freakytweaker/samples/$f"
done )
chmod -R a+rX dist/freakytweaker/samples
# Factory バンク (v1.10.0〜)。モジュールは <module_dir>/banks/Factory を読む (読み取り専用。初回シード元は Factory01)。
# 【重要】banks/User は絶対に同梱しない: tarball に入れると、更新のたびにユーザーのバンクを上書きしてしまう
# (ユーザーのバンクはモジュールの外 /data/UserData/UserLibrary_base/Schwung/FreakyTweaker/banks/User にある)。
# 前回のビルドの残りも消してから、Factory だけをコピーする
rm -rf dist/freakytweaker/banks
mkdir -p dist/freakytweaker/banks
if [ -d banks/Factory ]; then cp -r banks/Factory dist/freakytweaker/banks/; fi
chmod -R a+rX dist/freakytweaker/banks
chmod +x dist/freakytweaker/dsp.so
chmod a+r dist/freakytweaker/module.json dist/freakytweaker/ui.js
chmod a+rx dist/freakytweaker/img
for f in dist/freakytweaker/img/*.png; do
    [ -f "$f" ] && chmod a+r "$f"
done
echo "built: dist/freakytweaker/"
