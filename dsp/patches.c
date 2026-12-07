/* patches.c — パッチの永続化 (キー名ベースのテキスト形式)
 *
 * 【なぜテキスト+キー名か】
 * 以前はスロット番号順に値を並べたバイナリだった。この形式は
 * パラメータの並びを変えると過去のデータが別の意味になってしまい、
 * 実際に InGain の削除・移動で既存パッチが壊れた。
 * パラメータを key で書けば、並びが変わっても表示名を変えても値は追従する。
 * 知らない key は読み飛ばすので、FXからパラメータが減っても壊れない。
 *
 * 【1パッチ1ファイル】
 * <バンクのフォルダ>/patches/NN.txt (NN = 01..32)。
 * 他の人と個別に共有しやすく、1つ編集したときの書き込み量も小さい。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/types.h>
#include "patches.h"
#include "subfx.h"

typedef struct { uint32_t magic; uint32_t version; uint32_t n; uint32_t rowbytes; } hdr_t;

int fxm_mkdir(const char *path) {
    if (!path || !path[0]) return -1;
#if defined(_WIN32)
    return 0;
#else
    if (mkdir(path, 0777) == 0) return 0;
    /* 既にあるなら成功扱い */
    if (access(path, F_OK) == 0) return 0;   /* stat は glibc 2.33 のシンボルを要求するので避ける */
    return -1;
#endif
}

void fxm_store_init(fxm_store_t *s, const char *bank_dir) {
    memset(s, 0, sizeof(*s));
    const char *d = (bank_dir && bank_dir[0]) ? bank_dir : ".";
    snprintf(s->dir, sizeof(s->dir), "%s/patches", d);
    snprintf(s->legacy_path, sizeof(s->legacy_path), "%s/patches.dat", d);
    for (int i = 0; i < FXM_N_PATCHES; i++) fxm_patch_init(&s->patches[i]);
}

void fxm_store_set_dir(fxm_store_t *s, const char *bank_dir) {
    const char *d = (bank_dir && bank_dir[0]) ? bank_dir : ".";
    snprintf(s->dir, sizeof(s->dir), "%s/patches", d);
    snprintf(s->legacy_path, sizeof(s->legacy_path), "%s/patches.dat", d);
}

static void patch_path(const fxm_store_t *s, int idx, char *buf, int len) {
    snprintf(buf, (size_t)len, "%s/%02d.txt", s->dir, idx + 1);
}

/* ---- 保存 ---- */

static int save_one(const fxm_store_t *s, int idx) {
    const fxm_patch_t *p = &s->patches[idx];
    char path[600], tmp[640];
    patch_path(s, idx, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    FILE *f = fopen(tmp, "w");
    if (!f) return -1;

    fprintf(f, "# Freaky Tweaker patch %02d\n", idx + 1);
    fprintf(f, "version 3\n");
    fprintf(f, "used %d\n", p->used ? 1 : 0);
    fprintf(f, "modified %d\n", p->modified ? 1 : 0);
    fprintf(f, "color %d %d %d\n", p->col_r, p->col_g, p->col_b);

    for (int r = 0; r < FXM_N_ROWS; r++) {
        const fxm_row_t *rw = &p->rows[r];
        fprintf(f, "row %d\n", r);
        fprintf(f, "  fx %s\n", rw->fx_id[0] ? rw->fx_id : "-");
        fprintf(f, "  range %d %d\n", rw->start_pos, rw->end_pos);
        /* v1.9.42 ノブアサイン。K8 (既定) なら書かない = 旧版でも読めるファイルのまま */
        if (fxm_row_knob(rw) != 7) fprintf(f, "  knob %d\n", fxm_row_knob(rw) + 1);
        const subfx_class_t *c = subfx_find(rw->fx_id);
        if (c) {
            /* FX Focus はホストが持つ行の設定 (FX のパラメータではない) */
            if (rw->fx_focus != 0.5f) fprintf(f, "  focus %.6f\n", rw->fx_focus);
            /* Amt Curve も行の設定。リニア (0) なら書かない = 旧版でも読めるファイルのまま */
            if (rw->amt_curve != 0.f) fprintf(f, "  curve %.6f\n", rw->amt_curve);
            for (int i = 0; i < c->n_params && i < FXM_N_SLOTS; i++) {
                /* Common パラメータは単一値なので `c key value` で保存する */
                if (c->params[i].common)
                    fprintf(f, "  c %s %.6f\n", c->params[i].key, rw->start_val[i]);
                /* 一覧から選ぶもの (Sampler の Sample) は名前も書く (v1.9.29)。読むときは名前を優先する */
                char nm[160];
                if (c->params[i].common && c->list_key && c->list_key(i, rw->start_val[i], nm, sizeof nm))
                    fprintf(f, "  file %s %s\n", c->params[i].key, nm);
                else
                    fprintf(f, "  p %s %.6f %.6f\n",
                            c->params[i].key, rw->start_val[i], rw->end_val[i]);
            }
        } else {
            /* FX未アサイン行 (row0 の音量) はスロット0だけ */
            fprintf(f, "  p volume %.6f %.6f\n", rw->start_val[0], rw->end_val[0]);
        }
    }
    fclose(f);
    remove(path);
    if (rename(tmp, path) != 0) { remove(tmp); return -1; }
    return 0;
}

int fxm_store_save(const fxm_store_t *s) {
    if (s->readonly) return 0;
    fxm_mkdir(s->dir);
    int bad = 0;
    for (int i = 0; i < FXM_N_PATCHES; i++)
        if (save_one(s, i) != 0) bad++;
    return bad ? -1 : 0;
}

int fxm_store_save_one(const fxm_store_t *s, int idx) {
    if (idx < 0 || idx >= FXM_N_PATCHES) return -1;
    if (s->readonly) return 0;
    fxm_mkdir(s->dir);
    return save_one(s, idx);
}

/* ---- 読み込み ---- */

static void trim(char *s) {
    int n = (int)strlen(s);
    while (n > 0 && (s[n-1] == '\n' || s[n-1] == '\r' || s[n-1] == ' ')) s[--n] = 0;
}

static int load_one(fxm_store_t *s, int idx) {
    char path[600];
    patch_path(s, idx, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return -1;

    fxm_patch_t *p = &s->patches[idx];
    fxm_patch_init(p);

    char line[256];
    int row = -1;
    const subfx_class_t *cls = 0;
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        char *t = line;
        while (*t == ' ') t++;
        if (*t == '#' || *t == 0) continue;

        if (!strncmp(t, "used ", 5))          p->used = atoi(t + 5) ? 1 : 0;
        else if (!strncmp(t, "modified ", 9)) p->modified = atoi(t + 9) ? 1 : 0;
        else if (!strncmp(t, "color ", 6)) {
            int r = 0, g = 0, b = 0;
            sscanf(t + 6, "%d %d %d", &r, &g, &b);
            p->col_r = (uint8_t)r; p->col_g = (uint8_t)g; p->col_b = (uint8_t)b;
        }
        else if (!strncmp(t, "row ", 4)) {
            row = atoi(t + 4);
            cls = 0;
            if (row < 0 || row >= FXM_N_ROWS) row = -1;
        }
        else if (row >= 0 && !strncmp(t, "fx ", 3)) {
            const char *id = t + 3;
            if (!strcmp(id, "-")) p->rows[row].fx_id[0] = 0;
            else snprintf(p->rows[row].fx_id, FXM_FX_ID_LEN, "%s", id);
            cls = subfx_find(p->rows[row].fx_id);
            /* 後から足したパラメータで、既定値が 0 ではないもの: 旧パッチに行が無いときは既定値を入れる
             * (行が無いと 0 のまま読まれる)。行があれば下の `p` / `c` 行で上書きされる。
             *   noise / dsend … v1.9.33。既定 100% = それまでの送り量 (ユーザー指定)。0 だとディレイが消える
             *   filter / env_* … v1.9.35。特に env_amt は既定 0.5 (= ±0%) で、0 だと -100% (Cutoff が大きく動く) になる */
            if (cls) {
                static const char *const LATE_KEYS[][2] = { { "noise", "dsend" },
                    { "filter", "env_amt" }, { "filter", "env_atk" }, { "filter", "env_rel" }, { "filter", "env_sm" } };
                for (size_t k = 0; k < sizeof LATE_KEYS / sizeof LATE_KEYS[0]; k++) {
                    if (strcmp(cls->id, LATE_KEYS[k][0])) continue;
                    for (int i = 0; i < cls->n_params && i < FXM_N_SLOTS; i++)
                        if (!strcmp(cls->params[i].key, LATE_KEYS[k][1]))
                            p->rows[row].start_val[i] = p->rows[row].end_val[i] = cls->params[i].def_norm;
                }
            }
        }
        else if (row >= 0 && !strncmp(t, "range ", 6)) {
            int a = -1, b = -1;
            sscanf(t + 6, "%d %d", &a, &b);
            p->rows[row].start_pos = a;
            p->rows[row].end_pos = b;
        }
        else if (row >= 0 && !strncmp(t, "knob ", 5)) {
            int k = atoi(t + 5);                      /* 5..8 = K5..K8 */
            if (k >= 5 && k <= 8) p->rows[row].amt_knob = (int8_t)(k - 1);
        }
        else if (row >= 0 && !strncmp(t, "curve ", 6)) {
            float v = 0.f;
            if (sscanf(t + 6, "%f", &v) == 1 && v >= -1.f && v <= 1.f) p->rows[row].amt_curve = v;
        }
        else if (row >= 0 && !strncmp(t, "focus ", 6)) {
            float v = 0.5f;
            if (sscanf(t + 6, "%f", &v) == 1 && v >= 0.f && v <= 1.f) p->rows[row].fx_focus = v;
        }
        else if (row >= 0 && cls && cls->list_norm && !strncmp(t, "file ", 5)) {
            /* `file key name` (v1.9.29): 名前で選び直す。無ければ list_norm の代わりの値 (一覧の先頭) */
            char key[48] = "";
            const char *sp = strchr(t + 5, ' ');
            if (!sp) continue;
            size_t kl = (size_t)(sp - (t + 5));
            if (kl >= sizeof key) continue;
            memcpy(key, t + 5, kl); key[kl] = 0;
            for (int i = 0; i < cls->n_params && i < FXM_N_SLOTS; i++) {
                if (strcmp(cls->params[i].key, key)) continue;
                int found = 0;
                float v = cls->list_norm(i, sp + 1, &found);
                p->rows[row].start_val[i] = v;
                p->rows[row].end_val[i] = v;
                break;
            }
        }
        else if (row >= 0 && (!strncmp(t, "p ", 2) || !strncmp(t, "c ", 2))) {
            /* `p key start end` = モーフィング / `c key value` = Common (単一値)。
             * 旧ファイルで Common パラメータが `p` で書かれていても読める
             * (start を採用して自動変換)。 */
            char key[48] = "";
            float sv = 0, ev = 0;
            int is_c = (t[0] == 'c');
            if (is_c) { if (sscanf(t + 2, "%47s %f", key, &sv) != 2) continue; ev = sv; }
            else      { if (sscanf(t + 2, "%47s %f %f", key, &sv, &ev) != 3) continue; }
            int slot = -1;
            if (cls) {
                for (int i = 0; i < cls->n_params && i < FXM_N_SLOTS; i++)
                    if (!strcmp(cls->params[i].key, key)) { slot = i; break; }
            } else if (!strcmp(key, "volume")) {
                slot = 0;
            }
            if (slot < 0) continue;   /* 知らない key は読み飛ばす */
            /* Common なら常に単一値 (旧 `p` 形式でも start を採用) */
            if (cls && cls->params[slot].common) ev = sv;
            p->rows[row].start_val[slot] = sv;
            p->rows[row].end_val[slot] = ev;
        }
    }
    fclose(f);
    return 0;
}

/* 旧バイナリ形式からの移行 (値はスロット順) */
static int load_legacy(fxm_store_t *s) {
    FILE *f = fopen(s->legacy_path, "rb");
    if (!f) return -1;
    hdr_t h;
    if (fread(&h, sizeof(h), 1, f) != 1 ||
        h.magic != FXM_PATCH_MAGIC || h.version != 2 ||
        h.n != FXM_N_PATCHES || h.rowbytes != (uint32_t)sizeof(fxm_patch_t)) {
        fclose(f);
        return -1;
    }
    size_t got = fread(s->patches, sizeof(fxm_patch_t), FXM_N_PATCHES, f);
    fclose(f);
    return (got == FXM_N_PATCHES) ? 0 : -1;
}

int fxm_store_load(fxm_store_t *s) {
    int found = 0;
    for (int i = 0; i < FXM_N_PATCHES; i++)
        if (load_one(s, i) == 0) found++;
    if (found > 0) return 0;

    if (load_legacy(s) == 0) {
        fxm_store_save(s);       /* 新形式へ書き出して移行完了 */
        return 0;
    }
    return -1;
}
