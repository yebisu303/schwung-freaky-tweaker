/* subfx_particulizer.c — Particulizer (Insert)
 *
 * Rate で決めた周期でグレイン (短い断片) を切り出し、Hann 窓で重ねて鳴らす
 * グラニュラーエフェクト。断片は共有入力履歴 (過去 20 秒) から読むので、
 * パンチインした瞬間から「直前の音」が粒になる。
 *
 * 【パラメータ】
 *   Rate    … グレイン生成の周期。Sync ON なら拍長テーブル、OFF なら 10〜2000ms
 *   Size    … グレイン 1 個の長さ 5〜1000ms。Rate より短いと粒の間に隙間ができ、
 *             長いと粒が重なって滑らかになる (最大 PZ_MAX_VOICES 個まで同時)
 *   Pitch   … (Common) グレインの再生速度 (-12〜+12 半音、1 ノッチ = 1 半音)。
 *             v1.8.10 で Morph から Common へ移した (モーフィング中に半音が飛ぶより固定の方が使いやすい)
 *   Spray   … 切り出し位置のランダムなばらつき。0% = 常に直近、100% = 最大 1 秒前まで
 *   Reverse … 各グレインを逆再生する確率 (0% = 全て順、100% = 全て逆)
 *   Mix     … 原音とのバランス (等パワー)
 *   OutGain
 *   Sync    … (Common) Rate の解釈。ON = 拍同期
 *   Stereo Width … (Common) 粒ごとにランダムなパンを振る幅。0% = 全てセンター、
 *             100% = 左右いっぱいまで。等パワー (センター = 1、端 = √2) なので
 *             振っても音量感が変わらない。L/R は同じ断片を読む (原音のステレオ感は保つ)
 *
 * 【グレインの読み方】
 *   生成時刻の「今」(anchor) を基準に、Spray ぶん過去へずらした位置 D から
 *     順再生: [anchor - D - len×ratio, anchor - D] を前へ読む
 *     逆再生: anchor - D から後ろへ読む
 *   ratio = 2^(Pitch/12)。読み出し区間は常に過去なので、履歴の範囲に収まる
 *   (最大 1s + 1s × 2 = 3s、履歴は 20s)。
 *
 * 【タイミング】
 *   Sync ON で走行中は set_phase のシーケンサ位相に従い、拍の頭でグレインを出す
 *   (自前で数えると位相が揃わず、長く鳴らすほどズレが開く)。
 *   停止中 / Sync OFF は自前の累積器。Rate の変更は次のグレインから効く。
 *   Size / Pitch / Spray / Reverse は生成時に確定させ、鳴っている粒は変えない
 *   (途中で変えるとジッパーノイズが出る)。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

#define PZ_MAX_VOICES 16
#define PZ_SPRAY_MAX_MS 1000.f
#define PZ_OWN_SEC 4.f           /* 共有履歴が無いとき (単体テスト) の自前バッファ */

typedef struct {
    int    active;
    double rp;       /* 読み出し位置 (リング上の絶対位置、小数) */
    double step;     /* 1 出力サンプルあたりの進み (±ratio) */
    int    len;      /* 出力長 (サンプル) */
    int    k;        /* 経過 */
    float  wnorm;    /* 2π/len */
    float  gl, gr;   /* パン (等パワー、センターで 1/1) */
    unsigned age;    /* スティール用 */
} pz_grain_t;

typedef struct {
    int sr;
    /* パラメータ (正規化値) */
    float rate_n, size_n, pitch_n, spray_n, rev_n, mix_n, sync_n, width_n, triplet_n;
    float bpm;
    /* 履歴 */
    const sfx_history_t *hist;
    float hist_gain, cur_hist_gain;
    float *ownL, *ownR; int ownlen, ownw;    /* 共有履歴が無いときの代用 */
    /* スケジューラ */
    double next_in;      /* 次のグレインまでのサンプル数 (自前累積器) */
    double host_pos16;   /* シーケンサ位相 (16分単位) */
    int    host_running;
    double last_unit;    /* Sync 走行中: 最後に出した「単位」番号 (-1 = まだ) */
    /* 音声 */
    pz_grain_t g[PZ_MAX_VOICES];
    unsigned age_ctr;
    unsigned rng;
    float cur_wet;       /* Mix のスムージング */
    /* 診断 (テスト用) */
    long spawned, spawned_rev;
} pz_t;

static const sfx_param_desc_t P[] = {
    { "rate",     "Rate",    "ms", 10.f,   2000.f, 0.2727f, 1 },
    { "size",     "Size",    "ms", 5.f,    1000.f, 0.52f, 0 },
    { "pitch",    "Pitch",   "st", -12.f,  12.f,   0.5f,  0, 0, 1 },   /* Common */
    { "spray",    "Spray",   "%",  0.f,    100.f,  0.0f,  0 },
    { "reverse",  "Reverse", "%",  0.f,    100.f,  0.0f,  0 },
    { "mix",      "Mix",     "%",  0.f,    100.f,  0.0f,  0 },
    { "out_gain", "OutGain", "dB", 0.f,    2.f,    0.5f,  0 },
    /* Common: モーフィングしない単一値。v1.9.20 で Sync を Stereo Width の後ろへ移した
     * (Triplet は Sync OFF で隠れるので、その後ろに他の項目が来ないように Sync / Triplet を末尾に置く) */
    { "width",    "Stereo Width", "%", 0.f, 100.f,  0.0f,  0, 0, 1 },
    { "sync",     "Sync",    "",   0.f,    1.f,    1.0f,  0, 0, 1 },
    { "triplet",  "Triplet", "",   0.f,    1.f,    0.0f,  0, 0, 1 },   /* Sync ON のときだけ表示 */
};

/* ロード時: 1/16 の粒、Size 80ms。ノブを回すと Mix が上がり、粒が散って半分が逆再生になる */
static const sfx_load_preset_t PZ_PRESET[] = {
    { "rate",     0.272727f, 0.272727f },   /* 1/16 (Sync ON、Triplet Off の一覧で 3/11) */
    { "size",     0.523282f, 0.523282f },   /* 80ms */
    { "pitch",    0.5f,      0.5f },        /* 0st */
    { "spray",    0.0f,      0.25f },
    { "reverse",  0.0f,      0.5f },
    { "mix",      0.0f,      1.0f },
    { "out_gain", 0.5f,      0.5f },
    { "sync",     1.0f,      1.0f },
    { "width",    0.0f,      0.0f },
    { NULL, 0, 0 }
};

static float pz_rate_ms_free(float n) { return 10.f * powf(200.f, sfx_clamp01(n)); }
static float pz_size_ms(float n)      { return 5.f * powf(200.f, sfx_clamp01(n)); }
static int   pz_pitch_st(float n)     { int st = (int)floorf(sfx_clamp01(n) * 24.f + 0.5f) - 12; return st; }
static float pz_spray_ms(float n)     { return sfx_clamp01(n) * PZ_SPRAY_MAX_MS; }

/* Rate 周期 (サンプル)。Sync ON は拍長 (BPM 依存) */
static double pz_period_samps(pz_t *z) {
    float ms;
    if (z->sync_n >= 0.5f) {
        float quarters = sfx_div_q(z->rate_n, sfx_triplet_on(z->triplet_n), 0);
        float bpm = z->bpm > 20.f ? z->bpm : 120.f;
        ms = quarters * (60000.f / bpm);
    } else {
        ms = pz_rate_ms_free(z->rate_n);
    }
    double s = (double)ms * 0.001 * z->sr;
    if (s < 32.0) s = 32.0;
    return s;
}

static inline float pz_rand01(pz_t *z) {
    z->rng ^= z->rng << 13; z->rng ^= z->rng >> 17; z->rng ^= z->rng << 5;
    return (float)(z->rng & 0xFFFFFF) / 16777216.f;
}

static void *pz_create(int sr) {
    pz_t *z = (pz_t *)calloc(1, sizeof(pz_t));
    if (!z) return NULL;
    z->sr = sr;
    z->ownlen = (int)(PZ_OWN_SEC * sr);
    z->ownL = (float *)calloc((size_t)z->ownlen, sizeof(float));
    z->ownR = (float *)calloc((size_t)z->ownlen, sizeof(float));
    if (!z->ownL || !z->ownR) { free(z->ownL); free(z->ownR); free(z); return NULL; }
    for (int i = 0; i < (int)(sizeof(P) / sizeof(P[0])); i++) {
        float n = P[i].def_norm;
        switch (i) {
            case 0: z->rate_n = n; break;  case 1: z->size_n = n; break;
            case 2: z->pitch_n = n; break; case 3: z->spray_n = n; break;
            case 4: z->rev_n = n; break;   case 5: z->mix_n = n; break;
            case 7: z->width_n = n; break; case 8: z->sync_n = n; break; case 9: z->triplet_n = n; break;
            default: break;
        }
    }
    z->bpm = 120.f;
    z->hist_gain = 1.f; z->cur_hist_gain = 1.f;
    z->rng = 0x9E3779B9u;
    z->last_unit = -1.0;
    z->next_in = 0.0;          /* 有効化した瞬間に 1 粒目を出す */
    return z;
}
static void pz_destroy(void *s) {
    pz_t *z = (pz_t *)s; if (!z) return;
    free(z->ownL); free(z->ownR); free(z);
}
static void pz_set_param(void *s, int i, float n) {
    pz_t *z = (pz_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: z->rate_n = n; break;
        case 1: z->size_n = n; break;
        case 2: z->pitch_n = n; break;
        case 3: z->spray_n = n; break;
        case 4: z->rev_n = n; break;
        case 5: z->mix_n = n; break;
        /* 6 = out_gain はホストが消費 */
        case 7: z->width_n = n; break;
        case 8: z->sync_n = n; break;
        case 9: z->triplet_n = n; break;
        default: break;
    }
}
static void pz_set_tempo(void *s, float bpm) { ((pz_t *)s)->bpm = bpm; }
static void pz_set_phase(void *s, double pos16, int running) {
    pz_t *z = (pz_t *)s; z->host_pos16 = pos16; z->host_running = running;
}
static void pz_set_history(void *s, const sfx_history_t *h) { ((pz_t *)s)->hist = h; }
static void pz_set_history_gain(void *s, float g) { ((pz_t *)s)->hist_gain = g; }

/* 演奏状態だけ戻す。バッファ (共有履歴) は触らない */
static void pz_reset(void *s) {
    pz_t *z = (pz_t *)s;
    for (int v = 0; v < PZ_MAX_VOICES; v++) z->g[v].active = 0;
    z->next_in = 0.0; z->last_unit = -1.0;
}
/* パッチ解除: 次に有効化された瞬間から粒が出るよう累積器だけ戻す。
 * 鳴っている粒はそのまま (ホストのバイパスフェードで消える) */
static void pz_release(void *s) {
    pz_t *z = (pz_t *)s;
    z->next_in = 0.0; z->last_unit = -1.0;
}

static int pz_step_count(void *s, int param) {
    if (param == 2) return 25;     /* Pitch: 1 ノッチ = 1 半音 */
    if (param == 8) return 2;      /* Sync */
    if (param == 9) return 2;      /* Triplet */
    if (param == 0) { pz_t *z = (pz_t *)s; if (z->sync_n >= 0.5f) return sfx_div_count(sfx_triplet_on(z->triplet_n), 0); }
    return 0;
}

static void pz_spawn(pz_t *z, int anchor, int ringlen) {
    /* 空き、無ければ最古をスティール */
    int vi = -1; unsigned oldest = 0xFFFFFFFFu;
    for (int v = 0; v < PZ_MAX_VOICES; v++) {
        if (!z->g[v].active) { vi = v; break; }
        if (z->g[v].age < oldest) { oldest = z->g[v].age; vi = v; }
    }
    pz_grain_t *g = &z->g[vi];
    int len = (int)(pz_size_ms(z->size_n) * 0.001f * (float)z->sr);
    if (len < 32) len = 32;
    double ratio = pow(2.0, (double)pz_pitch_st(z->pitch_n) / 12.0);
    double D = (double)pz_spray_ms(z->spray_n) * 0.001 * z->sr * pz_rand01(z);
    int rev = pz_rand01(z) < sfx_clamp01(z->rev_n);
    double start;
    if (rev) { start = (double)anchor - D;                   g->step = -ratio; }
    else     { start = (double)anchor - D - (double)len * ratio; g->step = +ratio; }
    while (start < 0) start += ringlen;
    while (start >= ringlen) start -= ringlen;
    g->rp = start; g->len = len; g->k = 0;
    g->wnorm = (float)(2.0 * M_PI / (double)len);
    /* パン: -1..+1 を Width で絞る。等パワーで、センターは 1/1 (Width 0 で従来と同じ音量) */
    {
        float pan = (pz_rand01(z) * 2.f - 1.f) * sfx_clamp01(z->width_n);
        float th = (pan + 1.f) * 0.7853982f;          /* 0..π/2 */
        g->gl = 1.4142135f * cosf(th);
        g->gr = 1.4142135f * sinf(th);
    }
    g->age = z->age_ctr++;
    g->active = 1;
    z->spawned++; if (rev) z->spawned_rev++;
}

static inline float pz_read(const float *buf, int len, double rp) {
    while (rp < 0) rp += len;
    while (rp >= len) rp -= len;
    int i0 = (int)rp; int i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = (float)(rp - i0);
    return buf[i0] + (buf[i1] - buf[i0]) * fr;
}

static void pz_process(void *s, float *L, float *R, int frames) {
    pz_t *z = (pz_t *)s;
    const sfx_history_t *h = z->hist;
    const float *bufL, *bufR; int ringlen, wnow;
    if (h) { bufL = h->L; bufR = h->R; ringlen = h->len; wnow = h->widx; }
    else {
        /* 共有履歴が無い (単体テスト): 先に今ブロックを自前リングへ書いてから読む */
        for (int n = 0; n < frames; n++) {
            z->ownL[z->ownw] = L[n]; z->ownR[z->ownw] = R[n];
            if (++z->ownw >= z->ownlen) z->ownw = 0;
        }
        bufL = z->ownL; bufR = z->ownR; ringlen = z->ownlen; wnow = z->ownw;
    }
    double period = pz_period_samps(z);
    /* Sync 走行中: 拍の頭 (unit の整数境界) で出す */
    int use_phase = (z->sync_n >= 0.5f) && z->host_running;
    double per16 = 1.0, unit0 = 0.0, samp_per16 = 1.0;
    if (use_phase) {
        float quarters = sfx_div_q(z->rate_n, sfx_triplet_on(z->triplet_n), 0);
        per16 = (double)quarters * 4.0; if (per16 < 0.01) per16 = 0.01;
        float bpm = z->bpm > 20.f ? z->bpm : 120.f;
        samp_per16 = (60.0 / bpm) * 0.25 * z->sr;
        unit0 = z->host_pos16 / per16;
    }
    float mix_a = 1.f - expf(-1.f / (0.020f * (float)z->sr));
    float hg_a  = 1.f - expf(-1.f / (0.010f * (float)z->sr));

    for (int n = 0; n < frames; n++) {
        z->cur_hist_gain += hg_a * (z->hist_gain - z->cur_hist_gain);
        z->cur_wet += mix_a * (z->mix_n - z->cur_wet);
        int anchor = wnow - (frames - n);       /* サンプル n 時点の「今」 */

        /* --- スケジュール --- */
        if (use_phase) {
            double u = floor(unit0 + (double)n / samp_per16 / per16);
            if (z->last_unit < 0.0 || u != z->last_unit) {
                z->last_unit = u;
                pz_spawn(z, anchor, ringlen);
            }
        } else {
            z->next_in -= 1.0;
            if (z->next_in <= 0.0) {
                pz_spawn(z, anchor, ringlen);
                z->next_in += period;
                if (z->next_in <= 0.0) z->next_in = period;
            }
        }

        /* --- 粒を重ねる --- */
        float wl = 0.f, wr = 0.f;
        for (int v = 0; v < PZ_MAX_VOICES; v++) {
            pz_grain_t *g = &z->g[v];
            if (!g->active) continue;
            float w = 0.5f - 0.5f * cosf(g->wnorm * (float)g->k);   /* Hann */
            wl += pz_read(bufL, ringlen, g->rp) * w * g->gl;
            wr += pz_read(bufR, ringlen, g->rp) * w * g->gr;
            g->rp += g->step;
            if (++g->k >= g->len) g->active = 0;
        }
        wl *= z->cur_hist_gain; wr *= z->cur_hist_gain;
        /* 等パワー Mix (粒は原音と相関が低い) */
        float gd = cosf(z->cur_wet * 1.5707963f), gw = sinf(z->cur_wet * 1.5707963f);
        L[n] = L[n] * gd + wl * gw;
        R[n] = R[n] * gd + wr * gw;
    }
    (void)wnow;
}

static void pz_format(void *s, int i, float n, char *buf, int len) {
    pz_t *z = (pz_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0:
            if (z && z->sync_n >= 0.5f)
                snprintf(buf, (size_t)len, "%s", sfx_div_name(n, sfx_triplet_on(z->triplet_n), 0));
            else
                snprintf(buf, (size_t)len, "%.0fms", pz_rate_ms_free(n));
            break;
        case 1: snprintf(buf, (size_t)len, "%.0fms", pz_size_ms(n)); break;
        case 2: { int st = pz_pitch_st(n); snprintf(buf, (size_t)len, "%+dst", st); break; }
        case 3: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 4: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 5: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 6: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        case 7: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 8: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "ON" : "OFF"); break;
        case 9: snprintf(buf, (size_t)len, "%s", n >= 0.5f ? "On" : "Off"); break;
        default: if (len) buf[0] = 0; break;
    }
}

/* Triplet は Sync ON のときだけ見せる (末尾なので隠れても他のノブは動かない) */
static int pz_param_visible(void *s, int idx) {
    pz_t *z = (pz_t *)s;
    return (idx == 9) ? (z->sync_n >= 0.5f) : 1;
}

/* テスト用 */
long pz_spawned_test(void *s, long *rev) { pz_t *z = (pz_t *)s; if (rev) *rev = z->spawned_rev; return z->spawned; }

const subfx_class_t subfx_particulizer = {
    .id = "particulizer", .name = "Particulizer",
    .n_params = 10, .params = P,
    .param_visible = pz_param_visible,
    .create = pz_create, .destroy = pz_destroy,
    .set_param = pz_set_param, .set_tempo = pz_set_tempo,
    .set_phase = pz_set_phase,
    .step_count = pz_step_count,
    .process = pz_process, .reset = pz_reset, .release = pz_release,
    .format_value = pz_format,
    .load_preset = PZ_PRESET,
    .set_history = pz_set_history,
    .set_history_gain = pz_set_history_gain,
};
