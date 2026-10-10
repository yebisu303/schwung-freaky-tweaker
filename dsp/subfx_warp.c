/* subfx_warp.c — Warp (insertタイプ)
 *
 * オールドサンプラーのタイムストレッチのような効果。
 *
 * トリガーを受けた時点を起点に、そこから Loop Length ぶんの範囲を
 * 繰り返し再生する。同時に、その「ループ窓」自体をバッファ上で
 * ゆっくり前進させることで、原音の進行だけを遅くする。
 *
 * 【動き方】
 *   ・窓の中は等速(1.0)で読むのでピッチは変わらない
 *   ・1周するごとに窓の開始位置を Loop Length / Stretch だけ進める
 *     → 全体としては 1/Stretch の速度で原音を進む
 *   ・Stretch = x1 のときは窓が等速で進むので原音そのままになる
 *
 * 【バッファ】
 *   TapeStop と同じ20秒。入力は常時書き込み続ける。
 *   再生は原音より遅れていくので、遅れがバッファ長に達したらそれ以上は
 *   下がれない。以後は最も古い位置で窓が固定され、そこでループし続ける。
 *
 * 【Sync / Triplet】(v1.9.45、Common、ユーザー指定)
 *   Sync ON で LoopLen を BPM 基準の拍長にする。範囲は 1/128〜1/4 (Triplet Off: 1/128 1/64 1/32 1/16 1/8 1/8D 1/4 の 7 段、
 *   On: 1/24 1/12 1/6 の 3 段。どちらも 1/4 まで)。Triplet は Sync ON のときだけ出し、LoopLen だけに効く (Reset は変えない)。
 *   モーフィングは Delay と同じく開始・終了を音符に揃え、間は連続 (syncable = 2、ホストが格子を作る)。
 *   Common の並びは Reset / Sync / Triplet (Triplet が末尾に出入りするだけで Reset のノブは動かない)。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

/* 解除フェードの長さ (サンプル)。3ms 相当 */
#define WARP_RELEASE_FADE 132

#define WARP_BUF_SEC 20.0f
#define WARP_MIN_MS 10.0f
#define WARP_MAX_MS 300.0f
#define WARP_STEP_MS 2.0f        /* Loop Length の刻み */

/* Stretch: x1 〜 x64 を対数で連続に持つ (2^(n×6))。
 * ノブでは step_count=7 により x1 / x2 / x4 / x8 / x16 / x32 / x64 の 7 段に止まるが、
 * 開始〜終了のモーフィング中は間の値 (x1.4 など) を滑らかに通る (v1.8.11)。
 * 以前は 7 段への量子化を FX 側で行っていたため、中間地点で x1 → x2 と飛んでいた。 */
#define WARP_N_STRETCH 7
#define WARP_STRETCH_OCT 6.f

typedef struct {
    int sr;
    int16_t *bufL, *bufR;
    int buflen;
    int widx;                /* 常時書き込み */
    int pending_len;         /* 次の窓の切れ目で反映する LoopLen (0 = 保留なし) */
    int released;            /* release 済み (次の engage で必ず頭から始める) */
    /* 解除の瞬間に原音へ戻すフェード。0 なら通常。
     * 1 サンプルで切り替えるとプツッと鳴るので、短く混ぜて移る。 */
    int release_fade;

    float len_n, stretch_n, trig_n, fade_n, out_n, reset_n, sync_n, triplet_n;
    float bpm;
    double reset_count;      /* 次の引き戻しまでの経過サンプル */
    int engaged;

    double win_base;         /* ループ窓の開始位置 (バッファ内, 実数) */
    /* バッファを消費しきったら書き込みを止めて内容を凍結する。
     * 止めないと窓が書き込みに引きずられて前進し続け、
     * 「20秒遅れのディレイ」になってストレッチが実質x1に戻ってしまう。 */
    int frozen;
    double phase;            /* 窓内の再生位置 0..loop_len */
    int loop_len;            /* 窓の長さ(サンプル) */
} warp_t;

static const sfx_param_desc_t P[] = {
    { "length",   "LoopLen", "ms", 10.f, 300.f,  0.10f, 2 },   /* Sync ON で拍長 (v1.9.45) */
    { "stretch",  "Stretch", "x",  1.f,  64.f,   0.33f, 0 },
    { "trigger",  "Trigger", "",   0.f,  1.f,    0.f,   0 },
    { "reset",    "Reset",   "",   0.f,  1.f,    0.f,   0, 0, 1 },   /* Common (v1.9.34、ユーザー指示)。旧パッチの Morph 値は開始値 */
    { "fade",     "Fade",    "%",  0.f,  100.f,  0.25f, 0 },
    { "out_gain", "OutGain", "dB", 0.f,  2.f,    0.5f,  0 },
    { "sync",     "Sync",    "",   0.f,  1.f,    0.f,   0, 0, 1 },   /* Common (v1.9.45)。既定 OFF */
    { "triplet",  "Triplet", "",   0.f,  1.f,    0.f,   0, 0, 1 },   /* Common。Sync ON のときだけ表示 (v1.9.45) */
};
#define WARP_NP 8
#define WARP_SYNC_N_STRAIGHT 7   /* 1/128 .. 1/4 */
#define WARP_SYNC_N_TRIPLET  3   /* 1/24 .. 1/6 */

/* Reset: トリガー保持中に窓を「今の位置」へ引き戻す周期。
 * OFF なら引き戻さず、20秒を消費しきった時点で凍結する。
 * 値は小節数 (BPMに追従)。 */
/* 短い側は拍の分数、長い側は小節数。OFF → 1/16 → ... → 8bar と単調に長くなる並び。 */
static const float WARP_RESET_BARS[] = { 0.f, 1.f/16.f, 1.f/8.f, 1.f/4.f, 1.f/2.f, 1.f, 2.f, 4.f, 8.f };
#define WARP_N_RESET ((int)(sizeof(WARP_RESET_BARS) / sizeof(WARP_RESET_BARS[0])))

static float warp_reset_bars(float n) {
    int i = (int)(sfx_clamp01(n) * (WARP_N_RESET - 1) + 0.5f);
    if (i < 0) i = 0;
    if (i >= WARP_N_RESET) i = WARP_N_RESET - 1;
    return WARP_RESET_BARS[i];
}

/* ロード時: 40ms の窓を x4 で引き伸ばす。ノブを振り切った時だけ作動。 */
static const sfx_load_preset_t WARP_PRESET[] = {
    { "length", 0.050000f, 0.655000f },
    { "stretch", 0.166667f, 1.000000f },   /* x2 → x64 */
    { "trigger", 1.000000f, 1.000000f },
    { "reset", 0.000000f, 0.000000f },
    { "fade", 0.250000f, 0.250000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

/* Sync 中の LoopLen: 一覧 (subfx.h) の短い側 7 段 / 3 段だけを使う。格子点では一覧と一致し、間は対数で補間 */
static float warp_sync_q(float n, int triplet) {
    const float *q = triplet ? sfx_div_triplet_q : sfx_div_straight_q;
    int cnt = triplet ? WARP_SYNC_N_TRIPLET : WARP_SYNC_N_STRAIGHT;
    float f = sfx_clamp01(n) * (float)(cnt - 1);
    int i = (int)f;
    if (i >= cnt - 1) return q[cnt - 1];
    float fr = f - (float)i;
    if (fr <= 0.f) return q[i];
    return q[i] * powf(q[i + 1] / q[i], fr);
}
static const char *warp_sync_name(float n, int triplet) {
    int cnt = triplet ? WARP_SYNC_N_TRIPLET : WARP_SYNC_N_STRAIGHT;
    int i = (int)(sfx_clamp01(n) * (float)(cnt - 1) + 0.5f);
    if (i < 0) i = 0;
    if (i > cnt - 1) i = cnt - 1;
    return triplet ? sfx_div_triplet_name[i] : sfx_div_straight_name[i];
}

/* Loop Length: 10..2000ms を 2ms 刻みに量子化する */
static float warp_len_ms(float n) {
    float ms = WARP_MIN_MS + (WARP_MAX_MS - WARP_MIN_MS) * sfx_clamp01(n);
    ms = roundf(ms / WARP_STEP_MS) * WARP_STEP_MS;
    if (ms < WARP_MIN_MS) ms = WARP_MIN_MS;
    if (ms > WARP_MAX_MS) ms = WARP_MAX_MS;
    return ms;
}
static double warp_stretch(float n) {
    return pow(2.0, (double)sfx_clamp01(n) * WARP_STRETCH_OCT);
}
/* 今の LoopLen (サンプル)。Sync ON なら BPM 基準の拍長 */
static int warp_loop_samples(const warp_t *w) {
    float ms;
    if (w->sync_n >= 0.5f) {
        float bpm = w->bpm > 20.f ? w->bpm : 120.f;
        ms = warp_sync_q(w->len_n, sfx_triplet_on(w->triplet_n)) * (60000.f / bpm);
    } else {
        ms = warp_len_ms(w->len_n);
    }
    int s = (int)(ms * 0.001f * (float)w->sr);
    if (s < 32) s = 32;
    if (s > w->buflen / 2) s = w->buflen / 2;
    return s;
}
/* Stretch のノブ刻み: 1 ノッチ = 1 段 (x1/x2/x4/…/x64)。Sync ON の LoopLen も 1 ノッチ = 1 段 */
static int warp_step_count(void *s, int param) {
    const warp_t *w = (const warp_t *)s;
    if (param == 1) return WARP_N_STRETCH;
    if (param == 0 && w && w->sync_n >= 0.5f) return sfx_triplet_on(w->triplet_n) ? WARP_SYNC_N_TRIPLET : WARP_SYNC_N_STRAIGHT;
    return 0;
}
/* Triplet は Sync ON のときだけ見せる (末尾なので隠れても他のノブは動かない) */
static int warp_param_visible(void *s, int idx) {
    const warp_t *w = (const warp_t *)s;
    return (idx == 7) ? (w->sync_n >= 0.5f) : 1;
}

static void *warp_create(int sr) {
    warp_t *w = (warp_t *)calloc(1, sizeof(warp_t));
    w->sr = sr;
    w->buflen = (int)(WARP_BUF_SEC * sr);
    w->bufL = (int16_t *)calloc((size_t)w->buflen, sizeof(int16_t));
    w->bufR = (int16_t *)calloc((size_t)w->buflen, sizeof(int16_t));
    w->len_n = P[0].def_norm; w->stretch_n = P[1].def_norm;
    w->reset_n = P[3].def_norm; w->fade_n = P[4].def_norm;
    w->out_n = P[5].def_norm;
    w->bpm = 120.f;
    return w;
}
static void warp_destroy(void *s) {
    warp_t *w = (warp_t *)s; if (!w) return;
    free(w->bufL); free(w->bufR); free(w);
}
static void warp_reset(void *s) {
    warp_t *w = (warp_t *)s;
    memset(w->bufL, 0, (size_t)w->buflen * sizeof(int16_t));
    memset(w->bufR, 0, (size_t)w->buflen * sizeof(int16_t));
    w->widx = 0; w->engaged = 0; w->phase = 0.0; w->win_base = 0.0;
    w->frozen = 0;
}
/* パッチ解除時: 演奏状態だけ戻す (入力履歴は保持) */
static void warp_release(void *s) {
    warp_t *w = (warp_t *)s;
    /* 【重要】ここで engaged=0 にしない。
     * その瞬間に出力が「窓の再生」から「原音」へ 1 サンプルで切り替わり、
     * ホスト側のバイパスフェード (10ms) より手前で不連続が起きてプツッと鳴る。
     * 出力はそのまま続け、ホストのフェードで原音へ移してもらう。
     * 窓の再生は次のトリガー (engage) で頭から始め直される。 */
    /* 出力は短いフェードで原音へ戻す。engaged も落とす
     * (残すと Trigger=OFF のまま効果が続いてしまう)。
     * 【注意】Trigger=0 と release() が続けて来ることがある。
     * すでに解除済みならフェードを二重に始めない (途中で音が飛ぶ)。 */
    if (w->engaged && w->release_fade <= 0) w->release_fade = WARP_RELEASE_FADE;
    w->engaged = 0;
    w->frozen = 0;      /* 書き込みは再開する (次のトリガーに備えて履歴を溜める) */
    w->released = 1;
}

static void warp_engage(warp_t *w, int on) {
    if (on && w->released) { w->engaged = 0; w->released = 0; }   /* 解除後の再トリガーは頭から */
    if (on && !w->engaged) {
        /* トリガーのたびに窓の位相をゼロへ戻し、常に頭から再生する
         * (連打しても効きが一定になる)。
         * トリガーを受けた「今」を窓の起点にする。
         * (「直前の LoopLen ぶん前」を起点にする版も試したが、押す前の音が
         *  使われるため、以前の仕様に戻した) */
        w->loop_len = warp_loop_samples(w);
        w->win_base = (double)w->widx;
        w->phase = 0.0;
        w->frozen = 0;
        w->reset_count = 0.0;
    }
    /* OFF: 出力を即断すると 1 サンプルで原音へ飛んでプツッと鳴るので、
     * **短いフェードで**原音へ戻す (release_fade)。
     * 【重要】engaged は必ず落とす。落とさないと Trigger=OFF のまま
     * 窓の再生が続き、効果が掛かりっぱなしになる (v1.3.5 までの不具合)。 */
    if (!on) {
        if (w->engaged && w->release_fade <= 0) w->release_fade = WARP_RELEASE_FADE;
        w->engaged = 0;
        w->released = 1;
        return;
    }
    w->release_fade = 0;
    w->engaged = 1;
}

static void warp_set_tempo(void *s, float bpm) { ((warp_t *)s)->bpm = bpm; }

static void warp_set_param(void *s, int i, float n) {
    warp_t *w = (warp_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: w->len_n = n; break;
        case 1: w->stretch_n = n; break;
        case 2: warp_engage(w, n >= 0.999f); w->trig_n = n; break;
        case 3: w->reset_n = n; break;
        case 4: w->fade_n = n; break;
        /* 5 = out_gain はホストが消費 */
        case 6: w->sync_n = n; break;
        case 7: w->triplet_n = n; break;
        default: break;
    }
}

static inline float warp_tap(const int16_t *buf, int len, double pos) {
    while (pos < 0) pos += len;
    while (pos >= len) pos -= len;
    int i0 = (int)pos;
    int i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = (float)(pos - i0);
    const float k = 1.f / 32768.f;
    float a = buf[i0] * k, b = buf[i1] * k;
    return a + (b - a) * fr;
}

static void warp_process(void *s, float *L, float *R, int frames) {
    warp_t *w = (warp_t *)s;

    double stretch = warp_stretch(w->stretch_n);
    int want_len = warp_loop_samples(w);
    if (want_len < 32) want_len = 32;

    /* クロスフェード長。窓長の最大50%まで (それ以上は窓の後半が常に混ざる)。
     * Fade=0% でも継ぎ目のクリックを避けるため最低32サンプルは確保する。 */
    double xf = (double)want_len * 0.5 * (double)sfx_clamp01(w->fade_n);
    if (xf < 32.0) xf = 32.0;
    if (xf > (double)want_len * 0.5) xf = (double)want_len * 0.5;

    /* 再生が原音より遅れられる上限。これを超えると窓を進められない。 */
    double max_lag = (double)w->buflen - (double)want_len - 64.0;
    if (max_lag < 0) max_lag = 0;

    /* Reset 周期(サンプル)。0 = 引き戻さない。
     * 1小節 = 4拍として BPM から求める。 */
    float bars = warp_reset_bars(w->reset_n);
    double reset_len = 0.0;
    if (bars > 0.f) {
        float bpm = (w->bpm > 20.f) ? w->bpm : 120.f;
        reset_len = (double)bars * 4.0 * (60.0 / bpm) * w->sr;
    }

    for (int n = 0; n < frames; n++) {
        /* 凍結中は書き込まない。窓が指す内容が上書きされないようにする。 */
        if (!w->frozen) {
            w->bufL[w->widx] = (int16_t)(fmaxf(-1.f, fminf(1.f, L[n])) * 32767.f);
            w->bufR[w->widx] = (int16_t)(fmaxf(-1.f, fminf(1.f, R[n])) * 32767.f);
        }

        if (w->engaged) {
            /* LoopLen の変更は**窓の切れ目でだけ**反映する。
             * 再生の途中で窓長を変えると、その瞬間に読み出し位置と継ぎ目の
             * 計算が飛んでプツッと鳴る。切れ目で変えれば連続を保てる。 */
            if (w->loop_len != want_len) w->pending_len = want_len;

            /* 窓の1周ごとに進む量。全体の進行を 1/stretch にする。 */
            double advance = (double)w->loop_len / stretch;

            double rp = w->win_base + w->phase;
            float outL = warp_tap(w->bufL, w->buflen, rp);
            float outR = warp_tap(w->bufR, w->buflen, rp);

            /* --- ループの継ぎ目のクロスフェード ---
             * 窓の終端 xf サンプルで「今の窓の終わり」と「次の窓の頭」を重ねる。
             * 次の窓の開始位置は win_base + advance で、これは実際に次の周回で
             * 使う値と同一。先読みで別の値を使うと、混ぜた音と直後に鳴り始める音が
             * 食い違ってフェードにならない (v0.38の不具合)。 */
            double rem = (double)w->loop_len - w->phase;
            if (rem < xf) {
                /* 残り rem サンプルで窓が一周する。次の窓は win_base+advance から
                 * 始まるので、その「rem だけ手前」を鳴らして位相を合わせる。
                 * こうすると一周した瞬間 (phase=0, base+=advance) と連続する。 */
                double into = xf - rem;              /* フェード開始からの経過 */
                double np = w->win_base + advance - rem;
                float x = (float)(into / xf);        /* 0 → 1 */
                float nL = warp_tap(w->bufL, w->buflen, np);
                float nR = warp_tap(w->bufR, w->buflen, np);
                /* 等パワーで混ぜる (リニアだと中央で音圧が凹む) */
                float a = cosf(x * 1.5707963f);
                float b = sinf(x * 1.5707963f);
                outL = outL * a + nL * b;
                outR = outR * a + nR * b;
            }

            L[n] = outL;
            R[n] = outR;

            w->phase += 1.0;
            if (w->phase >= (double)w->loop_len) {
                /* 窓を1つ進めて先頭へ戻る。
                 * フェード中に次の窓を先取りして鳴らしているが、位相はここで
                 * 素直に0へ戻す。xf を足して補正すると x1 のとき進みすぎて
                 * 折り返し、逆に進まなくなる。 */
                w->phase -= (double)w->loop_len;
                w->win_base += advance;
                while (w->win_base >= w->buflen) w->win_base -= w->buflen;
                /* 切れ目に来たので、保留していた LoopLen をここで反映する */
                if (w->pending_len > 0 && w->pending_len != w->loop_len) {
                    w->loop_len = w->pending_len;
                    w->pending_len = 0;
                    if (w->phase > (double)w->loop_len) w->phase = 0.0;
                }
            }

            /* 遅れがバッファ長に達したら、そこで**書き込みを止めて凍結**する。
             * 以後は窓がその場に留まり、同じ内容をループし続ける。
             * 追従させると窓が書き込みに引きずられて前進し、ストレッチが
             * 実質 x1 に戻ってしまう (v0.38の挙動)。
             * 【注意】遅れは「書き込み位置から見て何サンプル過去か」なので、
             * 循環で求めると 0 が buflen と区別できない。読み出しが
             * 書き込みを追い越している(=まだ遅れていない)場合は 0 とみなす。 */
            /* --- Reset: 指定周期ごとに窓を「今の位置」へ引き戻す ---
             * 凍結して張り付いたままにせず、一定周期で掴み直したいとき用。
             * 凍結中でも作動し、そこで書き込みを再開する。 */
            if (reset_len > 0.0) {
                w->reset_count += 1.0;
                if (w->reset_count >= reset_len) {
                    w->reset_count = 0.0;
                    if (w->frozen) {
                        /* 凍結を解いて書き込みを再開する。
                         * 書き込みは止まっていたので、現在位置から続ける。 */
                        w->frozen = 0;
                    }
                    w->win_base = (double)w->widx;
                    w->phase = 0.0;
                }
            }

            if (!w->frozen) {
                double lag = (double)w->widx - (w->win_base + w->phase);
                if (lag < 0) {
                    double alt = lag + w->buflen;
                    lag = (alt < w->buflen * 0.5) ? alt : 0.0;
                }
                if (lag > max_lag) w->frozen = 1;
            }
        }
        /* engaged でないときは入力をそのまま通す。
         * ただし解除直後の数ミリ秒は、窓の音から原音へ短く混ぜて移る
         * (1 サンプルで切り替えるとプツッと鳴る)。 */
        else if (w->release_fade > 0) {
            float x = (float)w->release_fade / (float)WARP_RELEASE_FADE;   /* 1 → 0 */
            double pos = w->win_base + w->phase;
            while (pos >= w->buflen) pos -= w->buflen;
            while (pos < 0) pos += w->buflen;
            int i0 = (int)pos;
            float wl = w->bufL[i0] * (1.f / 32768.f);
            float wr = w->bufR[i0] * (1.f / 32768.f);
            L[n] = L[n] * (1.f - x) + wl * x;
            R[n] = R[n] * (1.f - x) + wr * x;
            w->phase += 1.0;
            w->release_fade--;
        }

        if (!w->frozen) {
            if (++w->widx >= w->buflen) w->widx = 0;
        }
    }
}

static void warp_format(void *s, int i, float n, char *buf, int len) {
    const warp_t *w = (const warp_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: {
            if (w && w->sync_n >= 0.5f) { snprintf(buf, (size_t)len, "%s", warp_sync_name(n, sfx_triplet_on(w->triplet_n))); break; }
            float ms = warp_len_ms(n);
            if (ms >= 1000.f) snprintf(buf, (size_t)len, "%.2fs", ms / 1000.f);
            else snprintf(buf, (size_t)len, "%.0fms", ms);
            break;
        }
        case 1: {
            double st = warp_stretch(n);
            /* 7 段ちょうどなら整数、モーフィング途中は小数 1 桁 */
            if (fabs(st - floor(st + 0.5)) < 0.005) snprintf(buf, (size_t)len, "x%d", (int)floor(st + 0.5));
            else snprintf(buf, (size_t)len, "x%.1f", st);
            break;
        }
        case 2: snprintf(buf, (size_t)len, "%s", n >= 0.999f ? "ON" : "OFF"); break;
        case 3: {
            float bars = warp_reset_bars(n);
            if (bars <= 0.f) snprintf(buf, (size_t)len, "OFF");
            else if (bars < 1.f) snprintf(buf, (size_t)len, "1/%.0f", 1.f / bars);   /* 1/16 .. 1/2 */
            else snprintf(buf, (size_t)len, "%.0fbar", bars);
            break;
        }
        case 4: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 5: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        case 6: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "ON" : "OFF"); break;
        case 7: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); break;
        default: buf[0] = 0; break;
    }
}

const subfx_class_t subfx_warp = {
    .id = "warp", .name = "Warp",
    .n_params = WARP_NP, .params = P,
    .create = warp_create, .destroy = warp_destroy,
    .set_param = warp_set_param, .set_tempo = warp_set_tempo,
    .process = warp_process, .reset = warp_reset,
    .format_value = warp_format,
    .step_count = warp_step_count,
    .param_visible = warp_param_visible,
    .sync_div_straight_n = WARP_SYNC_N_STRAIGHT, .sync_div_triplet_n = WARP_SYNC_N_TRIPLET,
    .release = warp_release,
    .keeps_history = 1,
    .load_preset = WARP_PRESET,
};
