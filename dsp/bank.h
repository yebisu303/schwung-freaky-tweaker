/* bank.h — Patch Bank のストレージ層 (v1.10.0 / Phase 1)
 *
 * パッチ 32 個 + シーケンス 16 パターンを「バンク」というフォルダ単位で持つ。
 *
 *   Factory (モジュール同梱 / 読み取り専用)
 *     <module_dir>/banks/Factory/<BankName>/{patches,sequences,samples}
 *   User (ユーザーデータ)
 *     /data/UserData/UserLibrary_base/Schwung/FreakyTweaker/banks/User/<BankName>/...
 *
 * バンクのフォルダの中身は従来の <module_dir> 直下と同じ形 (patches/NN.txt, sequences/NN.txt) なので、
 * fxm_store_init() / seq_store_init() にはバンクのパスをそのまま渡せばよい。
 *
 * 【重要】モジュールは Factory 配下へ実行時に一切書き込まない (SPEC §1)。
 * ここにある関数が書き込むのは User 配下だけ。
 * ファイル I/O を伴うので、どの関数もオーディオスレッドから呼ばないこと。
 */
#ifndef FXM_BANK_H
#define FXM_BANK_H

#define FXM_BANK_MAX       64     /* 一覧に出す最大数 (Factory + User の合計) */
#define FXM_BANK_NAME_LEN  64     /* フォルダ名の最大長 + 1。これ以上長い名前のフォルダは一覧に出さない */
#define FXM_BANK_DIR_LEN   480    /* バンクのパスの最大長 + 1 (store の dir[512] に "/sequences" を足して収まる長さ) */

#define FXM_BANK_NONE     (-1)
#define FXM_BANK_FACTORY   0
#define FXM_BANK_USER      1

#define FXM_BANK_SEED_SRC  "Factory01"   /* 初回シード元 = Factory/Factory01 */

typedef struct {
    int  root;                        /* FXM_BANK_FACTORY / FXM_BANK_USER */
    char name[FXM_BANK_NAME_LEN];
} fxm_bank_ref_t;

typedef struct {
    int n;
    fxm_bank_ref_t b[FXM_BANK_MAX];   /* Factory (名前順) → User (名前順) */
} fxm_bank_list_t;

typedef struct {
    char factory[448];                /* <module_dir>/banks/Factory */
    char user[448];                   /* .../FreakyTweaker/banks/User */
} fxm_bank_roots_t;

void fxm_bank_roots_init(fxm_bank_roots_t *r, const char *module_dir);
const char *fxm_bank_root_name(int root);                    /* "Factory" / "User" */

/* バンクのフォルダのパス。0 = ok、-1 = 名前が不正 / 長すぎる */
int fxm_bank_dir(const fxm_bank_roots_t *r, int root, const char *name, char *buf, int len);

/* dir がバンクか = dir/patches の中にパッチ txt が 1 つでもある (01.txt でなくてよい。SPEC §1) */
int fxm_bank_is_bank(const char *dir);
int fxm_bank_exists(const fxm_bank_roots_t *r, int root, const char *name);

/* 一覧 (最大 FXM_BANK_MAX)。Factory を先、User を後に、それぞれ名前順 (Sampler の一覧と同じ strcmp 順) */
void fxm_bank_scan(const fxm_bank_roots_t *r, fxm_bank_list_t *out);

/* "User/MyBank" ⇄ ref。parse は 0 = ok、-1 = 形式が違う */
int  fxm_bank_parse_ref(const char *s, fxm_bank_ref_t *out);
void fxm_bank_format_ref(const fxm_bank_ref_t *ref, char *buf, int len);

/* path を親ごと作る (mkdir -p)。0 = ok */
int fxm_bank_mkdir_p(const char *path);

/* フォルダごとコピーする ("." で始まる名前は写さない)。戻り値 = 写したファイル数、-1 = 失敗 */
int fxm_bank_copy_tree(const char *src, const char *dst);

/* 初回シード (SPEC §2): Factory/Factory01 を User/User<YYYYMMDD> としてコピーする。
 *   同名があれば -2, -3 …。年が 2020 未満 (時計が壊れている) なら User001 形式の連番。
 * 戻り値: 0 = コピーした / 1 = Factory01 が無いので空のフォルダ (patches/) だけ作った (呼び出し側が既定のパッチを書く)
 *         -1 = User のフォルダを作れない */
int fxm_bank_seed(const fxm_bank_roots_t *r, fxm_bank_ref_t *out);

/* 起動時にどのバンクを開くかを決める (SPEC §2)。recorded = settings.txt の `bank` の値 ("" = 記録なし)。 */
#define FXM_BANK_BOOT_RECORDED     0   /* 記録どおり */
#define FXM_BANK_BOOT_FIRST_USER   1   /* 記録が無い / 消えている → User の先頭 */
#define FXM_BANK_BOOT_SEEDED       2   /* User が空 → 初回シード */
#define FXM_BANK_BOOT_SEEDED_EMPTY 3   /* 同上。ただし Factory01 が無く、空のバンクを作った */
#define FXM_BANK_BOOT_FACTORY_RO   4   /* User を作れない → Factory01 を読み取り専用で */
#define FXM_BANK_BOOT_NONE        (-1) /* 何も開けない (メモリ上の既定パッチで動かす。保存しない) */
int fxm_bank_boot_resolve(const fxm_bank_roots_t *r, const char *recorded, fxm_bank_ref_t *out);

/* ---- Phase 3: File 配下の動作 (Load / Save / Rename / Delete) が使う部品 ---- */

/* バンク名として使えるか (命名画面の規則、SPEC §6): 1〜20 文字 / 前後が空白でない / 先頭が "." でない /
 * 禁止文字 / \ : * ? " < > | と制御文字を含まない */
#define FXM_BANK_NAME_MAX 20
int fxm_bank_name_valid(const char *name);
/* 前後の空白を落として out へ (out は FXM_BANK_NAME_LEN 以上)。戻り値 = fxm_bank_name_valid(out) */
int fxm_bank_name_trim(const char *in, char *out);

/* User の下に、name と大文字小文字を無視して同じ名前のフォルダ / ファイルがあるか。
 * あれば 1 を返し、actual (FXM_BANK_NAME_LEN 以上、0 可) に実際の名前を入れる */
int fxm_bank_user_find_ci(const fxm_bank_roots_t *r, const char *name, char *actual);

/* フォルダごと消す (隠しファイルも含めて全部)。0 = ok (もともと無い場合も 0) */
int fxm_bank_remove_tree(const char *dir);
/* User バンクを消す。0 = ok */
int fxm_bank_user_delete(const fxm_bank_roots_t *r, const char *name);
/* User バンクの名前を変える。行き先に (大文字小文字を無視して) 同名の別のフォルダがあれば、先に消す (= 上書き)。0 = ok */
int fxm_bank_user_rename(const fxm_bank_roots_t *r, const char *from, const char *to);
/* src のバンクを User/<name> としてコピーする。同名があれば先に消す (= 上書き)。0 = ok */
int fxm_bank_copy_to_user(const fxm_bank_roots_t *r, const char *src_dir, const char *name);

/* ファイルを 1 つコピーする (行き先のフォルダが無ければ親ごと作る。既にあれば上書き)。0 = ok (Phase 5: サンプルの取り込み) */
int fxm_bank_copy_file(const char *src, const char *dst);

/* ---- テスト用 ---- */
void fxm_bank_set_user_root_test(const char *path);   /* 0 / "" = 実機のパスへ戻す */
void fxm_bank_set_time_test(long t);                   /* 0 = 本物の時計 */

#endif
