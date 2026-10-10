/* subfx_tapestop.c — テープストップ (insertタイプ)
 *
 * Trigger が閾値を超えると再生速度を 1.0 → 0.0 へ落としていき、最終的に停止する。
 * Trigger を戻すと同じ時間をかけて 1.0 へ戻る(スピンアップ)。
 * 速度低下に伴ってピッチも下がる = 実際のテープストップと同じ挙動。
 *
 * Params (エンコーダ1..6):
 *   0 in_gain    入力ゲイン
 *   1 speed      Stop Speed: sync OFF = 10..20000ms (log) / ON = 1/32..8bar
 *   2 sync       OFF/ON
 *   3 trigger    0..1 (0.5超で停止動作を開始)。FX Amountにマッピングして使う
 *   4 curve      Linear ↔ Exponential (減速カーブ)
 *   5 out_gain   出力ゲイン (norm 0.5 = 0dB, 1.0 = 約+6dB)
 *   6 rel_echo   Release Echo On/Off (Common、既定 Off。v1.9.32)
 *
 * Release Echo (v1.9.32、ユーザー仕様):
 *   Tape Stop が効き始めた瞬間 (Trigger が STOP になった / STOP のままパンチインした) に、
 *   止まっていく音 (この FX の出力 = ピッチが下がる音) を 1/8D (BPM 基準、Triplet に関係なく固定) のディレイで繰り返す。
 *   フィードバック 0.35、wet は発動時に 0.30 (10ms で立ち上がり) → 時定数 0.6 秒で減衰し、0.001 未満で 0
 *   (v1.9.31 までホストが全 FX に掛けていた遷移ディレイと同じ値)。
 *   Trigger が RUN の間は鳴らさない (RUN に戻したら 10ms で消す)。パッドを離して解除すると、他の Insert と同じく一緒に止まる。
 *   ディレイへは発動中だけ書き込むので、発動前の音 (止める前の普通の音) は繰り返さない。
 *
 * 実装:
 *   書き込みは常に等速。読み出しポインタを rate 倍で進めることで可変速再生を行う。
 *   rate < 1 の間、読み出しは書き込みから遅れていく(遅延が蓄積する)。
 *   その最大量は概ね stop_time/2 なので、長いStop Speedではバッファ長で頭打ちになる。
 *   バッファは TS_BUF_SEC 秒。これを超える分は最古の内容が失われる。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

/* StopSpd 20秒 + Expカーブでも足りる長さ。蓄積する遅延は線形で T/2、
 * Expカーブで最大 0.7T 程度。入力はLine In(int16)なのでバッファもint16で持つ
 * (品質劣化なし・メモリ半減): 15s * 44100 * 2ch * 2B ≒ 2.6MB / インスタンス */
#define TS_BUF_SEC 15.0f
#define TS_MIN_MS 10.0f
#define TS_MAX_MS 20000.0f
#define TS_RESYNC_MS 30.0f   /* 復帰時に遅延を解消するクロスフェード長 */

typedef struct {
    int sr;
    int16_t *bufL, *bufR;
    int buflen;
    int widx;          /* 書き込み位置 (常に等速) */
    const sfx_history_t *hist;   /* 共有入力履歴 (あれば自前バッファは使わない) */
    double lag;        /* 書き込みから読み出しが遅れている量 (サンプル)
                        * 循環インデックスの差分で持つと巻き戻りで破綻するため、
                        * 明示的な非負の値として積算する (v0.16で修正) */
    float rate;        /* 現在の再生速度 0..1 */
    float in_n, speed_n, sync_n, trig_n, curve_n, out_n;
    float bpm;
    int engaged;       /* trigger が閾値を超えている */
    /* 復帰時の再同期: rate が 1 に戻っても lag は残るため、短いクロスフェードで
     * 遅延ゼロの位置へ戻す。これが無いと停止のたびに遅延が蓄積し、
     * 2回目以降の動作が破綻する (v0.17)。バッファのクリアだとクリックが出る。 */
    int   resync;
    float resync_pos;
    int   released;      /* release された (次の process で reset_pending へ移す) */
    int   reset_pending; /* 次に engage されたとき演奏状態を初期化する */
    float gate;        /* 完全停止時のフェード (ノイズ防止) */
    /* Release Echo (v1.9.32) */
    float echo_n;      /* Common: 0.5 以上で On */
    float *eL, *eR;    /* ディレイ (最長 = 20 BPM の 1/8D) */
    int   elen, ewidx;
    float ewet, ewet_cur;
    int   efire;       /* 次の process で発動する */
} ts_t;

#define TS_ECHO_FB   0.35f
#define TS_ECHO_WET  0.30f
#define TS_ECHO_MIN_BPM 20.f

static const sfx_param_desc_t P[] = {
    { "speed",    "StopSpeed", "ms", 10.f, 20000.f, 0.45f, 1 },
    { "sync",     "Sync",    "",   0.f,  1.f,     0.f,   0, 0, 1 },   /* Common (v1.8.12: Morph から移動) */
    { "trigger",  "Trigger", "",   0.f,  1.f,     0.f,   0 },
    { "curve",    "Curve",   "",   0.f,  1.f,     0.f,   0, 0, 1 },   /* Common (v1.9.34、ユーザー指示)。旧パッチの Morph 値は開始値 */
    { "out_gain", "OutGain", "dB", 0.f,  2.f,     0.5f,  0 },
    { "rel_echo", "Release Echo", "", 0.f, 1.f,   0.f,   0, 0, 1 },   /* Common (v1.9.32) */
};

static float stop_ms(const ts_t *t) {
    if (t->sync_n >= 0.5f) {
        float quarters = sfx_division_quarters[sfx_division_index(t->speed_n)];
        float bpm = (t->bpm > 20.f) ? t->bpm : 120.f;
        float ms = quarters * (60000.f / bpm);
        return (ms > TS_MAX_MS) ? TS_MAX_MS : ms;
    }
    /* 10..20000ms を対数で */
    return TS_MIN_MS * powf(TS_MAX_MS / TS_MIN_MS, sfx_clamp01(t->speed_n));
}

static void *ts_create(int sr) {
    ts_t *t = (ts_t *)calloc(1, sizeof(ts_t));
    t->sr = sr;
    t->buflen = (int)(TS_BUF_SEC * sr);
    t->bufL = (int16_t *)calloc((size_t)t->buflen, sizeof(int16_t));
    t->bufR = (int16_t *)calloc((size_t)t->buflen, sizeof(int16_t));
    t->speed_n = P[0].def_norm; t->sync_n = P[1].def_norm;
    t->trig_n = P[2].def_norm; t->curve_n = P[3].def_norm;
    t->out_n = P[4].def_norm;
    t->rate = 1.f;
    t->gate = 1.f;
    t->bpm = 120.f;
    t->lag = 0.0;
    t->elen = (int)(0.75f * 60.f / TS_ECHO_MIN_BPM * (float)sr) + 2;
    t->eL = (float *)calloc((size_t)t->elen, sizeof(float));
    t->eR = (float *)calloc((size_t)t->elen, sizeof(float));
    return t;
}

static void ts_destroy(void *s) {
    ts_t *t = (ts_t *)s;
    if (!t) return;
    free(t->bufL); free(t->bufR); free(t->eL); free(t->eR); free(t);
}

static void ts_set_param(void *s, int i, float n) {
    ts_t *t = (ts_t *)s; n = sfx_clamp01(n);
    switch (i) {
        /* 4 = out_gain はホストが消費 */
        case 0: t->speed_n = n; break;
        case 1: t->sync_n = n; break;
        case 2: {
            /* 1.0 に達したときだけ停止動作を開始する (v0.18)。
             * 0.5 閾値だとFX Amountの中間位置で意図せず作動してしまう。 */
            int now_engaged = (n >= 0.999f);
            /* STOP→RUN の復帰後、rate が 1 に戻った時点で lag をクロスフェードで
             * 解消する (ts_process 側)。ここでは再STOP時に状態を戻すだけ。 */
            if (!t->engaged && now_engaged) {
                t->resync = 0; t->resync_pos = 0.f;
                /* 【毎回リセット】トリガーのたびに遅延をゼロへ戻し、常に同じ
                 * StopSpeed で頭から減速させる。以前は resync が戻りきる前に
                 * 次のトリガーが来ると lag が残り、連打するほど深く下がった。
                 * 捨てた遅延ぶんの飛びは gate の短いフェードで隠す。 */
                t->lag = 0.0;
                t->rate = 1.f;
                /* 【重要】gate は必ず 1 へ戻す。
                 * 前回の停止で 0 (完全に無音) まで下がったまま次のトリガーを
                 * 迎えると、減速もせずいきなり無音になる。
                 * keeps_history=1 なのでパッチ切替で reset が呼ばれず、
                 * release も通らない経路 (シーケンサーの切替、パッドの重ね押し) が
                 * あるため、ここで無条件に戻す。 */
                t->gate = 1.f;
                t->released = 0;
                t->efire = 1;              /* Release Echo: 止まり始めた瞬間 */
            }
            t->trig_n = n;
            t->engaged = now_engaged;
            break;
        }
        case 3: t->curve_n = n; break;
        case 5: t->echo_n = n; break;
        default: break;
    }
}

static void ts_set_tempo(void *s, float bpm) { ((ts_t *)s)->bpm = bpm; }

static void ts_reset(void *s) {
    ts_t *t = (ts_t *)s;
    memset(t->bufL, 0, (size_t)t->buflen * sizeof(int16_t));
    memset(t->bufR, 0, (size_t)t->buflen * sizeof(int16_t));
    t->widx = 0;
    t->lag = 0.0;
    t->rate = 1.f;
    t->gate = 1.f;
    t->resync = 0;
    t->resync_pos = 0.f;
    t->resync = 0;
    t->resync_pos = 0.f;
}

static inline float ts_tap(const int16_t *buf, int len, double pos) {
    while (pos < 0) pos += len;
    while (pos >= len) pos -= len;
    int i0 = (int)pos;
    int i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = (float)(pos - i0);
    const float k = 1.f / 32768.f;
    float a = buf[i0] * k, b = buf[i1] * k;
    return a + (b - a) * fr;
}
static inline float ts_tap_h(const sfx_history_t *h, const float *hb, const int16_t *buf, int len, double pos) {
    if (h) {
        while (pos < 0) pos += h->len;
        while (pos >= h->len) pos -= h->len;
        int i0 = (int)pos; int i1 = i0 + 1; if (i1 >= h->len) i1 = 0;
        float fr = (float)(pos - i0);
        return hb[i0] + (hb[i1] - hb[i0]) * fr;
    }
    return ts_tap(buf, len, pos);
}

static inline int16_t ts_clip16(float v) {
    if (v >= 1.f) return 32767;
    if (v <= -1.f) return -32768;
    return (int16_t)(v * 32767.f);
}

/* カーブ係数 k(r)。curve=0 で一定(線形)、curve=1 で低速側ほど緩やか */
static inline float ts_curve_k(float curve, float r) {
    return (1.f - curve) + curve * (0.15f + 0.85f * r);
}

/* 停止までの総時間を StopSpd どおりにするための正規化係数。
 *   T = ∫0..1 dr / (step * k(r))  なので step = N / T_samples,
 *   N = ∫0..1 dr/k(r) = -ln(1 - 0.85c) / (0.85c)   (c=0 のとき 1)
 * これを掛けないと、Expカーブ時に停止まで約2.2倍の時間がかかってしまう。 */
static float ts_curve_norm(float c) {
    float b = 0.85f * c;
    if (b < 1e-4f) return 1.f;
    return -logf(1.f - b) / b;
}

static void ts_set_history(void *s, const sfx_history_t *h) {
    ts_t *t = (ts_t *)s; t->hist = h; if (h) t->buflen = h->len;
}
static void ts_process(void *s, float *L, float *R, int frames) {
    ts_t *t = (ts_t *)s;
    /* release されていたら、次に鳴らすときは頭から始める。
     * 【重要】以前は「trigger の立ち上がり」でしかリセットしていなかったが、
     * シーケンサーでゲートが続く間は trigger が 1 のままなので立ち上がりが起きず、
     * 前回の減速途中の rate/lag を引き継いでしまっていた
     * (他の FX へ行って戻ってきてもピッチダウンが続き、最後は停止したまま固定される)。
     * release から最初の process で戻すことで、経路に依らず頭から始まる。 */
    /* release されたら、次に音を出すときは頭から始める。
     * 【重要】trigger の立ち上がりを待ってはいけない。
     * パッチ切替 (シーケンサーで別の FX へ移って戻る) では trigger が 1 のまま
     * 保持されるので立ち上がりが起きず、前回の減速途中の rate/lag を
     * 引き継いでしまう (ピッチダウンが累積し、最後は停止したまま固定される)。
     * 出力が飛ばないよう、リセットは「次に process が呼ばれた最初のサンプル」で行い、
     * 解除の瞬間には何もしない (ホストのバイパスフェードに任せる)。 */
    if (t->released) {
        t->released = 0;
        t->reset_pending = 1;
        t->ewet = 0.f; t->ewet_cur = 0.f; t->efire = 0;   /* 解除で Release Echo も止める (出力はホストがバイパス済み) */
    }
    if (t->reset_pending && t->engaged) {
        t->reset_pending = 0;
        t->rate = 1.f; t->lag = 0.0; t->gate = 1.f;
        t->resync = 0; t->resync_pos = 0.f;
        t->efire = 1;                  /* STOP のままパンチインした = 止まり始めた瞬間 */
    }
    /* Release Echo の発動 (On のときだけ)。鳴っていないところからの発動ではディレイを空にする
     * (前回の残りを繰り返さない)。消すのは今の BPM で使う長さだけ */
    float bpm_e = (t->bpm > TS_ECHO_MIN_BPM) ? t->bpm : TS_ECHO_MIN_BPM;
    int edly = (int)(0.75f * 60.f / bpm_e * (float)t->sr + 0.5f);
    if (edly > t->elen - 1) edly = t->elen - 1;
    if (edly < 1) edly = 1;
    if (t->efire) {
        t->efire = 0;
        if (t->echo_n >= 0.5f) {
            if (t->ewet <= 0.f && t->ewet_cur <= 0.f) {
                memset(t->eL, 0, (size_t)t->elen * sizeof(float));
                memset(t->eR, 0, (size_t)t->elen * sizeof(float));
            }
            t->ewet = TS_ECHO_WET;
        }
    }
    if (t->echo_n < 0.5f || !t->engaged) t->ewet = 0.f;   /* Off / RUN では鳴らさない (10ms で消える) */
    const int echo_live = (t->ewet > 0.f || t->ewet_cur > 1e-6f);
    const float ea = 1.f - expf(-1.f / (0.010f * (float)t->sr));
    if (t->hist) { t->widx = t->hist->widx - frames; while (t->widx < 0) t->widx += t->hist->len; }

    float ms = stop_ms(t);
    if (ms < TS_MIN_MS) ms = TS_MIN_MS;
    float curve = sfx_clamp01(t->curve_n);
    /* StopSpd = 速度が0になるまでの時間。カーブ形状に依らず一定になるよう正規化。 */
    float total_samples = ms * 0.001f * (float)t->sr;
    float step = ts_curve_norm(curve) / total_samples;
    float target = t->engaged ? 0.f : 1.f;

    double maxlag = (double)t->buflen - 64.0;
    float resync_step = 1.f / (TS_RESYNC_MS * 0.001f * (float)t->sr);

    for (int n = 0; n < frames; n++) {
        if (!t->hist) {
            t->bufL[t->widx] = ts_clip16(L[n]);
            t->bufR[t->widx] = ts_clip16(R[n]);
        }

        /* rate をターゲットへ */
        if (t->rate > target) {
            t->rate -= step * ts_curve_k(curve, t->rate);
            if (t->rate < target) t->rate = target;
        } else if (t->rate < target) {
            t->rate += step * ts_curve_k(curve, t->rate);
            if (t->rate > target) t->rate = target;
        }

        /* 等速との差分だけ読み出しが遅れていく */
        t->lag += (1.0 - (double)t->rate);
        if (t->lag < 0.0) t->lag = 0.0;
        if (t->lag > maxlag) t->lag = maxlag;

        /* 復帰完了(rate=1)後に遅延が残っていたら、短いクロスフェードで
         * 遅延ゼロの位置へ戻す。これが無いと停止のたびに遅延が積み上がる。 */
        if (!t->engaged && t->rate >= 1.f && t->lag > 1.0 && !t->resync) {
            t->resync = 1;
            t->resync_pos = 0.f;
        }

        double rpos = (double)t->widx - t->lag;
        while (rpos < 0.0) rpos += t->buflen;

        /* 停止直後の無音化フェード。StopSpdが短いときは
         * フェード時間が支配的にならないよう比例させる (最大20ms)。 */
        float gate_target = (t->rate <= 0.0005f) ? 0.f : 1.f;
        float gate_sec = ms * 0.001f * 0.05f;
        if (gate_sec > 0.020f) gate_sec = 0.020f;
        if (gate_sec < 0.0005f) gate_sec = 0.0005f;
        t->gate += (gate_target - t->gate) * (1.f / (gate_sec * (float)t->sr));
        if (t->gate < 0.f) t->gate = 0.f;
        if (t->gate > 1.f) t->gate = 1.f;

        float outL = ts_tap_h(t->hist, t->hist ? t->hist->L : 0, t->bufL, t->buflen, rpos) * t->gate;
        float outR = ts_tap_h(t->hist, t->hist ? t->hist->R : 0, t->bufR, t->buflen, rpos) * t->gate;

        if (t->resync) {
            /* 遅れた位置 → 現在位置(遅延ゼロ) へクロスフェード */
            float liveL = ts_tap_h(t->hist, t->hist ? t->hist->L : 0, t->bufL, t->buflen, (double)t->widx);
            float liveR = ts_tap_h(t->hist, t->hist ? t->hist->R : 0, t->bufR, t->buflen, (double)t->widx);
            float x = t->resync_pos;
            outL = outL * (1.f - x) + liveL * x;
            outR = outR * (1.f - x) + liveR * x;
            t->resync_pos += resync_step;
            if (t->resync_pos >= 1.f) {
                t->resync = 0;
                t->resync_pos = 0.f;
                t->lag = 0.0;          /* 遅延を解消 */
            }
        }

        if (echo_live) {
            int rp = t->ewidx - edly; if (rp < 0) rp += t->elen;
            float dl = t->eL[rp], dr = t->eR[rp];
            float feed = (t->ewet > 0.f) ? 1.f : 0.f;    /* 発動中だけ書き込む (止まっていく音だけを繰り返す) */
            t->eL[t->ewidx] = outL * feed + dl * TS_ECHO_FB;
            t->eR[t->ewidx] = outR * feed + dr * TS_ECHO_FB;
            if (++t->ewidx >= t->elen) t->ewidx = 0;
            t->ewet_cur += ea * (t->ewet - t->ewet_cur);
            outL += dl * t->ewet_cur;
            outR += dr * t->ewet_cur;
        }

        L[n] = outL;
        R[n] = outR;

        t->widx++;
        if (t->widx >= t->buflen) t->widx = 0;
    }
    /* Release Echo の wet: 時定数 0.6 秒で減衰し、0.001 未満で 0 (旧・遷移ディレイと同じ) */
    t->ewet *= expf(-(float)frames / (0.6f * (float)t->sr));
    if (t->ewet < 0.001f) t->ewet = 0.f;
    if (t->ewet <= 0.f && t->ewet_cur < 1e-6f) t->ewet_cur = 0.f;
}

static void ts_format(void *s, int i, float n, char *buf, int len) {
    ts_t *t = (ts_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0:
            if (t && t->sync_n >= 0.5f) {
                snprintf(buf, (size_t)len, "%s", sfx_division_names[sfx_division_index(n)]);
            } else {
                float ms = TS_MIN_MS * powf(TS_MAX_MS / TS_MIN_MS, n);
                if (ms >= 1000.f) snprintf(buf, (size_t)len, "%.2fs", ms / 1000.f);
                else snprintf(buf, (size_t)len, "%.0fms", ms);
            }
            break;
        case 1: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "ON" : "OFF"); break;
        case 2: snprintf(buf, (size_t)len, "%s", n >= 0.999f ? "STOP" : "RUN"); break;
        case 3: snprintf(buf, (size_t)len, "%s", n < 0.05f ? "Lin" : (n > 0.95f ? "Exp" : "Mix")); break;
        case 4: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        case 5: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); break;
        default: buf[0] = 0; break;
    }
}

/* パッチ解除時: 入力バッファは残したまま、再生速度と遅延だけ即座に定常へ戻す。
 * 出力はホスト側で既にクロスフェードアウトされているのでクリックにならない。 */
static void ts_release(void *s) {
    ts_t *t = (ts_t *)s;
    /* 【重要】ここで rate / lag / gate を即座に戻さない。
     * 戻すと出力が「減速中の位置」から「現在の入力」へ 1 サンプルで飛び、
     * ホストのバイパスフェードより手前で不連続が起きてプツッと鳴る
     * (Warp の release と同じ症状)。
     * 演奏状態は次のトリガーで頭から始め直す。 */
    t->released = 1;
}

static const sfx_load_preset_t TAPESTOP_PRESET[] = {
    { "speed", 0.64706f, 0.64706f },
    { "sync", 1.00000f, 1.00000f },
    { "trigger", 0.00000f, 1.00000f },
    { "curve", 1.00000f, 1.00000f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_tapestop = {
    .id = "tapestop", .name = "TapeStop",
    .n_params = 6, .params = P,
    .create = ts_create, .destroy = ts_destroy,
    .set_param = ts_set_param, .set_tempo = ts_set_tempo,
    .process = ts_process, .reset = ts_reset,
    .format_value = ts_format,
    .release = ts_release,
    .keeps_history = 1,
    .load_preset = TAPESTOP_PRESET,
    .set_history = ts_set_history,
};
