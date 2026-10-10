/* subfx_midipc.c — Program Change (MIDI Tool)
 *
 * Bank Select (CC0 = MSB, CC32 = LSB) と Program Change を送る。
 * Trigger が Off → Send に切り替わった瞬間に 1 回送る。
 * 一度 Off へ戻して再び Send にすれば、また送る。
 *
 * Common: MIDI Ch / Bank No / Program No
 * Morph : Trigger (Off / Send) */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "subfx.h"

typedef struct {
    sfx_midi_send_fn send; void *send_ctx;
    float ch_n, bank_n, prog_n, trig_n;
    int   armed;               /* Trigger が Send 側にいるか (立ち上がり検出用) */
    int   gate, muted;
    float trigdly_n;
    int   sr;
    int   pend_at;             /* 送出をあと何サンプル遅らせるか (-1 = 無し) */
    int   seq_trig;            /* いまのゲートがシーケンスのトリガーか (v1.9.26)。0 なら遅らせない */
} pc_t;

static const sfx_param_desc_t P[] = {
    { "ch",   "MIDI Ch",    "", 1.f, 16.f,  0.f, 0, 0, 1 },
    { "bank", "Bank No",    "", 0.f, 127.f, 0.f, 0, 0, 1 },
    { "prog", "Pgm No",     "", 0.f, 127.f, 0.f, 0, 0, 1 },
    { "trig", "Trigger",    "", 0.f, 1.f,   0.f, 0 },
    /* Common: 送出を遅らせる量。表示どおり (v1.9.23 から内部オフセット 0。以前は +30ms) */
    { "trigdly", "Seq Trig Dly", "ms", 0.f, 1.f, 0.5f, 0, 0, 1 },
};
#define PC_TRIGDLY_BIAS_MS 0.f
static float pc_trigdly_shown_ms(float n) { return (sfx_clamp01(n) - 0.5f) * 200.f; }
static float pc_trigdly_ms(float n) { return pc_trigdly_shown_ms(n) + PC_TRIGDLY_BIAS_MS; }

static int pc_7bit(float n) { return (int)(sfx_clamp01(n) * 127.f + 0.5f); }
static int pc_ch(float n)   { return (int)(sfx_clamp01(n) * 15.999f); }

static void pc_send_raw(pc_t *p) {
    if (!p->gate || p->muted || !p->send) return;
    int ch = pc_ch(p->ch_n);
    int bank = pc_7bit(p->bank_n);
    p->send(p->send_ctx, (uint8_t)(0xB0 | ch), 0,  (uint8_t)0);          /* Bank MSB */
    p->send(p->send_ctx, (uint8_t)(0xB0 | ch), 32, (uint8_t)bank);       /* Bank LSB */
    p->send(p->send_ctx, (uint8_t)(0xC0 | ch), (uint8_t)pc_7bit(p->prog_n), 0);
}

/* Seq Trig Dly ぶん遅らせて送る */
static void pc_send_now(pc_t *p) {
    float ms = p->seq_trig ? pc_trigdly_ms(p->trigdly_n) : 0.f;   /* 手動は遅らせない (v1.9.26) */
    if (ms <= 0.f) pc_send_raw(p);
    else p->pend_at = (int)(ms * 0.001f * p->sr);
}

static void *pc_create(int sr) {
    pc_t *p = (pc_t *)calloc(1, sizeof(pc_t));
    if (!p) return 0;
    p->sr = sr; p->pend_at = -1;
    p->trigdly_n = P[4].def_norm;
    p->ch_n = P[0].def_norm; p->bank_n = P[1].def_norm; p->prog_n = P[2].def_norm; p->trig_n = P[3].def_norm;
    return p;
}
static void pc_destroy(void *s) { free(s); }
static void pc_reset(void *s) { (void)s; }
static void pc_set_midi_out(void *s, sfx_midi_send_fn fn, void *ctx) { pc_t *p = (pc_t *)s; p->send = fn; p->send_ctx = ctx; }
static void pc_set_mute(void *s, int muted) { ((pc_t *)s)->muted = muted; }
static void pc_set_seq_trig(void *s, int from_seq) { ((pc_t *)s)->seq_trig = from_seq ? 1 : 0; }
static void pc_set_gate(void *s, int on) {
    pc_t *p = (pc_t *)s;
    int was = p->gate;
    p->gate = on ? 1 : 0;
    /* Trigger が Send のまま有効になった → その瞬間に送る */
    if (on && !was && p->armed) pc_send_now(p);
}
static void pc_set_param(void *s, int i, float n) {
    pc_t *p = (pc_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: p->ch_n = n; break;
        case 1: p->bank_n = n; break;
        case 2: p->prog_n = n; break;
        case 4: p->trigdly_n = n; break;
        case 3: {
            int send = n >= 0.5f;
            if (send && !p->armed) pc_send_now(p);    /* Off → Send の立ち上がりで送る */
            p->armed = send;
            p->trig_n = n;
            break;
        }
        default: break;
    }
}
static void pc_process(void *s, float *L, float *R, int frames) {
    pc_t *p = (pc_t *)s; (void)L; (void)R;
    if (p->pend_at >= 0) {
        p->pend_at -= frames;
        if (p->pend_at < 0) { p->pend_at = -1; pc_send_raw(p); }
    }
}
static void pc_format(void *s, int idx, float n, char *buf, int len) {
    (void)s;
    switch (idx) {
        case 0: snprintf(buf, (size_t)len, "%d", pc_ch(n) + 1); break;
        case 1: case 2: snprintf(buf, (size_t)len, "%d", pc_7bit(n)); break;
        case 3: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "Send" : "Off"); break;
        case 4: snprintf(buf, (size_t)len, "%+.0fms", (double)pc_trigdly_shown_ms(n)); break;
        default: snprintf(buf, (size_t)len, "%.2f", n); break;
    }
}

const subfx_class_t subfx_midipc = {
    .id = "midipc", .name = "Program Change",
    .n_params = 5, .params = P,
    .category = SFX_CAT_MIDI,
    .create = pc_create, .destroy = pc_destroy,
    .set_param = pc_set_param,
    .process = pc_process, .reset = pc_reset,
    .format_value = pc_format,
    .set_gate = pc_set_gate,
    .set_midi_out = pc_set_midi_out,
    .set_mute = pc_set_mute,
    .set_seq_trig = pc_set_seq_trig,
};
