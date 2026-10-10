#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "pvoc.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---- radix-2 複素 FFT (in-place) ---- */
static void fft(float *re, float *im, int n, int inverse) {
    /* bit reversal */
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = 2.0 * M_PI / len * (inverse ? 1 : -1);
        float wr = (float)cos(ang), wi = (float)sin(ang);
        for (int i = 0; i < n; i += len) {
            float cr = 1.f, ci = 0.f;
            for (int j = 0; j < len / 2; j++) {
                int a = i + j, b = i + j + len / 2;
                float xr = re[b] * cr - im[b] * ci, xi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr;        im[a] += xi;
                float ncr = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = ncr;
            }
        }
    }
    if (inverse) for (int i = 0; i < n; i++) { re[i] /= n; im[i] /= n; }
}

static float wrap_pi(float x) {
    while (x > (float)M_PI) x -= 2.f * (float)M_PI;
    while (x < -(float)M_PI) x += 2.f * (float)M_PI;
    return x;
}

int pvoc_init(pvoc_t *p, int sr) {
    memset(p, 0, sizeof(*p));
    p->sr = sr; p->ratio = 1.0; p->read_rate = 0.0;
    p->smear = 0.f; p->smear_rng = 0x12345678u;
    for (int i = 0; i < PV_N; i++) p->win[i] = 0.5f * (1.f - cosf(2.f * (float)M_PI * i / PV_N));
    p->hist_len = PV_N * 8;
    p->hist = (float *)calloc((size_t)p->hist_len, sizeof(float));
    p->stretch_len = PV_N * 16;
    p->stretch = (float *)calloc((size_t)p->stretch_len, sizeof(float));
    return (p->hist && p->stretch) ? 0 : -1;
}
void pvoc_free(pvoc_t *p) { free(p->hist); free(p->stretch); p->hist = p->stretch = 0; }
void pvoc_reset(pvoc_t *p) {
    memset(p->in_fifo, 0, sizeof p->in_fifo); p->in_count = 0;
    memset(p->ola, 0, sizeof p->ola); p->ola_read = 0;
    memset(p->last_phase, 0, sizeof p->last_phase);
    memset(p->sum_phase, 0, sizeof p->sum_phase);
    if (p->hist) memset(p->hist, 0, (size_t)p->hist_len * sizeof(float));
    if (p->stretch) memset(p->stretch, 0, (size_t)p->stretch_len * sizeof(float));
    p->hist_w = 0; p->stretch_w = 0; p->read_pos = 0.0; p->ana_pos = 0.0; p->primed = 0;
}
void pvoc_set_ratio(pvoc_t *p, double ratio) { if (ratio < 0.25) ratio = 0.25; if (ratio > 4.0) ratio = 4.0; p->ratio = ratio; }
void pvoc_set_read_rate(pvoc_t *p, double rate) { if (rate < 0.0) rate = 0.0; p->read_rate = rate; }
/* smear は 0..1 が「位相のずれ ±π まで」。1 を超える値も受け付け、
 * ビンごとに複数回ずらすことでさらに崩す (Lo-Fi Codec の Blur 100% 用)。 */
/* smear は 0..1 が「位相のずれ ±π まで」。1 を超える値も受け付け、
 * さらに大きく崩す (Lo-Fi Codec の Blur 100% 用)。 */
void pvoc_set_smear(pvoc_t *p, float smear) { p->smear = smear < 0.f ? 0.f : (smear > 4.f ? 4.f : smear); }

/* 1フレーム分の TSM: hist の ana_pos から PV_N を切り出し、位相処理して OLA へ */
static void pvoc_frame(pvoc_t *p) {
    static float re[PV_N], im[PV_N];
    /* 解析フレーム切り出し (線形補間で小数位置に対応) */
    for (int i = 0; i < PV_N; i++) {
        double pos = p->ana_pos + i;
        int i0 = (int)floor(pos); double fr = pos - i0;
        int a = i0 % p->hist_len, b = (i0 + 1) % p->hist_len;
        if (a < 0) a += p->hist_len;
        if (b < 0) b += p->hist_len;
        re[i] = (float)(p->hist[a] * (1.0 - fr) + p->hist[b] * fr) * p->win[i];
        im[i] = 0.f;
    }
    fft(re, im, PV_N, 0);

    /* 解析ホップ Ra = Rs / ratio (伸ばすほど Ra は短い) */
    double Ra = PV_HOP / p->ratio;
    double Rs = PV_HOP;

    float mag[PV_BINS], pha[PV_BINS], newpha[PV_BINS];
    for (int k = 0; k < PV_BINS; k++) { mag[k] = sqrtf(re[k] * re[k] + im[k] * im[k]); pha[k] = atan2f(im[k], re[k]); }

    /* ピーク検出 (両隣2つより大きい) と、各ピークの真の周波数から合成位相を決める */
    int is_peak[PV_BINS]; memset(is_peak, 0, sizeof is_peak);
    for (int k = 2; k < PV_BINS - 2; k++)
        if (mag[k] > mag[k-1] && mag[k] > mag[k-2] && mag[k] > mag[k+1] && mag[k] > mag[k+2]) is_peak[k] = 1;

    for (int k = 0; k < PV_BINS; k++) {
        if (!is_peak[k]) continue;
        float omega_k = 2.f * (float)M_PI * k / PV_N;                 /* ビン周波数 (rad/sample) */
        float expected = omega_k * (float)Ra;
        float dphi = wrap_pi(pha[k] - p->last_phase[k] - expected);   /* 真の周波数のずれ */
        float omega_true = omega_k + dphi / (float)Ra;
        p->sum_phase[k] += omega_true * (float)Rs;
        /* 位相スミア: 合成位相にランダムなずれを足す。
         * 周波数 (omega_true) は触らないのでピッチは変わらず、
         * ビン同士の位相関係だけが崩れて濁る。ずれは最大 ±π。 */
        if (p->smear > 0.f) {
            p->smear_rng = p->smear_rng * 1664525u + 1013904223u;
            float r = ((float)(p->smear_rng >> 8) / 16777216.f) * 2.f - 1.f;   /* -1..1 */
            p->sum_phase[k] += r * (float)M_PI * p->smear;
        }
        newpha[k] = p->sum_phase[k];
    }
    /* ピーク以外は、最寄りのピークと同じ回転角で回す (peak locking) */
    int last_peak = -1;
    for (int k = 0; k < PV_BINS; k++) {
        if (is_peak[k]) { last_peak = k; continue; }
        /* 前後のピークのうち近い方を選ぶ */
        int next_peak = -1;
        for (int j = k + 1; j < PV_BINS; j++) if (is_peak[j]) { next_peak = j; break; }
        int ref = last_peak;
        if (ref < 0 || (next_peak >= 0 && next_peak - k < k - last_peak)) ref = next_peak;
        if (ref < 0) { newpha[k] = pha[k]; continue; }
        float rot = newpha[ref] - pha[ref];
        newpha[k] = pha[k] + rot;
    }
    for (int k = 0; k < PV_BINS; k++) p->last_phase[k] = pha[k];

    /* 合成 */
    for (int k = 0; k < PV_BINS; k++) { re[k] = mag[k] * cosf(newpha[k]); im[k] = mag[k] * sinf(newpha[k]); }
    for (int k = 1; k < PV_N / 2; k++) { re[PV_N - k] = re[k]; im[PV_N - k] = -im[k]; }
    fft(re, im, PV_N, 1);

    /* 窓を掛けて OLA (Hann^2 の 75% overlap は合計 1.5 なので正規化) */
    const float norm = 1.f / 1.5f;
    for (int i = 0; i < PV_N; i++) {
        int idx = (p->stretch_w + i) % p->stretch_len;
        p->stretch[idx] += re[i] * p->win[i] * norm;
    }
    /* 次フレームの書き込み先を Rs 進め、その区間を出力可能にする。
     * 進めた先の PV_N 領域は後で足すのでゼロクリアしておく */
    for (int i = 0; i < PV_HOP; i++) {
        int idx = (p->stretch_w + PV_N + i) % p->stretch_len;
        p->stretch[idx] = 0.f;
    }
    p->stretch_w = (p->stretch_w + PV_HOP) % p->stretch_len;
    p->ana_pos += Ra;
}

void pvoc_process(pvoc_t *p, const float *in, float *out, int frames) {
    for (int n = 0; n < frames; n++) {
        /* 入力を履歴へ */
        p->hist[p->hist_w] = in[n];
        p->hist_w = (p->hist_w + 1) % p->hist_len;
        p->in_count++;

        /* 解析位置が「履歴に PV_N ぶん溜まった」範囲に入ったらフレームを処理。
         * ratio 倍に伸ばすので、入力 Ra ごとに 1 フレーム (出力 Rs) 作る */
        while (p->ana_pos + PV_N <= (double)p->in_count) pvoc_frame(p);

        /* 伸ばしたストリームを ratio 倍速で読んで元の長さに戻す (= ピッチ上昇) */
        double avail = (double)(p->stretch_w) ;   /* 書き込み済み位置 */
        (void)avail;
        if (!p->primed) {
            /* 最初のフレームが揃うまでは無音 (レイテンシ) */
            if (p->in_count >= PV_N + PV_HOP) { p->primed = 1; p->read_pos = 0.0; }
            out[n] = 0.f;
            continue;
        }
        int i0 = (int)p->read_pos % p->stretch_len; if (i0 < 0) i0 += p->stretch_len;
        int i1 = (i0 + 1) % p->stretch_len;
        float fr = (float)(p->read_pos - floor(p->read_pos));
        out[n] = p->stretch[i0] * (1.f - fr) + p->stretch[i1] * fr;
        /* read_rate が指定されていればそちらで読む。
         * 1.0 なら伸縮したストリームを等速で読む = ピッチは変わらず、
         * 位相の崩れ (=濁り) だけが残る。 */
        p->read_pos += (p->read_rate > 0.0) ? p->read_rate : p->ratio;
    }
}
