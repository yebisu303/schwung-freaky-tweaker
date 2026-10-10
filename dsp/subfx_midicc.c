/* subfx_midicc.c — Control Change (MIDI Tool)
 *
 * 4 系統の CC を送る。Common で CC 番号を、Morph で値を決める。
 * (5 系統だと Common 画面が 7 行になり、最後の行が画面外に出るため 4 にした。v1.7.3)
 * 値が変わったときだけ送る (同じ値を毎ブロック送り続けない)。
 * パッチが有効になった瞬間にも現在値を 1 度送る (受け側を同期させる)。
 *
 * Common: MIDI Ch / CC1 No .. CC4 No
 * Morph : CC1 Value .. CC4 Value
 *
 * v1.9.9: Seq Trig Dly を外した (MIDI Note / Program Change と違い、CC を送るタイミングを
 * ずらす意義が無いため)。有効化時の一括送出の遅れは、それまでの既定 (表示 0ms = 内部 +30ms) に固定。
 * 既存パッチに残っている `c trigdly ...` は、知らない key として読み飛ばされる。 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "subfx.h"

#define CC_N 4

typedef struct {
    sfx_midi_send_fn send; void *send_ctx;
    float ch_n;
    float no_n[CC_N], val_n[CC_N];
    int   last_sent[CC_N];     /* 最後に送った値 (-1 = まだ) */
    int   gate, muted;
    int   sr;
    int   pend_at;             /* 有効化時の一括送出をあと何サンプル遅らせるか (-1 = 無し) */
} cc_t;

static const sfx_param_desc_t P[] = {
    { "ch",   "MIDI Ch",   "", 1.f, 16.f,  0.f,   0, 0, 1 },
    { "no1",  "CC1 No",    "", 0.f, 127.f, 1.f/127.f,  0, 0, 1 },
    { "no2",  "CC2 No",    "", 0.f, 127.f, 2.f/127.f,  0, 0, 1 },
    { "no3",  "CC3 No",    "", 0.f, 127.f, 3.f/127.f,  0, 0, 1 },
    { "no4",  "CC4 No",    "", 0.f, 127.f, 4.f/127.f,  0, 0, 1 },
    { "val1", "CC1 Value", "", 0.f, 127.f, 0.f, 0 },
    { "val2", "CC2 Value", "", 0.f, 127.f, 0.f, 0 },
    { "val3", "CC3 Value", "", 0.f, 127.f, 0.f, 0 },
    { "val4", "CC4 Value", "", 0.f, 127.f, 0.f, 0 },
};
/* 有効化時の一括送出の遅れ。v1.9.22 までは 30ms (旧 Seq Trig Dly の既定と同じ)。v1.9.23 で 0 = 即時 */
#define CC_TRIGDLY_MS 0.f

static int cc_7bit(float n) { return (int)(sfx_clamp01(n) * 127.f + 0.5f); }
static int cc_ch(float n)   { return (int)(sfx_clamp01(n) * 15.999f); }

static void cc_flush(cc_t *c, int force) {
    if (!c->gate || c->muted || !c->send) return;
    int ch = cc_ch(c->ch_n);
    for (int i = 0; i < CC_N; i++) {
        int v = cc_7bit(c->val_n[i]);
        if (force || v != c->last_sent[i]) {
            c->send(c->send_ctx, (uint8_t)(0xB0 | ch), (uint8_t)cc_7bit(c->no_n[i]), (uint8_t)v);
            c->last_sent[i] = v;
        }
    }
}

static void *cc_create(int sr) {
    cc_t *c = (cc_t *)calloc(1, sizeof(cc_t));
    if (!c) return 0;
    c->sr = sr; c->pend_at = -1;
    c->ch_n = P[0].def_norm;
    for (int i = 0; i < CC_N; i++) { c->no_n[i] = P[1 + i].def_norm; c->val_n[i] = P[5 + i].def_norm; c->last_sent[i] = -1; }
    return c;
}
static void cc_destroy(void *s) { free(s); }
static void cc_reset(void *s) { cc_t *c = (cc_t *)s; for (int i = 0; i < CC_N; i++) c->last_sent[i] = -1; }
static void cc_set_midi_out(void *s, sfx_midi_send_fn fn, void *ctx) { cc_t *c = (cc_t *)s; c->send = fn; c->send_ctx = ctx; }
static void cc_set_mute(void *s, int muted) { ((cc_t *)s)->muted = muted; }
static void cc_set_gate(void *s, int on) {
    cc_t *c = (cc_t *)s;
    int was = c->gate;
    c->gate = on ? 1 : 0;
    if (on && !was) {
        /* 有効になった瞬間に現在値を全部送る。CC_TRIGDLY_MS ぶん遅らせる */
        float ms = CC_TRIGDLY_MS;
        if (ms <= 0.f) cc_flush(c, 1);
        else c->pend_at = (int)(ms * 0.001f * c->sr);
    }
    if (!on) c->pend_at = -1;
}
static void cc_set_param(void *s, int i, float n) {
    cc_t *c = (cc_t *)s; n = sfx_clamp01(n);
    if (i == 0) c->ch_n = n;
    else if (i >= 1 && i <= 4) c->no_n[i - 1] = n;
    else if (i >= 5 && i <= 8) { c->val_n[i - 5] = n; cc_flush(c, 0); }
}
static void cc_process(void *s, float *L, float *R, int frames) {
    cc_t *c = (cc_t *)s; (void)L; (void)R;
    if (c->pend_at >= 0) {
        c->pend_at -= frames;
        if (c->pend_at < 0) { c->pend_at = -1; cc_flush(c, 1); }
    }
}
static void cc_format(void *s, int idx, float n, char *buf, int len) {
    (void)s;
    if (idx == 0) snprintf(buf, (size_t)len, "%d", cc_ch(n) + 1);
    else snprintf(buf, (size_t)len, "%d", cc_7bit(n));
}

const subfx_class_t subfx_midicc = {
    .id = "midicc", .name = "Control Change",
    .n_params = 9, .params = P,
    .category = SFX_CAT_MIDI,
    .create = cc_create, .destroy = cc_destroy,
    .set_param = cc_set_param,
    .process = cc_process, .reset = cc_reset,
    .format_value = cc_format,
    .set_gate = cc_set_gate,
    .set_midi_out = cc_set_midi_out,
    .set_mute = cc_set_mute,
};
