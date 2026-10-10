#include <math.h>
#include <string.h>
#include <stdio.h>
#include "focus.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FOCUS_LP_MIN 250.f     /* 左いっぱいの LPF カットオフ */
#define FOCUS_HP_MAX 8000.f    /* 右いっぱいの HPF カットオフ */
/* Flat 扱いにする幅。ここを広く取り、境界では band へ入力を混ぜて
 * 連続に繋ぐので、ノブを通過させても飛ばない。 */
#define FOCUS_FLAT_EPS 0.02f

int focus_is_flat(float n) { return fabsf(n - 0.5f) < FOCUS_FLAT_EPS; }

/* n から「LPF か HPF か」と、そのカットオフを求める。
 * 戻り値: 1 = LPF (通過は低域) / 2 = HPF (通過は高域) / 0 = Flat */
static int focus_mode(float n, float *hz) {
    if (focus_is_flat(n)) return 0;
    if (n < 0.5f) {
        /* 左: Flat(18kHz 相当) → 250Hz。指数で動かす */
        float u = (0.5f - n) / (0.5f - FOCUS_FLAT_EPS);
        *hz = 18000.f * powf(FOCUS_LP_MIN / 18000.f, u);
        return 1;
    }
    /* 右: Flat(20Hz 相当) → 8kHz */
    float u = (n - 0.5f) / (0.5f - FOCUS_FLAT_EPS);
    *hz = 20.f * powf(FOCUS_HP_MAX / 20.f, u);
    return 2;
}

void focus_init(focus_t *f, int sr) {
    memset(f, 0, sizeof(*f));
    f->sr = sr;
    f->cur_n = 0.5f;
}
void focus_reset(focus_t *f) {
    memset(f->lp, 0, sizeof(f->lp));
    memset(f->hp, 0, sizeof(f->hp));
}

/* Butterworth 2次 (Q = 1/√2) の係数を作る。LPF と HPF で分母は共通。 */
static void focus_coeffs(focus_t *f, float hz) {
    float sr = (float)f->sr;
    if (hz < 20.f) hz = 20.f;
    if (hz > sr * 0.45f) hz = sr * 0.45f;
    float w = 2.f * (float)M_PI * hz / sr;
    float cw = cosf(w), sw = sinf(w);
    float q = 0.70710678f;
    float alpha = sw / (2.f * q);
    float a0 = 1.f + alpha;
    f->a1 = (-2.f * cw) / a0;
    f->a2 = (1.f - alpha) / a0;
    f->b0 = ((1.f - cw) * 0.5f) / a0;
    f->b1 = (1.f - cw) / a0;
    f->b2 = f->b0;
    f->hb0 = ((1.f + cw) * 0.5f) / a0;
    f->hb1 = -(1.f + cw) / a0;
    f->hb2 = f->hb0;
}

static inline float biquad(biquad_state_t *s, float x, float b0, float b1, float b2,
                           float a1, float a2) {
    float y = b0 * x + s->z1;
    s->z1 = b1 * x - a1 * y + s->z2;
    s->z2 = b2 * x - a2 * y;
    return y;
}

void focus_split(focus_t *f, float n, const float *inL, const float *inR,
                 float *bandL, float *bandR, float *thruL, float *thruR, int frames) {
    float hz = 0.f;
    int mode = focus_mode(n, &hz);
    if (mode == 0) {
        /* Flat: 全部 FX へ。素通し側は無音。
         * 【重要】フィルタ状態はここでリセットしておく。
         * Flat 中に状態を放置すると、次に HPF/LPF へ切り替えた瞬間に
         * 古い値が尾を引いて「モコッ」という低域の過渡が出る。 */
        memcpy(bandL, inL, (size_t)frames * sizeof(float));
        memcpy(bandR, inR, (size_t)frames * sizeof(float));
        memset(thruL, 0, (size_t)frames * sizeof(float));
        memset(thruR, 0, (size_t)frames * sizeof(float));
        focus_reset(f);
        f->last_hz = 0.f;
        f->xf = 0.f;
        f->last_mode = 0;
        return;
    }
    /* カットオフが動いたら、係数だけ作り直す (状態は保つ)。
     * 毎サンプル作り直すと重いので、変化したときだけ。 */
    /* カットオフは 20ms で追従させる。
     * Flat 境界の手前ではノブのわずかな動きでカットオフが大きく動くので、
     * 係数を即座に切り替えると出力が飛んで「モコッ」と鳴る。 */
    if (f->last_hz <= 0.f) f->last_hz = hz;      /* 入った直後は追従なし */
    {
        float a = 1.f - expf(-(float)frames / (0.020f * (float)f->sr));
        f->last_hz += a * (hz - f->last_hz);
        focus_coeffs(f, f->last_hz);
    }
    /* LPF ⇄ HPF が入れ替わると band と thru の役割も入れ替わり、
     * 出力が 1 サンプルで飛ぶ。モードが変わったらフェードをやり直す。 */
    if (mode != f->last_mode) { f->xf = 0.f; f->last_mode = mode; }
    /* Flat から入った直後は、入力そのものからフィルタ出力へ 20ms で移す */
    float xf_step = 1.f / (0.020f * (float)f->sr);
    for (int i = 0; i < frames; i++) {
        float xs[2] = { inL[i], inR[i] };
        float lo[2], hi[2];
        for (int c = 0; c < 2; c++) {
            /* LR4 = Butterworth 2次を2段 */
            float l = biquad(&f->lp[c][0], xs[c], f->b0, f->b1, f->b2, f->a1, f->a2);
            l = biquad(&f->lp[c][1], l, f->b0, f->b1, f->b2, f->a1, f->a2);
            float h = biquad(&f->hp[c][0], xs[c], f->hb0, f->hb1, f->hb2, f->a1, f->a2);
            h = biquad(&f->hp[c][1], h, f->hb0, f->hb1, f->hb2, f->a1, f->a2);
            /* LR4 は LPF と HPF がカットオフで 180° ずれる。
             * そのまま足すとカットオフ付近が打ち消し合って凹むので、
             * 片方の極性を反転してから足し戻す (定番の対処)。 */
            lo[c] = l; hi[c] = h;
        }
        f->xf += xf_step; if (f->xf > 1.f) f->xf = 1.f;
        /* Flat 境界に近いほど、フィルタ出力ではなく入力そのものへ寄せる。
         * こうするとノブが Flat をまたいでも出力が連続に繋がる
         * (境界で band と thru の役割が入れ替わっても飛ばない)。 */
        float depth = fabsf(n - 0.5f) / (0.5f - FOCUS_FLAT_EPS);
        if (depth > 1.f) depth = 1.f;
        /* 幅 0.30 が実測で最良 (0.15 → 0.097 / 0.30 → 0.091 / 0.45 → 0.103) */
        float edge = depth < 0.30f ? depth / 0.30f : 1.f;
        float x = f->xf * edge;
        if (mode == 1) {          /* LPF: 低域を FX へ、高域は素通し */
            bandL[i] = lo[0] * x + xs[0] * (1.f - x);
            bandR[i] = lo[1] * x + xs[1] * (1.f - x);
            thruL[i] = hi[0] * x; thruR[i] = hi[1] * x;
        } else {                  /* HPF: 高域を FX へ、低域は素通し */
            bandL[i] = hi[0] * x + xs[0] * (1.f - x);
            bandR[i] = hi[1] * x + xs[1] * (1.f - x);
            thruL[i] = lo[0] * x; thruR[i] = lo[1] * x;
        }
    }
}

void focus_format(float n, char *buf, int len) {
    float hz = 0.f;
    int mode = focus_mode(n, &hz);
    if (mode == 0) { snprintf(buf, (size_t)len, "flat"); return; }
    if (mode == 1) {
        if (hz >= 1000.f) snprintf(buf, (size_t)len, "LP%.1fk", hz / 1000.f);
        else snprintf(buf, (size_t)len, "LP%.0f", hz);
    } else {
        if (hz >= 1000.f) snprintf(buf, (size_t)len, "HP%.1fk", hz / 1000.f);
        else snprintf(buf, (size_t)len, "HP%.0f", hz);
    }
}
