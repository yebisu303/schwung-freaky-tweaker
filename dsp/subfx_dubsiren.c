/* subfx_dubsiren.c — Dub Siren (OSCカテゴリ)
 *
 * 原音はそのまま通し、内部オシレータの音を**足す**FX。
 * シグナルフロー上は insert と同じ位置に入るが、原音を加工しないので
 * 扱いとしては insert / send と別の「OSC」カテゴリ。
 *
 * 【ゲート動作】
 *   トリガーを持たない。パッチが有効な間(PUNCH INで押している間)は
 *   音量100%で鳴り続け、無効になった瞬間から Decay で減衰する。
 *   ホスト側が有効/無効を "gate" キーで渡してくる。
 *
 * 【LFO】
 *   ピッチと LPF の両方に効く。Depth 0% で変化なし、100% で最大。
 *   LPF は上限 18kHz (=かかっていない状態) 〜 下限 500Hz を LFO で揺らす。
 *
 * 【波形のモーフィング】
 *   隣り合う波形を線形補間して連続的に変化させる。
 *   OSC: Sine / Tri / Square / Saw / Saw(inv)  (5種)
 *   LFO: Sine / Tri(Log) / Tri(Lin) / Tri(Exp) / Square / Saw / Saw(inv) / S&H (8種)
 *
 * 【Low Cut】(v1.9.41、Common、ユーザー指定: OFF〜25Hz〜100Hz、初期値 OFF)
 *   サイレンの音だけに掛けるハイパス (原音は通さない)。12dB/oct (2 次 Butterworth、Q 0.707)。
 *   ノブは OFF + 25〜100Hz の 1Hz 刻み (77 段)。旧パッチは値が無いので 0 = OFF で読み込む。
 *   OFF とそれ以外の切り替えは 5ms のクロスフェード、周波数の変化も 5ms で追従させる (クリック防止)。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

#define DS_PITCH_MIN   50.f
#define DS_PITCH_MAX   10000.f
#define DS_LPF_MAX     18000.f
#define DS_LPF_MIN     500.f
#define DS_DECAY_MAX   8.f       /* 秒 */
#define DS_RATE_MIN    10.f      /* ms */
#define DS_RATE_MAX    5000.f
#define DS_PITCH_LFO_OCT 2.f     /* Depth 100% でピッチが ±2オクターブ揺れる */
#define DS_VOL_MAX     0.7f      /* Volume 100% の出力レベル */
#define DS_LC_MIN      25.f      /* Low Cut の下限 (OFF の次) */
#define DS_LC_MAX      100.f
#define DS_LC_STEPS    76        /* 0 = OFF、1..76 = 25..100Hz (1Hz 刻み) */

typedef struct {
    int sr;
    float pitch_n, osc_n, decay_n, lfo_shape_n, lfo_depth_n, lfo_rate_n, vol_n;
    int   gate;
    float env;               /* 0..1 の包絡 */
    double osc_ph;           /* 0..1 */
    double lfo_ph;           /* 0..1 */
    float sh_val;            /* Sample&Hold の保持値 */
    unsigned rng;
    float lp1, lp2;          /* 2段ローパス */
    float lc_n;              /* Low Cut (norm)。0 = OFF */
    float lc_hz;             /* 追従中の周波数 */
    float lc_wet;            /* 0 = 素通し, 1 = ハイパス (OFF 切り替えのクロスフェード) */
    float hz1, hz2, hy1, hy2; /* ハイパスの状態 (Direct Form I) */
} ds_t;

static const sfx_param_desc_t P[] = {
    { "pitch",     "Pitch",    "Hz", 50.f, 10000.f, 0.41f, 0 },
    { "osc_shape", "OSC Shape","",   0.f,   4.f,    0.5f,  0, 0, 1 },
    { "decay",     "Decay",    "s",  0.f,   8.f,    0.30f, 0 },
    { "lfo_shape", "LFO Shape","",   0.f,   7.f,    0.57f, 0, 0, 1 },
    { "lfo_depth", "LFO Depth","%",  0.f,   100.f,  0.5f,  0 },
    { "lfo_rate",  "LFO Rate", "ms", 10.f,  5000.f, 0.3f,  0 },
    { "volume",    "Volume",   "dB", 0.f,   1.f,    0.0f,  0 },
    { "low_cut",   "Low Cut",  "Hz", 0.f,   100.f,  0.0f,  0, DS_LC_STEPS, 1 },   /* v1.9.41 */
};

/* ロード時: OSC Shape 矩形→鋸, LFO Shape 矩形→鋸, Volume -inf→0dB */
static const sfx_load_preset_t DS_PRESET[] = {
    { "osc_shape", 0.5f,     0.75f   },   /* Square(2/4) → Saw(3/4) */
    { "lfo_shape", 4.f/7.f,  5.f/7.f },   /* Square(4/7) → Saw(5/7) */
    { "volume",    0.0f,     1.0f    },
    { 0, 0, 0 }
};

static float ds_pitch_hz(float n) {
    /* 対数カーブ: 200Hz〜8kHz */
    return DS_PITCH_MIN * powf(DS_PITCH_MAX / DS_PITCH_MIN, sfx_clamp01(n));
}
static float ds_rate_ms(float n) {
    /* 速いレート側を細かく触れるよう、対数カーブにする */
    return DS_RATE_MIN * powf(DS_RATE_MAX / DS_RATE_MIN, sfx_clamp01(n));
}
/* Low Cut: 0 → OFF (戻り値 0)、それ以外は 25〜100Hz の 1Hz 刻み */
static float ds_lowcut_hz(float n) {
    int k = (int)lrintf(sfx_clamp01(n) * (float)DS_LC_STEPS);
    return (k <= 0) ? 0.f : DS_LC_MIN + (float)(k - 1);
}
static float ds_decay_sec(float n) {
    /* 最小で余韻なし。カーブは2乗で短い側を細かく */
    float x = sfx_clamp01(n);
    return DS_DECAY_MAX * x * x;
}

/* ---- OSC 波形 (位相 0..1 → -1..1) ---- */
static float osc_wave(int idx, float ph) {
    switch (idx) {
        case 0: return sinf(ph * 6.2831853f);                       /* Sine */
        case 1: return ph < 0.5f ? (ph * 4.f - 1.f) : (3.f - ph * 4.f); /* Tri */
        case 2: return ph < 0.5f ? 1.f : -1.f;                      /* Square */
        case 3: return ph * 2.f - 1.f;                              /* Saw */
        default: return 1.f - ph * 2.f;                             /* Saw inv */
    }
}
static float osc_morph(float shape_n, float ph) {
    float pos = sfx_clamp01(shape_n) * 4.f;
    int a = (int)pos; if (a > 3) a = 3;
    float t = pos - (float)a;
    return osc_wave(a, ph) * (1.f - t) + osc_wave(a + 1, ph) * t;
}

/* ---- LFO 波形 (位相 0..1 → -1..1) ---- */
static float tri_lin(float ph) { return ph < 0.5f ? (ph * 4.f - 1.f) : (3.f - ph * 4.f); }
static float lfo_wave(ds_t *d, int idx, float ph) {
    switch (idx) {
        case 0: return sinf(ph * 6.2831853f);                       /* Sine */
        case 1: {                                                   /* Tri(Log): 立ち上がりが速い */
            float t = tri_lin(ph);
            float u = (t + 1.f) * 0.5f;
            u = sqrtf(u);
            return u * 2.f - 1.f;
        }
        case 2: return tri_lin(ph);                                 /* Tri(Lin) */
        case 3: {                                                   /* Tri(Exp): 立ち上がりが遅い */
            float t = tri_lin(ph);
            float u = (t + 1.f) * 0.5f;
            u = u * u;
            return u * 2.f - 1.f;
        }
        case 4: return ph < 0.5f ? 1.f : -1.f;                      /* Square */
        case 5: return ph * 2.f - 1.f;                              /* Saw */
        case 6: return 1.f - ph * 2.f;                              /* Saw inv */
        default: return d->sh_val;                                  /* S&H */
    }
}
static float lfo_morph(ds_t *d, float shape_n, float ph) {
    float pos = sfx_clamp01(shape_n) * 7.f;
    int a = (int)pos; if (a > 6) a = 6;
    float t = pos - (float)a;
    return lfo_wave(d, a, ph) * (1.f - t) + lfo_wave(d, a + 1, ph) * t;
}

static void *ds_create(int sr) {
    ds_t *d = (ds_t *)calloc(1, sizeof(ds_t));
    d->sr = sr;
    d->pitch_n = P[0].def_norm; d->osc_n = P[1].def_norm; d->decay_n = P[2].def_norm;
    d->lfo_shape_n = P[3].def_norm; d->lfo_depth_n = P[4].def_norm;
    d->lfo_rate_n = P[5].def_norm; d->vol_n = P[6].def_norm;
    d->lc_n = P[7].def_norm; d->lc_hz = DS_LC_MIN; d->lc_wet = 0.f;
    d->rng = 0x2545F491u;
    return d;
}
static void ds_destroy(void *s) { free(s); }
static void ds_reset(void *s) {
    ds_t *d = (ds_t *)s;
    d->env = 0.f; d->osc_ph = 0.0; d->lfo_ph = 0.0;
    d->lp1 = d->lp2 = 0.f;
    d->hz1 = d->hz2 = d->hy1 = d->hy2 = 0.f;
    float hz = ds_lowcut_hz(d->lc_n);
    d->lc_wet = (hz > 0.f) ? 1.f : 0.f;
    if (hz > 0.f) d->lc_hz = hz;
}
static void ds_release(void *s) { ((ds_t *)s)->gate = 0; }

static void ds_set_param(void *s, int i, float n) {
    ds_t *d = (ds_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: d->pitch_n = n; break;
        case 1: d->osc_n = n; break;
        case 2: d->decay_n = n; break;
        case 3: d->lfo_shape_n = n; break;
        case 4: d->lfo_depth_n = n; break;
        case 5: d->lfo_rate_n = n; break;
        case 6: d->vol_n = n; break;
        case 7: d->lc_n = n; break;
        default: break;
    }
}
/* ホストから: パッチが有効なら 1 (ゲートON)、無効なら 0。
 * ON になった瞬間に LFO を頭 (位相0) へ戻す。
 * 戻さないと押すたびに LFO の途中から始まり、鳴り出しが毎回違ってしまう。 */
static void ds_set_gate(void *s, int on) {
    ds_t *d = (ds_t *)s;
    if (on && !d->gate) d->lfo_ph = 0.0;
    d->gate = on ? 1 : 0;
}

static void ds_process(void *s, float *L, float *R, int frames) {
    ds_t *d = (ds_t *)s;
    const float sr = (float)d->sr;
    float base_hz = ds_pitch_hz(d->pitch_n);
    float depth = sfx_clamp01(d->lfo_depth_n);
    double lfo_inc = 1.0 / (ds_rate_ms(d->lfo_rate_n) * 0.001 * sr);
    float vol = sfx_clamp01(d->vol_n);
    /* Volume: 0 で無音、対数カーブで上げる */
    float gain = (vol <= 0.001f) ? 0.f : DS_VOL_MAX * powf(vol, 1.5f);

    /* 減衰: 1サンプルあたりの倍率。Decay 最小なら即座に 0 */
    float dec = ds_decay_sec(d->decay_n);
    float env_mul = (dec < 0.002f) ? 0.f : expf(-1.f / (dec * sr));

    /* Low Cut: ブロックの頭で目標へ 5ms で寄せ、ブロック内は係数固定 (周波数が低いので十分なめらか) */
    const float lc_target_hz = ds_lowcut_hz(d->lc_n);
    const float lc_target_wet = (lc_target_hz > 0.f) ? 1.f : 0.f;
    const float lc_a = 1.f - expf(-(float)frames / (0.005f * sr));
    if (lc_target_hz > 0.f) d->lc_hz += lc_a * (lc_target_hz - d->lc_hz);   /* OFF の間は最後の周波数のまま */
    const float wet0 = d->lc_wet;
    d->lc_wet += lc_a * (lc_target_wet - d->lc_wet);
    if (fabsf(d->lc_wet - lc_target_wet) < 1e-4f) d->lc_wet = lc_target_wet;
    const float wet_inc = (frames > 0) ? (d->lc_wet - wet0) / (float)frames : 0.f;
    float hb0, hb1, hb2, ha1, ha2;
    {   /* RBJ ハイパス、Q = 1/sqrt(2) (Butterworth、12dB/oct) */
        float w0 = 2.f * (float)M_PI * d->lc_hz / sr;
        float cw = cosf(w0), al = sinf(w0) / (2.f * 0.70710678f);
        float a0 = 1.f + al;
        hb0 = (1.f + cw) * 0.5f / a0; hb1 = -(1.f + cw) / a0; hb2 = hb0;
        ha1 = -2.f * cw / a0; ha2 = (1.f - al) / a0;
    }
    float wet = wet0;

    for (int n = 0; n < frames; n++) {
        /* --- LFO --- */
        double prev_ph = d->lfo_ph;
        d->lfo_ph += lfo_inc;
        if (d->lfo_ph >= 1.0) {
            d->lfo_ph -= 1.0;
            /* S&H は周期の頭で新しい値を引く */
            d->rng = d->rng * 1664525u + 1013904223u;
            d->sh_val = (float)((d->rng >> 8) & 0xFFFF) / 32767.5f - 1.f;
        }
        (void)prev_ph;
        float lfo = lfo_morph(d, d->lfo_shape_n, (float)d->lfo_ph);   /* -1..1 */

        /* --- ピッチ: LFO で ±(Depth × 2oct) --- */
        float hz = base_hz * powf(2.f, lfo * depth * DS_PITCH_LFO_OCT);
        if (hz < 20.f) hz = 20.f;
        if (hz > sr * 0.45f) hz = sr * 0.45f;

        /* --- OSC --- */
        d->osc_ph += hz / sr;
        if (d->osc_ph >= 1.0) d->osc_ph -= 1.0;
        float v = osc_morph(d->osc_n, (float)d->osc_ph);

        /* --- LPF: Depth 0% で上限張り付き、100% で上限〜下限を揺れる ---
         * LFO の -1..1 を 0..1 に直し、Depth ぶんだけ下限側へ開く。 */
        float sweep = (1.f - lfo) * 0.5f;          /* 0..1 */
        float lpf_hz = DS_LPF_MAX - (DS_LPF_MAX - DS_LPF_MIN) * sweep * depth;
        float lp_a = 1.f - expf(-2.f * (float)M_PI * lpf_hz / sr);
        d->lp1 += lp_a * (v - d->lp1);
        d->lp2 += lp_a * (d->lp1 - d->lp2);
        v = d->lp2;

        /* --- ゲート + Decay --- */
        if (d->gate) d->env = 1.f;
        else d->env *= env_mul;
        if (d->env < 1e-5f) d->env = 0.f;

        /* --- Low Cut (サイレンの音だけ) --- */
        if (wet > 0.f || d->lc_wet > 0.f) {
            float hy = hb0 * v + hb1 * d->hz1 + hb2 * d->hz2 - ha1 * d->hy1 - ha2 * d->hy2;
            d->hz2 = d->hz1; d->hz1 = v;
            d->hy2 = d->hy1; d->hy1 = (fabsf(hy) < 1e-20f) ? 0.f : hy;
            v += wet * (hy - v);
        } else {
            /* OFF の間も状態は追いかけておく (On にした瞬間の段差を避ける) */
            d->hz2 = d->hz1; d->hz1 = v; d->hy2 = d->hy1; d->hy1 = 0.f;
        }
        wet += wet_inc;

        float out = v * d->env * gain;
        L[n] += out;      /* 原音に足す */
        R[n] += out;
    }
}

static const char *OSC_NAMES[5] = { "Sine", "Tri", "Sqr", "Saw", "Saw-" };
static const char *LFO_NAMES[8] = { "Sine", "TriLog", "TriLin", "TriExp", "Sqr", "Saw", "Saw-", "S&H" };

static void ds_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: {
            float hz = ds_pitch_hz(n);
            if (hz >= 1000.f) snprintf(buf, (size_t)len, "%.2fkHz", hz / 1000.f);
            else snprintf(buf, (size_t)len, "%.0fHz", hz);
            break;
        }
        case 1: {
            float pos = n * 4.f; int a = (int)(pos + 0.5f); if (a > 4) a = 4;
            float t = fabsf(pos - (float)a);
            if (t < 0.1f) snprintf(buf, (size_t)len, "%s", OSC_NAMES[a]);
            else {
                int lo = (int)pos; if (lo > 3) lo = 3;
                snprintf(buf, (size_t)len, "%s>%s", OSC_NAMES[lo], OSC_NAMES[lo + 1]);
            }
            break;
        }
        case 2: {
            float sec = ds_decay_sec(n);
            if (sec < 0.002f) snprintf(buf, (size_t)len, "off");
            else if (sec < 1.f) snprintf(buf, (size_t)len, "%.0fms", sec * 1000.f);
            else snprintf(buf, (size_t)len, "%.2fs", sec);
            break;
        }
        case 3: {
            float pos = n * 7.f; int a = (int)(pos + 0.5f); if (a > 7) a = 7;
            float t = fabsf(pos - (float)a);
            if (t < 0.1f) snprintf(buf, (size_t)len, "%s", LFO_NAMES[a]);
            else {
                int lo = (int)pos; if (lo > 6) lo = 6;
                snprintf(buf, (size_t)len, "%s>%s", LFO_NAMES[lo], LFO_NAMES[lo + 1]);
            }
            break;
        }
        case 4: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 5: {
            float ms = ds_rate_ms(n);
            if (ms >= 1000.f) snprintf(buf, (size_t)len, "%.2fs", ms / 1000.f);
            else snprintf(buf, (size_t)len, "%.0fms", ms);
            break;
        }
        case 6: {
            if (n <= 0.001f) snprintf(buf, (size_t)len, "-inf");
            else snprintf(buf, (size_t)len, "%.1fdB", 20.f * log10f(powf(n, 1.5f)));
            break;
        }
        case 7: {
            float hz = ds_lowcut_hz(n);
            if (hz <= 0.f) snprintf(buf, (size_t)len, "OFF");
            else snprintf(buf, (size_t)len, "%.0fHz", hz);
            break;
        }
        default: buf[0] = 0; break;
    }
}

const subfx_class_t subfx_dubsiren = {
    .id = "dubsiren", .name = "DubSiren",
    .n_params = 8, .params = P,
    .create = ds_create, .destroy = ds_destroy,
    .set_param = ds_set_param, .set_tempo = 0,
    .process = ds_process, .reset = ds_reset,
    .format_value = ds_format,
    .release = ds_release,
    .load_preset = DS_PRESET,
    .set_gate = ds_set_gate,
    .category = SFX_CAT_OSC,
};
