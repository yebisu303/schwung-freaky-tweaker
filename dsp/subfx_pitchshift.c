/* subfx_pitchshift.c — Pitch Shifter (Insert)
 *
 * 出来るだけナチュラルにピッチを変える。内部は2段構成:
 *
 *   1. Pitch (持続シフト) … 2ヘッドのグラニュラー方式。
 *      遅延バッファを一定速度で読むと必ず端に当たるので、
 *      2つの読み出しヘッドを交互にクロスフェードして継ぎ目を隠す。
 *      わずかなざらつきは出るが、持続的なシフトが可能。
 *
 *   2. LFO (ビブラート) … 遅延変調方式。
 *      サイン波で「下がって戻る」を往復するので読み出し位置が元に戻り、
 *      バッファの端に当たらない。こちらは非常にナチュラル。
 *      トリガーONで位相を0へ戻し、必ず「下がり」から始まる。
 *
 * Bend Time (Common, v1.9.2) … FX を ON にしてから Pitch が指定量へ達するまでの時間。
 *   0ms なら従来どおり最初から指定量。ON の検出は set_gate (patch_active) で行う。
 *   対象は Pitch (持続シフト) だけで、LFO には掛からない。
 *
 * Pitch=0 で LFO だけ使うのが最も自然。Pitch を大きく動かすと
 * グラニュラー特有のざらつきが出る (方式上の限界)。
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "subfx.h"
#include "octaver.h"

#define PS_CENT_MAX     1200.f    /* Pitch / LFO Amount の可変幅 (±) */
/* ブロックの長さ (= 切り出し周期)。
 * 文献では 50msec 程度が良いとされる。小さすぎると低音が再現できず、
 * 大きすぎると滑らかにならない。ピッチ量によらず常にこの周期で刻む。 */
#define PS_GRAIN_MS     50.f
/* LFO 変調に使える遅延の上限。
 * ピッチ振幅 = 2πA/T なので、遅い周期で深く振るには長い遅延が要る。
 * 1000ms なら 1bar(120BPM=2s) で ±1200ct が出る。それ以上の周期は
 * 上限で頭打ちになり緩やかなドリフトになる (方式上の限界)。 */
#define PS_LFO_MAX_MS   1000.f
#define PS_FADE_MS      3.f       /* 解除/再開時の出力フェード */
#define PS_BEND_MAX_MS  1000.f   /* Bend Time の上限 */
/* --- Mode = Tight: 音量変化のタイミングを原音と一致させる (v1.9.5 で作り直し) ---
 * ピッチシフト自体は Smooth と同じ処理。その出力の「音量の形」だけを原音のものに差し替える:
 *
 *     出力 = Wet x ( 原音の包絡 / Wet の包絡 )
 *
 * Wet の包絡で割ることで、レイテンシぶん遅れて付いている Wet 自身の音量変化を打ち消し
 * (平らにし)、そこへ原音の包絡を掛け直す。音量の立ち上がり・減衰・無音は原音と同時になる。
 * 鳴っている「中身」(音色・ピッチ) はレイテンシぶん前のもののまま。
 *
 * 包絡は「瞬時に立ち上がり、25ms 保持してから 10ms で下降」。保持を入れるのは、波形の 1 周期ごとの
 * 山谷を拾わないため (拾うと 2 つの包絡の比が音声帯域で揺れ、低音が歪む)。40Hz の周期が 25ms。
 *
 * 【v1.9.4 の Tight は廃止】アタックを検出して原音へ切り替える方式だった。実機で、入力音量の差で
 * 効きがばらつき、±1 オクターブでは結果が原音とほとんど変わらない、と指摘された。
 * 【試して捨てた案】ブロックを 22ms に縮め、低域 (50ms) と高域 (22ms) に帯域分割して別々に変換する。
 *   分割周波数の前後 1/3 オクターブの音が両方の帯域に入り、別々の遅延で変換された 2 つが干渉して
 *   音量が 90% 脈動した。ブロックを縮めるだけだと約 90Hz 以下のピッチが動かなくなる */
#define PS_ENV_HOLD_MS   25.f
#define PS_ENV_REL_MS    10.f
#define PS_ENV_FLOOR     0.001f   /* Wet の包絡の下限 (-60dB)。無音で割って雑音を持ち上げないため */
#define PS_ENV_MAX_GAIN  16.f     /* 持ち上げの上限 (+24dB)。アタックの瞬間、Wet 側にはまだ「直前の小さい音」
                                   * しか無い。上限が無いとそれを際限なく持ち上げてしまう */
#define PS_ENV_GAIN_MS   1.f      /* ゲインの追従。ジッパーノイズを避ける最小限 */
/* --- エンジンは 3 種あるが、v1.9.7 で Tight A に固定した ---
 *   Smooth  … 従来の音 (基準遅延が深く、+1200ct で Wet が 127ms 遅れる)
 *   Tight B … 基準遅延を必要最小限にしたグラニュラー + 包絡の差し替え (同 29ms)
 *   Tight A … Tight B と同じ。ただし **Pitch がちょうど ±1200ct のときだけ**、サブバンド分割 +
 *             位相倍化 / 半減 (octaver.c) に切り替わる。グレインを使わないので遅れは数 ms〜20ms、
 *             音量の形は原音のまま。Bend や FX Amount で動いている間はグラニュラーで鳴らし、
 *             ±1200ct に到達して落ち着いたら 15ms で乗り換える
 * 実機で聴き比べた結果「Tight A 一択」となり、Mode パラメータは外した (v1.9.7)。
 * **3 種のコードはすべて残してある**ので、PS_MODE を変えれば切り替えられる。
 * パラメータとして出し直すなら、P[] に
 *     { "mode", "Mode", "", 0.f, 1.f, 0.0f, 0, 0, 1 },
 * を足し、ps_set_param にその case、ps_format に { "Smooth", "Tight A", "Tight B" } の表示、
 * step_count に 3 を戻す (v1.9.6 のソースを参照)。
 *
 * (廃止した案: v1.9.4 の Tight = アタック検出 → 原音へ切替。実機で「入力音量の差で効きがばらつき、
 *  ±1 オクターブでは原音とほとんど変わらない」。v1.9.5 の Tight A = Smooth のピッチシフト + 包絡の
 *  差し替え。実機で「ピッチシフトの効果がほとんど得られない」= 127ms 遅れた音に包絡を掛けても、
 *  元々ほとんど鳴っていない区間を持ち上げるだけだった) */
#define PS_MODE          1        /* 0 = Smooth / 1 = Tight A / 2 = Tight B */
#define PS_OCT_CENTS     1199.5f  /* これ以上なら「ちょうど ±1 オクターブ」とみなす (Pitch はレンジの両端が ±1200ct) */
#define PS_OCT_WARM_MS   40.f     /* フィルタバンクを回し始めてから乗り換えるまで待つ時間 (低域の立ち上がり) */
#define PS_OCT_XFADE_MS  15.f
#define PS_TIGHT_MARGIN  48.0     /* Tight B: 基準遅延の余裕 (サンプル) */
/* Tight のブロック長 (v1.9.51): ブロック長 × |drift| を一定 (PS_TIGHT_GD_MS × 1.0) にする = ピッチの変化量が大きいほど短い。
 * グラニュラーの遅れは「ブロック長 × |drift| / 2」で決まるので、+1200ct (drift 1.0) では 25ms のブロックで遅れが半分になる。
 * 2 本のヘッドの位相合わせには「周期 ≤ ブロック長 × |drift| / 2 = 12.5ms」(80Hz 以上) が要り、積を一定にすればこの条件も
 * ピッチによらず同じ。下限 25ms (これより短いと 80Hz 以下が揃わない)、上限 50ms (従来の長さ。長くすると Bend 中の
 * 先読みが遠くなり遅れが増える)。+700ct (drift 0.5) 以下は従来どおり 50ms。
 * ユーザー報告「Rise 中のヨレ」の 2 つ目の要素 (Rise 中に遅れが 0 → 約 20ms まで伸び、到達でサブバンドの 2〜11ms へ戻る) を
 * 和らげる。方式上なくせはしない */
#define PS_TIGHT_GD_MS   25.f
#define PS_TIGHT_GMIN_MS 25.f
#define PS_TIGHT_GMAX_MS 50.f
#define PS_MIN_DIV      2         /* division表の 1/64 から (0=1/128, 1=1/96 は除く) */

typedef struct { float env; float hold; } ps_env_t;   /* Tight 用の包絡 (ps_env_step) */

/* グラニュラー 1 系統ぶんの状態 (v1.9.4 で ps_t から切り出した)。
 *   [0] Smooth … 従来の音 (基準遅延が深い)
 *   [1] Tight B 用 … 基準遅延を必要最小限に、周期推定を速く
 * 2 系統とも入力履歴と周期推定は常に回しておき、Mode を切り替えた瞬間から使えるようにする */
#define PS_N_GR 2
typedef struct {
    float *bufL, *bufR;       /* 入力履歴 */
    double g_phase;           /* A ブロックの進行 0..1 */
    double phase_b;           /* B ブロック独自の位相 (A と半周ずれ) */
    double cur_grain;         /* 今のブロック長 (周期の整数倍に合わせた値)。切れ目で更新 */
    double grain_a, grain_b;  /* 各ブロックが「自分が始まったときの長さ」を持つ */
    double off_a, off_b;      /* 頭からの遅延のずれの累積 */
    double base_a, base_b;    /* 頭で決めた基準遅延 */
    int    grain_warm;
    float  in_prev; int zc_count; float period_est;   /* 入力の基本周期の推定 */
    float  maxdelay;          /* 今の Wet の最大遅延 (サンプル) */
} ps_gr_t;

typedef struct {
    int sr;
    ps_gr_t gr[PS_N_GR];
    ps_env_t ev_in, ev_wet;         /* Tight: 原音と Wet の包絡 */
    int   ev_warm;                  /* 確保からのサンプル数 (バッファが埋まるまで持ち上げない) */
    float ev_gain;                  /* 同: 今掛けているゲイン */
    oct_t oct;                      /* Tight A: ±1 オクターブ専用のサブバンド変換 */
    float oct_mix;                  /* 0 = グラニュラー, 1 = サブバンド */
    float oct_warm;                 /* フィルタバンクを回し始めてからのサンプル数 */
    int   oct_dir;                  /* 今回している向き (+1 / -1 / 0 = 止めている) */
    float eng_mix;                  /* 0 = gr[0], 1 = gr[1]。Mode 切替を 10ms でつなぐ */
    float env_mix;                  /* 0 = 包絡の差し替えなし, 1 = あり。同上 */
    float *lfoL, *lfoR;       /* LFO 段の入力 = Pitch 段の出力 */
    int buflen, widx;

    /* LFO */
    double lfo_ph;            /* 0..1 */
    int    lfo_on;
    float  bpm;
    /* クリック防止:
     *  - lfo_gain: LFO 経路の有効度。ON/OFF を数msで滑らかに切り替える
     *  - cur_amount: Amount のスムージング。急変させると遅延量が飛んでプツッと鳴る */
    float  lfo_gain;
    float  cur_amount;
    double cur_d;             /* 実際に使う遅延量 (スムージング後) */
    float  shift_gain;        /* Pitch 段の有効度 (0=素通し, 1=グラニュラー)。切替を滑らかに */
    float  out_gain_env;      /* 出力全体のフェード (現在値) */
    float  out_gain_target;   /* 同 目標。release で 0 にしてフェードアウトさせる */
    float  eq_w, eq_gd, eq_gw; /* 等パワーの係数のキャッシュ (w → 原音 / 加工音のゲイン) */
    /* Pitch 変更のスムージング。
     * ratio を即座に変えると、両ブロックの遅延位置がその場で飛んで
     * プツッと鳴る (ノブを回している間ずっと鳴り続ける)。 */
    double cur_ratio;
    double rt_prev, rt_slope; /* Pitch の行き先の動き (Tight の基準遅延の先読み用) */

    float pitch_n, rate_n, amount_n, trig_n, mix_n, out_n;
    /* Bend(Rise) / Bend(Fall) (v1.9.2 / v1.9.7)。
     *  gate     … ホストから見た FX の ON/OFF。-1 = 不明 (set_gate が一度も来ていない /
     *             reset・release の直後)。不明→ON も「立ち上がり」として扱う
     *  bend_pos … 0 = 0ct、1 = 指定の Pitch。ON の間は Rise の時間で 0→1、
     *             OFF の間は Fall の時間で 1→0 へ、セント上を直線で動く。
     *             Fall = 0ms なら OFF の時点で 0 に落ちる (v1.9.6 までと同じ) */
    float bend_n;             /* Bend(Rise) */
    float fall_n;             /* Bend(Fall) */
    int   mode;               /* PS_MODE 固定。0 = Smooth, 1 = Tight A, 2 = Tight B */
    int   gate;
    double bend_pos;
    /* LFO 変調の遅延 (中心 PS_LFO_MAX_MS/2 を基準に ± で振る) */
} ps_t;

static const sfx_param_desc_t P[] = {
    { "pitch",      "Pitch",     "ct",   -1200.f, 1200.f, 0.5f,  0 },
    { "lfo_rate",   "LFO Rate",  "",     0.f, 1.f,        0.55f, 1 },   /* 1/4 付近 */
    { "lfo_amount", "LFO Amount","%",    0.f, 100.f,      0.0f,  0 },
    { "lfo_trig",   "LFO Trig",  "",    0.f, 1.f,        0.f,   0 },
    { "mix",        "Mix",       "%",    0.f, 100.f,      0.0f,  0 },
    { "out_gain",   "OutGain",   "dB",   0.f, 2.f,        0.5f,  0 },
    /* Common (v1.9.2。v1.9.7 で表示名を Bend Time → Bend(Rise) に変更)。
     * 【重要】key はパッチの保存名なので "bend_time" のまま据え置く (既存パッチとの互換)。
     * 既定 0ms = 従来どおり。PARAM_STEPS 200 なので 1 ノッチ 5ms */
    { "bend_time",  "Bend(Rise)", "ms",  0.f, PS_BEND_MAX_MS, 0.0f, 0, 0, 1 },
    /* Common (v1.9.7)。パッドを離してから原音のピッチへ戻るまでの時間。
     * 0ms = 従来どおり即座に戻る。0 以外のときは、戻り切るまでホストに素通しを待たせる
     * (hold_release)。詳細は ps_hold_release。 */
    { "bend_fall",  "Bend(Fall)", "ms",  0.f, PS_BEND_MAX_MS, 0.0f, 0, 0, 1 },
};

/* ロード時: Mix 0→100、Trigger OFF→ON、LFO Amount は控えめに */
static const sfx_load_preset_t PS_PRESET[] = {
    { "pitch", 0.500000f, 1.000000f },
    { "lfo_rate", 0.000000f, 0.000000f },
    { "lfo_amount", 0.000000f, 0.000000f },
    { "lfo_trig", 1.000000f, 1.000000f },
    { "mix", 1.000000f, 1.000000f },
    { "out_gain", 0.500000f, 0.500000f },
    { "bend_time", 0.000000f, 0.000000f },
    { "bend_fall", 0.000000f, 0.000000f },
    { 0, 0, 0 }
};

static float ps_bend_ms(float n) { return PS_BEND_MAX_MS * sfx_clamp01(n); }

/* ±0 付近を細かく: 中央 0.5 を 0 として、両側に3乗カーブ */
static float ps_cents(float n) {
    float x = (sfx_clamp01(n) - 0.5f) * 2.f;      /* -1..1 */
    return PS_CENT_MAX * x * x * x;
}
/* 0% 付近を細かく: 単極の2乗カーブ */
static float ps_amount01(float n) { float x = sfx_clamp01(n); return x * x; }
static int ps_div_index(float n) {
    /* 1/64 (index 2) 〜 8bar (index N-1) */
    int span = SFX_N_DIVISIONS - 1 - PS_MIN_DIV;
    int i = PS_MIN_DIV + (int)(sfx_clamp01(n) * span + 0.5f);
    if (i > SFX_N_DIVISIONS - 1) i = SFX_N_DIVISIONS - 1;
    return i;
}

static void *ps_create(int sr) {
    ps_t *p = (ps_t *)calloc(1, sizeof(ps_t));
    p->sr = sr;
    p->buflen = (int)(2.2f * sr);             /* LFO 最大遅延 + 余裕 */
    for (int k = 0; k < PS_N_GR; k++) {
        p->gr[k].bufL = (float *)calloc((size_t)p->buflen, sizeof(float));
        p->gr[k].bufR = (float *)calloc((size_t)p->buflen, sizeof(float));
        p->gr[k].phase_b = 0.5;
    }
    p->lfoL = (float *)calloc((size_t)p->buflen, sizeof(float));
    p->lfoR = (float *)calloc((size_t)p->buflen, sizeof(float));
    p->pitch_n = P[0].def_norm; p->rate_n = P[1].def_norm; p->amount_n = P[2].def_norm;
    p->mix_n = P[4].def_norm; p->out_n = P[5].def_norm;
    p->bpm = 120.f;
    p->out_gain_target = 1.f;
    p->bend_n = 0.f; p->fall_n = 0.f; p->gate = -1; p->bend_pos = 1.0;
    p->mode = PS_MODE;
    p->ev_gain = 1.f;
    p->eq_w = 0.f; p->eq_gd = 1.f; p->eq_gw = 0.f;
    oct_init(&p->oct, (float)sr);
    return p;
}
static void ps_destroy(void *s) {
    ps_t *p = (ps_t *)s; if (!p) return;
    for (int k = 0; k < PS_N_GR; k++) { free(p->gr[k].bufL); free(p->gr[k].bufR); }
    free(p->lfoL); free(p->lfoR); free(p);
}
static void ps_reset(void *s) {
    ps_t *p = (ps_t *)s;
    /* バッファ (2.2秒×4本) は memset しない。swap 時にオーディオスレッドで走ると
     * ドロップアウトになる。出力は out_gain_env が 0 から立ち上がるので、
     * 古い内容が一瞬読まれても聞こえない。 */
    p->lfo_gain = 0.f; p->cur_amount = 0.f; p->cur_d = 0.0; p->shift_gain = 0.f;
    p->out_gain_env = 0.f; p->out_gain_target = 1.f;
    for (int k = 0; k < PS_N_GR; k++) {
        ps_gr_t *g = &p->gr[k];
        g->base_a = g->base_b = 0.0; g->off_a = g->off_b = 0.0;
        g->cur_grain = 0.0; g->grain_warm = 0; g->grain_a = g->grain_b = 0.0; g->phase_b = 0.5;
        g->g_phase = 0.0; g->maxdelay = 0.f;
    }
    p->eng_mix = (p->mode >= 1) ? 1.f : 0.f;
    oct_reset(&p->oct); p->oct_mix = 0.f; p->oct_warm = 0.f; p->oct_dir = 0;
    p->env_mix = (p->mode >= 1) ? 1.f : 0.f;
    p->ev_in.env = p->ev_wet.env = 0.f; p->ev_in.hold = p->ev_wet.hold = 0.f; p->ev_gain = 1.f;
    p->cur_ratio = 1.0;
    p->widx = 0; p->lfo_ph = 0.0;
    /* パッチ切替で呼ばれる。ON のまま別パッチから戻ってきた場合、ホストは set_gate(1) を
     * 送り続けているだけなので立ち上がりが見えない。不明へ戻して次の set_gate(1) で曲げ直す */
    p->gate = -1;
}
/* パッチが解除されたとき。
 * 素早くパンチインし直すと、前回の粒の途中の位置から再開して不連続になる。
 * ゲイン系を 0 に戻しておき、次回はフェードインからやり直させる。
 * (バッファ自体は消さない。消すと再開時に無音になる) */
static void ps_release(void *s) {
    ps_t *p = (ps_t *)s;
    /* lfo_ph は 0 に戻さない。戻すと遅延量がその瞬間に飛んでプツッと鳴る。
     * 位相は「次に Trigger が ON になったとき」に set_param 側で 0 へ戻す。 */
    p->lfo_on = 0;
    /* 【重要】shift_gain / lfo_gain をここで 0 にしてはいけない。
     * 0 にすると出力が「グラニュラー音」から「原音」へその場で飛び、
     * 出力フェードが始まる前にプツッと鳴る (パンチイン解除時のノイズ)。
     * 出力フェードだけを掛け、段のゲインは process 内で滑らかに追従させる。
     * 位置 (g_pos/g_phase) も保つ: 0 にすると再開時に読み出しが飛ぶ。 */
    /* Bend(Fall) が設定されているときは出力を落とさない。落とすとピッチが戻る途中が
     * 聞こえなくなる (3ms でフェードアウトしてしまう)。Fall = 0ms (既定) では従来どおり。 */
    if (ps_bend_ms(p->fall_n) < 0.5f) p->out_gain_target = 0.f;
    /* release は「解除」のほか「シーケンスのゲート頭」でも呼ばれる (同じパッチを隙間なく
     * 並べた場合、patch_active は 1 のまま)。ゲート頭ごとに曲げ直すため不明へ戻す */
    p->gate = -1;
}
/* ホストが毎ブロック patch_active を渡してくる。立ち上がりで Bend をやり直す */
static void ps_set_gate(void *s, int on) {
    ps_t *p = (ps_t *)s;
    on = on ? 1 : 0;
    /* 立ち上がりで Bend をやり直す。ただし戻すのは gate が「不明」のときだけ
     * (= 解除やパッチ切替の直後)。Bend(Fall) の最中に押し直したときは、今いる高さから
     * 上げ直す (0 へ戻すとピッチが飛ぶ)。Fall = 0ms なら gate 0 の時点で 0 なので同じ。 */
    if (on && p->gate < 0) p->bend_pos = 0.0;
    else if (on && p->gate == 0 && p->bend_pos < 1.0 && ps_bend_ms(p->bend_n) < 0.5f) {
        /* Rise = 0ms なら押した瞬間に指定のピッチへ。Fall の途中から押し直した場合、
         * ratio の 20ms 追従が聞こえてしまうので、追従後の値へ飛ばす */
        p->bend_pos = 1.0;
        p->cur_ratio = pow(2.0, (double)ps_cents(p->pitch_n) / 1200.0);
    }
    p->gate = on;
}
/* 解除されたあとも鳴らし続けたいか (ホストはこの間、素通しへのクロスフェードを待つ)。
 * Bend(Fall) の最中と、その直後にグラニュラーが原音へ戻り切るまで (shift_gain は 8ms で追従)。
 * これが無いと、ホストが 3ms で原音へ切り替えてしまい Fall が聞こえない。
 * Fall = 0ms (既定) では常に 0 を返すので、ホストの動きは v1.9.6 までと 1 サンプルも変わらない。 */
static int ps_hold_release(void *s) {
    const ps_t *p = (const ps_t *)s;
    if (p->gate != 0 || ps_bend_ms(p->fall_n) < 0.5f) return 0;
    return (p->bend_pos > 0.0005) || (p->shift_gain > 0.01f);
}
static void ps_set_tempo(void *s, float bpm) { ((ps_t *)s)->bpm = bpm; }

static void ps_set_param(void *s, int i, float n) {
    ps_t *p = (ps_t *)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: p->pitch_n = n; break;
        case 1: p->rate_n = n; break;
        case 2: p->amount_n = n; break;
        case 3: {
            /* 1.0 到達で作動 (Trigger系の規約)。ONになった瞬間に位相を0へ */
            int on = n >= 0.999f;
            if (on && !p->lfo_on) p->lfo_ph = 0.0;   /* 位相を頭へ (音の切替は lfo_gain で滑らかに) */
            p->lfo_on = on; p->trig_n = n;
            break;
        }
        case 4: p->mix_n = n; break;
        case 6: p->bend_n = n; break;
        case 7: p->fall_n = n; break;
        default: break;   /* 5 = out_gain はホスト */
    }
}

/* テスト用: Tight の包絡の差し替えを止め、グラニュラー単体の遅れを測れるようにする */
static int g_ps_no_env = 0;
void ps_set_no_env_test(int v) { g_ps_no_env = v; }
/* テスト用: 「最後の砦」に当たった回数。正常なら 0 のまま */
static long g_ps_clamp_hits = 0;
long ps_clamp_hits_test(void) { return g_ps_clamp_hits; }

static inline float ps_tap(const float *buf, int len, int widx, double delay) {
    double rp = (double)widx - delay;
    while (rp < 0) rp += len;
    while (rp >= len) rp -= len;
    int i0 = (int)rp; int i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = (float)(rp - i0);
    return buf[i0] + (buf[i1] - buf[i0]) * fr;
}

/* 系統ごとの固定設定 */
typedef struct {
    double grain;        /* ブロック長の目安 (サンプル) */
    double g_lo, g_hi;   /* 周期合わせで伸縮させる範囲 (倍率) */
    int    min_base;     /* 1 = 基準遅延を必要最小限にする (Tight) */
    /* 周期推定の追従係数 (ゼロクロス 1 回あたり)。
     * Smooth は従来の値 (50ms ぶんのサンプル数から作った係数をゼロクロスごとに掛けている =
     * 約 2200 回で追従。440Hz で 5 秒、110Hz で 20 秒かかる) をそのまま使う。音を変えないため。
     * 最初の 1 回が狂うと、この遅さではいつまでも位相が合わない (試作中、440Hz を 88.6 サンプルと
     * 誤推定したまま音量が 60% 脈動した)。Tight は約 7 回で追従する係数にする */
    float  per_a;
} ps_gcfg_t;

/* process 内で毎サンプル更新して各系統へ渡す値 */
typedef struct {
    int buflen, widx; float sr;
    int run;             /* Pitch 段が有効 (shifting またはクロスフェード中) */
    int run_gr;          /* この系統のグラニュラーを実際に計算するか */
    double drift, ratio, ratio_target;
    int bending; double bend_pos, bend_inc; float cents_full;
    double rt_slope;     /* ratio の行き先が 1 サンプルあたりどれだけ動いているか (ノブ / FX Amount で掃引中) */
} ps_ctx_t;

/* ---- グラニュラー 1 系統を 1 サンプル進める ----
 * 【方式】文献 (AckieSound: タイムストレッチ、ピッチシフトのアルゴリズム) の
 * クロスフェード方式。**常に一定周期で** ブロックを切り出し、
 * 前のブロックのフェードアウトと次のブロックのフェードインを重ねる。
 *
 *   ・各ブロックは「頭からの経過 × drift」ぶん遅延がずれていく
 *     (= ratio 倍速で読むのと同じ = ピッチが変わる)
 *   ・ブロックの頭では必ず基準遅延に戻る
 *     (= 読み進みがリセットされ、再生位置は原音に追従する)
 *   ・2本を半周ずらして走らせ、常に重ね合わせる
 *
 * 入力履歴への書き込みと周期推定は run_gr に関係なく常に行う。 */
static void ps_gr_step(ps_gr_t *g, const ps_ctx_t *cx, const ps_gcfg_t *gc,
                       float inL, float inR, float *oL, float *oR) {
    /* 立ち上がりゼロクロスの間隔から基本周期を推定 */
    g->zc_count++;
    if (g->in_prev < 0.f && inL >= 0.f) {
        float per = (float)g->zc_count;
        if (per > 4.f && per < 3000.f) {
            if (g->period_est <= 0.f) g->period_est = per;
            else g->period_est += gc->per_a * (per - g->period_est);
        }
        g->zc_count = 0;
    }
    g->in_prev = inL;
    g->bufL[cx->widx] = inL; g->bufR[cx->widx] = inR;
    *oL = inL; *oR = inR;
    if (!cx->run_gr) return;

    double grain = gc->grain;
    const double drift = cx->drift;
    if (gc->min_base) {
        /* Tight: ブロック長 × |drift| を一定に (v1.9.51、上の PS_TIGHT_GD_MS を参照) */
        double dd = fabs(drift); if (dd < 1e-4) dd = 1e-4;
        grain = (double)(PS_TIGHT_GD_MS * 0.001f * cx->sr) / dd;
        double gmin = (double)(PS_TIGHT_GMIN_MS * 0.001f * cx->sr), gmax = (double)(PS_TIGHT_GMAX_MS * 0.001f * cx->sr);
        if (grain < gmin) grain = gmin;
        if (grain > gmax) grain = gmax;
    }
    /* 【ゼロクロス区切り (文献の「区切り位置の探索」)】
     * ブロック長は目安の長さを基準に、**入力の基本周期の整数倍**にする。
     * 2本のブロックは半周ずれて重なるので、その遅延差 (grain*|drift|*0.5) が
     * 周期の整数倍になれば位相が揃い、重ね合わせで打ち消し合わない。
     * つまり grain*|drift| が周期の偶数倍になる grain を選ぶ。
     * ブロックの切れ目 (phase が 1 を跨ぐ瞬間) でだけ更新し、途中では変えない。 */
    if (g->cur_grain <= 0.0 || g->g_phase < 1.0 / g->cur_grain * 1.5) {
        /* A の切れ目直後 (位相が小さいとき) に次のブロック長を決める */
        double gl = grain;
        double per = (double)g->period_est;
        /* 周期推定が安定するまで (数ブロック) は固定長を使う。
         * 推定が確定した瞬間にブロック長が飛ぶと、最初の切れ目で
         * 遅延がずれてプツッと鳴る。 */
        g->grain_warm++;
        if (g->grain_warm > 3 && per > 4.0 && per < grain && fabs(drift) > 1e-4) {
            /* 2本の遅延差 = G*|drift|*0.5。これが周期の整数倍なら位相が揃う。
             * → G*|drift| = 2k*per。目安に最も近い k を選ぶ。 */
            double want = grain * fabs(drift) / (2.0 * per);
            double k = floor(want + 0.5); if (k < 1.0) k = 1.0;
            double g2 = 2.0 * k * per / fabs(drift);
            /* 極端に長く/短くならない範囲で採用 */
            if (g2 > grain * gc->g_lo && g2 < grain * gc->g_hi) gl = g2;
        }
        /* 現在値と 2% 以上違うときだけ更新する (推定の揺れで頻繁に変えると
         * A/B の長さが揃わない期間が増え、位相が乱れる) */
        if (g->cur_grain <= 0.0 || fabs(gl - g->cur_grain) > g->cur_grain * 0.02)
            g->cur_grain = gl;
    }
    /* A / B は常に同じ長さで半周ずれて走る (位相合わせの前提)。
     * 長さの変更は A の切れ目 (phase=0) でのみ行う。B は自分の切れ目を
     * 迎えたら新しい長さに乗り換える (途中で変えると遅延が飛ぶ)。 */
    /* --- 基準遅延 (v1.9.3 で作り直し) ---
     * 上げ方向 (drift<0) は遅延が減っていくので、1 ブロックぶん動いても読み出しが
     * 書き込みに追いつかない深さが要る: base = |drift| * Gmax + Gmax/2 + 64。
     * Gmax (取りうる最大のブロック長) で決めるのは、ブロック長が変わっても足りるように。
     *
     * 【ブロックごとに、頭で決めた値を持ち続ける (base_a / base_b)】
     * base は Pitch が深いほど大きい = 0ct 付近では浅い (51ms)、+1200ct で 151ms。
     *   - v1.9.1 以前: 毎サンプル「今の drift」から計算。Pitch を動かしている間は
     *     base も動き続け、その変化ぶんピッチがずれた (1 秒で +1200ct なら約 -10%)
     *   - v1.9.2: それを避けるため「最終的な Pitch」で固定した。ピッチは正確になったが、
     *     Bend の頭からいきなり 151ms 遅れた音に切り替わり、**パンチインの瞬間に
     *     拍がずれて聞こえた** (実機で指摘)
     *   - v1.9.3: base は今の Pitch に合わせて浅いところから深くしていく (v1.9.1 以前と
     *     同じ鳴り方)。ただし**ブロックの途中では変えず、切れ目でだけ取り直す**。
     *     ブロック内の遅延は「頭の base + drift の累積」なので、base が変わっても
     *     ピッチはずれない。切れ目は窓の重みが 0 なので、取り直しても音は飛ばない。
     * Bend 中は、そのブロックが終わるまでに drift がどこまで進むかが分かるので、
     * 先読みした値で深さを決める (足りなくなって読み出しが追いつくのを防ぐ)。 */
    double Gmax = grain * gc->g_hi;
    int init = (g->grain_a <= 0.0);
    if (init) { g->grain_a = g->cur_grain; g->grain_b = g->cur_grain; }
    g->g_phase += 1.0 / g->grain_a;
    /* 頭からの遅延のずれは毎サンプル drift を足して求める (v1.9.2)。
     * pa * grain * drift (今の drift が頭から続いた仮定) だと、ratio が動いている間
     * drift の変化ぶんが pa 倍されてピッチが余計に動く。ratio 一定なら同じ値 */
    g->off_a += drift; g->off_b += drift;
    int cut_a = 0, cut_b = 0;
    if (g->g_phase >= 1.0) { g->g_phase -= 1.0; g->grain_a = g->cur_grain; cut_a = 1; }
    double pb = g->g_phase + 0.5; if (pb >= 1.0) { pb -= 1.0; }
    /* B が切れ目 (pb が 0 を跨いだ) で A と同じ長さに揃える */
    if (pb < 0.5 && g->phase_b >= 0.5) { g->grain_b = g->grain_a; cut_b = 1; }
    g->phase_b = pb;
    double pa = g->g_phase;
    if (init || cut_a || cut_b) {
        double dmax = fabs(drift);
        double dt = fabs(1.0 - cx->ratio_target);          /* ノブ操作の行き先 (追従前) */
        if (dt > dmax) dmax = dt;
        if (cx->bending) {                                  /* Bend の 1 ブロック先 */
            double pos = cx->bend_pos + cx->bend_inc * Gmax;
            if (pos > 1.0) pos = 1.0; else if (pos < 0.0) pos = 0.0;
            double da2 = fabs(1.0 - exp((double)cx->cents_full * pos * (0.6931471805599453 / 1200.0)));
            if (da2 > dmax) dmax = da2;
        }
        double base_new = dmax * Gmax + Gmax * 0.5 + 64.0;
        /* --- 2 本のヘッドの位相合わせ (v1.9.50) ---
         * 2 本の読み出し位置の差が入力周期の整数倍なら、重ね合わせで打ち消し合わない。これまではブロック長を
         * 周期の倍数に合わせることで揃えていたが、Bend / FX Amount の掃引でピッチが動いている間は切れ目ごとに
         * drift も dmax も違うため、2 本の基準遅延の差が周期の端数になり、半周期ずれた区間で打ち消し合っていた
         * (実測: Rise 中の 10ms RMS が 0.2〜0.45 まで凹む区間が 15〜28%。ユーザー報告の「Rise 中のヨレ」)。
         * ここでは、新しいブロックを始めるヘッドの基準遅延を「もう一方のヘッドの**今の**読み出し位置との差が
         * 周期の整数倍」になるよう切り上げる。以後 2 本は同じ drift で動くので差は保たれ、ピッチが動いていても
         * 揃ったまま。安定状態でブロック長の合わせが効いているときは差が 0 で何も変わらない。
         * 切り上げなので遅れが最大 1 周期ぶん増える (220Hz で 4.5ms)。周期推定が無い (無音・雑音) ときは従来どおり */
        double per_al = (double)g->period_est;
        int align = (!init && per_al > 4.0 && per_al < grain * 2.0);
        #define PS_ALIGN_A(ba_) do { if (align && cut_a) { double dbn = g->base_b + g->off_b, offn = pa * g->grain_a * drift; \
            double k = ceil(((ba_) + offn - dbn) / per_al - 1e-9); (ba_) = dbn - offn + k * per_al; } } while (0)
        #define PS_ALIGN_B(bb_) do { if (align && cut_b) { double dan = g->base_a + g->off_a, offn = pb * g->grain_b * drift; \
            double k = ceil(((bb_) + offn - dan) / per_al - 1e-9); (bb_) = dan - offn + k * per_al; } } while (0)
        if (gc->min_base) {
            /* FX Amount で Pitch を掃引している最中は、このブロックが終わるまでに drift が
             * さらに深くなる。今の速さが続くものとして、そのぶんを上乗せしておく
             * (しないと途中で遅延を使い切り、下の「最後の砦」に当たってピッチが一瞬戻る) */
            dmax += cx->rt_slope * Gmax;
            /* Tight: 必要最小限。上げ方向は 1 ブロックで |drift| x G だけ遅延が縮むのでそのぶん、
             * 下げ方向は遅延が伸びるだけなので余裕ぶんだけ。
             * 方向は「今 / ノブの行き先 / Bend の先」のどれかが上げなら上げとして扱う */
            int up = (cx->ratio > 1.0) || (cx->ratio_target > 1.0) || (cx->bending && cx->cents_full > 0.f);
            /* 深さは「そのブロック自身の長さ」で決める (Gmax ではなく)。ブロック長は切れ目で
             * 確定し、そのブロックの間は変わらないので、これで足りる。5% は補間と丸めの余裕 */
            /* B の位相は A の進みに乗っているので、B が実際に続く長さは「前半は今の A の長さ、
             * 後半は次の A の長さ (= cur_grain。A の切れ目直後に確定済み)」の平均になる */
            double len_b = 0.5 * g->grain_a + 0.5 * g->cur_grain;
            if (g->grain_b > len_b) len_b = g->grain_b;
            /* Bend の先読みは Gmax (ブロック長の目安の 2 倍) ではなく、そのブロック自身の長さで (v1.9.51)。
             * Gmax だと Bend の遠い先の drift で深さを決めてしまい、遅れが余計に増えていた */
            double dma = dmax, dmb = dmax;
            if (cx->bending) {
                double d0 = fabs(drift); double dt0 = fabs(1.0 - cx->ratio_target); if (dt0 > d0) d0 = dt0;
                d0 += cx->rt_slope * Gmax;
                double pa_ = cx->bend_pos + cx->bend_inc * g->grain_a; if (pa_ > 1.0) pa_ = 1.0; else if (pa_ < 0.0) pa_ = 0.0;
                double pb_ = cx->bend_pos + cx->bend_inc * len_b;      if (pb_ > 1.0) pb_ = 1.0; else if (pb_ < 0.0) pb_ = 0.0;
                double xa = fabs(1.0 - exp((double)cx->cents_full * pa_ * (0.6931471805599453 / 1200.0)));
                double xb = fabs(1.0 - exp((double)cx->cents_full * pb_ * (0.6931471805599453 / 1200.0)));
                dma = d0 > xa ? d0 : xa; dmb = d0 > xb ? d0 : xb;
            }
            double ba = (up ? dma * g->grain_a * 1.05 : 0.0) + PS_TIGHT_MARGIN;
            double bb = (up ? dmb * len_b * 1.05 : 0.0) + PS_TIGHT_MARGIN;
            PS_ALIGN_A(ba); PS_ALIGN_B(bb);
            if (init)  { g->base_a = ba; g->base_b = bb; }
            if (cut_a) g->base_a = ba;
            if (cut_b) g->base_b = bb;
        } else {
            double bna = base_new, bnb = base_new;
            PS_ALIGN_A(bna); PS_ALIGN_B(bnb);
            if (init)  g->base_a = g->base_b = base_new;
            if (cut_a) g->base_a = bna;
            if (cut_b) g->base_b = bnb;
        }
        #undef PS_ALIGN_A
        #undef PS_ALIGN_B
        if (init)  { g->off_a = pa * g->grain_a * drift; g->off_b = pb * g->grain_b * drift; }
        if (cut_a) g->off_a = pa * g->grain_a * drift;
        if (cut_b) g->off_b = pb * g->grain_b * drift;
    }

    /* 各ブロックの現在の遅延 = 頭で決めた基準 + そこからの drift の累積 */
    double da = g->base_a + g->off_a;
    double db = g->base_b + g->off_b;
    if (da < 4.0) { da = 4.0; g_ps_clamp_hits++; }   /* 読み出しが書き込みを追い越さない最後の砦 */
    if (db < 4.0) { db = 4.0; g_ps_clamp_hits++; }
    {   /* 下げ方向は頭の base から |drift| x G まで伸びる。上げ方向は base が最大 */
        double mx = (g->base_a > g->base_b ? g->base_a : g->base_b);
        if (drift > 0.0) mx += drift * g->grain_a;
        g->maxdelay = (float)mx;
    }

    /* 線形クロスフェード (三角窓)。
     * 2本は同じ音を読むので相関が高く、等パワー (sin/cos) だと
     * 中間で 1.41倍に膨らむ。線形なら同相のとき 1.0 に保たれる。 */
    float wa = 1.f - (float)fabs(pa * 2.0 - 1.0);
    float wb = 1.f - (float)fabs(pb * 2.0 - 1.0);
    float sum = wa + wb; if (sum < 1e-6f) sum = 1e-6f;
    wa /= sum; wb /= sum;

    *oL = ps_tap(g->bufL, cx->buflen, cx->widx, da) * wa
        + ps_tap(g->bufL, cx->buflen, cx->widx, db) * wb;
    *oR = ps_tap(g->bufR, cx->buflen, cx->widx, da) * wa
        + ps_tap(g->bufR, cx->buflen, cx->widx, db) * wb;
}

/* 包絡: 瞬時に立ち上がり、hold サンプル保持してから rel で下降 */
static inline float ps_env_step(ps_env_t *e, float ax, float hold, float rel) {
    if (ax >= e->env) { e->env = ax; e->hold = hold; }
    else if (e->hold > 0.f) e->hold -= 1.f;
    else e->env += rel * (ax - e->env);
    return e->env;
}

static void ps_process(void *s, float *L, float *R, int frames) {
    ps_t *p = (ps_t *)s;
    const float sr = (float)p->sr;
    float mix = sfx_clamp01(p->mix_n);

    /* --- Pitch: 再生速度比 --- */
    float cents_full = ps_cents(p->pitch_n);
    /* --- Bend(Rise) / Bend(Fall): ON / OFF からの経過で Pitch を動かす (セント上で直線) ---
     * gate 不明 (-1) は単体テストや set_gate を送らないホスト向けで、曲げない */
    float rise_ms = ps_bend_ms(p->bend_n), fall_ms = ps_bend_ms(p->fall_n);
    double bend_inc = 0.0;                     /* 符号つき: + = 上昇 / - = 下降 */
    if (p->gate < 0) p->bend_pos = 1.0;
    else if (p->gate == 1) {
        if (rise_ms < 0.5f) p->bend_pos = 1.0;
        else bend_inc = 1.0 / ((double)rise_ms * 0.001 * sr);
    } else if (fall_ms < 0.5f) {
        /* Fall なし = v1.9.6 までと同じ。Rise も 0ms なら、OFF の間も指定の Pitch のままにしておく。
         * 0ct にしてしまうと、パンチインの瞬間に ratio の 20ms 追従が「ヒュッ」と聞こえる
         * (実測: 押してから 50ms の平均が 880Hz → 720Hz になった) */
        p->bend_pos = (rise_ms < 0.5f) ? 1.0 : 0.0;
    } else {
        bend_inc = -1.0 / ((double)fall_ms * 0.001 * sr);
    }
    int bending = (bend_inc > 0.0 && p->bend_pos < 1.0) ||
                  (bend_inc < 0.0 && p->bend_pos > 0.0);
    float cents = cents_full * (float)p->bend_pos;
    double ratio_target = pow(2.0, cents / 1200.0);
    int shifting = fabsf(cents) > 0.5f;
    /* 20ms で目標へ追従 (ノブ操作の刻みを滑らかにする)。
     * Bend 中は目標自体が毎サンプル滑らかに動くので 2ms にする
     * (20ms のままだと到達がそのぶん遅れ、Bend Time の表示と合わなくなる) */
    double ratio_a = 1.0 - exp(-1.0 / ((bending ? 0.002 : 0.020) * sr));
    /* ブロック長の目安。実際の長さは下で入力周期の整数倍に合わせる (cur_grain)。
     * ピッチ量で伸縮させない (伸ばすとロール/スタッターのような音になる)。 */
    /* 系統ごとの設定: ブロック長の目安 / 周期合わせで伸縮させる範囲 / 基準遅延を最小限にするか。
     * Tight は遅れを増やさないよう伸縮の範囲を狭くする */
    float per_slow = 1.f - expf(-1.f / (0.050f * sr));
    const ps_gcfg_t GC[PS_N_GR] = {
        { (double)(PS_GRAIN_MS * 0.001f * sr), 0.5, 2.0, 0, per_slow },   /* Smooth / Tight A */
        { (double)(PS_GRAIN_MS * 0.001f * sr), 0.5, 2.0, 1, 0.15f },      /* Tight B */
    };
    ps_ctx_t cx; memset(&cx, 0, sizeof(cx));
    cx.buflen = p->buflen; cx.sr = sr;
    cx.cents_full = cents_full; cx.bend_inc = bend_inc;
    {   /* ノブ / FX Amount による行き先の動き。ブロック間の差から 1 サンプルあたりへ直す */
        double full = pow(2.0, cents_full / 1200.0);
        if (p->rt_prev <= 0.0) p->rt_prev = full;
        double sl = fabs(full - p->rt_prev) / (double)(frames > 0 ? frames : 1);
        p->rt_prev = full;
        /* 立ち上がりは即時、下がりは 50ms で。掃引の合間に 0 へ落ちて深さが足りなくなるのを防ぐ */
        if (sl > p->rt_slope) p->rt_slope = sl;
        else p->rt_slope += (1.0 - exp(-(double)frames / (0.050 * sr))) * (sl - p->rt_slope);
        cx.rt_slope = p->rt_slope;
    }
    float ev_hold = PS_ENV_HOLD_MS * 0.001f * sr;
    float ev_rel  = 1.f - expf(-1.f / (PS_ENV_REL_MS * 0.001f * sr));
    float ev_ga   = 1.f - expf(-1.f / (PS_ENV_GAIN_MS * 0.001f * sr));
    const int ev_warm_n = (int)(0.15f * sr);
    float mode_a = 1.f - expf(-1.f / (0.010f * sr));
    float oct_warm_n = PS_OCT_WARM_MS * 0.001f * sr;
    float oct_xa = 1.f - expf(-1.f / (PS_OCT_XFADE_MS * 0.001f * 0.3f * sr));
    double ratio = p->cur_ratio;
    double drift = 1.0 - ratio;

    /* --- LFO: 拍長から周期を求める --- */
    float bpm = p->bpm > 20.f ? p->bpm : 120.f;
    float quarters = sfx_division_quarters[ps_div_index(p->rate_n)];
    double period = (double)quarters * (60.0 / bpm) * sr;
    if (period < 64.0) period = 64.0;
    double lfo_inc = 1.0 / period;
    float amount = ps_amount01(p->amount_n);          /* 0..1 */
    /* ピッチ変化は遅延 d(t) の微分で決まる: ratio = 1 - d'(t)。
     * d = center + A*sin(2πt/T) なら d' の最大は 2πA/T。
     * 最大 ±1200ct (ratio 2 / 0.5) にするには 2πA/T = 0.5 〜 1 が必要で、
     * A は周期 T に比例する。ただし速いレートでは A が小さく、遅いレートでは
     * バッファを超えるので上限で頭打ちにする。 */
    /* スムージング係数: ON/OFF 8ms、Amount 30ms、遅延量 5ms */
    float gain_a = 1.f - expf(-1.f / (0.008f * sr));
    float env_a  = 1.f - expf(-1.f / (PS_FADE_MS * 0.001f * sr));
    float amt_a  = 1.f - expf(-1.f / (0.030f * sr));
    float d_a    = 1.f - expf(-1.f / (0.005f * sr));
    double lfo_max = (double)(PS_LFO_MAX_MS * 0.001f * sr);
    /* ratio = 1 - 2πA/T · cos(2πφ) が 0.5〜1.5 (≒ -1200〜+700ct) に収まるよう
     * 2πA/T = 0.5 にする。1.0 にすると ratio が 0 に達し、読み出しが止まって
     * 無音に近い引き延ばしになってしまう。 */
    double want_A = period * 0.5 / (2.0 * M_PI);
    double A_full = want_A < lfo_max * 0.5 ? want_A : lfo_max * 0.5;
    /* d(t) の最小は center - A。読み出しが書き込みを追い越さないよう
     * center は A より十分大きく取る (+ 補間ぶんの余裕)。
     * 逆に d の最大 center + A がバッファを超えないことは lfo_max で保証。 */
    double lfo_center = A_full + 8.0;


    for (int n = 0; n < frames; n++) {
        float inL = L[n], inR = R[n];

        if (bending) {
            p->bend_pos += bend_inc;
            if (p->bend_pos >= 1.0)      { p->bend_pos = 1.0; bending = 0; }
            else if (p->bend_pos <= 0.0) { p->bend_pos = 0.0; bending = 0; }
            cents = cents_full * (float)p->bend_pos;
            ratio_target = exp((double)cents * (0.6931471805599453 / 1200.0));
            shifting = fabsf(cents) > 0.5f;
        }
        /* ratio を滑らかに追従させ、drift を毎サンプル更新する */
        p->cur_ratio += ratio_a * (ratio_target - p->cur_ratio);
        ratio = p->cur_ratio;
        drift = 1.0 - ratio;

        /* ---- 1. Pitch (グラニュラー)。詳細は ps_gr_step ----
         * shifting の ON/OFF は shift_gain でクロスフェードする
         * (直接切り替えると原音との位相差でプツッと鳴る)。 */
        float sL = inL, sR = inR;
        p->shift_gain += gain_a * ((shifting ? 1.f : 0.f) - p->shift_gain);
        cx.run = (shifting || p->shift_gain > 0.0005f);
        cx.widx = p->widx; cx.drift = drift; cx.ratio = ratio; cx.ratio_target = ratio_target;
        cx.bending = bending; cx.bend_pos = p->bend_pos;

        /* Mode の切替は 10ms でつなぐ。切り替え中だけ両方を回す */
        p->eng_mix += mode_a * ((p->mode >= 1 ? 1.f : 0.f) - p->eng_mix);
        p->env_mix += mode_a * ((p->mode >= 1 ? 1.f : 0.f) - p->env_mix);
        if (p->env_mix < 0.0005f) p->env_mix = 0.f;
        float tm = p->eng_mix;
        if (tm < 0.0005f) tm = 0.f; else if (tm > 0.9995f) tm = 1.f;
        float gsL = 0.f, gsR = 0.f, gtL = 0.f, gtR = 0.f;

        cx.run_gr = cx.run && tm < 1.f;
        ps_gr_step(&p->gr[0], &cx, &GC[0], inL, inR, &gsL, &gsR);
        cx.run_gr = cx.run && tm > 0.f;
        ps_gr_step(&p->gr[1], &cx, &GC[1], inL, inR, &gtL, &gtR);
        /* ---- Tight A: ちょうど ±1 オクターブならサブバンド変換へ乗り換える ----
         * 行き先 (cents_full) が ±1200ct になった時点でフィルタバンクを回し始め (Bend の最中から温めておく)、
         * Pitch が到達して落ち着き、かつ 40ms 以上回してから、15ms でクロスフェードする。
         * 行き先が ±1200ct を離れたら 15ms で戻し、戻りきったらフィルタバンクを止める。 */
        float ocL = 0.f, ocR = 0.f;
        {
            int want = 0;
            if (p->mode == 1 && fabsf(cents_full) >= PS_OCT_CENTS) want = cents_full > 0.f ? 1 : -1;
            if (want != 0 && p->oct_dir != want && p->oct_mix <= 0.f) {
                oct_reset(&p->oct); p->oct_dir = want; p->oct_warm = 0.f;
            }
            if (p->oct_dir != 0) {
                oct_step(&p->oct, p->oct_dir, inL, inR, &ocL, &ocR);
                p->oct_warm += 1.f;
                int arrived = (want == p->oct_dir) && !bending && fabsf(cents) >= PS_OCT_CENTS
                              && fabs(ratio - ratio_target) < 0.002 && p->oct_warm >= oct_warm_n;
                p->oct_mix += oct_xa * ((arrived ? 1.f : 0.f) - p->oct_mix);
                if (p->oct_mix > 0.9995f) p->oct_mix = 1.f;
                if (!arrived && p->oct_mix < 0.0005f) { p->oct_mix = 0.f; if (want != p->oct_dir) p->oct_dir = 0; }
            }
        }
        if (cx.run) {
            float gL = gsL * (1.f - tm) + gtL * tm;
            float gR = gsR * (1.f - tm) + gtR * tm;
            if (p->oct_mix > 0.f) {
                gL = gL * (1.f - p->oct_mix) + ocL * p->oct_mix;
                gR = gR * (1.f - p->oct_mix) + ocR * p->oct_mix;
            }
            sL = inL * (1.f - p->shift_gain) + gL * p->shift_gain;
            sR = inR * (1.f - p->shift_gain) + gR * p->shift_gain;
        }

        /* LFO の有効度を数msで追従させる (ON/OFF のプツッ防止) */
        float tgt = p->lfo_on ? 1.f : 0.f;
        p->lfo_gain += gain_a * (tgt - p->lfo_gain);
        /* Amount も滑らかに (急変で遅延量が飛ぶのを防ぐ) */
        p->cur_amount += amt_a * (amount - p->cur_amount);

        if (p->lfo_gain > 0.0005f) {
            p->lfo_ph += lfo_inc;
            if (p->lfo_ph >= 1.0) p->lfo_ph -= 1.0;
            double depth = A_full * p->cur_amount;
            double d_target = lfo_center + depth * sin(p->lfo_ph * 6.283185307);
            /* 遅延量自体もわずかに追従させ、Amount 変更時の段差を消す */
            p->cur_d += d_a * (d_target - p->cur_d);
            /* LFO はグラニュラー出力 (=Pitch 適用後) に掛ける。
             * 2段目のバッファを持たないため、シフト後の音を書き戻してから読む。
             * これで LFO ON 中も Pitch が効く。 */
            p->lfoL[p->widx] = sL; p->lfoR[p->widx] = sR;
            float mL = ps_tap(p->lfoL, p->buflen, p->widx, p->cur_d);
            float mR = ps_tap(p->lfoR, p->buflen, p->widx, p->cur_d);
            /* 有効度でクロスフェード。OFF→ON の途中は Pitch 段の音と LFO 段の音を混ぜる */
            sL = sL * (1.f - p->lfo_gain) + mL * p->lfo_gain;
            sR = sR * (1.f - p->lfo_gain) + mR * p->lfo_gain;
        } else {
            /* 完全 OFF でも LFO バッファは温めておく (ON にした瞬間の無音を防ぐ) */
            p->lfoL[p->widx] = sL; p->lfoR[p->widx] = sR;
            p->cur_d = lfo_center;
        }

        /* ---- Tight: 音量の形を原音のものに差し替える (LFO も通した最終的な Wet に対して) ----
         * L/R は同じゲインで動かす (別々にすると定位が揺れる)。
         * Pitch 段が素通し (shift_gain = 0) のときは Wet = 原音なので、比は自然に 1 になる。 */
        {
            float ei = ps_env_step(&p->ev_in,  fmaxf(fabsf(inL), fabsf(inR)), ev_hold, ev_rel);
            float ew = ps_env_step(&p->ev_wet, fmaxf(fabsf(sL),  fabsf(sR)),  ev_hold, ev_rel);
            float gt = 1.f;
            if (p->env_mix > 0.f && !g_ps_no_env) {
                gt = ei / (ew > PS_ENV_FLOOR ? ew : PS_ENV_FLOOR);
                if (gt > PS_ENV_MAX_GAIN) gt = PS_ENV_MAX_GAIN;
                /* サブバンド変換は振幅に手を入れない = 音量の形が原音のままなので、差し替えは掛けない */
                gt = 1.f + (gt - 1.f) * p->env_mix * (1.f - p->oct_mix);
            }
            /* 【起動直後】グラニュラーのバッファが空の間は Wet が無音で、ここで差し替えが
             * 最大 (+24dB) まで巻き上がってしまう。音が出た瞬間に段差になるので、
             * バッファが埋まるまでは持ち上げない (実測: 段差 0.395 → 0.130 =
             * 880Hz 正弦の自然な傾きと同じ)。+1200ct では基準遅延が約 53ms ある */
            if (p->ev_warm < ev_warm_n) { p->ev_warm++; if (gt > 1.f) gt = 1.f; }
            p->ev_gain += ev_ga * (gt - p->ev_gain);
            /* 出力の瞬時値が原音の包絡を超えないようにする。
             * 遅れていた Wet のアタックが届いた瞬間、ゲインはまだ「小さい音を持ち上げていた」値のままで、
             * 1ms の追従を待つと最大 +24dB のまま大きい音が通ってしまう (実測でピークが +10dB 出た) */
            if (p->env_mix > 0.f && !g_ps_no_env) {
                float aw = fmaxf(fabsf(sL), fabsf(sR));
                if (aw * p->ev_gain > ei && aw > 1e-9f) {
                    float lim = ei / aw;
                    lim = 1.f + (lim - 1.f) * p->env_mix * (1.f - p->oct_mix);
                    if (lim < p->ev_gain) p->ev_gain = lim;
                }
            }
            sL *= p->ev_gain; sR *= p->ev_gain;
        }

        /* 出力フェード (5ms)。パンチイン直後の繋ぎ目を隠す。 */
        p->out_gain_env += env_a * (p->out_gain_target - p->out_gain_env);
        /* Mix は等パワー (v1.9.9)。ピッチ変換した音は原音と無相関なので、リニアだと 50% で約 -3dB 凹んだ。
         * w は出力フェード中しか動かないので、変わったときだけ三角関数を計算し直す */
        float w = mix * p->out_gain_env;
        if (w != p->eq_w) { p->eq_w = w; sfx_eqpow(w, &p->eq_gd, &p->eq_gw); }
        L[n] = inL * p->eq_gd + sL * p->eq_gw;
        R[n] = inR * p->eq_gd + sR * p->eq_gw;
        if (++p->widx >= p->buflen) p->widx = 0;
    }
    /* release でフェードアウト中は、**下がりきってから**立ち上げ直す。
     * 1ブロック(2.9ms)で戻すと 5ms のフェードが完了せず、
     * パンチイン解除の瞬間にプツッと鳴る。 */
    if (p->out_gain_target < 0.5f && p->out_gain_env < 0.02f) p->out_gain_target = 1.f;
}

static void ps_format(void *s, int i, float n, char *buf, int len) {
    (void)s; n = sfx_clamp01(n);
    switch (i) {
        case 0: {
            float c = ps_cents(n);
            if (fabsf(c) < 0.5f) snprintf(buf, (size_t)len, "0ct");
            else snprintf(buf, (size_t)len, "%+.0fct", c);
            break;
        }
        case 1: snprintf(buf, (size_t)len, "%s", sfx_division_names[ps_div_index(n)]); break;
        case 2: snprintf(buf, (size_t)len, "%.0f%%", ps_amount01(n) * 100.f); break;
        case 3: snprintf(buf, (size_t)len, "%s", n >= 0.999f ? "ON" : "OFF"); break;
        case 4: snprintf(buf, (size_t)len, "%.0f%%", n * 100.f); break;
        case 5: sfx_format_gain(buf, len, sfx_out_gain(n)); break;
        case 6: case 7: snprintf(buf, (size_t)len, "%.0fms", ps_bend_ms(n)); break;
        default: buf[0] = 0; break;
    }
}

const subfx_class_t subfx_pitchshift = {
    .id = "pitchshift", .name = "PitchShifter",
    .n_params = 8, .params = P,
    .create = ps_create, .destroy = ps_destroy,
    .set_param = ps_set_param, .set_tempo = ps_set_tempo,
    .process = ps_process, .reset = ps_reset,
    .format_value = ps_format,
    .release = ps_release,
    .set_gate = ps_set_gate,
    .hold_release = ps_hold_release,
    .load_preset = PS_PRESET,
};
