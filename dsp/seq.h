/* seq.h — ステップシーケンサ
 *
 * 16ステップ x 16シーケンス。各ステップに「どのパッチを有効化するか」を仕込む。
 * ステップに何も入っていない区間は素通し(外部入力/Move本体の音がそのまま出る)。
 *
 * ・GATE LENGTH: 1ステップ押下で長さ1。A押しながらBで A..B へ伸長(循環あり)。
 * ・SWING: 偶数番目の16分を後ろへずらす (50% = ストレート 〜 75%)。
 * ・クロック: 外部MIDIクロック優先、無ければ Ableton Link / 内部BPM。
 * ・保存: <バンクのフォルダ>/sequences/NN.txt に 1シーケンス1ファイル (v1.10.0〜。bank.h)。
 *   パッチと同じくテキスト形式で、他の人と個別に共有できる。
 */
#ifndef FXM_SEQ_H
#define FXM_SEQ_H

#include <stdint.h>

#define SEQ_STEPS 16
#define SEQ_COUNT 16
#define SEQ_MAGIC 0x53514131u   /* "SQA1" */

typedef struct {
    int8_t patch;     /* -1 = 空 / 0..31 = 有効化するパッチ */
    uint8_t len;      /* ゲート長 (ステップ数, 1..16) */
    /* FX Amount のオートメーション。Rec を押しながらノブを回すと記録される。
     * -1 = 記録なし (そのステップでは Amount を動かさない)。
     * 0..1000 = 記録された位置 (0.0〜1.0 を 1000 倍した整数)。 */
    int16_t amount;   /* ノブ 8 (K8) の記録。v1.9.41 までは唯一の FX Amount だった */
    /* v1.9.42: ノブアサイン (Knob Assign) で K5〜K7 も FX Amount に使えるようになったので、
     * それぞれのノブの記録 (K5 / K6 / K7)。意味は amount と同じ (-1 = 記録なし) */
    int16_t xamt[3];
    /* v1.9.49: パラメータロック (STEP を押さえてノブ)。**ゲートの頭のステップにだけ持つ** (ユーザー指定)。
     * [0..3] = K5〜K8。-1 = ロックなし、0..1000 = 値。ゲートが鳴っている間 (頭から最後まで) その値を保ち、
     * ゲートが終わるとロック前の値 (ノブ / オートメーション) に戻る。ゲートを伸ばせばロックも伸びる。
     * オートメーション (amount / xamt) とは別のデータ */
    int16_t lock[4];
} seq_step_t;
#define SEQ_AMOUNT_NONE (-1)
/* ノブ (4..7 = K5..K8) の記録の場所 */
static inline int16_t *seq_lane(seq_step_t *s, int knob) { return knob >= 7 ? &s->amount : &s->xamt[knob - 4]; }
static inline int seq_step_has_amt(const seq_step_t *s) {
    return s->amount >= 0 || s->xamt[0] >= 0 || s->xamt[1] >= 0 || s->xamt[2] >= 0;
}
static inline void seq_step_clear_amt(seq_step_t *s) {
    s->amount = SEQ_AMOUNT_NONE; s->xamt[0] = s->xamt[1] = s->xamt[2] = SEQ_AMOUNT_NONE;
}
static inline int seq_step_has_lock(const seq_step_t *s) {
    return s->lock[0] >= 0 || s->lock[1] >= 0 || s->lock[2] >= 0 || s->lock[3] >= 0;
}
static inline void seq_step_clear_lock(seq_step_t *s) {
    s->lock[0] = s->lock[1] = s->lock[2] = s->lock[3] = SEQ_AMOUNT_NONE;
}

typedef struct {
    seq_step_t steps[SEQ_STEPS];
} seq_pattern_t;

typedef struct {
    seq_pattern_t pat[SEQ_COUNT];
    char dir[512];           /* <bank_dir>/sequences */
    char legacy_path[512];   /* <bank_dir>/sequences.dat */
    int readonly;            /* 1 = 読み取り専用 (Factory バンク)。seq_store_save は何も書かずに 0 を返す (v1.10.0) */
} seq_store_t;

/* bank_dir = バンクのフォルダ (その下の sequences/ を使う) */
void seq_store_init(seq_store_t *s, const char *bank_dir);
/* 中身 (pat[]) はそのままに、保存先だけを別のバンクのフォルダへ向ける (v1.10.0) */
void seq_store_set_dir(seq_store_t *s, const char *bank_dir);
int  seq_store_load(seq_store_t *s);
int  seq_store_save(const seq_store_t *s);

/* パターンが1つでも仕込まれているか (LED表示用) */
int seq_pattern_used(const seq_pattern_t *p);

/* step から始まるゲートを消す。伸長分も含めて消える。 */
void seq_clear_gate(seq_pattern_t *p, int step);

/* from..to (循環) にゲートを設定する */
void seq_set_gate(seq_pattern_t *p, int from, int to, int patch);

/* step を含むゲートの先頭ステップ。-1 = ゲート無し */
int seq_gate_head_of(const seq_pattern_t *p, int step);

/* step が先頭ならゲートごと削除、伸長部分ならそこから後ろを切り落とす */
void seq_trim_gate_at(seq_pattern_t *p, int step);

/* 指定ステップ位置で有効になっているパッチを返す。-1 = 無し。
 * 伸長されたゲートの途中も対象になる。 */
int seq_patch_at(const seq_pattern_t *p, int step);

#endif
