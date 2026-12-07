/* subfx_eq3.c — 3Band EQ (v1.9.32、Insert)
 *
 * ハイシェルフ / ピーク / ローシェルフの 3 段 (RBJ Audio EQ Cookbook の双二次フィルタ、直列)。
 *   Morph  : Low / Mid / Hi … 各バンドのゲイン (-26dB〜+6dB、既定 ±0dB、0.1dB 刻み)
 *   Common : FreqLow 50Hz〜5kHz   (既定 303Hz、ローシェルフの基準周波数)
 *            FreqMid 30Hz〜20kHz  (既定 909Hz、ピークの中心周波数)
 *            FreqHi  200Hz〜18kHz (既定 2.5kHz、ハイシェルフの基準周波数)
 *   並びは v1.11.0 で Hi / Mid / Low から Low / Mid / Hi へ逆にした (ユーザー指示 2026-12-05)。
 *   パッチのファイルは key (hi / mid / low / f_hi / f_mid / f_low) で読むので、既存のパッチの値はずれない。
 *   Q は 3 バンドとも 0.71 固定 (v1.9.32 で QHi / QMid / QLow として一時的に出して実機で調整 →
 *   ユーザーが「全て初期値の 0.71 で OK」と決定し、v1.9.33 で Common から外して内部の定数にした)。
 *   ※ ユーザーの原案では FreqHi 50〜5kHz / FreqLow 200〜1.8kHz (既定 2.5kHz) だったが、
 *     既定値が範囲外なので「Hi と Low の入れ替え + 1.8kHz は 18kHz」と解釈した (ユーザー承認: v1.9.32)。
 *
 * InGain / OutGain / Mix は持たない (ユーザー指定のパラメータのみ)。Insert として扱うため force_insert を立てる。
 * FX Focus は出さない (no_focus)。Amt Curve は他の FX と同じく Common の先頭 (v1.9.32 の暫定では最後だった)。
 *
 * ゲインが 0dB のとき、シェルフもピークも係数が恒等 (b = a) になるので、既定のままなら素通しと同じ音になる。
 * パラメータはブロック内で 16 サンプルごとに係数を作り直し、その間は目標へ 5ms で追従させる
 * (FX Amount で連続的にモーフィングしてもジッパーノイズが出ないように)。
 */
#include "subfx.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

enum { P_LOW = 0, P_MID, P_HI, P_FLOW, P_FMID, P_FHI, EQ_NP };

#define EQ_G_MIN   (-26.f)
#define EQ_G_MAX   (6.f)
#define EQ_Q       0.71f    /* 3 バンド共通の Q (v1.9.33 で固定) */
#define EQ_SUB     16

static const float F_MIN[3] = { 200.f, 30.f, 50.f };      /* Hi / Mid / Low */
static const float F_MAX[3] = { 18000.f, 20000.f, 5000.f };

/* パラメータ表。周波数は対数軸 (f = min * (max/min)^n)。既定値の norm は n = ln(f/min) / ln(max/min) で求めた値 */
static const sfx_param_desc_t P_EQ[EQ_NP] = {
    { "low",  "Low",     "dB", -26.f, 6.f, 0.8125f, 0, 320, 0 },      /* 0dB = 26/32。320 段 = 0.1dB 刻み */
    { "mid",  "Mid",     "dB", -26.f, 6.f, 0.8125f, 0, 320, 0 },
    { "hi",   "Hi",      "dB", -26.f, 6.f, 0.8125f, 0, 320, 0 },
    { "f_low","FreqLow", "Hz", 50.f,  5000.f,  0.391236f, 0, 0, 1 },  /* 303Hz */
    { "f_mid","FreqMid", "Hz", 30.f,  20000.f, 0.524607f, 0, 0, 1 },  /* 909Hz */
    { "f_hi", "FreqHi",  "Hz", 200.f, 18000.f, 0.561297f, 0, 0, 1 },  /* 2.5kHz */
};

typedef struct { float b0, b1, b2, a1, a2; } bq_c;
typedef struct { float z1, z2; } bq_s;

typedef struct {
    int sr;
    float n[EQ_NP];          /* 目標 (norm) */
    float cur[EQ_NP];        /* 追従中の値 (norm) */
    int primed;
    bq_c c[3];
    bq_s s[3][2];            /* [band][ch] */
} eq_t;

static float eq_gain_db(float n) { return EQ_G_MIN + (EQ_G_MAX - EQ_G_MIN) * sfx_clamp01(n); }
static float eq_freq(int band, float n) { return F_MIN[band] * powf(F_MAX[band] / F_MIN[band], sfx_clamp01(n)); }

/* type: 0 = ハイシェルフ, 1 = ピーク, 2 = ローシェルフ (RBJ) */
static void bq_design(bq_c *o, int type, float fs, float f, float q, float gdb) {
    if (f > 0.47f * fs) f = 0.47f * fs;
    float A = powf(10.f, gdb / 40.f);
    float w0 = 2.f * (float)M_PI * f / fs;
    float cw = cosf(w0), sw = sinf(w0);
    float al = sw / (2.f * q);
    float b0, b1, b2, a0, a1, a2;
    if (type == 1) {
        b0 = 1.f + al * A; b1 = -2.f * cw; b2 = 1.f - al * A;
        a0 = 1.f + al / A; a1 = -2.f * cw; a2 = 1.f - al / A;
    } else {
        float sa = 2.f * sqrtf(A) * al;
        if (type == 0) {
            b0 = A * ((A + 1.f) + (A - 1.f) * cw + sa);
            b1 = -2.f * A * ((A - 1.f) + (A + 1.f) * cw);
            b2 = A * ((A + 1.f) + (A - 1.f) * cw - sa);
            a0 = (A + 1.f) - (A - 1.f) * cw + sa;
            a1 = 2.f * ((A - 1.f) - (A + 1.f) * cw);
            a2 = (A + 1.f) - (A - 1.f) * cw - sa;
        } else {
            b0 = A * ((A + 1.f) - (A - 1.f) * cw + sa);
            b1 = 2.f * A * ((A - 1.f) - (A + 1.f) * cw);
            b2 = A * ((A + 1.f) - (A - 1.f) * cw - sa);
            a0 = (A + 1.f) + (A - 1.f) * cw + sa;
            a1 = -2.f * ((A - 1.f) + (A + 1.f) * cw);
            a2 = (A + 1.f) + (A - 1.f) * cw - sa;
        }
    }
    o->b0 = b0 / a0; o->b1 = b1 / a0; o->b2 = b2 / a0; o->a1 = a1 / a0; o->a2 = a2 / a0;
}

static void eq_update(eq_t *t) {
    bq_design(&t->c[0], 0, (float)t->sr, eq_freq(0, t->cur[P_FHI]),  EQ_Q,  eq_gain_db(t->cur[P_HI]));
    bq_design(&t->c[1], 1, (float)t->sr, eq_freq(1, t->cur[P_FMID]), EQ_Q, eq_gain_db(t->cur[P_MID]));
    bq_design(&t->c[2], 2, (float)t->sr, eq_freq(2, t->cur[P_FLOW]), EQ_Q, eq_gain_db(t->cur[P_LOW]));
}

static void *eq_create(int sr) {
    eq_t *t = (eq_t *)calloc(1, sizeof(eq_t));
    if (!t) return 0;
    t->sr = sr;
    for (int i = 0; i < EQ_NP; i++) t->n[i] = t->cur[i] = P_EQ[i].def_norm;
    eq_update(t);
    return t;
}
static void eq_destroy(void *s) { free(s); }
static void eq_set_param(void *s, int i, float n) {
    eq_t *t = (eq_t *)s;
    if (i < 0 || i >= EQ_NP) return;
    t->n[i] = sfx_clamp01(n);
    if (!t->primed) t->cur[i] = t->n[i];      /* 生成直後の最初の値は追従させずに入れる */
}
static void eq_reset(void *s) {
    eq_t *t = (eq_t *)s;
    memset(t->s, 0, sizeof(t->s));
}

static inline float bq_run(const bq_c *c, bq_s *st, float x) {
    float y = c->b0 * x + st->z1;
    st->z1 = c->b1 * x - c->a1 * y + st->z2;
    st->z2 = c->b2 * x - c->a2 * y;
    return y;
}

static void eq_process(void *s, float *L, float *R, int frames) {
    eq_t *t = (eq_t *)s;
    if (!t->primed) { t->primed = 1; eq_update(t); }
    /* 16 サンプルごとに目標へ近づけ、変化があれば係数を作り直す (時定数 5ms) */
    const float a = 1.f - expf(-(float)EQ_SUB / (0.005f * (float)t->sr));
    for (int base = 0; base < frames; base += EQ_SUB) {
        int moved = 0;
        for (int i = 0; i < EQ_NP; i++) {
            float d = t->n[i] - t->cur[i];
            if (d != 0.f) {
                if (fabsf(d) < 1e-5f) t->cur[i] = t->n[i]; else t->cur[i] += a * d;
                moved = 1;
            }
        }
        if (moved) eq_update(t);
        int end = base + EQ_SUB; if (end > frames) end = frames;
        for (int n = base; n < end; n++) {
            float l = L[n], r = R[n];
            for (int b = 0; b < 3; b++) {
                l = bq_run(&t->c[b], &t->s[b][0], l);
                r = bq_run(&t->c[b], &t->s[b][1], r);
            }
            /* 無音へ減衰していく尾の非正規化数を避ける */
            L[n] = (fabsf(l) < 1e-20f) ? 0.f : l;
            R[n] = (fabsf(r) < 1e-20f) ? 0.f : r;
        }
    }
}

static void eq_fmt_freq(char *buf, int len, float f) {
    if (f >= 10000.f)     snprintf(buf, (size_t)len, "%.1fkHz", f / 1000.f);
    else if (f >= 1000.f) snprintf(buf, (size_t)len, "%.2fkHz", f / 1000.f);
    else                  snprintf(buf, (size_t)len, "%.0fHz", f);
}
static void eq_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case P_HI: case P_MID: case P_LOW: {
            float g = eq_gain_db(n);
            if (fabsf(g) < 0.05f) snprintf(buf, (size_t)len, "0.0dB");
            else snprintf(buf, (size_t)len, "%+.1fdB", g);
            break;
        }
        case P_FHI:  eq_fmt_freq(buf, len, eq_freq(0, n)); break;
        case P_FMID: eq_fmt_freq(buf, len, eq_freq(1, n)); break;
        case P_FLOW: eq_fmt_freq(buf, len, eq_freq(2, n)); break;
        default: buf[0] = 0; break;
    }
}

/* ロード時: Low だけ 0dB → -26dB (ユーザー指定)。Hi / Mid は 0dB のまま */
static const sfx_load_preset_t EQ3_PRESET[] = {
    { "hi",  0.8125f, 0.8125f },
    { "mid", 0.8125f, 0.8125f },
    { "low", 0.8125f, 0.0f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_eq3 = {
    .id = "eq3", .name = "3Band EQ",
    .n_params = EQ_NP, .params = P_EQ,
    .create = eq_create, .destroy = eq_destroy,
    .set_param = eq_set_param, .set_tempo = 0,
    .process = eq_process, .reset = eq_reset,
    .format_value = eq_format,
    .load_preset = EQ3_PRESET,
    .force_insert = 1, .no_focus = 1,
};
