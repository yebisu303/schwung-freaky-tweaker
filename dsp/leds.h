/* leds.h — パッドLED制御
 * 開始位置=青(#0000ff相当) / 終了位置=赤(#ff0000相当) / 中間=グラデーション / 範囲外=消灯。
 * 編集中エンドポイントは点滅。
 *
 * 色indexは schwung shared/constants.mjs の公式パレット定数
 * (RoyalBlue=17 ... BrightRed=1, White=120, Black=0)。
 * パケット形式 [0x09, NoteOn, note, color] は shared/input_filter.mjs の
 * setLED() と同一であることを確認済み。
 *
 * 送信は host->midi_send_internal を使用し、バッファ溢れ防止のため
 * 1ブロックあたり FXM_LED_BUDGET 件に制限、差分のみ送る。
 */
#ifndef FXM_LEDS_H
#define FXM_LEDS_H

#include <stdint.h>
#include "plugin_api_v1.h"
#include "mapping.h"
#include "palette_rgb.h"

#define FXM_LED_BUDGET 8       /* sends per audio block */
#define FXM_PAD_BASE 68        /* pad notes 68..99 */
#define FXM_N_PADS 32
#define FXM_N_STEPS 16

/* 色パレット: [0]=start(青) 〜 [7]=end(赤) の8段グラデーション + 消灯/白 */
extern uint8_t fxm_led_palette[8];
extern uint8_t fxm_led_palette_dim[8];   /* 中間パッド用(減光) */
extern uint8_t fxm_led_off;
extern uint8_t fxm_led_white;
extern uint8_t fxm_led_white_dim;   /* カーソルの薄い側 */

typedef struct {
    const host_api_v1_t *host;
    uint8_t desired[FXM_N_PADS];
    uint8_t out[FXM_N_PADS];      /* 点滅適用後の最終色 (ui.jsが読む) */
    uint8_t step_out[FXM_N_STEPS];/* ステップボタンLED */
    uint8_t sent[FXM_N_PADS];
    uint8_t sent_valid[FXM_N_PADS];
    /* blink */
    int blink_pad;          /* -1 = none, 0..31 */
    int     fast_pad;      /* 50ms 周期で速く点滅させるパッド (-1 = なし)。Step Rec で鳴っているパッチ (v1.13.3) */
    uint8_t fast_color;
    uint8_t blink_color;
    /* 選択中だが OFF のパッドは、消灯との点滅ではなく
     * 「元の色 ⇄ 白」を 8 段階で揺らす。ON の点滅と見分けるため (v1.4.5〜)。
     * blink_n = 0 なら従来どおり「点灯 ⇄ 消灯」。 */
    uint8_t blink_ramp[8];
    int     blink_n;
    uint32_t frame_count;
} fxm_leds_t;

void fxm_leds_init(fxm_leds_t *l, const host_api_v1_t *host);

/* row: 0(top)..3(bottom), col: 0..7 → pad index 0..31 (note = base + index)
 * 実機のノート番号は 68=左下 と仮定【要確認】。top行 row0 → note 92..99 */
static inline int fxm_pad_index(int row, int col) { return (3 - row) * 8 + col; }
static inline int fxm_pad_note(int row, int col) { return FXM_PAD_BASE + fxm_pad_index(row, col); }
/* note → row/col (returns 0 if not a pad) */
int fxm_note_to_rowcol(int note, int *row, int *col);

/* 通常表示: 全行のマッピング状態からLED目標値を再構築。
 * amount_cursor >= 0 のとき、FX Amountノブ位置に対応するカーソルを重ねる
 * (ノブをタッチしている間だけ表示する)。値は 0..1。 */
void fxm_leds_render(fxm_leds_t *l, const fxm_patch_t *patch,
                     int edit_row, int edit_endpoint /* -1 none, 0 start, 1 end */,
                     float amount_cursor, float cursor_level /* 0=非表示 1=最大 */);

/* カーソル1点の色 (weight を4段階に量子化) */
uint8_t fxm_cursor_color(int sp, int ep, int col, float weight);

/* パッチ選択表示 (SHIFT押下中 / パッチモード):
 *   変更済みパッチ = そのパッチの色 / 選択中 = 点滅 / 未変更 = 消灯 */
/* パッチマップを描く。
 * cur_patch を点滅させる。active が 0 のときは「選択されているが OFF」として、
 * 消灯との点滅ではなく明度の揺らぎ (100% ⇄ 50%) にする。 */
void fxm_leds_render_patchmap(fxm_leds_t *l, const struct fxm_patch *patches,
                              int n_patches, int cur_patch, int active);

/* Audition 中: シーケンスに置かれたパッチのパッドを 50ms 間隔で速く点滅させる */
void fxm_leds_render_patchmap_audition(fxm_leds_t *l, const struct fxm_patch *patches,
                                       int n_patches, const void *pattern, int sr,
                                       int play_step);

/* 命名画面 (v1.10.0 Phase 4): パッド 32 個をキーとして光らせる。colors は画面と同じ並び (上段の左から 0..31) のパレット番号 */
void fxm_leds_render_keys(fxm_leds_t *l, const uint8_t colors[FXM_N_PADS]);

/* 毎オーディオブロック呼ぶ: 点滅処理 + 差分送信(予算内) */
/* 速い点滅 (25ms ごとに点灯 / 消灯) のパッドを指定する。patch < 0 で解除 (v1.13.3) */
void fxm_leds_set_fast(fxm_leds_t *l, const fxm_patch_t *patches, int n_patches, int patch);
void fxm_leds_tick(fxm_leds_t *l, int frames, int sample_rate);

/* 全消灯(モジュールアンロード時) */
void fxm_leds_clear_all(fxm_leds_t *l);

/* 範囲[sp,ep]内での col のグラデーション位置 (0..7)。範囲外なら -1。 */
int fxm_gradient_index(int sp, int ep, int col);

/* ステップLED (CC16-31)。色は毎回パッチから引くので、
 * パッチの色を変えると仕込み済みステップの色も自動で追従する。 */
void fxm_leds_render_steps(fxm_leds_t *l, const struct fxm_patch *patches,
                           const void *pattern, int play_step, int running,
                           int seq_select_mode, const void *store, int cur_seq,
                           int blink_patch);
int fxm_step_serialize(const fxm_leds_t *l, char *buf, int buflen);

/* ui.js 向けシリアライズ: "c0,c1,...,c31" */
int fxm_leds_serialize(const fxm_leds_t *l, char *buf, int buflen);

#endif
