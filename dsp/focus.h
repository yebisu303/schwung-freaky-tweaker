/* focus.h — FX Focus: FX を適用する帯域を切り分ける
 *
 * Flat から右へ回すと HPF (最大 8kHz)、左へ回すと LPF (最低 250Hz)。
 * 通過帯域だけが FX へ入り、阻止帯域は**原音のまま**出力へ合流する。
 *
 * 足し戻して元の音に戻るよう、Linkwitz-Riley 4次 (Butterworth 2次を2段) を使う。
 * 単純な1次フィルタで分けて足すと、カットオフ付近で位相がずれて音が凹む。
 *
 * LR4 の性質: LPF出力 + HPF出力 = 入力 (全域で振幅が平坦。ただし位相は回る)
 * 位相が回るぶん、原音そのものとは波形が変わるが、帯域バランスは保たれる。
 */
#ifndef FXM_FOCUS_H
#define FXM_FOCUS_H

typedef struct { float z1, z2; } biquad_state_t;

typedef struct {
    int   sr;
    float cur_n;      /* 現在の設定値 (0..1) */
    float last_hz;    /* 係数を作ったときのカットオフ (変化時だけ作り直す) */
    /* Flat ⇄ フィルタ の乗り換えフェード。
     * 切替の瞬間、band は「入力そのもの」から「フィルタ出力 (状態は空)」へ
     * 1 サンプルで飛ぶ。これが低域の「モコッ」として聞こえるので、
     * 20ms かけて入れ替える。 */
    float xf;         /* 0..1。1 = 完全にフィルタ側 */
    int   last_mode;  /* 直前のモード (0=Flat / 1=LPF / 2=HPF)。切替検出用 */
    /* Butterworth 2次を2段 = LR4。L/R × 2段 */
    float b0, b1, b2, a1, a2;      /* LPF 係数 */
    float hb0, hb1, hb2;           /* HPF 係数 (a1/a2 は共通) */
    biquad_state_t lp[2][2], hp[2][2];   /* [ch][stage] */
} focus_t;

void focus_init(focus_t *f, int sr);
void focus_reset(focus_t *f);
/* 0.5 = Flat / <0.5 = LPF (250Hz まで) / >0.5 = HPF (8kHz まで) */
int  focus_is_flat(float n);
/* 入力を「FX へ入れる帯域 (bandL/R)」と「素通しする帯域 (thruL/R)」に分ける。
 * Flat のときは呼ばなくてよい (band = 入力、thru = 0)。 */
void focus_split(focus_t *f, float n, const float *inL, const float *inR,
                 float *bandL, float *bandR, float *thruL, float *thruR, int frames);
/* 表示用の文字列 ("flat" / "LP1.2k" / "HP800") */
void focus_format(float n, char *buf, int len);

#endif
