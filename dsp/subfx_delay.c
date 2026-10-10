/* subfx_delay.c — ステレオディレイ (send版 / insert版)
 *
 * 同じDSPを2つのクラスとして公開する:
 *   Delay (Send)   : Send / Time / Type / Sync / Fdbk / Tone / Return / Triplet
 *                    常時100%wet。原音は他の行が担当する
 *   Delay (Insert) : Time / Type / Sync / Fdbk / Tone / Mix / OutGain / Triplet
 *                    直前の行にインサートするため Mix で原音とのバランスを取る
 *
 * パラメータの解釈は index ではなく key で分岐する。こうすることで
 * 並び順の違う2つのパラメータ表を1つの実装で共有できる。
 *
 * 【Type】(v1.9.45、Common、ユーザー指定): Normal / PingPong (既定 Normal)。Common の 3 番目 (FX Focus の下) に出すため
 * 表の中で Sync の前に置く (Common は表の順に並ぶ。パッチはキーで保存しているので表の順を変えても読める)。
 * PingPong: 入力の左右を 1 つにまとめ、1 回目の繰り返しは**左**、以降は左右交互 (フィードバックを反対側へ渡す)。
 * 繰り返しの間隔・フィードバック・Tone は Normal と同じ。原音 (Dry) は変えない
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

#define MAX_DELAY_SEC 2.5f   /* time最大2000ms + 余裕 */

typedef struct {
    int sr;
    /* 自前バッファは「フィードバック成分」だけを溜める。
     * 入力の履歴はホストの共有履歴 (hist) から読む。
     * 出力 = 履歴(delay) + 自前(delay)。書き込みは lp(出力)*fb のみ。
     * こうするとパンチインの瞬間から1発目の遅延音が出る
     * (自前バッファに入力を溜めていた頃はTime経過まで無音だった)。 */
    float *bufL, *bufR;
    int buflen, widx;
    const sfx_history_t *hist;
    float hist_gain;          /* 履歴からの取り込み量 (1=通常, 0=余韻のみ)。滑らかに追従 */
    float cur_hist_gain;
    float fb_gain;            /* フィードバック成分の読み出しゲイン。reset で 0、20ms で 1 へ (古い内容を消す代わり) */
    float *inL_fb, *inR_fb;   /* 共有履歴が無いときの代用 (単体テスト用) */
    float time_norm, fb, tone_norm, wet, sync, triplet, type;
    float bpm;
    float cur_dly_samps;
    float lpL, lpR;
    const sfx_param_desc_t *params;
    int n_params;
} dly_t;

/* Send版: 常時100%wet (Mixパラメータを持たない) */
static const sfx_param_desc_t P_SEND[] = {
    { "send",     "Send",  "%",  0.f,  100.f,  1.0f,  0 },
    { "time",     "Time",  "ms", 10.f, 2000.f, 0.35f, 2 },   /* Sync OFF 63.7ms、ON 1/8 */
    { "type",     "Type",  "",   0.f,  1.f,    0.f,   0, 0, 1 },   /* Common (v1.9.45)。Normal / PingPong */
    { "sync",     "Sync",  "",   0.f,  1.f,    0.f,   0, 0, 1 },   /* Common (v1.8.12: Morph から移動) */
    { "feedback", "Fdbk",  "%",  0.f,  95.f,   0.40f, 0 },
    { "tone",     "Tone",  "Hz", 500.f, 18000.f, 0.8f, 0 },
    { "return",   "Return","%",  0.f,  100.f,  1.0f,  0 },
    { "triplet",  "Triplet","",  0.f,  1.f,    0.f,   0, 0, 1 },   /* Common。Sync ON のときだけ表示 (v1.9.20) */
};

/* Insert版: Mix で原音とディレイ音のバランスを取る */
static float time_ms_free(float n);

/* Insert版: 入力は常に100%なので InGain は持たない。末尾は out_gain。 */
static const sfx_param_desc_t P_INS[] = {
    { "time",     "Time",   "ms", 10.f, 2000.f,  0.35f, 2 },   /* Sync OFF 63.7ms、ON 1/8 */
    { "type",     "Type",   "",   0.f,  1.f,     0.f,   0, 0, 1 },   /* Common (v1.9.45)。Normal / PingPong */
    { "sync",     "Sync",   "",   0.f,  1.f,     0.f,   0, 0, 1 },   /* Common (v1.8.12: Morph から移動) */
    { "feedback", "Fdbk",   "%",  0.f,  95.f,    0.40f, 0 },
    { "tone",     "Tone",   "Hz", 500.f, 18000.f, 0.8f, 0 },
    { "mix",      "Mix",    "%",  0.f,  100.f,   0.0f,  0 },
    { "out_gain", "OutGain","dB", 0.f,  2.f,     0.5f,  0 },
    { "triplet",  "Triplet","",   0.f,  1.f,     0.f,   0, 0, 1 },   /* Common。Sync ON のときだけ表示 (v1.9.20) */
};

static void dly_set_param_ins(void *s, int i, float n) {
    dly_t *d = (dly_t *)s; n = sfx_clamp01(n);
    switch (i) {       /* v1.9.45: 1 = Type を足したので以降が 1 つずつ後ろへ */
        case 0: d->time_norm = n; break;
        case 1: d->type = n; break;
        case 2: d->sync = n; break;
        case 3: d->fb = n; break;
        case 4: d->tone_norm = n; break;
        case 5: d->wet = n; break;    /* Mix */
        /* 6 = out_gain はホストが消費 */
        case 7: d->triplet = n; break;
        default: break;
    }
}
static void dly_format_ins(void *s, int i, float n, char *buf, int len) {
    dly_t *d = (dly_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0:
            if (d && d->sync >= 0.5f)
                snprintf(buf, (size_t)len, "%s", sfx_div_name(n, sfx_triplet_on(d->triplet), 0));
            else
                snprintf(buf, (size_t)len, "%.0fms", time_ms_free(n));
            break;
        case 1: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "PingPong" : "Normal"); break;
        case 2: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "ON" : "OFF"); break;
        case 7: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); break;
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 95.f); break;
        case 4: snprintf(buf, (size_t)len, "%.0fHz", 500.f * powf(36.f, n)); break;
        case 5: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 6: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}

static float time_ms_free(float n) { return 10.f * powf(200.f, sfx_clamp01(n)); }

static float target_delay_samps(dly_t *d) {
    float ms;
    if (d->sync >= 0.5f) {
        /* v1.9.10: 段階でなく連続に解釈する。開始・終了はホストが音符の格子点に揃えて渡すので、
         * 両端はちょうど音符の長さ、その間は滑らかに変わる (syncable = 2) */
        float quarters = sfx_div_q_smooth(d->time_norm, sfx_triplet_on(d->triplet));
        float bpm = d->bpm > 20.f ? d->bpm : 120.f;
        ms = quarters * (60000.f / bpm);
    } else {
        ms = time_ms_free(d->time_norm);
    }
    float s = ms * 0.001f * (float)d->sr;
    float maxs = (float)(d->buflen - 4);
    if (s < 8.f) s = 8.f;
    if (s > maxs) s = maxs;
    return s;
}

static void *dly_create_common(int sr, const sfx_param_desc_t *P, int np, float wet) {
    dly_t *d = (dly_t *)calloc(1, sizeof(dly_t));
    d->sr = sr;
    d->buflen = (int)(MAX_DELAY_SEC * sr);
    d->bufL = (float *)calloc((size_t)d->buflen, sizeof(float));
    d->bufR = (float *)calloc((size_t)d->buflen, sizeof(float));
    d->inL_fb = (float *)calloc((size_t)d->buflen, sizeof(float));
    d->inR_fb = (float *)calloc((size_t)d->buflen, sizeof(float));
    d->params = P; d->n_params = np;
    d->bpm = 120.f;
    d->wet = wet;
    d->hist_gain = 1.f; d->cur_hist_gain = 1.f; d->fb_gain = 1.f;
    /* 既定値をキーで拾う */
    for (int i = 0; i < np; i++) {
        const char *k = P[i].key;
        float v = P[i].def_norm;
        if (!strcmp(k, "time")) d->time_norm = v;
        else if (!strcmp(k, "feedback")) d->fb = v;
        else if (!strcmp(k, "tone")) d->tone_norm = v;
        else if (!strcmp(k, "sync")) d->sync = v;
        else if (!strcmp(k, "triplet")) d->triplet = v;
        else if (!strcmp(k, "type")) d->type = v;
        else if (!strcmp(k, "mix")) d->wet = v;
    }
    return d;
}
static void *dly_create_send(int sr) { return dly_create_common(sr, P_SEND, 8, 1.0f); }
static void *dly_create_ins(int sr)  { return dly_create_common(sr, P_INS, 8, 0.4f); }

/* Triplet は Sync ON のときだけ見せる (Sync OFF の Time は ms なので意味が無い)。
 * 一覧の末尾に置いてあるので、隠れても他のノブの位置は動かない */
static int dly_param_visible(void *s, int idx) {
    dly_t *d = (dly_t *)s;
    if (!strcmp(d->params[idx].key, "triplet")) return d->sync >= 0.5f;
    return 1;
}
/* Sync ON の Time は一覧から選ぶ (1 ノッチ = 1 段)。OFF は連続の ms */
static int dly_step_count(void *s, int param) {
    dly_t *d = (dly_t *)s;
    if (!strcmp(d->params[param].key, "time") && d->sync >= 0.5f) return sfx_div_count(sfx_triplet_on(d->triplet), 0);
    return 0;
}

static void dly_destroy(void *s) {
    dly_t *d = (dly_t *)s;
    if (!d) return;
    free(d->bufL); free(d->bufR); free(d->inL_fb); free(d->inR_fb); free(d);
}

static void dly_set_param(void *s, int i, float n) {
    dly_t *d = (dly_t *)s;
    if (i < 0 || i >= d->n_params) return;
    n = sfx_clamp01(n);
    const char *k = d->params[i].key;
    /* in_gain / send / out_gain / return はホストが消費するのでここには来ない */
    if (!strcmp(k, "time")) d->time_norm = n;
    else if (!strcmp(k, "feedback")) d->fb = n;
    else if (!strcmp(k, "tone")) d->tone_norm = n;
    else if (!strcmp(k, "sync")) d->sync = n;
    else if (!strcmp(k, "triplet")) d->triplet = n;
    else if (!strcmp(k, "type")) d->type = n;
    else if (!strcmp(k, "mix")) d->wet = n;
}

static void dly_set_tempo(void *s, float bpm) { ((dly_t *)s)->bpm = bpm; }

static void dly_reset(void *s) {
    dly_t *d = (dly_t *)s;
    /* 【重要】ここで 1.4MB を memset しない。
     * reset はパッチ切替の swap (オーディオスレッド) から呼ばれ、この機では 679μs、
     * Move の CPU ではブロック (2.9ms) を超えてドロップアウトになる
     * (Delay/Tape Echo/Warp でだけパンチイン時に「プツッ」と鳴った原因)。
     * 代わりに「古い内容を読まない」ようフィードバック成分の読み出しゲインを 0 から
     * 立ち上げ直す。バッファは書き込みで自然に上書きされる。 */
    d->lpL = d->lpR = 0.f;
    d->fb_gain = 0.f;
}

static inline float tap(const float *buf, int len, int widx, float delay) {
    float rp = (float)widx - delay;
    while (rp < 0) rp += (float)len;
    /* 【重要】折り返しの足し算は float なので、わずかに負だった値が len ちょうどに
     * 丸まることがある (buflen は 441000 = 19bit。float の仮数 24bit では
     * 端数が表現しきれない)。そのまま index にすると 1 個ぶん配列の外を読む
     * (ASan が heap-buffer-overflow で検出。v1.9.8) */
    while (rp >= (float)len) rp -= (float)len;
    int i0 = (int)rp; if (i0 >= len) i0 = len - 1; if (i0 < 0) i0 = 0;
    int i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = rp - (float)i0;
    return buf[i0] + (buf[i1] - buf[i0]) * fr;
}

static void dly_set_history(void *s, const sfx_history_t *h) { ((dly_t *)s)->hist = h; }
static void dly_set_history_gain(void *s, float g) { ((dly_t *)s)->hist_gain = g; }

static void dly_process(void *s, float *L, float *R, int frames) {
    dly_t *d = (dly_t *)s;
    float target = target_delay_samps(d);
    /* 共有履歴の読み出し基準。ホストは今ブロックの入力を書き終えてから process を呼ぶので、
     * widx は「ブロック末尾の次」を指す。サンプル n の遅延音は (frames - n) だけ手前が基準。 */
    const sfx_history_t *h = d->hist;
    if (d->cur_dly_samps <= 0.f) d->cur_dly_samps = target;
    float glide = expf(-1.f / (0.030f * (float)d->sr));
    float fb = 0.95f * d->fb;
    float fc = 500.f * powf(36.f, d->tone_norm);
    float a = 1.f - expf(-2.f * (float)M_PI * fc / (float)d->sr);
    /* Mix は等パワー (cos/sin)。線形だと Wet が原音と相関の低い遅延音のため、
     * 中間で約3dB音量が凹む。等パワーなら合計パワーが一定に保たれる。 */
    float wet_lin = d->wet;
    float g_dry = cosf(wet_lin * 1.5707963f), g_wet = sinf(wet_lin * 1.5707963f);

    /* 履歴ゲインは急変させるとプツッと鳴るので 10ms で追従させる */
    float hg_a = 1.f - expf(-1.f / (0.010f * (float)d->sr));
    float fg_a = 1.f - expf(-1.f / (0.020f * (float)d->sr));

    for (int n = 0; n < frames; n++) {
        d->cur_hist_gain += hg_a * (d->hist_gain - d->cur_hist_gain);
        d->cur_dly_samps = target + (d->cur_dly_samps - target) * glide;
        /* 入力の遅延音: 共有履歴があればそこから、無ければ自前 (テスト等) */
        float inL, inR;
        if (h) {
            double back = (double)(frames - n) + d->cur_dly_samps;
            inL = sfx_hist_tap(h->L, h->len, h->widx, back) * d->cur_hist_gain;
            inR = sfx_hist_tap(h->R, h->len, h->widx, back) * d->cur_hist_gain;
        } else {
            /* 共有履歴が無い (単体テストなど): 自前の履歴で代用 */
            inL = tap(d->inL_fb, d->buflen, d->widx, d->cur_dly_samps);
            inR = tap(d->inR_fb, d->buflen, d->widx, d->cur_dly_samps);
            d->inL_fb[d->widx] = L[n]; d->inR_fb[d->widx] = R[n];
        }
        /* フィードバック成分の遅延音 (自前バッファ) */
        d->fb_gain += fg_a * (1.f - d->fb_gain);
        float fbl = tap(d->bufL, d->buflen, d->widx, d->cur_dly_samps) * d->fb_gain;
        float fbr = tap(d->bufR, d->buflen, d->widx, d->cur_dly_samps) * d->fb_gain;
        float dl, dr;
        if (d->type >= 0.5f) {
            /* PingPong: 入力は左右をまとめて左へ。左のフィードバックは右へ、右は左へ渡す
             * → 1 回目 = 左、2 回目 = 右、3 回目 = 左 … と交互に跳ねる */
            float in = 0.5f * (inL + inR);
            dl = in + fbr;
            dr = fbl;
        } else {
            dl = inL + fbl; dr = inR + fbr;
        }
        d->lpL += a * (dl - d->lpL);
        d->lpR += a * (dr - d->lpR);
        d->bufL[d->widx] = d->lpL * fb;
        d->bufR[d->widx] = d->lpR * fb;
        d->widx++; if (d->widx >= d->buflen) d->widx = 0;
        L[n] = L[n] * g_dry + dl * g_wet;
        R[n] = R[n] * g_dry + dr * g_wet;
    }
}

static void dly_format(void *s, int i, float n, char *buf, int len) {
    dly_t *d = (dly_t *)s;
    if (!d || i < 0 || i >= d->n_params) { if (len) buf[0] = 0; return; }
    n = sfx_clamp01(n);
    const char *k = d->params[i].key;
    if (!strcmp(k, "time")) {
        if (d->sync >= 0.5f) snprintf(buf, (size_t)len, "%s", sfx_div_name(n, sfx_triplet_on(d->triplet), 0));
        else snprintf(buf, (size_t)len, "%.0fms", time_ms_free(n));
    } else if (!strcmp(k, "triplet")) snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off");
    else if (!strcmp(k, "type")) snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "PingPong" : "Normal");
    else if (!strcmp(k, "feedback")) snprintf(buf, (size_t)len, "%.0f%%", n * 95.f);
    else if (!strcmp(k, "tone")) snprintf(buf, (size_t)len, "%.0fHz", 500.f * powf(36.f, n));
    else if (!strcmp(k, "sync")) snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "ON" : "OFF");
    else if (!strcmp(k, "in_gain")) sfx_format_gain(buf, len, sfx_in_gain(n));
    else if (!strcmp(k, "out_gain")) sfx_format_gain(buf, len, sfx_out_gain(n));
    else snprintf(buf, (size_t)len, "%.0f%%", n * 100.f);
}

const subfx_class_t subfx_delay_send = {
    .id = "delay", .name = "Delay(Send)",
    .n_params = 8, .params = P_SEND,
    .create = dly_create_send, .destroy = dly_destroy,
    .set_param = dly_set_param, .set_tempo = dly_set_tempo,
    .process = dly_process, .reset = dly_reset,
    .format_value = dly_format,
    .param_visible = dly_param_visible, .step_count = dly_step_count,
    /* Send 版は共有履歴を使わない。
     * 履歴から読むと「パンチインした瞬間に過去の音が出てくる」動作になるが、
     * Send は原音を残したまま重ねる使い方なので、押してから送る方が自然。 */
};

/* ロード時: Mix を 0% → 100% にして、ノブを回すほどディレイに置き換わる */
static const sfx_load_preset_t DELAY_INS_PRESET[] = {
    { "time", 0.545455f, 0.545455f },   /* 1/4 (Triplet Off の一覧で 6/11) */
    { "sync", 1.000000f, 1.000000f },
    { "feedback", 0.527500f, 0.522500f },
    { "tone", 0.800000f, 0.800000f },
    { "mix", 0.000000f, 0.500000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_delay_insert = {
    .id = "delay_ins", .name = "Delay(Insert)",
    .n_params = 8, .params = P_INS,
    .create = dly_create_ins, .destroy = dly_destroy,
    .set_param = dly_set_param_ins, .set_tempo = dly_set_tempo,
    .process = dly_process, .reset = dly_reset,
    .format_value = dly_format_ins,
    .param_visible = dly_param_visible, .step_count = dly_step_count,
    .load_preset = DELAY_INS_PRESET,
    .has_tail = 1,
    .set_history = dly_set_history,
    .set_history_gain = dly_set_history_gain,
};
