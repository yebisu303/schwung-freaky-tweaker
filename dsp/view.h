/* view.h — Patch Mode の表示 (System Settings > View > Mode、v1.11.0)
 *
 * FX を通った後の出力 (L+R の平均) を溜めて、128x39 ドットの絵にするためのデータを作る。
 *   Waveform     : 流れる波形。横 128 ドット = 1 小節 (BPM 連動)。1 ドットごとにその区間の最大 / 最小
 *   Oscilloscope : 直近 46ms (2048 サンプル) を 128 点で。立ち上がりのゼロクロスで揃える
 *   (この 2 つの縦は等倍: 0dBFS で上下いっぱい)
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
/* Waveform / Oscilloscope の縦は等倍 (0dBFS で上下いっぱい)。自動倍率 → 固定 2 倍と試したが、ユーザー指定で等倍に戻した (2026-12-12。
 * 小さく見える Line In のレベル差は、Loudness の表示に足す View > Loudness Offset で扱う) */

/* 番号は settings.txt (view_mode) に保存されるので変えないこと。画面での並びは A-Z 順 (view_mode_order) */
enum { VIEW_NORMAL = 0, VIEW_WAVEFORM, VIEW_SCOPE, VIEW_SPECTRUM, VIEW_LOUDNESS, VIEW_N_MODES };

/* Loudness (ユーザー仕様 2026-12-12): LUFS (ITU-R BS.1770 の K 特性、左右のパワーの合計。左右とも 0dBFS のサイン波 = 0.0 LUFS)
 *   Short-term : 直近 3 秒 (規格どおり。v1.12.0 は 300ms だった。ユーザー指定で v1.12.1 から 3 秒)
 *   Integrated : Mode を Loudness に切り替えたときからの累計。規格どおりのゲート付き (400ms のブロック、100ms ごと。
 *                -70 LUFS 未満と、平均より 10 LU 以上小さいブロックは数えない) → 無音になっても値は下がらない */
#define VIEW_LD_CHUNK_MS 10
#define VIEW_LD_ST_CHUNKS 300         /* 3 秒 */
#define VIEW_LD_RING 300              /* 10ms のチャンクを持つ数 (Short-term の 3 秒ぶん。400ms のブロックもここから取る) */
#define VIEW_LD_BLK_CHUNKS 40         /* 400ms */
#define VIEW_LD_HOP_CHUNKS 10         /* 100ms */
#define VIEW_LD_BINS 1000             /* -70.0 .. +30.0 LUFS を 0.1 LU 刻み */

typedef struct {
    int sr;
    float ring[VIEW_RING];
    int w;
    /* Waveform */
    float colmin[VIEW_W], colmax[VIEW_W];
    int col_w;                  /* いま溜めている列 */
    float cur_min, cur_max;
    double col_acc;
    /* 列ごとの「パッチが ON だったか」(ユーザー指定 2026-12-12): Waveform は、押してから離すまでの区間だけを反転して描く */
    unsigned char colflag[VIEW_W];
    int cur_flag;
    /* Loudness */
    double kb[2][3], ka[2][2];         /* K 特性: [0] = 高域シェルフ, [1] = ハイパス。b0 b1 b2 / a1 a2 */
    double kz[2][2][2];                /* [ch][段][z1, z2] */
    double chunk_e; int chunk_n, chunk_len;
    double chunks[VIEW_LD_RING]; int chunk_w, chunk_cnt, hop_cnt;
    unsigned int ld_count[VIEW_LD_BINS]; double ld_sum[VIEW_LD_BINS];
    int ld_offset;                     /* View > Level Offset (dB、1dB 刻み。v1.12.0 での名称は Loudness Offset): Loudness の Short-term / Integrated の表示に足し、
                                        * Waveform / Oscilloscope の縦もこの分だけ拡大・縮小する。Spectrum には掛けない */
    /* Spectrum */
    float bar[VIEW_W], peak[VIEW_W];
    double peak_t[VIEW_W];
    double last_t;
    int spec_primed;
} fxm_view_t;

void view_init(fxm_view_t *v, int sr);
void view_loud_reset(fxm_view_t *v);          /* Integrated を 0 から数え直す (Mode を Loudness にしたとき) */
int view_mode_step(int mode, int delta);
void view_loud_feed(fxm_view_t *v, const float *L, const float *R, int frames);   /* Mode が Loudness の間だけ呼ぶ */       /* 画面での並び (A-Z) で 1 つ進めた / 戻した Mode */
/* active = このブロックの間パッチが ON か (Waveform の列に印を付ける) */
void view_feed(fxm_view_t *v, const float *L, const float *R, int frames, float bpm, int active);
/* buf へ 1 文字 = 1 値 ('0' + 値) で書く。先頭 1 文字は種類 (W / O / S)。戻り値 = 文字数。now = 経過サンプル数
 *   W: 128 列 x (上端, 下端)  各 0..38 (0 = 一番上)、続けて 128 列の印 ('1' = その列の間にパッチが ON だった)
 *   O: 128 点の y             各 0..38
 *   S: 128 本のバーの高さ 0..39、続けて 128 本のピークの高さ 0..39
 *   L: "L<Short-term x10>,<Integrated x10>" (整数。-9999 = 小さすぎて出せない / まだ測れていない) */
int view_format(fxm_view_t *v, int mode, double now, char *buf, int len);
const char *view_mode_name(int mode);
#endif
