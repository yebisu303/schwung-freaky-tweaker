/* blur.h — Lo-Fi Codec の Blur 用の短い窓の位相スミア (v1.10.0 試作)
 *
 * pvoc (窓 2048) を比 1.0 で通す従来の Blur は、窓 + ホップ = 2560 サンプル (58ms) 遅れた。
 * Blur はピッチを変えない (比 1.0) ので、伸縮と読み戻しは要らない。窓を短くした専用の STFT にして遅れを縮める。
 * 位相の扱い (ピーク検出 → 真の周波数で位相を進める → 乱数でずらす → peak locking) は pvoc.c と同じ。
 *
 * レイテンシ = 窓の長さ - 1 サンプル (256 で 5.8ms、512 で 11.6ms @ 44.1k)。ホップ = 窓 / 4。
 * 確保は無し (全て構造体の中)。pvoc.c は Shimmer / PitchShifter が使うので触らない。
 */
#ifndef FXM_BLUR_H
#define FXM_BLUR_H

#define BLUR_NMAX   512
#define BLUR_BMAX   (BLUR_NMAX / 2 + 1)

typedef struct {
    int n, hop;                    /* 窓の長さ (2 のべき、64..BLUR_NMAX) とホップ (n / 4) */
    float smear;                   /* 0 = 無し。1 で位相のずれ ±π。pvoc_set_smear と同じ尺度 (上限 4) */
    unsigned rng;
    float win[BLUR_NMAX];
    float in[BLUR_NMAX];           /* 入力の輪 (直近 n サンプル) */
    float ola[BLUR_NMAX];          /* 出力の重ね合わせの輪 */
    int   w;                       /* in / ola の書き込み位置 (0..n-1) */
    int   fill;                    /* 次のフレームまでの残りサンプル数の数え上げ (0..hop-1) */
    long  count;                   /* reset からの入力サンプル数 (n に達するまでフレームを作らない) */
    float last_phase[BLUR_BMAX];
    float sum_phase[BLUR_BMAX];
} blur_t;

void blur_init(blur_t *b, int n);
void blur_reset(blur_t *b);
void blur_set_smear(blur_t *b, float smear);
void blur_process(blur_t *b, const float *in, float *out, int frames);
int  blur_latency(const blur_t *b);     /* サンプル数 */

#endif
