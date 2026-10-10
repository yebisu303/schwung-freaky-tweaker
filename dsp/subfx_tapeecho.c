/* subfx_tapeecho.c — Tape Echo (Insert / Send)
 *
 * BOSS RE-201 (Space Echo) をモデルにしたテープエコー + スプリングリバーブ。
 *
 * 【構造】
 *   3つの再生ヘッド (短・中・長) をテープ速度=Repeat Rate で連動させる。
 *   ヘッド間の比率は固定 (1 : 2 : 3)。Mode でどのヘッドを使うか選ぶ。
 *   フィードバック経路に「テープらしさ」を3つ入れる:
 *     ・ワウフラッター … 遅延時間をわずかに揺らす
 *     ・帯域の劣化     … LP + わずかな HP。繰り返すほど丸くなる
 *     ・サチュレーション … ソフトクリップ。Intensity を上げると自然に歪む
 *   Intensity は発振域まで上げられる (実機の特徴)。リミッタで暴走を抑える。
 *
 * 【スプリングリバーブ】
 *   短い遅延を複数並列にした簡易モデル。Echo/Reverb Bal で配合を決める。
 *   左端 = Echo のみ / 中央 = 両方 / 右端 = Reverb のみ。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

/* テープ質感の定数 (聴いて調整できるようここにまとめる) */
#define TE_MAX_MS        700.f    /* 最長ヘッドの上限 */
#define TE_MIN_MS        40.f
#define TE_WOW_HZ        0.7f     /* ワウの周期 */
#define TE_WOW_DEPTH     0.0012f  /* 遅延時間に対する揺れ幅 (0.12%) */
#define TE_FLUTTER_HZ    6.5f
#define TE_FLUTTER_DEPTH 0.0003f
#define TE_FB_LP_HZ      3200.f   /* フィードバックのローパス */
#define TE_FB_HP_HZ      90.f     /* 低域のこもり防止 */
#define TE_FB_DRIVE      3.2f     /* サチュレーションの入力ゲイン (歪みの深さ) */
#define TE_FB_MAX        1.12f    /* Intensity 最大時のフィードバック (発振域まで)。
                                   * 音量の膨らみは te_sat() のゲイン補正で抑えるので、
                                   * 可変幅は実機同様に広く取る */
#define TE_LIMIT         0.9f     /* 発振時の上限 */
#define TE_MOTOR_MS      180.f    /* テープ速度が目標に追従する時定数。
                                   * Rate を変えたとき読み出し位置が滑らかに動き、
                                   * その間ピッチが「ぐにゃり」と変わる (実機のモーター挙動) */

/* ヘッド構成 (Mode 1..7) */
static const unsigned char TE_MODES[7] = {
    0x1, 0x2, 0x4,         /* Head1 / Head2 / Head3 */
    0x3, 0x6, 0x5,         /* 1+2 / 2+3 / 1+3 */
    0x7                    /* 1+2+3 */
};
static const char *TE_MODE_NAMES[7] = { "H1", "H2", "H3", "H1+2", "H2+3", "H1+3", "H123" };
#define TE_N_MODES 7

/* スプリングリバーブの並列遅延 (ms)。互いに素な長さで金属的な密度を出す */
static const float TE_SPRING_MS[4] = { 31.7f, 43.1f, 57.3f, 71.9f };

typedef struct {
    int sr;
    /* 自前バッファはフィードバック成分のみ。入力は共有履歴から読む。
     * (Delay と同じ分離。パンチインの瞬間から1発目が出る) */
    float *bufL, *bufR;
    int buflen, widx;
    const sfx_history_t *hist;
    float hist_gain, cur_hist_gain;   /* 履歴の取り込み量 (0 = 余韻のみ) */
    float fb_gain;                    /* テープ (FB成分) の読み出しゲイン。reset で 0、20ms で 1 へ */

    /* スプリング */
    float *spL[4], *spR[4];
    int splen[4], spidx[4];
    float sp_lp;

    float mode_n, rate_n, sync_n, inten_n, bal_n, mix_n, send_n, out_n, triplet_n;
    float bpm;

    float wow_ph, flut_ph;
    float cur_d3;             /* 現在の最長ヘッド遅延(サンプル)。目標へ滑らかに追従 */
    float fbL, fbR;           /* 前回のフィードバック出力 */
    float lpL, lpR, hpL, hpR;
    float rvL, rvR;           /* リバーブの内部状態 */
} te_t;

/* ---- パラメータ ---- */
static const sfx_param_desc_t P_INS[] = {
    { "mode",      "Mode",    "",   1.f, 7.f,   0.f,   0, 0, 1 },
    { "rate",      "RptRate", "ms", 40.f, 700.f, 0.35f, 2 },
    { "sync",      "Sync",    "",   0.f, 1.f,   0.f,   0, 0, 1 },   /* Common (v1.8.12: Morph から移動) */
    { "intensity", "Intensity", "%",  0.f, 100.f, 0.40f, 0 },
    { "balance",   "Bal",     "",   0.f, 1.f,   0.f,   0 },
    { "mix",       "Mix",     "%",  0.f, 100.f, 0.0f,  0 },
    { "out_gain",  "OutGain", "dB", 0.f, 2.f,   0.5f,  0 },
    { "triplet",   "Triplet", "",   0.f, 1.f,   0.f,   0, 0, 1 },   /* Common。Sync ON のときだけ表示 (v1.9.20) */
};
static const sfx_param_desc_t P_SND[] = {
    { "send",      "Send",    "%",  0.f, 100.f, 1.0f,  0 },   /* v1.9.34: 表示を % に (Delay / Reverb と揃える) */
    { "mode",      "Mode",    "",   1.f, 7.f,   0.f,   0, 0, 1 },
    { "rate",      "RptRate", "ms", 40.f, 700.f, 0.35f, 2 },
    { "sync",      "Sync",    "",   0.f, 1.f,   0.f,   0, 0, 1 },   /* Common (v1.8.12: Morph から移動) */
    { "intensity", "Intensity", "%",  0.f, 100.f, 0.40f, 0 },
    { "balance",   "Bal",     "",   0.f, 1.f,   0.f,   0 },
    { "return",    "Return",  "%",  0.f, 100.f, 0.5f,  0 },  /* v1.9.34: % 表示 (実際のゲインは 0〜1 倍。dB 表示は +6dB ずれていた) */
    { "triplet",   "Triplet", "",   0.f, 1.f,   0.f,   0, 0, 1 },   /* Common。Sync ON のときだけ表示 (v1.9.20) */
};

/* ロード時: Mix 0% → 100% (Insert) */
static const sfx_load_preset_t TE_INS_PRESET[] = {
    { "mode", 1.000000f, 0.985000f },
    { "rate", 0.454545f, 0.454545f },   /* 1/8D (Triplet Off の一覧で 5/11) */
    { "sync", 1.000000f, 1.000000f },
    { "intensity", 0.405000f, 0.405000f },
    { "balance", 0.402500f, 0.402500f },
    { "mix", 0.000000f, 1.000000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

static int te_mode(float n) {
    int i = (int)(sfx_clamp01(n) * (TE_N_MODES - 1) + 0.5f);
    if (i < 0) i = 0;
    if (i >= TE_N_MODES) i = TE_N_MODES - 1;
    return i;
}
/* Repeat Rate → 最長ヘッド(Head3)の遅延ms。sync時は拍長 */
static float te_base_ms(const te_t *t) {
    if (t->sync_n >= 0.5f) {
        /* v1.9.10: Delay と同じく連続に解釈する (開始・終了はホストが音符に揃える。syncable = 2) */
        float quarters = sfx_div_q_smooth(t->rate_n, sfx_triplet_on(t->triplet_n));
        float ms = quarters * (60000.f / (t->bpm > 20.f ? t->bpm : 120.f));
        if (ms < TE_MIN_MS) ms = TE_MIN_MS;
        if (ms > TE_MAX_MS) ms = TE_MAX_MS;
        return ms;
    }
    return TE_MIN_MS + (TE_MAX_MS - TE_MIN_MS) * sfx_clamp01(t->rate_n);
}

static void *te_create(int sr) {
    te_t *t = (te_t *)calloc(1, sizeof(te_t));
    t->sr = sr;
    t->buflen = (int)(TE_MAX_MS * 1.05f * 0.001f * sr) + 64;
    t->bufL = (float *)calloc((size_t)t->buflen, sizeof(float));
    t->bufR = (float *)calloc((size_t)t->buflen, sizeof(float));
    for (int i = 0; i < 4; i++) {
        t->splen[i] = (int)(TE_SPRING_MS[i] * 0.001f * sr);
        t->spL[i] = (float *)calloc((size_t)t->splen[i], sizeof(float));
        t->spR[i] = (float *)calloc((size_t)t->splen[i], sizeof(float));
    }
    t->mode_n = 0.f; t->rate_n = 0.35f; t->inten_n = 0.4f;
    t->bal_n = 0.f; t->mix_n = 0.f; t->send_n = 1.f; t->out_n = 0.5f;
    t->bpm = 120.f;
    t->hist_gain = 1.f; t->cur_hist_gain = 1.f; t->fb_gain = 1.f;
    return t;
}
static void te_destroy(void *s) {
    te_t *t = (te_t *)s; if (!t) return;
    free(t->bufL); free(t->bufR);
    for (int i = 0; i < 4; i++) { free(t->spL[i]); free(t->spR[i]); }
    free(t);
}
static void te_reset(void *s) {
    te_t *t = (te_t *)s;
    /* テープバッファは memset しない (Delay と同じ理由: swap 時にオーディオスレッドで
     * 大きな memset を行うとドロップアウトになる)。読み出しゲインを 0 から立ち上げ直す。
     * スプリングは小さいので消してよい。 */
    t->fb_gain = 0.f;
    for (int i = 0; i < 4; i++) {
        memset(t->spL[i], 0, (size_t)t->splen[i] * sizeof(float));
        memset(t->spR[i], 0, (size_t)t->splen[i] * sizeof(float));
        t->spidx[i] = 0;
    }
    t->widx = 0; t->fbL = t->fbR = 0.f;
    t->cur_d3 = 0.f;
    t->lpL = t->lpR = t->hpL = t->hpR = 0.f;
    t->rvL = t->rvR = 0.f;
}
static void te_set_tempo(void *s, float bpm) { ((te_t *)s)->bpm = bpm; }
static void te_set_history(void *s, const sfx_history_t *h) { ((te_t *)s)->hist = h; }
static void te_set_history_gain(void *s, float g) { ((te_t *)s)->hist_gain = g; }

static void te_set_ins(void *s, int i, float n) {
    te_t *t = (te_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: t->mode_n = n; break;
        case 1: t->rate_n = n; break;
        case 2: t->sync_n = n; break;
        case 3: t->inten_n = n; break;
        case 4: t->bal_n = n; break;
        case 5: t->mix_n = n; break;
        case 7: t->triplet_n = n; break;
        default: break;   /* 6 = out_gain はホスト */
    }
}
static void te_set_snd(void *s, int i, float n) {
    te_t *t = (te_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: t->send_n = n; break;
        case 1: t->mode_n = n; break;
        case 2: t->rate_n = n; break;
        case 3: t->sync_n = n; break;
        case 4: t->inten_n = n; break;
        case 5: t->bal_n = n; break;
        case 7: t->triplet_n = n; break;
        default: break;   /* 6 = return はホスト */
    }
}

/* 書き込み位置から delay サンプル過去を線形補間で読む */
static inline float te_tap(const float *buf, int len, int widx, float delay) {
    float rp = (float)widx - delay;
    while (rp < 0) rp += (float)len;
    while (rp >= len) rp -= (float)len;
    int i0 = (int)rp;
    int i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = rp - (float)i0;
    return buf[i0] + (buf[i1] - buf[i0]) * fr;
}
/* ソフトクリップ (テープの飽和)。
 * 【重要】素の x/(1+|x|) は入力を上げるほど出力が頭打ちになり、
 * 結果として音量が大きく変わってしまう。Saturator と同じ考え方で、
 * ドライブぶんのゲインを打ち消す補正を掛けて音量を揃える。 */
static inline float te_sat(float x) {
    const float d = TE_FB_DRIVE;
    /* x/(1+|x|) は小信号で利得 d になるので、1/d を掛けて打ち消す。
     * これで「ドライブを上げても音量は変わらず歪みだけ増える」状態になる。 */
    return ((x * d) / (1.f + fabsf(x * d))) / d;
}

/* 共通処理。wet を作って呼び出し側で混ぜる。
 * hist_off: 共有履歴で「サンプル n の遅延音」を読むときの基準オフセット
 *           (ホストは今ブロックを書き終えた後に process を呼ぶ)。 */
static inline float te_head(const te_t *t, const float *fbbuf, const float *histbuf,
                            int hist_len, int hist_widx, double hist_off, double delay) {
    float v = te_tap(fbbuf, t->buflen, t->widx, (float)delay) * t->fb_gain;
    if (histbuf) v += sfx_hist_tap(histbuf, hist_len, hist_widx, hist_off + delay) * t->cur_hist_gain;
    return v;
}
static void te_run(te_t *t, const float *inL, const float *inR,
                   float *wetL, float *wetR, int frames) {
    const sfx_history_t *h = t->hist;
    const float *hL = h ? h->L : 0, *hR = h ? h->R : 0;
    int hlen = h ? h->len : 0, hw = h ? h->widx : 0;
    const float sr = (float)t->sr;
    unsigned heads = TE_MODES[te_mode(t->mode_n)];
    float base_ms = te_base_ms(t);
    /* ヘッド比 1:2:3 を最長=base に合わせる。
     * 目標遅延へは一気に飛ばず、モーターの時定数で追従させる。
     * これで Rate を回したとき読み出し位置が連続的に動き、ピッチが滑らかに変わる。 */
    float target_d3 = base_ms * 0.001f * sr;
    if (t->cur_d3 <= 0.f) t->cur_d3 = target_d3;   /* 初回は即座に合わせる */
    float motor_a = 1.f - expf(-1.f / (TE_MOTOR_MS * 0.001f * sr));
    int nheads = ((heads & 1) != 0) + ((heads & 2) != 0) + ((heads & 4) != 0);
    float head_gain = nheads > 0 ? 1.f / sqrtf((float)nheads) : 0.f;

    float fb = TE_FB_MAX * sfx_clamp01(t->inten_n);
    float lp_a = 1.f - expf(-2.f * (float)M_PI * TE_FB_LP_HZ / sr);
    float hp_a = 1.f - expf(-2.f * (float)M_PI * TE_FB_HP_HZ / sr);
    float wow_inc  = 2.f * (float)M_PI * TE_WOW_HZ / sr;
    float flut_inc = 2.f * (float)M_PI * TE_FLUTTER_HZ / sr;
    float sp_lp_a = 1.f - expf(-2.f * (float)M_PI * 4500.f / sr);

    /* Echo / Reverb の配合。左端=Echoのみ, 右端=Reverbのみ */
    float bal = sfx_clamp01(t->bal_n);
    float g_echo = cosf(bal * 1.5707963f);
    float g_rev  = sinf(bal * 1.5707963f);

    float hg_a = 1.f - expf(-1.f / (0.010f * sr));
    float fg_a = 1.f - expf(-1.f / (0.020f * sr));

    for (int n = 0; n < frames; n++) {
        t->cur_hist_gain += hg_a * (t->hist_gain - t->cur_hist_gain);
        t->fb_gain += fg_a * (1.f - t->fb_gain);
        /* テープの揺れ (ワウ + フラッター) を遅延時間に乗せる */
        t->wow_ph += wow_inc; if (t->wow_ph > 6.2831853f) t->wow_ph -= 6.2831853f;
        t->flut_ph += flut_inc; if (t->flut_ph > 6.2831853f) t->flut_ph -= 6.2831853f;
        float mod = 1.f + TE_WOW_DEPTH * sinf(t->wow_ph) + TE_FLUTTER_DEPTH * sinf(t->flut_ph);

        /* モーターの追従 (サンプルごとに目標へ近づける) */
        t->cur_d3 += motor_a * (target_d3 - t->cur_d3);
        float d3 = t->cur_d3;
        float d2 = d3 * (2.f / 3.f);
        float d1 = d3 * (1.f / 3.f);

        /* 各ヘッドから読む */
        float eL = 0.f, eR = 0.f;
        double hoff = (double)(frames - n);
        if (heads & 1) { eL += te_head(t, t->bufL, hL, hlen, hw, hoff, d1 * mod); eR += te_head(t, t->bufR, hR, hlen, hw, hoff, d1 * mod); }
        if (heads & 2) { eL += te_head(t, t->bufL, hL, hlen, hw, hoff, d2 * mod); eR += te_head(t, t->bufR, hR, hlen, hw, hoff, d2 * mod); }
        if (heads & 4) { eL += te_head(t, t->bufL, hL, hlen, hw, hoff, d3 * mod); eR += te_head(t, t->bufR, hR, hlen, hw, hoff, d3 * mod); }
        eL *= head_gain; eR *= head_gain;

        /* フィードバック経路: 帯域劣化 → サチュレーション → リミット */
        float fL = eL, fR = eR;
        t->lpL += lp_a * (fL - t->lpL); t->lpR += lp_a * (fR - t->lpR);
        t->hpL += hp_a * (t->lpL - t->hpL); t->hpR += hp_a * (t->lpR - t->hpR);
        fL = te_sat(t->lpL - t->hpL) * fb;
        fR = te_sat(t->lpR - t->hpR) * fb;
        if (fL > TE_LIMIT) fL = TE_LIMIT;
        if (fL < -TE_LIMIT) fL = -TE_LIMIT;
        if (fR > TE_LIMIT) fR = TE_LIMIT;
        if (fR < -TE_LIMIT) fR = -TE_LIMIT;

        /* テープへ書き込み。入力は共有履歴にあるのでフィードバックだけ。
         * 共有履歴が無いとき (単体テスト) は入力も足す。 */
        t->bufL[t->widx] = (h ? 0.f : inL[n]) + fL;
        t->bufR[t->widx] = (h ? 0.f : inR[n]) + fR;
        if (++t->widx >= t->buflen) t->widx = 0;

        /* スプリングリバーブ: エコー出力と入力を並列遅延へ */
        float rin_L = 0.5f * (inL[n] + eL), rin_R = 0.5f * (inR[n] + eR);
        float rL = 0.f, rR = 0.f;
        for (int k = 0; k < 4; k++) {
            float oL = t->spL[k][t->spidx[k]], oR = t->spR[k][t->spidx[k]];
            rL += oL; rR += oR;
            t->spL[k][t->spidx[k]] = rin_L + oL * 0.55f;
            t->spR[k][t->spidx[k]] = rin_R + oR * 0.55f;
            if (++t->spidx[k] >= t->splen[k]) t->spidx[k] = 0;
        }
        rL *= 0.22f; rR *= 0.22f;
        t->rvL += sp_lp_a * (rL - t->rvL);   /* スプリングの金属的な高域を少し落とす */
        t->rvR += sp_lp_a * (rR - t->rvR);

        float oL = eL * g_echo + t->rvL * g_rev;
        float oR = eR * g_echo + t->rvR * g_rev;
        /* 発振時に3ヘッド合算が1.0を大きく超えないよう、出力もソフトに抑える */
        wetL[n] = oL / (1.f + 0.35f * fabsf(oL));
        wetR[n] = oR / (1.f + 0.35f * fabsf(oR));
    }
}

static void te_process_ins(void *s, float *L, float *R, int frames) {
    te_t *t = (te_t *)s;
    float wetL[512], wetR[512];
    int off = 0;
    while (off < frames) {
        int n = frames - off; if (n > 512) n = 512;
        te_run(t, L + off, R + off, wetL, wetR, n);
        /* 等パワーの Mix (Delay と同じ理由) */
        float g_dry = cosf(t->mix_n * 1.5707963f), g_wet = sinf(t->mix_n * 1.5707963f);
        for (int i = 0; i < n; i++) {
            L[off + i] = L[off + i] * g_dry + wetL[i] * g_wet;
            R[off + i] = R[off + i] * g_dry + wetR[i] * g_wet;
        }
        off += n;
    }
}
static void te_process_snd(void *s, float *L, float *R, int frames) {
    te_t *t = (te_t *)s;
    float wetL[512], wetR[512], inL[512], inR[512];
    int off = 0;
    while (off < frames) {
        int n = frames - off; if (n > 512) n = 512;
        float g = sfx_in_gain(t->send_n);
        for (int i = 0; i < n; i++) { inL[i] = L[off + i] * g; inR[i] = R[off + i] * g; }
        te_run(t, inL, inR, wetL, wetR, n);
        for (int i = 0; i < n; i++) { L[off + i] = wetL[i]; R[off + i] = wetR[i]; }
        off += n;
    }
}

static void te_format_common(te_t *t, int which, float n, char *buf, int len) {
    switch (which) {
        case 0: snprintf(buf, (size_t)len, "%s", TE_MODE_NAMES[te_mode(n)]); break;
        case 1:
            if (t && t->sync_n >= 0.5f)
                snprintf(buf, (size_t)len, "%s", sfx_div_name(n, sfx_triplet_on(t->triplet_n), 0));
            else
                snprintf(buf, (size_t)len, "%.0fms", TE_MIN_MS + (TE_MAX_MS - TE_MIN_MS) * n);
            break;
        case 2: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "ON" : "OFF"); break;
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 4:
            if (n < 0.03f) snprintf(buf, (size_t)len, "Echo");
            else if (n > 0.97f) snprintf(buf, (size_t)len, "Reverb");
            else snprintf(buf, (size_t)len, "E%.0f/R%.0f", (1.f - n) * 100.f, n * 100.f);
            break;
        default: buf[0] = 0; break;
    }
}
static void te_format_ins(void *s, int i, float n, char *buf, int len) {
    n = sfx_clamp01(n);
    if (i <= 4) { te_format_common((te_t *)s, i, n, buf, len); return; }
    if (i == 5) { snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); return; }
    if (i == 6) { sfx_format_gain(buf, len, sfx_out_gain(n)); return; }
    if (i == 7) { snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); return; }
    buf[0] = 0;
}
static void te_format_snd(void *s, int i, float n, char *buf, int len) {
    n = sfx_clamp01(n);
    /* Send / Return は % (v1.9.34、Delay / Reverb と揃えた)。どちらもホストが 0〜1 倍で掛ける。
     * 以前の Return の dB 表示は OutGain 用の 0〜2 倍で計算していたため、実際より +6dB 大きく出ていた (最大 +6.0dB と出て実際は 0dB) */
    if (i == 0 || i == 6) { snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); return; }
    if (i >= 1 && i <= 5) { te_format_common((te_t *)s, i - 1, n, buf, len); return; }
    if (i == 7) { snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); return; }
    buf[0] = 0;
}
/* Triplet は Sync ON のときだけ見せる。末尾にあるので隠れても他のノブは動かない (v1.9.20) */
static int te_param_visible(void *s, int idx) {
    te_t *t = (te_t *)s;
    return (idx == 7) ? (t->sync_n >= 0.5f) : 1;
}
static int te_step_count_ins(void *s, int param) {
    te_t *t = (te_t *)s;
    return (param == 1 && t->sync_n >= 0.5f) ? sfx_div_count(sfx_triplet_on(t->triplet_n), 0) : 0;
}
static int te_step_count_snd(void *s, int param) {
    te_t *t = (te_t *)s;
    return (param == 2 && t->sync_n >= 0.5f) ? sfx_div_count(sfx_triplet_on(t->triplet_n), 0) : 0;
}

const subfx_class_t subfx_tapeecho_insert = {
    .id = "tapeecho", .name = "TapeEcho(Insert)",
    .n_params = 8, .params = P_INS,
    .create = te_create, .destroy = te_destroy,
    .set_param = te_set_ins, .set_tempo = te_set_tempo,
    .process = te_process_ins, .reset = te_reset,
    .format_value = te_format_ins,
    .param_visible = te_param_visible, .step_count = te_step_count_ins,
    .load_preset = TE_INS_PRESET,
    .has_tail = 1,
    .set_history = te_set_history,
    .set_history_gain = te_set_history_gain,
};
const subfx_class_t subfx_tapeecho_send = {
    .id = "tapeecho_send", .name = "TapeEcho(Send)",
    .n_params = 8, .params = P_SND,
    .create = te_create, .destroy = te_destroy,
    .set_param = te_set_snd, .set_tempo = te_set_tempo,
    .process = te_process_snd, .reset = te_reset,
    .format_value = te_format_snd,
    .param_visible = te_param_visible, .step_count = te_step_count_snd,
    /* Send 版は共有履歴を使わない。
     * 履歴から読むと「パンチインした瞬間に過去の音が出てくる」動作になるが、
     * Send は原音を残したまま重ねる使い方なので、押してから送る方が自然。 */
};
