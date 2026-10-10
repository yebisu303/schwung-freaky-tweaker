/* subfx_mod.c — Chorus / Phaser / Gate / Saturator (すべて insertタイプ)
 *
 * insertタイプの規約に従い、先頭が in_gain、末尾が out_gain。
 * どちらもホスト(fxmorph.c)が消費するため、ここでは set_param に来ない。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

/* ============================ Chorus ============================
 * 短い可変ディレイ(数ms〜)をLFOで揺らし、原音に重ねて厚みを出す。
 * L/RでLFO位相を90度ずらしてステレオ感を作る。
 */
#define CH_MAX_MS 40.0f

typedef struct {
    int sr;
    float *bufL, *bufR;
    int buflen, widx;
    float phase;
    float rate_n, depth_n, mix_n;
    /* Depth を動かすと遅延量が飛び、読み出し位置の不連続がジリジリという
     * ノイズになる。平滑化した値を使って追従させる。 */
    float depth_smooth;
    float mix_smooth;
} chorus_t;

static const sfx_param_desc_t P_CH[] = {
    { "rate",     "Rate",    "Hz", 0.05f, 8.f, 0.590f, 0 },  /* = 1.00Hz */
    { "depth",    "Depth",   "%",  0.f, 100.f, 1.0f, 0 },
    { "mix",      "Mix",     "%",  0.f, 100.f, 0.0f, 0 },     /* 選んだ時点では音を変えない */
    { "out_gain", "OutGain", "dB", 0.f, 2.f,   0.5f, 0 },
};

static float ch_rate_hz(float n) { return 0.05f * powf(160.f, sfx_clamp01(n)); }

static void *ch_create(int sr) {
    chorus_t *c = (chorus_t *)calloc(1, sizeof(chorus_t));
    c->sr = sr;
    c->buflen = (int)(CH_MAX_MS * 0.001f * sr) + 8;
    c->bufL = (float *)calloc((size_t)c->buflen, sizeof(float));
    c->bufR = (float *)calloc((size_t)c->buflen, sizeof(float));
    c->rate_n = P_CH[0].def_norm; c->depth_n = P_CH[1].def_norm; c->mix_n = P_CH[2].def_norm;
    c->depth_smooth = c->depth_n;
    c->mix_smooth = c->mix_n;
    return c;
}
static void ch_destroy(void *s) {
    chorus_t *c = (chorus_t *)s; if (!c) return;
    free(c->bufL); free(c->bufR); free(c);
}
static void ch_set_param(void *s, int i, float n) {
    chorus_t *c = (chorus_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: c->rate_n = n; break;
        case 1: c->depth_n = n; break;
        case 2: c->mix_n = n; break;
        default: break;
    }
}
static void ch_reset(void *s) {
    chorus_t *c = (chorus_t *)s;
    memset(c->bufL, 0, (size_t)c->buflen * sizeof(float));
    memset(c->bufR, 0, (size_t)c->buflen * sizeof(float));
    c->phase = 0.f;
    c->depth_smooth = c->depth_n;
    c->mix_smooth = c->mix_n;
}
static inline float ftap(const float *buf, int len, float pos) {
    while (pos < 0) pos += len;
    while (pos >= len) pos -= len;
    int i0 = (int)pos;
    int i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = pos - i0;
    return buf[i0] + (buf[i1] - buf[i0]) * fr;
}
static void ch_process(void *s, float *L, float *R, int frames) {
    chorus_t *c = (chorus_t *)s;
    float hz = ch_rate_hz(c->rate_n);
    float inc = 2.f * (float)M_PI * hz / (float)c->sr;
    float base = 0.008f * c->sr;                     /* 8ms */
    /* 30ms程度で追従させる。これで値を回してもノイズが出ない。 */
    float sm = 1.f - expf(-1.f / (0.030f * (float)c->sr));

    for (int n = 0; n < frames; n++) {
        c->depth_smooth += (c->depth_n - c->depth_smooth) * sm;
        c->mix_smooth   += (c->mix_n   - c->mix_smooth) * sm;
        float depth = c->depth_smooth * 0.006f * c->sr;   /* ±6ms */
        float mix = c->mix_smooth;

        c->bufL[c->widx] = L[n];
        c->bufR[c->widx] = R[n];
        float dl = base + depth * (0.5f + 0.5f * sinf(c->phase));
        float dr = base + depth * (0.5f + 0.5f * sinf(c->phase + 1.5708f));
        float wl = ftap(c->bufL, c->buflen, (float)c->widx - dl);
        float wr = ftap(c->bufR, c->buflen, (float)c->widx - dr);
        L[n] = L[n] * (1.f - mix * 0.5f) + wl * mix;
        R[n] = R[n] * (1.f - mix * 0.5f) + wr * mix;
        c->phase += inc;
        if (c->phase > 2.f * (float)M_PI) c->phase -= 2.f * (float)M_PI;
        if (++c->widx >= c->buflen) c->widx = 0;
    }
}
static void ch_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%.2fHz", ch_rate_hz(n)); break;
        case 1:
        case 2: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 3: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}
/* ロード時: 揺れ幅は最大のまま、Mix 0% → 100% で厚みが増していく */
static const sfx_load_preset_t CHORUS_PRESET[] = {
    { "rate", 0.590000f, 0.490001f },
    { "depth", 1.000000f, 1.000000f },
    { "mix", 0.000000f, 0.995000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_chorus = {
    .id = "chorus", .name = "Chorus",
    .n_params = 4, .params = P_CH,
    .create = ch_create, .destroy = ch_destroy,
    .set_param = ch_set_param, .set_tempo = 0,
    .process = ch_process, .reset = ch_reset,
    .format_value = ch_format,
    .load_preset = CHORUS_PRESET,
};

/* ============================ Phaser ============================
 * 全域通過フィルタ(allpass)を6段直列にし、そのカットオフをLFOで動かして
 * 原音と混ぜる。位相干渉でノッチが移動し「うねり」が出る。
 */
#define PH_STAGES 6

typedef struct {
    int sr;
    float apL[PH_STAGES], apR[PH_STAGES];
    float fbL, fbR;
    float phase;
    float rate_n, depth_n, fb_n, mix_n;
} phaser_t;

static const sfx_param_desc_t P_PH[] = {
    { "rate",     "Rate",    "Hz", 0.05f, 8.f, 0.590f, 0 },  /* = 1.00Hz */
    { "depth",    "Depth",   "%",  0.f, 100.f, 1.0f, 0 },
    { "feedback", "Feedback", "%",  0.f, 95.f,  0.4f, 0 },
    { "mix",      "Mix",     "%",  0.f, 100.f, 0.0f, 0 },     /* 選んだ時点では音を変えない */
    { "out_gain", "OutGain", "dB", 0.f, 2.f,   0.5f, 0 },
};

static void *ph_create(int sr) {
    phaser_t *p = (phaser_t *)calloc(1, sizeof(phaser_t));
    p->sr = sr;
    p->rate_n = P_PH[0].def_norm; p->depth_n = P_PH[1].def_norm;
    p->fb_n = P_PH[2].def_norm; p->mix_n = P_PH[3].def_norm;
    return p;
}
static void ph_destroy(void *s) { free(s); }
static void ph_set_param(void *s, int i, float n) {
    phaser_t *p = (phaser_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: p->rate_n = n; break;
        case 1: p->depth_n = n; break;
        case 2: p->fb_n = n; break;
        case 3: p->mix_n = n; break;
        default: break;
    }
}
static void ph_reset(void *s) {
    phaser_t *p = (phaser_t *)s;
    memset(p->apL, 0, sizeof(p->apL));
    memset(p->apR, 0, sizeof(p->apR));
    p->fbL = p->fbR = 0.f; p->phase = 0.f;
}
static void ph_process(void *s, float *L, float *R, int frames) {
    phaser_t *p = (phaser_t *)s;
    float hz = ch_rate_hz(p->rate_n);
    float inc = 2.f * (float)M_PI * hz / (float)p->sr;
    float fb = 0.95f * p->fb_n;
    float mix = p->mix_n;

    for (int n = 0; n < frames; n++) {
        float lfo = 0.5f + 0.5f * sinf(p->phase);
        /* 200Hz 〜 4kHz をLFOで掃引 */
        float fc = 200.f * powf(20.f, lfo * sfx_clamp01(p->depth_n));
        float d = tanf((float)M_PI * fc / (float)p->sr);
        float a = (d - 1.f) / (d + 1.f);

        float xl = L[n] + p->fbL * fb;
        float xr = R[n] + p->fbR * fb;
        for (int k = 0; k < PH_STAGES; k++) {
            float yl = a * xl + p->apL[k];
            p->apL[k] = xl - a * yl;
            xl = yl;
            float yr = a * xr + p->apR[k];
            p->apR[k] = xr - a * yr;
            xr = yr;
        }
        p->fbL = xl; p->fbR = xr;
        L[n] = L[n] * (1.f - mix * 0.5f) + xl * mix;
        R[n] = R[n] * (1.f - mix * 0.5f) + xr * mix;

        p->phase += inc;
        if (p->phase > 2.f * (float)M_PI) p->phase -= 2.f * (float)M_PI;
    }
}
static void ph_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%.2fHz", ch_rate_hz(n)); break;
        case 1:
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 2: snprintf(buf, (size_t)len, "%.0f%%", n * 95.f); break;
        case 4: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}
/* ロード時: Mix を 0% → 100% */
static const sfx_load_preset_t PHASER_PRESET[] = {
    { "rate", 0.455000f, 0.455000f },
    { "depth", 0.500000f, 0.500000f },
    { "feedback", 0.260000f, 0.260000f },
    { "mix", 0.000000f, 1.000000f },
    { "out_gain", 0.500000f, 0.375000f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_phaser = {
    .id = "phaser", .name = "Phaser",
    .n_params = 5, .params = P_PH,
    .create = ph_create, .destroy = ph_destroy,
    .set_param = ph_set_param, .set_tempo = 0,
    .process = ph_process, .reset = ph_reset,
    .format_value = ph_format,
    .load_preset = PHASER_PRESET,
};

/* ============================= Gate =============================
 * 入力レベルがしきい値を下回ったら閉じる。エンベロープ検出は
 * ピーク+リリース、開閉は Attack/Release で滑らかに。
 */
typedef struct {
    int sr;
    float env;      /* 入力エンベロープ */
    float gain;     /* 現在のゲート開度 */
    float thr_n, atk_n, rel_n, hold_n;
    float hold_count;
} gate_t;

static const sfx_param_desc_t P_GA[] = {
    { "thresh",   "Threshold",  "dB", 0.f, 1.f,    0.3f, 0, 600 },   /* 0.1dB刻み */
    { "attack",   "Attack",  "ms", 0.1f, 100.f, 0.1f, 0 },
    { "hold",     "Hold",    "ms", 0.f, 500.f,  0.2f, 0 },
    { "release",  "Release", "ms", 1.f, 1000.f, 0.4f, 0 },
    { "out_gain", "OutGain", "dB", 0.f, 2.f,    0.5f, 0 },
};

/* -60.0dB 〜 0.0dB を 0.1dB 刻みで量子化する (スイートスポットを追い込みやすくする) */
static float ga_thresh_db(float n) {
    float db = -60.f + 60.f * sfx_clamp01(n);
    return roundf(db * 10.f) / 10.f;
}
static float ga_thresh_lin(float n) { return powf(10.f, ga_thresh_db(n) / 20.f); }
static float ga_atk_ms(float n) { return 0.1f * powf(1000.f, sfx_clamp01(n)); }
static float ga_hold_ms(float n) { return 500.f * sfx_clamp01(n); }
static float ga_rel_ms(float n) { return 1.f * powf(1000.f, sfx_clamp01(n)); }

static void *ga_create(int sr) {
    gate_t *g = (gate_t *)calloc(1, sizeof(gate_t));
    g->sr = sr;
    g->thr_n = P_GA[0].def_norm; g->atk_n = P_GA[1].def_norm;
    g->hold_n = P_GA[2].def_norm; g->rel_n = P_GA[3].def_norm;
    return g;
}
static void ga_destroy(void *s) { free(s); }
static void ga_set_param(void *s, int i, float n) {
    gate_t *g = (gate_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: g->thr_n = n; break;
        case 1: g->atk_n = n; break;
        case 2: g->hold_n = n; break;
        case 3: g->rel_n = n; break;
        default: break;
    }
}
static void ga_reset(void *s) {
    gate_t *g = (gate_t *)s;
    g->env = 0.f; g->gain = 0.f; g->hold_count = 0.f;
}
static void ga_process(void *s, float *L, float *R, int frames) {
    gate_t *g = (gate_t *)s;
    float thr = ga_thresh_lin(g->thr_n);
    float atk = 1.f - expf(-1.f / (ga_atk_ms(g->atk_n) * 0.001f * g->sr));
    float rel = 1.f - expf(-1.f / (ga_rel_ms(g->rel_n) * 0.001f * g->sr));
    float env_rel = 1.f - expf(-1.f / (0.010f * g->sr));   /* 検出用 10ms */
    float hold_samples = ga_hold_ms(g->hold_n) * 0.001f * g->sr;

    for (int n = 0; n < frames; n++) {
        float in = fmaxf(fabsf(L[n]), fabsf(R[n]));
        if (in > g->env) g->env = in;
        else g->env += (in - g->env) * env_rel;

        int open = (g->env >= thr);
        if (open) g->hold_count = hold_samples;
        else if (g->hold_count > 0.f) { g->hold_count -= 1.f; open = 1; }

        float target = open ? 1.f : 0.f;
        g->gain += (target - g->gain) * (target > g->gain ? atk : rel);

        L[n] *= g->gain;
        R[n] *= g->gain;
    }
}
static void ga_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%.1fdB", ga_thresh_db(n)); break;
        case 1: snprintf(buf, (size_t)len, "%.1fms", ga_atk_ms(n)); break;
        case 2: snprintf(buf, (size_t)len, "%.0fms", ga_hold_ms(n)); break;
        case 3: snprintf(buf, (size_t)len, "%.0fms", ga_rel_ms(n)); break;
        case 4: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}
static const sfx_load_preset_t GATE_PRESET[] = {
    { "thresh", 0.000000f, 0.799167f },
    { "attack", 0.100000f, 0.000000f },
    { "hold", 0.200000f, 0.082500f },
    { "release", 0.400000f, 0.395000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_gate = {
    .id = "gate", .name = "NoiseGate",
    .n_params = 5, .params = P_GA,
    .create = ga_create, .destroy = ga_destroy,
    .set_param = ga_set_param, .set_tempo = 0,
    .process = ga_process, .reset = ga_reset,
    .format_value = ga_format,
    .load_preset = GATE_PRESET,
};

/* =========================== Saturator ===========================
 * Drive で入力を持ち上げ、Character で歪みの質を選ぶ。
 *   0.0 = tube風(非対称・偶数次倍音多め)
 *   1.0 = tape/fuzz風(対称・強めのクリップ)
 * 出力は自動でレベル補正し、Mix で原音と混ぜる。
 */
typedef struct {
    int sr;
    float drive_n, char_n, tone_n, mix_n;
    float lpL, lpR;     /* トーン用 */
    float dcL, dcR;     /* DCブロッカ */
    float dcxL, dcxR;
} sat_t;

/* InGain は使用頻度が低いので OutGain の直前に置く (v0.38) */
static const sfx_param_desc_t P_SA[] = {
    { "drive",    "Drive",   "",   1.f, 40.f,  0.0f, 0 },   /* 選んだ時点では歪ませない */
    /* v1.9.32: Common へ (ユーザー指示)。モーフィングしない単一値。旧パッチの開始・終了値は開始値を採用 (patches.c) */
    { "char",     "Chara",    "",   0.f, 1.f,   0.f,  0, 0, 1 },
    { "tone",     "Tone",    "Hz", 1000.f, 18000.f, 1.0f, 0 },
    { "mix",      "Mix",     "%",  0.f, 100.f, 1.0f, 0 },
    { "in_gain",  "InGain",  "dB", 0.f, 1.f,   1.0f, 0 },
    { "out_gain", "OutGain", "dB", 0.f, 2.f,   0.5f, 0 },
};

static void *sa_create(int sr) {
    sat_t *t = (sat_t *)calloc(1, sizeof(sat_t));
    t->sr = sr;
    t->drive_n = P_SA[0].def_norm; t->char_n = P_SA[1].def_norm;
    t->tone_n = P_SA[2].def_norm; t->mix_n = P_SA[3].def_norm;
    return t;
}
static void sa_destroy(void *s) { free(s); }
static void sa_set_param(void *s, int i, float n) {
    sat_t *t = (sat_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: t->drive_n = n; break;
        case 1: t->char_n = n; break;
        case 2: t->tone_n = n; break;
        case 3: t->mix_n = n; break;
        /* 4 = in_gain, 5 = out_gain はホストが消費 */
        default: break;
    }
}
static void sa_reset(void *s) {
    sat_t *t = (sat_t *)s;
    t->lpL = t->lpR = t->dcL = t->dcR = t->dcxL = t->dcxR = 0.f;
}
/* 実測(220Hz正弦, -12dBFS)から求めた平坦化補正(dB)。
 * これを掛けると Drive を動かしても出力レベルがほぼ一定になる。
 * その上で -10dB * drive_n の意図的な減衰を別途掛ける。 */
static float sat_gain_correction(float dn) {
    static const float corr_db[11] = {
        1.94f, -4.43f, -4.85f, -4.56f, -4.21f, -3.89f,
        -3.61f, -3.37f, -3.16f, -2.98f, -2.81f
    };
    float x = dn * 10.f;
    int i = (int)x;
    if (i < 0) i = 0;
    if (i > 9) { i = 9; x = 10.f; }
    float fr = x - (float)i;
    float db = corr_db[i] + (corr_db[i + 1] - corr_db[i]) * fr;
    return powf(10.f, db / 20.f);
}

static inline float sat_shape(float x, float ch) {
    float tube = tanhf(x) + 0.12f * x * x * expf(-fabsf(x));  /* 非対称 */
    float tape = x / (1.f + fabsf(x));                        /* 対称・柔らかい */
    tape = tanhf(tape * 1.6f);
    return tube * (1.f - ch) + tape * ch;
}
static void sa_process(void *s, float *L, float *R, int frames) {
    sat_t *t = (sat_t *)s;
    float drive = 1.f + 39.f * t->drive_n;
    float ch = sfx_clamp01(t->char_n);
    /* 音量補正。対数ベースの粗補正だけでは Drive 中域で +3〜5dB 膨らむため、
     * 実測(220Hz正弦, -12dBFS)から求めた補正カーブを重ねて、
     * 「Drive 0 で 0dB → Drive 最大(40x) で -10dB」の直線的な減衰にしている。 */
    float dn = sfx_clamp01(t->drive_n);
    float makeup = 1.f / (0.6f + 0.9f * logf(1.f + drive));
    makeup *= sat_gain_correction(dn);                 /* 音量を平坦化 */
    makeup *= powf(10.f, -10.f * dn / 20.f);           /* Drive最大で -10dB */
    float fc = 1000.f * powf(18.f, sfx_clamp01(t->tone_n));
    float a = 1.f - expf(-2.f * (float)M_PI * fc / (float)t->sr);
    float mix = t->mix_n;
    float dc = 1.f - expf(-2.f * (float)M_PI * 20.f / (float)t->sr);

    for (int n = 0; n < frames; n++) {
        float dryL = L[n], dryR = R[n];
        float wl = sat_shape(dryL * drive, ch) * makeup;
        float wr = sat_shape(dryR * drive, ch) * makeup;

        /* トーン(高域を落とす) */
        t->lpL += a * (wl - t->lpL);
        t->lpR += a * (wr - t->lpR);
        wl = t->lpL; wr = t->lpR;

        /* 非対称歪みで出るDC成分を除去 */
        t->dcL += dc * (wl - t->dcL);
        t->dcR += dc * (wr - t->dcR);
        wl -= t->dcL; wr -= t->dcR;

        L[n] = dryL * (1.f - mix) + wl * mix;
        R[n] = dryR * (1.f - mix) + wr * mix;
    }
}
static void sa_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%.1fx", 1.f + 39.f * n); break;
        case 1: snprintf(buf, (size_t)len, "%s", n < 0.05f ? "Tube"
                          : (n > 0.95f ? "Tape" : "Mix")); break;
        case 2: {
            float fc = 1000.f * powf(18.f, n);
            snprintf(buf, (size_t)len, "%.1fkHz", fc / 1000.f);
            break;
        }
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;   /* Mix */
        case 4: sfx_format_gain(buf, len, sfx_in_gain(n)); break;         /* InGain */
        case 5: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}
/* ロード時: Drive 1.0x → 12.0x (歪みが徐々に増す)
 *   drive: 1 + 39n → 12.0x = (12-1)/39 ≒ 0.28205 */
static const sfx_load_preset_t SATURATOR_PRESET[] = {
    { "drive", 0.000000f, 0.282050f },
    { "char", 0.000000f, 0.000000f },
    { "tone", 1.000000f, 1.000000f },
    { "mix", 0.000000f, 1.000000f },
    { "in_gain", 1.000000f, 1.000000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_saturator = {
    .id = "saturator", .name = "Saturator",
    .n_params = 6, .params = P_SA,
    .create = sa_create, .destroy = sa_destroy,
    .set_param = sa_set_param, .set_tempo = 0,
    .process = sa_process, .reset = sa_reset,
    .format_value = sa_format,
    .load_preset = SATURATOR_PRESET,
};
