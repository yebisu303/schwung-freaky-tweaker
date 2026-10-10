#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "looper.h"

int looper_bars(float n) {
    if (n < 0.f) n = 0.f;
    if (n > 1.f) n = 1.f;
    int i = (int)(n * 4.f);
    if (i > 3) i = 3;
    return 1 << i;                 /* 1 / 2 / 4 / 8 */
}
int looper_mode_of(float n) { return n < 0.5f ? LOOPER_MODE_REPITCH : LOOPER_MODE_STRETCH; }

int looper_init(looper_t *l, int sr) {
    memset(l, 0, sizeof(*l));
    l->sr = sr;
    l->buflen = (int)(LOOPER_MAX_SEC * sr) + 8;
    l->bufL = (float *)calloc((size_t)l->buflen, sizeof(float));
    l->bufR = (float *)calloc((size_t)l->buflen, sizeof(float));
    l->stL = (float *)calloc(1024, sizeof(float));
    l->stR = (float *)calloc(1024, sizeof(float));
    if (!l->bufL || !l->bufR || !l->stL || !l->stR) { looper_free(l); return -1; }
    if (ts_init(&l->ts, sr)) { looper_free(l); return -1; }
    l->bpm = 120.f; l->rec_bpm = 120.f;
    l->len_n = 0.5f;     /* 4 bar (既定) */
    l->mode_n = 0.f;     /* Repitch (既定) */
    l->mode_pending = 0.f; l->mode_dirty = 0;
    l->fade_n = 0.f;     /* 継ぎ目のフェード無し (既定) */
    l->mix = 0.f;        /* 原音のみ */
    return 0;
}
void looper_free(looper_t *l) {
    ts_free(&l->ts);
    free(l->bufL); free(l->bufR); free(l->stL); free(l->stR);
    l->bufL = l->bufR = l->stL = l->stR = 0;
}
void looper_set_tempo(looper_t *l, float bpm) { l->bpm = bpm; }

int looper_state(const looper_t *l) {
    if (l->recording) return 1;
    if (l->have_loop) return 2;
    return 0;
}

/* 録音を始める (バッファ長を今の BPM から決める) */
static void looper_start_rec(looper_t *l) {
    float bpm = l->bpm > 0.f ? l->bpm : 120.f;
    int len = (int)((double)looper_bars(l->len_n) * 4.0 * (60.0 / bpm) * l->sr);
    if (len > l->buflen - 8) len = l->buflen - 8;
    if (len < 64) len = 64;
    l->loop_len = len;
    l->rec_pos = 0;
    l->recording = 1;
    l->have_loop = 0;
    l->armed = 0;
    l->rec_bpm = bpm;
    l->rec_bars = looper_bars(l->len_n);   /* 録音時の長さを覚える */
    l->play_pos = 0.0;
}

void looper_trigger(looper_t *l, int seq_running) {
    if (l->recording || l->have_loop) return;   /* 録音済みなら何もしない */
    if (seq_running) l->armed = 1;              /* 頭に戻ったら始める */
    else looper_start_rec(l);                   /* 停止中は即座に */
}

void looper_on_seq_start(looper_t *l) {
    if (l->armed) looper_start_rec(l);
}

void looper_clear(looper_t *l) {
    l->recording = 0; l->have_loop = 0; l->armed = 0;
    l->rec_pos = 0; l->play_pos = 0.0;
    l->mix = 0.f;
    ts_reset(&l->ts, 0.0);
}

static inline float looper_tap(const float *buf, int len, double pos) {
    while (pos < 0) pos += len;
    while (pos >= len) pos -= len;
    int i0 = (int)pos, i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = (float)(pos - i0);
    return buf[i0] + (buf[i1] - buf[i0]) * fr;
}

/* 継ぎ目のクロスフェード。Fade 0% で無し、100% でループ長と同じ
 * (ただし前半と後半が重なりすぎないよう上限はループ長の半分)。 */
static inline float looper_read(const looper_t *l, const float *buf, double pos, int xf) {
    float v = looper_tap(buf, l->loop_len, pos);
    if (xf <= 0) return v;
    double tail = (double)l->loop_len - pos;
    if (tail >= xf) return v;
    float x = (float)(tail / xf);
    float head = looper_tap(buf, l->loop_len, (double)xf - tail);
    return v * x + head * (1.f - x);
}

void looper_process(looper_t *l, float *L, float *R, int frames) {
    if (!l->bufL) return;

    if (l->recording) {
        /* 録音中は原音を素通し。溜まったらループ再生へ */
        for (int n = 0; n < frames; n++) {
            l->bufL[l->rec_pos] = L[n];
            l->bufR[l->rec_pos] = R[n];
            if (++l->rec_pos >= l->loop_len) {
                l->recording = 0;
                l->have_loop = 1;
                l->play_pos = 0.0;
                ts_reset(&l->ts, 0.0);
                break;
            }
        }
        return;
    }

    if (!l->have_loop) return;

    float mix = l->mix < 0.f ? 0.f : (l->mix > 1.f ? 1.f : l->mix);
    int mode = looper_mode_of(l->mode_n);

    float bpm = l->bpm > 0.f ? l->bpm : 120.f;
    float rec = l->rec_bpm > 0.f ? l->rec_bpm : 120.f;
    double ratio = (double)bpm / rec;
    if (ratio < 0.05) ratio = 0.05;
    if (ratio > 20.0) ratio = 20.0;

    int xf = (int)(l->fade_n * (float)l->loop_len);
    if (xf > l->loop_len / 2) xf = l->loop_len / 2;
    if (xf < 0) xf = 0;

    if (mode == LOOPER_MODE_STRETCH) {
        ts_process(&l->ts, l->bufL, l->bufR, l->loop_len, ratio, l->stL, l->stR, frames);
        /* Stretch 側は SOLA が自前で位置を進めるので、
         * ループの頭に戻る瞬間を read_pos から拾う */
        if (l->mode_dirty && l->ts.read_pos < (double)frames * ratio) {
            l->mode_n = l->mode_pending; l->mode_dirty = 0;
            l->play_pos = l->ts.read_pos;
        }
    } else {
        for (int n = 0; n < frames; n++) {
            l->stL[n] = looper_read(l, l->bufL, l->play_pos, xf);
            l->stR[n] = looper_read(l, l->bufR, l->play_pos, xf);
            l->play_pos += ratio;
            if (l->play_pos >= l->loop_len) {
                l->play_pos -= l->loop_len;
                /* 【重要】Mode の切り替えは 1 周の区切りで行う。
                 * 途中で切り替えると再生位置の進み方が変わって拍がずれる。 */
                if (l->mode_dirty) {
                    l->mode_n = l->mode_pending; l->mode_dirty = 0;
                    ts_reset(&l->ts, l->play_pos);
                }
            }
        }
    }

    /* 等パワーで混ぜる。原音とループは無相関なので、線形だと中間で約 3dB 凹む。
     * cos/sin なら二乗和が 1 に保たれ、50% でも音量が落ちない。 */
    float gd = cosf(mix * 1.5707963f);   /* 原音 */
    float gw = sinf(mix * 1.5707963f);   /* ループ */
    for (int n = 0; n < frames; n++) {
        L[n] = L[n] * gd + l->stL[n] * gw;
        R[n] = R[n] * gd + l->stR[n] * gw;
    }
}
