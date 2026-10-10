/* subfx_reverb.c — シンプルなFreeverb系リバーブ
 * Params (encoders 2..7):
 *   0 time     RT感 (comb feedback) 0..1
 *   1 damp     高域減衰
 *   2 predelay 0..200ms
 *   3 wet      0..100%
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

#define NCOMB 4
#define NAP 2

static const int comb_len_l[NCOMB] = { 1557, 1617, 1491, 1422 };
static const int ap_len[NAP] = { 225, 556 };
#define STEREO_SPREAD 23
#define PRED_MAX_MS 200

typedef struct { float *buf; int len, idx; float store; } comb_t;
typedef struct { float *buf; int len, idx; } ap_t;

typedef struct {
    const sfx_param_desc_t *params;
    int n_params;
    int sr;
    comb_t cL[NCOMB], cR[NCOMB];
    ap_t aL[NAP], aR[NAP];
    float *predL, *predR; int predlen, predidx;
    float time_n, damp_n, pred_n, wet_n;
    /* Tone: 入力段の帯域カット。0.5 = 素通し、左(0)へ回すほど LPF、右(1)へ回すほど HPF。
     * リバーブに入る前に不要な帯域を落とす用途。 */
    float tone_n;
    float tlpL, tlpR, thpL, thpR;
} rvb_t;

/* エンコーダ1..4 = Volume, Time, Damp, PreDelay
 * volume はホストが行ゲインとして消費。リバーブは常時100%wet(テイルのみ)出力。 */
/* Send版: 常時100%wet (テイルのみ出力し、原音は他の行が担当) */
static const sfx_param_desc_t P_SEND[] = {
    { "send",     "Send",  "%",  0.f, 100.f, 1.0f, 0 },
    { "time",     "Time",  "",   0.f, 1.f,   0.6f, 0 },
    { "damp",     "Damp",  "",   0.f, 1.f,   0.4f, 0 },
    { "predelay", "PreDelay", "ms", 0.f, 200.f, 0.0f, 0 },
    { "tone",     "Tone",  "",   0.f, 1.f,   0.5f, 0 },
    { "return",   "Return","%",  0.f, 100.f, 1.0f, 0 },
};

/* Insert版: Mix で原音とのバランスを取る */
/* Insert版: 入力は常に100%なので InGain は持たない。
 * 末尾は規約どおり out_gain。 */
static const sfx_param_desc_t P_INS[] = {
    { "time",     "Time",   "",   0.f, 1.f,   0.6f,  0 },
    { "damp",     "Damp",   "",   0.f, 1.f,   0.4f,  0 },
    { "predelay", "PreDelay",  "ms", 0.f, 200.f, 0.0f,  0 },
    { "tone",     "Tone",   "",   0.f, 1.f,   0.5f,  0 },
    { "mix",      "Mix",    "%",  0.f, 100.f, 0.0f,  0 },
    { "out_gain", "OutGain","dB", 0.f, 2.f,   0.5f,  0 },
};

/* Tone: 0.5 を中心に、左で LPF (18kHz→300Hz)、右で HPF (20Hz→3kHz) */
static void rvb_tone_hz(float n, float *lp_hz, float *hp_hz) {
    n = sfx_clamp01(n);
    if (n < 0.5f) { float t = (0.5f - n) * 2.f; *lp_hz = 18000.f * powf(300.f / 18000.f, t); *hp_hz = 0.f; }
    else          { float t = (n - 0.5f) * 2.f; *lp_hz = 0.f; *hp_hz = 20.f * powf(3000.f / 20.f, t); }
}
static void rvb_format_tone(float n, char *buf, int len) {
    float lp, hp; rvb_tone_hz(n, &lp, &hp);
    if (fabsf(n - 0.5f) < 0.02f) snprintf(buf, (size_t)len, "flat");
    else if (lp > 0.f) snprintf(buf, (size_t)len, "LP%.1fk", lp / 1000.f);
    else snprintf(buf, (size_t)len, "HP%.0f", hp);
}

static void rvb_set_param_ins(void *s, int i, float n) {
    rvb_t *r = (rvb_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: r->time_n = n; break;
        case 1: r->damp_n = n; break;
        case 2: r->pred_n = n; break;
        case 3: r->tone_n = n; break;
        case 4: r->wet_n = n; break;   /* Mix */
        /* 5 = out_gain はホストが消費 */
        default: break;
    }
}
static void rvb_format_ins(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 1: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 2: snprintf(buf, (size_t)len, "%.0fms", n * 200.f); break;
        case 3: rvb_format_tone(n, buf, len); break;
        case 4: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 5: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}

static void comb_init(comb_t *c, int len, int sr) {
    /* freeverb の遅延長は44.1k基準。他レートはスケール */
    len = (int)((float)len * (float)sr / 44100.f);
    if (len < 8) len = 8;
    c->buf = (float *)calloc((size_t)len, sizeof(float));
    c->len = len; c->idx = 0; c->store = 0.f;
}
static void ap_init(ap_t *a, int len, int sr) {
    len = (int)((float)len * (float)sr / 44100.f);
    if (len < 4) len = 4;
    a->buf = (float *)calloc((size_t)len, sizeof(float));
    a->len = len; a->idx = 0;
}

static void *rvb_create_common(int sr, const sfx_param_desc_t *P, int np, float wet) {
    rvb_t *r = (rvb_t *)calloc(1, sizeof(rvb_t));
    r->sr = sr;
    r->params = P; r->n_params = np;
    for (int i = 0; i < NCOMB; i++) {
        comb_init(&r->cL[i], comb_len_l[i], sr);
        comb_init(&r->cR[i], comb_len_l[i] + STEREO_SPREAD, sr);
    }
    for (int i = 0; i < NAP; i++) {
        ap_init(&r->aL[i], ap_len[i], sr);
        ap_init(&r->aR[i], ap_len[i] + STEREO_SPREAD, sr);
    }
    r->predlen = (int)(PRED_MAX_MS * 0.001f * (float)sr) + 4;
    r->predL = (float *)calloc((size_t)r->predlen, sizeof(float));
    r->predR = (float *)calloc((size_t)r->predlen, sizeof(float));
    /* パラメータ配置はSend版/Insert版で異なるので、キーで探して初期化する */
    r->wet_n = wet;
    for (int i = 0; i < np; i++) {
        if (!strcmp(P[i].key, "time"))     r->time_n = P[i].def_norm;
        else if (!strcmp(P[i].key, "damp")) r->damp_n = P[i].def_norm;
        else if (!strcmp(P[i].key, "predelay")) r->pred_n = P[i].def_norm;
        else if (!strcmp(P[i].key, "tone")) r->tone_n = P[i].def_norm;
        else if (!strcmp(P[i].key, "mix"))  r->wet_n = P[i].def_norm;
    }
    return r;
}
static void *rvb_create_send(int sr) { return rvb_create_common(sr, P_SEND, 5, 1.0f); }
static void *rvb_create_ins(int sr)  { return rvb_create_common(sr, P_INS, 5, 0.35f); }
static void rvb_destroy(void *s) {
    rvb_t *r = (rvb_t *)s; if (!r) return;
    for (int i = 0; i < NCOMB; i++) { free(r->cL[i].buf); free(r->cR[i].buf); }
    for (int i = 0; i < NAP; i++) { free(r->aL[i].buf); free(r->aR[i].buf); }
    free(r->predL); free(r->predR); free(r);
}
static void rvb_set_param(void *s, int i, float n) {
    rvb_t *r = (rvb_t *)s;
    if (i < 0 || i >= r->n_params) return;
    n = sfx_clamp01(n);
    const char *k = r->params[i].key;
    /* send / return / in_gain / out_gain はホストが消費 */
    if (!strcmp(k, "time")) r->time_n = n;
    else if (!strcmp(k, "damp")) r->damp_n = n;
    else if (!strcmp(k, "predelay")) r->pred_n = n;
    else if (!strcmp(k, "tone")) r->tone_n = n;
    else if (!strcmp(k, "mix")) r->wet_n = n;
}
static void rvb_reset(void *s) {
    rvb_t *r = (rvb_t *)s;
    for (int i = 0; i < NCOMB; i++) {
        memset(r->cL[i].buf, 0, (size_t)r->cL[i].len * sizeof(float));
        memset(r->cR[i].buf, 0, (size_t)r->cR[i].len * sizeof(float));
        r->cL[i].store = r->cR[i].store = 0.f;
    }
    for (int i = 0; i < NAP; i++) {
        memset(r->aL[i].buf, 0, (size_t)r->aL[i].len * sizeof(float));
        memset(r->aR[i].buf, 0, (size_t)r->aR[i].len * sizeof(float));
    }
    memset(r->predL, 0, (size_t)r->predlen * sizeof(float));
    memset(r->predR, 0, (size_t)r->predlen * sizeof(float));
}

static inline float comb_run(comb_t *c, float in, float fb, float damp) {
    float out = c->buf[c->idx];
    c->store = out * (1.f - damp) + c->store * damp;
    c->buf[c->idx] = in + c->store * fb;
    if (++c->idx >= c->len) c->idx = 0;
    return out;
}
static inline float ap_run(ap_t *a, float in) {
    float bufout = a->buf[a->idx];
    float out = -in + bufout;
    a->buf[a->idx] = in + bufout * 0.5f;
    if (++a->idx >= a->len) a->idx = 0;
    return out;
}

static void rvb_process(void *s, float *L, float *R, int frames) {
    rvb_t *r = (rvb_t *)s;
    float fb = 0.70f + 0.28f * r->time_n;        /* comb feedback */
    float damp = 0.05f + 0.85f * r->damp_n;
    float wet = r->wet_n;
    /* Mix は等パワー (v1.9.9)。残響は原音と無相関なので、リニアだと 50% で約 -3dB 凹んだ。
     * Send 版は wet = 1 固定なので結果は変わらない (端は厳密に 0 / 1) */
    float g_dry, g_wet; sfx_eqpow(sfx_clamp01(wet), &g_dry, &g_wet);
    int pred = (int)(r->pred_n * (PRED_MAX_MS * 0.001f) * (float)r->sr);
    if (pred > r->predlen - 2) pred = r->predlen - 2;

    /* Tone: 入力段のLPF/HPF係数 */
    float lp_hz, hp_hz; rvb_tone_hz(r->tone_n, &lp_hz, &hp_hz);
    float lp_a = (lp_hz > 0.f) ? 1.f - expf(-2.f * (float)M_PI * lp_hz / (float)r->sr) : 1.f;
    float hp_a = (hp_hz > 0.f) ? 1.f - expf(-2.f * (float)M_PI * hp_hz / (float)r->sr) : 0.f;

    for (int n = 0; n < frames; n++) {
        /* Tone フィルタ (リバーブに入れる前に帯域を絞る) */
        float tL = L[n], tR = R[n];
        if (lp_hz > 0.f) { r->tlpL += lp_a * (tL - r->tlpL); r->tlpR += lp_a * (tR - r->tlpR); tL = r->tlpL; tR = r->tlpR; }
        if (hp_hz > 0.f) { r->thpL += hp_a * (tL - r->thpL); r->thpR += hp_a * (tR - r->thpR); tL -= r->thpL; tR -= r->thpR; }

        /* predelay */
        r->predL[r->predidx] = tL;
        r->predR[r->predidx] = tR;
        int rd = r->predidx - pred; if (rd < 0) rd += r->predlen;
        float inL = r->predL[rd], inR = r->predR[rd];
        if (++r->predidx >= r->predlen) r->predidx = 0;

        float input = (inL + inR) * 0.25f;
        float oL = 0.f, oR = 0.f;
        for (int i = 0; i < NCOMB; i++) {
            oL += comb_run(&r->cL[i], input, fb, damp);
            oR += comb_run(&r->cR[i], input, fb, damp);
        }
        for (int i = 0; i < NAP; i++) {
            oL = ap_run(&r->aL[i], oL);
            oR = ap_run(&r->aR[i], oR);
        }
        L[n] = L[n] * g_dry + oL * g_wet;
        R[n] = R[n] * g_dry + oR * g_wet;
    }
}

/* Send版: Send / Time / Damp / PreDelay / Tone / Return */
static void rvb_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;   /* send */
        case 1: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;   /* time */
        case 2: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;   /* damp */
        case 3: snprintf(buf, (size_t)len, "%.0fms", n * 200.f); break;   /* predelay */
        case 4: rvb_format_tone(n, buf, len); break;                        /* tone */
        case 5: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;   /* return */
        default: buf[0] = 0; break;
    }
}

static const sfx_load_preset_t REVERB_PRESET[] = {
    { "send", 0.000000f, 1.000000f },
    { "time", 0.800000f, 0.805000f },
    { "damp", 0.400000f, 0.400000f },
    { "predelay", 0.000000f, 0.000000f },
    { "tone", 0.815000f, 0.815000f },
    { "return", 0.495000f, 0.495000f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_reverb_send = {
    .id = "reverb", .name = "Reverb(Send)",
    .n_params = 6, .params = P_SEND,
    .create = rvb_create_send, .destroy = rvb_destroy,
    .set_param = rvb_set_param, .set_tempo = 0,
    .process = rvb_process, .reset = rvb_reset,
    .format_value = rvb_format,
    .load_preset = REVERB_PRESET,
};

/* ロード時: Mix を 0% → 100% */
static const sfx_load_preset_t REVERB_INS_PRESET[] = {
    { "time", 0.500000f, 0.845000f },
    { "damp", 0.402500f, 0.402500f },
    { "predelay", 0.000000f, 0.000000f },
    { "tone", 0.867500f, 0.867500f },
    { "mix", 0.000000f, 1.000000f },
    { "out_gain", 0.500000f, 0.202500f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_reverb_insert = {
    .id = "reverb_ins", .name = "Reverb(Insert)",
    .n_params = 6, .params = P_INS,
    .create = rvb_create_ins, .destroy = rvb_destroy,
    .set_param = rvb_set_param_ins, .set_tempo = 0,
    .process = rvb_process, .reset = rvb_reset,
    .format_value = rvb_format_ins,
    .load_preset = REVERB_INS_PRESET,
    .has_tail = 1,
};
