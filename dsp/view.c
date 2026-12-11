/* view.c — Patch Mode の表示用データ (view.h 参照) */
#include "view.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

const char *view_mode_name(int mode) {
    static const char *N[VIEW_N_MODES] = { "Normal", "Waveform", "Oscilloscope", "Spectrum" };
    return (mode >= 0 && mode < VIEW_N_MODES) ? N[mode] : "Normal";
}

void view_init(fxm_view_t *v, int sr) {
    memset(v, 0, sizeof *v);
    v->sr = sr > 0 ? sr : 44100;
}

void view_feed(fxm_view_t *v, const float *L, const float *R, int frames, float bpm) {
    if (bpm < 20.f) bpm = 120.f;
    /* 1 列ぶんのサンプル数: 1 小節 (4 拍) を 128 列に割る */
    double col_len = 4.0 * 60.0 / (double)bpm * (double)v->sr / (double)VIEW_W;
    for (int n = 0; n < frames; n++) {
        float x = 0.5f * (L[n] + R[n]);
        v->ring[v->w] = x;
        v->w = (v->w + 1) & (VIEW_RING - 1);
        if (x < v->cur_min) v->cur_min = x;
        if (x > v->cur_max) v->cur_max = x;
        v->colmin[v->col_w] = v->cur_min;      /* 溜めている途中の列も右端に見せる */
        v->colmax[v->col_w] = v->cur_max;
        v->col_acc += 1.0;
        if (v->col_acc >= col_len) {
            v->col_acc -= col_len;
            v->col_w = (v->col_w + 1) % VIEW_W;
            v->cur_min = v->cur_max = x;       /* 次の列は今の値から始める (列の間で線が途切れないように) */
            v->colmin[v->col_w] = v->colmax[v->col_w] = x;
        }
    }
}

static int amp_y(float a) {
    int mid = (VIEW_H - 1) / 2;                /* 19 */
    int y = mid - (int)lrintf(a * (float)mid);
    return y < 0 ? 0 : (y > VIEW_H - 1 ? VIEW_H - 1 : y);
}

/* 基数 2 の FFT (その場)。n は 2 のべき */
static void fft(float *re, float *im, int n) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = -2.0 * M_PI / (double)len;
        float wr = (float)cos(ang), wi = (float)sin(ang);
        for (int i = 0; i < n; i += len) {
            float cr = 1.f, ci = 0.f;
            for (int k = 0; k < len / 2; k++) {
                float ur = re[i + k], ui = im[i + k];
                float xr = re[i + k + len / 2], xi = im[i + k + len / 2];
                float vr = xr * cr - xi * ci, vi = xr * ci + xi * cr;
                re[i + k] = ur + vr; im[i + k] = ui + vi;
                re[i + k + len / 2] = ur - vr; im[i + k + len / 2] = ui - vi;
                float nr = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = nr;
            }
        }
    }
}

static void spectrum_update(fxm_view_t *v, double now) {
    static float re[VIEW_FFT_N], im[VIEW_FFT_N];   /* 画面側の読み出しからしか呼ばれない */
    int start = (v->w - VIEW_FFT_N) & (VIEW_RING - 1);
    for (int i = 0; i < VIEW_FFT_N; i++) {
        float win = 0.5f - 0.5f * (float)cos(2.0 * M_PI * (double)i / (double)(VIEW_FFT_N - 1));   /* Hann */
        re[i] = v->ring[(start + i) & (VIEW_RING - 1)] * win;
        im[i] = 0.f;
    }
    fft(re, im, VIEW_FFT_N);
    /* 振幅 1.0 の正弦波 (0 dBFS) が 0dB になるように: Hann の利得 0.5 → 振幅 = |X| * 4 / N */
    const float scale = 4.f / (float)VIEW_FFT_N;
    const double df = (double)v->sr / (double)VIEW_FFT_N;
    const int nyq = VIEW_FFT_N / 2;
    double dt = v->spec_primed ? (now - v->last_t) / (double)v->sr : 0.0;
    if (dt < 0.0) dt = 0.0;
    if (dt > 1.0) dt = 1.0;
    v->last_t = now; v->spec_primed = 1;
    float fall = (float)(VIEW_FALL_PX_S * dt);
    for (int b = 0; b < VIEW_W; b++) {
        /* 20Hz〜20kHz を対数で等分 (1 本 = 約 1/13 オクターブ) */
        double f0 = 20.0 * pow(1000.0, (double)b / (double)VIEW_W);
        double f1 = 20.0 * pow(1000.0, (double)(b + 1) / (double)VIEW_W);
        int k0 = (int)ceil(f0 / df), k1 = (int)floor(f1 / df);
        float mag = 0.f;
        if (k1 >= k0) {                        /* 帯域の中にビンがある: その中の最大 */
            for (int k = k0; k <= k1 && k < nyq; k++) {
                float m2 = re[k] * re[k] + im[k] * im[k];
                if (m2 > mag) mag = m2;
            }
        } else {                               /* 帯域がビンより狭い (低域): 中心周波数の両隣のビンを補間 */
            double fc = sqrt(f0 * f1) / df;
            int k = (int)floor(fc); double fr = fc - (double)k;
            if (k < 1) { k = 1; fr = 0.0; }
            if (k >= nyq - 1) { k = nyq - 2; fr = 1.0; }
            float a = re[k] * re[k] + im[k] * im[k], c = re[k + 1] * re[k + 1] + im[k + 1] * im[k + 1];
            mag = (float)((1.0 - fr) * a + fr * c);
        }
        float amp = sqrtf(mag) * scale;
        float db = amp > 1e-9f ? 20.f * log10f(amp) : -200.f;
        float h = (db - VIEW_DB_MIN) / (0.f - VIEW_DB_MIN) * (float)VIEW_H;
        if (h < 0.f) h = 0.f;
        if (h > (float)VIEW_H) h = (float)VIEW_H;
        /* バー: 上がるときは即時、下がるときは一定の速さ */
        if (h >= v->bar[b]) v->bar[b] = h;
        else { v->bar[b] -= fall; if (v->bar[b] < h) v->bar[b] = h; }
        /* ピーク: 更新されたら 2 秒そのまま、その後バーまで落ちる */
        if (v->bar[b] >= v->peak[b]) { v->peak[b] = v->bar[b]; v->peak_t[b] = now; }
        else if ((now - v->peak_t[b]) / (double)v->sr > VIEW_PEAK_HOLD_S) {
            v->peak[b] -= fall;
            if (v->peak[b] < v->bar[b]) v->peak[b] = v->bar[b];
        }
    }
}

int view_format(fxm_view_t *v, int mode, double now, char *buf, int len) {
    int o = 0;
    if (len < 2) return 0;
    buf[0] = 0;
    if (mode == VIEW_WAVEFORM) {
        if (len < 2 + 2 * VIEW_W) return 0;
        buf[o++] = 'W';
        int cw = v->col_w;
        const float g = VIEW_GAIN;
        for (int i = 0; i < VIEW_W; i++) {                 /* 左 = 一番古い列、右端 = いま溜めている列 */
            int c = (cw + 1 + i) % VIEW_W;
            int top = amp_y(v->colmax[c] * g), bot = amp_y(v->colmin[c] * g);
            if (bot < top) bot = top;
            buf[o++] = (char)('0' + top);
            buf[o++] = (char)('0' + bot);
        }
    } else if (mode == VIEW_SCOPE) {
        if (len < 2 + VIEW_W) return 0;
        buf[o++] = 'O';
        /* 表示の頭を、立ち上がりのゼロクロスに合わせる (波形が左右に流れて見えないように)。
         * 探す範囲は表示区間の直前 2048 サンプル。見つからなければ一番新しい区間をそのまま出す */
        int w = v->w;
        int start = (w - VIEW_SCOPE_N) & (VIEW_RING - 1);
        for (int back = 0; back < VIEW_SCOPE_N; back++) {
            int i1 = (w - VIEW_SCOPE_N - back) & (VIEW_RING - 1);
            int i0 = (i1 - 1) & (VIEW_RING - 1);
            if (v->ring[i0] < 0.f && v->ring[i1] >= 0.f) { start = i1; break; }
        }
        int step = VIEW_SCOPE_N / VIEW_W;                  /* 16 サンプルごとに 1 点 */
        const float g = VIEW_GAIN;
        for (int i = 0; i < VIEW_W; i++)
            buf[o++] = (char)('0' + amp_y(v->ring[(start + i * step) & (VIEW_RING - 1)] * g));
    } else if (mode == VIEW_SPECTRUM) {
        if (len < 2 + 2 * VIEW_W) return 0;
        spectrum_update(v, now);
        buf[o++] = 'S';
        for (int i = 0; i < VIEW_W; i++) buf[o++] = (char)('0' + (int)lrintf(v->bar[i]));
        for (int i = 0; i < VIEW_W; i++) buf[o++] = (char)('0' + (int)lrintf(v->peak[i]));
    }
    buf[o] = 0;
    return o;
}
