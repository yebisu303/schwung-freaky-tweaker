/* view.h — Patch Mode の表示 (System Settings > View > Mode、v1.11.0)
 *
 * FX を通った後の出力 (L+R の平均) を溜めて、128x39 ドットの絵にするためのデータを作る。
 *   Waveform     : 流れる波形。横 128 ドット = 1 小節 (BPM 連動)。1 ドットごとにその区間の最大 / 最小
 *   Oscilloscope : 直近 46ms (2048 サンプル) を 128 点で。立ち上がりのゼロクロスで揃える
 *   (この 2 つの縦は固定 2 倍: -6dBFS で上下いっぱい)
 *   Spectrum     : 20Hz〜20kHz を対数で 128 本、縦 -60〜0dBFS を 39 ドット。バー + ピークホールド (2 秒)
 * 音声スレッドは view_feed だけを呼ぶ (リングと列の更新のみ。FFT は view_format = 画面側の読み出しで行う)。
 */
#ifndef FXM_VIEW_H
#define FXM_VIEW_H

#define VIEW_W        128
#define VIEW_H        39
#define VIEW_RING     8192
#define VIEW_FFT_N    4096
#define VIEW_SCOPE_N  2048       /* オシロスコープに出す長さ (サンプル) */
#define VIEW_DB_MIN   (-60.f)
#define VIEW_PEAK_HOLD_S 2.0     /* ピークホールド (ユーザー指定) */
#define VIEW_FALL_PX_S   20.0    /* バーとピークの落ちる速さ (ドット / 秒。約 31dB / 秒) */
#define VIEW_GAIN        2.f     /* Waveform / Oscilloscope の縦の倍率 (固定 2 倍 = +6dB。-6dBFS で上下いっぱい、それより大きい音は上下で切れる)。
                                  * 自動倍率 (最大値に合わせて伸縮) も試したが、縦幅が動くのが気になるとのことで固定にした (ユーザー指定 2026-12-11) */

enum { VIEW_NORMAL = 0, VIEW_WAVEFORM, VIEW_SCOPE, VIEW_SPECTRUM, VIEW_N_MODES };

typedef struct {
    int sr;
    float ring[VIEW_RING];
    int w;
    /* Waveform */
    float colmin[VIEW_W], colmax[VIEW_W];
    int col_w;                  /* いま溜めている列 */
    float cur_min, cur_max;
    double col_acc;
    /* Spectrum */
    float bar[VIEW_W], peak[VIEW_W];
    double peak_t[VIEW_W];
    double last_t;
    int spec_primed;
} fxm_view_t;

void view_init(fxm_view_t *v, int sr);
void view_feed(fxm_view_t *v, const float *L, const float *R, int frames, float bpm);
/* buf へ 1 文字 = 1 値 ('0' + 値) で書く。先頭 1 文字は種類 (W / O / S)。戻り値 = 文字数。now = 経過サンプル数
 *   W: 128 列 x (上端, 下端)  各 0..38 (0 = 一番上)
 *   O: 128 点の y             各 0..38
 *   S: 128 本のバーの高さ 0..39、続けて 128 本のピークの高さ 0..39 */
int view_format(fxm_view_t *v, int mode, double now, char *buf, int len);
const char *view_mode_name(int mode);
#endif
