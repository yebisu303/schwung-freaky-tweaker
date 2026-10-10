/* fdn.h — 8次 FDN (Feedback Delay Network) リバーブ
 *
 * 文献 (Zhang, "Shimmer Audio Effect: A Harmonic Reverberator", CCRMA 2018) と
 * J.O.Smith の FDN Reverberation に基づく。
 * 8本の遅延線を Hadamard 行列 (無損失) で交差結合し、各線に減衰用ローパスを置く。
 *
 * v0.70 で「シルキー」な質感のために3点を追加:
 *   A. 遅延線のモジュレーション … 各線を独立した LFO でわずかに揺らし、
 *      固定長の共鳴が積み重なる金属感 (リング) を消す
 *   B. 入力拡散 (Diffusion) … FDN に入れる前にオールパス4段で密度を上げ、
 *      初期の粗さを消す (Dattorro のプレートリバーブと同じ手法)
 *   E. ステレオ出力 … 8本を左右で異なる重みで足し、広がりを出す
 */
#ifndef FXM_FDN_H
#define FXM_FDN_H

#define FDN_N     8
#define FDN_DIFF  4          /* 入力拡散のオールパス段数 */

typedef struct {
    int sr;
    float *line[FDN_N];
    int    len[FDN_N];       /* 確保長 (モジュレーションぶんの余裕込み) */
    float  base[FDN_N];      /* 名目遅延 (サンプル) */
    int    widx[FDN_N];
    float  lp[FDN_N];
    float  t60, damp, scale;

    /* A: モジュレーション */
    float  mod_ph[FDN_N];
    float  mod_rate[FDN_N];  /* Hz */
    float  mod_depth;        /* サンプル */

    /* B: 入力拡散 */
    float *ap[FDN_DIFF];
    int    ap_len[FDN_DIFF];
    int    ap_idx[FDN_DIFF];
    float  ap_g;
} fdn_t;

int  fdn_init(fdn_t *f, int sr, float scale);
void fdn_free(fdn_t *f);
void fdn_reset(fdn_t *f);
void fdn_set(fdn_t *f, float t60_sec, float damp01);
/* in: モノ入力, outL/outR: ステレオ出力 */
void fdn_process(fdn_t *f, const float *in, float *outL, float *outR, int frames);

#endif
