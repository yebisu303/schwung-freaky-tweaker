#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "fdn.h"

/* 遅延長 (ms)。互いに素に近い値。
 * 最短を短く (23ms) 取って初期密度を稼ぎ、最長は文献の 400ms に近づける。
 * 以前は最短 97ms で、最初の 50ms に反射が無く立ち上がりが粗かった。 */
static const float FDN_MS[FDN_N] = { 23.1f, 41.7f, 67.3f, 103.9f, 149.3f, 211.7f, 293.9f, 389.3f };
/* A: 各線の LFO 周期 (Hz)。互いに素な比で、揺れが同期しないようにする */
static const float FDN_MOD_HZ[FDN_N] = { 0.13f, 0.17f, 0.23f, 0.29f, 0.31f, 0.37f, 0.41f, 0.47f };
/* 深いほど金属感が減るが、深すぎるとコーラス的なピッチ揺れが出る。
 * 実測: 0.8ms で共鳴ピーク比 10.2、1.5ms で 6.5、2.5ms で 4.4 (旧 FDN は 17.1)。
 * 1.5ms では倍音が「きれいなオクターブ上」から僅かにずれて聞こえたので 1.0ms に。 */
#define FDN_MOD_DEPTH_MS 1.0f
/* B: 入力拡散のオールパス長 (ms) と係数 */
static const float FDN_DIFF_MS[FDN_DIFF] = { 4.7f, 7.9f, 12.3f, 18.1f };
#define FDN_DIFF_G 0.62f
/* E: 左右の重み。奇数番を L 寄り、偶数番を R 寄りに */
static const float FDN_WL[FDN_N] = { 1.0f, 0.1f, 0.9f, 0.2f, 0.8f, 0.3f, 0.7f, 0.4f };
static const float FDN_WR[FDN_N] = { 0.1f, 1.0f, 0.2f, 0.9f, 0.3f, 0.8f, 0.4f, 0.7f };

int fdn_init(fdn_t *f, int sr, float scale) {
    memset(f, 0, sizeof(*f));
    f->sr = sr; f->scale = scale;
    f->mod_depth = FDN_MOD_DEPTH_MS * 0.001f * sr;
    for (int i = 0; i < FDN_N; i++) {
        f->base[i] = FDN_MS[i] * scale * 0.001f * sr;
        if (f->base[i] < 16.f) f->base[i] = 16.f;
        f->len[i] = (int)(f->base[i] + f->mod_depth * 2.f) + 8;
        f->line[i] = (float *)calloc((size_t)f->len[i], sizeof(float));
        if (!f->line[i]) return -1;
        f->mod_rate[i] = FDN_MOD_HZ[i];
        f->mod_ph[i] = (float)i * 0.7f;          /* 位相をばらす */
    }
    for (int k = 0; k < FDN_DIFF; k++) {
        f->ap_len[k] = (int)(FDN_DIFF_MS[k] * 0.001f * sr);
        if (f->ap_len[k] < 4) f->ap_len[k] = 4;
        f->ap[k] = (float *)calloc((size_t)f->ap_len[k], sizeof(float));
        if (!f->ap[k]) return -1;
    }
    f->ap_g = FDN_DIFF_G;
    f->t60 = 3.f; f->damp = 0.3f;
    return 0;
}
void fdn_free(fdn_t *f) {
    for (int i = 0; i < FDN_N; i++) free(f->line[i]);
    for (int k = 0; k < FDN_DIFF; k++) free(f->ap[k]);
}
void fdn_reset(fdn_t *f) {
    for (int i = 0; i < FDN_N; i++) { memset(f->line[i], 0, (size_t)f->len[i] * sizeof(float)); f->widx[i] = 0; f->lp[i] = 0.f; }
    for (int k = 0; k < FDN_DIFF; k++) { memset(f->ap[k], 0, (size_t)f->ap_len[k] * sizeof(float)); f->ap_idx[k] = 0; }
}
void fdn_set(fdn_t *f, float t60_sec, float damp01) {
    if (t60_sec < 0.1f) t60_sec = 0.1f;
    f->t60 = t60_sec; f->damp = damp01 < 0.f ? 0.f : (damp01 > 1.f ? 1.f : damp01);
}

static inline float tap(const float *buf, int len, int widx, float delay) {
    float rp = (float)widx - delay;
    while (rp < 0) rp += len;
    while (rp >= len) rp -= len;
    int i0 = (int)rp; int i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = rp - i0;
    return buf[i0] + (buf[i1] - buf[i0]) * fr;
}

void fdn_process(fdn_t *f, const float *in, float *outL, float *outR, int frames) {
    float g[FDN_N];
    for (int i = 0; i < FDN_N; i++)
        g[i] = powf(10.f, -3.f * f->base[i] / (f->t60 * (float)f->sr));
    float lp_a = 0.15f + 0.6f * f->damp;
    const float hs = 1.f / sqrtf((float)FDN_N);
    float mod_inc[FDN_N];
    for (int i = 0; i < FDN_N; i++) mod_inc[i] = 2.f * (float)M_PI * f->mod_rate[i] / (float)f->sr;

    for (int n = 0; n < frames; n++) {
        /* B: 入力拡散 (オールパス直列)。入力を一気に密にする */
        float x = in[n];
        for (int k = 0; k < FDN_DIFF; k++) {
            float d = f->ap[k][f->ap_idx[k]];
            float y = -f->ap_g * x + d;
            f->ap[k][f->ap_idx[k]] = x + f->ap_g * y;
            if (++f->ap_idx[k] >= f->ap_len[k]) f->ap_idx[k] = 0;
            x = y;
        }

        /* 各線を A: モジュレーションした位置から読む */
        float v[FDN_N], yl = 0.f, yr = 0.f;
        for (int i = 0; i < FDN_N; i++) {
            f->mod_ph[i] += mod_inc[i];
            if (f->mod_ph[i] > 2.f * (float)M_PI) f->mod_ph[i] -= 2.f * (float)M_PI;
            float d = f->base[i] + f->mod_depth * sinf(f->mod_ph[i]);
            v[i] = tap(f->line[i], f->len[i], f->widx[i], d);
            /* E: 左右で重みを変えて足す */
            yl += v[i] * FDN_WL[i];
            yr += v[i] * FDN_WR[i];
        }
        /* 左右の重み合計が 4.4 (全線 1.0 なら 8) なので、音量を揃えるため 8/4.4 倍する */
        outL[n] = yl * hs;
        outR[n] = yr * hs;

        /* Hadamard 8x8 で混合 */
        float m[FDN_N];
        m[0] = v[0]+v[1]+v[2]+v[3]+v[4]+v[5]+v[6]+v[7];
        m[1] = v[0]-v[1]+v[2]-v[3]+v[4]-v[5]+v[6]-v[7];
        m[2] = v[0]+v[1]-v[2]-v[3]+v[4]+v[5]-v[6]-v[7];
        m[3] = v[0]-v[1]-v[2]+v[3]+v[4]-v[5]-v[6]+v[7];
        m[4] = v[0]+v[1]+v[2]+v[3]-v[4]-v[5]-v[6]-v[7];
        m[5] = v[0]-v[1]+v[2]-v[3]-v[4]+v[5]-v[6]+v[7];
        m[6] = v[0]+v[1]-v[2]-v[3]-v[4]-v[5]+v[6]+v[7];
        m[7] = v[0]-v[1]-v[2]+v[3]-v[4]+v[5]+v[6]-v[7];

        for (int i = 0; i < FDN_N; i++) {
            float z = m[i] * hs * g[i];
            f->lp[i] += lp_a * (z - f->lp[i]);
            f->line[i][f->widx[i]] = x + f->lp[i];
            if (++f->widx[i] >= f->len[i]) f->widx[i] = 0;
        }
    }
}
