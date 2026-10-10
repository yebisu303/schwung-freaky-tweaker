#include <string.h>
#include <stdio.h>
#include <math.h>
#include "mapping.h"

/* ON/OFF を切り替えるだけのパラメータ(Syncなど)は、中間値に意味がない。
 * 線形補間すると 0.5 付近で意図せず ON になり、そこから拍長へ飛んでしまう。
 * 「その端点に達した時点で切り替わる」ようにするため、
 * 終端に到達するまでは開始側の値を保つ。 */
float fxm_map_switch(const fxm_row_t *row, int slot, float amount01) {
    if (slot < 0 || slot >= FXM_N_SLOTS) return 0.f;
    float sv = row->start_val[slot];
    float ev = row->end_val[slot];
    if (row->start_pos < 0 || row->end_pos < 0 || row->end_pos <= row->start_pos)
        return sv;
    float ep = fxm_pad_pos(row->end_pos);
    return (amount01 >= ep) ? ev : sv;
}

float fxm_map_value(const fxm_row_t *row, int slot, float amount01) {
    if (slot < 0 || slot >= FXM_N_SLOTS) return 0.f;
    float sv = row->start_val[slot];
    float ev = row->end_val[slot];
    if (row->start_pos < 0 || row->end_pos < 0 || row->end_pos <= row->start_pos)
        return sv; /* range unset → static */
    float sp = fxm_pad_pos(row->start_pos);
    float ep = fxm_pad_pos(row->end_pos);
    if (amount01 <= sp) return sv;
    if (amount01 >= ep) return ev;
    float t = (amount01 - sp) / (ep - sp);
    t = fxm_curve(t, row->amt_curve);
    return sv + (ev - sv) * t;
}

static float grid_snap(float v, int steps) {
    if (steps <= 0) return v;
    if (v < 0.f) v = 0.f;
    if (v > 1.f) v = 1.f;
    return (float)(int)(v * (float)steps + 0.5f) / (float)steps;
}
float fxm_map_value_grid(const fxm_row_t *row, int slot, float amount01, int steps) {
    if (slot < 0 || slot >= FXM_N_SLOTS) return 0.f;
    fxm_row_t tmp = *row;
    tmp.start_val[slot] = grid_snap(row->start_val[slot], steps);
    tmp.end_val[slot]   = grid_snap(row->end_val[slot], steps);
    return fxm_map_value(&tmp, slot, amount01);
}

/* ---- Amt Curve (v1.9.9) ----
 * y = (e^(k t) - 1) / (e^k - 1)。k = 0 でリニア、k < 0 で Log 寄り (序盤で大きく動く)、
 * k > 0 で Exp 寄り (終盤で大きく動く)。両端の強さは k = ±5:
 *     Log 100: FX Amount を範囲の 25% 回すと変化量の 72% (50% で 92%)
 *     Exp 100:                       同 1.7% (50% で 7.6%)
 * 1/100 刻みに丸めてから使う (表示 "Lin" のときは厳密にリニア。ノブの加速や Shift の微調整で
 * 半端な値になっても、表示と音がずれない)。 */
#define FXM_CURVE_K 5.0f
static int curve_step(float curve) {
    float c = curve < -1.f ? -1.f : (curve > 1.f ? 1.f : curve);
    return (int)lroundf(c * 100.f);
}
float fxm_curve(float t, float curve) {
    int d = curve_step(curve);
    if (d == 0) return t;
    if (t <= 0.f) return 0.f;
    if (t >= 1.f) return 1.f;
    float k = -FXM_CURVE_K * (float)d / 100.f;       /* 右 (Log) = k 負 */
    return (expf(k * t) - 1.f) / (expf(k) - 1.f);
}
void fxm_curve_format(float curve, char *buf, int len) {
    int d = curve_step(curve);
    if (d == 0)     snprintf(buf, (size_t)len, "Lin");
    else if (d > 0) snprintf(buf, (size_t)len, "Log %d", d);
    else            snprintf(buf, (size_t)len, "Exp %d", -d);
}

void fxm_patch_init(fxm_patch_t *p) {
    memset(p, 0, sizeof(*p));
    for (int r = 0; r < FXM_N_ROWS; r++) {
        p->rows[r].start_pos = -1;
        p->rows[r].end_pos = -1;
        p->rows[r].fx_focus = 0.5f;      /* Flat = 全域が FX の対象 */
        p->rows[r].amt_curve = 0.f;      /* リニア */
        p->rows[r].amt_knob = 7;         /* K8 (v1.9.42) */
    }
    /* 原音は常時ユニティゲイン(範囲未設定の静的値として) */
    p->rows[0].start_val[0] = 1.0f;
    p->rows[0].end_val[0] = 1.0f;
    p->used = 1;
    p->modified = 0;
    /* デフォルトのパッド色 (Azure Blue 相当のRGB) */
    p->col_r = 0x31; p->col_g = 0xAD; p->col_b = 0xFF;
}
