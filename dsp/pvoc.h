/* pvoc.h — 位相ボコーダ方式のピッチシフト核
 *
 * 文献 (Zhang 2018 / Laroche & Dolson 1999) に基づく。
 *   1. 解析: Hann 窓 (75% overlap) で STFT
 *   2. 位相処理: 各ビンの真の周波数を隣接フレームの位相差から推定し、
 *      合成ホップに合わせて位相を進める。ピーク検出して影響範囲ごとに
 *      同じ回転角を適用 (peak locking) することで縦方向の位相を保つ
 *   3. 合成: IFFT → 窓 → OLA。TSM 比 = Rs/Ra
 *   4. リサンプル: 伸ばした信号を元の長さへ戻す (= ピッチが上がる)
 *
 * FFT サイズ 2048 (文献: 1024 以上が必要、2048 で良好)。
 * 自前の radix-2 FFT を使う (外部ライブラリなし)。
 *
 * レイテンシは FFT サイズ相当 (約 46ms @ 44.1k)。
 */
#ifndef FXM_PVOC_H
#define FXM_PVOC_H

#define PV_N      2048
#define PV_HOP    (PV_N / 4)       /* 合成ホップ Rs (75% overlap) */
#define PV_BINS   (PV_N / 2 + 1)

typedef struct {
    int sr;
    double ratio;                  /* ピッチ比 (1.0 = 無変化) */
    double read_rate;              /* 読み戻し速度 (0 = ratio に従う) */
    /* 位相スミア (0 = 無し 〜 1 = 最大)。合成位相にランダムなずれを足して
     * ビン同士の位相関係を崩す。ピッチは変えずに濁りだけを出せる
     * (Lo-Fi Codec の Blur 用。v1.8.2)。 */
    float smear;
    unsigned smear_rng;

    /* 入力 FIFO (解析用) / 出力 OLA バッファ */
    float in_fifo[PV_N];
    int   in_count;
    float ola[PV_N * 2];
    int   ola_read;
    /* 解析ホップの端数を蓄積 (ratio が非整数のとき) */
    double ana_pos;                /* 解析フレームの位置 (サンプル、小数) */
    float *hist; int hist_len, hist_w;   /* 入力履歴 (解析フレームの切り出し元) */

    /* 位相状態 */
    float last_phase[PV_BINS];     /* 前フレームの解析位相 */
    float sum_phase[PV_BINS];      /* 合成位相の累積 */

    /* リサンプル用: 伸縮後ストリームから読む位置 */
    float *stretch; int stretch_len, stretch_w;
    double read_pos;

    float win[PV_N];
    int   primed;
} pvoc_t;

int  pvoc_init(pvoc_t *p, int sr);
void pvoc_free(pvoc_t *p);
void pvoc_reset(pvoc_t *p);
void pvoc_set_ratio(pvoc_t *p, double ratio);
/* 読み戻しの速度を ratio と別に指定する。
 * 既定は ratio と同じ = 元の長さに戻る代わりにピッチが変わる (Shimmer / Looper の用途)。
 * 1.0 にすると**ピッチは変わらず**、時間伸縮による位相の崩れだけが残る
 * (Lo-Fi Codec の Blur はこちらを使う)。 */
void pvoc_set_read_rate(pvoc_t *p, double rate);
void pvoc_set_smear(pvoc_t *p, float smear);
void pvoc_process(pvoc_t *p, const float *in, float *out, int frames);

#endif
