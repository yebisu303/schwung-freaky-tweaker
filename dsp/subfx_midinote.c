/* subfx_midinote.c — MIDI Note (MIDI Tool)
 *
 * 外部へ MIDI ノートを送る。音は出さず、行の音声は素通し。
 * リズムの刻み方 (1Shot / Roll / Euclid) は Sampler と同じ。
 * 走行中はシーケンサの位相 (set_phase) に従う。
 *
 * Common: MIDI Ch / Key / Scale / Mode
 * Morph : Note Number / Velocity / Gate Time / Rate / Steps / Events / Rotate
 *
 * Note Number は Key と Scale に応じて「スケール上の音だけ」を順に辿る。
 * ノブを回すと C→D→E→G→A… のように、スケール外の音を飛ばして進む。 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "subfx.h"

#define MN_MODE_ONESHOT 0
#define MN_MODE_ROLL    1
#define MN_MODE_EUCLID  2

/* --- スケール (半音のマスク。bit0 = ルート) --- */
typedef struct { const char *name; uint16_t mask; } mn_scale_t;
static const mn_scale_t MN_SCALES[] = {
    { "Chromatic",   0x0FFF },
    { "Major",       0x0AB5 },  /* 1 0 1 0 1 1 0 1 0 1 0 1 */
    { "Minor",       0x05AD },  /* natural minor */
    { "Harm Minor",  0x09AD },
    { "Mel Minor",   0x0AAD },
    { "Dorian",      0x06AD },
    { "Phrygian",    0x05AB },
    { "Lydian",      0x0AD5 },
    { "Mixolydian",  0x06B5 },
    { "Locrian",     0x056B },
    { "Maj Penta",   0x0295 },  /* 1 0 1 0 1 0 0 1 0 1 0 0 */
    { "Min Penta",   0x04A9 },  /* 1 0 0 1 0 1 0 1 0 0 1 0 */
    { "Blues",       0x04E9 },
    { "Whole Tone",  0x0555 },
    { "Dim",         0x0DB6 },  /* whole-half */
};
#define MN_N_SCALES ((int)(sizeof(MN_SCALES) / sizeof(MN_SCALES[0])))
static const char *MN_KEYS[12] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };

/* Rate (Sampler と同じ) */
/* Rate / Gate Time: v1.9.20 から共通の一覧 (subfx.h の sfx_div_*)。Common の Triplet で通常 / 三連符を切り替える。
 * 以前の Rate は「2 の倍数系 6 段 + トリプレット系 6 段」を 1 つのノブに並べていた */
static const int MN_STEPS[4] = { 4, 8, 12, 16 };

typedef struct {
    int sr;
    float bpm, swing;
    double host_pos16; int host_running;
    sfx_midi_send_fn send; void *send_ctx;

    /* Common */
    float ch_n, key_n, scale_n, mode_n;
    /* Morph */
    float note_n, vel_n, gate_n, rate_n, steps_n, events_n, rotate_n;
    float triplet_n;          /* Common Triplet (v1.9.20)。Rate と Gate Time の一覧を三連符に */
    float trigdly_n;
    /* 発音の予約 (遅らせる場合)。あと何サンプルで鳴らすか */
    int   pend_n; int pend_at[8];

    int gate;                 /* パッチが有効か */
    int muted;                /* Mute 中は送らない */
    /* 鳴っているノート (Note Off を送るため) */
    int cur_note, cur_ch;
    double note_off_at;       /* 残りサンプル数 (負 = 鳴っていない) */
    /* リズム */
    double roll_pos; int roll_half;
    double seq_pos;  int last_step;
    double last_unit;
    int    prefired;          /* 先読みでゲートの頭の 1 発を送り済み (v1.9.25) */
    int    seq_trig;          /* いまのゲートがシーケンスのトリガーか (v1.9.26) */
    double pf_age;
    sfx_rhy_t rhy;            /* Roll / Euclid の時計 (v1.9.47: ゲートの頭から数える。Sampler と共通) */
} mn_t;

static const sfx_param_desc_t P[] = {
    { "ch",     "MIDI Ch",    "",  1.f, 16.f, 0.f,   0, 0, 1 },
    { "key",    "Key",        "",  0.f, 11.f, 0.f,   0, 0, 1 },
    { "scale",  "Scale",      "",  0.f, 1.f,  0.f,   0, 0, 1 },
    { "mode",   "Mode",       "",  0.f, 2.f,  0.f,   0, 0, 1 },
    { "note",   "Note No",    "",  0.f, 127.f, 60.f/127.f, 0 },
    { "vel",    "Velocity",   "",  0.f, 127.f, 100.f/127.f, 0 },
    { "gate",   "Gate Time",  "",  0.f, 1.f,  0.2727f, 0 },   /* 1/16 (Triplet Off の一覧で 3/11) */
    { "rate",   "Rate",       "",  0.f, 1.f,  0.2727f, 0 },   /* 1/16 */
    { "steps",  "Steps",      "",  0.f, 3.f,  1.f,   0 },
    { "events", "Events",     "",  0.f, 1.f,  0.25f, 0 },
    { "rotate", "Rotate",     "",  0.f, 1.f,  0.f,   0 },
    /* Common: シーケンスの Trigger に対する発音タイミングのずらし量。
     * Sampler と同じ。表示どおり (v1.9.23 から内部オフセット 0)。末尾に足して既存の番号を保つ。 */
    { "trigdly","Seq Trig Dly","ms",0.f, 1.f,  0.5f,  0, 0, 1 },
    /* Triplet (v1.9.20): Roll の Rate と、全モードの Gate Time の一覧を三連符にする。
     * Gate Time が全モードで効くので常に表示する */
    { "triplet","Triplet",    "",  0.f, 1.f,  0.f,   0, 0, 1 },
};
/* 内部オフセット。v1.9.22 までは +30ms (表示 0ms = 内部 +30ms)。送出クロックが 1 tick 遅れて始まっていたのに
 * 合わせたもので、v1.9.21 でクロックを直したので v1.9.23 で 0 に (Sampler は v1.9.22 で先に 0 にした) */
#define MN_TRIGDLY_BIAS_MS 0.f
static float mn_trigdly_shown_ms(float n) { return (sfx_clamp01(n) - 0.5f) * 200.f; }
static float mn_trigdly_ms(float n) { return mn_trigdly_shown_ms(n) + MN_TRIGDLY_BIAS_MS; }

static int mn_ch(float n)    { int c = (int)(sfx_clamp01(n) * 15.999f); return c; }             /* 0..15 */
static int mn_key(float n)   { int k = (int)(sfx_clamp01(n) * 11.999f); return k; }             /* 0..11 */
static int mn_scale(float n) { int i = (int)(sfx_clamp01(n) * (MN_N_SCALES - 0.001f)); if (i >= MN_N_SCALES) i = MN_N_SCALES - 1; return i; }
static int mn_mode(float n)  { int i = (int)(sfx_clamp01(n) * 2.999f); return i; }
static int mn_steps(float n) { int i = (int)(sfx_clamp01(n) * 3.f + 0.5f); if (i > 3) i = 3; return MN_STEPS[i]; }

/* Key/Scale で許されるノートか */
static int mn_in_scale(const mn_t *m, int note) {
    int key = mn_key(m->key_n);
    uint16_t mask = MN_SCALES[mn_scale(m->scale_n)].mask;
    int deg = ((note - key) % 12 + 12) % 12;
    return (mask >> deg) & 1;
}
/* Note Number: 0..1 を「スケール上の音の列」に写す。
 * スケール上の音を 0..127 の範囲で数え上げ、その何番目かで決める。 */
static int mn_note(const mn_t *m) {
    int count = 0;
    for (int n = 0; n < 128; n++) if (mn_in_scale(m, n)) count++;
    if (count == 0) return 60;
    int want = (int)(sfx_clamp01(m->note_n) * (count - 0.001f));
    int k = 0;
    for (int n = 0; n < 128; n++) {
        if (!mn_in_scale(m, n)) continue;
        if (k == want) return n;
        k++;
    }
    return 60;
}
static void mn_note_name(int note, char *buf, int len) {
    /* C3 = 60 (Ableton 流) */
    snprintf(buf, (size_t)len, "%d:%s%d", note, MN_KEYS[note % 12], note / 12 - 2);
}
/* Gate Time: Delay の Time と同じ一覧 (Triplet に従う) */
static double mn_gate_samples(const mn_t *m) {
    float bpm = m->bpm > 20.f ? m->bpm : 120.f;
    double beats = (double)sfx_div_q(m->gate_n, sfx_triplet_on(m->triplet_n), 0);
    return beats * (60.0 / bpm) * m->sr;
}
static double mn_rate_beats(const mn_t *m) { return (double)sfx_div_q(m->rate_n, sfx_triplet_on(m->triplet_n), 0); }

static void mn_note_off(mn_t *m) {
    if (m->cur_note < 0) return;
    if (m->send && !m->muted) m->send(m->send_ctx, (uint8_t)(0x80 | m->cur_ch), (uint8_t)m->cur_note, 0);
    m->cur_note = -1;
    m->note_off_at = -1.0;
}
static void mn_fire_now(mn_t *m) {
    if (m->muted) return;
    mn_note_off(m);                          /* 前のノートが残っていれば止める */
    int note = mn_note(m);
    int vel = (int)(sfx_clamp01(m->vel_n) * 127.f + 0.5f); if (vel < 1) vel = 1;
    m->cur_ch = mn_ch(m->ch_n);
    m->cur_note = note;
    if (m->send) m->send(m->send_ctx, (uint8_t)(0x90 | m->cur_ch), (uint8_t)note, (uint8_t)vel);
    m->note_off_at = mn_gate_samples(m);
}
/* Seq Trig Dly ぶん遅らせて鳴らす。マイナスは先取りできないので即時。 */
static void mn_fire(mn_t *m) {
    float ms = m->seq_trig ? mn_trigdly_ms(m->trigdly_n) : 0.f;    /* 手動は遅らせない (v1.9.26) */
    if (ms <= 0.f) { mn_fire_now(m); return; }
    int at = (int)(ms * 0.001f * m->sr);
    if (m->pend_n < 8) m->pend_at[m->pend_n++] = at;
}
static void mn_tick_pending(mn_t *m) {
    int w = 0;
    for (int i = 0; i < m->pend_n; i++) {
        int at = m->pend_at[i] - 1;
        if (at <= 0) mn_fire_now(m);
        else m->pend_at[w++] = at;
    }
    m->pend_n = w;
}

static void *mn_create(int sr) {
    mn_t *m = (mn_t *)calloc(1, sizeof(mn_t));
    if (!m) return 0;
    m->sr = sr; m->bpm = 120.f; m->swing = 0.5f;
    m->cur_note = -1; m->note_off_at = -1.0; m->last_unit = -1.0; m->last_step = -1;
    m->trigdly_n = P[11].def_norm; m->triplet_n = P[12].def_norm;
    for (int i = 0; i < 11; i++) {
        float d = P[i].def_norm;
        switch (i) { case 0: m->ch_n = d; break; case 1: m->key_n = d; break; case 2: m->scale_n = d; break;
                     case 3: m->mode_n = d; break; case 4: m->note_n = d; break; case 5: m->vel_n = d; break;
                     case 6: m->gate_n = d; break; case 7: m->rate_n = d; break; case 8: m->steps_n = d; break;
                     case 9: m->events_n = d; break; case 10: m->rotate_n = d; break; }
    }
    return m;
}
static void mn_destroy(void *s) { mn_t *m = (mn_t *)s; if (m) { mn_note_off(m); free(m); } }
static void mn_reset(void *s) { mn_t *m = (mn_t *)s; mn_note_off(m); m->roll_pos = 0; m->seq_pos = 0; m->last_step = -1; m->last_unit = -1.0; }
static void mn_set_tempo(void *s, float bpm) { ((mn_t *)s)->bpm = bpm; }
static void mn_set_swing(void *s, float sw) { ((mn_t *)s)->swing = sw; }
static void mn_set_phase(void *s, double pos16, int running) { mn_t *m = (mn_t *)s; m->host_pos16 = pos16; m->host_running = running; }
static void mn_set_midi_out(void *s, sfx_midi_send_fn fn, void *ctx) { mn_t *m = (mn_t *)s; m->send = fn; m->send_ctx = ctx; }
static void mn_set_mute(void *s, int muted) {
    mn_t *m = (mn_t *)s;
    if (muted && !m->muted) mn_note_off(m);   /* Mute した瞬間に鳴っているノートを止める */
    m->muted = muted;
}

static int euclid_hit(int k, int n, int rot, int step);

static void mn_set_seq_trig(void *s, int from_seq) { ((mn_t *)s)->seq_trig = from_seq ? 1 : 0; }

static int mn_euclid_k_hit(const mn_t *m, long k) {
    int steps = mn_steps(m->steps_n);
    int events = (int)(sfx_clamp01(m->events_n) * steps + 0.5f);
    int rot = (int)(sfx_clamp01(m->rotate_n) * 16.f + 0.5f);
    return euclid_hit(events, steps, rot, (int)(k % steps));
}

/* 先読み発音 (v1.9.25)。Sampler の dsm_prefire と同じ (v1.9.47: リズムの頭は次のステップの境目 = ゲートの頭) */
static void mn_prefire(void *s) {
    mn_t *m = (mn_t *)s;
    int mode = mn_mode(m->mode_n);
    int fire = 1;
    if (mode != MN_MODE_ONESHOT) {
        sfx_rhy_start(&m->rhy, m->host_pos16, m->host_running, m->host_running);
        if (mode == MN_MODE_EUCLID) fire = mn_euclid_k_hit(m, 0);
    }
    m->pend_n = 0;
    if (fire) mn_fire_now(m);
    m->prefired = 1;
    m->pf_age = 0.0;
}

/* ゲートの頭 (同じパッチが続けて並んでいるとき) で、ホストが release → set_gate(1) と送る。
 * v1.9.24 までは release が無く、続けて並べた同じパッチの 2 つ目以降のゲートで鳴り直さなかった (Sampler は鳴り直す)。
 * ここでは Note Off と予約の破棄だけ行い、先読みで送ったノートは止めない */
static void mn_release(void *s) {
    mn_t *m = (mn_t *)s;
    if (!m->prefired) { mn_note_off(m); m->pend_n = 0; }
    m->gate = 0;
}

static void mn_set_gate(void *s, int on) {
    mn_t *m = (mn_t *)s;
    if (on && !m->gate && m->prefired) {
        /* 先読みで頭の 1 発は送り済み。リズムの時計もそこで始めている */
        m->prefired = 0;
    } else if (on && !m->gate) {
        /* v1.9.47: この瞬間を頭 (k = 0) として数える (走行中も)。Euclid は頭のステップが当たりなら送る */
        sfx_rhy_start(&m->rhy, m->host_pos16, m->host_running, 0);
        int mode = mn_mode(m->mode_n);
        if (mode != MN_MODE_EUCLID || mn_euclid_k_hit(m, 0)) mn_fire(m);
    }
    if (!on && m->gate) { mn_note_off(m); m->pend_n = 0; }   /* OFF で即 Note Off、予約も捨てる */
    m->gate = on ? 1 : 0;
}

static void mn_set_param(void *s, int i, float n) {
    mn_t *m = (mn_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: m->ch_n = n; break;      case 1: m->key_n = n; break;
        case 2: m->scale_n = n; break;   case 3: m->mode_n = n; break;
        case 4: m->note_n = n; break;    case 5: m->vel_n = n; break;
        case 6: m->gate_n = n; break;    case 7: m->rate_n = n; break;
        case 8: m->steps_n = n; break;   case 9: m->events_n = n; break;
        case 10: m->rotate_n = n; break;
        case 11: m->trigdly_n = n; break; case 12: m->triplet_n = n; break; default: break;
    }
}
/* Note No は Key/Scale で候補数が変わる。1 ノッチ = 1 音になるよう個数を返す。
 * Velocity (128) や Gate Time も段が決まっているので合わせる。 */
static int mn_step_count(void *s, int param) {
    mn_t *m = (mn_t *)s;
    switch (param) {
        case 4: {                       /* Note No */
            int cnt = 0;
            for (int n = 0; n < 128; n++) if (mn_in_scale(m, n)) cnt++;
            return cnt;
        }
        case 5: return 128;             /* Velocity */
        case 6: case 7: return sfx_div_count(sfx_triplet_on(m->triplet_n), 0);   /* Gate Time / Rate */
        case 12: return 2;              /* Triplet */
        case 8: return 4;               /* Steps */
        default: return 0;
    }
}

static int mn_param_visible(void *s, int idx) {
    mn_t *m = (mn_t *)s;
    int mode = mn_mode(m->mode_n);
    switch (idx) {
        case 0: case 1: case 2: case 3: case 11: case 12: return 1;
        case 4: case 5: case 6: return 1;
        case 7: return mode == MN_MODE_ROLL;
        case 8: case 9: case 10: return mode == MN_MODE_EUCLID;
        default: return 0;
    }
}

static int euclid_hit(int k, int n, int rot, int step) {
    if (n <= 0 || k <= 0) return 0;
    if (k >= n) return 1;
    int s = ((step - rot) % n + n) % n;
    return ((s * k) % n) < k;
}

static void mn_process(void *s, float *L, float *R, int frames) {
    mn_t *m = (mn_t *)s;
    (void)L; (void)R;                        /* 音声は素通し */
    int mode = mn_mode(m->mode_n);
    int steps = mn_steps(m->steps_n);
    int events = (int)(sfx_clamp01(m->events_n) * steps + 0.5f);
    int rot = (int)(sfx_clamp01(m->rotate_n) * 16.f + 0.5f);
    float bpm = m->bpm > 20.f ? m->bpm : 120.f;
    double lead16 = m->seq_trig ? sfx_trig_lead16(mn_trigdly_ms(m->trigdly_n), bpm) : 0.0;   /* 手動は先読みしない */
    double samples16 = 60.0 / bpm / 4.0 * m->sr;   /* 16 分 1 つのサンプル数 (停止中の時計) */

    if (m->prefired) {                     /* 先読みしたのにゲートが来なかった */
        m->pf_age += (double)frames;
        if (m->pf_age > 0.25 * m->sr) m->prefired = 0;
    }
    for (int n = 0; n < frames; n++) {
        if (m->pend_n) mn_tick_pending(m);   /* 予約された発音を、時刻が来たら鳴らす */
        /* Gate Time が尽きたら Note Off */
        if (m->note_off_at >= 0.0) {
            m->note_off_at -= 1.0;
            if (m->note_off_at < 0.0) mn_note_off(m);
        }
        if (!m->gate) continue;

        if (mode != MN_MODE_ONESHOT) {
            /* v1.9.47: Sampler と同じ時計 (ゲートの頭から数える。走行中はトリガーの位置でスイング、停止中はスイングなし) */
            double per16 = (mode == MN_MODE_ROLL) ? mn_rate_beats(m) * 4.0 : 16.0 / (double)steps;
            long k = sfx_rhy_tick(&m->rhy, m->host_pos16, m->host_running, per16, lead16, m->swing, 1, samples16);
            if (k >= 0) {
                int fire = 1;
                if (mode == MN_MODE_EUCLID) fire = euclid_hit(events, steps, rot, (int)(k % steps));
                if (fire) mn_fire(m);
            }
        }
    }
}

static void mn_format(void *s, int idx, float n, char *buf, int len) {
    mn_t *m = (mn_t *)s;
    switch (idx) {
        case 0: snprintf(buf, (size_t)len, "%d", mn_ch(n) + 1); break;
        case 1: snprintf(buf, (size_t)len, "%s", MN_KEYS[mn_key(n)]); break;
        case 2: snprintf(buf, (size_t)len, "%s", MN_SCALES[mn_scale(n)].name); break;
        case 3: snprintf(buf, (size_t)len, "%s", mn_mode(n) == 0 ? "1Shot" : (mn_mode(n) == 1 ? "Roll" : "Euclid")); break;
        case 4: {
            /* 表示は「いまの Key/Scale で n に対応する音」 */
            float save = m->note_n; m->note_n = n;
            int note = mn_note(m);
            m->note_n = save;
            mn_note_name(note, buf, len);
            break;
        }
        case 5: snprintf(buf, (size_t)len, "%d", (int)(sfx_clamp01(n) * 127.f + 0.5f)); break;
        case 6: case 7: snprintf(buf, (size_t)len, "%s", sfx_div_name(n, m && sfx_triplet_on(m->triplet_n), 0)); break;
        case 8: snprintf(buf, (size_t)len, "%d", mn_steps(n)); break;
        case 9: { int st = mn_steps(m->steps_n); snprintf(buf, (size_t)len, "%d", (int)(sfx_clamp01(n) * st + 0.5f)); break; }
        case 10: snprintf(buf, (size_t)len, "%d", (int)(sfx_clamp01(n) * 16.f + 0.5f)); break;
        case 11: snprintf(buf, (size_t)len, "%+.0fms", (double)mn_trigdly_shown_ms(n)); break;
        case 12: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); break;
        default: snprintf(buf, (size_t)len, "%.2f", n); break;
    }
}

const subfx_class_t subfx_midinote = {
    .id = "midinote", .name = "MIDI Note",
    .n_params = 13, .params = P,
    .category = SFX_CAT_MIDI,
    .create = mn_create, .destroy = mn_destroy,
    .set_param = mn_set_param, .set_tempo = mn_set_tempo,
    .process = mn_process, .reset = mn_reset,
    .release = mn_release,
    .prefire = mn_prefire,
    .set_seq_trig = mn_set_seq_trig,
    .format_value = mn_format,
    .set_gate = mn_set_gate,
    .set_swing = mn_set_swing,
    .set_phase = mn_set_phase,
    .set_midi_out = mn_set_midi_out,
    .set_mute = mn_set_mute,
    .param_visible = mn_param_visible,
    .step_count = mn_step_count,
};
