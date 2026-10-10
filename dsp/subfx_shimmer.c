/* subfx_shimmer.c — Shimmer (Insert / Send)
 *
 * 文献 (Zhang, "Shimmer Audio Effect: A Harmonic Reverberator", CCRMA 2018) の
 * 構成に基づく。ピッチシフトは文献どおり**位相ボコーダ** (pvoc.h, FFT 2048)。
 * レイテンシ約 46ms が乗るが、ピッチ精度と滑らかさは最も高い。
 *
 *   入力 ─┬─ Pitch Shift ─→ Branch FDN (大空間) ─→ PreDelay ─┐
 *         └─────────────────────────────────────────────→ + ─→ Master FDN (中空間) ─→ 出力
 *
 *   ・Branch は倍音だけを長く伸ばす (文献: 最長 400ms、T60 9秒)
 *   ・PreDelay で倍音を少し遅らせて立ち上がらせる (文献: 275ms)
 *   ・Master は原音と倍音をまとめて中空間で響かせる (文献: 最長 300ms、T60 5秒)
 *
 * Pitch は半音単位で 0〜+24 (最大2オクターブ)。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"
#include "fdn.h"
#include "pvoc.h"

#define SH_PREDELAY_MAX_MS 500.f

typedef struct {
    int sr;
    pvoc_t psL, psR;
    fdn_t branch, master;
    float *pdL, *pdR; int pdlen, pdidx;   /* PreDelay */
    float time_n, pitch_n, shim_n, damp_n, tone_n, mix_n, send_n;
    /* Tone: ピッチシフト直後に掛ける帯域カット。
     * 0.5 = 素通し、左で LPF、右で HPF (Reverb の Tone と同じ触り心地)。 */
    float tlpL, tlpR, thpL, thpR;
    float *tmpA, *tmpB, *tmpC;             /* 作業バッファ */
    int tmplen;
} sh_t;

static const sfx_param_desc_t P_INS[] = {
    { "time",     "Time",     "s",  0.f, 1.f,    0.5f,  0 },
    { "pitch",    "Pitch",    "st", 0.f, 24.f,   0.5f,  0, 0, 1 },   /* 半音 0..24 */
    { "shimmer",  "Shimmer",  "%",  0.f, 100.f,  0.6f,  0 },
    { "damp",     "Damp",     "%",  0.f, 100.f,  0.3f,  0 },
    { "tone",     "Tone",     "",   0.f, 1.f,    0.5f,  0 },
    { "mix",      "Mix",      "%",  0.f, 100.f,  0.0f,  0 },
    { "out_gain", "OutGain",  "dB", 0.f, 2.f,    0.5f,  0 },
};
static const sfx_param_desc_t P_SND[] = {
    { "send",     "Send",     "%",  0.f, 100.f,  1.0f,  0 },   /* v1.9.34: 表示を % に (Delay / Reverb と揃える) */
    { "time",     "Time",     "s",  0.f, 1.f,    0.5f,  0 },
    { "pitch",    "Pitch",    "st", 0.f, 24.f,   0.5f,  0, 0, 1 },
    { "shimmer",  "Shimmer",  "%",  0.f, 100.f,  0.6f,  0 },
    { "damp",     "Damp",     "%",  0.f, 100.f,  0.3f,  0 },
    { "tone",     "Tone",     "",   0.f, 1.f,    0.5f,  0 },
    { "return",   "Return",   "%",  0.f, 100.f,  0.5f,  0 },  /* v1.9.34: % 表示 (実際のゲインは 0〜1 倍。dB 表示は +6dB ずれていた) */
};
static const sfx_load_preset_t SH_INS_PRESET[] = { { "mix", 0.0f, 1.0f }, { 0, 0, 0 } };

static int   sh_semis(float n) { int s = (int)(sfx_clamp01(n) * 24.f + 0.5f); return s > 24 ? 24 : s; }
static float sh_t60(float n)   { return 1.f + 11.f * sfx_clamp01(n); }            /* 1〜12秒 */

static void *sh_create(int sr) {
    sh_t *s = (sh_t *)calloc(1, sizeof(sh_t));
    s->sr = sr;
    pvoc_init(&s->psL, sr); pvoc_init(&s->psR, sr);
    pvoc_reset(&s->psL); pvoc_reset(&s->psR);
    fdn_init(&s->branch, sr, 1.0f);      /* 大空間 */
    fdn_init(&s->master, sr, 0.6f);      /* 中空間 */
    s->pdlen = (int)(SH_PREDELAY_MAX_MS * 0.001f * sr) + 8;
    s->pdL = (float *)calloc((size_t)s->pdlen, sizeof(float));
    s->pdR = (float *)calloc((size_t)s->pdlen, sizeof(float));
    s->tmplen = 1024;
    s->tmpA = (float *)calloc((size_t)s->tmplen, sizeof(float));
    s->tmpB = (float *)calloc((size_t)s->tmplen, sizeof(float));
    s->tmpC = (float *)calloc((size_t)s->tmplen, sizeof(float));
    s->time_n = 0.5f; s->pitch_n = 0.5f; s->shim_n = 0.6f; s->damp_n = 0.3f;
    s->tone_n = 0.5f; s->mix_n = 0.f; s->send_n = 1.f;
    return s;
}
static void sh_destroy(void *v) {
    sh_t *s = (sh_t *)v; if (!s) return;
    pvoc_free(&s->psL); pvoc_free(&s->psR);
    fdn_free(&s->branch); fdn_free(&s->master);
    free(s->pdL); free(s->pdR); free(s->tmpA); free(s->tmpB); free(s->tmpC); free(s);
}
static void sh_reset(void *v) {
    sh_t *s = (sh_t *)v;
    pvoc_reset(&s->psL); pvoc_reset(&s->psR);
    fdn_reset(&s->branch); fdn_reset(&s->master);
    memset(s->pdL, 0, (size_t)s->pdlen * sizeof(float));
    memset(s->pdR, 0, (size_t)s->pdlen * sizeof(float));
    s->pdidx = 0;
}

static void sh_apply(sh_t *s) {
    double ratio = pow(2.0, sh_semis(s->pitch_n) / 12.0);
    pvoc_set_ratio(&s->psL, ratio); pvoc_set_ratio(&s->psR, ratio);
    float t60 = sh_t60(s->time_n);
    fdn_set(&s->branch, t60, s->damp_n);
    fdn_set(&s->master, t60 * 0.55f, s->damp_n);   /* 文献: Master は Branch より短い */
}
static void sh_set_ins(void *v, int i, float n) {
    sh_t *s = (sh_t *)v; n = sfx_clamp01(n);
    switch (i) { case 0: s->time_n = n; break; case 1: s->pitch_n = n; break; case 2: s->shim_n = n; break;
                 case 3: s->damp_n = n; break; case 4: s->tone_n = n; break; case 5: s->mix_n = n; break; default: break; }
    sh_apply(s);
}
static void sh_set_snd(void *v, int i, float n) {
    sh_t *s = (sh_t *)v; n = sfx_clamp01(n);
    switch (i) { case 0: s->send_n = n; break; case 1: s->time_n = n; break; case 2: s->pitch_n = n; break;
                 case 3: s->shim_n = n; break; case 4: s->damp_n = n; break; case 5: s->tone_n = n; break; default: break; }
    sh_apply(s);
}

/* 共通: wet を作る */
static void sh_run(sh_t *s, const float *inL, const float *inR, float *wetL, float *wetR, int frames) {
    float shim = sfx_clamp01(s->shim_n);
    /* PreDelay は 0 固定 (パラメータとしては削除した。効果が微細だったため) */
    const int pred = 0;
    /* Tone: リバーブに入れる直前に掛ける。0.5 素通し / 左 LPF / 右 HPF */
    float lp_hz, hp_hz;
    {
        float t = sfx_clamp01(s->tone_n);
        if (t < 0.5f) { float u = (0.5f - t) * 2.f; lp_hz = 18000.f * powf(300.f / 18000.f, u); hp_hz = 0.f; }
        else          { float u = (t - 0.5f) * 2.f; lp_hz = 0.f; hp_hz = 20.f * powf(3000.f / 20.f, u); }
    }
    float lp_a = lp_hz > 0.f ? 1.f - expf(-2.f * (float)M_PI * lp_hz / (float)s->sr) : 1.f;
    float hp_a = hp_hz > 0.f ? 1.f - expf(-2.f * (float)M_PI * hp_hz / (float)s->sr) : 0.f;

    for (int off = 0; off < frames; off += s->tmplen) {
        int n = frames - off; if (n > s->tmplen) n = s->tmplen;
        /* 1. ピッチシフト (L/R) */
        pvoc_process(&s->psL, inL + off, s->tmpA, n);
        pvoc_process(&s->psR, inR + off, s->tmpB, n);
        /* 2. Branch FDN (倍音だけ、モノ化して入れる)。出力はステレオ */
        for (int i = 0; i < n; i++) s->tmpA[i] = 0.5f * (s->tmpA[i] + s->tmpB[i]);
        fdn_process(&s->branch, s->tmpA, s->tmpB, s->tmpC, n);   /* B=L, C=R */
        /* 3. 原音と合流 → Master FDN。
         * Tone は Reverb と同じく「リバーブに入れる直前」で掛ける。
         * ピッチシフト直後だと効きが分かりにくかった。 */
        for (int i = 0; i < n; i++) {
            int rd = s->pdidx - pred; if (rd < 0) rd += s->pdlen;
            float harm = 0.5f * (s->pdL[rd] + s->pdR[rd]);
            s->pdL[s->pdidx] = s->tmpB[i]; s->pdR[s->pdidx] = s->tmpC[i];
            if (++s->pdidx >= s->pdlen) s->pdidx = 0;
            /* 原音 + shim×倍音 を Master へ (その前に Tone) */
            float m = 0.5f * (inL[off + i] + inR[off + i]) * (1.f - shim * 0.5f) + harm * shim;
            if (lp_hz > 0.f) { s->tlpL += lp_a * (m - s->tlpL); m = s->tlpL; }
            if (hp_hz > 0.f) { s->thpL += hp_a * (m - s->thpL); m -= s->thpL; }
            s->tmpA[i] = m;
        }
        fdn_process(&s->master, s->tmpA, wetL + off, wetR + off, n);
    }
}
static void sh_process_ins(void *v, float *L, float *R, int frames) {
    sh_t *s = (sh_t *)v;
    float wetL[512], wetR[512];
    for (int off = 0; off < frames; off += 512) {
        int n = frames - off; if (n > 512) n = 512;
        sh_run(s, L + off, R + off, wetL, wetR, n);
        /* Mix は等パワー (v1.9.9)。残響は原音と無相関なので、リニアだと 50% で約 -3dB 凹んだ */
        float gd, gw; sfx_eqpow(sfx_clamp01(s->mix_n), &gd, &gw);
        for (int i = 0; i < n; i++) {
            L[off + i] = L[off + i] * gd + wetL[i] * gw;
            R[off + i] = R[off + i] * gd + wetR[i] * gw;
        }
    }
}
static void sh_process_snd(void *v, float *L, float *R, int frames) {
    sh_t *s = (sh_t *)v;
    float wetL[512], wetR[512], inL[512], inR[512];
    float g = sfx_in_gain(s->send_n);
    for (int off = 0; off < frames; off += 512) {
        int n = frames - off; if (n > 512) n = 512;
        for (int i = 0; i < n; i++) { inL[i] = L[off + i] * g; inR[i] = R[off + i] * g; }
        sh_run(s, inL, inR, wetL, wetR, n);
        for (int i = 0; i < n; i++) { L[off + i] = wetL[i]; R[off + i] = wetR[i]; }
    }
}

static void sh_fmt_common(int i, float n, char *buf, int len) {
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%.1fs", sh_t60(n)); break;
        case 1: {
            int st = sh_semis(n);
            if (st == 0) snprintf(buf, (size_t)len, "0st");
            else if (st % 12 == 0) snprintf(buf, (size_t)len, "+%doct", st / 12);
            else snprintf(buf, (size_t)len, "+%dst", st);
            break;
        }
        case 2: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 4: {
            if (fabsf(n - 0.5f) < 0.02f) { snprintf(buf, (size_t)len, "flat"); break; }
            if (n < 0.5f) { float u = (0.5f - n) * 2.f; snprintf(buf, (size_t)len, "LP%.1fk", 18000.f * powf(300.f / 18000.f, u) / 1000.f); }
            else { float u = (n - 0.5f) * 2.f; snprintf(buf, (size_t)len, "HP%.0f", 20.f * powf(3000.f / 20.f, u)); }
            break;
        }
        default: buf[0] = 0; break;
    }
}
static void sh_fmt_ins(void *v, int i, float n, char *buf, int len) {
    (void)v; n = sfx_clamp01(n);
    if (i <= 4) { sh_fmt_common(i, n, buf, len); return; }
    if (i == 5) { snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); return; }
    if (i == 6) { sfx_format_gain(buf, len, sfx_out_gain(n)); return; }
    buf[0] = 0;
}
static void sh_fmt_snd(void *v, int i, float n, char *buf, int len) {
    (void)v; n = sfx_clamp01(n);
    /* Send / Return は % (v1.9.34、Delay / Reverb と揃えた)。どちらもホストが 0〜1 倍で掛ける。
     * 以前の Return の dB 表示は OutGain 用の 0〜2 倍で計算していたため、実際より +6dB 大きく出ていた (最大 +6.0dB と出て実際は 0dB) */
    if (i == 0 || i == 6) { snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); return; }
    if (i >= 1 && i <= 5) { sh_fmt_common(i - 1, n, buf, len); return; }
    buf[0] = 0;
}

const subfx_class_t subfx_shimmer_insert = {
    .id = "shimmer_ins", .name = "Shimmer(Insert)",
    .n_params = 7, .params = P_INS,
    .create = sh_create, .destroy = sh_destroy,
    .set_param = sh_set_ins, .process = sh_process_ins, .reset = sh_reset,
    .format_value = sh_fmt_ins, .load_preset = SH_INS_PRESET, .has_tail = 1,
};
const subfx_class_t subfx_shimmer_send = {
    .id = "shimmer", .name = "Shimmer(Send)",
    .n_params = 7, .params = P_SND,
    .create = sh_create, .destroy = sh_destroy,
    .set_param = sh_set_snd, .process = sh_process_snd, .reset = sh_reset,
    .format_value = sh_fmt_snd,
};
