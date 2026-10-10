/* looper.h — Looper (FX ではなく本体の固定機能)
 *
 * Loop ボタンで録音を始め、Loop Length ぶん溜まったらループ再生へ移る。
 * 録音中は原音を素通しする。原音とのバランスは Patch Mode 画面の K1。
 *
 * FX の行とは独立していて、パッチやシーケンスの切り替えに影響されない。
 * (Insert FX として作ったが、シーケンス再生との噛み合わせが悪かったため
 *  v1.1 で本体機能へ移した)
 */
#ifndef FXM_LOOPER_H
#define FXM_LOOPER_H

#include "tstretch.h"

#define LOOPER_MODE_REPITCH 0
#define LOOPER_MODE_STRETCH 1
/* 録音バッファの長さ。8bar を BPM 60 で収められる 32 秒。 */
#define LOOPER_MAX_SEC 32.0

typedef struct {
    int sr;
    float *bufL, *bufR;
    int buflen;
    int loop_len;
    int rec_pos;
    int recording;      /* 録音中 */
    int have_loop;      /* ループが録れている */
    int armed;          /* 走行中: 次にシーケンスが頭へ戻ったら録音を始める */
    double play_pos;

    /* 設定 (Looper Settings 画面) */
    float len_n;        /* 1 / 2 / 4 / 8 bar */
    float mode_n;       /* Repitch / Time Stretch (実際に使う値) */
    float mode_pending; /* 変更の予約。1周の区切りで mode_n へ移す */
    int   mode_dirty;   /* 予約があるか */
    float fade_n;       /* 継ぎ目のクロスフェード */
    /* 演奏中に動かす値 */
    float mix;          /* 0 = 原音のみ / 1 = ループのみ */

    float bpm, rec_bpm;
    int   rec_bars;     /* 実際に録音したときの小節数 (設定を後で変えても変わらない) */
    tstretch_t ts;      /* L/R をまとめて扱う (左右の位相を揃えるため) */
    float *stL, *stR;
} looper_t;

int  looper_init(looper_t *l, int sr);
void looper_free(looper_t *l);
void looper_set_tempo(looper_t *l, float bpm);
/* Loop ボタン。走行中は arm するだけで、頭に戻った時に録音が始まる。 */
void looper_trigger(looper_t *l, int seq_running);
/* シーケンスが頭へ戻った (arm 済みならここで録音開始) */
void looper_on_seq_start(looper_t *l);
/* 録音済みのループを消す */
void looper_clear(looper_t *l);
/* 状態: 0 = 未録音 / 1 = 録音中 / 2 = 録音済み */
int  looper_state(const looper_t *l);
void looper_process(looper_t *l, float *L, float *R, int frames);

int  looper_bars(float n);
int  looper_mode_of(float n);

#endif
