#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "tstretch.h"

int ts_init(tstretch_t *t, int sr) {
    memset(t, 0, sizeof(*t));
    t->sr = sr;
    t->seq = (int)(TS_SEQ_MS * 0.001f * sr);
    t->overlap = (int)(TS_OVERLAP_MS * 0.001f * sr);
    if (t->overlap > t->seq / 2) t->overlap = t->seq / 2;
    t->seek = (int)(TS_SEEK_MS * 0.001f * sr);
    t->outlen = t->seq * 4;
    t->outbuf  = (float *)calloc((size_t)t->outlen, sizeof(float));
    t->outbufR = (float *)calloc((size_t)t->outlen, sizeof(float));
    return (t->outbuf && t->outbufR) ? 0 : -1;
}
void ts_free(tstretch_t *t) { free(t->outbuf); free(t->outbufR); t->outbuf = t->outbufR = 0; }

void ts_reset(tstretch_t *t, double read_pos) {
    if (t->outbuf)  memset(t->outbuf,  0, (size_t)t->outlen * sizeof(float));
    if (t->outbufR) memset(t->outbufR, 0, (size_t)t->outlen * sizeof(float));
    t->outw = 0; t->outr = 0;
    t->read_pos = read_pos;
    t->prev_tail = read_pos;
    t->prime = 0;
}

static inline float ts_tap(const float *buf, int len, double pos) {
    while (pos < 0) pos += len;
    while (pos >= len) pos -= len;
    int i0 = (int)pos, i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = (float)(pos - i0);
    return buf[i0] + (buf[i1] - buf[i0]) * fr;
}

/* 1 シーケンスぶんを出力リングへ書く。
 * 先頭 overlap は「前のシーケンスの続き」と混ぜて繋ぐ。 */
static void ts_emit(tstretch_t *t, const float *loopL, const float *loopR,
                    int loop_len, double ratio) {
    int seq = t->seq, ov = t->overlap;
    /* 重ねる相手は「前のシーケンスの続き」。 */
    double prev = t->prev_tail;

    /* 【継ぎ目探し】そのまま繋ぐと波形の位相が合わず、純音でも濁る。
     * seek の範囲で相関が最大になる位置を探し、そこから切り出す。 */
    if (t->prime && t->seek > 0) {
        double best_off = 0; double best = -1e30;
        for (int off = 0; off < t->seek; off += 4) {
            double acc = 0;
            /* L と R の相関を足して評価する。片方だけで決めると、
             * 左右が別々の継ぎ目を選んで位相がずれる。 */
            for (int i = 0; i < ov; i += 4) {
                acc += (double)ts_tap(loopL, loop_len, t->read_pos + off + i)
                     * (double)ts_tap(loopL, loop_len, prev + i);
                acc += (double)ts_tap(loopR, loop_len, t->read_pos + off + i)
                     * (double)ts_tap(loopR, loop_len, prev + i);
            }
            if (acc > best) { best = acc; best_off = off; }
        }
        t->read_pos += best_off;
        while (t->read_pos >= loop_len) t->read_pos -= loop_len;
    }
    for (int i = 0; i < seq; i++) {
        float vl, vr;
        if (i < ov && t->prime) {
            float fin = (float)i / (float)ov;
            vl = ts_tap(loopL, loop_len, t->read_pos + i) * fin
               + ts_tap(loopL, loop_len, prev + i) * (1.f - fin);
            vr = ts_tap(loopR, loop_len, t->read_pos + i) * fin
               + ts_tap(loopR, loop_len, prev + i) * (1.f - fin);
        } else {
            vl = ts_tap(loopL, loop_len, t->read_pos + i);
            vr = ts_tap(loopR, loop_len, t->read_pos + i);
        }
        t->outbuf[t->outw]  = vl;
        t->outbufR[t->outw] = vr;
        if (++t->outw >= t->outlen) t->outw = 0;
    }
    t->prime = 1;
    /* 次に重ねる相手は、今書いたシーケンスの末尾の続き */
    t->prev_tail = t->read_pos + seq;
    while (t->prev_tail >= loop_len) t->prev_tail -= loop_len;
    /* 次に切り出す位置。ratio が大きいほど先へ飛ぶ = 出力が詰まる */
    t->read_pos += (double)seq * ratio;
    while (t->read_pos >= loop_len) t->read_pos -= loop_len;
    while (t->read_pos < 0) t->read_pos += loop_len;
}

static inline int ts_avail(const tstretch_t *t) {
    int a = t->outw - t->outr;
    if (a < 0) a += t->outlen;
    return a;
}

void ts_process(tstretch_t *t, const float *loopL, const float *loopR, int loop_len,
                double ratio, float *outL, float *outR, int frames) {
    if (!t->outbuf || loop_len < 8) {
        memset(outL, 0, (size_t)frames * sizeof(float));
        memset(outR, 0, (size_t)frames * sizeof(float));
        return;
    }
    /* 足りなければシーケンスを足す */
    while (ts_avail(t) < frames + t->overlap) ts_emit(t, loopL, loopR, loop_len, ratio);
    for (int n = 0; n < frames; n++) {
        outL[n] = t->outbuf[t->outr];
        outR[n] = t->outbufR[t->outr];
        if (++t->outr >= t->outlen) t->outr = 0;
    }
}
