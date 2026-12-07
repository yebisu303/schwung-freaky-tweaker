/* bank.c — Patch Bank のストレージ層 (v1.10.0 / Phase 1)。設計は bank.h と _dev/SPEC_patch_bank.md
 *
 * 【stat を使わない】stat は glibc 2.33 のシンボルを要求する (patches.c の fxm_mkdir と同じ理由)。
 * ディレクトリかどうかは opendir が通るかで、存在は access で見る。
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include "bank.h"
#include "patches.h"   /* fxm_mkdir */

#ifndef FXM_BANK_USER_ROOT
#define FXM_BANK_USER_ROOT "/data/UserData/UserLibrary_base/Schwung/FreakyTweaker/banks/User"
#endif

static char g_user_root_test[448] = "";
static long g_now_test = 0;

void fxm_bank_set_user_root_test(const char *path) {
    snprintf(g_user_root_test, sizeof g_user_root_test, "%s", path ? path : "");
}
void fxm_bank_set_time_test(long t) { g_now_test = t; }

void fxm_bank_roots_init(fxm_bank_roots_t *r, const char *module_dir) {
    const char *d = (module_dir && module_dir[0]) ? module_dir : ".";
    snprintf(r->factory, sizeof r->factory, "%s/banks/Factory", d);
    snprintf(r->user, sizeof r->user, "%s", g_user_root_test[0] ? g_user_root_test : FXM_BANK_USER_ROOT);
}

const char *fxm_bank_root_name(int root) { return root == FXM_BANK_FACTORY ? "Factory" : "User"; }

static int is_dir(const char *path) {
    DIR *d = opendir(path);
    if (!d) return 0;
    closedir(d);
    return 1;
}

/* バンク名として扱える名前か: 空でない / "." で始まらない (隠しフォルダは走査から外す) / "/" を含まない / 長すぎない */
static int name_ok(const char *name) {
    if (!name || !name[0] || name[0] == '.') return 0;
    if (strchr(name, '/')) return 0;
    return strlen(name) < FXM_BANK_NAME_LEN;
}

int fxm_bank_dir(const fxm_bank_roots_t *r, int root, const char *name, char *buf, int len) {
    if (!name_ok(name) || (root != FXM_BANK_FACTORY && root != FXM_BANK_USER)) return -1;
    const char *base = root == FXM_BANK_FACTORY ? r->factory : r->user;
    int n = snprintf(buf, (size_t)len, "%s/%s", base, name);
    if (n < 0 || n >= len || n >= FXM_BANK_DIR_LEN) return -1;
    return 0;
}

int fxm_bank_is_bank(const char *dir) {
    char p[FXM_BANK_DIR_LEN + 16];
    snprintf(p, sizeof p, "%s/patches", dir);
    DIR *d = opendir(p);
    if (!d) return 0;
    int found = 0;
    struct dirent *e;
    while (!found && (e = readdir(d))) {
        const char *n = e->d_name;
        size_t L = strlen(n);
        if (n[0] == '.' || L < 5 || strcasecmp(n + L - 4, ".txt")) continue;
        char f[FXM_BANK_DIR_LEN + 16 + 300];
        snprintf(f, sizeof f, "%s/%s", p, n);
        if (!is_dir(f)) found = 1;          /* "x.txt" という名前のフォルダは数えない */
    }
    closedir(d);
    return found;
}

int fxm_bank_exists(const fxm_bank_roots_t *r, int root, const char *name) {
    char dir[FXM_BANK_DIR_LEN];
    if (fxm_bank_dir(r, root, name, dir, sizeof dir) != 0) return 0;
    return fxm_bank_is_bank(dir);
}

static int name_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

/* root の下のバンクを名前順で返す (malloc。呼び出し側が free)。戻り値 = 個数 */
static int scan_root(const fxm_bank_roots_t *r, int root, char (**out)[FXM_BANK_NAME_LEN]) {
    *out = 0;
    DIR *d = opendir(root == FXM_BANK_FACTORY ? r->factory : r->user);
    if (!d) return 0;
    int n = 0, cap = 0;
    char (*v)[FXM_BANK_NAME_LEN] = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!name_ok(e->d_name) || !fxm_bank_exists(r, root, e->d_name)) continue;
        if (n == cap) {
            int ncap = cap ? cap * 2 : 32;
            void *nv = realloc(v, (size_t)ncap * FXM_BANK_NAME_LEN);
            if (!nv) break;
            v = nv; cap = ncap;
        }
        snprintf(v[n++], FXM_BANK_NAME_LEN, "%s", e->d_name);
    }
    closedir(d);
    if (n > 1) qsort(v, (size_t)n, FXM_BANK_NAME_LEN, name_cmp);
    *out = v;
    return n;
}

void fxm_bank_scan(const fxm_bank_roots_t *r, fxm_bank_list_t *out) {
    out->n = 0;
    for (int root = FXM_BANK_FACTORY; root <= FXM_BANK_USER; root++) {
        char (*v)[FXM_BANK_NAME_LEN];
        int n = scan_root(r, root, &v);
        for (int i = 0; i < n && out->n < FXM_BANK_MAX; i++) {
            out->b[out->n].root = root;
            snprintf(out->b[out->n].name, FXM_BANK_NAME_LEN, "%s", v[i]);
            out->n++;
        }
        free(v);
    }
}

int fxm_bank_parse_ref(const char *s, fxm_bank_ref_t *out) {
    if (!s) return -1;
    int root;
    const char *name;
    if (!strncmp(s, "Factory/", 8))   { root = FXM_BANK_FACTORY; name = s + 8; }
    else if (!strncmp(s, "User/", 5)) { root = FXM_BANK_USER;    name = s + 5; }
    else return -1;
    if (!name_ok(name)) return -1;
    out->root = root;
    snprintf(out->name, sizeof out->name, "%s", name);
    return 0;
}

void fxm_bank_format_ref(const fxm_bank_ref_t *ref, char *buf, int len) {
    snprintf(buf, (size_t)len, "%s/%s", fxm_bank_root_name(ref->root), ref->name);
}

int fxm_bank_mkdir_p(const char *path) {
    char tmp[FXM_BANK_DIR_LEN + 400];
    int n = snprintf(tmp, sizeof tmp, "%s", path);
    if (n <= 0 || n >= (int)sizeof tmp) return -1;
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        fxm_mkdir(tmp);            /* 途中の失敗は見ない (既にある / 権限の無い親)。最後の 1 つで判定する */
        *p = '/';
    }
    if (fxm_mkdir(tmp) != 0) return -1;
    return is_dir(tmp) ? 0 : -1;
}

static int copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return -1; }
    char buf[16384];
    size_t n;
    int bad = 0;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0)
        if (fwrite(buf, 1, n, out) != n) { bad = 1; break; }
    if (ferror(in)) bad = 1;
    fclose(in);
    if (fclose(out) != 0) bad = 1;
    return bad ? -1 : 0;
}

static int copy_tree(const char *src, const char *dst, int depth) {
    DIR *d = opendir(src);
    if (!d) return -1;
    if (fxm_mkdir(dst) != 0) { closedir(d); return -1; }
    int count = 0, bad = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *n = e->d_name;
        if (n[0] == '.') continue;                    /* ".", ".." と隠しファイル */
        char s[FXM_BANK_DIR_LEN + 400], t[FXM_BANK_DIR_LEN + 400];
        if (snprintf(s, sizeof s, "%s/%s", src, n) >= (int)sizeof s ||
            snprintf(t, sizeof t, "%s/%s", dst, n) >= (int)sizeof t) { bad = 1; continue; }
        if (is_dir(s)) {
            if (depth >= 8) continue;                 /* 際限なく潜らない (samples/ は 2 階層下まで) */
            int c = copy_tree(s, t, depth + 1);
            if (c < 0) bad = 1; else count += c;
        } else {
            if (copy_file(s, t) != 0) bad = 1; else count++;
        }
    }
    closedir(d);
    return bad ? -1 : count;
}

int fxm_bank_copy_tree(const char *src, const char *dst) { return copy_tree(src, dst, 0); }

/* dir の中に name と同じ名前 (大文字小文字を無視) のものがあるか。バンクでないフォルダやファイルも数える */
static int entry_exists_ci(const char *dir, const char *name) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int found = 0;
    struct dirent *e;
    while (!found && (e = readdir(d)))
        if (!strcasecmp(e->d_name, name)) found = 1;
    closedir(d);
    return found;
}

int fxm_bank_seed(const fxm_bank_roots_t *r, fxm_bank_ref_t *out) {
    if (fxm_bank_mkdir_p(r->user) != 0) return -1;

    char name[FXM_BANK_NAME_LEN] = "";
    time_t now = g_now_test ? (time_t)g_now_test : time(0);
    struct tm tmv;
    memset(&tmv, 0, sizeof tmv);
    int have_tm = localtime_r(&now, &tmv) != 0;
    if (have_tm && tmv.tm_year + 1900 >= 2020) {
        char base[32];
        snprintf(base, sizeof base, "User%04d%02d%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday);
        snprintf(name, sizeof name, "%s", base);
        for (int k = 2; entry_exists_ci(r->user, name) && k < 10000; k++)
            snprintf(name, sizeof name, "%s-%d", base, k);
    } else {
        /* 時計が壊れている (年が 2020 未満): User001 形式の連番 */
        for (int k = 1; k < 10000; k++) {
            snprintf(name, sizeof name, "User%03d", k);
            if (!entry_exists_ci(r->user, name)) break;
        }
    }
    if (entry_exists_ci(r->user, name)) return -1;

    char src[FXM_BANK_DIR_LEN], dst[FXM_BANK_DIR_LEN];
    if (fxm_bank_dir(r, FXM_BANK_USER, name, dst, sizeof dst) != 0) return -1;
    out->root = FXM_BANK_USER;
    snprintf(out->name, sizeof out->name, "%s", name);

    if (fxm_bank_dir(r, FXM_BANK_FACTORY, FXM_BANK_SEED_SRC, src, sizeof src) == 0 && fxm_bank_is_bank(src)) {
        if (fxm_bank_copy_tree(src, dst) < 0 || !fxm_bank_is_bank(dst)) return -1;
        return 0;
    }
    /* シード元が無い (配布物の欠け)。空のバンクのフォルダだけ作り、呼び出し側が既定のパッチを書く */
    char pd[FXM_BANK_DIR_LEN + 16];
    snprintf(pd, sizeof pd, "%s/patches", dst);
    if (fxm_mkdir(dst) != 0 || fxm_mkdir(pd) != 0) return -1;
    return 1;
}

int fxm_bank_boot_resolve(const fxm_bank_roots_t *r, const char *recorded, fxm_bank_ref_t *out) {
    /* 1. 記録があり、そのバンクが存在する */
    fxm_bank_ref_t ref;
    if (recorded && recorded[0] && fxm_bank_parse_ref(recorded, &ref) == 0 &&
        fxm_bank_exists(r, ref.root, ref.name)) {
        *out = ref;
        return FXM_BANK_BOOT_RECORDED;
    }
    /* 2. 無い / 消えている → User の先頭バンク */
    char (*v)[FXM_BANK_NAME_LEN];
    int n = scan_root(r, FXM_BANK_USER, &v);
    if (n > 0) {
        out->root = FXM_BANK_USER;
        snprintf(out->name, sizeof out->name, "%s", v[0]);
        free(v);
        return FXM_BANK_BOOT_FIRST_USER;
    }
    free(v);
    /* 3. User が空 → 初回シード */
    int s = fxm_bank_seed(r, out);
    if (s == 0) return FXM_BANK_BOOT_SEEDED;
    if (s == 1) return FXM_BANK_BOOT_SEEDED_EMPTY;
    /* User を作れない: Factory01 があれば読み取り専用で開く。無ければ何も開かない */
    if (fxm_bank_exists(r, FXM_BANK_FACTORY, FXM_BANK_SEED_SRC)) {
        out->root = FXM_BANK_FACTORY;
        snprintf(out->name, sizeof out->name, "%s", FXM_BANK_SEED_SRC);
        return FXM_BANK_BOOT_FACTORY_RO;
    }
    out->root = FXM_BANK_NONE;
    out->name[0] = 0;
    return FXM_BANK_BOOT_NONE;
}

/* ---- Phase 3: File 配下の動作が使う部品 ---- */

int fxm_bank_name_valid(const char *name) {
    if (!name || !name[0] || name[0] == '.' || name[0] == ' ') return 0;
    size_t L = strlen(name);
    if (L > FXM_BANK_NAME_MAX || name[L - 1] == ' ') return 0;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++)
        if (*p < 0x20 || *p == 0x7f || strchr("/\\:*?\"<>|", *p)) return 0;
    return 1;
}

int fxm_bank_name_trim(const char *in, char *out) {
    out[0] = 0;
    if (!in) return 0;
    while (*in == ' ') in++;
    size_t L = strlen(in);
    while (L > 0 && in[L - 1] == ' ') L--;
    if (L >= FXM_BANK_NAME_LEN) return 0;
    memcpy(out, in, L); out[L] = 0;
    return fxm_bank_name_valid(out);
}

int fxm_bank_user_find_ci(const fxm_bank_roots_t *r, const char *name, char *actual) {
    DIR *d = opendir(r->user);
    if (!d) return 0;
    int found = 0;
    struct dirent *e;
    while (!found && (e = readdir(d))) {
        if (strcasecmp(e->d_name, name) || strlen(e->d_name) >= FXM_BANK_NAME_LEN) continue;
        found = 1;
        if (actual) snprintf(actual, FXM_BANK_NAME_LEN, "%s", e->d_name);
    }
    closedir(d);
    return found;
}

static int remove_tree(const char *dir, int depth) {
    DIR *d = opendir(dir);
    if (!d) return access(dir, F_OK) == 0 ? remove(dir) : 0;   /* ファイル / もともと無い */
    int bad = 0;
    struct dirent *e;
    /* 消しながら readdir を続けると取りこぼすことがあるので、1 つ見つけるたびに消して先頭から読み直す */
    for (;;) {
        char p[FXM_BANK_DIR_LEN + 400] = "";
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p) { p[0] = 0; bad = 1; continue; }
            break;
        }
        if (!e) break;
        int r = (depth < 16 && is_dir(p)) ? remove_tree(p, depth + 1) : remove(p);
        if (r != 0) { bad = 1; break; }             /* 消せないものがあったら止める (無限に回らないように) */
        rewinddir(d);
    }
    closedir(d);
    if (bad) return -1;
    return rmdir(dir);
}

int fxm_bank_remove_tree(const char *dir) { return remove_tree(dir, 0); }

int fxm_bank_user_delete(const fxm_bank_roots_t *r, const char *name) {
    char dir[FXM_BANK_DIR_LEN];
    if (fxm_bank_dir(r, FXM_BANK_USER, name, dir, sizeof dir) != 0) return -1;
    return fxm_bank_remove_tree(dir);
}

int fxm_bank_user_rename(const fxm_bank_roots_t *r, const char *from, const char *to) {
    char a[FXM_BANK_DIR_LEN], b[FXM_BANK_DIR_LEN], other[FXM_BANK_NAME_LEN];
    if (fxm_bank_dir(r, FXM_BANK_USER, from, a, sizeof a) != 0 || fxm_bank_dir(r, FXM_BANK_USER, to, b, sizeof b) != 0) return -1;
    if (!strcmp(from, to)) return 0;
    /* 行き先に同名 (大文字小文字を無視) の別のフォルダがあれば消す。自分自身 (大文字小文字だけの変更) は消さない */
    if (fxm_bank_user_find_ci(r, to, other) && strcmp(other, from)) {
        if (fxm_bank_user_delete(r, other) != 0) return -1;
    }
    return rename(a, b) == 0 ? 0 : -1;
}

int fxm_bank_copy_to_user(const fxm_bank_roots_t *r, const char *src_dir, const char *name) {
    char dst[FXM_BANK_DIR_LEN], other[FXM_BANK_NAME_LEN];
    if (fxm_bank_dir(r, FXM_BANK_USER, name, dst, sizeof dst) != 0) return -1;
    if (fxm_bank_mkdir_p(r->user) != 0) return -1;
    if (fxm_bank_user_find_ci(r, name, other) && fxm_bank_user_delete(r, other) != 0) return -1;
    return fxm_bank_copy_tree(src_dir, dst) < 0 ? -1 : 0;
}

int fxm_bank_copy_file(const char *src, const char *dst) {
    char dir[FXM_BANK_DIR_LEN + 400];
    if (snprintf(dir, sizeof dir, "%s", dst) >= (int)sizeof dir) return -1;
    char *sl = strrchr(dir, '/');
    if (sl) { *sl = 0; if (fxm_bank_mkdir_p(dir) != 0) return -1; }
    return copy_file(src, dst);
}
