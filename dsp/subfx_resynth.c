/* subfx_resynth.c — ReSynth (Insert、v1.11.0)
 *
 * 入力のスペクトルを半音単位で調べ、強い成分の音程にオシレータを重ねる (ユーザー仕様 2026-12-04)。
 *
 *   Common: Scan (HPF) / Scan (LPF) / OSC Type (Basic + 波形 16 種) / Octave (-2〜+2) / Voice   (Amt Curve はホストが先頭に出す。FX Focus は出さない)
 *   Morph : OSC Shape / Portamento / Attack / Release / Mix / OSC Volume
 *
 * 【OSC Volume】(ユーザー仕様 2026-12-05: 性格は OSC に近いので OutGain をやめる) オシレータの音量だけを変える。-inf〜+6dB (OutGain と同じ目盛り、
 *   50% = 0dB)。原音には掛からない。OutGain が無いので Insert の判定は force_insert で行う (3Band EQ と同じ)。
 * 【Scan (HPF) / Scan (LPF)】(ユーザー仕様 2026-12-05、FX Focus の代わり) 分析の対象にする帯域 (55Hz〜4kHz) を絞る。
 *   FX Focus と違い、原音はそのまま全帯域を通し、オシレータにも帯域の制限はかけない (Octave で範囲の外へ出てもよい)。
 * 【OSC Type / OSC Shape】(同上) OSC Type = Basic なら Shape は Sin → Tri → Sqr → Saw → Noise の連続モーフィング。
 *   波形 16 種 (Sine 〜 Noise) のどれかなら、Shape は Sine からその波形へ 128 段階でモーフィングする (0% = Sine、100% = その波形)。
 *
 * 【分析】L+R のモノラルを窓 4096 (93ms) の Hann で FFT、512 サンプル (11.6ms) ごとに更新。
 *   55Hz (A1) 〜 4kHz のピークを放物線補間で周波数にし、最寄りの半音へ丸める。半音ごとの振幅のうち、
 *   強い順に Voice 個を選ぶ (基音の推定はしない = 倍音にもオシレータが付く。ユーザー承認)。
 *   原音は遅らせない。オシレータの音程と音量が、音の変化に数十 ms 遅れて付いていく。
 * 【声の割り当て】鳴らし続けている半音はそのまま同じ声が持つ (ちらつき防止に、選ぶときだけ 1.4 倍して比べる)。
 *   新しい半音は空いている声 (目標 0 のうち一番小さい音量) へ。
 * 【Portamento】deck-jam-synth の VOICE「P CLASSIC」に準拠 (SynthDSP.cpp の Smoothed / startPitch / sound):
 *   - 時間 = 2000ms × 値² 。音程 (半音) を時定数 = 時間 / 3 の 1 次遅れで目標へ寄せる
 *   - 新しく鳴らす声は、必ず「直前に鳴らした音」の音程から滑り始める。同じ分析フレームで鳴り始める声は全部「その前の音」から
 *   - まだ何も鳴らしていなければ滑らない
 * 【音量】成分の振幅を目標に、上がるときは Attack、下がるときは Release の 1 次遅れ。
 * 【Mix】等パワー (0% = 原音のみ、100% = オシレータのみ)。オシレータは L/R 同じ。
 *
 * 確保は create だけ。波形テーブルは全インスタンス共有で、最初の create (UI スレッド) で 1 度だけ作る。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define RS_N        4096
#define RS_HOP      512
#define RS_VMAX     64          /* 6 → 64 (ユーザーが実機で確認して決定)。半音は 75 個 (A1〜B7) なので実質ほぼ全部 */
#define RS_NOTE_LO  33          /* A1 = 55Hz */
#define RS_NOTE_HI  107         /* B7 = 3951Hz */
#define RS_SUB      16          /* 音程と音量の係数を更新する刻み (サンプル) */
#define RS_HYST     1.4f        /* 鳴らしている半音を選び続けやすくする倍率 */
#define RS_REL_TH   0.04f       /* 一番強い成分の -28dB 未満は拾わない (Hann のサイドローブ -31dB を避ける) */
#define RS_ABS_TH   0.001f      /* -60dBFS 未満は拾わない */
#define RS_FMAX     10000.0     /* オシレータの上限。超えるぶんはオクターブ単位で下げる */

/* ---- 波形テーブル (Wavetable) ---- */
#define RS_TLEN     1024
#define RS_TLEV     9           /* 倍音の上限 256, 128, … 1 */
#define RS_NWT      16          /* 最後 (15) は Noise = テーブルではなく乱数 */
static float g_wt[RS_NWT - 1][RS_TLEV][RS_TLEN + 1];
static int   g_wt_ready;
static const char *RS_WT_NAME[RS_NWT] = {
    "Sine", "Warm", "Tri", "Hollow", "SoftSaw", "Organ", "Square", "Pulse",
    "Saw", "VoxEe", "VoxAh", "Thin", "Bell", "Buzz", "Metal", "Noise",
};
/* 並び (倍音の少ない順、実測のスペクトル重心で並べた) → rs_wt_harm の設計番号 */
static const int RS_WT_DESIGN[RS_NWT - 1] = { 0, 1, 2, 4, 7, 3, 5, 6, 8, 10, 9, 12, 11, 13, 14 };
static const char *RS_BASIC_NAME[5] = { "Sin", "Tri", "Sqr", "Saw", "Noi" };

static void rs_fft(float *re, float *im, int n, int inverse) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = 2.0 * M_PI / len * (inverse ? 1 : -1);
        float wr = (float)cos(ang), wi = (float)sin(ang);
        for (int i = 0; i < n; i += len) {
            float cr = 1.f, ci = 0.f;
            for (int j = 0; j < len / 2; j++) {
                int a = i + j, b = i + j + len / 2;
                float xr = re[b] * cr - im[b] * ci, xi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr;        im[a] += xi;
                float ncr = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = ncr;
            }
        }
    }
}

/* テーブル t の n 次倍音 (1 起点) の振幅 (符号つき) と位相 (ラジアン、sin 基準)。後ろのテーブルほど倍音が多い */
static void rs_wt_harm(int t, int n, float *amp, float *ph) {
    float a = 0.f, p = 0.f; float fn = (float)n; int odd = n & 1;
    switch (t) {
        case 0:  a = (n == 1) ? 1.f : 0.f; break;                                   /* Sine */
        case 1:  a = 1.f / (fn * fn * fn); break;                                   /* Warm: 1/n^3 */
        case 2:  a = odd ? ((((n - 1) / 2) & 1) ? -1.f : 1.f) / (fn * fn) : 0.f; break;   /* Tri */
        case 3: { static const float d[9] = { 1.f, 0.6f, 0.4f, 0.3f, 0.f, 0.2f, 0.f, 0.15f, 0.f }; a = n <= 9 ? d[n - 1] : 0.f; break; }   /* Organ */
        case 4:  a = odd ? 1.f / powf(fn, 1.5f) : 0.f; break;                       /* Hollow: 奇数 1/n^1.5 */
        case 5:  a = odd ? 1.f / fn : 0.f; break;                                   /* Square */
        case 6:  a = sinf((float)M_PI * fn * 0.25f) / fn; p = (float)M_PI * 0.5f; break;   /* Pulse 25% */
        case 7:  a = 1.f / powf(fn, 1.5f); break;                                   /* SoftSaw */
        case 8:  a = 1.f / fn; break;                                               /* Saw */
        case 9:  a = (1.f / fn) * (0.25f + 2.5f * expf(-(fn - 5.f) * (fn - 5.f) / 4.f) + 1.5f * expf(-(fn - 9.f) * (fn - 9.f) / 6.f)); break;    /* VoxAh */
        case 10: a = (1.f / fn) * (0.25f + 2.0f * expf(-(fn - 2.f) * (fn - 2.f) / 2.f) + 6.0f * expf(-(fn - 18.f) * (fn - 18.f) / 12.f)); break; /* VoxEe */
        case 11: { static const int b[8] = { 1, 4, 7, 11, 16, 22, 29, 37 }; for (int i = 0; i < 8; i++) if (n == b[i]) a = 1.f / (1.f + 0.35f * i); break; }   /* Bell: まばらな倍音 */
        case 12: a = sinf((float)M_PI * fn * 0.06f) / (fn * 0.06f * (float)M_PI); p = (float)M_PI * 0.5f; break;   /* Thin: 6% パルス (ほぼ平坦) */
        case 13: a = n <= 64 ? 1.f / sqrtf(fn) : 0.f; p = (float)M_PI * fn * fn / 64.f; break;   /* Buzz (位相は Schroeder: ピークを抑えて音量を稼ぐ) */
        case 14: a = n <= 128 ? (n % 3 == 0 ? 1.f : 0.45f) / powf(fn, 0.25f) : 0.f; p = (float)M_PI * fn * fn / 128.f; break;   /* Metal: ほぼ平坦 + 3 の倍数を強調 */
        default: break;
    }
    *amp = a; *ph = p;
}
/* 基音の位相を sin に揃えた版 (時間方向にずらすだけなので音色は同じ)。Sine からのモーフィングで基音が打ち消し合わないようにする */
static void rs_wt_harm_aligned(int t, int n, float *amp, float *ph) {
    float a1, p1; rs_wt_harm(t, 1, &a1, &p1);
    rs_wt_harm(t, n, amp, ph);
    if (a1 < 0.f) p1 += (float)M_PI;
    *ph -= (float)n * p1;
}

static void rs_wt_build(void) {
    if (g_wt_ready) return;
    static float re[RS_TLEN], im[RS_TLEN];
    for (int t = 0; t < RS_NWT - 1; t++) {
        float gain;
        for (int lv = 0; lv < RS_TLEV; lv++) {
            int hmax = 256 >> lv;
            memset(re, 0, sizeof re); memset(im, 0, sizeof im);
            for (int n = 1; n <= hmax && n < RS_TLEN / 2; n++) {
                float a, p; rs_wt_harm_aligned(RS_WT_DESIGN[t], n, &a, &p);
                if (a == 0.f) continue;
                /* a·sin(nθ + p) = Re/Im の対に */
                float c = a * sinf(p), s = a * cosf(p);         /* a sin(nθ+p) = c cos nθ + s sin nθ */
                re[n] += c * 0.5f; re[RS_TLEN - n] += c * 0.5f;
                im[n] -= s * 0.5f; im[RS_TLEN - n] += s * 0.5f;
            }
            rs_fft(re, im, RS_TLEN, 1);
            {
                /* 音量を揃える: RMS を正弦波 (0.707) に。ただしピークは 2.0 まで (細いパルスが大きくなりすぎないように)。
                 * 段ごとに揃える (倍音の多い波形は、高い音で倍音を削るぶん小さくなってしまうため) */
                double sq = 0; float pk = 0.f;
                for (int i = 0; i < RS_TLEN; i++) { sq += (double)re[i] * re[i]; if (fabsf(re[i]) > pk) pk = fabsf(re[i]); }
                float rms = (float)sqrt(sq / RS_TLEN);
                gain = rms > 1e-9f ? 0.7071f / rms : 1.f;
                if (pk * gain > 2.f) gain = 2.f / pk;
            }
            for (int i = 0; i < RS_TLEN; i++) g_wt[t][lv][i] = re[i] * gain;
            g_wt[t][lv][RS_TLEN] = g_wt[t][lv][0];
        }
    }
    g_wt_ready = 1;
}

typedef struct {
    int   note;          /* 持っている半音 (-1 = 無し) */
    float target;        /* 目標の音量 (成分の振幅) */
    float env;           /* いまの音量 */
    float pitch;         /* いまの音程 (半音、ポルタメント後。Octave は含まない) */
    int   primed;        /* pitch が有効か */
    double phase;        /* 0..1 */
    double inc;          /* 1 サンプルの位相の進み */
    unsigned rng;
} rs_voice_t;

typedef struct {
    int sr;
    float hpf_n, lpf_n, type_n, oct_n, voice_n, shape_n, porta_n, attack_n, release_n, mix_n, vol_n;
    float mix_s, vol_s;                /* なめらかにした Mix / OSC Volume (倍率) */
    /* 分析 */
    float *ring; int rw; int fill; long count;
    float *win, *re, *im, *mag;
    float semi[128];
    /* 声 */
    rs_voice_t v[RS_VMAX];
    float last_sound, sound_before; int has_last; long last_frame, frame;
    int sub;                           /* RS_SUB の数え上げ */
    float att_c, rel_c, pitch_c;
} rs_t;

static const sfx_param_desc_t P[] = {
    { "scan_hpf", "Scan (HPF)", "Hz", 55.f, 4000.f, 0.0f, 0, 0, 1 },   /* Common: 分析する帯域の下端 (既定 55Hz = 絞らない) */
    { "scan_lpf", "Scan (LPF)", "Hz", 55.f, 4000.f, 1.0f, 0, 0, 1 },   /* Common: 分析する帯域の上端 (既定 4kHz = 絞らない) */
    { "osc_type", "OSC Type",   "",   0.f, (float)RS_NWT, 0.0f, 0, 0, 1 },   /* Common: Basic / Sine … Noise (17 個) */
    { "octave",   "Octave",     "",  -2.f, 2.f,    0.5f,  0, 0, 1 },   /* Common: -2〜+2 */
    { "voice",    "Voice",      "",   1.f, (float)RS_VMAX, 3.f / (RS_VMAX - 1), 0, 0, 1 },   /* Common: 1〜RS_VMAX (既定 4) */
    { "shape",    "OSC Shape",  "",   0.f, 1.f,    0.0f,  0, 127, 0 }, /* 128 段階 */
    { "porta",    "Portamento", "ms", 0.f, 2000.f, 0.0f,  0 },
    { "attack",   "Attack",     "ms", 1.f, 1000.f, 0.2f,  0 },
    { "release",  "Release",    "ms", 10.f, 4000.f, 0.5f, 0 },
    { "mix",      "Mix",        "%",  0.f, 100.f,  0.0f,  0 },
    { "osc_vol",  "OSC Volume", "dB", 0.f, 2.f,    0.5f,  0 },   /* オシレータだけの音量。-inf〜+6dB (50% = 0dB) */
};
enum { RP_HPF, RP_LPF, RP_TYPE, RP_OCT, RP_VOICE, RP_SHAPE, RP_PORTA, RP_ATTACK, RP_RELEASE, RP_MIX, RP_VOL, RP_N };

/* ロード時: Shape Sin / Portamento 0 / Attack 短め / Release 中くらい / Mix 0 → 50% */
static const sfx_load_preset_t RS_PRESET[] = {
    { "shape", 0.f, 0.f }, { "porta", 0.f, 0.f }, { "attack", 0.2f, 0.2f }, { "release", 0.5f, 0.5f },
    { "mix", 0.f, 0.5f }, { "osc_vol", 0.5f, 0.5f }, { 0, 0, 0 }
};

/* OSC Type: 0 = Basic、1..RS_NWT = 波形 (1 = Sine … RS_NWT = Noise) */
static int   rs_type(const rs_t *r)   { return (int)floorf(sfx_clamp01(r->type_n) * (float)RS_NWT + 0.5f); }
static float rs_scan_hz(float n)      { return 55.f * powf(4000.f / 55.f, sfx_clamp01(n)); }
static int   rs_octave(const rs_t *r) { return (int)floorf(sfx_clamp01(r->oct_n) * 4.f + 0.5f) - 2; }
static int   rs_voices(const rs_t *r) { return (int)floorf(sfx_clamp01(r->voice_n) * (float)(RS_VMAX - 1) + 0.5f) + 1; }
static float rs_porta_ms(float n)     { n = sfx_clamp01(n); return 2000.f * n * n; }            /* deck-jam-synth の glideMs */
static float rs_attack_ms(float n)    { return 1.f * powf(1000.f, sfx_clamp01(n)); }           /* 1ms〜1s (対数) */
static float rs_release_ms(float n)   { return 10.f * powf(400.f, sfx_clamp01(n)); }           /* 10ms〜4s (対数) */

static void *rs_create(int sr) {
    rs_t *r = (rs_t *)calloc(1, sizeof(rs_t));
    if (!r) return 0;
    r->sr = sr;
    r->hpf_n = P[RP_HPF].def_norm; r->lpf_n = P[RP_LPF].def_norm;
    r->type_n = P[RP_TYPE].def_norm; r->oct_n = P[RP_OCT].def_norm; r->voice_n = P[RP_VOICE].def_norm;
    r->shape_n = P[RP_SHAPE].def_norm; r->porta_n = P[RP_PORTA].def_norm; r->attack_n = P[RP_ATTACK].def_norm;
    r->release_n = P[RP_RELEASE].def_norm; r->mix_n = P[RP_MIX].def_norm; r->vol_n = P[RP_VOL].def_norm;
    r->vol_s = sfx_out_gain(r->vol_n);
    r->ring = (float *)calloc(RS_N, sizeof(float));
    r->win  = (float *)calloc(RS_N, sizeof(float));
    r->re   = (float *)calloc(RS_N, sizeof(float));
    r->im   = (float *)calloc(RS_N, sizeof(float));
    r->mag  = (float *)calloc(RS_N / 2 + 1, sizeof(float));
    for (int i = 0; i < RS_N; i++) r->win[i] = 0.5f * (1.f - cosf(2.f * (float)M_PI * i / RS_N));
    for (int i = 0; i < RS_VMAX; i++) { r->v[i].note = -1; r->v[i].rng = 0x9E3779B9u * (unsigned)(i + 1); }
    r->last_frame = -1;
    rs_wt_build();
    return r;
}
static void rs_destroy(void *s) {
    rs_t *r = (rs_t *)s; if (!r) return;
    free(r->ring); free(r->win); free(r->re); free(r->im); free(r->mag); free(r);
}
static void rs_reset(void *s) {
    rs_t *r = (rs_t *)s;
    memset(r->ring, 0, RS_N * sizeof(float)); r->rw = 0; r->fill = 0; r->count = 0;
    memset(r->semi, 0, sizeof r->semi);
    for (int i = 0; i < RS_VMAX; i++) { r->v[i].note = -1; r->v[i].target = 0.f; r->v[i].env = 0.f; r->v[i].primed = 0; r->v[i].phase = 0.0; r->v[i].inc = 0.0; }
    r->has_last = 0; r->last_frame = -1; r->frame = 0; r->sub = 0;
}
static void rs_set_param(void *s, int i, float n) {
    rs_t *r = (rs_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case RP_HPF: r->hpf_n = n; break;        case RP_LPF: r->lpf_n = n; break;
        case RP_TYPE: r->type_n = n; break;      case RP_OCT: r->oct_n = n; break;
        case RP_VOICE: r->voice_n = n; break;    case RP_SHAPE: r->shape_n = n; break;
        case RP_PORTA: r->porta_n = n; break;    case RP_ATTACK: r->attack_n = n; break;
        case RP_RELEASE: r->release_n = n; break; case RP_MIX: r->mix_n = n; break;
        case RP_VOL: r->vol_n = n; break;
        default: break;
    }
}
static int rs_step_count(void *s, int param) {
    (void)s;
    if (param == RP_TYPE) return RS_NWT + 1;
    if (param == RP_OCT) return 5;
    if (param == RP_VOICE) return RS_VMAX;
    return 0;
}

/* 新しい音を声 vi に鳴らさせる (P CLASSIC: 直前に鳴らした音から滑り始める) */
static void rs_sound(rs_t *r, int vi, int note) {
    rs_voice_t *v = &r->v[vi];
    if (r->has_last) {
        v->pitch = (r->last_frame == r->frame) ? r->sound_before : r->last_sound;
        v->primed = 1;
    } else {
        v->primed = 0;                 /* 最初の音は滑らない */
    }
    if (r->last_frame != r->frame) { r->sound_before = r->last_sound; r->last_frame = r->frame; }
    r->last_sound = (float)note; r->has_last = 1;
    v->note = note;
}

/* 1 フレームの分析: 半音ごとの振幅 → 声の割り当て */
static void rs_analyse(rs_t *r) {
    const int N = RS_N;
    for (int i = 0; i < N; i++) { r->re[i] = r->ring[(r->rw + i) % N] * r->win[i]; r->im[i] = 0.f; }
    rs_fft(r->re, r->im, N, 0);
    const float binhz = (float)r->sr / N;
    int k_lo = (int)(50.f / binhz), k_hi = (int)(4200.f / binhz);
    if (k_lo < 2) k_lo = 2;
    if (k_hi > N / 2 - 2) k_hi = N / 2 - 2;
    for (int k = k_lo - 1; k <= k_hi + 1; k++) r->mag[k] = sqrtf(r->re[k] * r->re[k] + r->im[k] * r->im[k]);
    memset(r->semi, 0, sizeof r->semi);
    float top = 0.f;
    /* Scan: この帯域のピークだけを見る (端の値は「絞らない」= 範囲いっぱい) */
    const float scan_lo = r->hpf_n <= 0.f ? 0.f : rs_scan_hz(r->hpf_n);
    const float scan_hi = r->lpf_n >= 1.f ? 1e9f : rs_scan_hz(r->lpf_n);
    for (int k = k_lo; k <= k_hi; k++) {
        float m = r->mag[k];
        if (!(m > r->mag[k - 1] && m >= r->mag[k + 1])) continue;
        /* 放物線補間 (振幅のまま)。Hann 窓の正弦波: 振幅 A → ピーク A·N/4 */
        float a = r->mag[k - 1], c = r->mag[k + 1], den = a - 2.f * m + c;
        float d = (den < -1e-12f) ? 0.5f * (a - c) / den : 0.f;
        if (d > 0.5f) d = 0.5f; else if (d < -0.5f) d = -0.5f;
        float pk = m - 0.25f * (a - c) * d;
        float hz = ((float)k + d) * binhz;
        if (hz < scan_lo || hz > scan_hi) continue;
        float amp = pk * 4.f / N;
        int note = (int)floorf(69.f + 12.f * log2f(hz / 440.f) + 0.5f);
        if (note < RS_NOTE_LO || note > RS_NOTE_HI) continue;
        if (amp > r->semi[note]) r->semi[note] = amp;
        if (amp > top) top = amp;
    }
    float th = top * RS_REL_TH; if (th < RS_ABS_TH) th = RS_ABS_TH;
    int nv = rs_voices(r);

    /* 強い順に nv 個 (鳴らしている半音は RS_HYST 倍して比べる) */
    int pick[RS_VMAX]; int np = 0;
    unsigned char held[128]; memset(held, 0, sizeof held);
    for (int i = 0; i < RS_VMAX; i++) if (r->v[i].note >= 0 && r->v[i].target > 0.f) held[r->v[i].note] = 1;
    unsigned char used[128]; memset(used, 0, sizeof used);
    for (int j = 0; j < nv; j++) {
        int best = -1; float bs = 0.f;
        for (int n = RS_NOTE_LO; n <= RS_NOTE_HI; n++) {
            if (used[n] || r->semi[n] < th) continue;
            float sc = r->semi[n] * (held[n] ? RS_HYST : 1.f);
            if (sc > bs) { bs = sc; best = n; }
        }
        if (best < 0) break;
        used[best] = 1; pick[np++] = best;
    }
    /* 選ばれなかった半音を持つ声は離す。選ばれた半音を持つ声は続ける */
    unsigned char taken[128]; memset(taken, 0, sizeof taken);
    for (int i = 0; i < RS_VMAX; i++) {
        rs_voice_t *v = &r->v[i];
        if (v->note >= 0 && v->target > 0.f && i < nv && used[v->note] && !taken[v->note]) {
            v->target = r->semi[v->note]; taken[v->note] = 1;
        } else {
            v->target = 0.f;
        }
    }
    /* 新しい半音は、空いている声のうち一番小さい音量のものへ (強い半音から順に) */
    for (int j = 0; j < np; j++) {
        int n = pick[j];
        if (taken[n]) continue;
        int vi = -1; float lo = 1e9f;
        /* 同じ半音を鳴らし終えかけている声があれば、それを続ける (分析のちらつきで鳴らし直し = 滑り直しにならないように) */
        for (int i = 0; i < nv; i++) if (r->v[i].note == n && r->v[i].target <= 0.f) { vi = i; break; }
        if (vi >= 0) { r->v[vi].target = r->semi[n]; taken[n] = 1; continue; }
        for (int i = 0; i < nv; i++) if (r->v[i].target <= 0.f && r->v[i].env < lo) { lo = r->v[i].env; vi = i; }
        if (vi < 0) break;
        rs_sound(r, vi, n);
        r->v[vi].target = r->semi[n]; taken[n] = 1;
    }
    r->frame++;
}

/* polyBLEP (位相 t、進み dt) */
static inline float rs_blep(float t, float dt) {
    if (t < dt) { t /= dt; return t + t - t * t - 1.f; }
    if (t > 1.f - dt) { t = (t - 1.f) / dt; return t * t + t + t + 1.f; }
    return 0.f;
}
static inline float rs_noise(rs_voice_t *v) {
    v->rng = v->rng * 1664525u + 1013904223u;
    return (float)(v->rng >> 8) / 8388608.f - 1.f;
}
static inline float rs_basic(rs_voice_t *v, int w, float ph, float dt) {
    switch (w) {
        case 0: return sinf(2.f * (float)M_PI * ph);
        case 1: return ph < 0.25f ? 4.f * ph : (ph < 0.75f ? 2.f - 4.f * ph : 4.f * ph - 4.f);     /* Tri (sin と同じ向き) */
        case 2: { float o = ph < 0.5f ? 1.f : -1.f; float p2 = ph + 0.5f; if (p2 >= 1.f) p2 -= 1.f;
                  return o + rs_blep(ph, dt) - rs_blep(p2, dt); }
        case 3: return 2.f * ph - 1.f - rs_blep(ph, dt);
        default: return rs_noise(v);
    }
}
static inline float rs_table(int t, int lv, float ph) {
    float x = ph * RS_TLEN; int i = (int)x; float fr = x - (float)i;
    if (i >= RS_TLEN) { i = RS_TLEN - 1; fr = 1.f; }
    const float *tb = g_wt[t][lv];
    return tb[i] + (tb[i + 1] - tb[i]) * fr;
}

/* Shape → (波形 a, 波形 b, b の割合)。
 * Basic: a / b = 0..4 (Sin Tri Sqr Saw Noise) の隣どうしを連続にモーフィング。
 * 波形: a = 0 (Sine のテーブル)、b = 選んだ波形 (0..RS_NWT-1。RS_NWT-1 = Noise)、割合 = Shape そのもの */
static void rs_shape(const rs_t *r, int *a, int *b, float *w) {
    float s = sfx_clamp01(r->shape_n);
    int ty = rs_type(r);
    if (ty == 0) {
        float x = s * 4.f; int i = (int)x; if (i > 3) i = 3;
        *a = i; *b = i + 1; *w = x - (float)i;
    } else {
        *a = 0; *b = ty - 1; *w = s;
    }
}

static void rs_process(void *s, float *L, float *R, int frames) {
    rs_t *r = (rs_t *)s;
    const int wt = rs_type(r) != 0;
    int wa, wb; float ww; rs_shape(r, &wa, &wb, &ww);
    const int oct = rs_octave(r);
    const float mix_t = sfx_clamp01(r->mix_n);
    const float mix_step = (mix_t - r->mix_s) / (float)(frames > 0 ? frames : 1);
    const float vol_t = sfx_out_gain(r->vol_n);
    const float vol_step = (vol_t - r->vol_s) / (float)(frames > 0 ? frames : 1);

    for (int n = 0; n < frames; n++) {
        /* --- 分析 --- */
        r->ring[r->rw] = 0.5f * (L[n] + R[n]);
        r->rw = (r->rw + 1) % RS_N;
        r->count++;
        if (++r->fill >= RS_HOP) { r->fill = 0; rs_analyse(r); }

        /* --- 係数と音程 (RS_SUB サンプルごと) --- */
        if (r->sub == 0) {
            float tau = rs_porta_ms(r->porta_n) / 1000.f / 3.f;       /* P CLASSIC: 時定数 = 時間 / 3 */
            r->pitch_c = tau <= 0.f ? 1.f : 1.f - expf(-(float)RS_SUB / (tau * (float)r->sr));
            r->att_c = 1.f - expf(-1.f / (rs_attack_ms(r->attack_n) * 0.001f * (float)r->sr));
            r->rel_c = 1.f - expf(-1.f / (rs_release_ms(r->release_n) * 0.001f * (float)r->sr));
            for (int i = 0; i < RS_VMAX; i++) {
                rs_voice_t *v = &r->v[i];
                if (v->note < 0) continue;
                float target = (float)v->note;
                if (!v->primed) { v->pitch = target; v->primed = 1; }
                v->pitch += (target - v->pitch) * r->pitch_c;
                double hz = 440.0 * exp2(((double)v->pitch + 12.0 * oct - 69.0) / 12.0);
                while (hz > RS_FMAX) hz *= 0.5;
                v->inc = hz / (double)r->sr;
            }
        }
        if (++r->sub >= RS_SUB) r->sub = 0;

        /* --- オシレータ --- */
        float osc = 0.f;
        for (int i = 0; i < RS_VMAX; i++) {
            rs_voice_t *v = &r->v[i];
            if (v->note < 0) continue;
            v->env += (v->target - v->env) * (v->target > v->env ? r->att_c : r->rel_c);
            if (v->target <= 0.f && v->env < 1e-5f) { v->env = 0.f; v->note = -1; continue; }
            float ph = (float)v->phase, dt = (float)v->inc, o;
            if (!wt) {
                o = rs_basic(v, wa, ph, dt);
                if (ww > 0.f) o += (rs_basic(v, wb, ph, dt) - o) * ww;
            } else {
                /* 倍音の上限 = ナイキスト / 周波数。256 >> lv がそれ以下になる段を使う */
                int lv = 0; float hmax = 0.5f / (dt > 1e-9f ? dt : 1e-9f);
                while (lv < RS_TLEV - 1 && (float)(256 >> lv) > hmax) lv++;
                o = rs_table(wa, lv, ph);                 /* wa は常に Sine */
                if (ww > 0.f && wb != wa) { float o2 = (wb >= RS_NWT - 1) ? rs_noise(v) : rs_table(wb, lv, ph); o += (o2 - o) * ww; }
            }
            osc += o * v->env;
            v->phase += v->inc; if (v->phase >= 1.0) v->phase -= 1.0;
        }

        /* --- Mix (等パワー) --- */
        r->mix_s += mix_step; r->vol_s += vol_step;
        osc *= r->vol_s;
        float gd, gw; sfx_eqpow(r->mix_s, &gd, &gw);
        L[n] = L[n] * gd + osc * gw;
        R[n] = R[n] * gd + osc * gw;
    }
    r->mix_s = mix_t; r->vol_s = vol_t;
}

static void rs_format(void *s, int i, float n, char *buf, int len) {
    rs_t *r = (rs_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case RP_HPF: case RP_LPF: { float hz = rs_scan_hz(n); if (hz < 1000.f) snprintf(buf, (size_t)len, "%.0fHz", hz); else snprintf(buf, (size_t)len, "%.1fkHz", hz / 1000.f); break; }
        case RP_TYPE:  { int k = (int)floorf(n * (float)RS_NWT + 0.5f); snprintf(buf, (size_t)len, "%s", k == 0 ? "Basic" : RS_WT_NAME[k - 1]); break; }
        case RP_OCT:   snprintf(buf, (size_t)len, "%+d", (int)floorf(n * 4.f + 0.5f) - 2); break;
        case RP_VOICE: snprintf(buf, (size_t)len, "%d", (int)floorf(n * (float)(RS_VMAX - 1) + 0.5f) + 1); break;
        case RP_SHAPE:
            if (!r || rs_type(r) == 0) {
                float x = n * 4.f; int k = (int)x; if (k > 3) k = 3;
                int pc = (int)floorf((x - (float)k) * 100.f + 0.5f);
                if (pc <= 0) snprintf(buf, (size_t)len, "%s", k == 0 ? "Sin" : RS_BASIC_NAME[k]);
                else if (pc >= 100) snprintf(buf, (size_t)len, "%s", k + 1 == 4 ? "Noise" : RS_BASIC_NAME[k + 1]);
                else snprintf(buf, (size_t)len, "%s>%s%d", RS_BASIC_NAME[k], RS_BASIC_NAME[k + 1], pc);
            } else {
                snprintf(buf, (size_t)len, "%.0f%%", n * 100.f);      /* Sine → 選んだ波形 */
            }
            break;
        case RP_PORTA:   snprintf(buf, (size_t)len, "%.0fms", rs_porta_ms(n)); break;
        case RP_ATTACK:  { float ms = rs_attack_ms(n); if (ms < 10.f) snprintf(buf, (size_t)len, "%.1fms", ms); else snprintf(buf, (size_t)len, "%.0fms", ms); break; }
        case RP_RELEASE: { float ms = rs_release_ms(n); if (ms < 1000.f) snprintf(buf, (size_t)len, "%.0fms", ms); else snprintf(buf, (size_t)len, "%.2fs", ms / 1000.f); break; }
        case RP_MIX:     snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case RP_VOL:     sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        default: buf[0] = 0; break;
    }
}

const subfx_class_t subfx_resynth = {
    .id = "resynth", .name = "ReSynth",
    .n_params = RP_N, .params = P,
    .create = rs_create, .destroy = rs_destroy,
    .set_param = rs_set_param, .set_tempo = 0,
    .process = rs_process, .reset = rs_reset,
    .format_value = rs_format,
    .step_count = rs_step_count,
    .load_preset = RS_PRESET,
    .force_insert = 1,          /* OutGain を持たないので、Insert であることを明示する */
    .no_focus = 1,              /* FX Focus は出さない (代わりに Scan (HPF) / Scan (LPF)。ユーザー仕様) */
    .has_tail = 1,              /* 解除後は入力 0 で Release の余韻を鳴らし切る */
};
