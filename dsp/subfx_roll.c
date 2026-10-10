/* subfx_roll.c — Roll / Beat Repeat (insertタイプ)
 *
 * Roll:
 *   Trigger を入れると、その時点から Rate 長のスライスを捕まえて繰り返す。
 *   Rate は拍数指定 (1/32〜8bar、3連符を含む)。
 *
 * Beat Repeat:
 *   Roll に Interval を足したもの。Interval ごとに「繰り返す素材」を
 *   入力の最新内容へ更新するため、原曲の流れを保ったままリズムを刻める。
 *   Interval = Rate なら Roll と同じ挙動、Interval > Rate なら
 *   「1小節ごとに頭の1/16を掴んで刻む」といった使い方になる。
 *
 * どちらもバッファは ROLL_BUF_SEC 秒(int16)。入力はLine In(int16)なので
 * 品質劣化はない。拍長がバッファを超える場合はバッファ長でクランプする。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

#define ROLL_BUF_SEC 4.0f
#define ROLL_XFADE 64          /* スライス継ぎ目のクロスフェード(サンプル) */
/* トリガーはMIDI受信〜ブロック境界のぶんだけ必ず遅れる。拍頭を狙って押しても
 * キックのアタックが数ms欠けると「裏から始まった」ように聞こえるため、
 * スライスの開始をわずかに過去へずらして取りこぼしを防ぐ。
 * 非選択中もバッファを回している(keeps_history)ので過去の音は常にある。 */
#define ROLL_LOOKBACK_MS 4.0f

typedef struct {
    int sr;
    int16_t *bufL, *bufR;
    int buflen;
    int widx;              /* 常時書き込み */
    /* 共有入力履歴。設定されていれば自前バッファには書かず、ここから読む。
     * 位置指標 (widx など) はホスト座標に同期させて使う。 */
    const sfx_history_t *hist;
    float in_n, rate_n, interval_n, trig_n, out_n, mix_n;
    float bpm;
    int engaged;
    int released;          /* release 済み。次の engage で演奏状態を初期化する */

    int capturing;         /* トリガー直後: スライスを録り込み中 (入力を素通し) */
    /* 素通し (録り込み中) から繰り返し再生へ移る瞬間、出力が「入力」から
     * 「スライスの頭」へ 1 サンプルで飛んでクリックになる。
     * 乗り換えを短いフェードにするためのカウンタ (0 = フェード中でない)。 */
    int  enter_xf;
    /* 再生から素通し (再録り込み) へ戻る瞬間のフェード。
     * BeatRepeat の Interval が1周したときに使う。 */
    int  leave_xf;
    float leaveL, leaveR;   /* フェード元 (直前の再生出力) */
    int cap_count;
    int slice_len;         /* 現在のスライス長 */
    int slice_start;       /* スライス先頭のバッファ位置 */
    int play_pos;          /* スライス内の再生位置 */
    int interval_count;    /* Interval用カウンタ */
    int interval_len;
    float triplet_n;       /* Common Triplet (v1.9.20)。Rate の一覧を三連符にする */
} roll_t;

static const sfx_param_desc_t P_ROLL[] = {
    { "rate",     "Rate",    "",   0.f, 1.f,   0.1818f, 1 },   /* 1/32 */
    { "trigger",  "Trigger", "",   0.f, 1.f,   0.f,   0 },
    { "mix",      "Mix",     "%",  0.f, 100.f, 1.0f,  0 },
    { "out_gain", "OutGain", "dB", 0.f, 2.f,   0.5f,  0 },
    { "triplet",  "Triplet", "",   0.f, 1.f,   0.f,   0, 0, 1 },   /* Common (v1.9.20)。Rate の一覧を三連符に */
};

/* BeatRepeat: Triplet が効くのは Rate だけ。Interval は共通テーブル (通常 + 三連符の混在) のまま (ユーザー指定) */
static const sfx_param_desc_t P_BR[] = {
    { "rate",     "Rate",    "",   0.f, 1.f, 0.1818f, 1 },   /* 1/32 */
    { "interval", "Interval","",  0.f, 1.f, 0.62f, 1 },
    { "trigger",  "Trigger", "",   0.f, 1.f,   0.f,  0 },
    { "mix",      "Mix",     "%",  0.f, 100.f, 1.0f, 0 },
    { "out_gain", "OutGain", "dB", 0.f, 2.f,   0.5f, 0 },
    { "triplet",  "Triplet", "",   0.f, 1.f,   0.f,   0, 0, 1 },   /* Common (v1.9.20) */
};

static int quarters_samples(const roll_t *r, float quarters) {
    float bpm = (r->bpm > 20.f) ? r->bpm : 120.f;
    float ms = quarters * (60000.f / bpm);
    int n = (int)(ms * 0.001f * (float)r->sr);
    if (n < 64) n = 64;
    if (n > r->buflen - ROLL_XFADE - 4) n = r->buflen - ROLL_XFADE - 4;
    return n;
}

static void *roll_create(int sr) {
    roll_t *r = (roll_t *)calloc(1, sizeof(roll_t));
    r->sr = sr;
    r->buflen = (int)(ROLL_BUF_SEC * sr);
    r->bufL = (int16_t *)calloc((size_t)r->buflen, sizeof(int16_t));
    r->bufR = (int16_t *)calloc((size_t)r->buflen, sizeof(int16_t));
    r->in_n = 1.f; r->rate_n = P_ROLL[0].def_norm; r->interval_n = 0.62f; r->out_n = 0.5f;
    r->mix_n = 1.f;
    r->bpm = 120.f;
    return r;
}
static void roll_set_history(void *s, const sfx_history_t *h) {
    roll_t *r = (roll_t *)s;
    r->hist = h;
    if (h) r->buflen = h->len;   /* 位置指標は履歴の長さで折り返す */
}
static void roll_destroy(void *s) {
    roll_t *r = (roll_t *)s;
    if (!r) return;
    free(r->bufL); free(r->bufR); free(r);
}
static void roll_set_tempo(void *s, float bpm) { ((roll_t *)s)->bpm = bpm; }
static void roll_reset(void *s) {
    roll_t *r = (roll_t *)s;
    memset(r->bufL, 0, (size_t)r->buflen * sizeof(int16_t));
    memset(r->bufR, 0, (size_t)r->buflen * sizeof(int16_t));
    r->widx = 0; r->play_pos = 0; r->interval_count = 0; r->engaged = 0;
    r->capturing = 0; r->cap_count = 0;
}

/* trigger は 1.0 到達で作動 (TapeStopと同じ規約) */
static void roll_engage(roll_t *r, int on) {
    if (on && r->released) {
        /* 解除後の再トリガー: ここで演奏状態を戻してから始める */
        r->engaged = 0; r->capturing = 0; r->cap_count = 0;
        r->play_pos = 0; r->interval_count = 0; r->released = 0; r->enter_xf = 0; r->leave_xf = 0;
    }
    if (on && !r->engaged) {
        /* トリガーを受けた「その瞬間から」Rate長ぶんを録り込む。
         * 録り込みが終わるまでは入力を素通しし、埋まってから繰り返しに入る。
         * (直近の過去を掴む方式だと、押した瞬間より前の音が返ってしまう) */
        r->slice_len = quarters_samples(r, sfx_div_q(r->rate_n, sfx_triplet_on(r->triplet_n), 0));
        r->slice_start = r->widx - (int)(ROLL_LOOKBACK_MS * 0.001f * r->sr);
        while (r->slice_start < 0) r->slice_start += r->buflen;
        r->capturing = 1;
        r->cap_count = 0;
        r->play_pos = 0;
        r->interval_count = 0;
        r->interval_len = quarters_samples(r, sfx_division_quarters[sfx_division_index(r->interval_n)]);
        if (r->interval_len < r->slice_len) r->interval_len = r->slice_len;
    }
    /* OFF は「解除」扱い: 出力を即断せず (プツッの原因)、ホストのフェードに任せる。
     * 次の ON で頭から始め直す。
     * 【重要】ここで capturing を落とさない。録り込み中に解除すると
     * 「素通し」から「スライス再生」へ 1 サンプルで切り替わってクリックになる。 */
    /* OFF: 【重要】engaged を必ず落とす。落とさないと Trigger=OFF のまま
     * ループ再生が続き、効果が掛かりっぱなしになる (v1.3.6 までの不具合)。
     * 1 サンプルで原音へ切り替えるとプツッと鳴るので、
     * 既にある leave_xf (再生 → 素通しのフェード) を使って短く混ぜて移る。 */
    if (!on) {
        if (r->engaged && r->leave_xf <= 0) r->leave_xf = ROLL_XFADE;
        r->engaged = 0;
        r->capturing = 0;
        r->released = 1;
        return;
    }
    r->leave_xf = 0;
    r->engaged = 1;
}

static void roll_set_param(void *s, int i, float n) {
    roll_t *r = (roll_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: r->rate_n = n; break;
        case 1: roll_engage(r, n >= 0.999f); r->trig_n = n; break;
        case 2: r->mix_n = n; break;
        /* 3 = out_gain はホストが消費 */
        case 4: r->triplet_n = n; break;
        default: break;
    }
}
static void br_set_param(void *s, int i, float n) {
    roll_t *r = (roll_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: r->rate_n = n; break;
        case 1: r->interval_n = n; break;
        case 2: roll_engage(r, n >= 0.999f); r->trig_n = n; break;
        case 3: r->mix_n = n; break;
        /* 4 = out_gain はホストが消費 */
        case 5: r->triplet_n = n; break;
        default: break;
    }
}

static inline float tap16(const int16_t *buf, int len, int pos) {
    while (pos < 0) pos += len;
    while (pos >= len) pos -= len;
    return buf[pos] * (1.f / 32768.f);
}

/* tap16 の共有履歴版: hist があれば float 履歴から、無ければ int16 自前バッファから */
static inline float tap16_h(const sfx_history_t *h, const float *hb, const int16_t *buf, int len, int pos) {
    if (h) {
        int p = pos;
        while (p < 0) p += h->len;
        while (p >= h->len) p -= h->len;
        return hb[p];
    }
    return tap16(buf, len, pos);
}

/* use_interval=0 → Roll, 1 → Beat Repeat */
/* use_mix=1 のとき、繰り返した音を原音と mix_n の比率で混ぜる (BeatRepeat)。
 * Roll は Mix を持たないので常に置き換え。 */
static void roll_run(roll_t *r, float *L, float *R, int frames, int use_interval);

static void roll_run(roll_t *r, float *L, float *R, int frames, int use_interval) {
    /* 共有履歴を使うときは widx をホスト座標に同期する。
     * ホストは今ブロックを書き終えてから呼ぶので、ブロック先頭は widx - frames。 */
    if (r->hist) {
        r->widx = r->hist->widx - frames;
        while (r->widx < 0) r->widx += r->hist->len;
    }
    /* Rate/Interval はブロック毎に取り直す。
     * ROLL中にRateを変えても即座に反映されるようにするため
     * (v0.21ではトリガー時にしか読んでおらず、変更が効かなかった)。 */
    if (r->engaged) {
        int want = quarters_samples(r, sfx_div_q(r->rate_n, sfx_triplet_on(r->triplet_n), 0));
        if (want != r->slice_len && want > 0) {
            r->slice_len = want;
            if (r->play_pos >= r->slice_len) r->play_pos %= r->slice_len;
            if (r->capturing && r->cap_count >= r->slice_len) {
                r->capturing = 0;
                r->play_pos = 0;
                r->enter_xf = ROLL_XFADE;
            }
        }
        if (use_interval) {
            int iv = quarters_samples(r, sfx_division_quarters[sfx_division_index(r->interval_n)]);
            if (iv < r->slice_len) iv = r->slice_len;
            r->interval_len = iv;
        }
    }

    for (int n = 0; n < frames; n++) {
        if (!r->hist) {
        r->bufL[r->widx] = (int16_t)(fmaxf(-1.f, fminf(1.f, L[n])) * 32767.f);
        r->bufR[r->widx] = (int16_t)(fmaxf(-1.f, fminf(1.f, R[n])) * 32767.f);
        }

        /* 解除直後は、直前のループ出力から原音へ短く混ぜて戻る。
         * engaged を落としたあとも通るよう、この分岐の外に置く。 */
        if (!r->engaged && r->leave_xf > 0) {
            float x = (float)r->leave_xf / (float)ROLL_XFADE;   /* 1 → 0 */
            float gd, gw; sfx_eqpow(r->mix_n * x, &gd, &gw);    /* 本体と同じ等パワーで戻す */
            L[n] = L[n] * gd + r->leaveL * gw;
            R[n] = R[n] * gd + r->leaveR * gw;
            r->leave_xf--;
        }

        if (r->engaged) {
            if (r->capturing) {
                /* 再生から戻った直後は、直前の出力から入力へ短くフェードする */
                if (r->leave_xf > 0) {
                    float x = (float)r->leave_xf / (float)ROLL_XFADE;   /* 1 → 0 */
                    float gd, gw; sfx_eqpow(r->mix_n * x, &gd, &gw);
                    L[n] = L[n] * gd + r->leaveL * gw;
                    R[n] = R[n] * gd + r->leaveR * gw;
                    r->leave_xf--;
                }
                /* 録り込み中は素通し。埋まったら繰り返しへ移行 */
                if (++r->cap_count >= r->slice_len) {
                    r->capturing = 0;
                    r->play_pos = 0;
                    r->enter_xf = ROLL_XFADE;   /* 素通し → 再生の乗り換えをフェードで */
                }
            } else if (r->slice_len > 0) {
                int p = r->slice_start + r->play_pos;
                float outL = tap16_h(r->hist, r->hist ? r->hist->L : 0, r->bufL, r->buflen, p);
                float outR = tap16_h(r->hist, r->hist ? r->hist->R : 0, r->bufR, r->buflen, p);

                /* スライス末尾は先頭へ短くクロスフェードして継ぎ目のクリックを消す */
                int rem = r->slice_len - r->play_pos;
                if (rem < ROLL_XFADE) {
                    float x = 1.f - (float)rem / (float)ROLL_XFADE;
                    float hL = tap16_h(r->hist, r->hist ? r->hist->L : 0, r->bufL, r->buflen, r->slice_start);
                    float hR = tap16_h(r->hist, r->hist ? r->hist->R : 0, r->bufR, r->buflen, r->slice_start);
                    outL = outL * (1.f - x) + hL * x;
                    outR = outR * (1.f - x) + hR * x;
                }
                /* 素通しから再生へ移った直後は、入力から徐々に切り替える */
                if (r->enter_xf > 0) {
                    float x = (float)r->enter_xf / (float)ROLL_XFADE;   /* 1 → 0 */
                    outL = outL * (1.f - x) + L[n] * x;
                    outR = outR * (1.f - x) + R[n] * x;
                    r->enter_xf--;
                }
                /* Roll / BeatRepeat とも Mix を持つ。等パワー (v1.9.9)。
                 * 繰り返し音は原音と無相関なので、リニアだと 50% で約 -3dB 凹んだ */
                float gd, gw; sfx_eqpow(r->mix_n, &gd, &gw);
                L[n] = L[n] * gd + outL * gw;
                R[n] = R[n] * gd + outR * gw;
                r->leaveL = outL; r->leaveR = outR;   /* 戻るときのフェード元 */

                if (++r->play_pos >= r->slice_len) r->play_pos = 0;
            }

            /* --- Interval: 録り込み中も含めて常に時間を数える ---
             * Interval が1周したらスライスを掴み直し、Rateの再生位置も先頭に戻す。
             * (v0.21では再生中しか数えていなかったため、掴み直す位置が
             *  Rate長ぶんずつ後ろへずれていった) */
            if (use_interval) {
                if (++r->interval_count >= r->interval_len) {
                    r->interval_count = 0;
                    r->slice_len = quarters_samples(r, sfx_div_q(r->rate_n, sfx_triplet_on(r->triplet_n), 0));
                    r->interval_len = quarters_samples(r, sfx_division_quarters[sfx_division_index(r->interval_n)]);
                    if (r->interval_len < r->slice_len) r->interval_len = r->slice_len;
                    r->slice_start = r->widx - (int)(ROLL_LOOKBACK_MS * 0.001f * r->sr);
                    while (r->slice_start < 0) r->slice_start += r->buflen;
                    r->capturing = 1;
                    r->cap_count = 0;
                    r->play_pos = 0;
                    r->enter_xf = 0;
                    /* 再生 → 素通しへ戻るので、直前の出力から短くフェードする */
                    r->leave_xf = ROLL_XFADE;
                }
            }
        }
        /* engaged でないときは入力をそのまま通す (L/R は変更しない) */

        if (++r->widx >= r->buflen) r->widx = 0;
    }
}

static void roll_process(void *s, float *L, float *R, int frames) {
    roll_run((roll_t *)s, L, R, frames, 0);
}
static void br_process(void *s, float *L, float *R, int frames) {
    roll_run((roll_t *)s, L, R, frames, 1);
}

static void roll_format(void *s, int i, float n, char *buf, int len) {
    const roll_t *r = (const roll_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%s", sfx_div_name(n, r && sfx_triplet_on(r->triplet_n), 0)); break;
        case 1: snprintf(buf, (size_t)len, "%s", n >= 0.999f ? "ROLL" : "OFF"); break;
        case 2: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 3: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        case 4: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); break;
        default: buf[0] = 0; break;
    }
}
static void br_format(void *s, int i, float n, char *buf, int len) {
    const roll_t *r = (const roll_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%s", sfx_div_name(n, r && sfx_triplet_on(r->triplet_n), 0)); break;
        case 1: snprintf(buf, (size_t)len, "%s", sfx_division_names[sfx_division_index(n)]); break;
        case 2: snprintf(buf, (size_t)len, "%s", n >= 0.999f ? "ON" : "OFF"); break;
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 4: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        case 5: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); break;
        default: buf[0] = 0; break;
    }
}
/* Rate は一覧から選ぶ (1 ノッチ = 1 段、Triplet で段数が変わる)。Interval は共通テーブルの 18 段 */
static int roll_step_count(void *s, int param) {
    const roll_t *r = (const roll_t *)s;
    return param == 0 ? sfx_div_count(sfx_triplet_on(r->triplet_n), 0) : 0;
}
static int br_step_count(void *s, int param) {
    const roll_t *r = (const roll_t *)s;
    if (param == 0) return sfx_div_count(sfx_triplet_on(r->triplet_n), 0);
    if (param == 1) return SFX_N_DIVISIONS;
    return 0;
}

/* パッチ解除時: 繰り返しを止めて素通しに戻す (バッファは残す) */
static void roll_release(void *s) {
    roll_t *r = (roll_t *)s;
    /* 【重要】ここで演奏状態を戻さない。戻すと出力が「ループ再生の途中」から
     * 「現在の入力」へ 1 サンプルで飛び、ホストのバイパスフェードより手前で
     * 不連続が起きてプツッと鳴る (TapeStop / Warp と同じ症状)。
     * 次のトリガー (engage) で頭から始め直す。 */
    r->released = 1;
}

/* ロード時: 1/16 のロールを、ノブを振り切ったときだけ作動させる */
static const sfx_load_preset_t ROLL_PRESET[] = {
    { "rate", 0.545455f, 0.181818f },   /* 1/4 → 1/32 (Triplet Off の一覧) */
    { "trigger", 1.000000f, 1.000000f },
    { "mix", 1.000000f, 1.000000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_roll = {
    .id = "roll", .name = "Roll",
    .n_params = 5, .params = P_ROLL,
    .create = roll_create, .destroy = roll_destroy,
    .set_param = roll_set_param, .set_tempo = roll_set_tempo,
    .process = roll_process, .reset = roll_reset,
    .format_value = roll_format, .step_count = roll_step_count,
    .release = roll_release,
    .keeps_history = 1,
    .load_preset = ROLL_PRESET,
    .set_history = roll_set_history,
};

/* ロード時: 1/4 を 1/2 ごとに掴み直す状態から、ノブを回すと
 * 刻みが 1/16、掴み直しが 1/8 へと細かくなり、Mix も上がっていく。 */
static const sfx_load_preset_t BEATREPEAT_PRESET[] = {
    { "rate", 0.363636f, 0.272727f },   /* 1/8 → 1/16 (Triplet Off の一覧) */
    { "interval", 0.632500f, 0.468090f },
    { "trigger", 1.000000f, 1.000000f },
    { "mix", 1.000000f, 1.000000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

const subfx_class_t subfx_beatrepeat = {
    .id = "beatrepeat", .name = "BeatRepeat",
    .n_params = 6, .params = P_BR,
    .create = roll_create, .destroy = roll_destroy,
    .set_param = br_set_param, .set_tempo = roll_set_tempo,
    .process = br_process, .reset = roll_reset,
    .format_value = br_format, .step_count = br_step_count,
    .release = roll_release,
    .keeps_history = 1,
    .load_preset = BEATREPEAT_PRESET,
    .set_history = roll_set_history,
};
