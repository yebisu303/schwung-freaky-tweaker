/* subfx_flanger.c — Flanger (Insert)
 *
 * Chorus と同じ構造だが、遅延が短く (0.5〜6ms) フィードバックを持つ。
 * 短い遅延のコムフィルタが LFO で動くことで「ジェット音」になる。
 * Chorus (8ms 前後、フィードバック無し) より攻撃的。
 *
 * パラメータ: Rate / Depth / Feedback / Mix / OutGain
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

typedef struct {
    int sr;
    float *bufL, *bufR;
    int buflen, widx;
    float phase;
    float rate_n, depth_n, fb_n, mix_n;
    float depth_s, fb_s, mix_s;    /* スムージング */
    float fbL, fbR;                /* 前回の wet (フィードバック用) */
} fl_t;

static const sfx_param_desc_t P[] = {
    { "rate",     "Rate",     "Hz", 0.05f, 8.f,  0.45f, 0 },
    { "depth",    "Depth",    "%",  0.f, 100.f,  0.8f,  0 },
    { "feedback", "Feedback", "%",  -95.f, 95.f, 0.75f, 0 },   /* 中央 0.5 = 0%。負でも効く */
    { "mix",      "Mix",      "%",  0.f, 100.f,  0.0f,  0 },
    { "out_gain", "OutGain",  "dB", 0.f, 2.f,    0.5f,  0 },
};
static const sfx_load_preset_t FL_PRESET[] = {
    { "rate", 0.557500f, 0.557500f },
    { "depth", 0.800000f, 0.800000f },
    { "feedback", 0.765000f, 0.765000f },
    { "mix", 0.000000f, 1.000000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

static float fl_rate_hz(float n) { return 0.05f * powf(160.f, sfx_clamp01(n)); }
static float fl_fb(float n)      { return (sfx_clamp01(n) - 0.5f) * 2.f * 0.95f; }   /* -0.95..+0.95 */

static inline float ftap(const float *buf, int len, float pos) {
    while (pos < 0) pos += len;
    while (pos >= len) pos -= len;
    int i0 = (int)pos; int i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = pos - (float)i0;
    return buf[i0] + (buf[i1] - buf[i0]) * fr;
}

static void *fl_create(int sr) {
    fl_t *f = (fl_t *)calloc(1, sizeof(fl_t));
    f->sr = sr; f->buflen = (int)(0.02f * sr) + 8;
    f->bufL = (float *)calloc((size_t)f->buflen, sizeof(float));
    f->bufR = (float *)calloc((size_t)f->buflen, sizeof(float));
    f->rate_n = P[0].def_norm; f->depth_n = P[1].def_norm; f->fb_n = P[2].def_norm; f->mix_n = 0.f;
    f->depth_s = f->depth_n; f->fb_s = fl_fb(f->fb_n);
    return f;
}
static void fl_destroy(void *s) { fl_t *f = (fl_t *)s; if (!f) return; free(f->bufL); free(f->bufR); free(f); }
static void fl_reset(void *s) {
    fl_t *f = (fl_t *)s;
    memset(f->bufL, 0, (size_t)f->buflen * sizeof(float)); memset(f->bufR, 0, (size_t)f->buflen * sizeof(float));
    f->widx = 0; f->phase = 0.f; f->fbL = f->fbR = 0.f;
}
static void fl_set(void *s, int i, float n) {
    fl_t *f = (fl_t *)s; n = sfx_clamp01(n);
    switch (i) { case 0: f->rate_n = n; break; case 1: f->depth_n = n; break;
                 case 2: f->fb_n = n; break; case 3: f->mix_n = n; break; default: break; }
}

static void fl_process(void *s, float *L, float *R, int frames) {
    fl_t *f = (fl_t *)s;
    float inc = 2.f * (float)M_PI * fl_rate_hz(f->rate_n) / (float)f->sr;
    float base = 0.0005f * f->sr;                       /* 0.5ms */
    float span = 0.0055f * f->sr;                       /* +5.5ms → 最大 6ms */
    float sm = 1.f - expf(-1.f / (0.030f * (float)f->sr));
    float fb_t = fl_fb(f->fb_n);

    for (int n = 0; n < frames; n++) {
        f->depth_s += (f->depth_n - f->depth_s) * sm;
        f->fb_s    += (fb_t - f->fb_s) * sm;
        f->mix_s   += (f->mix_n - f->mix_s) * sm;

        /* 入力 + フィードバック を書く */
        f->bufL[f->widx] = L[n] + f->fbL * f->fb_s;
        f->bufR[f->widx] = R[n] + f->fbR * f->fb_s;

        float lfo = 0.5f + 0.5f * sinf(f->phase);
        float dl = base + span * f->depth_s * lfo;
        float dr = base + span * f->depth_s * (0.5f + 0.5f * sinf(f->phase + 0.7f));   /* L/R を少しずらす */
        float wl = ftap(f->bufL, f->buflen, (float)f->widx - dl);
        float wr = ftap(f->bufR, f->buflen, (float)f->widx - dr);
        f->fbL = wl; f->fbR = wr;

        float mix = f->mix_s;
        L[n] = L[n] * (1.f - mix * 0.5f) + wl * mix;
        R[n] = R[n] * (1.f - mix * 0.5f) + wr * mix;

        f->phase += inc; if (f->phase > 2.f * (float)M_PI) f->phase -= 2.f * (float)M_PI;
        if (++f->widx >= f->buflen) f->widx = 0;
    }
}
static void fl_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%.2fHz", fl_rate_hz(n)); break;
        case 1: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 2: snprintf(buf, (size_t)len, "%+.0f%%", fl_fb(n) * 100.f); break;
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 4: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}
const subfx_class_t subfx_flanger = {
    .id = "flanger", .name = "Flanger",
    .n_params = 5, .params = P,
    .create = fl_create, .destroy = fl_destroy,
    .set_param = fl_set, .process = fl_process, .reset = fl_reset,
    .format_value = fl_format, .load_preset = FL_PRESET,
};
