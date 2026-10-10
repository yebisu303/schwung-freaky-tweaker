/* subfx_effgate.c — Effective Gate (Insert)
 *
 * パフォーマンス用のゲート。Threshold を絶対値で決めるのではなく、
 * **過去 1小節 (BPM 基準) の音量 (RMS の移動平均) に対する相対値**で決める。
 * これで入力レベルが変わっても、Amount の効き方が一定になる。
 * 小節単位で平均を取るので、フレーズの繰り返しに対して基準が安定する
 * (固定の3秒だとテンポによって小節の区切りとずれ、ムラが出ていた)。
 *
 *   Amount   0% … Threshold = 0 (原音そのまま)
 *   Amount  50% … Threshold = RMS (平均的な音量の中心。半分くらいが切れる)
 *   Amount 100% … Threshold = RMS × 2.1 (小さい音は切れ、大きい音は残る)
 *   (窓が 1小節 = 120BPM で 2秒に短くなったぶん、平均が直近の大きい音に
 *    引きずられやすい。3秒窓のときの 2.2倍だと完全無音になったので 2.0倍に)
 *
 * RMS (実効値) を使うのは、ピーク基準だとキック1発で3秒間 Threshold が
 * 張り付き、静かな部分が全部切れてしまうため。RMS なら一発に引きずられない。
 *
 * Attack / Hold / Release / OutGain は Noise Gate と同じ。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

#define EG_WINDOW_BARS 1.f     /* 平均を取る長さ (小節)。BPM から秒へ換算 */

typedef struct {
    int sr;
    float rms_sq;       /* RMS^2 の移動平均 (3秒) */
    float env;          /* 検出用の速い包絡 */
    float gain;
    float amt_n, atk_n, hold_n, rel_n;
    float hold_count;
    float bpm;
    int seeded;         /* 0 = rms_sq が未初期化。次の set_input_level で種を受け取る */
} eg_t;

static const sfx_param_desc_t P[] = {
    { "amount",   "Amount",  "%",  0.f, 100.f,  0.0f, 0 },
    { "attack",   "Attack",  "ms", 0.1f, 100.f, 0.1f, 0 },
    { "hold",     "Hold",    "ms", 0.f, 500.f,  0.2f, 0 },
    { "release",  "Release", "ms", 1.f, 1000.f, 0.4f, 0 },
    { "out_gain", "OutGain", "dB", 0.f, 2.f,    0.5f, 0 },
};
/* ロード時: Amount 0 → 100 で、回すほど切れていく */
static const sfx_load_preset_t EG_PRESET[] = {
    { "amount", 0.000000f, 1.000000f },
    { "attack", 0.000000f, 0.000000f },
    { "hold", 0.080000f, 0.080000f },
    { "release", 0.340000f, 0.340000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

static float eg_atk_ms(float n)  { return 0.1f * powf(1000.f, sfx_clamp01(n)); }
static float eg_hold_ms(float n) { return 500.f * sfx_clamp01(n); }
static float eg_rel_ms(float n)  { return 1.f * powf(1000.f, sfx_clamp01(n)); }

static void *eg_create(int sr) {
    eg_t *g = (eg_t *)calloc(1, sizeof(eg_t));
    g->sr = sr;
    g->amt_n = 0.f; g->atk_n = P[1].def_norm; g->hold_n = P[2].def_norm; g->rel_n = P[3].def_norm;
    g->gain = 1.f;
    g->bpm = 120.f;
    return g;
}
static void eg_destroy(void *s) { free(s); }
static void eg_set_tempo(void *s, float bpm) { ((eg_t *)s)->bpm = bpm; }
static void eg_reset(void *s) { eg_t *g = (eg_t *)s; g->rms_sq = 0.f; g->env = 0.f; g->gain = 1.f; g->hold_count = 0.f; g->seeded = 0; }
/* ホストが常時測っている 1 小節平均を、平均の初期値として受け取る (v1.9.0)。
 * 確保直後 / reset 直後の最初の 1 回だけ使い、以後は自分の入力で測り続ける
 * (Insert の 2 段目以降や FX Focus 使用時は、実際の入力が原音と違うため)。
 * これが無いと平均が 0 から始まり、パンチイン後 1 小節ほど Threshold が
 * 低すぎて何も切れなかった。 */
static void eg_set_input_level(void *s, float mean_sq) {
    eg_t *g = (eg_t *)s;
    if (g->seeded) return;
    g->rms_sq = mean_sq > 0.f ? mean_sq : 0.f;
    g->seeded = 1;
}
static void eg_set(void *s, int i, float n) {
    eg_t *g = (eg_t *)s; n = sfx_clamp01(n);
    switch (i) { case 0: g->amt_n = n; break; case 1: g->atk_n = n; break;
                 case 2: g->hold_n = n; break; case 3: g->rel_n = n; break; default: break; }
}

static void eg_process(void *s, float *L, float *R, int frames) {
    eg_t *g = (eg_t *)s;
    const float sr = (float)g->sr;
    float atk = 1.f - expf(-1.f / (eg_atk_ms(g->atk_n) * 0.001f * sr));
    float rel = 1.f - expf(-1.f / (eg_rel_ms(g->rel_n) * 0.001f * sr));
    float env_a = 1.f - expf(-1.f / (0.010f * sr));
    /* 平均窓 = 1小節 (秒) = 4拍 × 60/BPM */
    float bpm = g->bpm > 20.f ? g->bpm : 120.f;
    float win_sec = EG_WINDOW_BARS * 4.f * 60.f / bpm;
    float rms_a = 1.f - expf(-1.f / (win_sec * sr));
    float hold_samples = eg_hold_ms(g->hold_n) * 0.001f * sr;
    float amt = sfx_clamp01(g->amt_n);
    /* Threshold の倍率: 0%→0, 50%→1.0 (RMS そのもの), 100%→2.1。
     * 以前は 100%→3.0 で完全に無音になったが、パフォーマンス用途では
     * 「一番深く切っても大きい音は残る」ほうが使いやすい。
     * 2.4 倍だと大きい音まで切れてしまうので 2.0 が上限 (実測)。 */
    /* 上半分 (50〜100%) を Log カーブにして、深く切る領域を細かく調整できるようにする。
     * 線形だと 75〜100% の変化が急すぎた。 */
    float mult;
    if (amt <= 0.5f) mult = amt * 2.f;
    else {
        float u = (amt - 0.5f) * 2.f;                 /* 0..1 */
        float k = logf(1.f + u * 9.f) / logf(10.f);   /* Log: 序盤で伸び、後半は緩やか */
        mult = 1.f + k * 1.1f;                        /* 1.0 → 2.1 */
    }

    for (int n = 0; n < frames; n++) {
        float in = fmaxf(fabsf(L[n]), fabsf(R[n]));
        /* 1小節ぶんの RMS (常に更新。ゲートが閉じていても入力は測る) */
        g->rms_sq += rms_a * (in * in - g->rms_sq);
        float rms = sqrtf(g->rms_sq);
        /* 速い包絡 */
        if (in > g->env) g->env = in; else g->env += (in - g->env) * env_a;

        float thr = rms * mult;
        int open = (amt <= 0.001f) || (g->env >= thr);
        if (open) g->hold_count = hold_samples;
        else if (g->hold_count > 0.f) { g->hold_count -= 1.f; open = 1; }

        float target = open ? 1.f : 0.f;
        g->gain += (target - g->gain) * (target > g->gain ? atk : rel);
        L[n] *= g->gain; R[n] *= g->gain;
    }
}
static void eg_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 1: snprintf(buf, (size_t)len, "%.1fms", eg_atk_ms(n)); break;
        case 2: snprintf(buf, (size_t)len, "%.0fms", eg_hold_ms(n)); break;
        case 3: snprintf(buf, (size_t)len, "%.0fms", eg_rel_ms(n)); break;
        case 4: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}
const subfx_class_t subfx_effgate = {
    .id = "effgate", .name = "Gate",   /* v1.9.0: 表示名を Gate へ。id は互換のため据え置き */
    .n_params = 5, .params = P,
    .create = eg_create, .destroy = eg_destroy,
    .set_param = eg_set, .set_tempo = eg_set_tempo,
    .process = eg_process, .reset = eg_reset,
    .set_input_level = eg_set_input_level,
    .format_value = eg_format, .load_preset = EG_PRESET,
};
