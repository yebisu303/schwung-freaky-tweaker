/* subfx_codec.c — Lo-Fi Codec (Insert)
 *
 * 極端に低いビットレートの MP3 や、昔の低速回線のネットラジオで聞こえる
 * 「シュワシュワ」「キラキラ」した劣化感を再現する。
 *
 * 【実際のコーデックで起きていること】
 *   1. 帯域を複数のバンドに分け、各バンドをビット数の少ない値で量子化する。
 *      量子化誤差がバンドごとに独立に出るため、金属的なざらつきになる
 *   2. ビットレートが足りないと高域から切り捨てられる (ローパス)
 *   3. 短いフレーム単位で処理するので、フレーム境界で量子化の粗さが
 *      切り替わり、「シュワ、シュワ」と揺れて聞こえる
 *   4. 低域の位相がずれ、音像がふわふわする
 *
 * 【ここでの実装】
 *   周波数分割は 4 バンドの簡易フィルタバンクで行い、各バンドを
 *   フレーム(数十ms)ごとに決まる粗さで量子化する。
 *   フレームごとの粗さは信号の大きさに反応させ、静かな部分ほど粗くなる
 *   (実際のコーデックがビットを割り当てられない状態)。
 *   高域バンドはビットレートに応じて丸ごと落とす。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"
#include "blur.h"

/* Blur の窓の長さ (サンプル、2 のべき)。遅れ = これ - 1 サンプル。
 * 64 / 128 / 256 / 512 をユーザーが実機で聴き比べ、512 (11.6ms) に決定 (2026-12-04)。短いほど低い単音に効かなくなる
 * (ピーク検出がビン 2 以上なので、512 で約 172Hz 未満、256 で約 345Hz 未満、128 で約 690Hz 未満が素通し) */
#ifndef CD_BLUR_N
#define CD_BLUR_N 512
#endif

#define CD_N_BANDS 4
/* バンドの区切り (Hz)。上から順に落ちていく */
static const float CD_SPLIT_HZ[CD_N_BANDS - 1] = { 300.f, 1200.f, 4000.f };

typedef struct {
    int sr;
    float bitrate_n, warble_n, hf_n, blur_n, mix_n;
    /* Blur 用の位相スミア (L/R)。Wet をここに通してから Mix する。
     * v1.10.0 試作: pvoc (窓 2048、遅れ 58ms) をやめ、窓の短い専用の STFT (blur.c) にした。遅れ = CD_BLUR_N - 1 サンプル */
    blur_t pvL, pvR;
    float *wetL, *wetR;             /* 1 ブロックぶんの Wet を溜める */
    float *blrL, *blrR;             /* ボコーダを通した Wet */


    /* フィルタバンク (1極LPの差分で帯域を作る) */
    float lpL[CD_N_BANDS - 1], lpR[CD_N_BANDS - 1];

    /* フレーム制御 */
    int   frame_len, frame_pos;
    float band_step[CD_N_BANDS];      /* このフレームの量子化ステップ */
    float band_env[CD_N_BANDS];       /* バンドの包絡 (粗さの決定に使う) */
    unsigned rng;

    /* 高域の揺れ (位相のふらつきを模した短い可変遅延) */
    float *dlyL, *dlyR; int dlylen, dlyw;
    double wobble_ph;
    float outlpL, outlpR;
} cd_t;

static const sfx_param_desc_t P[] = {
    /* 既定値は従来と同じ音 (32kbps / 5.7kHz) になる位置。レンジを広げたぶん値がずれる */
    { "bitrate",  "Bitrate",  "kbps", 8.f, 320.f, 0.376f, 0 },
    { "warble",   "Warble",   "%",    0.f, 100.f, 0.5f,  0 },
    { "hf_cut",   "HF Cut",   "Hz",   2000.f, 44100.f, 0.336f, 0 },
    /* Blur: 位相ボコーダを比 1.0 からわずかにずらして通し、位相の食い違いで濁らせる。
     * Looper の旧アルゴリズム (v1.0.1) で「BPM を 0.1 変えただけで濁る」と評された
     * 音を、意図的に使う。0% = 素通し (ボコーダをバイパス)、100% = 明らかに壊れた音。 */
    { "blur",     "Blur",     "%",    0.f, 100.f, 0.0f,  0 },
    { "mix",      "Mix",      "%",    0.f, 100.f, 0.0f,  0 },
    { "out_gain", "OutGain",  "dB",   0.f, 2.f,   0.5f,  0 },
};

/* ロード時: 高ビットレート(きれい)から極端に低い方へ、Mix 0→100 */
static const sfx_load_preset_t CD_PRESET[] = {
    { "bitrate", 1.000000f, 0.564000f },   /* 320kbps (無加工) → 64kbps */
    { "warble", 0.500000f, 0.100000f },
    { "hf_cut", 1.000000f, 0.297000f },    /* 44.1kHz (無加工) → 5kHz */
    { "blur", 0.000000f, 0.600000f },      /* Blur も morph 対象に (v1.8.2) */
    { "mix", 0.000000f, 1.000000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

static float cd_bitrate_kbps(float n) {
    /* 対数: 8〜320kbps。低い側を細かく。
     * 上限を 128 → 320 に広げた (v1.8.2)。128kbps だと 9bit 相当の量子化が残り、
     * 全パラメータを低くしても原音と違って聞こえた。320kbps は 16bit 相当 = 無加工。 */
    return 8.f * powf(40.f, sfx_clamp01(n));
}
static float cd_hf_hz(float n) {
    /* 2k〜44.1kHz。上限をナイキストより上へ広げた (v1.8.2)。
     * 16kHz だと最大でも高域がわずかに落ち、原音と同じにならなかった。 */
    return 2000.f * powf(22.05f, sfx_clamp01(n));
}

static void *cd_create(int sr) {
    cd_t *c = (cd_t *)calloc(1, sizeof(cd_t));
    c->sr = sr;
    c->bitrate_n = P[0].def_norm; c->warble_n = P[1].def_norm;
    c->hf_n = P[2].def_norm; c->blur_n = P[3].def_norm; c->mix_n = P[4].def_norm;
    c->frame_len = (int)(0.026f * sr);      /* MP3 のフレーム ≒ 26ms */
    blur_init(&c->pvL, CD_BLUR_N); blur_init(&c->pvR, CD_BLUR_N);
    c->wetL = (float *)calloc(1024, sizeof(float));
    c->wetR = (float *)calloc(1024, sizeof(float));
    c->blrL = (float *)calloc(1024, sizeof(float));
    c->blrR = (float *)calloc(1024, sizeof(float));
    c->rng = 0x9E3779B9u;
    c->dlylen = (int)(0.004f * sr) + 8;     /* 最大 4ms の揺れ */
    c->dlyL = (float *)calloc((size_t)c->dlylen, sizeof(float));
    c->dlyR = (float *)calloc((size_t)c->dlylen, sizeof(float));
    for (int b = 0; b < CD_N_BANDS; b++) c->band_step[b] = 1.f / 256.f;
    return c;
}
static void cd_destroy(void *s) {
    cd_t *c = (cd_t *)s; if (!c) return;
    free(c->wetL); free(c->wetR); free(c->blrL); free(c->blrR);
    free(c->dlyL); free(c->dlyR); free(c);
}
static void cd_reset(void *s) {
    cd_t *c = (cd_t *)s;
    memset(c->lpL, 0, sizeof c->lpL); memset(c->lpR, 0, sizeof c->lpR);
    memset(c->band_env, 0, sizeof c->band_env);
    memset(c->dlyL, 0, (size_t)c->dlylen * sizeof(float));
    blur_reset(&c->pvL); blur_reset(&c->pvR);
    memset(c->dlyR, 0, (size_t)c->dlylen * sizeof(float));
    c->frame_pos = 0; c->dlyw = 0; c->outlpL = c->outlpR = 0.f;
}
static void cd_set_param(void *s, int i, float n) {
    cd_t *c = (cd_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: c->bitrate_n = n; break;
        case 1: c->warble_n = n; break;
        case 2: c->hf_n = n; break;
        case 3: c->blur_n = n; break;
        case 4: c->mix_n = n; break;
        default: break;   /* 4 = out_gain はホスト */
    }
}

static inline float quantize(float x, float step) {
    /* ステップ幅で丸める。step が大きいほど粗い */
    return step * floorf(x / step + 0.5f);
}

/* フレーム頭で各バンドの量子化ステップを決める。
 * ビットレートが低いほど、また信号が小さいほど粗くする。
 * 乱数を少し混ぜて、フレームごとに粗さが揺れる感じを出す。 */
static void cd_new_frame(cd_t *c) {
    float kbps = cd_bitrate_kbps(c->bitrate_n);
    /* 128kbps ≒ 9bit相当、8kbps ≒ 3bit相当。
     * 中間域でも変化が分かるよう、ビット数はビットレートの対数に比例させる */
    /* 8kbps ≒ 3bit 相当、320kbps ≒ 16bit 相当 (= int16 そのままなので無加工) */
    float bits_base = 3.f + 13.f * logf(kbps / 8.f) / logf(40.f);
    for (int b = 0; b < CD_N_BANDS; b++) {
        c->rng = c->rng * 1664525u + 1013904223u;
        float jitter = ((float)((c->rng >> 8) & 0xFFFF) / 65535.f - 0.5f) * 1.5f;
        /* 包絡が小さいバンドはビットを削られる (実機の割り当て挙動) */
        float env_db = 20.f * log10f(c->band_env[b] + 1e-5f);
        float starve = (env_db < -30.f) ? (-30.f - env_db) / 20.f : 0.f;
        /* 上のバンドほどビットを削られやすい (実機の心理音響モデルの傾向) */
        float band_penalty = 0.6f * (float)b;
        float bits = bits_base + jitter - starve * 2.f - band_penalty;
        if (bits < 1.5f) bits = 1.5f;
        if (bits > 12.f) bits = 12.f;
        c->band_step[b] = 1.f / powf(2.f, bits - 1.f);
    }
}

static void cd_process(void *s, float *L, float *R, int frames) {
    cd_t *c = (cd_t *)s;
    const float sr = (float)c->sr;
    float a[CD_N_BANDS - 1];
    for (int k = 0; k < CD_N_BANDS - 1; k++)
        a[k] = 1.f - expf(-2.f * (float)M_PI * CD_SPLIT_HZ[k] / sr);
    float env_a = 1.f - expf(-1.f / (0.010f * sr));
    float hf_a = 1.f - expf(-2.f * (float)M_PI * cd_hf_hz(c->hf_n) / sr);
    /* Bitrate が最大 = 無加工。量子化と HF Cut を飛ばす */
    int bypass_q = (sfx_clamp01(c->bitrate_n) > 0.999f);
    if (sfx_clamp01(c->hf_n) > 0.999f) hf_a = 1.f;      /* 係数 1 = 素通し */
    float kbps = cd_bitrate_kbps(c->bitrate_n);
    /* ビットレートが低いほど最上位バンドを落とす */
    float top_gain = (kbps < 48.f) ? (kbps - 8.f) / 40.f : 1.f;
    if (top_gain < 0.f) top_gain = 0.f;
    float warble = sfx_clamp01(c->warble_n);
    double wob_inc = 2.0 * M_PI * 2.3 / sr;        /* 揺れの周期 ≒ 2.3Hz */
    float mix = sfx_clamp01(c->mix_n);

    for (int n = 0; n < frames; n++) {
        if (c->frame_pos == 0) cd_new_frame(c);
        if (++c->frame_pos >= c->frame_len) c->frame_pos = 0;

        float inL = L[n], inR = R[n];
        /* --- バンド分割 (LP の差分) --- */
        float bandL[CD_N_BANDS], bandR[CD_N_BANDS];
        float prevL = inL, prevR = inR;
        for (int k = 0; k < CD_N_BANDS - 1; k++) {
            c->lpL[k] += a[k] * (inL - c->lpL[k]);
            c->lpR[k] += a[k] * (inR - c->lpR[k]);
        }
        /* band0 = 最低域 ... band3 = 最高域 */
        bandL[0] = c->lpL[0];              bandR[0] = c->lpR[0];
        bandL[1] = c->lpL[1] - c->lpL[0];  bandR[1] = c->lpR[1] - c->lpR[0];
        bandL[2] = c->lpL[2] - c->lpL[1];  bandR[2] = c->lpR[2] - c->lpR[1];
        bandL[3] = prevL - c->lpL[2];      bandR[3] = prevR - c->lpR[2];

        /* --- 各バンドを量子化 ---
         * 【重要】Bitrate が最大のときは量子化そのものを飛ばし、入力をそのまま足す。
         * 16bit 相当でも丸めれば必ず量子化ノイズ (高域のサーッという音) が残る。
         * バンドに分けて足し戻すだけなら誤差は出ない (分割は差分なので完全再構成)。 */
        float outL = 0.f, outR = 0.f;
        if (bypass_q) {
            for (int b = 0; b < CD_N_BANDS; b++) {
                float m = 0.5f * (fabsf(bandL[b]) + fabsf(bandR[b]));
                c->band_env[b] += env_a * (m - c->band_env[b]);
                float g = (b == CD_N_BANDS - 1) ? top_gain : 1.f;
                outL += bandL[b] * g; outR += bandR[b] * g;
            }
        } else {
            for (int b = 0; b < CD_N_BANDS; b++) {
                float m = 0.5f * (fabsf(bandL[b]) + fabsf(bandR[b]));
                c->band_env[b] += env_a * (m - c->band_env[b]);
                float qL = quantize(bandL[b], c->band_step[b]);
                float qR = quantize(bandR[b], c->band_step[b]);
                float g = (b == CD_N_BANDS - 1) ? top_gain : 1.f;
                outL += qL * g; outR += qR * g;
            }
        }

        /* --- 高域の揺れ (位相のふらつき) ---
         * 短い可変遅延で高域だけをふらつかせ、「シュワシュワ」の
         * 揺れ感を出す。Warble で深さを決める。 */
        c->dlyL[c->dlyw] = outL; c->dlyR[c->dlyw] = outR;
        c->wobble_ph += wob_inc; if (c->wobble_ph > 6.2831853) c->wobble_ph -= 6.2831853;
        float d = 1.f + (float)(0.5 + 0.5 * sin(c->wobble_ph)) * warble * (float)(c->dlylen - 4);
        float rp = (float)c->dlyw - d;
        while (rp < 0) rp += (float)c->dlylen;
        while (rp >= (float)c->dlylen) rp -= (float)c->dlylen;   /* 上限側も折り返す */
        int i0 = (int)rp; if (i0 >= c->dlylen) i0 = c->dlylen - 1;
        int i1 = i0 + 1; if (i1 >= c->dlylen) i1 = 0;
        float fr = rp - (float)i0;
        float wL = c->dlyL[i0] + (c->dlyL[i1] - c->dlyL[i0]) * fr;
        float wR = c->dlyR[i0] + (c->dlyR[i1] - c->dlyR[i0]) * fr;
        if (++c->dlyw >= c->dlylen) c->dlyw = 0;
        /* 揺らすのは高域だけ。低域は元のまま足す */
        float hfL = wL - outL, hfR = wR - outR;
        outL = outL + hfL * warble; outR = outR + hfR * warble;

        /* --- HF Cut (ビットレート不足で高域が落ちる) --- */
        c->outlpL += hf_a * (outL - c->outlpL);
        c->outlpR += hf_a * (outR - c->outlpR);
        outL = c->outlpL; outR = c->outlpR;

        c->wetL[n] = outL; c->wetR[n] = outR;
    }

    /* --- Blur: Wet を位相ボコーダに通して濁らせる ---
     * 比を 1.0 から離すほど位相が食い違い、金属的なフェイズ感と高域の滲みが出る。
     * 比は固定せず、ゆっくり揺らす (固定だと濁りが一定で機械的に聞こえる)。
     * 0% なら通さない (レイテンシも乗らない)。 */
    float blur = sfx_clamp01(c->blur_n);
    if (blur > 0.001f) {
        /* 位相ボコーダは比が 1.0 から少しでも外れると一気に濁る (0.5% で -40dB)。
         * ずれの量だけでは「徐々に」にならないので、
         * **濁った音と元の Wet をブレンドする量**で効きを付ける。
         *   0〜100%: ブレンド 0 → 1 (前半は薄く混ざり、後半で置き換わる)
         *   ずれの量も 1% → 12% へ広げ、100% で明らかに壊れた音にする */
        /* 【v1.8.2】ピッチを変えずに濁らせる。
         * 比を離す方式 (v1.8.1) は 50% を超えると音程の変化が聞こえた。
         * 比は 1.0 に固定し、代わりに**合成位相をランダムにずらす** (位相スミア)。
         * 周波数は触らないのでピッチはそのまま、ビン同士の位相関係だけが崩れる。 */
        /* 0..1 では 100% でも -24dB 止まりだったので、上限を広げて確実に壊す。
         * 振幅まで乱す案 (v1.8.3) は音の変わり方が好ましくなかったので、
         * 位相だけを乱す方式に戻した (v1.8.4)。 */
        float sm = blur * 3.f;
        blur_set_smear(&c->pvL, sm);
        blur_set_smear(&c->pvR, sm);
        /* 元の Wet を取っておき、ボコーダ出力と混ぜる */
        blur_process(&c->pvL, c->wetL, c->blrL, frames);
        blur_process(&c->pvR, c->wetR, c->blrR, frames);
        float k = blur;                                          /* ブレンド量 */
        for (int n = 0; n < frames; n++) {
            c->wetL[n] = c->wetL[n] * (1.f - k) + c->blrL[n] * k;
            c->wetR[n] = c->wetR[n] * (1.f - k) + c->blrR[n] * k;
        }
    }

    for (int n = 0; n < frames; n++) {
        /* ここでの inL/inR は上のループで消費済みなので、L/R (入力そのまま) を使う */
        L[n] = L[n] * (1.f - mix) + c->wetL[n] * mix;
        R[n] = R[n] * (1.f - mix) + c->wetR[n] * mix;
    }
}

static void cd_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: snprintf(buf, (size_t)len, "%.0fkbps", cd_bitrate_kbps(n)); break;
        case 1: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 2: {
            float hz = cd_hf_hz(n);
            snprintf(buf, (size_t)len, "%.1fkHz", hz / 1000.f);
            break;
        }
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 4: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 5: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}

const subfx_class_t subfx_codec = {
    .id = "codec", .name = "Lo-Fi Codec",
    .n_params = 6, .params = P,
    .create = cd_create, .destroy = cd_destroy,
    .set_param = cd_set_param, .set_tempo = 0,
    .process = cd_process, .reset = cd_reset,
    .format_value = cd_format,
    .load_preset = CD_PRESET,
};
