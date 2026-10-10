/* palette_rgb.h — LEDパレットの実RGB値と、RGB→最近傍パレットindex変換 */
#ifndef FXM_PALETTE_RGB_H
#define FXM_PALETTE_RGB_H

#include <stdint.h>

/* shared/constants.mjs のパレット (index 0..127) の実RGB */
extern const uint8_t fxm_palette_rgb[128][3];

/* 任意のRGB(0..255)に最も近いパレットindexを返す。
 * index 0(黒)は「消灯」と区別できないため候補から除外する。 */
uint8_t fxm_rgb_to_palette(uint8_t r, uint8_t g, uint8_t b);

/* ある色について「暗い ⇄ その色 ⇄ 白」の階調を n 段階ぶん作る。
 *
 * 【なぜ単純な掛け算ではだめか】
 * パレットの 128 色は明度の階段として並んでいない。特に暗部は色数が少なく
 * 間隔が粗いので、RGB を一律に 0.7 倍・0.5 倍…としても、最近傍を取ると
 * 同じ index に潰れてしまう (赤は 2 段階しか取れなかった)。
 * そこで「線の近くに実在するパレット色」を集め、明るさ順に並べてから
 * 等間隔に拾う。こうすると色によらず n 段階に近い数が確保できる。
 *
 * out[0] が最も暗く、out[n-1] が最も明るい。戻り値は実際に埋めた数。 */
int fxm_shade_ramp(uint8_t r, uint8_t g, uint8_t b, int to_white,
                   uint8_t *out, int n);

/* 使用中のパレット色 used[0..n_used-1] のどれからも、見た目がなるべく遠い
 * パレット index を返す (v1.9.0)。新しいパッチの色決めに使う。
 * 候補は明るく彩度のある色だけ。seed は乱数の状態 (同点候補の中から選ぶのに使う)。 */
uint8_t fxm_pick_distinct_color(const uint8_t *used, int n_used, unsigned *seed);
/* パレット色 2 つの見た目の距離 (Oklab。明度差は半分に割り引く)。テスト・診断用 */
double fxm_palette_distance(uint8_t a, uint8_t b);

#endif
