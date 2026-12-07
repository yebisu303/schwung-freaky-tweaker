/* subfx_euclidsampler.c — Drum Sampler (OSCカテゴリ)
 *
 * WAV のワンショットを、ユークリッドシーケンスに従って鳴らす。
 * 原音はそのまま通し、サンプルの音を足す。Dub Siren と同じくゲート型で、
 * パッチが有効な間だけ内部のミニシーケンサが回る。
 *
 * 【サンプルの置き場所】
 *   /data/UserData/UserLibrary_base/Samples/Schwung/FreakyTweaker/
 *   Move のファイルブラウザから見える場所。ここの .wav をA-Z順で並べる。
 *   フォルダが無い/空なら "(none)" 表示で無音。
 *
 * 【WAV 対応】
 *   16bit / 24bit / 32bit-float、mono / stereo、任意のサンプルレート。
 *   読み込み時にすべて float ステレオ 44.1kHz へ変換して持つので、
 *   再生時の処理はフォーマットに依存しない。
 *
 * 【ユークリッドシーケンス】
 *   E(Events, Steps) で 1小節を Steps 等分し、Events 個のトリガーを均等配置する。
 *   Steps は 12 / 24 / 16 / 32 (トリプレット系と4分系を隣接させ、
 *   同系統内で密度をモーフィングしやすい並び)。
 *   Rotate で配置を後ろへずらす。
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <dirent.h>
#include "subfx.h"

static const int DS_STEPS[4] = { 12, 24, 16, 32 };

/* 一覧の上限 (user + factory の合計)。v1.10.0 で 64 → 256 (ユーザー指定)。names[256][96] = 約 24KB / インスタンス */
#define DS_MAX_FILES  256
#define DS_NAME_LEN   96
#define DS_TARGET_SR  44100

/* サンプルの置き場所は 2 つ (v1.9.28)。
 *   user    … /data/UserData/UserLibrary_base/Samples/Schwung/FreakyTweaker
 *             (Move のファイルブラウザ / http://move.local/files/Samples/Schwung/FreakyTweaker から入れる)
 *   factory … <module_dir>/samples (モジュールに同梱するサンプル)
 * 一覧では先頭に "user/" / "factory/" を付けて区別し、user を先、factory を後に並べる。 */
#define DS_USER_DIR "/data/UserData/UserLibrary_base/Samples/Schwung/FreakyTweaker"
#define DS_USER_PREFIX    "user/"
#define DS_FACTORY_PREFIX "factory/"
/* v1.10.0 Phase 5: 3 つ目の置き場所 = カレントバンクの samples/ ("bank/")。一覧では bank → user → factory の順 (SPEC §8) */
#define DS_BANK_PREFIX    "bank/"

/* --- 一覧 (v1.10.0 Phase 5) ---
 * 一覧はインスタンスごとに走査せず、**共有の一覧**を 3 つ持つ (どれも names / n / そのバンクの samples フォルダ):
 *   CUR  … いまのバンク。鳴っているインスタンスはこれを写して使う
 *   NEXT … 次のバンク (ロードの 1 段階目で UI スレッドが走査する) / 取り込みのあとの読み直し
 *   PREV … 入れ替える前のバンク (前のバンクの未保存のパッチを、正しい名前で書くため)
 * 走査 (opendir) は UI スレッドだけ。オーディオスレッドは sfx_smp_commit_next() で NEXT を CUR へ写すだけ (メモリコピー)。
 * list_key / list_norm (パッチの保存と読み込みが使う) がどの一覧を見るかは、UI スレッドが sfx_smp_ctx_use() で選ぶ。 */
typedef struct {
    char names[DS_MAX_FILES][DS_NAME_LEN];
    int  n;
    int  valid;
    char bank[400];          /* そのバンクの samples フォルダ ("" = bank/ なし) */
} dsm_list_t;
static dsm_list_t g_list[3];
static int g_ui_ctx = 0;            /* list_key / list_norm が見る一覧 (UI スレッドが選ぶ) */
static unsigned g_gen = 1;          /* CUR が変わるたびに +1。インスタンスは違いを見て写し直す */
/* テストから置き場所を差し替えられるようにしておく (既定は上の実機パス) */
static char g_user_dir[DS_NAME_LEN * 2] = DS_USER_DIR;
static char g_factory_dir[DS_NAME_LEN * 2] = "";
void dsm_set_dirs_test(const char *user_dir, const char *factory_dir);
/* 一覧の名前 (prefix 付き) から、実際のファイルの場所を組み立てる */
static void dsm_full_path(const char *name, char *out, size_t n) {
    if (!strncmp(name, DS_BANK_PREFIX, strlen(DS_BANK_PREFIX))) {
        snprintf(out, n, "%s/%s", g_list[0].bank, name + strlen(DS_BANK_PREFIX));
    } else if (!strncmp(name, DS_FACTORY_PREFIX, strlen(DS_FACTORY_PREFIX))) {
        const char *base = g_factory_dir[0] ? g_factory_dir : sfx_module_dir();
        if (g_factory_dir[0]) snprintf(out, n, "%s/%s", base, name + strlen(DS_FACTORY_PREFIX));
        else                  snprintf(out, n, "%s/samples/%s", base, name + strlen(DS_FACTORY_PREFIX));
    } else {
        snprintf(out, n, "%s/%s", g_user_dir, name + strlen(DS_USER_PREFIX));
    }
}


typedef struct {
    int sr;
    /* ファイル一覧 (A-Z) */
    char names[DS_MAX_FILES][DS_NAME_LEN];
    int  n_files;
    unsigned gen;             /* names を写したときの g_gen (違っていたら写し直す) */
    char loaded_name[DS_NAME_LEN];   /* 今鳴らしているサンプルの名前 (一覧が変わったとき、番号を引き直すため) */
    char pend_name[DS_NAME_LEN];
    int  loaded_idx;          /* 今鳴らしているサンプル (-1 = 無し) */
    float *smpL, *smpR;
    int smp_owned;             /* smpL/R をこの FX が malloc した (free してよい) か */
    int  smp_len;
    /* サンプルの切替は「次のトリガー」まで待つ。
     * 再生中に差し替えると鳴っている音が途中で変わって不自然なため、
     * 新しいサンプルは pending に読み込んでおき、トリガー時に入れ替える。 */
    float *pendL, *pendR;
    int  pend_len;
    int  pend_idx;            /* -1 = 保留なし */

    float sample_n, pitch_n, decay_n, steps_n, events_n, rotate_n, vol_n;
    float mode_n, rate_n;     /* Mode (Common) と Roll の Rate */
    float triplet_n;          /* Common Triplet (v1.9.20) */
    float trigdly_n;          /* Seq Trig Delay (Common)。0.5 = 0ms */
    /* 発音の予約。遅らせる場合に使う (あと何サンプルで鳴らすか) */
    int   pend_n;
    int   pend_at[8];
    double roll_pos;          /* Roll モードの拍カウンタ (0..1 で 2 連ぶん) */
    int    roll_half;         /* いま 2 連のどちら側にいるか (0/1)。切り替わりで発音 */
    int   gate;
    float bpm;
    float swing;          /* 0.5 = ストレート 〜 0.75。Roll / Euclid の裏拍をずらす */
    /* シーケンサの位相 (16分単位の連続値)。走行中はこれに従う。
     * 自前で数えると、同じ BPM でも位相が合わずズレが開いていく。 */
    double host_pos16;
    int    host_running;
    double last_unit;     /* 最後に発音した「単位」の番号 (-1 = まだ) */
    int    prefired;      /* 先読みでゲートの頭の 1 発を鳴らし済み (v1.9.25)。次の set_gate(1) で消す */
    int    seq_trig;      /* いまのゲートがシーケンスのトリガーか (v1.9.26)。0 なら Seq Trig Dly を使わない */
    double pf_age;        /* prefired を立ててからのサンプル数 (来なければ捨てる) */

    /* 再生 */
    double play_pos;          /* -1 = 停止 */
    /* シーケンス */
    double seq_pos;           /* 小節内の位置 0..1 */
    int    last_step;
    sfx_rhy_t rhy;            /* Roll / Euclid の時計 (v1.9.47: ゲートの頭から数える) */
} dsm_t;

/* Mode で使う Morph パラメータが変わる:
 *   1Shot  … Pitch / Decay / Volume
 *   Roll   … Pitch / Decay / Rate / Volume
 *   Euclid … Pitch / Decay / Steps / Events / Rotate / Volume
 * Sample と Mode は Common (Shift+Track の画面で設定)。 */
static const sfx_param_desc_t P[] = {
    { "sample",  "Sample", "",  0.f, 1.f,   0.f,   0, 0, 1 },
    { "mode",    "Mode",   "",  0.f, 2.f,   0.f,   0, 0, 1 },
    { "pitch",   "Pitch",  "x", 0.125f, 8.f, 0.5f, 0 },
    { "decay",   "Decay",  "%", 0.f, 100.f, 1.0f,  0 },
    { "rate",    "Rate",   "",  0.f, 1.f,   0.3636f, 0 },   /* 1/8 (Triplet Off の一覧で 4/11) */
    { "steps",   "Steps",  "",  0.f, 3.f,   2.f/3.f, 0 },  /* 16 */
    { "events",  "Events", "",  0.f, 1.f,   0.f,   0 },
    { "rotate",  "Rotate", "",  0.f, 1.f,   0.f,   0 },
    { "volume",  "Volume", "dB", 0.f, 1.f,  0.0f,  0 },
    /* Common: シーケンスの Trigger に対する発音タイミングのずらし量。
     * -100〜+100ms、中央 (0.5) が 0ms。末尾に足すことで、
     * 既存パラメータの番号がずれないようにしている。 */
    { "trigdly", "Seq Trig Dly", "ms", 0.f, 1.f, 0.5f, 0, 0, 1 },
    { "triplet", "Triplet", "", 0.f, 1.f, 0.f, 0, 0, 1 },   /* Common (v1.9.20)。Roll の Rate の一覧を三連符に。Roll のときだけ表示 */
};

/* Mode: 0 = 1Shot / 1 = Roll / 2 = Euclid */
#define DSM_MODE_ONESHOT 0
#define DSM_MODE_ROLL    1
#define DSM_MODE_EUCLID  2
/* 発音の頭に入れるフェード (サンプル数)。44.1k で約 1ms */
#define DSM_ATTACK 44.0
static int dsm_mode_of(float n) {
    int m = (int)(sfx_clamp01(n) * 3.f);
    if (m > 2) m = 2;
    return m;
}

/* Roll の Rate: v1.9.20 から共通の一覧 (subfx.h の sfx_div_*)。Common の Triplet で
 * 通常 (1/128〜8bar) と三連符 (1/24〜12/3) を切り替える。以前はこの FX だけ
 * 「2 の倍数系 6 段 + トリプレット系 6 段」を 1 つのノブに並べていた */
static void dsm_fire(dsm_t *d);

/* Seq Trig Delay。
 * 【表示と実際のずれ】v1.9.20 までは +30ms が耳で合って聞こえる位置だったので、そこを「0ms」と表示し、
 * 内部で +30ms 足していた。これは送出クロックが Start から 1 tick (120 BPM で 20.8ms) 遅れて始まり、
 * 外部機器が遅れて鳴っていたのに合わせたもの。v1.9.21 で Start と同じブロックに頭の F8 を送るようにしたら
 * 逆に Sampler が遅れて聞こえるようになったので (ユーザー確認)、v1.9.22 で内部オフセットを 0 に戻した。
 * 【マイナス側】発音を前倒しすることはできない (トリガーが来てから数える遅延なので)。0 以下は即時に鳴らす。 */
#define DSM_TRIGDLY_BIAS_MS 0.f
/* 表示上の値 (-100〜+100ms)。中央が 0ms */
static float dsm_trigdly_shown_ms(float n) { return (sfx_clamp01(n) - 0.5f) * 200.f; }
/* 実際に遅らせる量 */
static float dsm_trigdly_ms(float n) { return dsm_trigdly_shown_ms(n) + DSM_TRIGDLY_BIAS_MS; }

static float dsm_rate_beats(const dsm_t *d) { return sfx_div_q(d->rate_n, sfx_triplet_on(d->triplet_n), 0); }

/* ロード時: Events 0 → 最大、Volume -inf → 0dB */
static const sfx_load_preset_t DSM_PRESET[] = {
    { "events", 0.0f, 1.0f },
    { "volume", 0.0f, 1.0f },
    { 0, 0, 0 }
};

/* ---- WAV 読み込み ---- */
static unsigned rd32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24); }
static unsigned rd16(const unsigned char *p) { return p[0] | (p[1] << 8); }

static int load_wav_into(const char *path, float **outL, float **outR, int *out_len);
static int load_wav(dsm_t *d, const char *path) {
    float *L, *R; int n;
    if (load_wav_into(path, &L, &R, &n) != 0) return -1;
    if (d->smp_owned) { free(d->smpL); free(d->smpR); }
    d->smpL = L; d->smpR = R; d->smp_len = n;
    d->smp_owned = 1;
    return 0;
}
static int load_wav_into(const char *path, float **outL, float **outR, int *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz < 44 || sz > 64 * 1024 * 1024) { fclose(f); return -1; }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); return -1; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return -1; }
    fclose(f);
    if (memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) { free(buf); return -1; }

    int fmt = 0, ch = 0, rate = 0, bits = 0;
    const unsigned char *data = 0; unsigned data_len = 0;
    unsigned pos = 12;
    while (pos + 8 <= (unsigned)sz) {
        const unsigned char *ck = buf + pos;
        unsigned len = rd32(ck + 4);
        if (memcmp(ck, "fmt ", 4) == 0 && len >= 16) {
            fmt = (int)rd16(ck + 8); ch = (int)rd16(ck + 10);
            rate = (int)rd32(ck + 12); bits = (int)rd16(ck + 22);
        } else if (memcmp(ck, "data", 4) == 0) {
            data = ck + 8; data_len = len;
            if (pos + 8 + data_len > (unsigned)sz) data_len = (unsigned)sz - pos - 8;
            break;
        }
        pos += 8 + len + (len & 1);
    }
    if (!data || ch < 1 || ch > 2 || rate <= 0) { free(buf); return -1; }
    int is_float = (fmt == 3);
    if (!(bits == 16 || bits == 24 || (bits == 32 && is_float))) { free(buf); return -1; }

    int bps = bits / 8;
    int frames = (int)(data_len / (unsigned)(bps * ch));
    if (frames < 1) { free(buf); return -1; }

    /* まず元レートの float ステレオへ */
    float *tL = (float *)malloc((size_t)frames * sizeof(float));
    float *tR = (float *)malloc((size_t)frames * sizeof(float));
    for (int i = 0; i < frames; i++) {
        float v[2] = { 0.f, 0.f };
        for (int c = 0; c < ch; c++) {
            const unsigned char *p = data + (size_t)(i * ch + c) * (size_t)bps;
            if (bits == 16) v[c] = (float)(short)rd16(p) / 32768.f;
            else if (bits == 24) { int s = (p[0] | (p[1] << 8) | (p[2] << 16)); if (s & 0x800000) s -= 0x1000000; v[c] = (float)s / 8388608.f; }
            else { float fv; memcpy(&fv, p, 4); v[c] = fv; }
        }
        tL[i] = v[0]; tR[i] = (ch == 2) ? v[1] : v[0];
    }
    free(buf);

    /* 44.1kHz へ線形補間でリサンプル */
    int olen = (rate == DS_TARGET_SR) ? frames : (int)((double)frames * DS_TARGET_SR / rate);
    float *oL = (float *)malloc((size_t)olen * sizeof(float));
    float *oR = (float *)malloc((size_t)olen * sizeof(float));
    for (int i = 0; i < olen; i++) {
        double sp = (double)i * rate / DS_TARGET_SR;
        int i0 = (int)sp; if (i0 >= frames - 1) i0 = frames - 1;
        int i1 = i0 + 1; if (i1 >= frames) i1 = frames - 1;
        float fr = (float)(sp - i0);
        oL[i] = tL[i0] + (tL[i1] - tL[i0]) * fr;
        oR[i] = tR[i0] + (tR[i1] - tR[i0]) * fr;
    }
    free(tL); free(tR);
    *outL = oL; *outR = oR; *out_len = olen;
    return 0;
}

static int name_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

/* フォルダを 1 階層たどる。names には「サンプルフォルダからの相対パス」を入れる
 * (例: "kicks/kick_01.wav")。表示側でスラッシュを見てネストを付ける。 */
static void scan_one(dsm_list_t *d, const char *base, const char *prefix, const char *rel, int depth) {
    char path[DS_NAME_LEN * 3 + 400];
    if (rel[0]) snprintf(path, sizeof(path), "%s/%s", base, rel);
    else        snprintf(path, sizeof(path), "%s", base);
    DIR *dir = opendir(path);
    if (!dir) return;
    struct dirent *e;
    while ((e = readdir(dir)) && d->n < DS_MAX_FILES) {
        const char *n = e->d_name;
        if (n[0] == '.') continue;
        size_t L = strlen(n);
        char sub[DS_NAME_LEN];
        if (rel[0]) {
            if (strlen(rel) + 1 + L >= DS_NAME_LEN) continue;
            snprintf(sub, sizeof(sub), "%s/%s", rel, n);
        } else {
            if (L >= DS_NAME_LEN) continue;
            snprintf(sub, sizeof(sub), "%s", n);
        }
        /* ディレクトリなら潜る (深さは 2 階層まで。際限なく潜らないように) */
        char full[DS_NAME_LEN * 4 + 400];
        snprintf(full, sizeof(full), "%s/%s", path, n);
        DIR *t = opendir(full);
        if (t) {
            closedir(t);
            if (depth < 2) scan_one(d, base, prefix, sub, depth + 1);
            continue;
        }
        if (L < 5) continue;
        const char *ext = n + L - 4;
        if (!(strcmp(ext, ".wav") == 0 || strcmp(ext, ".WAV") == 0)) continue;
        if (strlen(prefix) + strlen(sub) >= DS_NAME_LEN) continue;
        snprintf(d->names[d->n], DS_NAME_LEN, "%s%s", prefix, sub);
        d->n++;
    }
    closedir(dir);
}

/* 一覧を作る。bank → user → factory の順 (SPEC §8)。それぞれの中は相対パス順 (同じフォルダのファイルがまとまる)。
 * bank_samples_dir = そのバンクの samples フォルダ ("" / 0 = bank/ なし) */
static void scan_into(dsm_list_t *d, const char *bank_samples_dir) {
    d->valid = 0;
    d->n = 0;
    snprintf(d->bank, sizeof d->bank, "%s", bank_samples_dir ? bank_samples_dir : "");
    int from = 0;
    if (d->bank[0]) {
        scan_one(d, d->bank, DS_BANK_PREFIX, "", 0);
        if (d->n > from) qsort(d->names[from], (size_t)(d->n - from), DS_NAME_LEN, name_cmp);
        from = d->n;
    }
    scan_one(d, g_user_dir, DS_USER_PREFIX, "", 0);
    if (d->n > from) qsort(d->names[from], (size_t)(d->n - from), DS_NAME_LEN, name_cmp);
    from = d->n;
    char fdir[DS_NAME_LEN * 2 + 400];
    if (g_factory_dir[0]) snprintf(fdir, sizeof(fdir), "%s", g_factory_dir);
    else                  snprintf(fdir, sizeof(fdir), "%s/samples", sfx_module_dir());
    scan_one(d, fdir, DS_FACTORY_PREFIX, "", 0);
    if (d->n > from) qsort(d->names[from], (size_t)(d->n - from), DS_NAME_LEN, name_cmp);
    d->valid = 1;
}
static int list_find(const dsm_list_t *L, const char *name) {
    if (!name || !name[0]) return -1;
    for (int i = 0; i < L->n; i++) if (!strcmp(L->names[i], name)) return i;
    return -1;
}

/* ---- ホスト向け (subfx.h の sfx_smp_*) ---- */
void sfx_smp_scan(int ctx, const char *bank_samples_dir) {            /* UI スレッド */
    if (ctx < 0 || ctx > 2) return;
    scan_into(&g_list[ctx], bank_samples_dir);
    if (ctx == 0) g_gen++;
}
void sfx_smp_ctx_use(int ctx) { g_ui_ctx = (ctx >= 0 && ctx <= 2) ? ctx : 0; }   /* UI スレッド */
void sfx_smp_commit_next(void) {                                      /* オーディオスレッド: メモリコピーだけ */
    if (!g_list[1].valid) return;
    g_list[2] = g_list[0];
    g_list[0] = g_list[1];
    g_gen++;
}
int sfx_smp_key_in(int ctx, float norm, char *buf, int len) {
    const dsm_list_t *L = &g_list[(ctx >= 0 && ctx <= 2) ? ctx : 0];
    if (L->n <= 0) return 0;
    int i = (int)(sfx_clamp01(norm) * (L->n - 1) + 0.5f);
    if (i < 0) i = 0;
    if (i >= L->n) i = L->n - 1;
    snprintf(buf, (size_t)len, "%s", L->names[i]);
    return 1;
}
float sfx_smp_norm_in(int ctx, const char *name, int *found) {
    const dsm_list_t *L = &g_list[(ctx >= 0 && ctx <= 2) ? ctx : 0];
    int i = list_find(L, name);
    if (found) *found = (i >= 0);
    if (i < 0) return 0.f;                     /* 無ければ一覧の先頭 (bank → user → factory で最初にあるもの) */
    return L->n > 1 ? (float)i / (float)(L->n - 1) : 0.f;
}
int sfx_smp_count_in(int ctx) { return g_list[(ctx >= 0 && ctx <= 2) ? ctx : 0].n; }
/* "user/..." の名前 → 実際のファイルの場所。user/ でなければ 0 */
int sfx_smp_user_path(const char *name, char *buf, int len) {
    if (!name || strncmp(name, DS_USER_PREFIX, strlen(DS_USER_PREFIX))) return 0;
    snprintf(buf, (size_t)len, "%s/%s", g_user_dir, name + strlen(DS_USER_PREFIX));
    return 1;
}

int sfx_smp_factory_path(const char *name, char *buf, int len) {
    if (!name || strncmp(name, DS_FACTORY_PREFIX, strlen(DS_FACTORY_PREFIX))) return 0;
    dsm_full_path(name, buf, (size_t)len);
    return 1;
}

/* --- パッチへ名前で保存するための口 (v1.9.29)。見る一覧は sfx_smp_ctx_use() で選んだもの ---
 * まだ走査していなければ (ホストを通さない単体テストなど) その場で走査する */
static void list_ensure(dsm_list_t *L) { if (!L->valid) { scan_into(L, L->bank); if (L == &g_list[0]) g_gen++; } }
static int dsm_list_key(int param, float norm, char *buf, int len) {
    if (param != 0) return 0;
    list_ensure(&g_list[g_ui_ctx]);
    return sfx_smp_key_in(g_ui_ctx, norm, buf, len);
}
/* 名前 → 値。無ければ一覧の先頭 */
static float dsm_list_norm(int param, const char *name, int *found) {
    if (found) *found = 0;
    if (param != 0) return 0.f;
    list_ensure(&g_list[g_ui_ctx]);
    return sfx_smp_norm_in(g_ui_ctx, name, found);
}

/* テスト用: 置き場所を差し替える */
void dsm_set_dirs_test(const char *user_dir, const char *factory_dir) {
    snprintf(g_user_dir, sizeof(g_user_dir), "%s", user_dir ? user_dir : DS_USER_DIR);
    snprintf(g_factory_dir, sizeof(g_factory_dir), "%s", factory_dir ? factory_dir : "");
    for (int i = 0; i < 3; i++) g_list[i].valid = 0;
}

/* インスタンスの一覧を共有の一覧 (CUR) に合わせる。オーディオスレッドから (メモリコピーだけ)。
 * 一覧が変わったら、鳴らしている / 保留中のサンプルの番号を名前で引き直す */
static void dsm_sync(dsm_t *d) {
    if (d->gen == g_gen) return;
    const dsm_list_t *L = &g_list[0];
    memcpy(d->names, L->names, sizeof d->names);
    d->n_files = L->n;
    d->gen = g_gen;
    if (d->loaded_idx >= 0 || d->loaded_name[0]) d->loaded_idx = list_find(L, d->loaded_name);
    if (d->pend_idx >= 0) {
        d->pend_idx = list_find(L, d->pend_name);
        if (d->pend_idx < 0) { free(d->pendL); free(d->pendR); d->pendL = d->pendR = 0; }
    }
}

static int sample_index(const dsm_t *d) {
    if (d->n_files <= 0) return -1;
    int i = (int)(sfx_clamp01(d->sample_n) * (d->n_files - 1) + 0.5f);
    if (i < 0) i = 0;
    if (i >= d->n_files) i = d->n_files - 1;
    return i;
}
static void ensure_loaded(dsm_t *d) {
    dsm_sync(d);
    int i = sample_index(d);
    if (i < 0) return;
    if (i == d->loaded_idx && d->pend_idx < 0) return;
    if (i == d->pend_idx) return;               /* 既に保留中 */
    char path[DS_NAME_LEN + 512];   /* bank/ のサンプルはバンクのフォルダの下 (最長 400 文字) にあるので広めに取る (v1.10.0) */
    dsm_full_path(d->names[i], path, sizeof(path));
    if (d->loaded_idx < 0) {
        /* まだ何も鳴らしていない → 即時ロード */
        if (load_wav(d, path) == 0) { d->loaded_idx = i; snprintf(d->loaded_name, sizeof d->loaded_name, "%s", d->names[i]); }
        return;
    }
    if (i == d->loaded_idx) {                   /* 元に戻した → 保留を捨てる */
        free(d->pendL); free(d->pendR); d->pendL = d->pendR = 0; d->pend_idx = -1;
        return;
    }
    /* 鳴っている最中かもしれないので、保留に読み込んでトリガーまで待つ */
    float *L, *R; int n;
    if (load_wav_into(path, &L, &R, &n) == 0) {
        free(d->pendL); free(d->pendR);
        d->pendL = L; d->pendR = R; d->pend_len = n; d->pend_idx = i;
        snprintf(d->pend_name, sizeof d->pend_name, "%s", d->names[i]);
    }
}

/* トリガーの瞬間に保留中のサンプルへ入れ替える */
static void apply_pending(dsm_t *d) {
    if (d->pend_idx < 0) return;
    if (d->smp_owned) { free(d->smpL); free(d->smpR); }
    d->smpL = d->pendL; d->smpR = d->pendR; d->smp_len = d->pend_len;
    d->smp_owned = 1;
    d->loaded_idx = d->pend_idx;
    snprintf(d->loaded_name, sizeof d->loaded_name, "%s", d->pend_name);
    d->pendL = d->pendR = 0; d->pend_idx = -1;
}

/* ---- ユークリッド ---- */
static int steps_of(float n) { int i = (int)(sfx_clamp01(n) * 3.f + 0.5f); if (i > 3) i = 3; return DS_STEPS[i]; }
static int euclid_hit(int k, int n, int rot, int step) {
    /* Bresenham 式のユークリッド配置。**先頭 (i=0) に必ずヒットが来る**形にする。
     * E(4,16) = x...x...x...x... のように小節頭から均等に並ぶ。
     * floor((k*i)/n) が i の頭で増えた位置が hit。 */
    if (k <= 0) return 0;
    if (k >= n) return 1;
    int i = (step - rot) % n; if (i < 0) i += n;
    if (i == 0) return 1;
    int a = (k * i) / n, b = (k * (i - 1)) / n;
    return a != b;
}

static void *dsm_create(int sr) {
    dsm_t *d = (dsm_t *)calloc(1, sizeof(dsm_t));
    d->sr = sr; d->loaded_idx = -1; d->pend_idx = -1; d->play_pos = -1.0; d->last_step = -1;
    d->mode_n = P[1].def_norm;  d->pitch_n = P[2].def_norm; d->decay_n = P[3].def_norm;
    d->rate_n = P[4].def_norm;  d->steps_n = P[5].def_norm;  d->events_n = P[6].def_norm;
    d->rotate_n = P[7].def_norm; d->vol_n = P[8].def_norm;
    d->trigdly_n = P[9].def_norm; d->triplet_n = P[10].def_norm;   /* v1.9.24: 未設定だと -100ms 扱いだった (ホスト経由では毎ブロック上書きされるので実害なし) */
    d->bpm = 120.f;
    /* 一覧は共有 (CUR) を写す (v1.10.0 Phase 5。以前はインスタンスを作るたびに走査していた)。
     * ホストを通さない単体テストなどでまだ走査していなければ、ここで走査する */
    list_ensure(&g_list[0]);
    d->gen = 0;
    ensure_loaded(d);
    return d;
}
static void dsm_destroy(void *s) {
    dsm_t *d = (dsm_t *)s; if (!d) return;
    if (d->smp_owned) { free(d->smpL); free(d->smpR); }
    free(d->pendL); free(d->pendR); free(d);
}
static void dsm_reset(void *s) { dsm_t *d = (dsm_t *)s; d->play_pos = -1.0; d->seq_pos = 0.0; d->last_step = -1; }
static void dsm_release(void *s) { ((dsm_t *)s)->gate = 0; }
static void dsm_set_tempo(void *s, float bpm) { ((dsm_t *)s)->bpm = bpm; }
static void dsm_set_swing(void *s, float sw) { ((dsm_t *)s)->swing = sw; }
static void dsm_set_phase(void *s, double pos16, int running) {
    dsm_t *d = (dsm_t *)s;
    d->host_pos16 = pos16;
    d->host_running = running;
}
double dsm_swing_pos_test(double pos, float swing);

/* スウィングをかけた位置を返す。
 * 2 分割したうちの「裏」を後ろへずらす = ハネる。
 * pos は 0..1 で、1 周期のどこにいるか。 */
static double dsm_swing_pos(double pos, float swing) {
    if (swing <= 0.5f) return pos;
    double s = (double)swing;          /* 0.5 〜 0.75 */
    if (pos < s) return pos * 0.5 / s;                 /* 表拍: 前半を引き伸ばす */
    return 0.5 + (pos - s) * 0.5 / (1.0 - s);          /* 裏拍: 後半を詰める */
}
/* テスト用カウンタ (定義は下) */
static long g_dsm_fires;
static double g_dsm_last_fire, g_dsm_now;

static void dsm_set_seq_trig(void *s, int from_seq) { ((dsm_t *)s)->seq_trig = from_seq ? 1 : 0; }

/* Euclid の k 番目のトリガー (ゲートの頭から数えたステップ) が当たりか */
static int dsm_euclid_k_hit(const dsm_t *d, long k) {
    int steps = steps_of(d->steps_n);
    int events = (int)(sfx_clamp01(d->events_n) * steps + 0.5f);
    int rot = (int)(sfx_clamp01(d->rotate_n) * 16.f + 0.5f);
    int st = (int)(k % steps);
    return euclid_hit(events, steps, rot, st);
}

/* 先読み発音 (v1.9.25)。ホストがシーケンスのゲートの頭の |Seq Trig Dly| ms 前に呼ぶ。
 * v1.9.47: リズムの頭は「次のステップの境目」(= ゲートの頭) にする */
static void dsm_prefire(void *s) {
    dsm_t *d = (dsm_t *)s;
    if (!d->smpL || d->smp_len < 2) return;
    int mode = dsm_mode_of(d->mode_n);
    int fire = 1;
    if (mode != DSM_MODE_ONESHOT) {
        sfx_rhy_start(&d->rhy, d->host_pos16, d->host_running, d->host_running);
        if (mode == DSM_MODE_EUCLID) fire = dsm_euclid_k_hit(d, 0);
    }
    if (fire) {
        apply_pending(d);
        d->play_pos = 0.0;
        g_dsm_fires++; g_dsm_last_fire = g_dsm_now;
    }
    d->pend_n = 0;
    d->prefired = 1;
    d->pf_age = 0.0;
}

static void dsm_set_gate(void *s, int on) {
    dsm_t *d = (dsm_t *)s;
    if (on && !d->gate && d->prefired) {
        /* 先読みで頭の 1 発は鳴らし済み (dsm_prefire)。リズムの時計もそこで始めている */
        d->prefired = 0;
    } else if (on && !d->gate) {
        apply_pending(d);                      /* シーケンサー側のトリガーでも反映 */
        int mode = dsm_mode_of(d->mode_n);
        /* v1.9.47: Roll / Euclid はこの瞬間を頭 (k = 0) として数える (走行中も)。
         * 1Shot / Roll は押した瞬間に 1 発目を鳴らし、Euclid は頭のステップが当たりなら鳴らす。
         * Seq Trig Delay がかかっていれば、そのぶん遅らせる (dsm_fire)。 */
        sfx_rhy_start(&d->rhy, d->host_pos16, d->host_running, 0);
        if (mode != DSM_MODE_EUCLID || dsm_euclid_k_hit(d, 0)) dsm_fire(d);
    }
    if (!on) d->pend_n = 0;      /* 離したら予約は捨てる */
    d->gate = on ? 1 : 0;
}

/* Mode によって使う Morph パラメータが変わる。
 *   1Shot  … Pitch / Decay / Volume
 *   Roll   … Pitch / Decay / Rate / Volume
 *   Euclid … Pitch / Decay / Steps / Events / Rotate / Volume
 * Common (Sample / Mode) は常に表示する。 */
/* 離散的な選択肢を持つパラメータ。1 ノッチ = 1 段にする */
static int dsm_step_count(void *s, int param) {
    dsm_t *d = (dsm_t *)s;
    switch (param) {
        case 0: return d->n_files;      /* Sample */
        case 1: return 3;               /* Mode */
        case 4: return sfx_div_count(sfx_triplet_on(d->triplet_n), 0);   /* Rate (Triplet で段数が変わる) */
        case 10: return 2;              /* Triplet */
        case 5: return 4;               /* Steps */
        default: return 0;
    }
}

static int dsm_param_visible(void *s, int idx) {
    dsm_t *d = (dsm_t *)s;
    int mode = dsm_mode_of(d->mode_n);
    switch (idx) {
        case 0: case 1: case 9: return 1;      /* Sample / Mode / Seq Trig Dly (Common) */
        case 2: case 3: case 8: return 1;      /* Pitch / Decay / Volume */
        case 4: case 10: return mode == DSM_MODE_ROLL;  /* Rate / Triplet */
        case 5: case 6: case 7: return mode == DSM_MODE_EUCLID;  /* Steps / Events / Rotate */
        default: return 1;
    }
}
static void dsm_set_param(void *s, int i, float n) {
    dsm_t *d = (dsm_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: d->sample_n = n; ensure_loaded(d); break;   /* UIスレッドから呼ばれる */
        case 1: d->mode_n = n; break;
        case 2: d->pitch_n = n; break;
        case 3: d->decay_n = n; break;
        case 4: d->rate_n = n; break;
        case 5: d->steps_n = n; break;
        case 6: d->events_n = n; break;
        case 7: d->rotate_n = n; break;
        case 8: d->vol_n = n; break;
        case 9: d->trigdly_n = n; break;
        case 10: d->triplet_n = n; break;
        default: break;
    }
}
static float pitch_ratio(float n) { return 0.125f * powf(64.f, sfx_clamp01(n)); }  /* 0.125x〜8x (対数) */

/* 発音を「いま」または「Seq Trig Delay ぶん後」に予約する。
 * 早める向き (マイナス) は未来を先取りできないので、その場で鳴らす
 * (リズムの基準を前へ動かすのは Rotate や Swing の役目)。 */
/* テスト用: 実際に鳴らした回数と、最後に鳴らしたサンプル時刻 */
static long g_dsm_fires = 0;
static double g_dsm_last_fire = 0;
static double g_dsm_now = 0;
long   dsm_trig_count_test(void) { return g_dsm_fires; }
/* テスト用: ダミーのファイル名一覧を入れる (一覧表示の確認用) */
void dsm_install_test_files(void *self, int n) {
    dsm_t *d = (dsm_t *)self;
    if (n > DS_MAX_FILES) n = DS_MAX_FILES;
    d->n_files = n;
    for (int i = 0; i < n; i++) snprintf(d->names[i], DS_NAME_LEN, "sample_%02d.wav", i + 1);
}
/* テスト用: WAV が無い環境でもトリガーを測れるよう、ダミーの波形を入れる */
void dsm_install_test_sample(void *self, float *buf, int len) {
    dsm_t *d = (dsm_t *)self;
    /* 実ファイルを読み込み済みなら、そのバッファは解放してから差し替える
     * (テスト用のダミーは呼び側が持つので free しない = owned で区別) */
    if (d->smp_owned) { free(d->smpL); if (d->smpR != d->smpL) free(d->smpR); }
    d->smpL = buf; d->smpR = buf; d->smp_len = len;
    d->smp_owned = 0;
}
double dsm_last_fire_test(void)  { return g_dsm_last_fire; }
void   dsm_reset_trig_test(void) { g_dsm_fires = 0; g_dsm_last_fire = 0; g_dsm_now = 0; }

static void dsm_fire(dsm_t *d) {
    float ms = d->seq_trig ? dsm_trigdly_ms(d->trigdly_n) : 0.f;   /* 手動は遅らせない (v1.9.26) */
    if (ms <= 0.f) {
        apply_pending(d);
        d->play_pos = 0.0;
        g_dsm_fires++; g_dsm_last_fire = g_dsm_now;
        return;
    }
    int at = (int)(ms * 0.001f * d->sr);
    if (d->pend_n < 8) d->pend_at[d->pend_n++] = at;
}

/* 予約を 1 サンプルぶん進め、来たものを鳴らす。
 * ブロック単位だと最大 3ms ずれるので、サンプル単位で見る。 */
static void dsm_tick_pending(dsm_t *d) {
    int w = 0;
    for (int i = 0; i < d->pend_n; i++) {
        int at = d->pend_at[i] - 1;
        if (at <= 0) { apply_pending(d); d->play_pos = 0.0; g_dsm_fires++; g_dsm_last_fire = g_dsm_now; }
        else d->pend_at[w++] = at;
    }
    d->pend_n = w;
}

static void dsm_process(void *s, float *L, float *R, int frames) {
    dsm_t *d = (dsm_t *)s;
    if (!d->smpL || d->smp_len < 2) return;
    const float sr = (float)d->sr;
    float bpm = d->bpm > 20.f ? d->bpm : 120.f;
    double bar_samples = 4.0 * 60.0 / bpm * sr;
    int steps = steps_of(d->steps_n);
    int events = (int)(sfx_clamp01(d->events_n) * steps + 0.5f);
    int rot = (int)(sfx_clamp01(d->rotate_n) * 16.f + 0.5f);
    float ratio = pitch_ratio(d->pitch_n);
    float vol = sfx_clamp01(d->vol_n);
    float gain = (vol <= 0.001f) ? 0.f : powf(vol, 1.5f);
    /* Decay: 再生する長さ = 全長 × Decay。末尾5msをフェード */
    double play_len = (double)d->smp_len * (0.02 + 0.98 * sfx_clamp01(d->decay_n));
    double fade = 0.005 * sr;

    int mode = dsm_mode_of(d->mode_n);
    double lead16 = d->seq_trig ? sfx_trig_lead16(dsm_trigdly_ms(d->trigdly_n), bpm) : 0.0;   /* 手動は先読みしない */
    double samples16 = 60.0 / bpm / 4.0 * sr;      /* 16 分 1 つのサンプル数 (停止中の時計) */
    (void)bar_samples;

    if (d->prefired) {                     /* 先読みしたのにゲートが来なかった (停止した等) */
        d->pf_age += (double)frames;
        if (d->pf_age > 0.25 * sr) d->prefired = 0;
    }
    for (int n = 0; n < frames; n++) {
        g_dsm_now += 1.0;
        /* Seq Trig Delay で予約された発音を、時刻が来たら鳴らす */
        if (d->pend_n) dsm_tick_pending(d);

        if (d->gate) {
            /* --- 発音タイミングの判定 ---
             * 走行中はシーケンサの位相 (host_pos16) に従う。自分で時間を数えると、
             * 同じ BPM でも位相が合わず、長く鳴らすほどズレが開く。
             * 停止中 (パッドで鳴らすとき) だけ自前の累積器を使う。 */
            if (mode != DSM_MODE_ONESHOT) {
                /* v1.9.47: ゲートの頭から数える時計 (sfx_rhy_t)。走行中はシーケンサの位置 + スイング (トリガーの位置で決まる)、
                 * 停止中は自前で数えてスイングなし。1 単位 = Roll なら Rate、Euclid なら 1 ステップ (16 / Steps の 16 分)。
                 * Seq Trig Dly がマイナスなら、シーケンスのトリガーのときだけ先読みする */
                double per16 = (mode == DSM_MODE_ROLL) ? (double)dsm_rate_beats(d) * 4.0 : 16.0 / (double)steps;
                long k = sfx_rhy_tick(&d->rhy, d->host_pos16, d->host_running, per16, lead16, d->swing, 1, samples16);
                if (k >= 0) {
                    int fire = 1;
                    if (mode == DSM_MODE_EUCLID) fire = euclid_hit(events, steps, rot, (int)(k % steps));
                    if (fire) dsm_fire(d);
                }
            }
        }
        if (d->play_pos >= 0.0) {
            int i0 = (int)d->play_pos;
            if (i0 >= d->smp_len - 1 || d->play_pos >= play_len) { d->play_pos = -1.0; continue; }
            int i1 = i0 + 1;
            float fr = (float)(d->play_pos - i0);
            float vL = d->smpL[i0] + (d->smpL[i1] - d->smpL[i0]) * fr;
            float vR = d->smpR[i0] + (d->smpR[i1] - d->smpR[i0]) * fr;
            double rem = play_len - d->play_pos;
            float env = (rem < fade) ? (float)(rem / fade) : 1.f;
            /* 【重要】頭にも短いフェードを入れる (1ms)。
             * サンプルの先頭が 0 でない素材 (無音をトリミングしたものなど) では、
             * 発音の瞬間にその値へ 1 サンプルで飛んでプツッと鳴る。
             * 入力音があるとき、パンチインで特に目立った。 */
            if (d->play_pos < DSM_ATTACK) {
                float a = (float)(d->play_pos / DSM_ATTACK);
                env *= a;
            }
            L[n] += vL * env * gain;
            R[n] += vR * env * gain;
            d->play_pos += ratio;
        }
    }
}

static void short_name(const char *file, char *out, int len) {
    /* .wav を落とし、10文字を超えたら「先頭5文字 + ".." + 末尾3文字」にする。
     * 置き場所の "user/" / "factory/" は外す (v1.9.29。付けたままだと 10 文字の半分を食う) */
    if (!strncmp(file, DS_USER_PREFIX, strlen(DS_USER_PREFIX))) file += strlen(DS_USER_PREFIX);
    else if (!strncmp(file, DS_FACTORY_PREFIX, strlen(DS_FACTORY_PREFIX))) file += strlen(DS_FACTORY_PREFIX);
    char base[DS_NAME_LEN]; snprintf(base, sizeof(base), "%s", file);
    size_t L = strlen(base);
    if (L > 4 && (strcmp(base + L - 4, ".wav") == 0 || strcmp(base + L - 4, ".WAV") == 0)) base[L - 4] = 0;
    L = strlen(base);
    if (L <= 10) snprintf(out, (size_t)len, "%s", base);
    else snprintf(out, (size_t)len, "%.5s..%s", base, base + L - 3);
}

/* Sample (param 0) の一覧。ファイル名は .wav を落として 21 文字に収める */
static int dsm_list_count(void *s, int param, int *cur) {
    dsm_t *d = (dsm_t *)s;
    if (param != 0) return 0;
    if (cur) *cur = sample_index(d);
    return d->n_files;
}

static void fit_name(const char *src, int width, char *buf, int len);

/* i 番目のファイルが、直前と違うフォルダに入っているか
 * (= その行の前にフォルダ名の見出しを出すべきか)。無ければ 0。 */
static int dsm_list_header(void *s, int param, int i, char *buf, int len) {
    dsm_t *d = (dsm_t *)s;
    if (param != 0 || i < 0 || i >= d->n_files) return 0;
    const char *cur = strrchr(d->names[i], '/');
    if (!cur) return 0;                       /* 直下のファイル */
    size_t clen = (size_t)(cur - d->names[i]);
    if (i > 0) {
        const char *prev = strrchr(d->names[i - 1], '/');
        if (prev && (size_t)(prev - d->names[i - 1]) == clen &&
            strncmp(d->names[i], d->names[i - 1], clen) == 0) return 0;   /* 同じフォルダ */
    }
    char folder[DS_NAME_LEN];
    if (clen >= sizeof(folder)) clen = sizeof(folder) - 1;
    memcpy(folder, d->names[i], clen); folder[clen] = 0;
    /* v1.9.28: 置き場所が分かるよう、"user/snare" のようにフォルダの道筋ごと出す
     * (以前は末尾のフォルダ名だけだった)。末尾の "/" はホストが付けるので、ここでは付けない
     * (v1.9.29 まで両方で付けて "user/snare//" になっていた) */
    fit_name(folder, 20, buf, len);
    return 1;
}
/* 画面に収まらない名前を「先頭..末尾5文字」に縮める。
 * 末尾を必ず残すのは、連番や種別が末尾に付くファイルが多いため。 */
static void fit_name(const char *src, int width, char *buf, int len) {
    size_t L = strlen(src);
    if ((int)L <= width) { snprintf(buf, (size_t)len, "%s", src); return; }
    int head = width - 2 - 5;                 /* ".." と末尾 5 文字を除いた残り */
    if (head < 1) head = 1;
    snprintf(buf, (size_t)len, "%.*s..%s", head, src, src + L - 5);
}

static void dsm_list_name(void *s, int param, int i, char *buf, int len) {
    dsm_t *d = (dsm_t *)s;
    if (param != 0 || i < 0 || i >= d->n_files) { if (len > 0) buf[0] = 0; return; }
    char rel[DS_NAME_LEN]; snprintf(rel, sizeof(rel), "%s", d->names[i]);
    size_t L = strlen(rel);
    if (L > 4 && (strcmp(rel + L - 4, ".wav") == 0 || strcmp(rel + L - 4, ".WAV") == 0)) rel[L - 4] = 0;
    /* フォルダの中なら 1 文字ぶん右へずらす (ネスト表示)。
     * 画面は 21 文字なので、ずらしたぶん名前に使える幅は減る。 */
    const char *slash = strrchr(rel, '/');
    if (slash) {
        char fit[32];
        fit_name(slash + 1, 20, fit, sizeof fit);
        snprintf(buf, (size_t)len, " %s", fit);
    } else {
        char fit[32];
        fit_name(rel, 21, fit, sizeof fit);
        snprintf(buf, (size_t)len, "%s", fit);
    }
}

static void dsm_format(void *s, int i, float n, char *buf, int len) {
    dsm_t *d = (dsm_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: {
            if (!d || d->n_files <= 0) { snprintf(buf, (size_t)len, "(none)"); break; }
            int idx = (int)(n * (d->n_files - 1) + 0.5f); if (idx >= d->n_files) idx = d->n_files - 1;
            short_name(d->names[idx], buf, len);
            break;
        }
        case 1: {
            static const char *MN[3] = { "1Shot", "Roll", "Euclid" };
            snprintf(buf, (size_t)len, "%s", MN[dsm_mode_of(n)]);
            break;
        }
        case 2: {
            float r = pitch_ratio(n);
            /* 0.125x のような細かい値は3桁、それ以外は2桁 */
            if (r < 0.2f) snprintf(buf, (size_t)len, "%.3fx", r);
            else snprintf(buf, (size_t)len, "%.2fx", r);
            break;
        }
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 4: snprintf(buf, (size_t)len, "%s", sfx_div_name(n, d && sfx_triplet_on(d->triplet_n), 0)); break;
        case 10: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); break;
        case 5: snprintf(buf, (size_t)len, "%d", steps_of(n)); break;
        case 6: { int st = d ? steps_of(d->steps_n) : 16; snprintf(buf, (size_t)len, "%d", (int)(n * st + 0.5f)); break; }
        case 7: snprintf(buf, (size_t)len, "%d", (int)(n * 16.f + 0.5f)); break;
        case 9: snprintf(buf, (size_t)len, "%+.0fms", (double)dsm_trigdly_shown_ms(n)); break;
        case 8: if (n <= 0.001f) snprintf(buf, (size_t)len, "-inf");
                else snprintf(buf, (size_t)len, "%.1fdB", 20.f * log10f(powf(n, 1.5f)));
                break;
        default: buf[0] = 0; break;
    }
}

const subfx_class_t subfx_euclidsampler = {
    .id = "euclidsampler", .name = "Sampler",
    .n_params = 11, .params = P,
    .create = dsm_create, .destroy = dsm_destroy,
    .set_param = dsm_set_param, .set_tempo = dsm_set_tempo,
    .process = dsm_process, .reset = dsm_reset,
    .format_value = dsm_format,
    .release = dsm_release,
    .prefire = dsm_prefire,
    .list_key = dsm_list_key,
    .list_norm = dsm_list_norm,
    .set_seq_trig = dsm_set_seq_trig,
    .load_preset = DSM_PRESET,
    .set_gate = dsm_set_gate,
    .set_swing = dsm_set_swing,
    .set_phase = dsm_set_phase,
    .param_visible = dsm_param_visible,
    .list_count = dsm_list_count,
    .list_name = dsm_list_name,
    .list_header = dsm_list_header,
    .step_count = dsm_step_count,
    .category = SFX_CAT_OSC,
};

/* テスト用に公開する (実機では使わない) */
double dsm_swing_pos_test(double pos, float swing) { return dsm_swing_pos(pos, swing); }
