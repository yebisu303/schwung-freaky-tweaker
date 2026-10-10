/* subfx_bitcrush.c — ビットクラッシャー (ビット深度低減 + サンプルレート低減)
 * Params (encoders 2..7):
 *   0 bits   16bit → 1bit (連続。中間値はディザなし量子化の粗さとして効く)
 *   1 rate   ダウンサンプル 1x..64x (log, sample&hold)
 *   2 wet    0..100%
 */
#include <stdlib.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

typedef struct {
    int sr;
    float bits_n, rate_n, wet_n;
    /* sample & hold state */
    float phase;      /* accumulates 1/factor per sample */
    float holdL, holdR;
} bc_t;

static const sfx_param_desc_t P[] = {
    { "bits",     "Bits",    "bit", 1.f, 16.f, 0.0f, 0 },  /* norm0 = 16bit(劣化なし) */
    { "rate",     "Rate",    "x",   1.f, 64.f, 0.0f, 0 },
    /* Mix: 原音との混ぜ具合。内部では以前から wet として持っていたが、
     * 100% 固定だったので操作できるようにした (v1.8.5)。 */
    { "mix",      "Mix",     "%",   0.f, 100.f, 1.0f, 0 },
    { "out_gain", "OutGain", "dB",  0.f, 2.f,  0.5f, 0 },
};

static float bits_of(float n) { return 16.f - 15.f * sfx_clamp01(n); }        /* 16..1 */
static float factor_of(float n) { return powf(64.f, sfx_clamp01(n)); }        /* 1..64 */

static void *bc_create(int sr) {
    bc_t *b = (bc_t *)calloc(1, sizeof(bc_t));
    b->sr = sr;
    b->bits_n = P[0].def_norm; b->rate_n = P[1].def_norm; b->wet_n = P[2].def_norm;
    b->phase = 1.f; /* 最初のサンプルを即ホールド */
    return b;
}
static void bc_destroy(void *s) { free(s); }
static void bc_set_param(void *s, int i, float n) {
    bc_t *b = (bc_t *)s; n = sfx_clamp01(n);
    switch (i) {
        /* 3 = out_gain はホストが消費 */
        case 0: b->bits_n = n; break;
        case 1: b->rate_n = n; break;
        case 2: b->wet_n = n; break;
        default: break;
    }
}
static void bc_reset(void *s) {
    bc_t *b = (bc_t *)s;
    b->phase = 1.f; b->holdL = b->holdR = 0.f;
}

static void bc_process(void *s, float *L, float *R, int frames) {
    bc_t *b = (bc_t *)s;
    float bits = bits_of(b->bits_n);
    float levels = powf(2.f, bits - 1.f);   /* 量子化ステップ数/2 (±1レンジ) */
    float inv = 1.f / levels;
    float step = 1.f / factor_of(b->rate_n);
    float wet = b->wet_n;

    for (int n = 0; n < frames; n++) {
        b->phase += step;
        if (b->phase >= 1.f) {
            b->phase -= 1.f;
            /* 量子化してホールド */
            b->holdL = rintf(L[n] * levels) * inv;
            b->holdR = rintf(R[n] * levels) * inv;
        }
        L[n] = L[n] * (1.f - wet) + b->holdL * wet;
        R[n] = R[n] * (1.f - wet) + b->holdR * wet;
    }
}

static void bc_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%.1fbit", bits_of(n)); break;
        case 1: snprintf(buf, (size_t)len, "%.1fx", factor_of(n)); break;
        case 2: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 3: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}

static const sfx_load_preset_t BITCRUSH_PRESET[] = {
    { "bits", 0.000000f, 0.535000f },
    { "rate", 0.000000f, 0.599170f },
    { "mix", 1.000000f, 1.000000f },       /* 従来どおり常に 100% */
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_bitcrush = {
    .id = "bitcrush", .name = "BitCrush",
    .n_params = 4, .params = P,
    .create = bc_create, .destroy = bc_destroy,
    .set_param = bc_set_param, .set_tempo = 0,
    .process = bc_process, .reset = bc_reset,
    .format_value = bc_format,
    .load_preset = BITCRUSH_PRESET,
};
