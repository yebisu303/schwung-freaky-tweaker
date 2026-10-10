/*
 * mapping.h — 行モデルとFX Amountマッピングエンジン
 *
 * 行の構成 (Moveのパッド8x4):
 *   row 0 = 最上段 = 原音 (音量マッピング専用, v0.1)
 *   row 1..3 = FX行
 *
 * マッピング規約:
 *   - 各行は1つの [start_pos, end_pos] 範囲を持つ (パッドindex 0..7, pos k = (k+1)*12.5%)
 *   - パラメータスロットは7つ (エンコーダ1..7)
 *       slot 0 = 行の出力音量 (固定)
 *       slot 1..6 = サブFXのパラメータ 0..5
 *   - 各スロットは開始位置での値 start_val と終了位置での値 end_val を持つ (正規化 0..1)
 *   - FX Amount(0..1)に対して:
 *       amount <= start%  → start_val
 *       amount >= end%    → end_val
 *       中間              → 線形補間
 *   - 範囲未設定 (start_pos<0) の行は start_val が常時適用される (静的)
 */
#ifndef FXM_MAPPING_H
#define FXM_MAPPING_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FXM_N_ROWS 4
/* 1行あたりのパラメータ保存枠。SFX_MAX_PARAMS と揃える
 * (Sampler のように Mode で使い分けるパラメータを持つ FX があるため 7 → 10)。
 * v1.9.9: 10 → 12。SFX_MAX_PARAMS を 12 にした v1.6 でここを揃え忘れており、
 * MIDI Note (12 個) の Rotate / Seq Trig Dly が枠の外 (end_val・fx_focus・次の行) に書かれていた。
 * そのため Rotate / Seq Trig Dly は効かず、保存もされていなかった。 */
#define FXM_N_SLOTS 14
#define FXM_N_PATCHES 32
#define FXM_FX_ID_LEN 16

typedef enum { ROW_MODE_SEND = 0, ROW_MODE_INSERT = 1 } row_mode_t;

typedef struct fxm_row {
    char fx_id[FXM_FX_ID_LEN];     /* "" = none (row0 は常に "") */
    uint8_t mode;                  /* row_mode_t, row0 では無視 */
    int8_t start_pos;              /* 0..7, -1 = unset */
    int8_t end_pos;                /* 0..7, -1 = unset */
    /* v1.9.42 ノブアサイン: この Slot の FX Amount を動かすノブ (4..7 = K5..K8)。それ以外の値は K8 扱い
     * (0 = memset で作った行 / 旧パッチ = K8)。end_pos の後ろの詰め物の 1 バイトに置いたので構造体の大きさは変わらない */
    int8_t amt_knob;
    float start_val[FXM_N_SLOTS];  /* normalized */
    float end_val[FXM_N_SLOTS];
    /* FX Focus: FX を適用する帯域 (0.5 = Flat / 左 LPF / 右 HPF)。
     * FX のパラメータではなくホストが持つ「行の設定」。Common 画面の 1 番目に出す。
     * OSC 行では使わない。 */
    float fx_focus;
    /* Amt Curve (v1.9.9): FX Amount → パラメータの変化カーブ。-1 = Exp 100 / 0 = リニア / +1 = Log 100。
     * FX Focus と同じく、FX のパラメータではなくホストが持つ「行の設定」。Common 画面の 1 番目に出す。
     * 0 がリニアなので、memset / calloc で作った行もリニアになる (既存パッチには行が無い = リニア)。 */
    float amt_curve;
} fxm_row_t;

typedef struct fxm_patch {
    uint8_t used;
    uint8_t modified;              /* 初期状態から変更されたか (SHIFT時のLED表示に使用) */
    uint8_t col_r, col_g, col_b;   /* パッド色 (RGB指定、表示時にパレット最近傍へ変換) */
    fxm_row_t rows[FXM_N_ROWS];
} fxm_patch_t;

/* この行 (Slot) の FX Amount を動かすノブ (4..7)。未設定 (0 など) は K8 (7) */
static inline int fxm_row_knob(const fxm_row_t *r) { return (r->amt_knob >= 4 && r->amt_knob <= 7) ? r->amt_knob : 7; }

/* pad index k (0..7 left to right) → 正規化位置。
 * 左端 = 0%, 右端 = 100%, 間は等間隔 (v0.21で 12.5%刻みから変更) */
static inline float fxm_pad_pos(int k) { return (float)k / 7.0f; }

/* interpolate slot value for the current amount (Amt Curve を掛ける) */
float fxm_map_value(const fxm_row_t *row, int slot, float amount01);
/* fxm_map_value と同じだが、開始・終了の値を格子点 (i/steps) に揃えてから補間する。
 * Sync 中の Time (syncable == 2) 用: 両端はちょうど音符の長さ、その間は連続 (v1.9.10) */
float fxm_map_value_grid(const fxm_row_t *row, int slot, float amount01, int steps);
/* Amt Curve: 範囲内の位置 t (0..1) を曲げる。curve = -1 (Exp 100) .. 0 (リニア) .. +1 (Log 100)。
 * 表示の刻み (1/100) に丸めてから使うので、表示と音が必ず一致する。端 (0 / 1) は動かさない */
float fxm_curve(float t, float curve);
/* 表示用: "Lin" / "Log 25" / "Exp 100" */
void fxm_curve_format(float curve, char *buf, int len);
/* ON/OFFパラメータ用: 終端に達するまで開始側の値を保つ */
float fxm_map_switch(const fxm_row_t *row, int slot, float amount01);

/* sensible defaults: dry row volume = unity, others zeroed */
void fxm_patch_init(fxm_patch_t *p);

#ifdef __cplusplus
}
#endif
#endif
