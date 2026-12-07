/* patches.h — パッチの永続化 (キー名ベースのテキスト形式)
 *
 * <バンクのフォルダ>/patches/NN.txt に 1パッチ1ファイルで保存する
 * (v1.10.0〜。バンクのフォルダは bank.h。それ以前は <module_dir> 直下だった)。
 * 値はスロット番号ではなく**パラメータのkey**で書くため、
 * パラメータの並びを変えても、表示名を変えても、値は正しく追従する。
 * 旧 patches.dat があれば初回に読み込んで自動移行する。
 *
 * 自動保存タイミング: 編集モード解除時 / パッチ切替時 / destroy時。
 */
#ifndef FXM_PATCHES_H
#define FXM_PATCHES_H

#include "mapping.h"

#define FXM_PATCH_MAGIC 0x46584D31u /* "FXM1" (旧バイナリ形式の判定用) */

typedef struct {
    fxm_patch_t patches[FXM_N_PATCHES];
    char dir[512];           /* <bank_dir>/patches */
    char legacy_path[512];   /* <bank_dir>/patches.dat */
    /* 1 = 読み取り専用 (Factory バンク)。保存の関数は何も書かずに 0 を返す (v1.10.0)。
     * モジュールは Factory 配下へ実行時に一切書き込まない (SPEC §1)。fxm_store_init が 0 に戻す */
    int readonly;
} fxm_store_t;

/* bank_dir = バンクのフォルダ (その下の patches/ を使う) */
void fxm_store_init(fxm_store_t *s, const char *bank_dir);
/* 中身 (patches[]) はそのままに、保存先だけを別のバンクのフォルダへ向ける (Save to New / Rename。v1.10.0) */
void fxm_store_set_dir(fxm_store_t *s, const char *bank_dir);
int  fxm_store_load(fxm_store_t *s);              /* 0 ok, -1 no file/bad */
int  fxm_store_save(const fxm_store_t *s);        /* 全パッチ */
int  fxm_store_save_one(const fxm_store_t *s, int idx);

/* ディレクトリ作成 (無ければ作る)。0 = ok */
int fxm_mkdir(const char *path);

#endif
