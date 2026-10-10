/* tstretch.h — SOLA (Synchronized Overlap-Add) タイムストレッチ
 *
 * danigb/timestretch (MIT) の方式に倣う。
 * 位相ボコーダより単純で、音楽素材では明らかに素直な音になる
 * (位相ボコーダは比が 1.0 から少しでも外れると位相の食い違いが目立った)。
 *
 * 考え方: 入力を「シーケンス長」ずつ切り出し、出力へ等間隔に並べる。
 * 切り出す間隔だけを比に応じて変えるので、出力側の長さが伸縮する。
 * 継ぎ目は overlap ぶんクロスフェードして繋ぐ。
 *
 * Looper では「録音済みバッファをリングとして読む」ため、
 * この実装は読み出し位置を自前で持ち、ブロック単位で出力を作る。
 */
#ifndef FXM_TSTRETCH_H
#define FXM_TSTRETCH_H

#define TS_SEQ_MS      100.f  /* シーケンス長 (danigb と同じ 100ms) */
#define TS_OVERLAP_MS   20.f  /* 継ぎ目のクロスフェード (同 20ms) */
/* 継ぎ目を探す窓 (15ms)。danigb の README にある seekWindow に相当する。
 * この範囲で「前のシーケンスの続きと最も似ている位置」を探して繋ぐと、
 * 波形の位相が揃って濁りが激減する。これが無いと 440Hz の純音でも
 * 全体の -20dB まで倍音が乗った。 */
#define TS_SEEK_MS      15.f

typedef struct {
    int   sr;
    int   seq, overlap, seek; /* サンプル数 */
    float *outbuf, *outbufR;  /* 生成済みの出力を溜めるリング (L/R) */
    int   outlen, outw, outr; /* 書き込み/読み出し位置 */
    double read_pos;          /* 入力 (ループバッファ) の読み出し位置 */
    double prev_tail;         /* 前のシーケンスの末尾の続き (重ねる相手) */
    int   prime;              /* 最初のシーケンスを書いたか */
} tstretch_t;

int  ts_init(tstretch_t *t, int sr);
void ts_free(tstretch_t *t);
void ts_reset(tstretch_t *t, double read_pos);

/* ループバッファ (loop_len でラップ) から読み、比 ratio で伸縮した音を frames ぶん出す。
 * ratio > 1 は「速く読む」= 出力が詰まる。1.0 で素通し。
 *
 * 【重要】L/R をまとめて扱う。継ぎ目を探す相関も両チャンネルの合計で取るので、
 * 左右が必ず同じ位置から切り出され、位相がずれない。
 * (チャンネルごとに別インスタンスにしていた v1.1 では、BPM を大きく動かすと
 *  左右が別々の継ぎ目を選んで位相がずれた) */
void ts_process(tstretch_t *t, const float *loopL, const float *loopR, int loop_len,
                double ratio, float *outL, float *outR, int frames);

#endif
