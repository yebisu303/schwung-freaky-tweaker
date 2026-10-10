/* autobpm.h — 入力音から BPM を自動検出する
 *
 * 【方式】(v1.2 で全面的に作り直した)
 *   1. オンセット検出: 帯域を分けて包絡の「増加分」を合計する
 *      (spectral flux の簡易版)。全帯域を見るので、キックだけでなく
 *      スネアやハットの立ち上がりも拾える。
 *      前の実装は 150-300Hz のバンドパスだけで、その帯域にキックが
 *      無い曲では何も検出できなかった。
 *   2. しきい値は Effective Gate と同じ考え方で、**長期の移動平均に対する
 *      相対値**にする。音量や曲の密度が変わっても同じように効く。
 *      固定しきい値だと、静かな曲では無反応・大きい曲では誤検出だらけになった。
 *   3. テンポの決定は**自己相関**。オンセットの強さを時系列 (10ms 刻み) に
 *      並べ、各テンポ候補でどれだけ当てはまるかを採点して最大のものを採る。
 *      間隔を1つずつ見て平均する方式は、1発の誤検出で崩れて安定しなかった。
 *
 * 【安定性】
 *   採点は直近 8 秒ぶんの履歴に対して行い、1 秒ごとに更新する。
 *   さらに、同じ答えが 3 回続いたときだけ表示を更新する
 *   (安定重視。反応は数秒遅れるが、値がふらつかない)。
 */
#ifndef FXM_AUTOBPM_H
#define FXM_AUTOBPM_H

/* テンポの探索範囲 */
#define AB_BPM_MIN 98.f
#define AB_BPM_MAX 195.f

/* オンセット波形の刻み (10ms) と保持する長さ (8秒) */
#define AB_HOP_MS  10
#define AB_HIST_SEC 8
#define AB_HIST    (AB_HIST_SEC * 1000 / AB_HOP_MS)   /* 800 点 */

/* 帯域数 (簡易 spectral flux 用) */
#define AB_BANDS   6

typedef struct {
    int sr;

    /* 帯域ごとの包絡と、その前回値 */
    float lp[AB_BANDS][2];     /* 各帯域のローパス 2 段 */
    float env[AB_BANDS];       /* 包絡 */
    float prev[AB_BANDS];      /* 前フレームの包絡 (増加分を取るため) */

    /* オンセットの蓄積 (1 ホップぶん) */
    float acc;                 /* このホップで溜めた flux */
    float acc_t;               /* flux × ホップ内の位置 の合計 (重心を出すため) */
    int   acc_n;
    int   hop_samples;

    /* オンセット波形の履歴 (リング) */
    float hist[AB_HIST];
    float hist_raw[AB_HIST];   /* 同じ時刻の「長期平均で割る前」のオンセット強度。山の位置の精密化に使う (v1.9.19) */
    float hist_c[AB_HIST];     /* そのホップの中でオンセットの強さが集まっている位置 (重心、0..1)。10ms より細かい時刻用 */
    int   hist_w;              /* 書き込み位置 */
    int   hist_n;              /* 溜まった点数 */

    /* 長期平均 (しきい値の基準。Effective Gate と同じ考え方) */
    float longterm;

    /* 判定 */
    double now;                /* 経過サンプル */
    double next_eval;          /* 次に採点する時刻 */
    float  cand;               /* 直近の採点で出たテンポ */
    int    cand_hits;          /* 同じ答えが続いた回数 */
    float  cand_recent[3];     /* 続いた答え (丸める前) の直近 3 回。平均して表示する (v1.9.19) */
    float  bpm;                /* 確定 BPM (0 = まだ無し) */
    int    confident;
} fxm_autobpm_t;

void  fxm_autobpm_init(fxm_autobpm_t *a, int sample_rate);
void  fxm_autobpm_reset(fxm_autobpm_t *a);
void  fxm_autobpm_process(fxm_autobpm_t *a, const float *L, const float *R, int frames);
float fxm_autobpm_get(const fxm_autobpm_t *a);

#endif
