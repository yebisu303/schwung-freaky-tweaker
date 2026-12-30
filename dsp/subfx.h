/*
 * subfx.h
 * FX Morph の「サブFX」インターフェース。
 * 1つのサブFX = 1つの .c ファイル。subfx_registry.c のテーブルに1行追加するだけで
 * 行(Row 1-3)にアサイン可能になる。将来的に .so の動的ロードへ拡張する場合も
 * この vtable をそのまま dlopen 側の契約にできる。
 *
 * 規約:
 *  - パラメータは最大 SFX_MAX_PARAMS 個。エンコーダ1〜7に順に対応する。
 *  - key が "volume" のパラメータは特別扱い: ホスト(fxmorph.c)が行の出力ゲイン
 *    として消費し、FX本体の set_param には渡さない。全FXが1つ持つこと。
 *    各FXは常時100%wetで処理し、原音とのバランスはこの volume で取る
 *    (send構成のため、FX側でwetを持つと原音が二重に混ざる)。
 *  - set_param() は正規化値 0..1 を受け取る。実値への変換(log スケール等)はFX側の責務。
 *  - syncable=1 のパラメータは、FX 内部で「sync パラメータ ON のとき division として解釈」する。
 *  - process() は float ステレオ、in-place。ブロック毎にパラメータが更新されるため
 *    ズッパー音が出ないよう内部でスムージングすること。
 */
#ifndef FXM_SUBFX_H
#define FXM_SUBFX_H

#ifdef __cplusplus
extern "C" {
#endif

/* パラメータの上限。EDIT 画面に出せるのは Morph 側の 6〜7 個だが、
 * Common (Sample / Mode など) と、Mode で使い分ける分を含めた総数はこれより多くてよい
 * (param_visible で表示を絞る)。 */
#include <stdint.h>
#include <math.h>   /* sfx_eqpow */

/* MIDI Tool が外部へ送るための出口。ホストが set_midi_out で渡す。
 * status は ch 込み (0x90 | ch など)。 */
typedef void (*sfx_midi_send_fn)(void *ctx, uint8_t status, uint8_t d1, uint8_t d2);

#define SFX_MAX_PARAMS 14   /* v1.6: 10 → 12 (Control Change 11 個)。v1.9.20: 12 → 14 (MIDI Note が 13 個: Triplet) */

typedef struct sfx_param_desc {
    const char *key;    /* snake_case id */
    const char *name;   /* display name (<=10 chars for the 128x64 screen) */
    const char *unit;   /* "ms", "Hz", "%", "" ... display only */
    float min, max;     /* real-unit range, for display */
    float def_norm;     /* default, normalized 0..1 */
    int   syncable;     /* interpreted as clock division when sync is on
                         * 2 = Sync ON のとき、ホストが開始・終了の値を音符の格子点に揃えてから補間する
                         *     (FX 側は sfx_div_q_smooth で連続に解釈する。格子の段数は Triplet で変わる)。v1.9.10: Delay / TapeEcho */
    /* 0 以外なら、このパラメータのノブ分解能(フルレンジの分割数)を個別に指定する。
     * 既定は ui.js の PARAM_STEPS。細かく追い込みたいパラメータで使う。
     * 例: Gate の Thresh は 60dB を 600分割 = 0.1dB刻み。 */
    int   knob_steps;
    /* 1 なら「Common パラメータ」: モーフィングせず単一の値だけを持つ。
     * 種類やモードの選択 (Sync / Shape / Sample など) のように、途中の値に
     * 意味がないものに付ける。編集は Shift+Track の Common 画面で行い、
     * 保存は `c key value` の1値形式。 */
    int   common;
} sfx_param_desc_t;

/* FXをロードした瞬間の「開始位置 / 終了位置」の初期値。
 * def_norm は両端に同じ値が入るため、それだけでは「ノブを回すと効果が現れる」
 * 状態を作れない。ここに指定があれば、そのFXらしい効果が最初から得られる。
 * key が NULL のエントリで終端。 */
typedef struct {
    const char *key;
    float start;
    float end;
} sfx_load_preset_t;

typedef struct sfx_history sfx_history_t;

/* ---- 共有入力履歴 ----
 * ホストが所有するリングバッファ。書き込み位置 widx は「次に書く位置」で、
 * 直近サンプルは widx-1 にある。FX は自分の process() が呼ばれた時点で
 * 今ブロックの入力が既に書き込まれている前提で読んでよい。 */
struct sfx_history {
    const float *L, *R;
    int len;        /* 総長 (サンプル) */
    int widx;       /* 次に書く位置 (ホストがブロックごとに更新) */
};

/* widx を基準に delay サンプル過去を線形補間で読む (共通ヘルパ) */
static inline float sfx_hist_tap(const float *buf, int len, int widx, double delay) {
    double rp = (double)widx - delay;
    while (rp < 0) rp += len;
    while (rp >= len) rp -= len;
    int i0 = (int)rp; int i1 = i0 + 1; if (i1 >= len) i1 = 0;
    float fr = (float)(rp - i0);
    return buf[i0] + (buf[i1] - buf[i0]) * fr;
}
static inline float sfx_hist_at(const float *buf, int len, int widx, int delay) {
    int rp = widx - delay;
    while (rp < 0) rp += len;
    while (rp >= len) rp -= len;
    return buf[rp];
}

typedef struct subfx_class {
    const char *id;     /* stable id stored in patches */
    const char *name;   /* display name */
    int n_params;
    const sfx_param_desc_t *params;

    void *(*create)(int sample_rate);
    void  (*destroy)(void *self);
    /* idx: 0..n_params-1, norm: 0..1 */
    void  (*set_param)(void *self, int idx, float norm);
    void  (*set_tempo)(void *self, float bpm);          /* may be NULL */
    /* シーケンサのスウィング量 (0.5 = ストレート 〜 0.75)。省略可。
     * 自前でリズムを刻む FX (Sampler の Roll / Euclid など) が使う。 */
    void  (*set_swing)(void *self, float swing);        /* may be NULL */
    /* シーケンサの位相。省略可。
     * pos16 は「16分音符いくつぶん進んだか」の連続値 (小数部が刻みの途中)。
     * running は走行中か。
     * 自前でリズムを刻む FX (Sampler の Roll / Euclid) は、自分で時間を数えず
     * これに従う。独立に数えると、同じ BPM でも位相が合わず、
     * 長く鳴らすほどシーケンサとのズレが開いていく。 */
    void  (*set_phase)(void *self, double pos16, int running);  /* may be NULL */
    /* MIDI Tool 用。ホストが送出関数を渡す。省略可。 */
    void  (*set_midi_out)(void *self, sfx_midi_send_fn fn, void *ctx);  /* may be NULL */
    /* 行が Mute されているか。MIDI Tool は Mute 中は送出しない。省略可。 */
    void  (*set_mute)(void *self, int muted);                           /* may be NULL */
    /* パラメータ param が「一覧から選ぶ」ものなら、その一覧を返す。省略可。
     * 戻り値 = 項目数 (0 なら一覧を持たない)。cur に現在の選択位置。
     * name(i, buf, len) で i 番目の表示名を書く。
     * Sampler の Sample 選択で、全画面のファイル一覧を出すのに使う。 */
    int   (*list_count)(void *self, int param, int *cur);               /* may be NULL */
    void  (*list_name)(void *self, int param, int i, char *buf, int len); /* may be NULL */
    /* i 番目の項目の前に見出しを出すなら 1 を返し、buf に見出しを書く。
     * Sampler ではフォルダ名。省略可。 */
    int   (*list_header)(void *self, int param, int i, char *buf, int len); /* may be NULL */
    /* パラメータ param が「離散的な選択肢」なら、その個数を返す。省略可。
     * ホストは 1 ノッチ = 1 段になるよう刻みを決め、加速も切る。
     * Note No のように Key/Scale で個数が変わるものは、ここで実数を返す。 */
    /* Sync 中の拍長の一覧を短い側から何段まで使うか (0 = 全部。v1.9.45、Warp は 1/128〜1/4 = 通常 7 段 / 三連 3 段)。
     * ホストがモーフィングの格子 (syncable == 2) を作るときに使う */
    int   sync_div_straight_n, sync_div_triplet_n;
    int   (*step_count)(void *self, int param);                             /* may be NULL */
    void  (*process)(void *self, float *L, float *R, int frames);
    void  (*reset)(void *self);                          /* clear tails */
    /* パッチが解除された(素通しに戻った)ときに呼ばれる。省略可。
     * 「入力履歴は保持したまま、演奏状態だけ即座に定常へ戻す」ためのフック。
     * 例: TapeStop は再生速度を1.0へ即復帰させる。これが無いと、停止途中の状態が
     * 残ったまま次の選択時に引き継がれ、原音と減速音が入れ替わるように聞こえる。
     * reset() と違いバッファは消さない (消すと選択直後に効果がかからなくなる)。 */
    void  (*release)(void *self);
    /* format current real value of param idx into buf (display) */
    void  (*format_value)(void *self, int idx, float norm, char *buf, int buflen);

    /* 1 = 入力履歴(過去の音)を溜めるFX (TapeStop / Roll / BeatRepeat)。
     * これらはパッチ切替時に reset せず、非選択中も入力を流し込んで
     * バッファを常に最新に保つ。そうしないと「選択した瞬間から効果が
     * かかる」ことができず、無音になったり効果が遅れたりする。 */
    int keeps_history;

    /* ロード時の開始/終了プリセット (省略可)。NULL なら def_norm を両端に入れる。 */
    const sfx_load_preset_t *load_preset;

    /* ゲート通知 (省略可)。パッチの有効/無効をそのまま渡す。
     * トリガーを持たず「押している間だけ鳴る」FX (Dub Siren など) が使う。 */
    void (*set_gate)(void *self, int on);

    /* カテゴリ。0 = 従来どおり in_gain/out_gain/send/return で判定。 */
    int category;

    /* パラメータの表示可否 (省略可)。Common パラメータ (Mode など) の値によって
     * 使う Morph パラメータが変わる FX が使う。0 を返すと EDIT 画面に出ず、
     * エンコーダの割り当てからも外れる。self は生成済みインスタンス。 */
    int (*param_visible)(void *self, int idx);

    /* 余韻を持つ Insert FX (Delay / Reverb / Shimmer / Tape Echo の Insert版)。
     * 立てると、パッチ無効化時に入力を 0 にして溜まった余韻を鳴らし切る
     * (Send 行と同じ扱い)。Filter などの即時系は立てない。 */
    int has_tail;

    /* 共有入力履歴 (省略可)。
     * ホストは原音を常に1本の履歴バッファへ書き続けており、これを FX に貸し出す。
     * 対応する FX は自前の入力バッファを持たず、ここから過去の原音を読む。
     * これによりパンチインした瞬間から「直前の音」が使える
     * (自前バッファだとパンチイン後に溜まるまで鳴らない)。
     * 内部状態 (フィードバック経路、コムなど) は FX 固有のまま。 */
    void (*set_history)(void *self, const sfx_history_t *h);

    /* 履歴からの読み出しゲイン (省略可)。
     * パッチ無効時に「新しい入力を取り込まず、溜まった余韻だけを鳴らし切る」
     * ために使う。共有履歴はホストが常時書き続けるので、send を 0 にするだけでは
     * 履歴経由の音が鳴り続けてしまう。 */
    void (*set_history_gain)(void *self, float g);

    /* ホストが常時測っている入力レベル (省略可)。v1.9.0。
     * mean_sq = FX チェーンへ入る原音の「max(|L|,|R|) の二乗」の 1 小節平均。
     * process() の直前に毎ブロック呼ばれる。
     * 自前で長い平均を取る FX (Gate) が、確保直後・reset 直後の初期値として使う。
     * これが無いと、パンチインしてから平均が溜まるまで効果がかからない。 */
    void (*set_input_level)(void *self, float mean_sq);

    /* 解除されたあとも「まだ鳴らし続けたい」FX が 1 を返す (省略可)。v1.9.7。
     * ホストは、有効だった行の FX がこれを返している間、素通しへのクロスフェードを待つ。
     * PitchShifter の Bend(Fall) 用: 指を離したあとピッチが原音へ戻り切るまで待たせる
     * (待たないと 3ms で原音に差し替わり、戻る途中が聞こえない)。
     * 【注意】戻り続けると永久に素通しへ戻れないので、必ず有限時間で 0 を返すこと。
     * has_tail (余韻を鳴らし切る) とは別物: あちらは入力を 0 にして尾を残すだけで、
     * 出力は素通し側へ混ぜられる。こちらは FX の出力そのものを鳴らし続ける。 */
    int (*hold_release)(void *self);

    /* 先読み発音 (v1.9.25、省略可)。Seq Trig Dly がマイナスの FX に、ホストが
     * 「シーケンスのゲートの頭まであと |Delay| ms」のブロックで呼ぶ。FX はこの時点で頭の 1 発を鳴らし、
     * 直後に来る set_gate(1) (と release) ではその 1 発を鳴らし直さない。
     * 手動のパッド・停止中は呼ばれない (先読みできないので従来どおり即時)。
     * 呼ばれたのにゲートが来なかったとき (停止した等) のために、FX は有限時間で印を捨てること */
    void (*prefire)(void *self);

    /* いまのゲートがシーケンスに置かれたトリガーか (v1.9.26、省略可)。ホストが毎ブロック set_gate の前に渡す。
     * Seq Trig Dly はシーケンスのトリガーにだけ掛ける (名前どおり)。手動 (パッド、Punch-In Quantize を含む)・
     * 停止中は 0 が来るので、そのときは遅らせも先読みもせず、押したタイミングで鳴らす */
    void (*set_seq_trig)(void *self, int from_seq);

    /* 一覧から選ぶパラメータを「名前」でパッチに保存する (v1.9.29、省略可。Sampler の Sample)。
     * どちらもインスタンスに依らない (置き場所を走査した同じ一覧を使う)。
     *   list_key  … 値 (0〜1) → 保存する名前 ("user/snare/sn.wav" など)。一覧が空なら 0 を返す
     *   list_norm … 名前 → 値。一覧に無ければ *found = 0 で、代わりの値を返す
     *               (Sampler: 一覧の先頭 = user の一番上。user が空なら factory の一番上)
     * 値は「一覧の何番目か」なので、ファイルを足し引きすると同じ値が別のサンプルを指す。名前で持てばずれない */
    int   (*list_key)(int param, float norm, char *buf, int len);
    float (*list_norm)(int param, const char *name, int *found);

    /* v1.9.32 (3Band EQ 用。どれも 0 なら従来どおり) */
    int force_insert;   /* InGain / OutGain を持たないが Insert として扱う (Insert の判定は通常 out_gain の有無) */
    int no_focus;       /* Common 画面に FX Focus を出さない */
    int curve_last;     /* Common 画面の Amt Curve を先頭ではなく最後に置く */
} subfx_class_t;

/* FXのカテゴリ。
 *   OSC … 原音をそのまま通し、内部オシレータを足す。
 *         シグナルフローは insert と同じ位置だが、原音を加工しない。 */
#define SFX_CAT_DEFAULT 0
#define SFX_CAT_OSC     1
/* MIDI Tool … 音は出さず、外部へ MIDI を送る。行の音声は素通し。
 *             FX Focus は持たない。Mute すると送出も止まる。 */
#define SFX_CAT_MIDI    2



/* モジュールのインストール先 (ホストが起動時に渡す)。Sampler のファクトリーサンプル
 * (<module_dir>/samples) を探すのに使う。未設定なら "." (v1.9.28) */
void sfx_set_module_dir(const char *dir);
const char *sfx_module_dir(void);

/* --- Sampler のサンプル一覧 (v1.10.0 Phase 5。実体は subfx_euclidsampler.c) ---
 * 置き場所は 3 つ: bank/ (カレントバンクの samples/) → user/ → factory/。一覧は共有で、3 つの文脈を持つ:
 *   CUR = いまのバンク / NEXT = 次のバンク・読み直し / PREV = 入れ替える前のバンク
 * 走査 (ファイルを読む) は UI スレッドだけ。オーディオスレッドは commit (メモリコピー) と key_in / norm_in だけを使う */
#define SFX_SMP_CUR  0
#define SFX_SMP_NEXT 1
#define SFX_SMP_PREV 2
void  sfx_smp_scan(int ctx, const char *bank_samples_dir);   /* UI スレッド。"" / 0 = bank/ なし */
void  sfx_smp_ctx_use(int ctx);                              /* UI スレッド: パッチの保存 / 読み込み (list_key / list_norm) が見る一覧 */
void  sfx_smp_commit_next(void);                             /* オーディオスレッド: PREV ← CUR ← NEXT */
int   sfx_smp_key_in(int ctx, float norm, char *buf, int len);       /* 値 → 名前。一覧が空なら 0 */
float sfx_smp_norm_in(int ctx, const char *name, int *found);        /* 名前 → 値。無ければ一覧の先頭 (found = 0) */
int   sfx_smp_count_in(int ctx);
int   sfx_smp_user_path(const char *name, char *buf, int len);       /* "user/..." → ファイルの場所。user/ でなければ 0 */
int   sfx_smp_factory_path(const char *name, char *buf, int len);    /* "factory/..." → ファイルの場所。factory/ でなければ 0 */

/* registry */
int subfx_count(void);          /* 非表示も含む総数 (プール確保・パッチ読込はこちら) */
int subfx_visible_count(void);  /* FX 選択画面に出す数。idx < これ なら表示対象 */
const subfx_class_t *subfx_get(int idx);
const subfx_class_t *subfx_find(const char *id);
int subfx_index_of(const char *id); /* -1 if not found */

/* helpers shared by FX implementations */
static inline float sfx_lerp(float a, float b, float t) { return a + (b - a) * t; }
static inline float sfx_clamp01(float x) { return x < 0.f ? 0.f : (x > 1.f ? 1.f : x); }

/* 等パワーのクロスフェード係数 (v1.9.9)。Mix = m のとき 原音 x g_dry + 加工音 x g_wet。
 * 加工音が原音と無相関 (逆再生・繰り返し・ピッチ変換・残響) の FX で使う。
 * リニア (1-m, m) だと 50% で約 -3dB 凹む。等パワーなら無相関の素材で音量が保たれる。
 * 逆に加工音が原音とほぼ同じ波形 (Saturator など) の FX に使うと 50% で +3dB 膨らむので使わないこと。
 * 端 (m = 0 / 1) は厳密に (1, 0) / (0, 1) を返す (cosf(π/2) は厳密な 0 にならないため)。 */
static inline void sfx_eqpow(float m, float *g_dry, float *g_wet) {
    if (m <= 0.f) { *g_dry = 1.f; *g_wet = 0.f; return; }
    if (m >= 1.f) { *g_dry = 0.f; *g_wet = 1.f; return; }
    *g_dry = cosf(m * 1.5707963f);
    *g_wet = sinf(m * 1.5707963f);
}

/* musical divisions used by syncable params (index by norm * (N-1))
 * 短い順に並べる = ノブを右に回すほど長くなる (v0.15で並びを反転) */
#define SFX_N_DIVISIONS 18
extern const float sfx_division_quarters[SFX_N_DIVISIONS];
extern const char *sfx_division_names[SFX_N_DIVISIONS];

/* 正規化値 → division index (共通) */
static inline int sfx_division_index(float norm) {
    int i = (int)(sfx_clamp01(norm) * (SFX_N_DIVISIONS - 1) + 0.5f);
    if (i < 0) i = 0;
    if (i >= SFX_N_DIVISIONS) i = SFX_N_DIVISIONS - 1;
    return i;
}

/* ---- Triplet で切り替える拍長の一覧 (v1.9.20) ----
 * 共通テーブル (上) は通常の音符と三連符が交互に混ざっていて、ノブを回すと 1/16 → 1/8T → 1/8 のように
 * 種類が行き来していた。Rate / Time を持つ FX は Common の Triplet (Off / On) で、
 *   Off: 通常の音符だけ  1/128 1/64 1/32 1/16 1/8 1/8D 1/4 1/2 1bar 2bar 4bar 8bar (12 段。付点 8 分は通常側に残す)
 *   On : 三連符だけ      1/24 1/12 1/6 1/3 2/3 4/3 8/3 12/3 (8 段。小節を分母にした表記)
 * を使う。ノブ 1 ノッチ = 1 段 (step_count で個数を返す)。値の保存は従来どおり 0..1 の正規化値で、
 * 一覧の段数が変わったぶん既存パッチのノブ位置は別の音符を指す (変換はしない。ユーザー確認済み)。
 * BeatRepeat の Interval / TapeStop / PitchShifter の LFO Rate は共通テーブルのまま。 */
#define SFX_N_DIV_STRAIGHT 12
#define SFX_N_DIV_TRIPLET   8
extern const float sfx_div_straight_q[SFX_N_DIV_STRAIGHT];
extern const char *sfx_div_straight_name[SFX_N_DIV_STRAIGHT];
extern const float sfx_div_triplet_q[SFX_N_DIV_TRIPLET];
extern const char *sfx_div_triplet_name[SFX_N_DIV_TRIPLET];

static inline int sfx_div_count(int triplet, int min_idx) {
    return (triplet ? SFX_N_DIV_TRIPLET : SFX_N_DIV_STRAIGHT) - (triplet ? 0 : min_idx);
}
/* 正規化値 → 一覧の添字。min_idx = 通常側で使わせない短い音符の数 (RhythmicGate は 1/32 から等)。三連側は制限しない */
static inline int sfx_div_idx(float norm, int triplet, int min_idx) {
    int base = triplet ? 0 : min_idx;
    int cnt = sfx_div_count(triplet, min_idx);
    int i = (int)(sfx_clamp01(norm) * (float)(cnt - 1) + 0.5f);
    if (i < 0) i = 0;
    if (i > cnt - 1) i = cnt - 1;
    return base + i;
}
static inline float sfx_div_q(float norm, int triplet, int min_idx) {
    int i = sfx_div_idx(norm, triplet, min_idx);
    return triplet ? sfx_div_triplet_q[i] : sfx_div_straight_q[i];
}
static inline const char *sfx_div_name(float norm, int triplet, int min_idx) {
    int i = sfx_div_idx(norm, triplet, min_idx);
    return triplet ? sfx_div_triplet_name[i] : sfx_div_straight_name[i];
}
/* 連続版 (Delay / TapeEcho の Sync 中のモーフィング用)。格子点では一覧と厳密に一致し、間は対数で補間する */
static inline float sfx_div_q_smooth(float norm, int triplet) {
    const float *q = triplet ? sfx_div_triplet_q : sfx_div_straight_q;
    int cnt = triplet ? SFX_N_DIV_TRIPLET : SFX_N_DIV_STRAIGHT;
    float f = sfx_clamp01(norm) * (float)(cnt - 1);
    int i = (int)f;
    if (i >= cnt - 1) return q[cnt - 1];
    float fr = f - (float)i;
    if (fr <= 0.f) return q[i];
    return q[i] * powf(q[i + 1] / q[i], fr);
}
/* Triplet を持つ FX の Common "triplet" の値 → On か */
static inline int sfx_triplet_on(float n) { return n >= 0.5f; }

/* set_phase で届く pos16 (ホストの seq_pos) は「スイングしたステップ番号 + ステップ内の割合」。
 * 自前でスイングをかける FX (Sampler / MIDI Note の Roll・Euclid) は、まずスイングを外した
 * 位置 (16 分単位、時間に比例) に戻してから使う。戻さずに使うとスイングが二重にかかり、
 * Swing 58% で裏の 16 分が約 17ms 遅れていた (v1.9.24 で修正)。ホストの seq_straight_pos と同じ式 */
static inline double sfx_unswing_pos16(double pos, float swing) {
    double sw = (double)swing;
    if (sw < 0.5) sw = 0.5;
    if (sw > 0.75) sw = 0.75;
    double ratio = sw / 0.5;
    if (pos < 0.0) pos = 0.0;
    int st = (int)pos;
    double f = pos - (double)st;
    double pair = (double)(st & ~1);
    return (st & 1) ? pair + ratio + f * (2.0 - ratio) : pair + f * ratio;
}
/* ---- Roll / Euclid のリズムの時計 (v1.9.47、Sampler と MIDI Note で共用。ユーザー指定) ----
 * **ゲートが立った瞬間を頭 (k = 0) として数える**。以前は走行中はシーケンサの小節の頭からの位置で数えていたため、
 * 裏拍で押しても 2 発目以降が表拍の格子に戻った (Euclid は押した瞬間に鳴らず、パターンの位置も小節基準だった)。
 *   走行中: トリガー k の「楽譜上の位置」= 頭 + k × 単位 (16 分単位)。その位置をシーケンサのスイングで実時間へ直した時刻に鳴らす。
 *           → 奇数番目の 16 分に落ちるトリガーだけがスイングぶん遅れる (トリガーごとに、打たれる位置で決まる。ユーザー指定)
 *   停止中: 押した瞬間から自分で数える。スイングはかけない (スイングはシーケンス再生中のみ。ユーザー指定)
 * 頭の位置: 走行中は host の pos16。ステップの境目の直後 (0.1 ステップ以内。シーケンスのゲートや Punch-In Quantize) なら
 * 境目に揃える。先読み (Seq Trig Dly がマイナス) のときは次の境目。pos16 は 16 で折り返すので、差分を足して連続にする */
/* v1.9.48: 間隔 (Rate / Steps / テンポ) が変わったら、最後に鳴らしたトリガーから新しい間隔で数え直していた
 * (ユーザー報告: パッドで押さえたまま Rate を上げて戻すと鳴らなくなった、への対処)。
 * v1.13.2 (ユーザー指定): **どう変えても、格子は常にゲートの頭 (トリガーオンの瞬間) が基準**。トリガー k の位置は「頭 + k × 間隔」で、
 * 間隔を変えたら、その新しい間隔の格子のうち「いまより後 (かつ最後に鳴らした位置より後)」の最初の点から鳴らす。
 * → Rate を変えて元に戻すと、発音位置は変える前と同じ格子に戻る。過ぎた点は飛ばすので連打しないし、遠い先へも飛ばない。
 * 停止中も 16 分単位で数える (経過サンプル ÷ 16 分 1 つのサンプル数を足していく) ので、テンポが変わっても位置は連続 */
typedef struct {
    int    running;        /* 1 = シーケンサの位置で数えている */
    double mpos;           /* いまの楽譜上の位置 (連続、16 分単位)。走行中 = シーケンサの位置 */
    double last_host;      /* 前回の host pos16 (折り返し検出) */
    double self;           /* 停止中: 頭からの経過 (16 分単位。v1.13.2 まではサンプル) */
    long   next_k;         /* 次に鳴らすトリガーの番号 (Euclid のステップ) = (next_at - head) / per */
    double head;           /* ゲートの頭の位置 (格子の基準)。走行中 = 楽譜上の位置 / 停止中 = 0 */
    double last_at;        /* 最後に鳴らした (または頭の) 位置 */
    double next_at;        /* 次に鳴らす位置 */
    double per;            /* next_at を決めたときの間隔 (16 分単位)。0 = まだ決めていない */
} sfx_rhy_t;

static inline void sfx_rhy_start(sfx_rhy_t *r, double host_pos16, int running, int to_next_boundary) {
    r->running = running;
    r->next_k = 1;                       /* k = 0 (頭) は呼び側がその場で鳴らす */
    r->self = 0.0;
    r->mpos = host_pos16;
    r->last_host = host_pos16;
    r->per = 0.0;
    if (running) {
        double fl = floor(host_pos16);
        if (to_next_boundary) r->last_at = (host_pos16 - fl < 1e-9) ? fl : fl + 1.0;
        else r->last_at = (host_pos16 - fl < 0.1) ? fl : host_pos16;
    } else {
        r->last_at = 0.0;
    }
    r->head = r->last_at;
    r->next_at = r->last_at;
}
/* 間隔 per で next_at を決め直す。now = いまの位置。頭 + k × per (k >= 1) のうち、now 以上で、最後に鳴らした位置より後の最初の点 */
static inline void sfx_rhy_rebase(sfx_rhy_t *r, double per, double now) {
    r->per = per;
    double from = (now > r->last_at) ? now : r->last_at;
    double kf = ceil((from - r->head) / per - 1e-9);
    if (kf < 1.0) kf = 1.0;
    if (r->head + kf * per <= r->last_at + 1e-9) kf += 1.0;     /* 最後に鳴らした点そのものは二度鳴らさない */
    r->next_k = (long)kf;
    r->next_at = r->head + kf * per;
}
/* 毎サンプル (frames = 1) で呼ぶ。鳴らすトリガーがあれば その番号 (k >= 1)、無ければ -1。
 * per16 = 1 単位の長さ (16 分単位)。lead16 = 先読み (実時間の 16 分単位)。swing = シーケンサのスイング。
 * frames / samples16 = 進めたサンプル数と 16 分 1 つのサンプル数 (停止中の数え方に使う) */
static inline long sfx_rhy_tick(sfx_rhy_t *r, double host_pos16, int running, double per16, double lead16,
                                float swing, int frames, double samples16) {
    if (per16 < 0.01) per16 = 0.01;
    if (running != r->running) {
        /* 走行 ⇄ 停止が切り替わった: いまを頭として数え直す (その瞬間には鳴らさない) */
        sfx_rhy_start(r, host_pos16, running, 0);
        if (running) { r->last_at = host_pos16; r->head = host_pos16; r->next_at = host_pos16; }
        return -1;
    }
    if (running) {
        double d = host_pos16 - r->last_host;
        if (d < -8.0) d += 16.0;             /* 16 → 0 の折り返し */
        if (d < 0.0) d = 0.0;
        r->mpos += d;
        r->last_host = host_pos16;
        if (r->per <= 0.0) { r->per = per16; r->next_k = 1; r->next_at = r->head + per16; }
        else if (fabs(per16 - r->per) > 1e-9) sfx_rhy_rebase(r, per16, r->mpos + lead16);
        double now = sfx_unswing_pos16(r->mpos, swing) + lead16;
        double due = sfx_unswing_pos16(r->next_at, swing);
        if (due <= now) { long k = r->next_k; r->last_at = r->next_at; r->next_k = k + 1; r->next_at = r->head + (double)(k + 1) * per16; return k; }
        return -1;
    }
    if (samples16 < 1.0) samples16 = 1.0;
    r->self += (double)frames / samples16;   /* 停止中も 16 分単位で数える (テンポが変わっても位置は連続) */
    if (r->per <= 0.0) { r->per = per16; r->next_k = 1; r->next_at = r->head + per16; }
    else if (fabs(per16 - r->per) > 1e-9) sfx_rhy_rebase(r, per16, r->self);
    if (r->self >= r->next_at - 1e-9) { long k = r->next_k; r->last_at = r->next_at; r->next_k = k + 1; r->next_at = r->head + (double)(k + 1) * per16; return k; }
    return -1;
}

/* Seq Trig Dly がマイナスのときの先読み量 (16 分単位)。走行中の Roll / Euclid の 2 発目以降を
 * この分だけ早く鳴らす (v1.9.24)。パッチの頭の 1 発目は先読みできないので即時のまま */
static inline double sfx_trig_lead16(float delay_ms, float bpm) {
    if (delay_ms >= 0.f) return 0.0;
    if (bpm < 20.f) bpm = 120.f;
    return (double)(-delay_ms) / (60000.0 / (double)bpm / 4.0);
}

/* 正規化値 → 拍数 (連続版, v1.9.10)。
 * 音符の格子点 (norm = i/(N-1)) では sfx_division_quarters[i] と厳密に一致し、
 * その間は隣り合う 2 つの音符の長さを対数で補間する (比率で滑らかに変わる)。
 * Sync 中の Time をモーフィングで段階的でなく滑らかに変えるために使う。
 * ホスト側が開始・終了の値を格子点に揃えてから補間する (syncable == 2 のパラメータ) ので、
 * 両端では今までどおりちょうど音符の長さになる。 */
static inline float sfx_division_quarters_smooth(float norm) {
    float f = sfx_clamp01(norm) * (float)(SFX_N_DIVISIONS - 1);
    int i = (int)f;
    if (i >= SFX_N_DIVISIONS - 1) return sfx_division_quarters[SFX_N_DIVISIONS - 1];
    float fr = f - (float)i;
    if (fr <= 0.f) return sfx_division_quarters[i];
    float a = sfx_division_quarters[i], b = sfx_division_quarters[i + 1];
    return a * powf(b / a, fr);
}

/* トリガー系パラメータの判定閾値。
 * FX Amount の端(最大値)に達したときだけ作動させる。 */
#define SFX_TRIGGER_ON 0.999f

/* insert系FXの入出力ゲイン変換 (共通)
 *   in_gain : norm 0..1 → 0..1.0 倍 (0dB まで)
 *   out_gain: norm 0..1 → 0..2.0 倍 (norm 0.5 で 0dB、1.0 で約 +6dB) */
static inline float sfx_in_gain(float norm)  { return sfx_clamp01(norm); }
static inline float sfx_out_gain(float norm) { return sfx_clamp01(norm) * 2.0f; }

/* 線形ゲイン → dB表記 (表示用) */
void sfx_format_gain(char *buf, int len, float gain);

#ifdef __cplusplus
}
#endif
#endif
