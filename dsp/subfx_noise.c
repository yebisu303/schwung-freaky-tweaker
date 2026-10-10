/* subfx_noise.c — Noise Generator (Sound Generator / OSC)
 *
 * ビルドアップ/ライザー用のノイズ音源。原音はそのまま通し、ノイズを足す。
 * Dub Siren と同じゲート型 (パッチが有効な間だけ鳴る)。
 *
 *   ・Shape  … White / Pink / Brown を連続で選ぶ (v1.9.33 で Common へ。モーフィングしない)
 *   ・Filter … 左で LPF (下限 100Hz)、中央で素通し、右で HPF (上限 8kHz)。レゾナンス固定
 *   ・Delay  … 内蔵ディレイ。Time は拍数指定のみ (BPM 同期)、Fdbk で余韻を残す
 *              Delay Send (Common、0〜100%、既定 100% = v1.9.32 までの送り量。v1.9.33) でディレイへ送る量を決める
 *   ・Volume … -inf〜0dB
 *
 * ゲートを離してもディレイの余韻は Fdbk に従って減衰しながら残る。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

#define NZ_MAX_DELAY_SEC 4.f
#define NZ_MIN_DIV       1      /* Triplet Off の一覧で 1/64 から */

typedef struct {
    int sr;
    unsigned rng;
    float pink[7];              /* Paul Kellet 法の状態 */
    float brown;
    float shape_n, filt_n, time_n, fb_n, vol_n, triplet_n, send_n;
    float bpm;
    int gate;
    /* フィルタ (2次、Q固定) */
    float lp1, lp2, hp1, hp2;
    /* ディレイ */
    float *dly; int dlylen, dlyw;
    float cur_dly;
    float vol_s;
} nz_t;

static const sfx_param_desc_t P[] = {
    { "shape",  "Shape",     "",  0.f, 2.f,   0.5f, 0, 0, 1 },   /* White→Pink→Brown。Common (v1.9.33、ユーザー指示) */
    { "filter", "Filter",    "",  0.f, 1.f,   0.5f, 0 },
    { "time",   "Delay Time","",  0.f, 1.f,   0.4f, 1 },   /* 1/8D (Triplet Off、1/64 からの一覧で 4/10) */
    { "fdbk",   "Delay Fdbk","%", 0.f, 95.f,  0.4f, 0 },
    { "volume", "Volume",    "dB",0.f, 1.f,   0.0f, 0 },
    { "dsend",  "Delay Send","%", 0.f, 100.f, 1.0f, 0, 100, 1 }, /* Common (v1.9.33)。100% = 従来の送り量。1% 刻み */
    { "triplet","Triplet",   "",  0.f, 1.f,   0.f,  0, 0, 1 },   /* Common (v1.9.20)。Delay Time の一覧を三連符に */
};
static const sfx_load_preset_t NZ_PRESET[] = {
    { "volume", 0.0f, 1.0f },
    { 0, 0, 0 }
};

/* Delay Time は Triplet Off の一覧の 1/64 から (NZ_MIN_DIV = 1)。Triplet On は 1/24 から (v1.9.20) */
/* Filter: 0 → LPF 100Hz, 0.5 → 素通し, 1 → HPF 8kHz。対数で動かす */
static void nz_filter_hz(float n, float *lp_hz, float *hp_hz) {
    n = sfx_clamp01(n);
    if (n < 0.5f) { float t = 1.f - n * 2.f; *lp_hz = 18000.f * powf(100.f / 18000.f, t); *hp_hz = 0.f; }
    else          { float t = (n - 0.5f) * 2.f; *lp_hz = 0.f; *hp_hz = 20.f * powf(8000.f / 20.f, t); }
}

static void *nz_create(int sr) {
    nz_t *z = (nz_t *)calloc(1, sizeof(nz_t));
    z->sr = sr; z->rng = 0x3A5C9E1Fu; z->bpm = 120.f;
    z->shape_n = 0.5f; z->filt_n = 0.5f; z->time_n = 0.4f; z->fb_n = 0.4f; z->send_n = 1.f;
    z->dlylen = (int)(NZ_MAX_DELAY_SEC * sr) + 64;
    z->dly = (float *)calloc((size_t)z->dlylen, sizeof(float));
    return z;
}
static void nz_destroy(void *s) { nz_t *z = (nz_t *)s; if (!z) return; free(z->dly); free(z); }
static void nz_reset(void *s) {
    nz_t *z = (nz_t *)s;
    memset(z->pink, 0, sizeof z->pink); z->brown = 0.f;
    z->lp1 = z->lp2 = z->hp1 = z->hp2 = 0.f;
    memset(z->dly, 0, (size_t)z->dlylen * sizeof(float)); z->dlyw = 0; z->cur_dly = 0.f;
}
static void nz_release(void *s) { ((nz_t *)s)->gate = 0; }
static void nz_set_gate(void *s, int on) { ((nz_t *)s)->gate = on ? 1 : 0; }
static void nz_set_tempo(void *s, float bpm) { ((nz_t *)s)->bpm = bpm; }
static void nz_set(void *s, int i, float n) {
    nz_t *z = (nz_t *)s; n = sfx_clamp01(n);
    switch (i) { case 0: z->shape_n = n; break; case 1: z->filt_n = n; break; case 2: z->time_n = n; break;
                 case 3: z->fb_n = n; break; case 4: z->vol_n = n; break; case 5: z->send_n = n; break;
                 case 6: z->triplet_n = n; break; default: break; }
}

static inline float nz_white(nz_t *z) {
    z->rng = z->rng * 1664525u + 1013904223u;
    return (float)((z->rng >> 8) & 0xFFFFFF) / 8388608.f - 1.f;
}
/* Paul Kellet の近似ピンクノイズ */
static inline float nz_pink(nz_t *z, float w) {
    float *b = z->pink;
    b[0] = 0.99886f * b[0] + w * 0.0555179f;
    b[1] = 0.99332f * b[1] + w * 0.0750759f;
    b[2] = 0.96900f * b[2] + w * 0.1538520f;
    b[3] = 0.86650f * b[3] + w * 0.3104856f;
    b[4] = 0.55000f * b[4] + w * 0.5329522f;
    b[5] = -0.7616f * b[5] - w * 0.0168980f;
    float p = b[0] + b[1] + b[2] + b[3] + b[4] + b[5] + b[6] + w * 0.5362f;
    b[6] = w * 0.115926f;
    return p * 0.11f;
}
static inline float nz_brown(nz_t *z, float w) {
    z->brown = (z->brown + 0.02f * w) / 1.02f;
    return z->brown * 3.5f;
}

static void nz_process(void *s, float *L, float *R, int frames) {
    nz_t *z = (nz_t *)s;
    const float sr = (float)z->sr;
    float lp_hz, hp_hz; nz_filter_hz(z->filt_n, &lp_hz, &hp_hz);
    float lp_a = lp_hz > 0.f ? 1.f - expf(-2.f * (float)M_PI * lp_hz / sr) : 1.f;
    float hp_a = hp_hz > 0.f ? 1.f - expf(-2.f * (float)M_PI * hp_hz / sr) : 0.f;
    /* ディレイ時間 (拍) */
    float bpm = z->bpm > 20.f ? z->bpm : 120.f;
    float dly_t = sfx_div_q(z->time_n, sfx_triplet_on(z->triplet_n), NZ_MIN_DIV) * (60.f / bpm) * sr;
    float dmax = (float)(z->dlylen - 4); if (dly_t > dmax) dly_t = dmax; if (dly_t < 8.f) dly_t = 8.f;
    if (z->cur_dly <= 0.f) z->cur_dly = dly_t;
    float glide = expf(-1.f / (0.050f * sr));
    float fb = sfx_clamp01(z->fb_n) * 0.95f;
    float send = sfx_clamp01(z->send_n);
    float shape = sfx_clamp01(z->shape_n) * 2.f;      /* 0..2 */
    /* Volume カーブ。
     * 1.5乗だと中央付近で音量が膨らんで感じられたので、より緩やかな指数に。
     * (無音→フィルタ開放しながら上げていく使い方で、中央が持ち上がらないように) */
    float vn = sfx_clamp01(z->vol_n);
    float vol_t = (vn <= 0.001f) ? 0.f : 0.5f * (expf(3.5f * vn) - 1.f) / (expf(3.5f) - 1.f);
    float vs = 1.f - expf(-1.f / (0.010f * sr));

    for (int n = 0; n < frames; n++) {
        z->vol_s += vs * (vol_t - z->vol_s);
        /* ノイズ生成 (ゲートON の間だけ) */
        float v = 0.f;
        if (z->gate) {
            float w = nz_white(z);
            float p = nz_pink(z, w);
            float b = nz_brown(z, w);
            if (shape < 1.f) v = w * (1.f - shape) + p * shape;
            else             v = p * (2.f - shape) + b * (shape - 1.f);
            /* フィルタ (2次: 1極を2段) */
            if (lp_hz > 0.f) { z->lp1 += lp_a * (v - z->lp1); z->lp2 += lp_a * (z->lp1 - z->lp2); v = z->lp2; }
            if (hp_hz > 0.f) { z->hp1 += hp_a * (v - z->hp1); float h = v - z->hp1; z->hp2 += hp_a * (h - z->hp2); v = h - z->hp2; }
            v *= z->vol_s;
        }
        /* ディレイ (ゲートに関係なく回し続ける = 余韻) */
        z->cur_dly = dly_t + (z->cur_dly - dly_t) * glide;
        float rp = (float)z->dlyw - z->cur_dly; while (rp < 0) rp += z->dlylen;
        int i0 = (int)rp; int i1 = i0 + 1; if (i1 >= z->dlylen) i1 = 0;
        float fr = rp - i0;
        float d = z->dly[i0] + (z->dly[i1] - z->dly[i0]) * fr;
        z->dly[z->dlyw] = v * send + d * fb;          /* Delay Send (v1.9.33。100% で従来どおり) */
        if (++z->dlyw >= z->dlylen) z->dlyw = 0;
        float out = v + d;
        L[n] += out; R[n] += out;
    }
}
static void nz_format(void *s, int i, float n, char *buf, int len) {
    const nz_t *z = (const nz_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: {
            float sh = n * 2.f;
            if (sh < 0.1f) snprintf(buf, (size_t)len, "White");
            else if (fabsf(sh - 1.f) < 0.1f) snprintf(buf, (size_t)len, "Pink");
            else if (sh > 1.9f) snprintf(buf, (size_t)len, "Brown");
            else if (sh < 1.f) snprintf(buf, (size_t)len, "W>P %.0f%%", sh * 100.f);
            else snprintf(buf, (size_t)len, "P>B %.0f%%", (sh - 1.f) * 100.f);
            break;
        }
        case 1: {
            float lp, hp; nz_filter_hz(n, &lp, &hp);
            if (fabsf(n - 0.5f) < 0.02f) snprintf(buf, (size_t)len, "flat");
            else if (lp > 0.f) snprintf(buf, (size_t)len, "LP%.0f", lp);
            else snprintf(buf, (size_t)len, "HP%.0f", hp);
            break;
        }
        case 2: snprintf(buf, (size_t)len, "%s", sfx_div_name(n, z && sfx_triplet_on(z->triplet_n), NZ_MIN_DIV)); break;
        case 5: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;                 /* Delay Send */
        case 6: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); break;     /* Triplet */
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 95.f); break;
        case 4:
            if (n <= 0.001f) snprintf(buf, (size_t)len, "-inf");
            else snprintf(buf, (size_t)len, "%.1fdB", 20.f * log10f(powf(n, 1.5f)));
            break;
        default: buf[0] = 0; break;
    }
}
static int nz_step_count(void *s, int param) {
    const nz_t *z = (const nz_t *)s;
    return param == 2 ? sfx_div_count(sfx_triplet_on(z->triplet_n), NZ_MIN_DIV) : 0;
}
const subfx_class_t subfx_noise = {
    .id = "noise", .name = "NoiseGenerator",
    .n_params = 7, .params = P, .step_count = nz_step_count,
    .create = nz_create, .destroy = nz_destroy,
    .set_param = nz_set, .set_tempo = nz_set_tempo,
    .process = nz_process, .reset = nz_reset,
    .format_value = nz_format, .release = nz_release,
    .load_preset = NZ_PRESET, .set_gate = nz_set_gate,
    .category = SFX_CAT_OSC,
};
