/* seq.c — シーケンスの永続化とゲート操作
 *
 * 保存は <バンクのフォルダ>/sequences/NN.txt に 1シーケンス1ファイル。
 * パッチと同じくテキスト形式で、他の人と個別に共有できる。
 * 旧 sequences.dat があれば初回に読み込んで自動移行する。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "seq.h"
#include "patches.h"   /* fxm_mkdir */

typedef struct { uint32_t magic, version, n_pat, n_steps; } seq_hdr_t;

void seq_store_init(seq_store_t *s, const char *bank_dir) {
    memset(s, 0, sizeof(*s));
    const char *d = (bank_dir && bank_dir[0]) ? bank_dir : ".";
    snprintf(s->dir, sizeof(s->dir), "%s/sequences", d);
    snprintf(s->legacy_path, sizeof(s->legacy_path), "%s/sequences.dat", d);
    for (int i = 0; i < SEQ_COUNT; i++)
        for (int k = 0; k < SEQ_STEPS; k++) {
            s->pat[i].steps[k].patch = -1;
            seq_step_clear_amt(&s->pat[i].steps[k]);
            seq_step_clear_lock(&s->pat[i].steps[k]);
            s->pat[i].steps[k].len = 1;
        }
}

void seq_store_set_dir(seq_store_t *s, const char *bank_dir) {
    const char *d = (bank_dir && bank_dir[0]) ? bank_dir : ".";
    snprintf(s->dir, sizeof(s->dir), "%s/sequences", d);
    snprintf(s->legacy_path, sizeof(s->legacy_path), "%s/sequences.dat", d);
}

static void seq_path(const seq_store_t *s, int idx, char *buf, int len) {
    snprintf(buf, (size_t)len, "%s/%02d.txt", s->dir, idx + 1);
}

static int save_one(const seq_store_t *s, int idx) {
    const seq_pattern_t *p = &s->pat[idx];
    char path[600], tmp[640];
    seq_path(s, idx, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fprintf(f, "# Freaky Tweaker sequence %02d\n", idx + 1);
    fprintf(f, "version 3\n");
    /* 仕込まれているステップだけ書く。step は 1 起点、patch も 1 起点。
     * amount は記録がある場合だけ付ける (version 2 との互換のため)。
     * v1.9.42: K5〜K7 の記録は後ろに " knobs a5 a6 a7" で足す (-1 = 記録なし)。そのときは amount も必ず書く
     * (K8 に記録が無ければ -1)。旧版の読み込みは "amount %d" までしか見ないので、この行も読める (K8 だけ使われる) */
    for (int k = 0; k < SEQ_STEPS; k++) {
        const seq_step_t *sp = &p->steps[k];
        if (sp->patch < 0 && !seq_step_has_amt(sp)) continue;
        fprintf(f, "step %d patch %d len %d", k + 1, sp->patch + 1, sp->len);
        int xa = (sp->xamt[0] >= 0 || sp->xamt[1] >= 0 || sp->xamt[2] >= 0);
        if (sp->amount >= 0 || xa) fprintf(f, " amount %d", sp->amount >= 0 ? sp->amount : -1);
        if (xa) fprintf(f, " knobs %d %d %d", sp->xamt[0], sp->xamt[1], sp->xamt[2]);
        /* v1.9.49: パラメータロック (ゲートの頭だけ)。" lock a5 a6 a7 a8" (-1 = なし)。旧版は読み飛ばす */
        if (sp->patch >= 0 && seq_step_has_lock(sp)) fprintf(f, " lock %d %d %d %d", sp->lock[0], sp->lock[1], sp->lock[2], sp->lock[3]);
        fprintf(f, "\n");
    }
    fclose(f);
    remove(path);
    if (rename(tmp, path) != 0) { remove(tmp); return -1; }
    return 0;
}

int seq_store_save(const seq_store_t *s) {
    if (s->readonly) return 0;
    fxm_mkdir(s->dir);
    int bad = 0;
    for (int i = 0; i < SEQ_COUNT; i++)
        if (save_one(s, i) != 0) bad++;
    return bad ? -1 : 0;
}

static void trim(char *s) {
    int n = (int)strlen(s);
    while (n > 0 && (s[n-1] == '\n' || s[n-1] == '\r' || s[n-1] == ' ')) s[--n] = 0;
}

static int load_one(seq_store_t *s, int idx) {
    char path[600];
    seq_path(s, idx, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    seq_pattern_t *p = &s->pat[idx];
    for (int k = 0; k < SEQ_STEPS; k++) { p->steps[k].patch = -1; p->steps[k].len = 1; seq_step_clear_amt(&p->steps[k]); seq_step_clear_lock(&p->steps[k]); }

    char line[160];
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        char *t = line;
        while (*t == ' ') t++;
        if (*t == '#' || *t == 0) continue;
        int st = 0, pt = 0, ln = 1, am = -1;
        int got = sscanf(t, "step %d patch %d len %d amount %d", &st, &pt, &ln, &am);
        if (got >= 3) {
            st--; pt--;
            if (st < 0 || st >= SEQ_STEPS) continue;
            if (ln < 1 || ln > SEQ_STEPS) ln = 1;
            if (pt >= 0 && pt <= 31) {
                p->steps[st].patch = (int8_t)pt;
                p->steps[st].len = (uint8_t)ln;
            }
            /* version 3: FX Amount のオートメーション (無い行は -1 のまま) */
            if (got >= 4 && am >= 0 && am <= 1000) p->steps[st].amount = (int16_t)am;
            /* v1.9.42: K5〜K7 の記録 */
            const char *kn = strstr(t, " knobs ");
            int a5 = -1, a6 = -1, a7 = -1;
            if (kn && sscanf(kn, " knobs %d %d %d", &a5, &a6, &a7) == 3) {
                int xs[3] = { a5, a6, a7 };
                for (int j = 0; j < 3; j++) if (xs[j] >= 0 && xs[j] <= 1000) p->steps[st].xamt[j] = (int16_t)xs[j];
            }
            /* v1.9.49: パラメータロック (ゲートの頭だけ) */
            const char *lk = strstr(t, " lock ");
            int l[4] = { -1, -1, -1, -1 };
            if (lk && p->steps[st].patch >= 0 && sscanf(lk, " lock %d %d %d %d", &l[0], &l[1], &l[2], &l[3]) == 4) {
                for (int j = 0; j < 4; j++) if (l[j] >= 0 && l[j] <= 1000) p->steps[st].lock[j] = (int16_t)l[j];
            }
        }
    }
    fclose(f);
    return 0;
}

static int load_legacy(seq_store_t *s) {
    FILE *f = fopen(s->legacy_path, "rb");
    if (!f) return -1;
    seq_hdr_t h;
    if (fread(&h, sizeof(h), 1, f) != 1 ||
        h.magic != SEQ_MAGIC || h.version != 1 ||
        h.n_pat != SEQ_COUNT || h.n_steps != SEQ_STEPS) {
        fclose(f);
        return -1;
    }
    /* 旧バイナリのステップは patch / len / amount の 4 バイト (v1.9.42 で seq_step_t が大きくなったので別の型で読む) */
    typedef struct { int8_t patch; uint8_t len; int16_t amount; } step_v1_t;
    static step_v1_t raw[SEQ_COUNT][SEQ_STEPS];
    size_t got = fread(raw, sizeof(raw[0]), SEQ_COUNT, f);
    fclose(f);
    if (got != SEQ_COUNT) return -1;
    for (int i = 0; i < SEQ_COUNT; i++)
        for (int k = 0; k < SEQ_STEPS; k++) {
            seq_step_t *st = &s->pat[i].steps[k];
            seq_step_clear_amt(st);
            seq_step_clear_lock(st);
            st->patch = raw[i][k].patch; st->len = raw[i][k].len; st->amount = raw[i][k].amount;
            if (st->patch < -1 || st->patch > 31) st->patch = -1;
            if (st->amount < SEQ_AMOUNT_NONE || st->amount > 1000) st->amount = SEQ_AMOUNT_NONE;
            if (st->len < 1 || st->len > SEQ_STEPS) st->len = 1;
        }
    return 0;
}

int seq_store_load(seq_store_t *s) {
    int found = 0;
    for (int i = 0; i < SEQ_COUNT; i++)
        if (load_one(s, i) == 0) found++;
    if (found > 0) return 0;
    if (load_legacy(s) == 0) { seq_store_save(s); return 0; }
    return -1;
}

int seq_pattern_used(const seq_pattern_t *p) {
    for (int k = 0; k < SEQ_STEPS; k++)
        if (p->steps[k].patch >= 0) return 1;
    return 0;
}

void seq_clear_gate(seq_pattern_t *p, int step) {
    if (step < 0 || step >= SEQ_STEPS) return;
    p->steps[step].patch = -1;
    p->steps[step].len = 1;
    seq_step_clear_lock(&p->steps[step]);   /* v1.9.49: ロックはゲートのもの。ゲートと一緒に消す (ユーザー指定) */
    /* Amount のオートメーションはゲートとは独立なので、ここでは消さない
     * (パターン全体の初期化 seq_pattern_init と、Shift+ノブタッチで消す) */
}

void seq_set_gate(seq_pattern_t *p, int from, int to, int patch) {
    if (from < 0 || from >= SEQ_STEPS) return;
    if (to < 0 || to >= SEQ_STEPS) to = from;
    int len = to - from;
    if (len < 0) len += SEQ_STEPS;
    len += 1;
    /* 通過する範囲の既存ゲートを消す (新旧が混在しないように) */
    for (int i = 1; i < len; i++) {
        int s = from + i;
        while (s >= SEQ_STEPS) s -= SEQ_STEPS;
        p->steps[s].patch = -1;
        p->steps[s].len = 1;
        seq_step_clear_lock(&p->steps[s]);  /* 飲み込まれたゲートのロック */
    }
    if (p->steps[from].patch < 0) seq_step_clear_lock(&p->steps[from]);   /* 新しいゲート */
    p->steps[from].patch = (int8_t)patch;
    p->steps[from].len = (uint8_t)len;
}

int seq_gate_head_of(const seq_pattern_t *p, int step) {
    if (step < 0 || step >= SEQ_STEPS) return -1;
    for (int back = 0; back < SEQ_STEPS; back++) {
        int s = step - back;
        while (s < 0) s += SEQ_STEPS;
        const seq_step_t *st = &p->steps[s];
        if (st->patch < 0) continue;
        if (back < st->len) return s;
    }
    return -1;
}

void seq_trim_gate_at(seq_pattern_t *p, int step) {
    int head = seq_gate_head_of(p, step);
    if (head < 0) return;
    if (head == step) { seq_clear_gate(p, step); return; }
    int used = step - head;
    if (used < 0) used += SEQ_STEPS;
    if (used < 1) used = 1;
    p->steps[head].len = (uint8_t)used;
}

int seq_patch_at(const seq_pattern_t *p, int step) {
    if (step < 0 || step >= SEQ_STEPS) return -1;
    for (int back = 0; back < SEQ_STEPS; back++) {
        int s = step - back;
        while (s < 0) s += SEQ_STEPS;
        const seq_step_t *st = &p->steps[s];
        if (st->patch < 0) continue;
        if (back < st->len) return st->patch;
    }
    return -1;
}
