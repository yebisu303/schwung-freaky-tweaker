/* subfx_filter.c — SVFフィルター (LP↔BP↔HPの連続モーフ) + ドライブ
 * type は離散切替ではなく連続ブレンド:
 *   0.0 = LPF / 0.5 = BPF / 1.0 = HPF (中間はクロスフェード)
 * これにより「開始位置=LPF、終了位置=HPF」のようなマッピングが
 * FX Amountで滑らかにモーフする。
 * Params (encoders 2..7):
 *   0 cutoff  20Hz..18kHz (log)
 *   1 reso    0..1
 *   2 type    LP..BP..HP (連続)
 *   3 drive   1x..8x tanh
 *
 * エンベロープフォロワー (v1.9.35、Common、ユーザー仕様):
 *   Filter に入ってくる音 (この行の入力) の振幅で Cutoff を動かす (オートワウ)。
 *   Env Amt     -100〜+100% (既定 ±0% = 動かさない)。100% でエンベロープ最大のとき Cutoff を全範囲 (20Hz〜18kHz) ぶん動かす。
 *               ±0 付近を細かく調整できるよう、効きは値の 2 乗 (50% で全範囲の 25%)
 *   Env Attack  0〜100ms (既定 1ms)  / Env Release 0〜3000ms (既定 250ms) … ピーク検出の追従速度 (0 = 即座)
 *   Env Smooth  0〜100% (既定 10%) … エンベロープの後ろの 1 極ローパス。100% = 時定数 200ms
 *   振幅 → 0〜100% の換算: dB にしたエンベロープを、**BPM 基準で過去 1 小節の下限〜上限**で 0〜100% に割り当てる
 *   (ユーザー案。固定の -48〜0dBFS より反応が大きく、入力の音量に左右されない。README に実測)。
 *   上限と下限の差は最低 12dB (差が小さい音で小さな揺れが全開になるのを防ぐ)。上限が -50dBFS 未満 = 無音なら 0%。
 *   1 小節の窓は 1024 サンプルごとの区間の最大値で持つ (区間の終わりにだけ上下限を計算するので軽い)
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

#define ENV_SEG      1024                       /* 1 小節の窓の区間 (サンプル) */
#define ENV_MAX_SEGS (12 * 48000 / ENV_SEG + 2)   /* 20 BPM の 1 小節 (12 秒) @48kHz まで */
#define ENV_FLOOR_DB (-60.f)
#define ENV_SPAN_DB  12.f
#define ENV_SILENT_DB (-50.f)

typedef struct {
    int sr;
    float cutoff_n, reso_n, type_n, drive_n;
    /* エンベロープフォロワー (v1.9.35) */
    float eamt_n, eatk_n, erel_n, esm_n;
    float bpm;
    float env, env_n, env_sm;
    float seg_max; int seg_pos;
    float segs[ENV_MAX_SEGS]; int seg_w, seg_count;
    float win_lo, win_hi;
    /* Chamberlin SVF state per channel */
    float lowL, bandL, lowR, bandR;
    float f_smooth;
} flt_t;

/* 入力ゲインは必ず先頭、出力ゲインは必ず末尾 (全FX共通の規約) */
/* InGain は使用頻度が低いので OutGain の直前に置く (v0.38) */
static const sfx_param_desc_t P[] = {
    { "cutoff",   "Cutoff",  "Hz", 20.f, 18000.f, 1.0f,  0 },   /* 全開 = 音を変えない */
    { "reso",     "Resonance",    "%",  0.f,  100.f,   0.15f, 0 },
    { "type",     "Type",    "",   0.f,  2.f,     0.f,   0 },
    { "drive",    "Drive",   "x",  1.f,  8.f,     0.f,   0 },
    { "in_gain",  "InGain",  "dB", 0.f,  1.f,     1.0f,  0 },
    { "out_gain", "OutGain", "dB", 0.f,  2.f,     0.5f,  0 },
    /* v1.9.35: エンベロープフォロワー (Common)。旧パッチに行が無いときの既定値は patches.c の LATE_KEYS で入れる */
    { "env_amt",  "Env Amt",     "%",  -100.f, 100.f, 0.5f,       0, 200, 1 },   /* 1% 刻み */
    { "env_atk",  "Env Attack",  "ms", 0.f,  100.f,   0.01f,      0, 100, 1 },   /* 1ms 刻み。既定 1ms */
    { "env_rel",  "Env Release", "ms", 0.f,  3000.f,  0.0833333f, 0, 300, 1 },   /* 10ms 刻み。既定 250ms */
    { "env_sm",   "Env Smooth",  "%",  0.f,  100.f,   0.1f,       0, 100, 1 },   /* 1% 刻み。既定 10% */
};

static float cutoff_hz(float n) { return 20.f * powf(900.f, sfx_clamp01(n)); }

static void *flt_create(int sr) {
    flt_t *f = (flt_t *)calloc(1, sizeof(flt_t));
    f->sr = sr;
    f->cutoff_n = P[0].def_norm; f->reso_n = P[1].def_norm;
    f->type_n = P[2].def_norm; f->drive_n = P[3].def_norm;
    f->f_smooth = -1.f;
    f->eamt_n = P[6].def_norm; f->eatk_n = P[7].def_norm; f->erel_n = P[8].def_norm; f->esm_n = P[9].def_norm;
    f->bpm = 120.f;
    f->win_lo = f->win_hi = ENV_FLOOR_DB;
    return f;
}
static void flt_destroy(void *s) { free(s); }
static void flt_set_param(void *s, int i, float n) {
    flt_t *f = (flt_t *)s; n = sfx_clamp01(n);
    switch (i) {
        /* 4 = in_gain, 5 = out_gain はホストが消費 */
        case 0: f->cutoff_n = n; break;
        case 1: f->reso_n = n; break;
        case 2: f->type_n = n; break;
        case 3: f->drive_n = n; break;
        case 6: f->eamt_n = n; break;
        case 7: f->eatk_n = n; break;
        case 8: f->erel_n = n; break;
        case 9: f->esm_n = n; break;
        default: break;
    }
}
static void flt_reset(void *s) {
    flt_t *f = (flt_t *)s;
    f->lowL = f->bandL = f->lowR = f->bandR = 0.f;
}

static void flt_set_tempo(void *s, float bpm) { ((flt_t *)s)->bpm = bpm; }

/* Env Amt の効き (-1〜+1)。±0 付近を細かく調整できるよう 2 乗 */
static float env_amt(float n) { float a = sfx_clamp01(n) * 2.f - 1.f; return a * fabsf(a); }
static float env_atk_ms(float n) { return 100.f * sfx_clamp01(n); }
static float env_rel_ms(float n) { return 3000.f * sfx_clamp01(n); }
static float env_coef(float ms, float sr) { return ms <= 0.f ? 1.f : 1.f - expf(-1.f / (ms * 0.001f * sr)); }

/* Cutoff の係数 (Chamberlin: f = 2 sin(pi fc / (2 fs))、2 倍オーバーサンプル) */
static float flt_fcoef(const flt_t *f, float cutoff_n) {
    float fc = cutoff_hz(cutoff_n);
    float ft = 2.f * sinf((float)M_PI * fc / (2.f * (float)f->sr));
    return ft > 0.9f ? 0.9f : ft;
}

static void flt_process(void *s, float *L, float *R, int frames) {
    flt_t *f = (flt_t *)s;
    const float sr = (float)f->sr;
    const float amt = env_amt(f->eamt_n);
    const int use_env = fabsf(amt) > 1e-6f;
    float ftarget = flt_fcoef(f, f->cutoff_n);
    if (f->f_smooth < 0.f) f->f_smooth = ftarget;
    /* エンベロープ: ピーク検出 (Attack / Release) → dB → 1 小節の下限〜上限で 0〜1 → Smooth */
    const float ea = env_coef(env_atk_ms(f->eatk_n), sr), er = env_coef(env_rel_ms(f->erel_n), sr);
    const float es = env_coef(200.f * sfx_clamp01(f->esm_n), sr);
    const float bpm = f->bpm > 20.f ? f->bpm : 120.f;
    int win_segs = (int)(4.f * 60.f / bpm * sr / ENV_SEG + 0.5f);
    if (win_segs < 1) win_segs = 1;
    if (win_segs > ENV_MAX_SEGS) win_segs = ENV_MAX_SEGS;
    float glide = 0.99f;
    float q = 1.0f - 0.93f * sfx_clamp01(f->reso_n);   /* damping */
    /* 連続タイプブレンド: 0..0.5 → LP..BP, 0.5..1 → BP..HP */
    float t = sfx_clamp01(f->type_n);
    float wLP, wBP, wHP;
    if (t < 0.5f) { wBP = t * 2.f; wLP = 1.f - wBP; wHP = 0.f; }
    else          { wHP = (t - 0.5f) * 2.f; wBP = 1.f - wHP; wLP = 0.f; }
    float drive = 1.f + 7.f * f->drive_n;
    float makeup = 1.f / sqrtf(drive);

    for (int n = 0; n < frames; n++) {
        /* エンベロープは Env Amt が 0 でも常に測る (途中で上げても 1 小節の窓がすぐ使える) */
        {
            float x = fmaxf(fabsf(L[n]), fabsf(R[n]));
            f->env += (x > f->env ? ea : er) * (x - f->env);
            float db = 20.f * log10f(f->env + 1e-9f);
            if (db < ENV_FLOOR_DB) db = ENV_FLOOR_DB;
            f->seg_max = (f->seg_pos == 0) ? db : fmaxf(f->seg_max, db);
            if (++f->seg_pos >= ENV_SEG) {
                /* 区間の終わり: 最大値を窓へ入れ、窓 (直近 win_segs 区間) の下限・上限を取り直す */
                f->segs[f->seg_w] = f->seg_max;
                if (++f->seg_w >= ENV_MAX_SEGS) f->seg_w = 0;
                if (f->seg_count < ENV_MAX_SEGS) f->seg_count++;
                int cnt = f->seg_count < win_segs ? f->seg_count : win_segs;
                float lo = 1e9f, hi = -1e9f;
                for (int k = 1; k <= cnt; k++) {
                    int i = f->seg_w - k; if (i < 0) i += ENV_MAX_SEGS;
                    if (f->segs[i] < lo) lo = f->segs[i];
                    if (f->segs[i] > hi) hi = f->segs[i];
                }
                f->win_lo = lo; f->win_hi = hi;
                f->seg_pos = 0;
            }
            /* 上限・下限には書きかけの区間も含める。含めないと、無音の後に鳴り始めた音が区間の終わり (最大 23ms) まで
             * 「無音」と判定されて Cutoff が遅れて動く */
            float hi = f->win_hi, lo = f->win_lo;
            if (f->seg_count == 0) { hi = f->seg_max; lo = f->seg_max; }   /* 最初の区間が終わるまで */
            hi = fmaxf(hi, f->seg_max); lo = fminf(lo, f->seg_max);
            if (hi - lo < ENV_SPAN_DB) lo = hi - ENV_SPAN_DB;
            float en = (hi < ENV_SILENT_DB) ? 0.f : (db - lo) / (hi - lo);
            en = sfx_clamp01(en);
            f->env_n = en;
            f->env_sm += es * (en - f->env_sm);
        }
        if (use_env && (n & 15) == 0) {
            float cn = f->cutoff_n + amt * f->env_sm;
            cn = sfx_clamp01(cn);
            ftarget = flt_fcoef(f, cn);
        }
        f->f_smooth = ftarget + (f->f_smooth - ftarget) * glide;
        float fcoef = f->f_smooth;
        float inL = tanhf(L[n] * drive) * makeup;
        float inR = tanhf(R[n] * drive) * makeup;
        float outL = 0.f, outR = 0.f;
        for (int os = 0; os < 2; os++) { /* 2x oversampled SVF */
            float hiL = inL - f->lowL - q * f->bandL;
            f->bandL += fcoef * hiL;
            f->lowL  += fcoef * f->bandL;
            float hiR = inR - f->lowR - q * f->bandR;
            f->bandR += fcoef * hiR;
            f->lowR  += fcoef * f->bandR;
            outL = f->lowL * wLP + f->bandL * wBP + hiL * wHP;
            outR = f->lowR * wLP + f->bandR * wBP + hiR * wHP;
        }
        L[n] = outL;
        R[n] = outR;
    }
}

static void flt_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: {
            float hz = cutoff_hz(n);
            if (hz >= 1000.f) snprintf(buf, (size_t)len, "%.1fkHz", hz / 1000.f);
            else snprintf(buf, (size_t)len, "%.0fHz", hz);
            break;
        }
        case 1: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 2: {
            if (n < 0.05f) snprintf(buf, (size_t)len, "LP");
            else if (n < 0.45f) snprintf(buf, (size_t)len, "LP>BP %.0f%%", n * 200.f);
            else if (n < 0.55f) snprintf(buf, (size_t)len, "BP");
            else if (n < 0.95f) snprintf(buf, (size_t)len, "BP>HP %.0f%%", (n - 0.5f) * 200.f);
            else snprintf(buf, (size_t)len, "HP");
            break;
        }
        case 3: snprintf(buf, (size_t)len, "%.1fx", 1.f + 7.f * n); break;
        case 4: sfx_format_gain(buf, len, sfx_in_gain(n)); break;
        case 5: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        case 6: {   /* 表示はノブの値 (-100〜+100%)。効きは 2 乗 */
            int v = (int)lrintf(n * 200.f) - 100;
            if (v == 0) snprintf(buf, (size_t)len, "0%%"); else snprintf(buf, (size_t)len, "%+d%%", v);
            break;
        }
        case 7: snprintf(buf, (size_t)len, "%.0fms", env_atk_ms(n)); break;
        case 8: snprintf(buf, (size_t)len, "%.0fms", env_rel_ms(n)); break;
        case 9: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        default: buf[0] = 0; break;
    }
}

/* ロード時のプリセット: 20Hz から 250Hz へ開いていくハイパス。
 * ノブを回すと低域が削れていく、フィルター系で最も一般的な効き方。
 *   cutoff: 20Hz = 0.0 / 250Hz = log(250/20)/log(900) ≒ 0.3713
 *   type  : 1.0 = HPF (0=LP, 0.5=BP, 1=HP の連続モーフ) */
static const sfx_load_preset_t FILTER_PRESET[] = {
    { "cutoff", 0.000000f, 0.543800f },
    { "reso", 0.000000f, 0.300001f },
    { "type", 1.000000f, 1.000000f },
    { "drive", 0.000000f, 0.140000f },
    { "in_gain", 1.000000f, 1.000000f },
    { "out_gain", 0.500000f, 0.500000f },
    { 0, 0, 0 }
};

/* テスト用: 0 = ピーク検出の生の値 (振幅) / 1 = 1 小節の窓で 0〜1 にした値 / 2 = Smooth 後 (Cutoff に足す元) */
float flt_test_env(void *s, int which) {
    const flt_t *f = (const flt_t *)s;
    return which == 0 ? f->env : (which == 1 ? f->env_n : f->env_sm);
}

const subfx_class_t subfx_filter = {
    .id = "filter", .name = "Filter",
    .n_params = 10, .params = P,
    .create = flt_create, .destroy = flt_destroy,
    .set_param = flt_set_param, .set_tempo = flt_set_tempo,
    .process = flt_process, .reset = flt_reset,
    .format_value = flt_format,
    .load_preset = FILTER_PRESET,
};
