/* patches.h — パッチの永続化 (キー名ベースのテキスト形式)
 *
 * <module_dir>/patches/NN.txt に 1パッチ1ファイルで保存する。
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
    char dir[512];           /* <module_dir>/patches */
    char legacy_path[512];   /* <module_dir>/patches.dat */
} fxm_store_t;

void fxm_store_init(fxm_store_t *s, const char *module_dir);
int  fxm_store_load(fxm_store_t *s);              /* 0 ok, -1 no file/bad */
int  fxm_store_save(const fxm_store_t *s);        /* 全パッチ */
int  fxm_store_save_one(const fxm_store_t *s, int idx);

/* ディレクトリ作成 (無ければ作る)。0 = ok */
int fxm_mkdir(const char *path);

#endif
