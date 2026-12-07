#include <string.h>
#include <math.h>
#include "blur.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* radix-2 複素 FFT (in-place)。pvoc.c のものと同じ */
static void blur_fft(float *re, float *im, int n, int inverse) {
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

static float blur_wrap_pi(float x) {
    while (x > (float)M_PI) x -= 2.f * (float)M_PI;
    while (x < -(float)M_PI) x += 2.f * (float)M_PI;
    return x;
}

void blur_init(blur_t *b, int n) {
    memset(b, 0, sizeof(*b));
    int p = 64;
    while (p < n && p < BLUR_NMAX) p <<= 1;
    b->n = p; b->hop = p / 4;
    b->rng = 0x12345678u;
    for (int i = 0; i < b->n; i++) b->win[i] = 0.5f * (1.f - cosf(2.f * (float)M_PI * i / b->n));
}
void blur_reset(blur_t *b) {
    memset(b->in, 0, sizeof b->in); memset(b->ola, 0, sizeof b->ola);
    memset(b->last_phase, 0, sizeof b->last_phase); memset(b->sum_phase, 0, sizeof b->sum_phase);
    b->w = 0; b->fill = 0; b->count = 0;
}
void blur_set_smear(blur_t *b, float smear) { b->smear = smear < 0.f ? 0.f : (smear > 4.f ? 4.f : smear); }
int  blur_latency(const blur_t *b) { return b->n - 1; }

/* 直近 n サンプル (in[w] が最も古い) を 1 フレームとして処理し、ola[w..] へ重ねる */
static void blur_frame(blur_t *b) {
    const int N = b->n, BINS = N / 2 + 1, H = b->hop;
    float re[BLUR_NMAX], im[BLUR_NMAX];
    float mag[BLUR_BMAX], pha[BLUR_BMAX], newpha[BLUR_BMAX];
    unsigned char is_peak[BLUR_BMAX];
    for (int i = 0; i < N; i++) { re[i] = b->in[(b->w + i) % N] * b->win[i]; im[i] = 0.f; }
    blur_fft(re, im, N, 0);
    for (int k = 0; k < BINS; k++) { mag[k] = sqrtf(re[k] * re[k] + im[k] * im[k]); pha[k] = atan2f(im[k], re[k]); }

    memset(is_peak, 0, sizeof is_peak);
    for (int k = 2; k < BINS - 2; k++)
        if (mag[k] > mag[k-1] && mag[k] > mag[k-2] && mag[k] > mag[k+1] && mag[k] > mag[k+2]) is_peak[k] = 1;

    for (int k = 0; k < BINS; k++) {
        if (!is_peak[k]) continue;
        float omega_k = 2.f * (float)M_PI * k / N;
        float dphi = blur_wrap_pi(pha[k] - b->last_phase[k] - omega_k * (float)H);
        float omega_true = omega_k + dphi / (float)H;
        b->sum_phase[k] = blur_wrap_pi(b->sum_phase[k] + omega_true * (float)H);
        if (b->smear > 0.f) {
            b->rng = b->rng * 1664525u + 1013904223u;
            float r = ((float)(b->rng >> 8) / 16777216.f) * 2.f - 1.f;
            b->sum_phase[k] += r * (float)M_PI * b->smear;
        }
        newpha[k] = b->sum_phase[k];
    }
    /* ピーク以外は最寄りのピークと同じ回転角 (peak locking)。次のピークは後ろから一度だけ引いておく */
    int nextp[BLUR_BMAX]; { int np = -1; for (int k = BINS - 1; k >= 0; k--) { nextp[k] = np; if (is_peak[k]) np = k; } }
    int last_peak = -1;
    for (int k = 0; k < BINS; k++) {
        if (is_peak[k]) { last_peak = k; continue; }
        int next_peak = nextp[k];
        int ref = last_peak;
        if (ref < 0 || (next_peak >= 0 && next_peak - k < k - last_peak)) ref = next_peak;
        if (ref < 0) { newpha[k] = pha[k]; continue; }
        newpha[k] = pha[k] + (newpha[ref] - pha[ref]);
    }
    for (int k = 0; k < BINS; k++) b->last_phase[k] = pha[k];

    for (int k = 0; k < BINS; k++) { re[k] = mag[k] * cosf(newpha[k]); im[k] = mag[k] * sinf(newpha[k]); }
    for (int k = 1; k < N / 2; k++) { re[N - k] = re[k]; im[N - k] = -im[k]; }
    blur_fft(re, im, N, 1);
    const float norm = 1.f / 1.5f;      /* Hann^2 の 75% overlap の合計 */
    for (int i = 0; i < N; i++) b->ola[(b->w + i) % N] += re[i] * b->win[i] * norm;
}

void blur_process(blur_t *b, const float *in, float *out, int frames) {
    const int N = b->n;
    for (int n = 0; n < frames; n++) {
        b->in[b->w] = in[n];
        b->w = (b->w + 1) % N;          /* ここで in[w] / ola[w] が「n-1 サンプル前」の位置になる */
        b->count++;
        if (++b->fill >= b->hop) {
            b->fill = 0;
            if (b->count >= N) blur_frame(b);
        }
        /* ola[w] はこの先どのフレームも足さない (次のフレームは hop 先から)。出して、次の周回のために消す */
        out[n] = b->ola[b->w];
        b->ola[b->w] = 0.f;
    }
}
