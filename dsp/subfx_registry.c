/* subfx_registry.c — サブFXの登録テーブル。新FXはここに1行追加。 */
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "subfx.h"

/* モジュールのインストール先 (ホストが create のときに渡す) */
static char g_module_dir[400] = ".";
void sfx_set_module_dir(const char *dir) {
    if (dir && dir[0]) snprintf(g_module_dir, sizeof(g_module_dir), "%s", dir);
}
const char *sfx_module_dir(void) { return g_module_dir; }

void sfx_format_gain(char *buf, int len, float gain) {
    if (gain <= 0.0005f) { snprintf(buf, (size_t)len, "-inf"); return; }
    float db = 20.f * log10f(gain);
    if (db > -0.05f && db < 0.05f) snprintf(buf, (size_t)len, "0.0dB");
    else snprintf(buf, (size_t)len, "%+.1fdB", db);
}

/* 短い順 (ノブ右回しで長くなる)。三連符と付点も含む。 */
/* 拍長テーブル。値は4分音符を1とした長さ。
 * 短い順に並べる = ノブを右に回すほど長くなる。
 * 注: 1/48 と 1/32T、1/96 と 1/64T は同じ長さなので、重複を避けて
 *     短い側は分数表記(1/128, 1/96, 1/64, 1/48)、以降は三連符表記に統一している。 */
const float sfx_division_quarters[SFX_N_DIVISIONS] = {
    1.f/32.f,     /* 1/128 */
    1.f/24.f,     /* 1/96  (= 1/64T) */
    1.f/16.f,     /* 1/64  */
    1.f/12.f,     /* 1/48  (= 1/32T) */
    0.125f,       /* 1/32  */
    1.f/6.f,      /* 1/16T */
    0.25f,        /* 1/16  */
    1.f/3.f,      /* 1/8T  */
    0.5f,         /* 1/8   */
    2.f/3.f,      /* 1/4T  */
    0.75f,        /* 1/8D  付点8分 */
    1.f,          /* 1/4   */
    4.f/3.f,      /* 1/2T  */
    2.f,          /* 1/2   */
    4.f,          /* 1bar  */
    8.f,          /* 2bar  */
    16.f,         /* 4bar  */
    32.f,         /* 8bar  */
};
const char *sfx_division_names[SFX_N_DIVISIONS] = {
    "1/128", "1/96", "1/64", "1/48",
    "1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4T", "1/8D",
    "1/4", "1/2T", "1/2", "1bar", "2bar", "4bar", "8bar"
};

/* Triplet で切り替える一覧 (v1.9.20)。値は 4 分音符 = 1 */
const float sfx_div_straight_q[SFX_N_DIV_STRAIGHT] = {
    1.f/32.f, 1.f/16.f, 0.125f, 0.25f, 0.5f, 0.75f, 1.f, 2.f, 4.f, 8.f, 16.f, 32.f
};
const char *sfx_div_straight_name[SFX_N_DIV_STRAIGHT] = {
    "1/128", "1/64", "1/32", "1/16", "1/8", "1/8D", "1/4", "1/2", "1bar", "2bar", "4bar", "8bar"
};
/* 三連符: 小節を分母にした表記。1/24 の小節 = 1/16 三連 = 1/6 拍 … 12/3 = 4 小節 */
const float sfx_div_triplet_q[SFX_N_DIV_TRIPLET] = {
    1.f/6.f, 1.f/3.f, 2.f/3.f, 4.f/3.f, 8.f/3.f, 16.f/3.f, 32.f/3.f, 16.f
};
const char *sfx_div_triplet_name[SFX_N_DIV_TRIPLET] = {
    "1/24", "1/12", "1/6", "1/3", "2/3", "4/3", "8/3", "12/3"
};
_Static_assert(sizeof(sfx_div_straight_q) / sizeof(sfx_div_straight_q[0]) == SFX_N_DIV_STRAIGHT, "straight table");
_Static_assert(sizeof(sfx_div_triplet_q) / sizeof(sfx_div_triplet_q[0]) == SFX_N_DIV_TRIPLET, "triplet table");

/* テーブル要素数と SFX_N_DIVISIONS の不一致はコンパイル時に弾く。
 * (両者がずれると division index が配列外を指し、名前がNULLになる) */
_Static_assert(sizeof(sfx_division_quarters) / sizeof(sfx_division_quarters[0])
               == SFX_N_DIVISIONS, "division quarters table size mismatch");
_Static_assert(sizeof(sfx_division_names) / sizeof(sfx_division_names[0])
               == SFX_N_DIVISIONS, "division names table size mismatch");

extern const subfx_class_t subfx_filter;
extern const subfx_class_t subfx_bitcrush;
extern const subfx_class_t subfx_saturator;
extern const subfx_class_t subfx_eq3;
extern const subfx_class_t subfx_gate;
extern const subfx_class_t subfx_effgate;
extern const subfx_class_t subfx_flanger;
extern const subfx_class_t subfx_noise;
extern const subfx_class_t subfx_chorus;
extern const subfx_class_t subfx_codec;
extern const subfx_class_t subfx_resynth;   /* v1.11.0 */
extern const subfx_class_t subfx_particulizer;
extern const subfx_class_t subfx_phaser;
extern const subfx_class_t subfx_pitchshift;
extern const subfx_class_t subfx_midinote;
extern const subfx_class_t subfx_midicc;
extern const subfx_class_t subfx_midipc;
extern const subfx_class_t subfx_delay_send;
extern const subfx_class_t subfx_delay_insert;
extern const subfx_class_t subfx_dubsiren;
extern const subfx_class_t subfx_euclidsampler;
extern const subfx_class_t subfx_reverb_send;
extern const subfx_class_t subfx_reverb_insert;
extern const subfx_class_t subfx_reverse;
extern const subfx_class_t subfx_rhythmgate;
extern const subfx_class_t subfx_roll;
extern const subfx_class_t subfx_beatrepeat;
extern const subfx_class_t subfx_shimmer_send;
extern const subfx_class_t subfx_shimmer_insert;
extern const subfx_class_t subfx_tapestop;
extern const subfx_class_t subfx_warp;
extern const subfx_class_t subfx_tapeecho_insert;
extern const subfx_class_t subfx_tapeecho_send;

/* 登録順 = FX選択画面の並び順。
 * 「Insert FX」「Send FX」「Sound Generator」の3カテゴリに分け、各カテゴリ内はA-Z。
 * ジョグは登録順に進むので、画面の見た目と移動が一致する。
 * (パッチはFXを id で保存しているので、並びを変えても互換性に影響しない) */
static const subfx_class_t *g_registry[] = {
    /* ---- Insert FX (A-Z) ---- */
    &subfx_eq3,              /* 3Band EQ (v1.9.32。表示名の並びで先頭) */
    &subfx_beatrepeat,
    &subfx_bitcrush,
    &subfx_chorus,
    &subfx_delay_insert,
    &subfx_filter,
    &subfx_flanger,
    &subfx_effgate,          /* 表示名 "Gate" (v1.9.0。id は effgate のまま) */
    &subfx_codec,
    &subfx_particulizer,
    &subfx_phaser,
    &subfx_pitchshift,
    &subfx_resynth,          /* ReSynth (v1.11.0) */
    &subfx_reverb_insert,
    &subfx_reverse,
    &subfx_rhythmgate,
    &subfx_roll,
    &subfx_saturator,
    &subfx_shimmer_insert,
    &subfx_tapeecho_insert,
    &subfx_tapestop,
    &subfx_warp,
    /* ---- Send FX (A-Z) ---- */
    &subfx_delay_send,
    &subfx_reverb_send,
    &subfx_shimmer_send,
    &subfx_tapeecho_send,
    /* ---- Sound Generator (A-Z) ---- */
    &subfx_dubsiren,
    &subfx_euclidsampler,
    &subfx_noise,
    /* --- MIDI Tool --- */
    &subfx_midicc,
    &subfx_midinote,
    &subfx_midipc,
    /* ---- 非表示 (v1.9.0) ----
     * ここから下は FX 選択画面に出さない。ただし登録は残すので、
     * 過去にこの FX で作ったパッチはそのまま読めて鳴る。
     * 復活させるときは、上の該当カテゴリへ行を戻して SFX_N_HIDDEN を減らす。
     * 【規約】非表示の FX は必ず末尾にまとめる (subfx_visible_count が
     * 「先頭から何個が見えるか」で判定しているため)。 */
    &subfx_gate,             /* Noise Gate */
};
#define SFX_N_HIDDEN 1

int subfx_count(void) { return (int)(sizeof(g_registry) / sizeof(g_registry[0])); }
int subfx_visible_count(void) { return subfx_count() - SFX_N_HIDDEN; }

const subfx_class_t *subfx_get(int idx) {
    if (idx < 0 || idx >= subfx_count()) return 0;
    return g_registry[idx];
}

int subfx_index_of(const char *id) {
    if (!id) return -1;
    for (int i = 0; i < subfx_count(); i++)
        if (strcmp(g_registry[i]->id, id) == 0) return i;
    return -1;
}

const subfx_class_t *subfx_find(const char *id) {
    int i = subfx_index_of(id);
    return i < 0 ? 0 : g_registry[i];
}
