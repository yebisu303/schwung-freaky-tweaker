/* fxm_palette_rgb[] — shared/constants.mjs のLEDパレット実RGB値
 * (パッド色のRGB指定 → 最近傍パレットindex変換に使用) */
#include "palette_rgb.h"

const uint8_t fxm_palette_rgb[128][3] = {
    {  0,  0,  0},  /*   0 */
    {255, 64, 50},  /*   1 */
    {128,  4,  0},  /*   2 */
    {201, 60,  0},  /*   3 */
    {172, 31,  0},  /*   4 */
    {140, 80, 24},  /*   5 */
    { 73, 24,  4},  /*   6 */
    {250,220, 59},  /*   7 */
    {255,197, 22},  /*   8 */
    {182,255, 14},  /*   9 */
    {121,255, 24},  /*  10 */
    { 52,194, 22},  /*  11 */
    { 79,138,  4},  /*  12 */
    { 98,255, 85},  /*  13 */
    { 41,125, 83},  /*  14 */
    { 38,158,114},  /*  15 */
    { 49,173,255},  /*  16 */
    { 54, 99,252},  /*  17 */
    { 26, 52,255},  /*  18 */
    { 28, 12,230},  /*  19 */
    { 21, 57,153},  /*  20 */
    { 57, 55,255},  /*  21 */
    { 87, 34,255},  /*  22 */
    {151, 43,255},  /*  23 */
    {133, 33,120},  /*  24 */
    {255, 16, 50},  /*  25 */
    {255, 43,212},  /*  26 */
    {166, 52, 33},  /*  27 */
    {153, 86, 40},  /*  28 */
    {135,103,  0},  /*  29 */
    {144,130, 31},  /*  30 */
    { 74,135,  0},  /*  31 */
    {  0,127, 18},  /*  32 */
    { 24, 83,178},  /*  33 */
    { 98, 75,173},  /*  34 */
    {115, 58,103},  /*  35 */
    {248,188,175},  /*  36 */
    {255,155,118},  /*  37 */
    {255,191, 95},  /*  38 */
    {217,175,113},  /*  39 */
    {255,244,128},  /*  40 */
    {191,186,105},  /*  41 */
    {188,204,136},  /*  42 */
    {174,255,153},  /*  43 */
    {124,221,159},  /*  44 */
    {137,180,125},  /*  45 */
    {128,243,255},  /*  46 */
    {122,206,252},  /*  47 */
    {104,161,211},  /*  48 */
    {133,143,194},  /*  49 */
    {187,170,242},  /*  50 */
    {205,187,228},  /*  51 */
    {239,139,176},  /*  52 */
    {133,157,140},  /*  53 */
    {107,117,110},  /*  54 */
    {132,144,155},  /*  55 */
    {106,112,117},  /*  56 */
    {136,133,157},  /*  57 */
    {108,106,117},  /*  58 */
    {157,133,156},  /*  59 */
    {116,106,116},  /*  60 */
    {156,157,133},  /*  61 */
    {116,117,106},  /*  62 */
    {157,132,132},  /*  63 */
    {117,106,106},  /*  64 */
    {102, 25, 20},  /*  65 */
    { 33,  8,  6},  /*  66 */
    { 70,  3,  0},  /*  67 */
    { 40,  0,  0},  /*  68 */
    { 93, 23,  0},  /*  69 */
    { 32, 13,  0},  /*  70 */
    { 71, 12,  0},  /*  71 */
    { 28,  8,  0},  /*  72 */
    { 59, 43, 20},  /*  73 */
    { 28, 19, 10},  /*  74 */
    { 37, 14,  5},  /*  75 */
    { 13,  6,  2},  /*  76 */
    {100, 88, 23},  /*  77 */
    { 32, 28,  7},  /*  78 */
    {102, 78,  8},  /*  79 */
    { 33, 25,  2},  /*  80 */
    { 72,102,  5},  /*  81 */
    { 23, 33,  1},  /*  82 */
    { 48,102,  9},  /*  83 */
    { 15, 33,  3},  /*  84 */
    { 20, 77,  8},  /*  85 */
    {  6, 25,  2},  /*  86 */
    { 31, 55,  1},  /*  87 */
    { 10, 17,  0},  /*  88 */
    { 39,102, 34},  /*  89 */
    { 12, 33, 11},  /*  90 */
    { 20, 62, 41},  /*  91 */
    {  8, 25, 16},  /*  92 */
    { 19, 82,102},  /*  93 */
    {  6, 22, 33},  /*  94 */
    { 19, 69,102},  /*  95 */
    {  6, 22, 33},  /*  96 */
    { 21, 39,100},  /*  97 */
    {  7, 12, 32},  /*  98 */
    { 10, 20,102},  /*  99 */
    {  3,  6, 33},  /* 100 */
    { 11,  4, 92},  /* 101 */
    {  3,  1, 29},  /* 102 */
    { 10, 28, 76},  /* 103 */
    {  4, 11, 30},  /* 104 */
    { 22, 22,102},  /* 105 */
    {  7,  7, 33},  /* 106 */
    { 34, 13,102},  /* 107 */
    { 11,  4, 33},  /* 108 */
    { 60, 17,102},  /* 109 */
    { 19,  5, 33},  /* 110 */
    { 53, 13, 48},  /* 111 */
    { 17,  4, 15},  /* 112 */
    {102,  6, 20},  /* 113 */
    { 33,  2,  6},  /* 114 */
    {102, 17, 84},  /* 115 */
    { 33,  5, 27},  /* 116 */
    {  0,  0,  0},  /* 117 */
    { 89, 89, 89},  /* 118 */
    { 26, 26, 26},  /* 119 */
    {255,255,255},  /* 120 */
    { 89, 89, 89},  /* 121 */
    {204,204,204},  /* 122 */
    { 64, 64, 64},  /* 123 */
    { 20, 20, 20},  /* 124 */
    {  0,  0,255},  /* 125 */
    {  0,255,  0},  /* 126 */
    {255,  0,  0},  /* 127 */
};

uint8_t fxm_rgb_to_palette(uint8_t r, uint8_t g, uint8_t b) {
    long best = -1;
    uint8_t bi = 120; /* White */
    for (int i = 1; i < 128; i++) {
        long dr = (long)r - fxm_palette_rgb[i][0];
        long dg = (long)g - fxm_palette_rgb[i][1];
        long db = (long)b - fxm_palette_rgb[i][2];
        /* 知覚重み付き距離 (緑に敏感) */
        long d = 2 * dr * dr + 4 * dg * dg + 3 * db * db;
        if (best < 0 || d < best) { best = d; bi = (uint8_t)i; }
    }
    return bi;
}


#include <math.h>

/* --- Oklab (Björn Ottosson) ---
 * 知覚的に均等な色空間。ここでの距離が「見た目の近さ」に対応するので、
 * パレットから色を選ぶときに RGB 距離より自然な結果になる。 */
static double srgb_lin(double c) {
    c /= 255.0;
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
static void to_oklab(int r, int g, int b, double *L, double *A, double *B) {
    double rl = srgb_lin(r), gl = srgb_lin(g), bl = srgb_lin(b);
    double l = 0.4122214708*rl + 0.5363325363*gl + 0.0514459929*bl;
    double m = 0.2119034982*rl + 0.6806995451*gl + 0.1073969566*bl;
    double s = 0.0883024619*rl + 0.2817188376*gl + 0.6299787005*bl;
    l = cbrt(l); m = cbrt(m); s = cbrt(s);
    *L = 0.2104542553*l + 0.7936177850*m - 0.0040720468*s;
    *A = 1.9779984951*l - 2.4285922050*m + 0.4505937099*s;
    *B = 0.0259040371*l + 0.7827717662*m - 0.8086757660*s;
}

/* パレット 128 色の Oklab 座標 (初回に計算して覚える) */
static double g_pal_lab[128][3];
static int    g_pal_lab_ok = 0;
static void ensure_pal_lab(void) {
    if (g_pal_lab_ok) return;
    for (int i = 0; i < 128; i++)
        to_oklab(fxm_palette_rgb[i][0], fxm_palette_rgb[i][1], fxm_palette_rgb[i][2],
                 &g_pal_lab[i][0], &g_pal_lab[i][1], &g_pal_lab[i][2]);
    g_pal_lab_ok = 1;
}

int fxm_shade_ramp(uint8_t r, uint8_t g, uint8_t b, int to_white,
                   uint8_t *out, int n) {
    if (n <= 0) return 0;
    ensure_pal_lab();

    /* 【方式】OKLCH で「色相を固定し、明度だけ動かす」。
     * これが色調の変化を最も抑える定石 (CSS Color 4 のグラデーション推奨方式)。
     * 白 (無彩色) へ向かうときは彩度も落とす必要があるので、明度の上昇に
     * 合わせて彩度を線形に 0 へ寄せる。黒へ向かうときは彩度をそのまま保つ
     * (暗い色は彩度が高くても色相が保たれる)。
     *
     * 各点で Oklab 距離が最小のパレット色を取る。距離が閾値を超えたら
     * その段は捨てる (無理に遠い色を拾うと色相が変わって見える)。
     * パレットに「その色相で明度だけ違う色」が少ない場合は段階数が減るが、
     * それはアルゴリズムでは超えられない制約なので受け入れる。
     *
     * v1.5.2 で「暗い側も使って段階数を稼ぐ」方式を試したが、色相ブレが戻り
     * 高速点滅に見える色が出たため v1.5.3 でこちらへ戻した。 */
    double L0, A0, B0;
    to_oklab(r, g, b, &L0, &A0, &B0);
    double C0 = sqrt(A0 * A0 + B0 * B0);
    double h0 = atan2(B0, A0);

    double L1, A1, B1;
    if (to_white) to_oklab(255, 255, 255, &L1, &A1, &B1);
    else          to_oklab(0, 0, 0, &L1, &A1, &B1);

    const double MAXD = 0.12;
    uint8_t got[8]; int filled = 0;
    for (int s = 0; s < n && s < 8; s++) {
        double t = (n == 1) ? 0.0 : (double)s / (n - 1);
        double L = L0 + (L1 - L0) * t;
        double C = to_white ? C0 * (1.0 - t) : C0;
        double A = C * cos(h0), B = C * sin(h0);
        int best = -1; double bd = 1e9;
        for (int i = 0; i < 128; i++) {
            double dl = g_pal_lab[i][0] - L, da = g_pal_lab[i][1] - A, db = g_pal_lab[i][2] - B;
            double d = sqrt(dl * dl + da * da + db * db);
            if (d < bd) { bd = d; best = i; }
        }
        if (best < 0 || bd > MAXD) continue;
        int dup = 0;
        for (int k = 0; k < filled; k++) if (got[k] == (uint8_t)best) { dup = 1; break; }
        if (!dup) got[filled++] = (uint8_t)best;
    }
    if (filled == 0) {
        uint8_t v = fxm_rgb_to_palette(r, g, b);
        for (int i = 0; i < n; i++) out[i] = v;
        return 1;
    }
    for (int i = 1; i < filled; i++) {
        uint8_t v = got[i]; double lv = g_pal_lab[v][0];
        int j = i;
        while (j > 0 && g_pal_lab[got[j-1]][0] > lv) { got[j] = got[j-1]; j--; }
        got[j] = v;
    }
    for (int i = 0; i < n; i++) {
        int k = (int)((double)i * filled / n);
        if (k >= filled) k = filled - 1;
        out[i] = got[k];
    }
    return filled;
}


/* ---- 既存の色と被らない色を選ぶ (v1.9.0) ----
 *
 * 【なぜ色相の乱数ではだめか】
 * 以前は HSV の色相を乱数で決めていたが、パッドに出るのは「最近傍のパレット色」で、
 * 彩度の高い色相環 360° が実際には 17 色にしか分かれない (実測)。しかも色相ごとの
 * 幅が不均等 (赤紫は 70° ぶんが同じ色) なので、数個作っただけで同じ色が出ていた。
 *
 * 【方式】候補を「パッドで実際に光る色」= パレット色そのものにする。
 *   1. 明るく (max(R,G,B) が高い)、彩度のある (Oklab の C が高い) パレット色を候補にする
 *   2. 各候補について、使用中の色すべてとの Oklab 距離の最小値を求める
 *   3. その最小距離が最大になる候補 = 「どの既存色からも一番遠い色」を選ぶ
 *      (同点に近い候補が複数あれば乱数で選び、毎回同じ並びにならないようにする)
 * 鮮やかな候補 (第 1 群) だけでは見分けにくくなってきたら、淡い色 (第 2 群) も混ぜる。
 *
 * 距離は明度の差を半分に割り引く。LED では明度差より色相差のほうが見分けやすい。 */
static double pick_dist(int a, int b) {
    double dl = (g_pal_lab[a][0] - g_pal_lab[b][0]) * 0.5;
    double da = g_pal_lab[a][1] - g_pal_lab[b][1];
    double db = g_pal_lab[a][2] - g_pal_lab[b][2];
    return sqrt(dl * dl + da * da + db * db);
}
static int pick_tier(int i) {   /* 1 = 鮮やか, 2 = 淡い, 3 = やや暗い, 0 = 候補外 */
    int r = fxm_palette_rgb[i][0], g = fxm_palette_rgb[i][1], b = fxm_palette_rgb[i][2];
    int mx = r > g ? r : g; if (b > mx) mx = b;
    double C = sqrt(g_pal_lab[i][1] * g_pal_lab[i][1] + g_pal_lab[i][2] * g_pal_lab[i][2]);
    if (mx >= 240 && C >= 0.15) return 1;
    if (mx >= 200 && C >= 0.09) return 2;
    if (mx >= 140 && C >= 0.10) return 3;   /* やや暗い色。他に空きが無いときだけ使う */
    return 0;
}
/* 第 1 群で確保できる最小距離がこれを下回ったら、第 2 群も候補に入れる。
 * 0.10 は「隣り合う鮮やかな色どうし」(実測: 橙 8 と 黄 7 = 0.04、緑 10 と 13 = 0.03) より
 * 大きく、「はっきり別の色」(赤 1 と 橙 8 = 0.22) より小さい値。 */
#define PICK_WIDEN_BELOW 0.10
#define PICK_FULL_BELOW  0.02

double fxm_palette_distance(uint8_t a, uint8_t b) {
    ensure_pal_lab();
    return pick_dist(a & 127, b & 127);
}

uint8_t fxm_pick_distinct_color(const uint8_t *used, int n_used, unsigned *seed) {
    ensure_pal_lab();
    double score[128]; int tier[128];
    double best1 = -1.0, best2 = -1.0, best_all = -1.0;
    for (int i = 1; i < 128; i++) {
        tier[i] = pick_tier(i);
        score[i] = -1.0;
        if (!tier[i]) continue;
        /* 同じ RGB の重複エントリ (例: 118 と 121) は若い番号だけ残す */
        if (fxm_rgb_to_palette(fxm_palette_rgb[i][0], fxm_palette_rgb[i][1],
                               fxm_palette_rgb[i][2]) != i) { tier[i] = 0; continue; }
        double dmin = 9.0;                      /* 使用中の色が無ければ全候補が同点 */
        for (int k = 0; k < n_used; k++) {
            double d = pick_dist(i, used[k] & 127);
            if (d < dmin) dmin = d;
        }
        score[i] = dmin;
        if (tier[i] == 1 && dmin > best1) best1 = dmin;
        if (tier[i] <= 2 && dmin > best2) best2 = dmin;
        if (dmin > best_all) best_all = dmin;
    }
    /* 第 3 群は、第 1・2 群が使い切られて「ほぼ同じ色」しか残っていないときだけ */
    int max_tier = (best1 >= PICK_WIDEN_BELOW) ? 1 : (best2 >= PICK_FULL_BELOW) ? 2 : 3;
    double best = (max_tier == 1) ? best1 : (max_tier == 2) ? best2 : best_all;
    if (best < 0.0) return 120;                 /* 候補なし (起こらないはず) */

    /* 最良の 85% 以上を「同点」とみなし、その中から乱数で選ぶ */
    int pool[128], np = 0;
    for (int i = 1; i < 128; i++)
        if (tier[i] && tier[i] <= max_tier && score[i] >= best * 0.85) pool[np++] = i;
    if (np == 0) return 120;
    *seed = *seed * 1664525u + 1013904223u;
    return (uint8_t)pool[(*seed >> 16) % (unsigned)np];
}
