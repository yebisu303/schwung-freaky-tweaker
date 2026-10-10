/* subfx_rhythm.c — Rhythmic Gate / Reverse (どちらも insertタイプ)
 *
 * Rhythmic Gate:
 *   指定した Rate の矩形波で音量をモジュレートする。DJ機材でいう Trans Gate。
 *   Amount 0% で原音そのまま、100% で「原音レベル ↔ 無音」を交互に切り替える。
 *   Rate は 1/32 以上のみ (それより短い刻みは実用外なので選ばせない)。
 *
 * Reverse:
 *   Trigger が有効になったタイミングで、そこから Rate ぶん遡った区間を逆再生する。
 *   Roll と違って同じ区間を繰り返し続けるのではなく、Rate が1周するたびに
 *   逆再生の対象区間も更新される (BeatRepeat で Rate = Interval にした状態と同じ)。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

/* ============================ Rhythmic Gate ============================ */

typedef struct {
    int sr;
    float rate_n, amount_n, duty_n, smooth_n, trig_n, triplet_n;
    float bpm;
    double phase;        /* 0..1 が1周期 */
    float env;           /* ゲート開度 (スムージング後) */
    int engaged;         /* Trigger が立っているか */
} rgate_t;

/* 1/32 より短い拍を使わせない。Triplet Off の一覧の先頭 2 つ (1/128, 1/64) を除外する。
 * Triplet On の一覧は 1/24 からなので制限しない (v1.9.20) */
#define RG_MIN_DIV 2

static const sfx_param_desc_t P_RG[] = {
    { "rate",     "Rate",    "",  0.f, 1.f,   0.2222f, 1 },   /* 1/8 */
    { "trigger",  "Trigger", "",  0.f, 1.f,   0.f,   0 },
    { "amount",   "Amount",  "%", 0.f, 100.f, 0.0f,  0 },   /* 0% = 原音そのまま */
    { "duty",     "Duty",    "%", 0.f, 100.f, 0.5f,  0 },
    { "smooth",   "Smooth",  "ms", 0.f, 50.f, 0.15f, 0 },
    { "out_gain", "OutGain", "dB", 0.f, 2.f,  0.5f,  0 },
    { "triplet",  "Triplet", "",  0.f, 1.f,   0.f,   0, 0, 1 },   /* Common (v1.9.20) */
};

static void *rg_create(int sr) {
    rgate_t *g = (rgate_t *)calloc(1, sizeof(rgate_t));
    g->sr = sr;
    g->rate_n = P_RG[0].def_norm; g->amount_n = P_RG[2].def_norm;
    g->duty_n = P_RG[3].def_norm; g->smooth_n = P_RG[4].def_norm;
    g->bpm = 120.f;
    g->env = 1.f;
    return g;
}
static void rg_destroy(void *s) { free(s); }
static void rg_set_tempo(void *s, float bpm) { ((rgate_t *)s)->bpm = bpm; }
static void rg_set_param(void *s, int i, float n) {
    rgate_t *g = (rgate_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: g->rate_n = n; break;
        case 6: g->triplet_n = n; break;
        case 1: {
            /* Trigger が 1.0 に達した瞬間に波形を先頭(=音が鳴る側)から リスタートする。
             * 拍に合わせて踏み直せるようにするため。 */
            int on = (n >= 0.999f);
            if (on && !g->engaged) { g->phase = 0.0; g->env = 1.f; }
            g->trig_n = n;
            g->engaged = on;
            break;
        }
        case 2: g->amount_n = n; break;
        case 3: g->duty_n = n; break;
        case 4: g->smooth_n = n; break;
        /* 5 = out_gain はホストが消費 */
        default: break;
    }
}
static void rg_reset(void *s) {
    rgate_t *g = (rgate_t *)s;
    g->phase = 0.0; g->env = 1.f; g->engaged = 0;
}

static void rg_process(void *s, float *L, float *R, int frames) {
    rgate_t *g = (rgate_t *)s;
    float quarters = sfx_div_q(g->rate_n, sfx_triplet_on(g->triplet_n), RG_MIN_DIV);
    float bpm = (g->bpm > 20.f) ? g->bpm : 120.f;
    double period = (double)quarters * (60.0 / bpm) * g->sr;
    if (period < 8.0) period = 8.0;
    double inc = 1.0 / period;

    float amount = sfx_clamp01(g->amount_n);
    float duty = 0.05f + 0.90f * sfx_clamp01(g->duty_n);
    /* 矩形の角を鈍らせる時間。0だとクリックが出るので最低0.5ms確保する。 */
    float sm_ms = 0.5f + 49.5f * sfx_clamp01(g->smooth_n);
    float a = 1.f - expf(-1.f / (sm_ms * 0.001f * (float)g->sr));

    if (!g->engaged) {
        /* Trigger が立っていない間はモジュレートせず素通し。
         * 次に踏んだとき必ず先頭から始まるよう位相も戻しておく。 */
        g->phase = 0.0;
        g->env = 1.f;
        return;
    }

    for (int n = 0; n < frames; n++) {
        float target = (g->phase < duty) ? 1.f : 0.f;
        g->env += (target - g->env) * a;
        /* Amount 0 → 常に1倍(原音)、Amount 1 → 0..1 のフルゲート */
        float gain = 1.f - amount * (1.f - g->env);
        L[n] *= gain;
        R[n] *= gain;
        g->phase += inc;
        if (g->phase >= 1.0) g->phase -= 1.0;
    }
}

static void rg_format(void *s, int i, float n, char *buf, int len) {
    const rgate_t *g = (const rgate_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%s", sfx_div_name(n, g && sfx_triplet_on(g->triplet_n), RG_MIN_DIV)); break;
        case 6: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); break;
        case 1: snprintf(buf, (size_t)len, "%s", n >= 0.999f ? "GATE" : "OFF"); break;
        case 2:
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 4: snprintf(buf, (size_t)len, "%.1fms", 0.5f + 49.5f * n); break;
        case 5: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}

/* パッチ解除時: モジュレーションを止め、次に踏んだとき先頭から始まるようにする */
static void rg_release(void *s) {
    rgate_t *g = (rgate_t *)s;
    g->engaged = 0;
    g->phase = 0.0;
    g->env = 1.f;
}

static const sfx_load_preset_t RHYTHMGATE_PRESET[] = {
    { "rate", 0.111111f, 0.111111f },   /* 1/16 (Triplet Off、1/32 からの一覧で 1/9) */
    { "trigger", 1.000000f, 1.000000f },
    { "amount", 0.000000f, 1.000000f },
    { "duty", 0.500000f, 0.500000f },
    { "smooth", 0.150000f, 0.150000f },
    { "out_gain", 0.500000f, 0.530000f },
    { 0, 0, 0 }
};

static int rg_step_count(void *s, int param) {
    const rgate_t *g = (const rgate_t *)s;
    return param == 0 ? sfx_div_count(sfx_triplet_on(g->triplet_n), RG_MIN_DIV) : 0;
}

const subfx_class_t subfx_rhythmgate = {
    .id = "rhythmgate", .name = "RhythmicGate",
    .n_params = 7, .params = P_RG,
    .create = rg_create, .destroy = rg_destroy,
    .set_param = rg_set_param, .set_tempo = rg_set_tempo,
    .process = rg_process, .reset = rg_reset,
    .format_value = rg_format, .step_count = rg_step_count,
    .release = rg_release,
    .load_preset = RHYTHMGATE_PRESET,
};

/* ================================ Reverse ================================ */

#define RV_BUF_SEC 4.0f
#define RV_XFADE 128        /* 区間の切り替わりを滑らかにする */

typedef struct {
    int sr;
    int16_t *bufL, *bufR;
    int buflen, widx;
    const sfx_history_t *hist;   /* 共有入力履歴 (あれば自前バッファは使わない) */
    float rate_n, trig_n, mix_n, triplet_n;
    float bpm;
    int engaged;
    int released;          /* release 済み。次のトリガーで初期化する */
    int rel_xf;            /* 解除フェードの残り (0 = 通常) */
    float rel_l, rel_r;    /* フェード元 (直前の逆再生出力) */
    int region_end;     /* 逆再生する区間の終端 (= 更新時点の書き込み位置) */
    int seg_len;        /* 区間長 */
    int pos;            /* 区間内の経過サンプル */
} rev_t;

static const sfx_param_desc_t P_RV[] = {
    { "rate",     "Rate",    "",  0.f, 1.f,   0.2727f, 1 },   /* 1/16 */
    { "trigger",  "Trigger", "",  0.f, 1.f,   0.f,   0 },
    { "mix",      "Mix",     "%", 0.f, 100.f, 1.0f,  0 },
    { "out_gain", "OutGain", "dB", 0.f, 2.f,  0.5f,  0 },
    { "triplet",  "Triplet", "",  0.f, 1.f,   0.f,   0, 0, 1 },   /* Common (v1.9.20) */
};

/* 解除フェードの長さ (サンプル)。3ms 相当 */
#define RV_RELEASE_FADE 132

static int rv_seg_samples(const rev_t *r) {
    float quarters = sfx_div_q(r->rate_n, sfx_triplet_on(r->triplet_n), 0);
    float bpm = (r->bpm > 20.f) ? r->bpm : 120.f;
    int n = (int)(quarters * (60.f / bpm) * (float)r->sr);
    if (n < 128) n = 128;
    if (n > r->buflen - RV_XFADE - 4) n = r->buflen - RV_XFADE - 4;
    return n;
}

static void *rv_create(int sr) {
    rev_t *r = (rev_t *)calloc(1, sizeof(rev_t));
    r->sr = sr;
    r->buflen = (int)(RV_BUF_SEC * sr);
    r->bufL = (int16_t *)calloc((size_t)r->buflen, sizeof(int16_t));
    r->bufR = (int16_t *)calloc((size_t)r->buflen, sizeof(int16_t));
    r->rate_n = P_RV[0].def_norm; r->mix_n = P_RV[2].def_norm;
    r->bpm = 120.f;
    return r;
}
static void rv_destroy(void *s) {
    rev_t *r = (rev_t *)s; if (!r) return;
    free(r->bufL); free(r->bufR); free(r);
}
static void rv_set_tempo(void *s, float bpm) { ((rev_t *)s)->bpm = bpm; }
static void rv_reset(void *s) {
    rev_t *r = (rev_t *)s;
    memset(r->bufL, 0, (size_t)r->buflen * sizeof(int16_t));
    memset(r->bufR, 0, (size_t)r->buflen * sizeof(int16_t));
    r->widx = 0; r->pos = 0; r->engaged = 0;
}

static void rv_engage(rev_t *r, int on) {
    if (on && r->released) { r->engaged = 0; r->pos = 0; r->released = 0; }   /* 解除後は頭から */
    if (on && !r->engaged) {
        /* 「今」から Rate ぶん遡った区間を対象にする */
        r->seg_len = rv_seg_samples(r);
        r->region_end = r->widx;
        r->pos = 0;
    }
    /* OFF: 【重要】engaged を必ず落とす。落とさないと Trigger=OFF のまま
     * 逆再生が続き、効果が掛かりっぱなしになる (v1.3.6 までの不具合)。
     * 1 サンプルで原音へ切り替えるとプツッと鳴るので短く混ぜて移る。 */
    if (!on) {
        if (r->engaged && r->rel_xf <= 0) r->rel_xf = RV_RELEASE_FADE;
        r->engaged = 0;
        return;
    }
    r->rel_xf = 0;
    r->engaged = 1;
    if (r->seg_len <= 0) r->seg_len = rv_seg_samples(r);   /* 念のため */
}

static void rv_set_param(void *s, int i, float n) {
    rev_t *r = (rev_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: r->rate_n = n; break;
        case 1: rv_engage(r, n >= 0.999f); r->trig_n = n; break;
        case 2: r->mix_n = n; break;
        /* 3 = out_gain はホストが消費 */
        case 4: r->triplet_n = n; break;
        default: break;
    }
}

static inline float rv_tap_h(const sfx_history_t *h, const float *hb, const int16_t *buf, int len, int pos);
static inline float rv_tap(const int16_t *buf, int len, int pos) {
    while (pos < 0) pos += len;
    while (pos >= len) pos -= len;
    return buf[pos] * (1.f / 32768.f);
}
static inline float rv_tap_h(const sfx_history_t *h, const float *hb, const int16_t *buf, int len, int pos) {
    if (h) { while (pos < 0) pos += h->len; while (pos >= h->len) pos -= h->len; return hb[pos]; }
    return rv_tap(buf, len, pos);
}

static void rv_set_history(void *s, const sfx_history_t *h) {
    rev_t *r = (rev_t *)s; r->hist = h; if (h) r->buflen = h->len;
}
static void rv_process(void *s, float *L, float *R, int frames) {
    rev_t *r = (rev_t *)s;
    float mix = sfx_clamp01(r->mix_n);
    /* Mix は等パワー (v1.9.9)。逆再生音は原音と無相関なので、リニアだと 50% で約 -3dB 凹んだ */
    float g_dry, g_wet; sfx_eqpow(mix, &g_dry, &g_wet);
    if (r->hist) { r->widx = r->hist->widx - frames; while (r->widx < 0) r->widx += r->hist->len; }

    for (int n = 0; n < frames; n++) {
        if (!r->hist) {
            r->bufL[r->widx] = (int16_t)(fmaxf(-1.f, fminf(1.f, L[n])) * 32767.f);
            r->bufR[r->widx] = (int16_t)(fmaxf(-1.f, fminf(1.f, R[n])) * 32767.f);
        }

        /* 解除直後: 直前の逆再生から原音へ短く混ぜて戻る。
         * engaged を落としたあとも通るよう、独立した分岐にする
         * (engaged 側の else にすると、pos を進める処理まで奪ってしまう)。 */
        if (!r->engaged && r->rel_xf > 0) {
            float x = (float)r->rel_xf / (float)RV_RELEASE_FADE;   /* 1 → 0 */
            float gd, gw; sfx_eqpow(mix * x, &gd, &gw);              /* 本体と同じカーブで戻す */
            L[n] = L[n] * gd + r->rel_l * gw;
            R[n] = R[n] * gd + r->rel_r * gw;
            r->rel_xf--;
        }

        if (r->engaged && r->seg_len > 0) {
            /* 区間の末尾から先頭へ向かって読む = 逆再生 */
            int p = r->region_end - 1 - r->pos;
            float wl = rv_tap_h(r->hist, r->hist ? r->hist->L : 0, r->bufL, r->buflen, p);
            float wr = rv_tap_h(r->hist, r->hist ? r->hist->R : 0, r->bufR, r->buflen, p);

            /* 区間の変わり目だけ短くフェードしてクリックを消す */
            int rem = r->seg_len - r->pos;
            if (rem < RV_XFADE) {
                float k = (float)rem / (float)RV_XFADE;
                wl *= k; wr *= k;
            } else if (r->pos < RV_XFADE) {
                float k = (float)r->pos / (float)RV_XFADE;
                wl *= k; wr *= k;
            }

            L[n] = L[n] * g_dry + wl * g_wet;
            R[n] = R[n] * g_dry + wr * g_wet;
            r->rel_l = wl; r->rel_r = wr;      /* 解除時のフェード元 */

            /* Rate が1周したら対象区間を更新する (同じ場所を繰り返さない) */
            if (++r->pos >= r->seg_len) {
                r->seg_len = rv_seg_samples(r);
                r->region_end = r->widx + 1;
                r->pos = 0;
            }
        }

        if (++r->widx >= r->buflen) r->widx = 0;
    }
}

static void rv_format(void *s, int i, float n, char *buf, int len) {
    const rev_t *r = (const rev_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%s", sfx_div_name(n, r && sfx_triplet_on(r->triplet_n), 0)); break;
        case 4: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); break;
        case 1: snprintf(buf, (size_t)len, "%s", n >= 0.999f ? "REV" : "OFF"); break;
        case 2: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 3: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}

/* パッチ解除時: 逆再生を止める (バッファは残す) */
static void rv_release(void *s) {
    rev_t *r = (rev_t *)s;
    /* Roll / TapeStop と同じ理由で、ここでは戻さない (プツッ防止)。 */
    r->released = 1;
}

/* ロード時のプリセット: 1/16 の逆再生を Mix 0% → 100% で持ち上げる。
 * ノブを回すほど逆再生に置き換わっていく。
 *   rate: Triplet Off の一覧 (12 段) で 1/8 = 4/11
 *   trigger: 1.0 = REV (Trigger系は1.0到達で作動する規約) */
static const sfx_load_preset_t REVERSE_PRESET[] = {
    { "rate", 0.363636f, 0.363636f },   /* 1/8 (Triplet Off の一覧で 4/11) */
    { "trigger", 1.000000f, 1.000000f },
    { "mix", 0.000000f, 1.000000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

static int rv_step_count(void *s, int param) {
    const rev_t *r = (const rev_t *)s;
    return param == 0 ? sfx_div_count(sfx_triplet_on(r->triplet_n), 0) : 0;
}

const subfx_class_t subfx_reverse = {
    .id = "reverse", .name = "Reverse",
    .n_params = 5, .params = P_RV,
    .create = rv_create, .destroy = rv_destroy,
    .set_param = rv_set_param, .set_tempo = rv_set_tempo,
    .process = rv_process, .reset = rv_reset,
    .format_value = rv_format, .step_count = rv_step_count,
    .release = rv_release,
    .keeps_history = 1,
    .load_preset = REVERSE_PRESET,
    .set_history = rv_set_history,
};
