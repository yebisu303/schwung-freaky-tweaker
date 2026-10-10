/* octaver.h — サブバンド分割 + 位相倍化 / 半減 によるオクターブ変換 (±1 オクターブ専用)
 *
 * PitchShifter の Mode = Tight A が、Pitch がちょうど ±1200ct のときだけ使う。
 * 詳細は octaver.c の先頭を参照。
 */
#ifndef FXM_OCTAVER_H
#define FXM_OCTAVER_H

#define OCT_MAX_BANDS 96     /* 4 の倍数 (ベクトル化のため) */
#define OCT_ORDER     4      /* ガンマトーンの次数 (複素 1 次フィルタの段数) */

/* 向きごとのフィルタバンク (係数)。上げと下げで帯域幅が違うので別々に持つ */
typedef struct {
    int   n;                                      /* 帯域数 */
    float pr[OCT_MAX_BANDS], pi[OCT_MAX_BANDS];   /* 極 r*e^{jw} */
    float g[OCT_MAX_BANDS];                       /* 入力ゲイン */
    float cr[OCT_MAX_BANDS], ci[OCT_MAX_BANDS];   /* 帯域間の位相合わせの回転 (下げ方向のみ。上げは 1+0j) */
    float out_gain;
} oct_bank_t;

typedef struct {
    oct_bank_t up, dn;
    /* フィルタの状態 [ch][段][band] */
    float zr[2][OCT_ORDER][OCT_MAX_BANDS], zi[2][OCT_ORDER][OCT_MAX_BANDS];
    /* 下げ方向: 位相半減の符号 */
    float wr[2][OCT_MAX_BANDS], wi[2][OCT_MAX_BANDS];   /* 前サンプルの半角 (時間方向の符号込み、回転前) */
    float sgn[2][OCT_MAX_BANDS];                        /* 帯域間の整合のための符号 (-1..1 を滑らかに移動) */
    float sgn_t[2][OCT_MAX_BANDS];                      /* 同 目標 (+1 / -1) */
    float coh[2][OCT_MAX_BANDS];                        /* 隣の帯域との整合度 (平滑) */
    float pw[2][OCT_MAX_BANDS];                         /* 同 比較用のパワー (平滑) */
    int   cool[2][OCT_MAX_BANDS];                       /* 反転後の待ち (判定の回数) */
    float yr[2][OCT_MAX_BANDS], yi[2][OCT_MAX_BANDS];   /* 今サンプルの帯域出力 (複素、符号込み) */
    int   tick;
    float sr, a_coh, a_sgn; int cool_n;
} oct_t;

void oct_init(oct_t *o, float sr);
void oct_reset(oct_t *o);
/* dir: +1 = 1 オクターブ上, -1 = 1 オクターブ下。inL/inR → outL/outR (1 サンプル) */
void oct_step(oct_t *o, int dir, float inL, float inR, float *outL, float *outR);
/* テスト用: 下げ方向で帯域の符号を反転した回数 */
long oct_flip_count_test(void);

/* テスト用: 埋め込み値を使わず、その場で較正した出力ゲイン (v1.9.10) */
void oct_calibrated_gains(float sr, float *up, float *dn);

#endif
