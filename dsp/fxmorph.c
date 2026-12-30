/*
 * fxmorph.c — Freaky Tweaker 本体 (Schwung overtake モジュール / plugin_api_v2)
 *
 * 原音 + 最大3系統のサブFXを、FX Amountエンコーダ(ノブ8)の絶対位置で
 * モーフィングする単体動作エフェクター。Line In → 処理 → Out。
 * オーディオ入力は host->mapped_memory + audio_in_offset から読む。
 *
 * ── コントロールマップ ─────────────────────────────────────────────
 *  ノブ8 (CC78, relative+accel)       : FX Amount (0..100%)
 *  ノブ1..7 (CC71..77)                : 編集モード中のみ、エンドポイント値の編集
 *                                        (ノブ1=行音量, ノブ2..7=FXパラメータ1..6)
 *  外部MIDI CC (default CC1, 変更可)   : FX Amount 絶対値
 *  パッド 8x4                         :
 *    最上段 = row0(原音) / 2段目=row1 / 3段目=row2 / 最下段=row3
 *    通常押下(行のstart/endパッド)     : エンドポイント編集モードのトグル
 *  Shift(CC49) ホールド + パッド       : パッチ切替 (パッド位置 = パッチ1..32)
 *  トラックボタン (CC43=最上段 .. CC40=最下段) ホールド + パッド:
 *    対応する行の範囲設定。1回目(列0..6)=開始位置, 2回目(開始より右)=終了 → 確定
 *  トラックボタン 1秒長押し           : その行のFX選択モード
 *    → ジョグ(CC14)で選択、ジョグ押込み or 同トラックボタンで確定
 *    (ジョグ押込みのCC番号は ui.js が shared/constants.mjs の MoveMainButton を
 *     set_param("jog_click_cc") で注入する)
 *  ノブタッチ (note 0..7)              : 現在値のピーク表示(ディスプレイ)
 * ─────────────────────────────────────────────────────────────────
 *
 * MIDI配送経路 (schwung_shim.c 実装確認済み):
 *  - パッド(ノート, d1>=10)      → shimがDSPのon_midiへ直接 (SOURCE_INTERNAL=0)
 *  - CC類・ノブタッチ(note<10)   → ui.jsにのみ届く → ui.jsが set_param("midi",
 *    "s,d1,d2;...") でこのDSPへ転送する (fxm_set_paramでパースしon_midi相当を実行)
 *  - 外部USB MIDI (3byte/realtime) → shimがDSPへ直接 (SOURCE_EXTERNAL=2)
 *
 * 【実機確認が残る項目】FXM_TODO で検索:
 *   - パッドのノート番号方向 (68=左下 と仮定)
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <unistd.h>

#include "plugin_api_v1.h"
#include "audio_fx_api_v2.h"   /* end_of_chain FX として動作させるため */
#include "subfx.h"
#include "view.h"
#include "focus.h"
#include "looper.h"
#include "mapping.h"
#include "clock.h"
#include "patches.h"
#include "bank.h"
#include "leds.h"
#include "seq.h"
#include "autobpm.h"

/* 行の保存枠が FX のパラメータ数より少ないと、枠の外へ書いてしまう (v1.9.8 までの MIDI Note)。 */
typedef char fxm_slots_cover_params[(FXM_N_SLOTS >= SFX_MAX_PARAMS) ? 1 : -1];

#ifndef FXM_GENERATOR_MODE
#define FXM_GENERATOR_MODE 0
#endif

/* ---- Move controls ---- */
#define CC_JOG        14
#define CC_LOOP       58      /* Loop ボタン。押しながらメインエンコーダでシーケンスをずらす */
/* Sampling ボタン。constants.mjs では MoveRecord(118) = MoveSample(118)。
 * Step Rec / Punch-In Rec に使う Rec (MoveRec = 86) とは別のボタン。
 * 押しながら FX Amount を回すとオートメーションを記録する。 */
#define CC_SAMPLING   118
#define CC_TRACK1     40
#define CC_TRACK4     43
#define CC_SHIFT      49
#define CC_LEFT       62
#define CC_RIGHT      63
#define CC_COPY       60      /* constants.mjs: MoveCopy */
#define CC_DELETE     119     /* constants.mjs: MoveDelete */
#define CC_SESSION    50      /* Session & Note 切替ボタン (PATCH SELECT/MODE用) */
#define CC_UNDO       56      /* constants.mjs: MoveUndo */
/* 【v1.0 で入れ替え】ヘルプの開閉を Mute に、Behaviour 切替を Back に移した。
 * 名前は役割で付ける (CC_HELP / CC_BEHAVIOUR)。 */
#define CC_HELP       88      /* constants.mjs: MoveMute — ヘルプの開閉 */
#define CC_BEHAVIOUR  51      /* constants.mjs: MoveBack — Behaviour 切替 */
#define SAVE_IDLE_MS  1500    /* 最後の操作からこれだけ経ってからファイルへ書く */
#define CC_DOWN       54      /* constants.mjs: MoveDown — OSC 音量 -1dB (v1.9.38) / ノブに触れながら値を 1 段 / ヘルプ中は下スクロール */
#define CC_UP         55      /* constants.mjs: MoveUp — OSC 音量 +1dB (v1.9.38) / ノブに触れながら値を 1 段 / ヘルプ中は上スクロール */
#define OSC_VOL_MIN_DB (-16)
#define OSC_VOL_MAX_DB 9      /* v1.13.1: +6 → +9 (ユーザー指定) */
#define HELP_STEP_JOG 8       /* メインエンコーダ1ノッチのスクロール量 */
#define HELP_STEP_KNOB 1      /* K1〜7 1ノッチのスクロール量 (加速は別途)。2だと速すぎた */
#define HELP_STEP_BTN 8       /* Up/Down 1回ぶん */
#define HELP_BTN_REPEAT_MS 60 /* Up/Down 押しっぱなしの連続スクロール間隔 */
#define STEP_BTN_DELAY_MS  400 /* ノブ + (Up) / − (Down): 押しっぱなしでリピートが始まるまで */
#define STEP_BTN_REPEAT_MS 60  /* 同: リピート間隔 */
#define JOG_LONGPRESS_MS 1000 /* メインエンコーダ長押し → int/auto 切替 */
#define NUDGE_STEP_MS 50      /* BPMナッジが1進む間隔 (±8まで400ms) */
#define CC_PLAY       85      /* constants.mjs: MovePlay */
#define CC_REC        86      /* constants.mjs: MoveRec */
#define CC_STEP1      16      /* Step 1..16 = CC 16..31 */
#define CC_STEP16     31
#define CC_KNOB1      71
#define CC_KNOB8      78

#define FXM_MAX_FX 32          /* レジストリ登録数の上限 */
#define DOUBLE_TAP_MS 350      /* Shiftのダブルタップ判定にのみ使用 */
#define TRACK_LONGPRESS_MS 1000 /* トラックボタン長押し → FX選択 */
#define SESSION_TAP_MS 250      /* Session&Note を短く押して離すと PATCH MODE */
#define MAX_FRAMES 256

/* 【v1.9.32 で削除】transition delay (パッチ切替時に最終ミックスへ 350ms / FB 0.35 のディレイを足す)。
 * 手動でパッチを切り替えると FX Amount 12.5% 超で約 3.4 秒鳴り、Tape Stop などの無音部分で
 * 直前のパッチの音が繰り返されて聞こえた (ユーザー報告)。ユーザー指示で FX 全体の機能としては削除 */

/* ---- knob relative decode + acceleration ---- */
typedef struct {
    double last_time;   /* samples */
} knob_t;

typedef enum { SW_IDLE = 0, SW_FADE_OUT, SW_SWAP, SW_FADE_IN } switch_state_t;

/* バンクのロードの置き場 (v1.10.0 Phase 3、SPEC §9)。ロードは 2 段階:
 *   1. UI スレッド (status) で、次のバンクのファイルをここへ読み、FX のプールも確保しておく
 *   2. オーディオスレッドで、止まっていれば次のブロック、走行中なら次の小節の頭で m->store / m->seq と入れ替える
 * 入れ替えた後は、ここに前のバンクが残る。前のバンクの未保存ぶんを UI スレッドで書いてから捨てる */
typedef struct {
    fxm_store_t store, tmp_store;
    seq_store_t seq, tmp_seq;
    fxm_bank_ref_t ref;                 /* store / seq がどのバンクか */
    char dir[FXM_BANK_DIR_LEN];
    unsigned char old_dirty[FXM_N_PATCHES];   /* 入れ替え後: 前のバンクでまだ書いていないパッチ */
    int old_seq_dirty;
    int done_msg;                       /* 入れ替えたときに出す完了メッセージ (BMSG_*) */
    int import_failed;                  /* 1 = user/ のサンプルの取り込みに失敗したものがある ("Sample load err!" を出す) */
} bank_stage_t;

typedef struct {
    const host_api_v1_t *host;
    int sr, fpb;
    char module_dir[400];

    /* --- Patch Bank (v1.10.0)。パッチ 32 個 + シーケンス 16 パターンをバンク (フォルダ) 単位で持つ。bank.h ---
     * store / seq はこのバンクのフォルダを指す。settings.txt は従来どおり <module_dir> に置き、
     * `bank <root>/<name>` で今のバンクを覚える */
    fxm_bank_roots_t bank_roots;
    int  bank_root;                     /* FXM_BANK_FACTORY / FXM_BANK_USER / FXM_BANK_NONE (何も開けていない) */
    char bank_name[FXM_BANK_NAME_LEN];
    char bank_dir[FXM_BANK_DIR_LEN];    /* バンクのフォルダ */
    int  bank_ro;                       /* 1 = 読み取り専用 (Factory、または何も開けていない)。保存しない */
    int  bank_boot;                     /* 起動時にどう決まったか (FXM_BANK_BOOT_*)。診断用 */
    /* ロード (Phase 3) */
    bank_stage_t *bank_stage;           /* 置き場 (最初のロードで確保し、使い回す) */
    int  bank_next_ready;               /* 1 = 次のバンクを読み終えた。オーディオスレッドの入れ替え待ち */
    int  bank_queued;                   /* 1 = 走行中なので次の小節の頭を待っている (画面に "Bank load queued") */
    int  bank_old_flush;                /* 1 = 入れ替え済み。置き場に残った前のバンクの未保存ぶんを書く */
    int  bank_rec_dirty;                /* 1 = settings.txt の `bank` を書き直す (UI スレッドで) */
    /* 完了メッセージ "Bank Loaded!" など (ユーザー指定 2026-12-03)。"Bank load queued" と同じ箱で BANK_MSG_MS だけ出す。
     * 出ている間にボタン / パッドを押したら消す (そのボタンの動作は普通に行う) */
    int  bank_msg;                      /* BMSG_* (0 = なし) */
    double bank_msg_until;              /* 消す時刻 (サンプル) */
    /* --- サンプルの 3 ルート (Phase 5、SPEC §8) ---
     * Sample を選び直したパッチが保存されるとき、選んだのが user/ のサンプルなら <bank>/samples/ へコピーして参照を bank/ に書き換える。
     * コピーと一覧の読み直しは UI スレッド、パッチの値 (一覧の中の位置) の付け替えはオーディオスレッド (smp_remap_rt) */
    unsigned char smp_touched[FXM_N_PATCHES];   /* Sample を選び直した行 (bit = 行)。保存のときに見て消す */
    int  smp_remap_req;                 /* 1 = NEXT の一覧が出来た。オーディオスレッドで値を付け替えて CUR にする */
    int  smp_ov_patch;                  /* 付け替えのとき user/ → bank/ に書き換えるパッチ (-1 = なし) */
    int  smp_ov_rows;                   /* その行 (bit) */
    int  smp_ov_all;                    /* 1 = 全パッチの user/ を、bank/ に同じものがあれば書き換える (別のバンクへの Save) */
    int  smp_point_req;                 /* 1 = 付け替えと同時に、開いているバンクを smp_point_ref へ付け替える (別のバンクへの Save) */
    fxm_bank_ref_t smp_point_ref;
    int  save_phase;                    /* 別のバンクへの Save の 2 段階目待ち (1 = 付け替え待ち → 終わったらファイルを書く) */
    int  bank_swap_count;               /* 入れ替えた回数 (テスト / 診断用) */
    double bank_swap_at;                /* 最後に入れ替えた時刻 (サンプル)。診断用 */
    /* UI スレッド (status) で実行する要求。ファイル I/O はここでしか行わない */
    int  bank_req;                      /* BREQ_* */
    fxm_bank_ref_t bank_req_ref;        /* 対象のバンク */
    char bank_req_name[FXM_BANK_NAME_LEN];   /* 新しい名前 (Save to New / Rename / Factory からのコピー) */

    /* patch store + current working patch */
    fxm_store_t store;
    int cur_patch;          /* 0..31 */
    fxm_patch_t work;       /* editing copy of store.patches[cur_patch] */
    int dirty;
    int jog_click_cc;       /* ui.js が constants.mjs から注入 (-1 = 未設定) */
    /* メインエンコーダ押し込み。
     * 押しながら回す = BPMを0.1刻みで微調整。
     * 回さずに離す = タップテンポ。
     * 兼用なので「押している間に回したか」を覚えておき、回したらタップにしない。 */
    int jog_click_held;
    int jog_click_turned;

    /* FX instances: [row][registry index]。
     * 全FX×全行を事前確保するとメモリが大きくなりすぎるため(TapeStopだけで
     * 1インスタンス2.6MB)、実際に使うものだけ遅延確保する。
     * ただし確保は必ずMIDI/UIスレッド側で行い、オーディオスレッドでは行わない
     * (パッチ切替は request 時点で確保し、swap 時には確保済みにする)。 */
    void *fx_pool[FXM_N_ROWS][FXM_MAX_FX];
    int   active_fx[FXM_N_ROWS];   /* registry idx or -1 */

    /* amount (v1.9.42: ノブアサイン) */
    /* FX Amount はノブ (K5〜K8) ごとに 1 つ持ち、全パッチで共通 (ユーザー決定)。各 Slot は
     * パッチのノブアサイン (fxm_row_t.amt_knob) で選んだノブの値を使う。既存パッチは全 Slot = K8 */
    float kamt[4];          /* 0..1。[0] = K5 … [3] = K8 */
    int ext_cc;             /* 外部 MIDI CC の先頭番号。K5 = ext_cc, K6 = +1, K7 = +2, K8 = +3 (既定 CC1〜CC4) */
        int amount_steps;       /* FX Amount のフルレンジ分割数 (本体ノブ操作時) */
    int param_steps;        /* パラメータ編集の分割数 */

    /* clock */
    fxm_clock_t clk;

    /* transition */
    switch_state_t sw_state;
    int save_pending;       /* 保存要求 */
    int fade_equal_power;   /* 現在パッチに無相関な Wet を出す FX があれば 1 (バイパスのカーブ選択) */
    int pool_prewarmed;     /* 起動後に確保を済ませたパッチ/シーケンスの数 (status ごとに 1 つ進む) */
    /* テンポ LED (Step6 の下の LED)。
     * 停止中: BPM 基準の4分音符ごとに 10ms 点灯 (視覚的なテンポ把握用)。
     * シーケンス走行中: STEP 1/5/9/13 に達した瞬間に 10ms 点灯。
     * UI の tick (80ms) では 10ms を制御できないので、DSP から直接 CC で送る。 */
    double beat_acc;        /* 4分音符の累積 (サンプル) */
    double beat_led_off_at; /* LED を消す時刻 (サンプル)。<0 = 消灯中 */
    int    beat_led_last_step;
    int    beat_led_sent;   /* 直近に送った状態 (診断用に status へ出す) */
    int    beat_led_count;  /* 点灯した回数 (診断用) */
    float row_gate[FXM_N_ROWS];
    /* OSC 行へ送る入力のゲイン。無効中は 0 へ絞るが、
     * 1 サンプルで切ると (memset) プツッと鳴るので 5ms かけて追従させる。 */
    float osc_in_gain[FXM_N_ROWS];
    /* v1.9.37: OSC の後ろの Trigger 系 Insert を、パッチ無効中は素通しへ 5ms で寄せる量 (0 = FX の音、1 = 入力のまま) */
    float trig_byp[FXM_N_ROWS];
    float bypL[MAX_FRAMES], bypR[MAX_FRAMES];   /* その行の入力の控え */
    /* FX Focus: 行ごとに「FX を適用する帯域」を切り分ける (OSC 行は対象外)。
     * 値は Common パラメータ "fx_focus" として各行が持つ。 */
    focus_t row_focus[FXM_N_ROWS];
    float focusL[MAX_FRAMES], focusR[MAX_FRAMES];   /* FX を通さない帯域の一時置き場 */
    double save_req_time;   /* 最後の保存要求時刻 (サンプル)。これから SAVE_IDLE_MS 経ってから書く */
    /* 変更のあったパッチだけを、status 取得のたびに 1 つずつ書く。
     * 実機で「get_param 中はオーディオが止まる」ため、1 回の I/O を小さくする。
     * (pthread は glibc 2.34 を要求して dlopen 失敗、fork はオーディオプロセスでは
     *  ハンドルが複製されて危険なので、どちらも使わない) */
    unsigned char   save_dirty[FXM_N_PATCHES];   /* パッチ単位の変更フラグ */


    int pending_patch;
    float fade;             /* 0..1 output gain */

    /* leds */
    fxm_leds_t leds;
    int leds_dirty;

    /* --- UI state --- */
    int shift_held;
    /* Session & Note 切替ボタン (CC50)。
     * 押下中 = PATCH SELECT、2度押しで PATCH MODE をラッチする。
     * v0.29 で Shift から移管した (Shift は Step/Swing 用に空けるため)。 */
    int session_held;
    double session_down_time;
    int session_used_as_modifier;
    int session_suppress_tap;  /* 押下時に解除したので、離しても再ラッチしない */
    int undo_held;
    int back_held;         /* Back押下中 (旧: ヘルプ表示条件。今はラッチ切替の検出に使う) */
    /* ヘルプはラッチ式。Back で入り、Up/Down 以外の操作で抜ける。
     * スクロール位置は抜けても保持する (起動時は0)。 */
    int help_open;
    int help_btn_dir;      /* Up/Down 押下中の連続スクロール方向 (-1/0/+1) */
    double help_btn_next;
    int help_scroll;       /* ヘルプの縦スクロール (ドット) */
    int help_max_scroll;   /* スクロール下限 (ui.jsが行数から算出して注入) */
    int help_lang;         /* ヘルプの表示言語 0 = English / 1 = 日本語 */
    /* Looper (FX ではなく本体の固定機能)。パッチやシーケンスとは独立して動く。 */
    looper_t looper;
    int looper_settings;   /* Looper Settings 画面を開いているか */
    int ls_shift;          /* Looper Settings を Shift で閉じ、その Shift がまだ押されている (v1.10.0: 続く Mute で System Settings) */
    /* System Settings (Shift + Mute)。v1.10.0 Phase 2 で 2 階層 + ジョグ操作に (SPEC §4) */
    int sys_menu;          /* 開いているか */
    int sys_level;         /* 0 = 最上段 (File / Audio / MIDI / Sequencer) / 1 = その中の項目 */
    int sys_cat;           /* 最上段のカーソル (0..3)。閉じても覚えている */
    int sys_cur[5];        /* カテゴリごとの項目カーソル。閉じても覚えている (v1.11.0: View を足して 5 つ) */
    int sys_edit;          /* 1 = 値を編集中 (ジョグ = 値の変更。画面では値を白黒反転) */
    /* Audio > Noise Gate (v1.11.0): Line In の音だけにかけるノイズゲート。Audio の一覧で押し込むと、もう 1 階層下の
     * ページ (Threshold / Attack / Hold / Release) に入る。処理は非表示の FX「NoiseGate」(subfx_mod.c) をそのまま使う */
    int sys_sub;           /* 1 = Noise Gate のページにいる (sys_level は 1 のまま) */
    int sys_sub_cur;       /* そのページのカーソル (0..3)。閉じても覚えている */
    int ng_thr_k;          /* Threshold: 0 = Off (ゲートを通さない) / 1..601 = -60.0〜0.0dB (0.1dB 刻み) */
    int ng_atk_k, ng_hold_k, ng_rel_k;   /* Attack / Hold / Release: 0..200 段 (norm = 段 / 200) */
    void *ng_fx;           /* ゲートのインスタンス (subfx "gate") */
    /* View > Mode (v1.11.0): Patch Mode の Behaviour の行より下に何を出すか (Normal / Waveform / Oscilloscope / Spectrum) */
    int view_mode;
    fxm_view_t view;
    int refresh_ms;        /* View > Refresh Rate: 画面側が status を読む間隔。20 = 50fps (既定) / 40 = 25fps */
    float ngL[MAX_FRAMES], ngR[MAX_FRAMES];
    /* --- File 配下 (Phase 3、SPEC §5): 階層 2 = バンク一覧。その上に確認ダイアログ / 通知が重なる --- */
    int sys_list_kind;     /* 一覧を開いた動作 (SYS_FILE_LOAD / SAVE / RENAME / DELETE) */
    int sys_list_n;        /* 行の数 (見出しは含まない) */
    int sys_list_cur;      /* カーソル */
    struct { int is_new; fxm_bank_ref_t ref; } sys_list_row[FXM_BANK_MAX + 1];   /* is_new = "<Save to New>" */
    int dlg_type;          /* 0 = なし / 1 = 確認 (Cancel / OK) / 2 = 通知 */
    int dlg_sel;           /* 確認: 0 = Cancel / 1 = OK */
    int dlg_act;           /* OK で何をするか (DACT_*) */
    char dlg_msg[3][24];
    fxm_bank_ref_t dlg_ref;                 /* 対象のバンク */
    char dlg_name[FXM_BANK_NAME_LEN];       /* 新しい名前 */
    int name_for;          /* 名前の入力待ち: 0 = なし / NAME_FOR_* */
    fxm_bank_ref_t name_ref;
    /* --- 命名画面 (Phase 4、SPEC §6): 8 列 × 4 行 = 32 セル。パッドと 1 対 1 --- */
    int  name_active;      /* 1 = 命名画面を出している */
    char name_buf[FXM_BANK_NAME_MAX + 1];
    int  name_len;
    int  name_page;        /* 0 = a-z / 1 = A-Z / 2 = 0-9 / 3 = 記号 */
    int  name_cur;         /* カーソルのセル (0..31。space は 27) */
    int  name_commit_req;  /* 1 = OK が押された。確定の処理 (同名の確認 = opendir) は UI スレッドで行う */
    knob_t sys_jog;        /* 値の編集中のジョグの加速用 (ノブと同じ計算) */
    int seq_mode_direct;   /* パターン切替: 0 = Standard (1 周してから) / 1 = Direct Jump (即時) */
    /* 手動パンチインのクォンタイズ。
     * 0 = Off / 1 = 1/16 / 2 = 1/8 / 3 = 1/4 / 4 = 1/2 / 5 = 1bar */
    int punch_quantize;
    int seq_switch_pending;/* Standard 用: 次の 1 周の頭で切り替えるパターン (-1 = 無し) */
    /* --- Punch-In Quantize のキュー ---
     * 考え方: 周期の境界が来たとき「いま指はどうなっているか」で決める。
     *   キューに ON がある      → 鳴らす (最優先)
     *   キューが OFF だけ       → 止める
     *   ON のあと OFF が来た    → まず鳴らし、OFF は次の周期へ繰り延べる
     *   OFF のあと ON が来た    → ON で上書き (鳴らす)
     * 押した回数を順番に追うのではなく、最後の状態を見るので、
     * 連打しても遅れが溜まらない。 */
    int punch_q_want;      /* 次の境界での状態。-1 = キュー無し / 0 = OFF / 1 = ON */
    int punch_q_patch;     /* ON のときに鳴らすパッチ */
    int punch_q_off_next;  /* 鳴らしたあと、次の境界で止める (ON→OFF が溜まった) */
    int punch_q_on;        /* いま鳴っている (空ステップに消させない) */
    /* Sampler のファイル一覧 (全画面)。Common 画面で K1 (Sample) にタッチしている間だけ。
     * 他のノブを回したら閉じる。 */
    int list_open;
    int list_knob;          /* 一覧を開いたノブ (0 起点) */
    int list_param;         /* 一覧を持つパラメータの番号 (Sampler の Sample) */
    int toggle_user_on;    /* TOGGLE でユーザーが ON にした状態か
                            * (走行中、空ステップでも保つため) */
    /* BPMナッジ: 左右カーソルを押している間だけテンポを一時的にずらす。
     * 外部の曲と手で拍を合わせるための操作。
     * 内部BPMそのものは書き換えず**オフセットとして持つ**ので、
     * 離せば必ず元の値に戻る (書き換える方式だと戻し損ねる)。 */
    float bpm_nudge;       /* 現在のナッジ量 (段階的に増える) */
    int   nudge_dir;       /* -1 / 0 / +1 */
    double nudge_next;     /* 次に1段進めるサンプル位置 */
    unsigned color_seed;   /* パッチ色のランダム化用 */
    float in_mean_sq;      /* 入力の二乗平均 (1 小節窓)。常時更新し、Gate の初期値に使う (v1.9.0) */
    /* --- Auto BPM カウンター ---
     * 入力のキックからBPMを自動検出する。検出は常時動かしておき、
     * auto に切り替えた瞬間から値が出るようにする(処理は軽量)。 */
    fxm_autobpm_t autobpm;
    int bpm_auto;          /* 1 = auto モード */
    /* OSC (Sound Generator) の音量オフセット (v1.9.38、ユーザー仕様)。+ / − で 1dB ずつ、-16〜+9dB (v1.13.1 で上限を +6 → +9)。
     * モジュール全体で 1 つ、全パッチの OSC 行の「OSC が作る音」だけに掛ける。保存しない (起動のたびに 0dB) */
    int   osc_vol_db;
    int   osc_vol_seq;       /* 変えるたびに +1 (ui.js がこれを見て 1 秒だけ表示する) */
    float osc_vol_g;         /* 実際に掛けているゲイン (目標へ 5ms で追従) */
    int   vol_btn_dir;       /* + / − 押しっぱなしのリピート */
    double vol_btn_next;
    int shift_turned;      /* Shift押下中に回したか (Swing表示の条件) */
    double jog_down_time;  /* 長押し判定 */
    int jog_longpress_done;
    /* タップテンポ: メインエンコーダの連続押しで内部BPMを決める */
    double tap_last;
    double tap_first;      /* 一連のタップの起点 */
    int    tap_count;      /* 起点からの区間数 */
    int patch_mode;            /* 1 = パッチ選択モード(ラッチ) */
    /* 押下中のパッチパッドのスタック。
     * A を押したまま B を押すと B に切り替わり、B を離すと A に戻る。
     * (最後のNOTE ONだけを見ていると、B を離した後もBのままになってしまう) */
    int pad_stack[8];
    int pad_stack_n;
    int held_pad;              /* スタックの先頭 = 色編集の対象。-1 = 無し */
    /* パッチの有効/無効。無効時は全FXをバイパスして外部入力をそのまま出す。
     *   behaviour 0 = TOGGLE    … 選択中のパッドをもう一度押すと解除
     *   behaviour 1 = MOMENTARY … 押している間だけ有効 (離すと解除)
     * 左右カーソルで切り替える (PATCH MODE中)。 */
    int patch_active;
    int patch_behaviour;
    int prev_patch_active;     /* 解除の瞬間を検出するため */
    int prev_cur_patch;        /* パッチが切り替わった瞬間を検出するため */
    int seq_gate_head;         /* このブロックでゲートの先頭に入ったか */
    /* リアルタイム録音: 走行中にRecを押すと、パンチインした操作を
     * その時点のステップへ書き込む。 */
    int seq_rec;           /* Rec: 走行中=Step Rec / 停止中=STEP押しで一時走行 */
    /* Punch-In Rec: Rec を押しながら Play で入る。
     * 弾いた操作をそのままシーケンスへ書き込むモード。
     * Playで止めるか、Rec単押しで解除する。Recボタンは点滅させる。 */
    int punch_rec;
    /* 停止中に STEP を押している間だけ走らせる一時再生。
     * 離したら即停止し、次に押すとまたステップ1から。 */
    int step_audition;
    int led_fast_patch;      /* 速く点滅させているパッチ (-1 = なし。v1.13.3) */
    int audition_return;   /* Audition前に選んでいたパッチ (終了時に戻す) */
    /* 停止中の Step Rec で STEP を押さえている間の試聴 (v1.9.47、ユーザー指定 1-B)。
     * そのステップのパッチを、そのステップのロック値で鳴らす。離すと元へ戻す */
    int pv_step;           /* 試聴中のステップ (-1 = していない) */
    int pv_patch;          /* 試聴中のパッチ */
    int pv_ret_patch;      /* 戻す先のパッチ */
    int pv_ret_active;     /* 戻す先の ON/OFF */
    int16_t pv_lanes[4];   /* 試聴中のステップの K5〜K8 の値 (ゲートのロック → 無ければそのステップのオートメーション。-1 = 今のノブの値) */
    int16_t lk_act[4];     /* v1.9.49: いま鳴っているゲートのパラメータロック (K5〜K8、-1 = なし)。鳴らす値を上書きする (kamt は変えない) */
    /* Audition中に複数のSTEPを押した場合のスタック。
     * 最後に押したものが鳴り、離すとその直前のものを先頭から再生し直す。 */
    int aud_stack[8];
    int aud_stack_n;
    int copy_src_step;     /* Copy押下中に最初に押したSTEP (-1 = 未選択) */
    int rec_held;          /* Recボタン押下中 (Play併用の判定に使う) */
    /* 録音中のゲート: パッドを押した瞬間の位置と対象パッチを保持し、
     * 離すまで伸ばし続ける。単発の連打ではなく「押していた長さ」を
     * そのままゲート長として記録する。 */
    int rec_start_step;   /* -1 = 記録中でない */
    int rec_patch;
    int rec_len;
    int prev_seq_step;

    /* ---- ステップシーケンサ ---- */
    seq_store_t seq;
    int seq_index;             /* 現在のシーケンス 0..15 */
    int seq_oneshot;           /* Undo+Step で1周だけ鳴らすパターン (-1 = 無し) */
    int seq_oneshot_pending;   /* 次の1巡の頭から差し替えるパターン (-1 = 無し) */
    int seq_oneshot_return;    /* 1周後に戻る先 */
    int seq_running;
    int seq_step;              /* 現在のステップ 0..15 */
    double seq_phase;          /* 現在ステップ内の進行 0..1 */
    /* ホストのトランスポート(get_beat_position)に追従するための基準。
     * FXモードでは realtime メッセージ(0xF8/0xFA)がDSPへ配送されないため
     * (shimは overtake_dsp_gen にしか渡さない)、拍位置APIで同期する。 */
    double seq_beat_origin;
    int seq_have_beat;
    /* Play のクォンタイズ (v1.9.12): Move が再生中に Play を押したら、Move の次の小節の頭まで待って走り出す */
    int    play_armed;          /* 1 = 待機中 */
    int    play_armed_rec;      /* 待機が Rec+Play (走り出すときに Punch-In Rec へ入る) */
    double play_armed_beat;     /* 走り出す拍 (Move の再生開始からの拍数。4 の倍数 = 小節の頭) */
    int    host_lock;           /* 1 = Move の小節に合わせて走り出した。Move が走っている間は位相を合わせ続ける */
    double host_lock_origin;    /* そのときのステップ 1 の拍 */
    double seq_pos;            /* 16分単位の連続位置 (サンプルクロックで自走) */
    int seq_poll_count;        /* get_beat_position のポーリング間引き */
    /* --- 同期の計測 (診断用) ---
     * 自走位置とホスト拍位置の誤差、process_block の呼ばれ方を記録する。
     * ズレの原因が「歩進が遅い」のか「ホスト側の基準が動いている」のかを
     * 実測で切り分けるため。 */
    double diag_err_max;       /* 直近の最大誤差 (16分単位) */
    double diag_err_last;
    long   diag_blocks;        /* process_block 呼び出し回数 */
    long   diag_frames;        /* 受け取った総フレーム数 */
    double diag_host_beat;
    /* ホスト拍位置への引き込みの強さ。0 = 完全自走。 */
    float seq_lock;
    /* --- MIDIクロック送信 (外部機器をスレーブにする) ---
     * 24ppqn。歩進と同じサンプルクロックから生成するので、
     * 送信テンポは内部BPMそのままになる。 */
    int   clock_out;           /* 実際に送出するか = clock_out_req && clock_out_user && !move_clock_out (clock_out_update) */
    int   clock_out_req;       /* ui.js の SEQ_CLOCK_OUT (追従モードかどうかはこちらで決める) */
    int   clock_out_user;      /* System Settings の MIDI Clock Out (v1.9.27、既定 On) */
    /* Line In の合流 (v1.9.31 で System Settings の項目として復活。既定は v1.11.0 から On、それまでは Off)。
     * line_in_user = System Settings の Line In、line_in_ok = ui.js が送るケーブル検出 (未接続時は内蔵マイクなので混ぜない) */
    int   line_in_user;
    int   line_in_ok;
    int   move_clock_out;      /* Move 本体の MIDI Clock Out が output か (Settings.json を 1 秒ごとに読む) */
    double move_clock_checked; /* 最後に読んだ時刻 (サンプル) */
    double clock_acc;          /* 次のtickまでの残りサンプル (停止中の自走用) */
    int   clock_started;
    /* 走行中はシーケンス自身の位置から tick を作る (v1.9.21)。
     * clock_straight = スイングを外した位置 (16 分単位、折り返さない) = clock_laps × 16 + clock_prev、
     * clock_prev = 前ブロックの 0..16 の位置、clock_laps = 16 ステップを何周したか、
     * clock_next_tick = 次に送る tick の番号 (Start 直後の tick が 0)。
     * 差分を足し込むと数時間で丸め誤差が 1e-8 tick を超え、小節の頭の tick が 1 ブロック遅れることがあったので、
     * 周回数 (整数) と周内の位置から毎回作り直す */
    double clock_straight, clock_prev;
    long   clock_laps;
    long   clock_next_tick;
    int    clock_trk;          /* clock_laps / clock_prev がこの走行で有効か (走り出したブロックで 0 から数え始める) */
    /* MIDI Clock Delay (System Settings、v1.9.23)。-100〜+100ms。+ = 送出クロックを遅らせる、- = 早める。
     * - のときは Play で先にクロックを走らせ (Start + tick)、その時間が経ってからシーケンスを走らせる (プリロール)。
     * Move の小節に合わせて走っているとき (host_lock) と追従モードでは使わない (外部クロックに従うときは影響させない) */
    int    clock_delay_ms;
    double preroll_left;       /* プリロールの残りサンプル (> 0 の間はクロックだけ走っている) */
    double preroll_total;
    int    preroll_rec;        /* Rec + Play で入ったプリロール (走り出すときに Punch-In Rec へ) */
    /* 先読み発音 (v1.9.25): 行ごとに「最後に先読みしたゲートの頭の時刻」(サンプル)。同じ頭で 2 回呼ばないため */
    double pf_target[FXM_N_ROWS];
    int    seq_owns_now;       /* このブロックでシーケンスが有効なパッチを決めているか */
    int    gate_from_seq;      /* いま鳴っているゲートはシーケンスに置かれたものか (v1.9.26。Seq Trig Dly はこのときだけ) */
    int seq_follow_host;       /* ホストのトランスポートに追従するか。= follow_req && !clock_out (update_follow で決める) */
    int follow_req;            /* ui.js が送ってきた SEQ_FOLLOW_HOST (v1.9.13) */
    int seq_by_follow;         /* 今の走行は追従モードの「Move が走ったら頭出し」で始まった (v1.9.13) */
    float swing;               /* 0.5 = ストレート 〜 0.75 */
    int seq_patch_active;      /* シーケンサがパッチを有効化しているか */
    int seq_cur_patch;
    int step_held[SEQ_STEPS];  /* 伸長ジェスチャ用 */
    int step_acted[SEQ_STEPS]; /* ホールド中に仕込み/伸長を行ったか */
    double step_press_at[SEQ_STEPS]; /* STEP を押した時刻 (サンプル)。200ms 以上押さえて離したら削除しない (v1.9.48) */
    int step_gate_src;         /* 伸長の起点ステップ (-1 = 無し) */
    int pad_step_head;         /* パッド押しっぱなし中に最初に押した STEP (-1 = 無し) */
    int step_sel_patch;        /* Step Rec の方式3: 選択済みパッチ (-1 = 無し)。点滅表示する */
    int seq_dirty;
    /* オーディオスレッドで切替できなかったパッチ。
     * 次に get_param が呼ばれたとき(=UIスレッド)に確保する保険。 */
    int seq_pending_prepare;
    /* シーケンス走行中に選んだ「編集対象パッチ」。
     * 音はシーケンスが決めるが、パッド表示とパラメータ編集はこちらに固定する。
     * -1 = 未選択 (= 現在鳴っているパッチを対象にする) */
    int sel_patch;
    /* 表示・編集を固定するためのパッチ。
     * シーケンス走行中は「鳴っているパッチ」が目まぐるしく変わるため、
     * 画面がそれに追従すると編集できない。
     *   PUNCH IN … 最後にトリガーされたパッチ (手動パンチイン含む)
     *   TOGGLE   … 自分で選んだパッチ
     * を保持し、表示と編集はこちらに従う。 */
    int view_patch;
    /* COPY / DELETE ボタン */
    int copy_held;
    int loop_held;         /* Loop ボタン押下中 (Looper の録音トリガー) */
    int behaviour_held;    /* Back ボタン押下中 (メインエンコーダでシーケンスをずらす) */
    int amt_rec;           /* FX Amount のオートメーションを記録したか (LED 表示用) */
    int sampling_held;     /* Sampling ボタン押下中 (FX Amount のオートメーション記録) */
    int delete_held;
    int copy_src_slot;     /* 編集画面: -1 none / 0 start / 1 end (行はcopy_src_row) */
    int copy_src_row;
    int copy_row_src;      /* Edit Mode: 行ごとコピーのコピー元の行 (-1 none)。Copy + Track / 開始・終了パッドで決まる (v1.9.10) */
    int copy_src_patch;    /* PATCH MODE: コピー元パッチ, -1 = 未選択 */
    float bypass;              /* 0=FX有効 1=素通し。クリック防止のため滑らかに動かす */
    /* Send / OSC 行の「余韻」。
     * パッチを無効にしても、送り系のリバーブ・ディレイの尾や OSC の Decay は
     * 途中で切らず鳴らし切りたい。その出力だけを別に集め、素通し中も原音へ足す。
     * Insert 行は従来どおり無効化で即バイパスする。 */
    float tailL[MAX_FRAMES], tailR[MAX_FRAMES];

    /* 共有入力履歴。原音を常に書き続け、履歴を使う FX に貸し出す。
     * パッチが無効でも書き続けるので、パンチインした瞬間から直前の音が使える。
     * 長さは Warp の上限 (20秒) に合わせる。 */
    float *histL, *histR;
    sfx_history_t hist;
    /* 行ごとの入力履歴。Insert 行の入力は「直前行の出力」なので、
     * 原音だけの共有履歴では中身が食い違う (Delay の Wet が出ない等)。
     * 各行が実際に受け取った入力を、その行専用の履歴へ書く。 */
    float *rowHistL[FXM_N_ROWS], *rowHistR[FXM_N_ROWS];
    sfx_history_t rowHist[FXM_N_ROWS];
    /* FX Amountカーソルの表示量。ノブタッチ中は1、離すとフェードアウトする。 */
    float cursor_level;
    int track_held[4];
    double track_press_time[4];
    int track_used_as_modifier[4]; /* held中にパッド操作したらタップ扱いしない */
    int row_mute[FXM_N_ROWS];      /* トラックボタンのタップでトグル (パッチ非依存の実行時状態) */
    int track_longpress_done[4];   /* 長押しでFX選択を開いた → 離してもミュートしない */

    /* range gesture: track r held中 */
    int range_row;          /* -1 none */
    int range_start_tmp;    /* -1 until first pad */

    /* endpoint edit */
    int edit_row;           /* -1 none */
    int edit_endpoint;      /* 0 start / 1 end */
    int common_row;         /* Common 編集画面の行 (-1 none)。Shift+Track で開く */

    /* fx select */
    int fxsel_row;          /* -1 none */
    int fxsel_idx;          /* 0 = none, 1..N = registry idx+1 */

    /* knobs */
    knob_t knobs[8];
    int touched_knob;       /* -1 none, 0..7 (最後に触れたノブ) */
    int touch_mask;         /* 触れているノブのビット (bit k = ノブ k+1)。複数同時に触れられる (v1.9.42) */
    int cursor_knob;        /* パッドにノブ位置を出している FX Amount ノブ (4..7) */
    int ka_patch;           /* Knob Assign 画面で編集中のパッチ。-1 = 閉じている (v1.9.42) */
    /* Automation Slew (v1.9.43、System Settings K6): オートメーションの値へ、ステップの頭から
     * 「1 ステップの x%」の時間をかけて直線で着く (ユーザー指定)。0〜400%、0 付近が細かい 2 乗カーブ。
     * slew_k = ノブの段 0..200 (x = 400 × (k/200)^2)。ノブごとの進行中の移動 */
    int    slew_k;
    int    slew_on[4];
    float  slew_from[4], slew_to[4];
    double slew_pos[4], slew_len[4];
    unsigned step_serial;           /* ステップが変わるたびに +1 (Slew の移動はステップの頭でだけ始める) */
    unsigned slew_serial[4];        /* そのノブの移動を始めたときの step_serial */
    /* ノブに触れて + (Up) / − (Down): 押しっぱなしのリピート (v1.9.9) */
    int step_btn_dir;       /* -1 / 0 / +1 */
    int step_btn_knob;      /* リピート中のノブ (0..6) */
    double step_btn_next;

    /* scratch audio */
    float dryL[MAX_FRAMES], dryR[MAX_FRAMES];
    float rowL[FXM_N_ROWS][MAX_FRAMES], rowR[FXM_N_ROWS][MAX_FRAMES];
    float tmpL[MAX_FRAMES], tmpR[MAX_FRAMES];
    float primeL[MAX_FRAMES], primeR[MAX_FRAMES];   /* 非アクティブ履歴系FXの給餌用 */
} fxm_t;

/* ------------------------------------------------------------------ */
static void logf_host(fxm_t *m, const char *fmt, ...) {
    if (!m->host || !m->host->log) return;
    char buf[256];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    m->host->log(buf);
}

static double now_samples(fxm_t *m) { return m->clk.samples_now; }
static double ms_to_samples(fxm_t *m, double ms) { return ms * 0.001 * m->sr; }

/* ---- FX pool ---- */
static void pool_init(fxm_t *m) {
    for (int r = 0; r < FXM_N_ROWS; r++) m->active_fx[r] = -1;
}
static void pool_destroy_all(fxm_t *m) {
    int n = subfx_count();
    for (int r = 0; r < FXM_N_ROWS; r++)
        for (int i = 0; i < n && i < FXM_MAX_FX; i++)
            if (m->fx_pool[r][i]) {
                subfx_get(i)->destroy(m->fx_pool[r][i]);
                m->fx_pool[r][i] = 0;
            }
}

static void apply_mapped_params(fxm_t *m);
static int row_list_slot(const fxm_row_t *rw);
static seq_pattern_t *seq_current(fxm_t *m);
static float fxm_effective_bpm(fxm_t *m, int *synced);
static int seq_owns_transport(fxm_t *m);
static int effective_behaviour(fxm_t *m);
static void midi_tool_send(void *ctx, uint8_t status, uint8_t d1, uint8_t d2);
/* Punch-In Quantize の刻みを STEP 数で返す (1 STEP = 1/16)。0 = Off */
/* --- Audio > Noise Gate (v1.11.0、ユーザー仕様) ---
 * Line In の音だけにかける (Move 内部の音にはかけない)。Threshold を一番下まで回すと Off = ゲートを通さない (既定)。
 * 範囲と既定値は非表示の FX「NoiseGate」と同じ: Threshold -60.0〜0.0dB / Attack 0.1〜100ms (0.2ms) /
 * Hold 0〜500ms (100ms) / Release 1〜1000ms (16ms)。全バンク共通で settings.txt に保存する */
#define LOUD_OFS_MAX 24       /* View > Loudness Offset の範囲 (±dB) */
#define NG_THR_MAX 601
#define NG_K_MAX   200
#define NG_ATK_DEF 20      /* 0.1 * 1000^0.1 = 0.2ms */
#define NG_HOLD_DEF 40     /* 500 * 0.2 = 100ms */
#define NG_REL_DEF 80      /* 1000^0.4 = 15.8ms → 表示 16ms */
static void ng_apply(fxm_t *m) {
    const subfx_class_t *c = subfx_find("gate");
    if (!c || !m->ng_fx) return;
    c->set_param(m->ng_fx, 0, m->ng_thr_k > 0 ? (float)(m->ng_thr_k - 1) / 600.f : 0.f);
    c->set_param(m->ng_fx, 1, (float)m->ng_atk_k / (float)NG_K_MAX);
    c->set_param(m->ng_fx, 2, (float)m->ng_hold_k / (float)NG_K_MAX);
    c->set_param(m->ng_fx, 3, (float)m->ng_rel_k / (float)NG_K_MAX);
}
static void ng_format(const fxm_t *m, int which, char *buf, size_t n) {
    const subfx_class_t *c = subfx_find("gate");
    buf[0] = 0;
    if (which == 0 && m->ng_thr_k <= 0) { snprintf(buf, n, "Off"); return; }
    if (!c) return;
    float v = which == 0 ? (float)(m->ng_thr_k - 1) / 600.f
            : (float)(which == 1 ? m->ng_atk_k : which == 2 ? m->ng_hold_k : m->ng_rel_k) / (float)NG_K_MAX;
    c->format_value(m->ng_fx, which, v, buf, (int)n);
}

/* --- System Settings の保存 ---
 * <module_dir>/settings.txt に 1 行 1 項目で書く (バンクの外。どのバンクでも共通)。
 * 数が少なく、起動時に 1 度読むだけなので、素直なテキストにしている。 */
static void sys_settings_path(const fxm_t *m, char *buf, size_t n) {
    snprintf(buf, n, "%s/settings.txt", m->module_dir);
}
static void sys_settings_save(const fxm_t *m) {
    char path[600];
    sys_settings_path(m, path, sizeof(path));
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "seq_mode %d\n", m->seq_mode_direct);
    fprintf(f, "punch_quantize %d\n", m->punch_quantize);
    fprintf(f, "clock_delay %d\n", m->clock_delay_ms);
    fprintf(f, "clock_out %d\n", m->clock_out_user);
    fprintf(f, "line_in %d\n", m->line_in_user);
    fprintf(f, "auto_slew %d\n", m->slew_k);
    fprintf(f, "bpm_auto %d\n", m->bpm_auto);
    fprintf(f, "view_mode %d\n", m->view_mode);
    fprintf(f, "refresh_ms %d\n", m->refresh_ms);
    fprintf(f, "loud_offset %d\n", m->view.ld_offset);
    fprintf(f, "ng_thresh %d\nng_attack %d\nng_hold %d\nng_release %d\n", m->ng_thr_k, m->ng_atk_k, m->ng_hold_k, m->ng_rel_k);   /* Noise Gate (Line In)。`bank` より前 */
    /* ↑ bpm_auto = v1.11.0: BPM の int / auto を覚える (ユーザー仕様。既定は auto) */
    /* 今のバンク (v1.10.0)。`bank <root>/<name>`。名前は空白を含みうるので行末までが値。
     * **必ず最後に書く**: v1.9.51 までの読み込みは「語 + 整数」の組が崩れた所で読むのをやめるので、
     * 旧版へ戻したときに、この行より前の項目は今までどおり読める */
    if (m->bank_root == FXM_BANK_FACTORY || m->bank_root == FXM_BANK_USER)
        fprintf(f, "bank %s/%s\n", fxm_bank_root_name(m->bank_root), m->bank_name);
    fclose(f);
}
/* settings.txt の `bank` の値を読む ("" = 記録なし)。起動時、パッチを読む前に 1 度だけ呼ぶ */
static void sys_settings_read_bank(const fxm_t *m, char *out, size_t n) {
    out[0] = 0;
    char path[600];
    sys_settings_path(m, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "bank ", 5)) continue;
        size_t L = strlen(line);
        while (L > 5 && (line[L - 1] == '\n' || line[L - 1] == '\r')) line[--L] = 0;
        snprintf(out, n, "%s", line + 5);
    }
    fclose(f);
}
static void sys_settings_load(fxm_t *m) {
    char path[600];
    sys_settings_path(m, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256], key[64]; int val;
    /* 1 行 1 項目 (v1.10.0 で行単位の読み込みに。`bank` の行は値が整数でないので sys_settings_read_bank が読む) */
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "bank ", 5)) continue;
        if (sscanf(line, "%63s %d", key, &val) != 2) continue;
        if (!strcmp(key, "seq_mode"))            m->seq_mode_direct = val ? 1 : 0;
        else if (!strcmp(key, "punch_quantize")) m->punch_quantize = (val < 0) ? 0 : (val > 5 ? 5 : val);
        else if (!strcmp(key, "clock_delay"))    m->clock_delay_ms = (val < -100) ? -100 : (val > 100 ? 100 : val);
        else if (!strcmp(key, "clock_out"))      m->clock_out_user = val ? 1 : 0;
        else if (!strcmp(key, "line_in"))        m->line_in_user = val ? 1 : 0;
        else if (!strcmp(key, "auto_slew"))      m->slew_k = (val < 0) ? 0 : (val > 200 ? 200 : val);
        else if (!strcmp(key, "bpm_auto"))       m->bpm_auto = val ? 1 : 0;
        else if (!strcmp(key, "loud_offset"))    m->view.ld_offset = (val < -LOUD_OFS_MAX) ? -LOUD_OFS_MAX : (val > LOUD_OFS_MAX ? LOUD_OFS_MAX : val);
        else if (!strcmp(key, "refresh_ms"))     m->refresh_ms = (val >= 40) ? 40 : 20;
        else if (!strcmp(key, "view_mode"))      m->view_mode = (val < 0) ? 0 : (val >= VIEW_N_MODES ? VIEW_N_MODES - 1 : val);
        else if (!strcmp(key, "ng_thresh"))      m->ng_thr_k = (val < 0) ? 0 : (val > NG_THR_MAX ? NG_THR_MAX : val);
        else if (!strcmp(key, "ng_attack"))      m->ng_atk_k = (val < 0) ? 0 : (val > NG_K_MAX ? NG_K_MAX : val);
        else if (!strcmp(key, "ng_hold"))        m->ng_hold_k = (val < 0) ? 0 : (val > NG_K_MAX ? NG_K_MAX : val);
        else if (!strcmp(key, "ng_release"))     m->ng_rel_k = (val < 0) ? 0 : (val > NG_K_MAX ? NG_K_MAX : val);
    }
    fclose(f);
}

/* --- MIDI Clock Out (v1.9.27) ---
 * Move 本体の MIDI Clock Out が有効 (Settings.json の "midiClockMode": "output") のときは、Freaky Tweaker は
 * クロックを送らない。両方が同じ外部ポートへ F8 を送ると、外部機器が 2 倍の tick を数えてテンポが 2 倍になる
 * (ユーザーの実機で Digitakt / TR-909)。Schwung の chain (chain_midi.c) も同じファイルを 1 秒ごとに読んでいる。
 * 読めない・キーが無い・値が分からないときは「出していない」とみなす (= 従来どおり送る)。 */
#ifndef FXM_MOVE_SETTINGS_JSON
#define FXM_MOVE_SETTINGS_JSON "/data/UserData/settings/Settings.json"
#endif
static char g_move_settings_path[400] = FXM_MOVE_SETTINGS_JSON;
static int read_move_clock_output(void) {
    FILE *f = fopen(g_move_settings_path, "r");
    if (!f) return 0;
    char buf[16384];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    const char *p = strstr(buf, "\"midiClockMode\"");
    if (!p) return 0;
    p = strchr(p + 15, ':');
    if (!p) return 0;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != '"') return 0;
    return strncmp(p + 1, "output\"", 7) == 0;
}
static void update_follow(fxm_t *m);
static void clock_out_update(fxm_t *m) {
    m->clock_out = (m->clock_out_req && m->clock_out_user && !m->move_clock_out) ? 1 : 0;
    update_follow(m);
}
/* UI スレッド (get_param) から呼ぶ。1 秒に 1 回だけ読む */
static void poll_move_clock_output(fxm_t *m, int force) {
    double now = m->clk.samples_now;
    if (!force && now - m->move_clock_checked < (double)m->sr && now >= m->move_clock_checked) return;
    m->move_clock_checked = now;
    int v = read_move_clock_output();
    if (v != m->move_clock_out) { m->move_clock_out = v; clock_out_update(m); }
}

/* ゲート型 FX (Sampler / Dub Siren など) を一度 OFF にして、
 * 次のブロックで ON に戻す = 立ち上がりを作り直す。
 * 連打を 1 発ずつ鳴らすために使う。 */
static void retrigger_gate_fx(fxm_t *m) {
    for (int r = 0; r < FXM_N_ROWS; r++) {
        int idx = m->active_fx[r];
        if (idx < 0) continue;
        const subfx_class_t *c = subfx_get(idx);
        void *fx = m->fx_pool[r][idx];
        if (fx && c->set_gate) c->set_gate(fx, 0);
    }
}

static int punch_q_steps(const fxm_t *m) {
    static const int N[6] = { 0, 1, 2, 4, 8, 16 };
    int i = m->punch_quantize;
    if (i < 0) i = 0;
    if (i > 5) i = 5;
    return N[i];
}
static int seq_mode_step_rec(const fxm_t *m);
static int seq_mode_punch_rec(const fxm_t *m);
static int allow_manual_punch(const fxm_t *m);
static int allow_pad_step_input(const fxm_t *m);
static int allow_step_pad_input(const fxm_t *m);
static int allow_seq_edit(const fxm_t *m);
static fxm_patch_t *edit_target(fxm_t *m);
static int edit_target_index(fxm_t *m);
static void prepare_sequence_pool(fxm_t *m, int seq_index);

/* 指定行のFXインスタンスを必要に応じて確保する。
 * 【重要】オーディオスレッドから呼んではいけない。 */
static void *pool_ensure(fxm_t *m, int row, int idx) {
    if (row < 0 || row >= FXM_N_ROWS) return 0;
    if (idx < 0 || idx >= FXM_MAX_FX || idx >= subfx_count()) return 0;
    if (!m->fx_pool[row][idx]) {
        const subfx_class_t *c = subfx_get(idx);
        m->fx_pool[row][idx] = c->create(m->sr);
        if (m->fx_pool[row][idx] && c->set_history)
            c->set_history(m->fx_pool[row][idx], &m->rowHist[row]);
        /* MIDI Tool の出口は確保した瞬間に渡す
         * (apply_mapped_params を待つと、最初の set_gate が送出前に来る) */
        if (m->fx_pool[row][idx] && c->set_midi_out)
            c->set_midi_out(m->fx_pool[row][idx], midi_tool_send, m);
    }
    return m->fx_pool[row][idx];
}

/* そのパッチが必要とするFXインスタンスが確保済みか (オーディオスレッド判定用) */
static int patch_pool_ready(const fxm_t *m, const fxm_patch_t *p) {
    for (int r = 0; r < FXM_N_ROWS; r++) {
        int idx = subfx_index_of(p->rows[r].fx_id);
        if (idx >= 0 && idx < FXM_MAX_FX && !m->fx_pool[r][idx]) return 0;
    }
    return 1;
}

/* パッチが使うFXを事前に確保しておく (切替要求時に呼ぶ) */
static void prepare_patch_pool(fxm_t *m, const fxm_patch_t *p) {
    for (int r = 0; r < FXM_N_ROWS; r++) {
        int idx = subfx_index_of(p->rows[r].fx_id);
        if (idx >= 0) pool_ensure(m, r, idx);
    }
}

/* key に一致するパラメータのスロット番号を返す (-1 = 無し) */
static int row_slot_by_key(const fxm_t *m, int row, const char *key) {
    int idx = m->active_fx[row];
    if (idx < 0) return -1;
    const subfx_class_t *c = subfx_get(idx);
    for (int p = 0; p < c->n_params && p < SFX_MAX_PARAMS; p++)
        if (strcmp(c->params[p].key, key) == 0) return p;
    return -1;
}
/* 行の出力ゲイン。
 *   sendタイプFX  … "return" (Return Level, 0..1)
 *   insertタイプFX … "out_gain" (0..2 = -inf..+6dB, norm0.5で0dB)
 * FX未アサインの row0(素の原音)のみ slot0 を音量として使う。 */
static int row_return_slot(const fxm_t *m, int row) {
    if (row == 0 && m->active_fx[0] < 0) return 0;
    int s = row_slot_by_key(m, row, "return");
    if (s >= 0) return s;
    return row_slot_by_key(m, row, "out_gain");
}
/* 行の入力ゲイン。send: "send" / insert: "in_gain" */
static int row_send_slot(const fxm_t *m, int row) {
    if (row == 0 && m->active_fx[0] < 0) return -1;
    int s = row_slot_by_key(m, row, "send");
    if (s >= 0) return s;
    return row_slot_by_key(m, row, "in_gain");
}
/* out_gain は 0..2 倍 (+6dBまで)、return は 0..1 倍 */
static int row_return_is_gain(const fxm_t *m, int row) {
    return row_slot_by_key(m, row, "out_gain") >= 0;
}

/* insertタイプのFXか = 直前の行にインサートする。
 * 判定は out_gain の有無で行う。in_gain で判定していたv0.21では、
 * in_gain を持たない Delay/Reverb/Shimmer (Insert) が send扱いになり、
 * ミュート時にバイパスされず無音になっていた。 */
/* OSC カテゴリ (原音に足すだけ) は insert と同じ位置に入る */
static int row_is_osc(const fxm_t *m, int row) {
    if (m->active_fx[row] < 0) return 0;
    int cat = subfx_get(m->active_fx[row])->category;
    /* MIDI Tool も「原音を通し、(何も) 足さない」ので OSC と同じ経路に乗せる */
    return cat == SFX_CAT_OSC || cat == SFX_CAT_MIDI;
}
static int row_is_insert(const fxm_t *m, int row) {
    if (m->active_fx[row] < 0) return 0;
    if (row_is_osc(m, row)) return 1;
    if (subfx_get(m->active_fx[row])->force_insert) return 1;   /* 3Band EQ (v1.9.32) */
    return row_slot_by_key(m, row, "out_gain") >= 0;
}

/* 行が「存在する」か。FX未アサイン行は無いものとして扱う。
 * ただし row0 はFXが無くても原音のソースとして存在する。 */
static int row_present(const fxm_t *m, int row) {
    return (m->active_fx[row] >= 0) || (row == 0);
}

/* 行へのFXアサイン: 全パラメータのエンドポイント値をFXデフォルトでシード。
 * volume も含むため、アサイン直後から音が出る。 */
static void assign_fx_to_row(fxm_t *m, int row, int fxsel_idx) {
    /* 編集対象のパッチに対して行う。work 固定にすると、
     * シーケンス走行中に「表示していたパッチと違うパッチ」が書き換わる。 */
    fxm_row_t *rw = &edit_target(m)->rows[row];
    if (fxsel_idx == 0) {
        /* None: FX を外すときは範囲も消す。
         * 残しておくとパッドにグラデーションが出続けて、
         * FXが無いのに範囲があるように見えてしまう。 */
        rw->fx_id[0] = 0;
        rw->start_pos = -1;
        rw->end_pos = -1;
        /* v1.9.10: 行の設定も初期値へ戻す。残すと次に入れた FX が前の FX の Amt Curve / FX Focus を
         * 引き継いでいた。row0 は FX が無いと start_val[0] を原音の音量として使うので 100% に戻す
         * (戻さないと、消した FX の 1 番目のパラメータの値が音量になっていた) */
        rw->amt_curve = 0.f;
        rw->fx_focus = 0.5f;
        if (row == 0) { rw->start_val[0] = 1.f; rw->end_val[0] = 1.f; }
        return;
    }
    const subfx_class_t *c = subfx_get(fxsel_idx - 1);
    if (!c) return;
    int changed = strcmp(rw->fx_id, c->id) != 0;
    snprintf(rw->fx_id, FXM_FX_ID_LEN, "%s", c->id);
    pool_ensure(m, row, fxsel_idx - 1);
    /* 範囲が未設定なら左端〜右端を自動で割り当てる。
     * 既に設定済みならその範囲を引き継ぎ、FXだけ差し替える。 */
    if (rw->start_pos < 0 || rw->end_pos <= rw->start_pos) {
        rw->start_pos = 0;
        rw->end_pos = 7;
    }
    if (changed) {
        for (int p = 0; p < c->n_params && p < SFX_MAX_PARAMS; p++) {
            rw->start_val[p] = c->params[p].def_norm;
            rw->end_val[p]   = c->params[p].def_norm;
        }
        /* FXが「ロード時にこうあってほしい」開始/終了値を持っていれば適用する。
         * これでロードしてノブを回すだけで、そのFXらしい効果が得られる。 */
        if (c->load_preset) {
            for (const sfx_load_preset_t *lp = c->load_preset; lp->key; lp++) {
                for (int p = 0; p < c->n_params && p < SFX_MAX_PARAMS; p++) {
                    if (strcmp(c->params[p].key, lp->key) != 0) continue;
                    rw->start_val[p] = lp->start;
                    rw->end_val[p]   = lp->end;
                    break;
                }
            }
        }
    }
}

static void mark_modified(fxm_t *m);
static void apply_mapped_params(fxm_t *m);

/* パラメータ p のロード時初期値 (開始/終了) を返す。
 * load_preset に指定があればそれ、無ければ def_norm。 */
static void param_defaults(const subfx_class_t *c, int p, float *start, float *end) {
    *start = c->params[p].def_norm;
    *end   = c->params[p].def_norm;
    if (c->load_preset) {
        for (const sfx_load_preset_t *lp = c->load_preset; lp->key; lp++) {
            if (strcmp(c->params[p].key, lp->key) == 0) { *start = lp->start; *end = lp->end; break; }
        }
    }
    /* Common はモーフィングしないので、開始値だけを採用して両端に置く
     * (load_preset が start≠end で書かれていても start を使う = 自動変換) */
    if (c->params[p].common) *end = *start;
}

/* Delete を押しながらノブをタッチ: そのパラメータの「編集中の端点」を初期値へ戻す。
 * 開始/終了それぞれ別の初期値を持つ (load_preset) ので、編集している側だけ戻す。 */
/* Delete + FX Amount (K8) で、このパターンの Amount オートメーションを消す。
 * 【重要】押す順序は問わない。「Delete → K8 タッチ」でも
 * 「K8 タッチ → Delete」でも同じになるよう、両方の入口からここを呼ぶ。
 *
 * (ノブ位置を 0 へ戻すほうは Delete 単独で発動する。下の CC_DELETE を参照) */
static void delete_with_amount_knob(fxm_t *m, int knob) {
    /* オートメーションを消す (編集できる状態のときだけ)。v1.9.42: そのノブ (4..7) の記録だけ */
    if (allow_seq_edit(m)) {
        seq_pattern_t *p = seq_current(m);
        for (int i = 0; i < SEQ_STEPS; i++) { *seq_lane(&p->steps[i], knob) = SEQ_AMOUNT_NONE; p->steps[i].lock[knob - 4] = SEQ_AMOUNT_NONE; }
        m->amt_rec = 0;
        m->seq_dirty = 1;
        seq_store_save(&m->seq);
        m->seq_dirty = 0;
    }
    m->leds_dirty = 1;
}

/* ---- Common 画面の並び (v1.9.9) ----
 *   1 番目 = Amt Curve … 全 FX (FX Amount → パラメータの変化カーブ。行の設定)
 *   2 番目 = FX Focus  … OSC / MIDI Tool 以外 (行の設定)
 *   以降   = FX 自身の Common パラメータ (param_visible で見えるものだけ、登録順)
 * ノブ (0 起点) が何を指すかを返す。表示・ノブ操作・Delete での初期化・一覧表示が
 * すべてこの関数を通るので、並びを変えるときはここだけ直せばよい。
 * 戻り値: CT_CURVE / CT_FOCUS / パラメータ番号 (>= 0) / CT_NONE */
#define CT_NONE  (-1)
#define CT_CURVE (-2)
#define CT_FOCUS (-3)
static int common_has_focus(const subfx_class_t *c) {
    return c && c->category != SFX_CAT_OSC && c->category != SFX_CAT_MIDI && !c->no_focus;
}
/* v1.9.32: curve_last の FX (3Band EQ) は Amt Curve を最後に置く (ユーザー指示。Q を内部パラメータにしたら先頭へ戻す) */
static int common_target(const subfx_class_t *c, void *fxi, int knob) {
    if (!c || knob < 0) return CT_NONE;
    int k = 0;
    if (!c->curve_last) {
        if (knob == k) return CT_CURVE;
        k++;
    }
    if (common_has_focus(c)) { if (knob == k) return CT_FOCUS; k++; }
    for (int p = 0; p < c->n_params && p < SFX_MAX_PARAMS; p++) {
        if (!c->params[p].common) continue;
        if (c->param_visible && fxi && !c->param_visible(fxi, p)) continue;
        if (knob == k) return p;
        k++;
    }
    if (c->curve_last && knob == k) return CT_CURVE;
    return CT_NONE;
}

/* Delete + K1〜7 で、そのノブに割り当てられたパラメータを初期値へ戻す。
 * Morph 画面 (edit_row) と Common 画面 (common_row) の両方で使える。
 * ノブ番号は「その画面に表示されている順」なので、実際のパラメータ番号へ引き直す。 */
static void reset_param_to_default(fxm_t *m, int knob) {
    if (knob < 0 || knob >= 7) return;
    int common = (m->common_row >= 0);
    int row = common ? m->common_row : m->edit_row;
    if (row < 0) return;
    fxm_patch_t *pt = edit_target(m);
    fxm_row_t *rw = &pt->rows[row];
    const subfx_class_t *c = subfx_find(rw->fx_id);
    if (!c) return;

    if (common) {
        int t = common_target(c, m->fx_pool[row][subfx_index_of(rw->fx_id)], knob);
        if (t == CT_CURVE) {
            rw->amt_curve = 0.f;               /* リニアへ戻す */
            mark_modified(m);
            if (pt == &m->work) apply_mapped_params(m);
            m->leds_dirty = 1;
            return;
        }
        if (t == CT_FOCUS) {
            rw->fx_focus = 0.5f;               /* Flat へ戻す */
            mark_modified(m);
            m->leds_dirty = 1;
            return;
        }
        if (t >= 0) {
            float sv, ev;
            param_defaults(c, t, &sv, &ev);
            rw->start_val[t] = sv;
            rw->end_val[t] = sv;               /* Common は単一値 */
            mark_modified(m);
            if (pt == &m->work) apply_mapped_params(m);
            m->leds_dirty = 1;
            return;
        }
        return;
    }

    /* Morph 画面: Common を除いた並び順 */
    int nth = 0;
    for (int p = 0; p < c->n_params; p++) {
        if (c->params[p].common) continue;
        if (c->param_visible && m->fx_pool[row][subfx_index_of(rw->fx_id)] &&
            !c->param_visible(m->fx_pool[row][subfx_index_of(rw->fx_id)], p)) continue;
        if (nth == knob) {
            float sv, ev;
            param_defaults(c, p, &sv, &ev);
            if (m->edit_endpoint == 0) rw->start_val[p] = sv;
            else                       rw->end_val[p] = ev;
            mark_modified(m);
            if (pt == &m->work) apply_mapped_params(m);
            m->leds_dirty = 1;
            return;
        }
        nth++;
    }
}

/* 現在のworkパッチをエンジンに反映 (FX選択 + tail reset) */
/* 現在パッチに「Wet が原音と無相関な FX」(has_tail / Send) があるか。
 * バイパスのフェードカーブ選択に使う (無相関なら等パワー、そうでなければ線形)。 */
static void update_fade_curve(fxm_t *m) {
    m->fade_equal_power = 0;
    for (int r = 0; r < FXM_N_ROWS; r++) {
        int idx = subfx_index_of(m->work.rows[r].fx_id);
        if (idx < 0) continue;
        const subfx_class_t *c = subfx_get(idx);
        int is_send = 0;
        for (int p = 0; p < c->n_params; p++) if (strcmp(c->params[p].key, "send") == 0) { is_send = 1; break; }
        /* 履歴系 (Roll / BeatRepeat / Reverse / TapeStop / Warp) も、出力は
         * 「過去の音の切り貼り」で原音と無相関なので等パワーにする。
         * 線形だと解除の中間で約 3dB 凹み、プツッと聞こえる。 */
        if (c->has_tail || is_send || c->keeps_history) { m->fade_equal_power = 1; return; }
    }
}

static void engine_apply_patch(fxm_t *m) {
    update_fade_curve(m);
    for (int r = 0; r < FXM_N_ROWS; r++) {
        int idx = subfx_index_of(m->work.rows[r].fx_id);

        /* インスタンス未確保なら未アサイン扱い。ここでは確保しない
         * (パッチ切替の swap は オーディオスレッドで走るため) */
        if (idx >= 0 && idx < FXM_MAX_FX && m->fx_pool[r][idx]) {
            m->active_fx[r] = idx;
            /* 履歴系FX(TapeStop/Roll/BeatRepeat)はバッファを消さない。
             * 消すと切替直後に過去の音が無くなり効果がかからない。 */
            if (!subfx_get(idx)->keeps_history)
                subfx_get(idx)->reset(m->fx_pool[r][idx]);
        } else {
            m->active_fx[r] = -1;
        }
    }
    m->leds_dirty = 1;
}

/* 新しく編集されたパッチに色を割り当てる。
 * v1.9.0: 色相の乱数をやめ、**編集済みの他パッチの色と被らない色**を選ぶ。
 * 比べるのは「パッドに実際に出る色」(最近傍のパレット色) どうしで、
 * どの既存色からも一番遠いものを取る (詳細は palette_rgb.c の fxm_pick_distinct_color)。
 * 未編集のパッチは白で表示されるので比較対象に入れない。
 * 保存するのは選んだパレット色の RGB。ユーザーが後から R/G/B を変えるのは従来どおり。 */
static void randomize_patch_color(fxm_t *m, fxm_patch_t *p) {
    uint8_t used[FXM_N_PATCHES]; int n = 0;
    for (int i = 0; i < FXM_N_PATCHES; i++) {
        /* cur_patch の最新の内容は work にある */
        const fxm_patch_t *q = (i == m->cur_patch) ? &m->work : &m->store.patches[i];
        if (q == p || !q->modified) continue;
        used[n++] = fxm_rgb_to_palette(q->col_r, q->col_g, q->col_b);
    }
    uint8_t c = fxm_pick_distinct_color(used, n, &m->color_seed);
    p->col_r = fxm_palette_rgb[c][0];
    p->col_g = fxm_palette_rgb[c][1];
    p->col_b = fxm_palette_rgb[c][2];
}

static void mark_modified(fxm_t *m) {
    fxm_patch_t *p = edit_target(m);
    /* **初めて編集されたときだけ**色を割り当てる。
     * 毎回変えると、ユーザーが自分で決めた色を上書きしてしまう。 */
    if (!p->modified) randomize_patch_color(m, p);
    p->modified = 1;
    p->used = 1;
    m->dirty = 1;
    /* 編集したパッチに保存の印 (v1.10.0)。走行中は「鳴っているパッチ (cur_patch)」と「編集しているパッチ」が別になりうるが、
     * save_now はカレントパッチにしか印を付けない。印だけ付けておき、書くのは今までどおり save_now の後のアイドル時 */
    int ti = edit_target_index(m);
    if (ti >= 0 && ti < FXM_N_PATCHES) m->save_dirty[ti] = 1;
    /* 自動保存 (ユーザー指定 2026-12-04): どの編集も、最後の操作から SAVE_IDLE_MS (1.5 秒) 後に書く。
     * 以前は、保存を要求するのは Morph 編集の解除や FX の確定など一部の操作だけで、Common の編集などは
     * 次のきっかけ (パッチ / バンクの切り替え、終了) まで書かれなかった。書くのは今までどおり UI スレッドで 1 回に 1 ファイル */
    m->save_pending = 1;
    m->save_req_time = now_samples(m);
}

/* 作業中の内容をストアへ確定する。
 * 【重要】シーケンス走行中は「鳴っているパッチ(work)」と
 * 「編集しているパッチ(sel_patch)」が別になりうる。編集対象は
 * store.patches[] を直接触っているので、work の書き戻しで
 * それを潰さないよう cur_patch のぶんだけを書く。 */
/* work をストアへ確定する。
 * 【重要】edit_target() が別パッチ(store側)を指しているときに
 * work をそこへ書くと、編集内容を取り違える。work は常に
 * cur_patch のものなので、書き戻し先も cur_patch に固定する。 */
static void store_writeback(fxm_t *m) {
    if (m->cur_patch < 0 || m->cur_patch >= FXM_N_PATCHES) return;
    m->store.patches[m->cur_patch] = m->work;
    m->store.patches[m->cur_patch].used = 1;
}
/* 保存要求。**ここではファイルに書かない。**
 * on_midi はパッド操作をオーディオスレッド上で受け取るため、その場で
 * fopen/fprintf/fclose (同期 I/O、約10KB) を行うとオーディオが 1 ブロック
 * 欠落し「プツッ」と鳴る。FX の有無や Behaviour に関係なく、パッドを
 * 離すたびに鳴っていた原因はこれ。
 * 実際の書き込みは UI スレッドの status 取得時 (save_pending_flush) で行う。 */
static void save_now(fxm_t *m) {
    store_writeback(m);
    m->dirty = 1;
    m->save_pending = 1;
    if (m->cur_patch >= 0 && m->cur_patch < FXM_N_PATCHES) m->save_dirty[m->cur_patch] = 1;
    m->save_req_time = now_samples(m);   /* 操作のたびに延期 (アイドルになってから書く) */
}
/* UI スレッド (get_param "status") から呼ぶ。オーディオスレッドでは呼ばない。
 *
 * 【重要】status はパッド操作の直後に必ず取られる (ui.js が lastPoll=0 で即時化する)。
 * ここで即座に書き込むと、シムの実装によっては get_param がオーディオと排他になり、
 * パッド操作のたびに約 34ms のドロップアウトが起きる (実機録音で確認: 波形が 34.4ms 先へ飛ぶ)。
 * そのため「最後の保存要求から 1.5 秒以上、操作が無い」ときだけ書く。 */
static int smp_import_for_save(fxm_t *m, int p);
static void save_pending_flush(fxm_t *m) {
    if (!m->save_pending) return;
    if (m->smp_remap_req || m->save_phase) return;     /* サンプルの取り込み / 別のバンクへの Save の途中 (オーディオスレッド待ち) */
    double now = now_samples(m);
    if (now - m->save_req_time < ms_to_samples(m, SAVE_IDLE_MS)) return;
    store_writeback(m);
    /* 【なぜ同期で書くか】
     * pthread は glibc 2.34 のシンボルを要求して Move で dlopen に失敗した。
     * fork も、オーディオを扱うプロセスでは音声デバイスやリングバッファのハンドルが
     * 子に複製されて危険なので使わない。
     * 代わりに「1 回の呼び出しで 1 パッチだけ書く」ことで、1 回あたりの I/O を
     * 32分の1 (約 300 バイト) に抑える。書き込みは UI スレッド (status) から。 */
    int wrote = 0;
    for (int i = 0; i < FXM_N_PATCHES && !wrote; i++) {
        if (!m->save_dirty[i]) continue;
        /* Phase 5: 選び直したサンプルが user/ のものなら、先にバンクへ取り込む。取り込んだら書き込みは次の回 (参照が bank/ に替わってから) */
        if (smp_import_for_save(m, i)) return;
        fxm_store_save_one(&m->store, i);
        m->save_dirty[i] = 0;
        wrote = 1;
    }
    if (!wrote) { m->save_pending = 0; m->dirty = 0; }
}

/* オーディオスレッドから呼ぶ切替。
 * メモリ確保もファイルI/Oも行わない。準備できていない場合は何もしない
 * (次のブロック以降、MIDIスレッド側の事前確保が済んでから切り替わる)。 */
static void request_patch_switch_rt(fxm_t *m, int new_patch) {
    if (new_patch == m->cur_patch || new_patch < 0 || new_patch >= FXM_N_PATCHES) return;
    if (!patch_pool_ready(m, &m->store.patches[new_patch])) {
        /* まだFXを確保していない。UIスレッド側で確保してもらう */
        m->seq_pending_prepare = new_patch;
        return;
    }
    store_writeback(m);
    m->pending_patch = new_patch;
    if (!m->patch_active && m->bypass >= 0.999f) {
        m->cur_patch = new_patch;
        m->pending_patch = -1;
        m->work = m->store.patches[m->cur_patch];
        engine_apply_patch(m);
        apply_mapped_params(m);
        m->sw_state = SW_IDLE;
        m->fade = 1.f;
    } else {
        m->sw_state = SW_FADE_OUT;
    }
    m->leds_dirty = 1;
}

static void request_patch_switch(fxm_t *m, int new_patch) {
    if (new_patch == m->cur_patch || new_patch < 0 || new_patch >= FXM_N_PATCHES) return;
    /* 書き戻しだけ行い、ファイル I/O は UI スレッドに任せる (save_pending)。
     * 以前はここで同期書き込みしていて、切替の反応を鈍らせていた。 */
    store_writeback(m);
    if (m->dirty) { m->save_pending = 1; m->save_req_time = now_samples(m); }
    /* 切替先が使うFXをここで確保しておく (swapはオーディオスレッド) */
    prepare_patch_pool(m, &m->store.patches[new_patch]);
    m->pending_patch = new_patch;
    /* 素通し中(bypass)は出力が原音なので、フェードせず即座に差し替える。
     * 待ち時間ぶんトリガーが遅れるのを防ぐ。 */
    if (!m->patch_active && m->bypass >= 0.999f) {
        m->cur_patch = new_patch;
        m->pending_patch = -1;
        m->work = m->store.patches[m->cur_patch];
        engine_apply_patch(m);
        apply_mapped_params(m);     /* トリガーを即座に反映 */
        m->sw_state = SW_IDLE;
        m->fade = 1.f;
    } else {
        m->sw_state = SW_FADE_OUT;
    }
    m->leds_dirty = 1;
    /* 編集系の状態は解除 */
    m->edit_row = -1; m->common_row = -1;
    m->fxsel_row = -1;
    m->range_row = -1;
}

/* ---- knob relative decode ---- */
static int decode_rel(int v) {
    if (v == 0) return 0;
    return (v < 64) ? v : v - 128;
}
/* ノブの加速。
 * Move のエンコーダは overtake モードでは「集約された累積カウント」が CC値として
 * 届く (shared/input_filter.mjs: CW=1..63 / CCW=65..127) ため、値自体が既に
 * 回転速度に比例している。その上でさらに時間ベースの加速を掛けることで、
 * ゆっくり回したときの精度と、素早く振り切るときの速さを両立させている。
 * (v0.8で一度撤去したが、加速ありの操作感が良いため v0.9 で復活。
 *  ただし刻み幅は amount_steps / param_steps を倍にすることで半分にしてある) */
static float knob_accel(fxm_t *m, int k) {
    double now = now_samples(m);
    double dt = now - m->knobs[k].last_time;
    m->knobs[k].last_time = now;
    double dt_ms = dt / m->sr * 1000.0;
    /* Shift で 1/4 の細かさ。K8 (FX Amount) は外した (v1.9.38、ユーザー指示: 使わない。Shift+K8 は将来の機能のため空けておく) */
    if (m->shift_held && k != 7) return 0.25f;

    /* 【重要】段階ではなく連続で変える (v1.8.5)。
     * 以前は 15 / 40 / 120ms を境に 6 → 3 → 1.5 → 1 と跳んでいた。
     * 境界をまたぐたびに 1 ノッチの進み方が 2 倍変わるので、
     * 一定の速さで回しているつもりでも値がブレて感じられた。
     * さらに now_samples はオーディオブロック (2.9ms) 単位でしか進まないため、
     * 速く回すと dt が 0 に張り付いて常に最大加速になっていた。
     *
     * 120ms 以上 = 1 倍、15ms 以下 = 4 倍を、対数で滑らかに繋ぐ。
     * 最大も 6 → 4 に下げて、速く回したときの行き過ぎを抑える。 */
    if (dt_ms >= 120.0) return 1.f;
    if (dt_ms <= 15.0)  return 4.f;
    double t = log(120.0 / dt_ms) / log(120.0 / 15.0);   /* 0..1 */
    return (float)(1.0 + 3.0 * t);
}

/* 刻み幅 = delta * accel / steps
 * steps=127 が v0.7 相当。既定の 254 はその半分の移動量になる。 */
static float knob_step(const fxm_t *m, int delta, float accel, int steps) {
    float st = (steps > 0) ? (float)steps : 254.f;
    return (float)delta * accel / st;
}

/* ------------------------------------------------------------------ */
/* UI: pad / button handling                                            */
/* ------------------------------------------------------------------ */

/* ---- Edit Mode: 行ごとのコピー / クリア (v1.9.10) ---- */
static int in_edit_mode(const fxm_t *m) { return !m->patch_mode && !m->session_held; }

/* 行の中身を変えたあとの共通処理 (FX Select で確定したときと同じ) */
static void row_edit_commit(fxm_t *m, int row) {
    if (m->edit_row == row) m->edit_row = -1;
    if (m->common_row == row) m->common_row = -1;
    if (edit_target(m) == &m->work) { update_fade_curve(m); engine_apply_patch(m); }
    mark_modified(m);
    save_now(m);
    m->leds_dirty = 1;
}

/* Delete + Track / 開始・終了パッド: FX Select で None を選んだのと同じ */
static void clear_row_fx(fxm_t *m, int row) {
    if (row < 0 || row >= FXM_N_ROWS) return;
    assign_fx_to_row(m, row, 0);
    row_edit_commit(m, row);
}

/* Copy: src 行の設定 (FX / 範囲 / Morph の開始・終了値 / Common / Amt Curve / FX Focus) を dst 行へ。
 * Mute はパッチに保存されない実行時の状態なのでコピーしない */
static void copy_row_fx(fxm_t *m, int src, int dst) {
    if (src < 0 || dst < 0 || src >= FXM_N_ROWS || dst >= FXM_N_ROWS || src == dst) return;
    fxm_patch_t *pt = edit_target(m);
    int idx = subfx_index_of(pt->rows[src].fx_id);
    if (idx < 0) return;                       /* FX の無い行からは何もしない */
    int8_t keep_knob = pt->rows[dst].amt_knob;   /* ノブアサインは Slot の設定なので貼り付け先のまま (v1.9.42) */
    pt->rows[dst] = pt->rows[src];
    pt->rows[dst].amt_knob = keep_knob;
    pool_ensure(m, dst, idx);
    row_edit_commit(m, dst);
}

/* Copy + Track / パッドでの行コピーの受け付け。コピー元を決めたら 0、貼り付けたら 1 */
static int copy_row_gesture(fxm_t *m, int row, int may_be_source) {
    if (m->copy_row_src >= 0 && m->copy_row_src != row) {
        copy_row_fx(m, m->copy_row_src, row);
        m->copy_row_src = -1;
        m->copy_src_slot = -1;
        m->copy_src_row = -1;
        return 1;
    }
    if (may_be_source && subfx_index_of(edit_target(m)->rows[row].fx_id) >= 0)
        m->copy_row_src = row;
    return 0;
}

static void handle_pad_press(fxm_t *m, int note) {
    int row, col;
    if (!fxm_note_to_rowcol(note, &row, &col)) return;

    /* --- Step押下中のパッド = そのステップにパッチを仕込む (方式1) --- */
    if (m->step_gate_src >= 0 && allow_step_pad_input(m)) {
        int p = row * 8 + col;
        seq_pattern_t *pat = seq_current(m);
        int src = m->step_gate_src;
        if (pat->steps[src].patch == p) {
            seq_clear_gate(pat, src);      /* 同じパッチをもう一度 → クリア */
        } else {
            seq_set_gate(pat, src, src, p);
            prepare_patch_pool(m, &m->store.patches[p]);
        }
        m->step_acted[src] = 1;
        m->seq_dirty = 1;
        m->leds_dirty = 1;
        return;
    }

    /* --- Shift + パッド = Knob Assign 画面 (v1.9.42、ユーザー指定) ---
     * Patch Mode と、Session を押している間だけ (Edit Mode のパッドはモーフの位置なのでパッチ番号にならない)。
     * FX の ON/OFF は変えない。開いている間に Shift + 別のパッドで対象のパッチを切り替える */
    if (m->shift_held && (m->session_held || m->patch_mode)) {
        int p = row * 8 + col;
        if (p >= 0 && p < FXM_N_PATCHES) {
            if (m->session_held) m->session_used_as_modifier = 1;
            store_writeback(m);
            m->ka_patch = p;
            m->sys_menu = 0; m->looper_settings = 0; m->list_open = 0;
            m->leds_dirty = 1;
        }
        return;
    }

    /* Knob Assign を開いたまま Shift なしでパッドを押した = 画面を閉じて通常の動作 (v1.9.43、ユーザー指定 1-B) */
    if (m->ka_patch >= 0) { m->ka_patch = -1; m->leds_dirty = 1; }

    {
        /* 押下中のパッチを覚えておく (Session の有無に関わらず)。
         * 「パッド押しっぱなし + STEP」の打ち込みと、色編集で使う。 */
        int held = row * 8 + col;
        if (held >= 0 && held < FXM_N_PATCHES) { m->held_pad = held; m->pad_step_head = -1; }
    }

    /* --- パッチ選択: Session&Noteホールド、またはパッチモード中 --- */
    if (m->session_held || m->patch_mode) {
        m->session_used_as_modifier = 1;
        int p = row * 8 + col;

        /* DELETE + パッド → そのパッチを初期状態に戻す */
        if (m->delete_held) {
            store_writeback(m);
            fxm_patch_init(&m->store.patches[p]);
            if (p == m->cur_patch) {
                m->work = m->store.patches[p];
                engine_apply_patch(m);
            }
            m->dirty = 1;
            /* 【v1.10.0 で修正】消したパッチそのものに保存の印を付ける。save_now はカレントパッチにしか印を付けないので、
             * カレント以外を消してもファイルが書かれず、バンクを読み直すと消したはずのパッチが戻っていた (実機報告) */
            m->save_dirty[p] = 1;
            save_now(m);
            m->leds_dirty = 1;
            return;
        }

        /* COPY + パッド1回目 = コピー元、2回目 = 貼り付け先 */
        if (m->copy_held) {
            if (m->copy_src_patch < 0) {
                m->copy_src_patch = p;
            } else if (p != m->copy_src_patch) {
                store_writeback(m);
                fxm_patch_t src = m->store.patches[m->copy_src_patch];
                src.used = 1;
                src.modified = 1;
                m->store.patches[p] = src;
                if (p == m->cur_patch) {
                    m->work = m->store.patches[p];
                    prepare_patch_pool(m, &m->work);
                    engine_apply_patch(m);
                }
                m->dirty = 1;
                m->save_dirty[p] = 1;      /* 貼り付け先に保存の印 (v1.10.0 で修正。上の Delete + パッドと同じ理由) */
                save_now(m);
                m->copy_src_patch = -1;
                m->leds_dirty = 1;
            }
            return;
        }
        m->held_pad = p;                /* 押下中: エンコーダ2〜4で色編集 */
        m->pad_step_head = -1;          /* パッド+STEP 打ち込みの先頭をリセット */

        /* 押下中スタックへ積む (同じパッドの重複は積まない) */
        int dup = 0;
        for (int i = 0; i < m->pad_stack_n; i++) if (m->pad_stack[i] == p) dup = 1;
        if (!dup && m->pad_stack_n < 8) m->pad_stack[m->pad_stack_n++] = p;
        m->held_pad = p;                /* 押下中: エンコーダ2〜4で色編集 */
        m->pad_step_head = -1;          /* パッド+STEP 打ち込みの先頭をリセット */

        /* シーケンス走行中はそのパッチを編集対象としても固定する。
         * 音はパンチインで鳴りつつ、画面と編集はこのパッチに留まる。 */
        m->sel_patch = seq_owns_transport(m) ? p : -1;
        m->view_patch = p;        /* 手動で選んだパッチを表示・編集の対象にする */
    m->seq_pending_prepare = -1;

        if (!allow_manual_punch(m)) {
            /* 走行中の Rec=OFF / Step Rec では、パッドは「パッチ選択」だけ。
             *   Rec=OFF  … 再生・確認の画面。押しても FX は有効化しない
             *   Step Rec … ステップ入力専用
             * Session の押下有無に関わらず同じ扱いにする。 */
            request_patch_switch(m, p);
            m->view_patch = p;
            m->leds_dirty = 1;
            return;
        }
        if (effective_behaviour(m) == 1) {
            /* PUNCH IN: 押している間だけ有効。
             * Punch-In Quantize が ON で走行中なら、次の 1/16 まで待ってから効かせる。 */
            /* Step Rec 中は手動パンチイン自体ができないので、キューも積まない */
            if (m->punch_quantize && m->seq_running && allow_manual_punch(m)) {
                /* ON のキューを積む。OFF が待っていても ON で上書きする
                 * (連打しても毎回鳴るように)。 */
                m->punch_q_want = 1;
                m->punch_q_patch = p;
                m->punch_q_off_next = 0;
            } else {
                request_patch_switch(m, p);
                m->patch_active = 1;
            }
        } else if (p == m->cur_patch && m->patch_active && m->pad_stack_n == 1) {
            /* TOGGLE: 選択中のパッチをもう一度押すと解除 → 素通し */
            m->patch_active = 0;
            m->toggle_user_on = 0;
        } else {
            request_patch_switch(m, p);
            m->patch_active = 1;
            /* TOGGLE でユーザーが ON にした = 走行中の空ステップでも保つ */
            if (effective_behaviour(m) != 1) m->toggle_user_on = 1;
        }
        m->leds_dirty = 1;
        return;
    }

    /* --- 範囲設定: 行のトラックボタン(1..4 = row0..3)ホールド + パッド --- */
    int gesture_row = -1;
    for (int t = 0; t < 4; t++)
        if (m->track_held[t]) gesture_row = t;

    if (gesture_row >= 0) {
        m->track_used_as_modifier[gesture_row] = 1;
        if (m->range_row != gesture_row) {
            m->range_row = gesture_row;
            m->range_start_tmp = -1;
        }
        if (m->range_start_tmp < 0) {
            if (col <= 6) m->range_start_tmp = col;  /* 一番右は開始位置に不可 */
        } else if (col > m->range_start_tmp) {
            fxm_row_t *rw = &edit_target(m)->rows[gesture_row];
            int had_range = (rw->start_pos >= 0);
            rw->start_pos = (int8_t)m->range_start_tmp;
            rw->end_pos = (int8_t)col;
            if (!had_range) {
                /* 新規範囲: endpoint値を現在のstart値からコピーして連続性を保つ */
                for (int s = 0; s < FXM_N_SLOTS; s++)
                    rw->end_val[s] = rw->start_val[s];
            }
            m->range_row = -1;
            m->range_start_tmp = -1;
            mark_modified(m);
            m->leds_dirty = 1;
        }
        return;
    }

    /* --- FX選択画面の表示中は編集モードへ遷移させない ---
     * (画面表示と内部状態がずれるのを防ぐ) */
    if (m->fxsel_row >= 0) return;

    /* --- エンドポイント編集トグル: 通常のパッド押下 --- */
    fxm_row_t *rw = &edit_target(m)->rows[row];
    /* Copy + (別の行の) どのパッドでも = 行ごと貼り付け (コピー元は Track か開始・終了パッドで選ぶ) */
    if (m->copy_held && m->copy_row_src >= 0 && m->copy_row_src != row) {
        copy_row_gesture(m, row, 0);
        return;
    }
    if (rw->start_pos < 0 || rw->end_pos <= rw->start_pos) return;
    int endpoint = -1;
    if (col == rw->start_pos) endpoint = 0;
    else if (col == rw->end_pos) endpoint = 1;
    if (endpoint < 0) return;

    /* Delete + 開始・終了パッド = その行の FX をクリア (v1.9.10) */
    if (m->delete_held) {
        clear_row_fx(m, row);
        return;
    }

    /* COPY + 開始/終了パッド: 1回目でコピー元、2回目で貼り付け。
     * 開始→終了 / 終了→開始 のどちらも可能。 */
    if (m->copy_held) {
        if (m->copy_src_slot < 0 || m->copy_src_row != row) {
            /* 開始・終了パッド = 値コピー (同じ行の反対側) と、行コピー (別の行) のコピー元を兼ねる */
            m->copy_src_slot = endpoint;
            m->copy_src_row = row;
            m->copy_row_src = row;
        } else if (m->copy_src_row == row && m->copy_src_slot != endpoint) {
            const float *src = (m->copy_src_slot == 0) ? rw->start_val : rw->end_val;
            float *dst = (endpoint == 0) ? rw->start_val : rw->end_val;
            for (int i = 0; i < FXM_N_SLOTS; i++) dst[i] = src[i];
            mark_modified(m);
            save_now(m);
            m->copy_src_slot = -1;
            m->copy_src_row = -1;
            m->copy_row_src = -1;
        }
        return;
    }

    m->leds_dirty = 1;
    if (m->edit_row == row && m->edit_endpoint == endpoint) {
        /* 編集解除 → 自動保存 */
        m->edit_row = -1;
        save_now(m);
    } else {
        m->edit_row = row;
        m->edit_endpoint = endpoint;
    }
    m->leds_dirty = 1;
}

/* ステップボタン (CC16-31)。
 *   Shift + Step        … シーケンス切替 (1周モード中でなければ即時)
 *   Undo  + Step        … そのシーケンスを1周だけ鳴らして元へ戻る
 *   DELETE + Step       … そのステップのゲートを消す
 *   Step 単押し         … 押したまま次のStepでゲート伸長、離すと確定
 *   Step + パッチパッド … そのステップにそのパッチを仕込む (handle_pad_press側)
 */
/* ヘルプのスクロール位置を動かす (下限/上限で止める) */
static void help_scroll_by(fxm_t *m, int delta) {
    m->help_scroll += delta;
    if (m->help_scroll < 0) m->help_scroll = 0;
    if (m->help_scroll > m->help_max_scroll) m->help_scroll = m->help_max_scroll;
    m->leds_dirty = 1;
}

/* 指定パターンをステップ1から一時再生する (Audition) */
static void audition_start(fxm_t *m, int step) {
    m->seq_index = step;
    m->seq_oneshot = -1;
    prepare_sequence_pool(m, step);
    m->step_audition = step;
    m->seq_running = 1;
    m->seq_step = 0;          /* 必ずステップ1から */
    m->seq_phase = 0.0;
    m->seq_pos = 0.0;
    m->seq_have_beat = 0;
    m->prev_seq_step = -1;    /* ステップ0のゲート先頭を確実に拾う */
    m->leds_dirty = 1;
}

static void handle_step_cc(fxm_t *m, int step, int value) {
    if (step < 0 || step >= SEQ_STEPS) return;

    if (value > 0) {
        m->step_held[step] = 1;
        m->step_acted[step] = 0;   /* このホールド中に何かしたか */
        m->step_press_at[step] = now_samples(m);

        /* --- Copy 押下中 (走行中 & Rec) = ステップ単位のコピー ---
         * 1回目に押した STEP がコピー元、2回目がコピー先。
         * ゲート長 (len) もそのまま複製する。 */
        if (m->copy_held && m->seq_running && allow_seq_edit(m)) {
            seq_pattern_t *p = seq_current(m);
            if (m->copy_src_step < 0) {
                m->copy_src_step = step;          /* コピー元を覚える */
            } else if (m->copy_src_step != step) {
                int src = m->copy_src_step;
                /* ゲートの頭を探す (途中を掴んでも1本まるごとコピーする) */
                int head = seq_gate_head_of(p, src);
                if (head >= 0 && p->steps[head].patch >= 0) {
                    int len = p->steps[head].len > 0 ? p->steps[head].len : 1;
                    int to = step + len - 1;
                    if (to > SEQ_STEPS - 1) to = SEQ_STEPS - 1;
                    int16_t lk[4]; memcpy(lk, p->steps[head].lock, sizeof lk);
                    seq_set_gate(p, step, to, p->steps[head].patch);
                    memcpy(p->steps[step].lock, lk, sizeof lk);   /* v1.9.49: ゲートのロックも一緒に */
                    prepare_patch_pool(m, &m->store.patches[p->steps[head].patch]);
                    m->seq_dirty = 1;
                    m->leds_dirty = 1;
                }
                m->copy_src_step = -1;
            }
            m->step_acted[step] = 1;
            return;
        }

        if (m->shift_held) {
            /* Shift + STEP = パターン切替。
             * Seq Mode が Standard なら走行中は「今のパターンが 1 周してから」、
             * Direct Jump なら即時 (走行位置は保つ)。停止中はどちらも即時。 */
            m->amt_rec = 0;        /* パターンが変わるので記録表示はリセット */
            prepare_sequence_pool(m, step);
            if (m->seq_running && !m->seq_mode_direct) {
                m->seq_switch_pending = step;
            } else {
                m->seq_index = step;
                m->seq_oneshot = -1;
                m->seq_switch_pending = -1;
            }
            m->step_acted[step] = 1;
            m->leds_dirty = 1;
            return;
        }
        if (m->undo_held) {
            /* 1周だけ再生。切り替えのタイミングは Seq Mode に従う (v1.4.3)。
             *   Standard    … 今のパターンを最後まで鳴らしてから
             *   Direct Jump … 走行位置を保ったまま即時
             * 以前は設定に関わらず常に Standard の挙動だった。 */
            prepare_sequence_pool(m, step);
            if (m->seq_running && !m->seq_mode_direct) {
                m->seq_oneshot_pending = step;
            } else {
                m->seq_oneshot_return = m->seq_index;   /* 1 巡したらここへ戻る */
                m->seq_oneshot = step;
                m->seq_oneshot_pending = -1;
            }
            m->step_acted[step] = 1;
            m->leds_dirty = 1;
            return;
        }
        if (m->delete_held) {
            if (allow_seq_edit(m)) {
                seq_clear_gate(seq_current(m), step);
                m->seq_dirty = 1;
                m->leds_dirty = 1;
            } else {
                /* v1.13.2 (ユーザー指定): Rec が消えている間 (STEP = Sequence の選択) は、その番号の Sequence を丸ごと空にする。
                 * ゲートもオートメーションもロックも消す。確認なしで即座に消し、すぐ保存する。再生中の Sequence でも消せる (再生は続く) */
                seq_pattern_t *p = &m->seq.pat[step];
                for (int i = 0; i < SEQ_STEPS; i++) {
                    seq_clear_gate(p, i);
                    seq_step_clear_amt(&p->steps[i]);
                    seq_step_clear_lock(&p->steps[i]);
                }
                if (step == m->seq_index || step == m->seq_oneshot) m->amt_rec = 0;
                m->leds_dirty = 1;
                seq_store_save(&m->seq);
                m->seq_dirty = 0;
            }
            m->step_acted[step] = 1;   /* 離したときの単発削除も抑止する */
            return;
        }

        /* --- パッド押しっぱなし + STEP = そのステップにパッチを仕込む ---
         * (「STEP 押しっぱなし + パッド」の逆順。どちらでも打ち込めるようにする)
         * 最初に押した STEP が先頭になり、続けて別の STEP を押すと
         * 先頭からそこまでゲートを伸ばす。
         * 【重要】Audition より先に判定する。後ろに置くと、停止中 & Punch-In では
         * STEP が試聴に消費されて打ち込めない。 */
        /* この STEP を「押さえている先頭」として記録しておく。
         * 方式1 (この後パッドを押す) と、方式1/3 のゲート伸ばしで使う。 */
        if (m->step_gate_src < 0) m->step_gate_src = step;

        /* 方式2/3 の書き込み。
         * 【重要】その STEP に既にゲートがある状態では、方式3 (パッドを離して選択) の
         * 経路へ入らない。入ると「同じパッチの単発 → クリア」が働き、
         * ゲート頭を押さえて伸ばそうとした瞬間に消えてしまう。
         * 既にあるゲートは下の step_gate_src 経路 (伸ばし) に任せる。 */
        int on_existing_gate = seq_current(m)->steps[step].patch >= 0;
        if ((m->held_pad >= 0 || (m->step_sel_patch >= 0 && !on_existing_gate)) &&
            allow_pad_step_input(m)) {
            seq_pattern_t *p = seq_current(m);
            int patch = (m->held_pad >= 0) ? m->held_pad : m->step_sel_patch;
            /* ゲートを伸ばせるのは「パッドを押しっぱなしのまま STEP を続けて押す」
             * ときだけ (方式2)。方式3 (パッドを離して選択) では、STEP を押すたびに
             * 単発として書き込む。
             * (以前は方式3 でも pad_step_head が残り、STEP1 → STEP9 と押すと
             *  1..9 のゲートが入ってしまった) */
            /* 先に押さえている STEP があれば、そこから伸ばす (方式1/3 共通)。
             * この分岐は下の step_gate_src 経路と同じ役割なので、そちらに任せる。 */
            if (m->step_gate_src >= 0 && m->step_gate_src != step &&
                m->step_held[m->step_gate_src] &&
                seq_current(m)->steps[m->step_gate_src].patch >= 0) {
                seq_pattern_t *pp = seq_current(m);
                seq_set_gate(pp, m->step_gate_src, step, pp->steps[m->step_gate_src].patch);
                m->step_acted[m->step_gate_src] = 1;
                m->step_acted[step] = 1;
                m->seq_dirty = 1;
                m->leds_dirty = 1;
                return;
            }
            /* ゲートを伸ばせるのは方式2 (パッドを押しっぱなし) のときだけ。
             * 方式3 は STEP を押すたびに単発になる。 */
            /* Punch-In Rec 中はリアルタイム記録が優先なので、方式2 の
             * ゲート伸ばしは行わない (パッドを押しっぱなしにするのが通常操作のため)。 */
            int can_extend = (m->held_pad >= 0) && !m->punch_rec;
            if (can_extend && m->pad_step_head >= 0 && m->pad_step_head != step) {
                seq_set_gate(p, m->pad_step_head, step, patch);   /* 先頭からここまで伸ばす */
                m->step_acted[m->pad_step_head] = 1;
            } else if (p->steps[step].patch == patch && p->steps[step].len == 1 &&
                       (!can_extend || m->pad_step_head < 0)) {
                seq_clear_gate(p, step);      /* 同じパッチの単発をもう一度 → クリア */
            } else {
                seq_set_gate(p, step, step, patch);
                if (can_extend) m->pad_step_head = step;   /* 方式2 のみ先頭として記憶 */
            }
            m->step_acted[step] = 1;
            m->seq_dirty = 1;
            m->leds_dirty = 1;
            /* 方式3 の選択は書き込んだ時点で解除する。
             * 残しておくと、次に「STEP を押してからパッド」(方式1) をしたときに
             * こちらの経路が横取りしてしまう。
             * 続けて別の STEP へ置きたいときは、もう一度パッドをタップする。 */
            if (m->held_pad < 0) m->step_sel_patch = -1;
            prepare_patch_pool(m, &m->store.patches[patch]);
            return;
        }


        /* --- Audition: STEP を押している間だけそのステップから再生する ---
         * 停止中で Rec が消えているときは「シーケンスの確認」の状態なので、
         * Behaviour に関わらず試聴できるようにする (v0.94)。
         * 以前は Punch-In のときだけだったため、Rec 必須化と重なって使えなくなった。 */
        if ((!m->seq_running && !allow_seq_edit(m)) || m->step_audition >= 0) {
            /* Copy 押下中: 1回目=コピー元、2回目=コピー先 */
            if (m->copy_held) {
                if (m->copy_src_step < 0) {
                    m->copy_src_step = step;
                } else if (m->copy_src_step != step) {
                    m->seq.pat[step] = m->seq.pat[m->copy_src_step];
                    prepare_sequence_pool(m, step);
                    m->seq_dirty = 1;
                    m->copy_src_step = -1;
                    m->leds_dirty = 1;
                }
                m->step_acted[step] = 1;
                return;
            }

            /* 押下スタックへ積み、最後に押したものを先頭から鳴らす */
            int dup = 0;
            for (int i = 0; i < m->aud_stack_n; i++) if (m->aud_stack[i] == step) dup = 1;
            if (!dup && m->aud_stack_n < 8) m->aud_stack[m->aud_stack_n++] = step;
            if (m->step_audition < 0) m->audition_return = m->cur_patch;
            audition_start(m, step);
            m->step_acted[step] = 1;
            return;
        }

        /* --- Step Rec (走行中 & Rec ON) / 停止中 & Rec OFF = ゲート編集 ---
         * 先に押さえているStepがあれば、そこから今のStepまで伸ばす。 */
        if (m->step_gate_src >= 0 && m->step_gate_src != step && allow_seq_edit(m)) {
            seq_pattern_t *p = seq_current(m);
            int src = m->step_gate_src;
            if (p->steps[src].patch >= 0) {
                seq_set_gate(p, src, step, p->steps[src].patch);
                m->step_acted[src] = 1;
                m->step_acted[step] = 1;
                m->seq_dirty = 1;
                m->leds_dirty = 1;
            }
        } else {
            m->step_gate_src = step;
        }
        return;
    }

    /* --- 離した --- */

    /* Audition の離し */
    if (m->step_audition >= 0) {
        int found = -1;
        for (int i = 0; i < m->aud_stack_n; i++) if (m->aud_stack[i] == step) found = i;
        if (found >= 0) {
            for (int i = found; i < m->aud_stack_n - 1; i++) m->aud_stack[i] = m->aud_stack[i + 1];
            m->aud_stack_n--;
        }
        if (m->aud_stack_n > 0) {
            /* まだ押さえているSTEPがある → それを先頭から再生し直す */
            audition_start(m, m->aud_stack[m->aud_stack_n - 1]);
        } else {
            /* 全部離した → 停止し、Audition前のパッチへ戻す。
             * Punch-In なので有効化はせず素通しのまま。 */
            m->step_audition = -1;
            m->seq_running = 0;
            m->patch_active = 0;
            m->seq_have_beat = 0;
            if (m->audition_return >= 0 && m->audition_return != m->cur_patch)
                request_patch_switch(m, m->audition_return);
            m->audition_return = -1;
            m->leds_dirty = 1;
        }
    }


    /* 方式2 (パッド押しっぱなし + STEP) の起点は、その STEP を離した時点で終わり。
     * パッドを押したままでも、次の STEP は新しい単発として書く
     * (以前は最初の STEP からずっと伸ばされ続けた)。
     * pad_step_head は方式2 だけが使うので、他の入力には影響しない。 */
    if (m->pad_step_head == step) m->pad_step_head = -1;

    /* 何もせずに離した場合は、そのステップのトリガーを削除する
     * (走行中の Rec=OFF では削除させない) */
    /* v1.9.48 (ユーザー指定): 押してから 200ms 以上経って離したときは消さない (押さえて試聴しただけ)。
     * 200ms より短く離したときは従来どおり削除する */
    int short_tap = (now_samples(m) - m->step_press_at[step]) < ms_to_samples(m, 200.0);
    if (m->step_held[step] && !m->step_acted[step] && short_tap && allow_seq_edit(m)) {
        seq_pattern_t *p = seq_current(m);
        if (p->steps[step].patch >= 0) {
            seq_clear_gate(p, step);
            m->seq_dirty = 1;
            m->leds_dirty = 1;
        }
        /* v1.9.46 (ユーザー指定): この「STEP を削除する操作」で、そのステップのノブの記録 (パラメータロック /
         * オートメーション) も消す。ゲートの無いステップに記録だけがあるときも同じ操作で消せる */
        if (seq_step_has_amt(&p->steps[step])) {
            seq_step_clear_amt(&p->steps[step]);
            m->seq_dirty = 1;
            m->leds_dirty = 1;
        }
    }
    m->step_held[step] = 0;
    if (m->step_gate_src == step) {
        int any = 0;
        for (int i = 0; i < SEQ_STEPS; i++) if (m->step_held[i]) { m->step_gate_src = i; any = 1; break; }
        if (!any) m->step_gate_src = -1;
    }
    if (m->seq_dirty) {
        seq_store_save(&m->seq);
        m->seq_dirty = 0;
    }
}

static void handle_track_cc(fxm_t *m, int track, int value) {
    double now = now_samples(m);
    if (value > 0) { /* press */
        m->track_held[track] = 1;
        m->track_press_time[track] = now;
        m->track_used_as_modifier[track] = 0;
        m->track_longpress_done[track] = 0;

        /* Shift + Track = Common パラメータの編集画面 (トグル)。
         * Common はモーフィングしない単一値なので、Start/End のある EDIT とは別画面。 */
        if (m->shift_held && m->fxsel_row < 0) {
            m->common_row = (m->common_row == track) ? -1 : track;
            m->edit_row = -1;
            m->track_used_as_modifier[track] = 1;
            m->leds_dirty = 1;
            return;
        }
        /* Edit Mode: Copy + Track = 行ごとコピー (1 回目 = コピー元、別の行で 2 回目 = 貼り付け)、
         * Delete + Track = その行の FX をクリア。どちらもミュートの切替・長押しの FX Select はしない (v1.9.10) */
        if (in_edit_mode(m) && m->fxsel_row < 0 && (m->copy_held || m->delete_held)) {
            m->track_used_as_modifier[track] = 1;
            if (m->delete_held) clear_row_fx(m, track);
            else copy_row_gesture(m, track, 1);
            m->leds_dirty = 1;
            return;
        }
        /* 通常の Track 操作で Common 画面は閉じる */
        if (m->common_row >= 0) { m->common_row = -1; m->leds_dirty = 1; }

        /* FX選択モード中に同じトラックを押す → 確定 */
        if (m->fxsel_row >= 0 && m->fxsel_row == track) {
            assign_fx_to_row(m, m->fxsel_row, m->fxsel_idx);
            if (edit_target(m) == &m->work) update_fade_curve(m);
            /* 鳴っているパッチを編集していたときだけエンジンへ反映する。
             * 別パッチを編集中に呼ぶと、鳴っている音のFXが差し替わってしまう。 */
            if (edit_target(m) == &m->work) engine_apply_patch(m);
            m->fxsel_row = -1;
            m->leds_dirty = 1;
            mark_modified(m);
            save_now(m);
            m->track_used_as_modifier[track] = 1;
        }
    } else { /* release */
        m->track_held[track] = 0;
        if (m->range_row == track) { m->range_row = -1; m->range_start_tmp = -1; }

        if (!m->track_used_as_modifier[track] && !m->track_longpress_done[track]) {
            /* 短押し = ミュートトグル。
             * 1秒以上の長押しは押している最中にFX選択へ入る(fxm_check_longpress)
             * ため、ここには来ない。 */
            m->row_mute[track] = !m->row_mute[track];
        }
    }
}

/* 毎ブロック呼ぶ: トラックボタンの長押し(1秒)でFX選択モードに入る */
static void fxm_check_longpress(fxm_t *m) {
    double now = now_samples(m);
    double thresh = ms_to_samples(m, TRACK_LONGPRESS_MS);

    /* メインエンコーダ長押し → 内部BPM(int) と オートBPM(auto) を切り替える。
     * 押している最中に判定するので、離した時のタップテンポとは競合しない
     * (jog_longpress_done を見てタップを抑止する)。 */
    if (m->jog_click_held && !m->jog_longpress_done && !m->jog_click_turned && m->fxsel_row < 0) {
        if (now - m->jog_down_time >= ms_to_samples(m, JOG_LONGPRESS_MS)) {
            m->jog_longpress_done = 1;
            m->bpm_auto = !m->bpm_auto;
            m->bank_rec_dirty = 1;      /* settings.txt へ (書くのは UI スレッドの bank_pending_flush) */
            m->leds_dirty = 1;
        }
    }

    for (int t = 0; t < 4; t++) {
        if (!m->track_held[t]) continue;
        if (m->track_used_as_modifier[t] || m->track_longpress_done[t]) continue;
        if (now - m->track_press_time[t] < thresh) continue;
        m->track_longpress_done[t] = 1;
        /* 編集モード中の長押しは、まず編集を解除する(状態の取り違えを防ぐ) */
        if (m->edit_row >= 0) {
            m->edit_row = -1;
            m->leds_dirty = 1;
            save_now(m);
        }
        m->fxsel_row = t;
        int cur = subfx_index_of(edit_target(m)->rows[t].fx_id);
        m->fxsel_idx = cur < 0 ? 0 : cur + 1;
        m->leds_dirty = 1;      /* パッド表示も通常表示へ切り替える */
    }
}

/* Morph Param Edit 画面でノブ (0 起点) が指すスロット。無ければ -1。
 * EDIT 画面は Common を除いて並べるので、K(n) = n 番目の非 Common パラメータ。
 * FX 未アサインの row0 (素の原音) は音量スロット (K1) だけ。 */
static int edit_knob_slot(const fxm_t *m, int knob) {
    if (m->edit_row < 0 || knob < 0 || knob >= 7) return -1;
    int fidx = m->active_fx[m->edit_row];
    if (fidx < 0) return (m->edit_row == 0 && knob == 0) ? 0 : -1;
    const subfx_class_t *c = subfx_get(fidx);
    void *fxi = m->fx_pool[m->edit_row][fidx];
    int nth = 0;
    for (int p = 0; p < c->n_params && p < SFX_MAX_PARAMS; p++) {
        if (c->params[p].common) continue;
        if (c->param_visible && fxi && !c->param_visible(fxi, p)) continue;
        if (nth == knob) return p;
        nth++;
    }
    return -1;
}

static void handle_knob_delta(fxm_t *m, int knob, int delta, float acc);

/* ---- ノブアサイン (v1.9.42) ----
 * FX Amount はノブ K5〜K8 ごとの値 (kamt)。各 Slot (行) はパッチのアサインで選んだノブの値を使う。
 * ノブが画面の項目 (Morph / Common のパラメータ、System Settings、ヘルプのスクロール、Knob Assign の K1〜K4 など) に
 * 使われているときは、そちらを優先する (ユーザー決定)。 */
static float row_amt(const fxm_t *m, const fxm_row_t *rw) {
    int k = fxm_row_knob(rw) - 4;
    if (m->pv_step >= 0 && m->pv_lanes[k] >= 0) return (float)m->pv_lanes[k] / 1000.f;   /* 停止中の試聴はロック値で (v1.9.47) */
    if (m->pv_step < 0 && m->lk_act[k] >= 0) return (float)m->lk_act[k] / 1000.f;       /* 再生中のゲートのロック (v1.9.49) */
    return m->kamt[k];
}
/* Automation Slew (v1.9.43): 段 k (0..200) → 1 ステップに対する割合 (0〜4.0 = 0〜400%)。0 付近が細かい 2 乗カーブ */
static double slew_ratio(int k) { double n = (double)k / 200.0; return 4.0 * n * n; }
static void slew_format(int k, char *buf, int len) {
    double pct = slew_ratio(k) * 100.0;
    if (k == 0) snprintf(buf, (size_t)len, "0%%");
    else if (pct < 10.0) snprintf(buf, (size_t)len, "%.1f%%", pct);
    else snprintf(buf, (size_t)len, "%.0f%%", pct);
}
/* パッチが使っているノブ (bit k-4 = ノブ k)。どのパッチでも 1 つは必ず使う (4 Slot のどれかが指す) */
static int knob_used_mask(const fxm_patch_t *p) {
    int mask = 0;
    for (int r = 0; r < FXM_N_ROWS; r++) mask |= 1 << (fxm_row_knob(&p->rows[r]) - 4);
    return mask;
}
/* いまの画面がノブ k (0..7) を自分の項目に使っているか */
static int knob_screen_owns(const fxm_t *m, int k) {
    if (m->help_open) return k < 7;                      /* K1〜K7 = スクロール */
    /* System Settings はジョグだけで操作する (v1.10.0 Phase 2)。ノブは使わない = FX Amount のノブはそのまま効く */
    if (m->looper_settings) return k <= 2;               /* K1〜K3 */
    if (m->ka_patch >= 0) return k <= 3;                 /* K1〜K4 = Slot1〜4 のアサイン */
    if (k >= 7) return 0;
    if (m->common_row >= 0) {
        int fidx = m->active_fx[m->common_row];
        if (fidx < 0) return 0;
        const subfx_class_t *c = subfx_get(fidx);
        return common_target(c, m->fx_pool[m->common_row][fidx], k) != CT_NONE;
    }
    if (m->edit_row >= 0) return edit_knob_slot(m, k) >= 0;
    return 0;
}
/* ノブ k (0..7) を回すと FX Amount が動くか: 今のパッチがそのノブを使っていて、画面がそのノブを使っていない */
static int knob_is_amount(const fxm_t *m, int k) {
    if (k < 4 || k > 7) return 0;
    if (!(knob_used_mask(&m->work) & (1 << (k - 4)))) return 0;
    return !knob_screen_owns(m, k);
}
static int amount_knob_mask(const fxm_t *m) {
    int mask = 0;
    for (int k = 4; k < 8; k++) if (knob_is_amount(m, k)) mask |= 1 << (k - 4);
    return mask;
}
/* パラメータロック (v1.9.46、ユーザー指定): Rec ON (Punch-In Rec ではない) で STEP を押さえている間、FX Amount のノブは
 * 押さえている STEP の記録 (オートメーションと同じデータ) を書き換える。鳴っているノブの値は変えない (Elektron 方式)。
 * 走行中でも停止中でもよい */
static int plock_first_step(const fxm_t *m) {
    if (!m->seq_rec || m->punch_rec) return -1;
    for (int i = 0; i < SEQ_STEPS; i++) if (m->step_held[i]) return i;
    return -1;
}
/* 画面・LED に出す FX Amount: パラメータロック中は、押さえている先頭の STEP の記録 (無ければ今の値) */
static float amt_display(fxm_t *m, int k) {
    int f = plock_first_step(m);
    if (f >= 0) {
        /* v1.9.49: ロックはゲートの頭にある。押さえている STEP のゲートの頭のロック (無ければ今のノブの値) */
        seq_pattern_t *p = seq_current(m);
        int h = seq_gate_head_of(p, f);
        if (h >= 0 && p->steps[h].lock[k - 4] >= 0) return (float)p->steps[h].lock[k - 4] / 1000.f;
        return m->kamt[k - 4];
    }
    /* 再生中のゲートのロック / 停止中の試聴: 鳴っている値を出す */
    if (m->pv_step >= 0 && m->pv_lanes[k - 4] >= 0) return (float)m->pv_lanes[k - 4] / 1000.f;
    if (m->pv_step < 0 && m->lk_act[k - 4] >= 0) return (float)m->lk_act[k - 4] / 1000.f;
    return m->kamt[k - 4];
}

/* FX Amount ノブを回した */
static void amount_knob_turn(fxm_t *m, int k, int delta, float acc) {
    int pf = plock_first_step(m);
    if (pf >= 0) {
        /* パラメータロック: 押さえている先頭の STEP のロック (無ければ今のノブの値) から動かし、押さえている全部の STEP に書く。
         * v1.9.49 (ユーザー指定): **ロックはゲートの頭にだけ記録する**。ゲートの途中の STEP を押さえたときも、そのゲートの頭へ書く。
         * 鳴らすときはゲートの頭から最後まで同じ値を保ち、終わるとロック前の値に戻る (ゲートを伸ばせばロックも伸びる)。
         * ゲートの無い STEP には記録しない (ロックはゲートのもの) */
        seq_pattern_t *p = seq_current(m);
        float nv = sfx_clamp01(amt_display(m, k) + knob_step(m, delta, acc, m->amount_steps));
        int16_t q = (int16_t)(nv * 1000.f + 0.5f);
        for (int i = 0; i < SEQ_STEPS; i++) {
            if (!m->step_held[i]) continue;
            m->step_acted[i] = 1;
            int h = seq_gate_head_of(p, i);
            if (h >= 0) p->steps[h].lock[k - 4] = q;
        }
        m->amt_rec = 1;
        m->seq_dirty = 1;
        m->leds_dirty = 1;
        return;
    }
    float *v = &m->kamt[k - 4];
    m->slew_on[k - 4] = 0;                 /* 手で回したらオートメーションの移動は止める */
    *v = sfx_clamp01(*v + knob_step(m, delta, acc, m->amount_steps));
    if (m->touch_mask & (1 << k)) { m->cursor_knob = k; m->leds_dirty = 1; }   /* カーソルを追従させる */
    /* Sampling を押しながら回している間、そのノブ位置を走行中のステップへ記録する。
     * (Step Rec / Punch-In Rec のみ)。v1.9.42: ノブごとに記録するので、複数のノブを同時に記録できる */
    if (m->sampling_held && m->seq_running && (m->seq_rec || m->punch_rec)) {
        m->amt_rec = 1;
        seq_pattern_t *p = seq_current(m);
        int st = m->seq_step;
        if (st >= 0 && st < SEQ_STEPS) {
            *seq_lane(&p->steps[st], k) = (int16_t)(sfx_clamp01(*v) * 1000.f + 0.5f);
            m->seq_dirty = 1;
            m->leds_dirty = 1;
        }
    }
}
/* Knob Assign で編集しているパッチ (今のパッチなら work) */
static fxm_patch_t *ka_target(fxm_t *m) {
    if (m->ka_patch < 0) return 0;
    return (m->ka_patch == m->cur_patch) ? &m->work : &m->store.patches[m->ka_patch];
}
static void ka_set_knob(fxm_t *m, int slot, int knob) {
    fxm_patch_t *p = ka_target(m);
    if (!p || slot < 0 || slot >= FXM_N_ROWS) return;
    if (knob < 4) knob = 4;
    if (knob > 7) knob = 7;
    if (fxm_row_knob(&p->rows[slot]) == knob) return;
    p->rows[slot].amt_knob = (int8_t)knob;
    p->modified = 1;
    if (p == &m->work) m->store.patches[m->cur_patch].rows[slot].amt_knob = (int8_t)knob;
    /* 保存 (ファイルへは UI スレッドがアイドル時に書く。save_now と同じ仕組み) */
    m->dirty = 1;
    m->save_pending = 1;
    m->save_dirty[m->ka_patch] = 1;
    m->save_req_time = now_samples(m);
    m->leds_dirty = 1;
}

static void handle_knob_cc(fxm_t *m, int knob /*0..7*/, int value) {
    int delta = decode_rel(value);
    if (delta == 0) return;
    handle_knob_delta(m, knob, delta, knob_accel(m, knob));
}

/* ノブ 1 回ぶんの操作 (delta ノッチ、加速 acc)。
 * v1.9.9 で handle_knob_cc から切り出した。「ノブに触れて + / − ボタン」は
 * ここを delta = ±1・acc = 1 (加速なし) で呼ぶので、ノブを回したときと全く同じ経路を通る。 */

/* ---- System Settings の項目 (v1.10.0 Phase 2、SPEC §4) --------------------------------
 * 2 階層: 最上段 = カテゴリ、その下 = 項目。ジョグ回転 = 移動 / 値の変更、ジョグ押し込み = 決定 / 値編集の開始・確定、
 * Back = 1 階層戻る (最上段で閉じる)、Delete + ジョグ押し込み = その項目を既定値へ。
 * 各項目の値の動き方は v1.9.51 までのノブと同じ (sys_item_turn は旧 handle_knob_delta の System Menu の分岐そのまま)。 */
/* File 配下 (Phase 3): UI スレッドで実行する要求 / ダイアログの OK で行う動作 / 名前の入力待ちの理由 */
enum { BREQ_NONE = 0, BREQ_SCAN, BREQ_LOAD, BREQ_SAVE, BREQ_RENAME, BREQ_DELETE, BREQ_COPY_LOAD };
enum { DACT_NONE = 0, DACT_FACTORY, DACT_SAVE, DACT_RENAME, DACT_DELETE, DACT_COPY_LOAD };
enum { NAME_FOR_NONE = 0, NAME_FOR_SAVE_NEW, NAME_FOR_RENAME, NAME_FOR_FACTORY_COPY };
/* 完了メッセージ */
enum { BMSG_NONE = 0, BMSG_LOADED, BMSG_SAVED, BMSG_RENAMED, BMSG_DELETED, BMSG_SMP_ERR };
#define BANK_MSG_MS 1000.0
enum { SYS_SEQ_MODE = 0, SYS_LINE_IN, SYS_CLOCK_OUT, SYS_CLOCK_DELAY, SYS_PUNCH_Q, SYS_SLEW,
       SYS_FILE_LOAD, SYS_FILE_SAVE, SYS_FILE_RENAME, SYS_FILE_DELETE,
       SYS_NOISE_GATE,                                  /* Audio の行。押し込むと下のページへ (値は Threshold を表示するだけ) */
       SYS_NG_THR, SYS_NG_ATK, SYS_NG_HOLD, SYS_NG_REL,   /* Noise Gate のページの 4 項目 */
       SYS_VIEW_MODE, SYS_VIEW_REFRESH, SYS_VIEW_LOUD_OFS };   /* View > Mode / Refresh Rate / Loudness Offset (v1.11.0) */
#define SYS_NG_N 4
#define SYS_N_CATS 5
typedef struct { const char *name; int n; int items[4]; } sys_cat_t;
static const sys_cat_t SYS_CATS[SYS_N_CATS] = {
    { "File",      4, { SYS_FILE_LOAD, SYS_FILE_SAVE, SYS_FILE_RENAME, SYS_FILE_DELETE } },
    { "Audio",     2, { SYS_LINE_IN, SYS_NOISE_GATE } },
    { "View",      3, { SYS_VIEW_MODE, SYS_VIEW_REFRESH, SYS_VIEW_LOUD_OFS } },                  /* Audio の次 (ユーザー指定) */
    { "MIDI",      2, { SYS_CLOCK_OUT, SYS_CLOCK_DELAY } },
    { "Sequencer", 3, { SYS_SEQ_MODE, SYS_PUNCH_Q, SYS_SLEW } },
};
static const char *sys_item_name(int id) {
    switch (id) {
        case SYS_SEQ_MODE:    return "Seq Mode";
        case SYS_LINE_IN:     return "Line In";
        case SYS_CLOCK_OUT:   return "MIDI Clock Out";
        case SYS_CLOCK_DELAY: return "MIDI Clock Delay";
        case SYS_PUNCH_Q:     return "Punch-In Quantize";
        case SYS_SLEW:        return "Automation Slew";
        case SYS_FILE_LOAD:   return "Patch Bank Load";
        case SYS_FILE_SAVE:   return "Patch Bank Save";
        case SYS_FILE_RENAME: return "Patch Bank Rename";
        case SYS_FILE_DELETE: return "Patch Bank Delete";
        case SYS_NOISE_GATE:  return "Line-In Gate";   /* 名称はユーザー指定 (2026-12-06。当初は Noise Gate) */
        case SYS_NG_THR:      return "Threshold";
        case SYS_NG_ATK:      return "Attack";
        case SYS_NG_HOLD:     return "Hold";
        case SYS_NG_REL:      return "Release";
        case SYS_VIEW_MODE:   return "Mode";
        case SYS_VIEW_REFRESH: return "Refresh Rate";
        case SYS_VIEW_LOUD_OFS: return "Level Offset";   /* v1.12.0 では Loudness Offset。波形の縦にも掛かるので改名 (ユーザー指定)。settings.txt の key は loud_offset のまま */
    }
    return "";
}
/* 値を持つ項目か (File 配下の 4 つは値ではなく動作) */
static int sys_item_is_value(int id) { return (id >= SYS_SEQ_MODE && id <= SYS_SLEW) || (id >= SYS_NG_THR && id <= SYS_NG_REL) || id == SYS_VIEW_MODE || id == SYS_VIEW_REFRESH || id == SYS_VIEW_LOUD_OFS; }
static void sys_item_value(const fxm_t *m, int id, char *buf, size_t n) {
    buf[0] = 0;
    switch (id) {
        case SYS_SEQ_MODE:    snprintf(buf, n, "%s", m->seq_mode_direct ? "DirectJump" : "Standard"); break;
        case SYS_LINE_IN:     snprintf(buf, n, "%s", m->line_in_user ? "On" : "Off"); break;
        case SYS_CLOCK_OUT:   snprintf(buf, n, "%s", m->clock_out_user ? "On" : "Off"); break;
        case SYS_CLOCK_DELAY: snprintf(buf, n, "%+dms", m->clock_delay_ms); break;
        case SYS_PUNCH_Q:     snprintf(buf, n, "%s", (const char *[]){ "Off", "1/16", "1/8", "1/4", "1/2", "1bar" }
                                  [m->punch_quantize < 0 ? 0 : (m->punch_quantize > 5 ? 5 : m->punch_quantize)]); break;
        case SYS_SLEW:        slew_format(m->slew_k, buf, (int)n); break;
        case SYS_NOISE_GATE:  ng_format(m, 0, buf, n); break;      /* Audio の一覧には今の Threshold (Off / dB) を出す */
        case SYS_NG_THR: case SYS_NG_ATK: case SYS_NG_HOLD: case SYS_NG_REL: ng_format(m, id - SYS_NG_THR, buf, n); break;
        case SYS_VIEW_MODE:   snprintf(buf, n, "%s", view_mode_name(m->view_mode)); break;
        case SYS_VIEW_REFRESH: snprintf(buf, n, "%s", m->refresh_ms >= 40 ? "25fps" : "50fps"); break;
        case SYS_VIEW_LOUD_OFS: if (m->view.ld_offset == 0) snprintf(buf, n, "0dB"); else snprintf(buf, n, "%+ddB", m->view.ld_offset); break;
        default: break;
    }
}
/* いまカーソルがある項目 (最上段にいるときは -1) */
static int sys_cur_item(const fxm_t *m) {
    if (m->sys_level < 1 || m->sys_cat < 0 || m->sys_cat >= SYS_N_CATS) return -1;
    if (m->sys_sub) return SYS_NG_THR + (m->sys_sub_cur < 0 ? 0 : (m->sys_sub_cur >= SYS_NG_N ? SYS_NG_N - 1 : m->sys_sub_cur));
    const sys_cat_t *c = &SYS_CATS[m->sys_cat];
    int i = m->sys_cur[m->sys_cat];
    return (i >= 0 && i < c->n) ? c->items[i] : -1;
}
/* 値を 1 回ぶん動かす。delta = 向きと量、acc = 加速 (ノブと同じ)。値が変わったときだけ保存する */
static void sys_item_turn(fxm_t *m, int id, int delta, float acc) {
    if (id == SYS_SEQ_MODE) {
        int v = (delta > 0) ? 1 : 0;
        if (v != m->seq_mode_direct) { m->seq_mode_direct = v; sys_settings_save(m); }
    }
    else if (id == SYS_LINE_IN) {
        /* Line In: On / Off (v1.9.31) */
        int v = (delta > 0) ? 1 : 0;
        if (v != m->line_in_user) { m->line_in_user = v; sys_settings_save(m); }
    }
    else if (id == SYS_CLOCK_OUT) {
        /* MIDI Clock Out: On / Off (2 択なので 1 ノッチで切り替え) */
        int v = (delta > 0) ? 1 : 0;
        if (v != m->clock_out_user) { m->clock_out_user = v; clock_out_update(m); sys_settings_save(m); }
    }
    else if (id == SYS_CLOCK_DELAY) {
        /* MIDI Clock Delay: 1 ノッチ = 1ms。速く回したときだけ加速 (最大 4ms) */
        int n = (int)lrintf(fabsf(acc) * (float)abs(delta));
        if (n < 1) n = 1;
        int v = m->clock_delay_ms + (delta > 0 ? n : -n);
        if (v < -100) v = -100;
        if (v > 100) v = 100;
        if (v != m->clock_delay_ms) { m->clock_delay_ms = v; sys_settings_save(m); }
    }
    else if (id == SYS_PUNCH_Q) {
        int v = m->punch_quantize + (delta > 0 ? 1 : -1);
        if (v < 0) v = 0;
        if (v > 5) v = 5;
        if (v != m->punch_quantize) {
            m->punch_quantize = v;
            if (v == 0) {   /* Off にしたらキューは捨てる */
                m->punch_q_want = -1; m->punch_q_off_next = 0; m->punch_q_on = 0;
            }
            sys_settings_save(m);
        }
    }
    else if (id == SYS_SLEW) {
        /* Automation Slew: 0..200 段 (2 乗カーブで 0〜400%)。速く回したときは加速 */
        int n = (int)lrintf(fabsf(acc) * (float)abs(delta));
        if (n < 1) n = 1;
        int v = m->slew_k + (delta > 0 ? n : -n);
        if (v < 0) v = 0;
        if (v > 200) v = 200;
        if (v != m->slew_k) { m->slew_k = v; sys_settings_save(m); }
    }
    else if (id == SYS_VIEW_LOUD_OFS) {
        /* View > Loudness Offset: -24〜+24dB、1 ノッチ = 1dB (速く回したときだけ加速、最大 4dB)。Loudness の表示に足す */
        int n = (int)lrintf(fabsf(acc) * (float)abs(delta));
        if (n < 1) n = 1;
        int v = m->view.ld_offset + (delta > 0 ? n : -n);
        if (v < -LOUD_OFS_MAX) v = -LOUD_OFS_MAX;
        if (v > LOUD_OFS_MAX) v = LOUD_OFS_MAX;
        if (v != m->view.ld_offset) { m->view.ld_offset = v; sys_settings_save(m); }
    }
    else if (id == SYS_VIEW_REFRESH) {
        /* View > Refresh Rate: 25fps (40ms) / 50fps (20ms)。右 = 50fps */
        int v = (delta > 0) ? 20 : 40;
        if (v != m->refresh_ms) { m->refresh_ms = v; sys_settings_save(m); }
    }
    else if (id == SYS_VIEW_MODE) {
        /* View > Mode: 1 ノッチで 1 つ。画面での並びは A-Z 順 (FX Name / Loudness / Oscilloscope / Spectrum / Waveform)。
         * Loudness に切り替えた瞬間から Integrated を数え直す (ユーザー指定) */
        int v = view_mode_step(m->view_mode, delta);
        if (v != m->view_mode) { m->view_mode = v; if (v == VIEW_LOUDNESS) view_loud_reset(&m->view); sys_settings_save(m); }
    }
    else if (id >= SYS_NG_THR && id <= SYS_NG_REL) {
        /* Noise Gate: Threshold は 0.1dB 刻みで 601 段あるので、速く回したときの加速を 2 乗 (最大 16 段) にする。
         * ほかの 3 つは 200 段で、加速は Automation Slew と同じ (最大 4 段) */
        int *k = id == SYS_NG_THR ? &m->ng_thr_k : id == SYS_NG_ATK ? &m->ng_atk_k : id == SYS_NG_HOLD ? &m->ng_hold_k : &m->ng_rel_k;
        int kmax = id == SYS_NG_THR ? NG_THR_MAX : NG_K_MAX;
        float a = fabsf(acc); if (id == SYS_NG_THR) a *= a;
        int n = (int)lrintf(a * (float)abs(delta));
        if (n < 1) n = 1;
        int v = *k + (delta > 0 ? n : -n);
        if (v < 0) v = 0;
        if (v > kmax) v = kmax;
        if (v != *k) { *k = v; ng_apply(m); sys_settings_save(m); }
    }
    m->leds_dirty = 1;
}
/* 既定値へ戻す (Delete + ジョグ押し込み。旧 Delete + ノブタッチと同じ既定値):
 *   Seq Mode = Standard / Line In = On (v1.11.0〜) / MIDI Clock Out = On / MIDI Clock Delay = +0ms / Punch-In Quantize = Off / Automation Slew = 0% */
static void sys_item_default(fxm_t *m, int id) {
    int changed = 0;
    if (id == SYS_SEQ_MODE && m->seq_mode_direct)        { m->seq_mode_direct = 0; changed = 1; }
    else if (id == SYS_LINE_IN && !m->line_in_user)      { m->line_in_user = 1; changed = 1; }
    else if (id == SYS_CLOCK_OUT && !m->clock_out_user)  { m->clock_out_user = 1; clock_out_update(m); changed = 1; }
    else if (id == SYS_CLOCK_DELAY && m->clock_delay_ms) { m->clock_delay_ms = 0; changed = 1; }
    else if (id == SYS_PUNCH_Q && m->punch_quantize)     { m->punch_quantize = 0; m->punch_q_want = -1;
                                                           m->punch_q_off_next = 0; m->punch_q_on = 0; changed = 1; }
    else if (id == SYS_SLEW && m->slew_k)                { m->slew_k = 0; changed = 1; }
    else if (id == SYS_VIEW_MODE && m->view_mode)        { m->view_mode = VIEW_NORMAL; changed = 1; }
    else if (id == SYS_VIEW_REFRESH && m->refresh_ms != 20) { m->refresh_ms = 20; changed = 1; }
    else if (id == SYS_VIEW_LOUD_OFS && m->view.ld_offset) { m->view.ld_offset = 0; changed = 1; }
    else if (id == SYS_NG_THR && m->ng_thr_k)            { m->ng_thr_k = 0; changed = 1; }
    else if (id == SYS_NG_ATK && m->ng_atk_k != NG_ATK_DEF)   { m->ng_atk_k = NG_ATK_DEF; changed = 1; }
    else if (id == SYS_NG_HOLD && m->ng_hold_k != NG_HOLD_DEF) { m->ng_hold_k = NG_HOLD_DEF; changed = 1; }
    else if (id == SYS_NG_REL && m->ng_rel_k != NG_REL_DEF)   { m->ng_rel_k = NG_REL_DEF; changed = 1; }
    if (changed && id >= SYS_NG_THR && id <= SYS_NG_REL) ng_apply(m);
    if (changed) { sys_settings_save(m); m->leds_dirty = 1; }
}
/* ジョグ回転 */
static void sys_list_select(fxm_t *m);
static void sys_dlg_decide(fxm_t *m, int ok);
static void name_jog_turn(fxm_t *m, int delta);
static void name_cell_press(fxm_t *m, int cell);
static void name_close(fxm_t *m);
static void sys_jog_turn(fxm_t *m, int delta) {
    if (delta == 0) return;
    m->leds_dirty = 1;
    if (m->name_active && !m->dlg_type) { name_jog_turn(m, delta); return; }   /* 命名画面 */
    if (m->dlg_type) {                       /* 確認ダイアログ: 左 = Cancel / 右 = OK。通知では何もしない */
        if (m->dlg_type == 1) m->dlg_sel = delta > 0 ? 1 : 0;
        return;
    }
    if (m->sys_level == 2) {                 /* バンク一覧 */
        int v = m->sys_list_cur + delta;
        m->sys_list_cur = v < 0 ? 0 : (v >= m->sys_list_n ? (m->sys_list_n > 0 ? m->sys_list_n - 1 : 0) : v);
        return;
    }
    if (m->sys_edit) {
        /* 値の編集中: 加速はノブと同じ計算 (120ms 以上あけば 1 倍、15ms 以下で 4 倍) */
        double now = now_samples(m);
        double dt_ms = (now - m->sys_jog.last_time) / m->sr * 1000.0;
        m->sys_jog.last_time = now;
        float acc = 1.f;
        if (dt_ms <= 15.0) acc = 4.f;
        else if (dt_ms < 120.0) acc = (float)(1.0 + 3.0 * log(120.0 / dt_ms) / log(120.0 / 15.0));
        int id = sys_cur_item(m);
        if (id >= 0 && sys_item_is_value(id)) sys_item_turn(m, id, delta, acc);
        return;
    }
    if (m->sys_level == 0) {
        int v = m->sys_cat + delta;
        m->sys_cat = v < 0 ? 0 : (v >= SYS_N_CATS ? SYS_N_CATS - 1 : v);
    } else if (m->sys_sub) {                 /* Noise Gate のページ */
        int v = m->sys_sub_cur + delta;
        m->sys_sub_cur = v < 0 ? 0 : (v >= SYS_NG_N ? SYS_NG_N - 1 : v);
    } else {
        int n = SYS_CATS[m->sys_cat].n, v = m->sys_cur[m->sys_cat] + delta;
        m->sys_cur[m->sys_cat] = v < 0 ? 0 : (v >= n ? n - 1 : v);
    }
}
/* ジョグ押し込み (Delete を押しながらなら、その項目を既定値へ) */
static void sys_jog_press(fxm_t *m) {
    m->leds_dirty = 1;
    if (m->dlg_type) { sys_dlg_decide(m, m->dlg_type == 1 ? m->dlg_sel : 0); return; }
    if (m->name_active) { name_cell_press(m, m->name_cur); return; }
    if (m->sys_level == 2) { if (!m->delete_held) sys_list_select(m); return; }
    if (m->sys_level == 0) {
        if (m->delete_held) return;
        m->sys_level = 1; m->sys_sub = 0;
        return;
    }
    int id = sys_cur_item(m);
    if (id < 0) return;
    if (m->delete_held) {
        if (sys_item_is_value(id)) sys_item_default(m, id);
        return;
    }
    if (sys_item_is_value(id)) {
        m->sys_edit = !m->sys_edit;          /* 値編集の開始 / 確定 */
        m->sys_jog.last_time = -1e12;
        return;
    }
    if (id == SYS_NOISE_GATE) { m->sys_sub = 1; return; }   /* Noise Gate のページへ (カーソルは覚えている) */
    /* File 配下の 4 つ (Patch Bank Load / Save / Rename / Delete): バンク一覧 (階層 2) へ。
     * 一覧は UI スレッド (status) で作る (opendir)。それまでは空 */
    m->sys_list_kind = id;
    m->sys_list_n = 0; m->sys_list_cur = 0;
    m->sys_level = 2;
    m->bank_req = BREQ_SCAN;
}
/* Back: 値の編集中 → 編集を終える / 項目 → 最上段 / 最上段 → 閉じる */
static void sys_back(fxm_t *m) {
    m->leds_dirty = 1;
    if (m->dlg_type) { sys_dlg_decide(m, 0); return; }      /* ダイアログ: Back = Cancel / 通知を閉じる */
    if (m->name_active) { name_close(m); m->name_for = NAME_FOR_NONE; return; }   /* 命名画面: Back = キャンセル (一覧へ戻る) */
    if (m->sys_edit) { m->sys_edit = 0; return; }
    if (m->sys_sub && m->sys_level == 1) { m->sys_sub = 0; return; }   /* Noise Gate のページ → Audio の一覧 */
    if (m->sys_level > 0) { m->sys_level--; return; }
    m->sys_menu = 0;
}

static void handle_knob_delta(fxm_t *m, int knob, int delta, float acc) {
    /* Shift + K8 は何もしない (v1.9.38。以前は FX Amount を 1/4 の細かさで動かした。将来の機能のため空けておく)。
     * v1.9.42: FX Amount に使っている K5〜K7 も同じ扱い (Shift 併用で何もしない) */
    if (knob >= 4 && m->shift_held && (knob == 7 || knob_is_amount(m, knob))) return;
    /* FX Amount のノブ (今のパッチがアサインしていて、画面の項目とぶつからないもの) */
    if (knob_is_amount(m, knob)) { amount_knob_turn(m, knob, delta, acc); return; }
    /* Knob Assign 画面: K1〜K4 = Slot1〜4 のノブ (K5〜K8)。1 ノッチ = 1 つ */
    if (m->ka_patch >= 0) {
        if (knob <= 3) {
            fxm_patch_t *p = ka_target(m);
            if (p) ka_set_knob(m, knob, fxm_row_knob(&p->rows[knob]) + (delta > 0 ? 1 : -1));
        }
        return;
    }
    /* System Settings はジョグで操作する (v1.10.0 Phase 2)。ノブでは何も変えない
     * (FX Amount のノブは上で処理済み。それ以外のノブが裏の編集画面のパラメータを動かさないよう、ここで止める) */
    if (m->sys_menu) return;

    /* Sampler のファイル一覧を出している間に、一覧のノブ以外を回したら閉じる (元の画面へ) */
    if (m->list_open && knob != m->list_knob) { m->list_open = 0; m->leds_dirty = 1; }

    /* Looper Settings 画面: K1 = Loop Length / K2 = Mode / K3 = Fade */
    if (m->looper_settings) {
        float step = knob_step(m, delta, acc, m->param_steps);
        if (knob == 0)      m->looper.len_n  = sfx_clamp01(m->looper.len_n + step);
        else if (knob == 1) {
            /* Mode は 2 択なので、1 ノッチ回すたびに切り替える。
             * 連続値のまま扱うと 0.5 を跨ぐまで表示が変わらず、
             * 「すぐ変わるときと、もたつくとき」が生まれた。
             * 反映は 1 周の区切りで行う (途中で変えると拍がずれる)。
             * 再生していないときは即座でよい。 */
            float cur = m->looper.mode_dirty ? m->looper.mode_pending : m->looper.mode_n;
            float v = (delta > 0) ? 1.f : 0.f;
            (void)cur;
            if (looper_state(&m->looper) == 2) {
                m->looper.mode_pending = v;
                m->looper.mode_dirty = (looper_mode_of(v) != looper_mode_of(m->looper.mode_n));
            } else {
                m->looper.mode_n = v;
                m->looper.mode_pending = v;
                m->looper.mode_dirty = 0;
            }
        }
        else if (knob == 2) m->looper.fade_n = sfx_clamp01(m->looper.fade_n + step);
        m->leds_dirty = 1;
        return;
    }

    /* Patch Mode 画面の K1 = Looper の Mix (原音 ⇄ ループ)。
     * 録音中か録音済みのときだけ効く。ゲージもこの画面にだけ出る。
     * 【重要】他の画面へ移っても値は保つ (Looper は本体の固定機能なので、
     * パッチや画面の切り替えに影響されない)。 */
    if ((m->patch_mode || m->shift_held) && knob == 0 && looper_state(&m->looper) != 0) {
        /* 刻みは FX Amount と揃える (param_steps だと動きが速すぎた) */
        m->looper.mix = sfx_clamp01(m->looper.mix + knob_step(m, delta, acc, m->amount_steps));
        m->leds_dirty = 1;
        return;
    }

    /* パッチモード中にパッドを押しながらエンコーダ 2〜4 → パッド色編集。
     * K1 は Looper の Mix に使うので、そこを避けて 1 つ右へずらしている。 */
    if (m->patch_mode && m->held_pad >= 0 && knob >= 1 && knob <= 3) {
        fxm_patch_t *p = &m->store.patches[m->held_pad];
        if (m->held_pad == m->cur_patch) p = &m->work;
        uint8_t *ch = (knob == 1) ? &p->col_r : (knob == 2) ? &p->col_g : &p->col_b;
        int v = (int)(*ch) + delta * (m->shift_held ? 1 : 4);
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        *ch = (uint8_t)v;
        p->modified = 1;       /* 色を変えたパッチは点灯対象にする */
        m->dirty = 1;
        m->save_dirty[m->held_pad] = 1;    /* 色を変えたパッチに保存の印 (v1.10.0) */
        m->save_pending = 1;               /* 自動保存: 最後の操作から 1.5 秒後に書く */
        m->save_req_time = now_samples(m);
        m->leds_dirty = 1;
        return;
    }

    if (knob == 7) return;     /* K8 を使っていないパッチ (FX Amount は上で処理済み) */
    /* Common 編集画面: K1.. を「Common パラメータの並び順」に割り当てる。
     * Common は start_val だけを使う (end_val は無視)。 */
    if (m->common_row >= 0) {
        int fidx = m->active_fx[m->common_row];
        if (fidx < 0) return;
        const subfx_class_t *c = subfx_get(fidx);
        int t = common_target(c, m->fx_pool[m->common_row][fidx], knob);
        if (t == CT_CURVE) {
            /* Amt Curve: -1 (Exp 100) .. 0 (Lin) .. +1 (Log 100)。1 ノッチ = 表示 1 (範囲が 2 なので刻みは 1/100) */
            fxm_row_t *rw = &edit_target(m)->rows[m->common_row];
            float v = rw->amt_curve + 2.f * knob_step(m, delta, acc, m->param_steps);
            rw->amt_curve = v < -1.f ? -1.f : (v > 1.f ? 1.f : v);
            mark_modified(m);
            if (edit_target(m) == &m->work) apply_mapped_params(m);
            m->leds_dirty = 1;
            return;
        }
        if (t == CT_FOCUS) {
            fxm_row_t *rw = &edit_target(m)->rows[m->common_row];
            rw->fx_focus = sfx_clamp01(rw->fx_focus + knob_step(m, delta, acc, m->param_steps));
            mark_modified(m);
            m->leds_dirty = 1;
            return;
        }
        if (t >= 0) {                                /* t = FX の Common パラメータ */
            int p = t;
            fxm_row_t *rw = &edit_target(m)->rows[m->common_row];
            int steps = c->params[p].knob_steps > 0 ? c->params[p].knob_steps : m->param_steps;
            /* 一覧から選ぶパラメータ (Sampler の Sample) は、1 ノッチ = 1 項目にする。
             * ファイル数に関係なく刻みを固定すると、多いときは飛びすぎ、
             * 少ないときは何ノッチも回さないと進まない。 */
            void *fxi = m->fx_pool[m->common_row][fidx];
            float a = acc;
            if (c->list_count && fxi) {
                int cnt = c->list_count(fxi, p, 0);
                if (cnt > 1) { steps = cnt - 1; a = 1.f; }   /* 加速も切る (1 ノッチ = 1 項目) */
            }
            float before = rw->start_val[p];
            rw->start_val[p] = sfx_clamp01(rw->start_val[p] + knob_step(m, delta, a, steps));
            rw->end_val[p] = rw->start_val[p];
            /* 一覧から選ぶパラメータ (Sampler の Sample) を選び直した: 保存のときに user/ → bank/ の取り込みを調べる (Phase 5) */
            if (row_list_slot(rw) == p && rw->start_val[p] != before) {     /* Sample そのものを動かしたときだけ (Mode などは対象外) */
                int ti = edit_target_index(m);
                if (ti >= 0 && ti < FXM_N_PATCHES) m->smp_touched[ti] |= (unsigned char)(1 << m->common_row);
                /* 【修正】遅延保存を要求する。Common 画面の編集は、それだけでは保存を要求しない (保存されるのは Morph 編集の解除や
                 * パッチの切り替えのとき) ので、選び直しただけではいつまでも取り込まれなかった (実機報告 2026-12-04)。
                 * 最後に回してから SAVE_IDLE_MS (1.5 秒) 後に書かれる = ノブで一覧を流している間は取り込まない (SPEC §8) */
                m->save_pending = 1;
                m->save_req_time = now_samples(m);
            }
            mark_modified(m);
            if (edit_target(m) == &m->work) apply_mapped_params(m);
        }
        return;
    }
    /* ノブ1..7: 編集モード中のみエンドポイント値を操作 */
    if (m->edit_row < 0) return;
    fxm_row_t *rw = &edit_target(m)->rows[m->edit_row];
    int fidx = m->active_fx[m->edit_row];
    int slot = edit_knob_slot(m, knob);
    if (slot < 0) return;                  /* 未使用スロット */
    float *v = (m->edit_endpoint == 0) ? &rw->start_val[slot] : &rw->end_val[slot];
    /* パラメータが専用の分解能を宣言していればそれを使う */
    int steps = m->param_steps;
    float a = acc;
    if (fidx >= 0) {
        const subfx_class_t *cc = subfx_get(fidx);
        const sfx_param_desc_t *pd = &cc->params[slot];
        if (pd->knob_steps > 0) steps = pd->knob_steps;
        /* 「離散的な選択肢」を持つパラメータは 1 ノッチ = 1 段にし、加速も切る。
         * 既定の刻み (1/200) だと、Note No のように候補が 53 個しかないものでは
         * 1 ノッチが 0.2〜2.5 段ぶんになり、回す速さ (加速) で進み方が変わって
         * 「値がブレる」ように感じられた (v1.8.4)。 */
        void *fxi = m->fx_pool[m->edit_row][fidx];
        if (cc->step_count && fxi) {
            int cnt = cc->step_count(fxi, slot);
            if (cnt > 1) { steps = cnt - 1; a = 1.f; }
        }
    }
    *v = sfx_clamp01(*v + knob_step(m, delta, a, steps));
    mark_modified(m);
}

/* ---- ノブに触れて + / − (v1.9.9) ----
 * Morph Param Edit / Common Param Edit / System Settings で、触れているノブ (K1〜K7) の値を
 * 最小単位で動かす。FX Amount (K8) は対象外。
 * 「最小単位」= 画面の表示値が 1 つ変わるところまで。ノブ 1 ノッチ (加速なし) を、
 * 表示が変わるか端に着くまで繰り返す。MIDI Ch のように 1 ノッチでは表示が変わらない
 * パラメータでも、1 回押せば必ず 1 つ進む。 */
static void format_at_endpoint(fxm_t *m, const subfx_class_t *c, void *fx,
                               const fxm_row_t *rw, int endpoint, int slot,
                               char *out, int outlen);

/* 触れているノブの現在値 (内部値と表示文字列)。対象が無ければ 0 */
static int knob_value_text(fxm_t *m, int knob, float *val, char *out, int len) {
    out[0] = 0;
    if (knob < 0 || knob >= 7) return 0;
    fxm_patch_t *et = edit_target(m);
    if (m->common_row >= 0) {
        fxm_row_t *rw = &et->rows[m->common_row];
        int fidx = m->active_fx[m->common_row];
        if (fidx < 0) return 0;
        const subfx_class_t *c = subfx_get(fidx);
        void *fx = m->fx_pool[m->common_row][fidx];
        int t = common_target(c, fx, knob);
        if (t == CT_CURVE) { *val = rw->amt_curve; fxm_curve_format(rw->amt_curve, out, len); return 1; }
        if (t == CT_FOCUS) { *val = rw->fx_focus; focus_format(rw->fx_focus, out, len); return 1; }
        if (t >= 0 && fx) { *val = rw->start_val[t]; format_at_endpoint(m, c, fx, rw, 0, t, out, len); return 1; }
        return 0;
    }
    if (m->edit_row >= 0) {
        int slot = edit_knob_slot(m, knob);
        if (slot < 0) return 0;
        fxm_row_t *rw = &et->rows[m->edit_row];
        float v = (m->edit_endpoint == 0) ? rw->start_val[slot] : rw->end_val[slot];
        *val = v;
        int fidx = m->active_fx[m->edit_row];
        void *fx = (fidx >= 0) ? m->fx_pool[m->edit_row][fidx] : 0;
        if (fidx < 0 || !fx) snprintf(out, (size_t)len, "%.0f%%", v * 100.f);
        else format_at_endpoint(m, subfx_get(fidx), fx, rw, m->edit_endpoint, slot, out, len);
        return 1;
    }
    return 0;
}

/* + / − が効く画面か (ノブを回したときに handle_knob_delta がその画面の値を動かす状態か) */
static int step_btn_allowed(const fxm_t *m) {
    int k = m->touched_knob;
    if (k < 0 || k >= 7 || m->help_open) return 0;
    if (knob_is_amount(m, k)) return 0;          /* FX Amount のノブ (K8 と同じく対象外) */
    if (m->ka_patch >= 0) return k <= 3;         /* Knob Assign の K1〜K4 */
    if (m->sys_menu) return 0;                   /* System Settings の + / − は廃止 (v1.10.0 Phase 2) */
    if (m->looper_settings || m->patch_mode || m->shift_held) return 0;
    return (m->common_row >= 0 || m->edit_row >= 0);
}

/* OSC 音量オフセットを変えてよい画面か (v1.9.38、ユーザー指定): Edit Mode (Morph Edit を含む) か Patch Mode。
 * Common / System Settings / Looper Settings では + / − は従来どおり画面を閉じるだけ、ヘルプ中はスクロール。
 * FX 選択中と Shift を押している間も変えない (Shift + + / − は空けておく) */
static int osc_vol_allowed(const fxm_t *m) {
    if (m->help_open || m->sys_menu || m->looper_settings || m->common_row >= 0 || m->fxsel_row >= 0) return 0;
    if (m->ka_patch >= 0) return 0;              /* Knob Assign も System Settings と同じく閉じるだけ */
    if (m->shift_held) return 0;
    return 1;
}
static void osc_vol_step(fxm_t *m, int dir) {
    int v = m->osc_vol_db + dir;
    if (v < OSC_VOL_MIN_DB) v = OSC_VOL_MIN_DB;
    if (v > OSC_VOL_MAX_DB) v = OSC_VOL_MAX_DB;
    m->osc_vol_db = v;
    m->osc_vol_seq++;          /* 端で押しても表示は出す (今の値を見せる) */
}

static void step_touched_knob(fxm_t *m, int dir) {
    int k = m->touched_knob;
    if (!step_btn_allowed(m)) return;
    if (m->ka_patch >= 0) { handle_knob_delta(m, k, dir, 1.f); return; }   /* 1 ノッチ = 1 段 */
    float v0; char t0[32];
    if (!knob_value_text(m, k, &v0, t0, sizeof(t0))) return;
    for (int i = 0; i < 1000; i++) {
        handle_knob_delta(m, k, dir, 1.f);
        float v; char t[32];
        if (!knob_value_text(m, k, &v, t, sizeof(t))) break;
        if (strcmp(t, t0) != 0) break;     /* 表示が 1 つ動いた */
        if (v == v0) break;                /* 端に着いた */
        v0 = v;
    }
    m->leds_dirty = 1;
}

static void handle_jog(fxm_t *m, int value) {
    int delta0 = decode_rel(value);
    if (delta0 == 0) return;

    /* Back + メインエンコーダ = ヘルプ画面のスクロール (1ドットずつ) */
    if (m->help_open) {
        /* ヘルプ中: メインエンコーダ1ノッチ = 8ドット */
        help_scroll_by(m, delta0 * HELP_STEP_JOG);
        return;
    }

    /* Back + メインエンコーダ = 走行中 (Step Rec / Punch-In Rec) にシーケンスを
     * 1 STEP ずつ前後にずらす。ゲート長も保ったまま回転させる。
     * (Shift + 左右 → Loop + エンコーダ と変えてきたが、Loop は Looper の
     *  録音トリガーになったので Back へ移した) */
    if (m->behaviour_held && m->seq_running && allow_seq_edit(m)) {
        int dir = delta0 > 0 ? 1 : -1;
        int n = delta0 > 0 ? delta0 : -delta0;
        seq_pattern_t *p = seq_current(m);
        for (int k = 0; k < n; k++) {
            seq_pattern_t tmp = *p;
            for (int i = 0; i < SEQ_STEPS; i++) {
                int from = ((i - dir) % SEQ_STEPS + SEQ_STEPS) % SEQ_STEPS;
                p->steps[i] = tmp.steps[from];
            }
        }
        m->seq_dirty = 1;
        m->leds_dirty = 1;
        seq_store_save(&m->seq);
        m->seq_dirty = 0;
        return;
    }

    /* Shift + メインエンコーダ = シーケンサのSwing (50%〜75%)。
     * 操作した瞬間から画面のBPM位置にSwing値を出す。 */
    if (m->shift_held) {
        m->shift_turned = 1;
        /* 1ノッチ = 表示上1% (0.002 だと5ノッチで1%しか動かず鈍かった) */
        m->swing += (float)delta0 * 0.01f;
        if (m->swing < 0.50f) m->swing = 0.50f;
        if (m->swing > 0.75f) m->swing = 0.75f;
        /* 0.01 単位に丸めて、表示が中途半端な値にならないようにする */
        m->swing = (float)(((long)(m->swing * 100.f + 0.5f)) / 100.0);
        m->seq_dirty = 1;
        return;
    }

    /* FX選択中以外は内部BPMの変更に使う (20-300)。
     * **押し込みながら回すと 0.1 刻み**(Shiftはシーケンサのswingに使うため)。
     * 外部MIDIクロック受信中は表示がそちらに従うため効果は見えない。 */
    if (m->fxsel_row < 0) {
        if (m->jog_click_held) m->jog_click_turned = 1;   /* タップにしない */
        /* auto中に手で回したら「手動で決めたい」意思表示とみなし、
         * **今出ているテンポを引き継いで** int へ切り替える。
         * 引き継がないと、回した瞬間に前回のint値へ飛んでしまう。 */
        if (m->bpm_auto) {
            float cur = fxm_autobpm_get(&m->autobpm);
            if (cur >= 20.f) fxm_clock_set_internal_bpm(&m->clk, cur);
            m->bpm_auto = 0;
            m->bank_rec_dirty = 1;      /* settings.txt へ */
            m->leds_dirty = 1;
        }
        /* ジョグを押し込みながら回すと 0.1 刻み (v1.9.38 で − (Down) + ジョグから移した。− は OSC 音量に使うため)。
         * 回した押し込みはタップにも長押し (int/auto 切替) にもしない */
        float step = m->jog_click_held ? 0.1f : 1.0f;
        float b = m->clk.internal_bpm + delta0 * step;
        /* 浮動小数の誤差が溜まらないよう 0.1 単位へ丸める */
        b = (float)(((long)(b * 10.0f + (b >= 0 ? 0.5f : -0.5f))) / 10.0);
        fxm_clock_set_internal_bpm(&m->clk, b);
        return;
    }

    int delta = delta0;
    int n = subfx_visible_count() + 1;     /* +1 = "None"。非表示 FX は選べない */
    m->fxsel_idx += (delta > 0) ? 1 : -1;
    if (m->fxsel_idx < 0) m->fxsel_idx = 0;
    if (m->fxsel_idx >= n) m->fxsel_idx = n - 1;
}

/* メインエンコーダの連続タップから内部BPMを求める。
 * 直近4区間の平均を使い、20-300BPMの範囲外や2秒以上空いたタップはリセットする。 */
/* タップテンポ。
 * 【方式】直近数回の平均ではなく、**最初のタップから最新のタップまでの
 * 総経過時間 ÷ 区間数** で求める。こうすると1回ごとの押しムラが
 * 全区間にわたって平均化されるため、**タップを重ねるほど精度が上がる**。
 * 直近N回の移動平均だと、いくら叩いても N 回ぶんの精度で頭打ちになる。
 * 2秒以上空いたら別のテンポを取り直す意図とみなして数え直す。 */
static void handle_tap_tempo(fxm_t *m) {
    double now = now_samples(m);
    double dt = now - m->tap_last;
    m->tap_last = now;

    double max_iv = 2.0 * m->sr;                 /* 2秒以上空いたら数え直し */
    if (dt <= 0 || dt > max_iv) {
        /* 1回目 (または間が空いた) → ここを起点にする */
        m->tap_first = now;
        m->tap_count = 0;
        return;
    }

    m->tap_count++;                              /* 区間数 */
    double total = now - m->tap_first;
    if (total <= 0 || m->tap_count <= 0) return;

    double avg = total / (double)m->tap_count;
    double min_iv = 60.0 / 300.0 * m->sr;        /* 300BPM 相当が下限 */
    double max_bpm_iv = 60.0 / 20.0 * m->sr;     /* 20BPM 相当が上限 */
    if (avg < min_iv) avg = min_iv;
    if (avg > max_bpm_iv) avg = max_bpm_iv;

    /* 0.1BPM 単位に丸める */
    double bpm = 60.0 * m->sr / avg;
    bpm = ((double)(long)(bpm * 10.0 + 0.5)) / 10.0;
    fxm_clock_set_internal_bpm(&m->clk, (float)bpm);
}

static void handle_jog_click(fxm_t *m) {
    /* FX選択中でなければタップテンポとして扱う */
    if (m->fxsel_row < 0) { handle_tap_tempo(m); return; }
    assign_fx_to_row(m, m->fxsel_row, m->fxsel_idx);
    if (edit_target(m) == &m->work) engine_apply_patch(m);
    m->fxsel_row = -1;
    m->leds_dirty = 1;
    mark_modified(m);
    save_now(m);
}

/* ------------------------------------------------------------------ */
/* plugin api                                                          */
/* ------------------------------------------------------------------ */
static const host_api_v1_t *g_host;

/* テスト用: 1 にすると、バンクを探さずに <module_dir> そのものを 1 つのバンクとして開く
 * (v1.9.51 までの置き場所 <module_dir>/patches, <module_dir>/sequences)。settings.txt に `bank` も書かない。
 * v1.9.51 までに書いたテストは <module_dir>/patches/NN.txt を直接読み書きするので、それらはこの形で動かす */
static int g_bank_flat_test = 0;
void fxm_bank_set_flat_test(int on) { g_bank_flat_test = on ? 1 : 0; }
/* 起動時の内部 BPM。v1.13.7 で 120 → 140 (ユーザー指定)。テストは 120 を前提にした実測が多いので、テストだけ差し替えられるようにしてある */
static float g_default_bpm = 140.f;
void fxm_default_bpm_set_test(float bpm) { g_default_bpm = bpm; }

/* 起動時にどのバンクを開くかを決める (SPEC §2)。UI スレッド (create) から。
 * 戻り値 1 = settings.txt の記録と違うバンクになった (呼び出し側が、設定を読み込んだ後で書き直す) */
static int bank_boot(fxm_t *m) {
    m->bank_root = FXM_BANK_NONE; m->bank_name[0] = 0; m->bank_ro = 0; m->bank_boot = FXM_BANK_BOOT_NONE;
    fxm_bank_roots_init(&m->bank_roots, m->module_dir);
    if (g_bank_flat_test) {
        snprintf(m->bank_dir, sizeof m->bank_dir, "%s", m->module_dir);
        return 0;
    }
    char rec[256];
    sys_settings_read_bank(m, rec, sizeof rec);
    fxm_bank_ref_t ref;
    m->bank_boot = fxm_bank_boot_resolve(&m->bank_roots, rec, &ref);
    if (m->bank_boot == FXM_BANK_BOOT_NONE ||
        fxm_bank_dir(&m->bank_roots, ref.root, ref.name, m->bank_dir, sizeof m->bank_dir) != 0) {
        /* 何も開けない: メモリ上の既定のパッチで動かす。どこにも保存しない */
        m->bank_boot = FXM_BANK_BOOT_NONE;
        m->bank_dir[0] = 0;
        m->bank_ro = 1;
        return 0;
    }
    m->bank_root = ref.root;
    snprintf(m->bank_name, sizeof m->bank_name, "%s", ref.name);
    m->bank_ro = (ref.root == FXM_BANK_FACTORY);
    /* User を作れずに Factory01 を開いた場合は記録しない (次の起動でもう一度 User を試す) */
    if (m->bank_boot == FXM_BANK_BOOT_FACTORY_RO) return 0;
    char cur[FXM_BANK_NAME_LEN + 16];
    fxm_bank_format_ref(&ref, cur, sizeof cur);
    return strcmp(cur, rec) != 0;
}

/* ---- サンプルの 3 ルート (v1.10.0 Phase 5、SPEC §8) ------------------------------------------ */
static void bank_msg_show(fxm_t *m, int id);
/* バンクの samples フォルダ。テスト用の平置き / 何も開けていないときは "" (bank/ なし) */
static void bank_samples_dir(const fxm_t *m, const char *bank_dir, char *buf, size_t n) {
    if (g_bank_flat_test || !bank_dir || !bank_dir[0] || m->bank_root == FXM_BANK_NONE) { if (n) buf[0] = 0; return; }
    snprintf(buf, n, "%s/samples", bank_dir);
}
/* 行が「一覧から選ぶ」パラメータ (Sampler の Sample) を持っていれば、そのスロット。無ければ -1 */
static int row_list_slot(const fxm_row_t *rw) {
    const subfx_class_t *c = subfx_find(rw->fx_id);
    if (!c || !c->list_key) return -1;
    for (int i = 0; i < c->n_params && i < FXM_N_SLOTS; i++)
        if (!strcmp(c->params[i].key, "sample")) return i;
    return -1;
}
#define SMP_NAME_LEN 100
/* "user/kick/a.wav" を <bank_dir>/samples/kick/a.wav へコピーする (既にあれば上書き。ユーザー指定)。
 * with_factory = 1 なら "factory/..." も同じように取り込む (ユーザー指定 2026-12-04: Sample を選び直したとき)。
 * 成功したら name を "bank/kick/a.wav" に書き換えて 1 を返す。対象でなければ 0、失敗は -1。UI スレッド */
static int smp_import_one(const char *bank_dir, char *name, int with_factory) {
    char src[700], dst[FXM_BANK_DIR_LEN + 200];
    const char *rel;
    if (sfx_smp_user_path(name, src, sizeof src)) rel = name + 5;                                  /* "user/" の後ろ。サブフォルダの形はそのまま */
    else if (with_factory && sfx_smp_factory_path(name, src, sizeof src)) rel = name + 8;          /* "factory/" の後ろ */
    else return 0;
    if (snprintf(dst, sizeof dst, "%s/samples/%s", bank_dir, rel) >= (int)sizeof dst) return -1;
    if (fxm_bank_copy_file(src, dst) != 0) return -1;
    char nn[SMP_NAME_LEN];
    snprintf(nn, sizeof nn, "bank/%s", rel);
    snprintf(name, SMP_NAME_LEN, "%s", nn);
    return 1;
}
/* オーディオスレッドから見えていない store (起動時 / ロードの置き場 / Save 用の写し) の 32 パッチを全て調べ、
 * user/ のサンプルを bank_dir/samples へ取り込んで参照を bank/ に書き換える (SPEC §8「バンクをコピーするとき」)。
 * from = いま store の値が指している一覧 / to = 書き換えた後に使う一覧 (同じでもよい)。to は bank_dir のバンクの一覧であること。
 * 取り込んだら to を読み直し、全ての行の値を名前から引き直す (from != to のときは取り込みが無くても引き直す)。
 * write = 1 なら書き換えたパッチをファイルへ書く。戻り値 = 取り込んだ数、失敗があれば -1 - 取り込んだ数。UI スレッド */
static int store_rebase_samples(const fxm_t *m, fxm_store_t *st, const char *bank_dir, int from, int to, int write) {
    char (*nm)[FXM_N_ROWS][SMP_NAME_LEN] = calloc(FXM_N_PATCHES, sizeof *nm);
    if (!nm) return -1;
    unsigned char changed[FXM_N_PATCHES] = { 0 };
    int n = 0, bad = 0;
    for (int p = 0; p < FXM_N_PATCHES; p++)
        for (int r = 0; r < FXM_N_ROWS; r++) {
            int slot = row_list_slot(&st->patches[p].rows[r]);
            if (slot < 0 || !sfx_smp_key_in(from, st->patches[p].rows[r].start_val[slot], nm[p][r], SMP_NAME_LEN)) continue;
            int k = smp_import_one(bank_dir, nm[p][r], 1);      /* user/ も factory/ も取り込む (factory/ はユーザー指定 2026-12-04) */
            if (k > 0) { n++; changed[p] = 1; } else if (k < 0) bad = 1;
        }
    if (n > 0 || from != to) {
        if (n > 0) {
            char sd[FXM_BANK_DIR_LEN + 16];
            bank_samples_dir(m, bank_dir, sd, sizeof sd);
            sfx_smp_scan(to, sd);
        }
        for (int p = 0; p < FXM_N_PATCHES; p++)
            for (int r = 0; r < FXM_N_ROWS; r++) {
                fxm_row_t *rw = &st->patches[p].rows[r];
                int slot = row_list_slot(rw);
                if (slot < 0 || !nm[p][r][0]) continue;
                rw->start_val[slot] = rw->end_val[slot] = sfx_smp_norm_in(to, nm[p][r], 0);
            }
        if (write) {
            sfx_smp_ctx_use(to);
            for (int p = 0; p < FXM_N_PATCHES; p++) if (changed[p]) fxm_store_save_one(st, p);
            sfx_smp_ctx_use(SFX_SMP_CUR);
        }
    }
    free(nm);
    return bad ? -1 - n : n;
}
/* オーディオスレッド: 一覧が CUR → NEXT に替わるので、鳴っている store と work の値 (一覧の中の位置) を名前で引き直してから、
 * NEXT を CUR にする。メモリ確保もファイル I/O もしない */
static void smp_remap_patch(fxm_t *m, fxm_patch_t *pt, int p) {
    for (int r = 0; r < FXM_N_ROWS; r++) {
        fxm_row_t *rw = &pt->rows[r];
        int slot = row_list_slot(rw);
        char name[SMP_NAME_LEN];
        if (slot < 0 || !sfx_smp_key_in(SFX_SMP_CUR, rw->start_val[slot], name, sizeof name)) continue;
        int found = 0;
        float v = 0.f;
        /* 取り込んだ行は bank/ の同じファイルへ: 選び直した行は user/ と factory/、別のバンクへの Save は全パッチの user/ */
        int single = (p == m->smp_ov_patch && (m->smp_ov_rows & (1 << r)));
        const char *rel = 0;
        if (!strncmp(name, "user/", 5) && (m->smp_ov_all || single)) rel = name + 5;
        else if (!strncmp(name, "factory/", 8) && (m->smp_ov_all || single)) rel = name + 8;
        if (rel) {
            char bn[SMP_NAME_LEN];
            snprintf(bn, sizeof bn, "bank/%s", rel);
            v = sfx_smp_norm_in(SFX_SMP_NEXT, bn, &found);
        }
        if (!found) v = sfx_smp_norm_in(SFX_SMP_NEXT, name, &found);
        rw->start_val[slot] = rw->end_val[slot] = v;
    }
}
static void smp_remap_rt(fxm_t *m) {
    store_writeback(m);
    for (int p = 0; p < FXM_N_PATCHES; p++) smp_remap_patch(m, &m->store.patches[p], p);
    if (m->cur_patch >= 0 && m->cur_patch < FXM_N_PATCHES) m->work = m->store.patches[m->cur_patch];
    sfx_smp_commit_next();
    if (m->smp_point_req) {
        /* 別のバンクへの Save: 開いているバンクをここで付け替える (文字列の書き換えだけ。settings.txt は UI スレッドが書く) */
        m->bank_root = m->smp_point_ref.root;
        snprintf(m->bank_name, sizeof m->bank_name, "%s", m->smp_point_ref.name);
        fxm_bank_dir(&m->bank_roots, m->bank_root, m->bank_name, m->bank_dir, sizeof m->bank_dir);
        m->bank_ro = (m->bank_root == FXM_BANK_FACTORY);
        fxm_store_set_dir(&m->store, m->bank_dir); m->store.readonly = m->bank_ro;
        seq_store_set_dir(&m->seq, m->bank_dir);   m->seq.readonly = m->bank_ro;
        m->bank_rec_dirty = 1;
        m->smp_point_req = 0;
    }
    m->smp_ov_patch = -1; m->smp_ov_rows = 0; m->smp_ov_all = 0;
    m->smp_remap_req = 0;
    apply_mapped_params(m);
    m->leds_dirty = 1;
}
/* パッチ p を保存する前に呼ぶ (UI スレッド)。Sample を選び直した行が user/ のサンプルを指していたら、バンクへ取り込む。
 * 戻り値 1 = 取り込んだ: 値の付け替え (オーディオスレッド) が済むまで、このパッチの書き込みを次の回へ延ばす */
static int smp_import_for_save(fxm_t *m, int p) {
    int mask = m->smp_touched[p];
    if (!mask) return 0;
    if (m->store.readonly || m->bank_root != FXM_BANK_USER || g_bank_flat_test) { m->smp_touched[p] = 0; return 0; }
    if (m->bank_next_ready || m->bank_old_flush || m->smp_remap_req) return 0;     /* 一覧の NEXT / PREV を使っている間は後で */
    m->smp_touched[p] = 0;
    const fxm_patch_t *pt = &m->store.patches[p];
    int ok_rows = 0, bad = 0;
    for (int r = 0; r < FXM_N_ROWS; r++) {
        if (!(mask & (1 << r))) continue;
        int slot = row_list_slot(&pt->rows[r]);
        char name[SMP_NAME_LEN];
        if (slot < 0 || !sfx_smp_key_in(SFX_SMP_CUR, pt->rows[r].start_val[slot], name, sizeof name)) continue;
        int k = smp_import_one(m->bank_dir, name, 1);       /* 選び直したときは user/ も factory/ も取り込む */
        if (k > 0) ok_rows |= 1 << r; else if (k < 0) bad = 1;
    }
    if (bad) bank_msg_show(m, BMSG_SMP_ERR);          /* 参照は user/ のまま残る */
    if (!ok_rows) return 0;
    char sd[FXM_BANK_DIR_LEN + 16];
    bank_samples_dir(m, m->bank_dir, sd, sizeof sd);
    sfx_smp_scan(SFX_SMP_NEXT, sd);
    m->smp_ov_patch = p; m->smp_ov_rows = ok_rows; m->smp_ov_all = 0; m->smp_point_req = 0;
    m->smp_remap_req = 1;
    return 1;
}

/* ==== Patch Bank: File 配下の動作 (v1.10.0 Phase 3、SPEC §5 / §9) ============================
 * ファイル I/O と FX の確保は bank_pending_flush() (UI スレッド = get_param("status")) だけで行う。
 * ボタン操作 (sys_jog_press など) は要求 (bank_req) を置くだけ。 */

static void dlg_open(fxm_t *m, int type, int act, const char *l1, const char *l2, const char *l3) {
    m->dlg_type = type; m->dlg_act = act; m->dlg_sel = 0;      /* 確認は Cancel から (押し間違いで実行しない) */
    snprintf(m->dlg_msg[0], sizeof m->dlg_msg[0], "%s", l1 ? l1 : "");
    snprintf(m->dlg_msg[1], sizeof m->dlg_msg[1], "%s", l2 ? l2 : "");
    snprintf(m->dlg_msg[2], sizeof m->dlg_msg[2], "%s", l3 ? l3 : "");
    m->leds_dirty = 1;
}
static void dlg_notice(fxm_t *m, const char *l1, const char *l2) { dlg_open(m, 2, DACT_NONE, l1, l2, 0); }
static void dlg_close(fxm_t *m) { m->dlg_type = 0; m->dlg_act = DACT_NONE; m->leds_dirty = 1; }
/* 表示用の名前 ("X?" の形で 21 文字に収める) */
static void dlg_name_line(char *buf, size_t n, const char *name, const char *tail) { snprintf(buf, n, "%.19s%s", name, tail); }

static const char *bank_msg_text(int id) {
    switch (id) {
        case BMSG_LOADED:  return "Bank Loaded!";
        case BMSG_SAVED:   return "Bank Saved!";
        case BMSG_RENAMED: return "Bank Renamed!";
        case BMSG_DELETED: return "Bank Deleted!";
        case BMSG_SMP_ERR: return "Sample load err!";      /* サンプルの取り込みに失敗 (ユーザー指定 2026-12-03) */
    }
    return "";
}
static void bank_msg_show(fxm_t *m, int id) {
    m->bank_msg = id;
    m->bank_msg_until = now_samples(m) + ms_to_samples(m, BANK_MSG_MS);
    m->leds_dirty = 1;
}
static int bank_is_current(const fxm_t *m, int root, const char *name) {
    return m->bank_root == root && !strcmp(m->bank_name, name);
}
/* 消したり上書きしたりしてはいけないバンクか: カレントバンクと、ロード待ち (読み終えて入れ替えを待っている) のバンク。
 * 待ちのバンクのフォルダを消すと、入れ替えた後の保存先が無くなる */
static int bank_in_use(const fxm_t *m, int root, const char *name) {
    if (bank_is_current(m, root, name)) return 1;
    return m->bank_next_ready && m->bank_stage && m->bank_stage->ref.root == root && !strcmp(m->bank_stage->ref.name, name);
}
/* いま開いているバンクを別のフォルダへ付け替える (中身はメモリのまま。Save to New / Rename) */
static void bank_point_to(fxm_t *m, int root, const char *name) {
    m->bank_root = root;
    snprintf(m->bank_name, sizeof m->bank_name, "%s", name);
    fxm_bank_dir(&m->bank_roots, root, name, m->bank_dir, sizeof m->bank_dir);
    m->bank_ro = (root == FXM_BANK_FACTORY);
    fxm_store_set_dir(&m->store, m->bank_dir); m->store.readonly = m->bank_ro;
    seq_store_set_dir(&m->seq, m->bank_dir);   m->seq.readonly = m->bank_ro;
    sys_settings_save(m);
}

/* 置き場に残った前のバンクの未保存ぶんを書く。all = 0 なら 1 回に 1 ファイルだけ (save_pending_flush と同じ理由) */
static void bank_old_flush_step(fxm_t *m, int all) {
    bank_stage_t *st = m->bank_stage;
    if (!m->bank_old_flush || !st) { m->bank_old_flush = 0; return; }
    for (int i = 0; i < FXM_N_PATCHES; i++) {
        if (!st->old_dirty[i]) continue;
        sfx_smp_ctx_use(SFX_SMP_PREV);                 /* サンプルの名前は前のバンクの一覧で引く */
        fxm_store_save_one(&st->store, i);
        sfx_smp_ctx_use(SFX_SMP_CUR);
        st->old_dirty[i] = 0;
        if (!all) return;
    }
    if (st->old_seq_dirty) { seq_store_save(&st->seq); st->old_seq_dirty = 0; if (!all) return; }
    m->bank_old_flush = 0;
}

/* 一覧 (階層 2) を作り直す。カーソルは今のバンクへ (無ければ先頭) */
static void bank_list_build(fxm_t *m) {
    static fxm_bank_list_t L;      /* UI スレッドでしか使わない */
    fxm_bank_scan(&m->bank_roots, &L);
    int n = 0, cur = 0;
    if (m->sys_list_kind == SYS_FILE_SAVE) { m->sys_list_row[n].is_new = 1; m->sys_list_row[n].ref.root = FXM_BANK_USER; m->sys_list_row[n].ref.name[0] = 0; n++; }
    for (int i = 0; i < L.n && n < FXM_BANK_MAX + 1; i++) {
        if (m->sys_list_kind != SYS_FILE_LOAD && L.b[i].root != FXM_BANK_USER) continue;   /* Factory は Load にだけ出る */
        m->sys_list_row[n].is_new = 0;
        m->sys_list_row[n].ref = L.b[i];
        if (bank_is_current(m, L.b[i].root, L.b[i].name)) cur = n;
        n++;
    }
    m->sys_list_n = n;
    m->sys_list_cur = cur;
    m->leds_dirty = 1;
}

/* 1 段階目: 次のバンクを置き場へ読み、FX のプールを確保する (UI スレッド)。0 = ok */
static int bank_stage_load(fxm_t *m, const fxm_bank_ref_t *ref, int import_user) {
    char dir[FXM_BANK_DIR_LEN];
    if (fxm_bank_dir(&m->bank_roots, ref->root, ref->name, dir, sizeof dir) != 0 || !fxm_bank_is_bank(dir)) return -1;
    m->bank_next_ready = 0;                    /* 置き場を書き換える間は入れ替えさせない (キュー中の Load は後勝ち) */
    m->bank_queued = 0;
    if (m->bank_old_flush) bank_old_flush_step(m, 1);
    if (!m->bank_stage) m->bank_stage = (bank_stage_t *)calloc(1, sizeof(bank_stage_t));
    bank_stage_t *st = m->bank_stage;
    if (!st) return -1;
    st->import_failed = 0;
    /* サンプルの一覧を次のバンクのものにして読む (bank/ = 次のバンクの samples/)。いまのバンクの一覧 (CUR) はそのまま */
    {
        char sd[FXM_BANK_DIR_LEN + 16];
        if (g_bank_flat_test) sd[0] = 0; else snprintf(sd, sizeof sd, "%s/samples", dir);
        sfx_smp_scan(SFX_SMP_NEXT, sd);
    }
    fxm_store_init(&st->store, dir); st->store.readonly = (ref->root == FXM_BANK_FACTORY);
    sfx_smp_ctx_use(SFX_SMP_NEXT);
    fxm_store_load(&st->store);                /* 欠番は既定値 */
    sfx_smp_ctx_use(SFX_SMP_CUR);
    /* バンクをコピーして作った場合 (Factory を User バンクとして保存): 残っている user/ のサンプルを取り込む (SPEC §8) */
    if (import_user && !st->store.readonly) {
        int k = store_rebase_samples(m, &st->store, dir, SFX_SMP_NEXT, SFX_SMP_NEXT, 1);
        if (k < 0) st->import_failed = 1;
    }
    seq_store_init(&st->seq, dir);   st->seq.readonly = st->store.readonly;
    seq_store_load(&st->seq);                  /* sequences/ が無ければ 16 パターンとも初期状態 (SPEC §1) */
    st->ref = *ref;
    snprintf(st->dir, sizeof st->dir, "%s", dir);
    memset(st->old_dirty, 0, sizeof st->old_dirty); st->old_seq_dirty = 0;
    st->done_msg = BMSG_LOADED;
    /* 入れ替えた直後に鳴りうるパッチの FX を先に確保する: P01 (編集対象) と、今のパターンが使うパッチ。
     * 残りは今までどおり status のたびに 1 パッチずつ (pool_prewarmed) */
    prepare_patch_pool(m, &st->store.patches[0]);
    if (m->seq_index >= 0 && m->seq_index < SEQ_COUNT)
        for (int k = 0; k < SEQ_STEPS; k++) {
            int pt = st->seq.pat[m->seq_index].steps[k].patch;
            if (pt >= 0 && pt < FXM_N_PATCHES) prepare_patch_pool(m, &st->store.patches[pt]);
        }
    m->bank_queued = (m->seq_running && m->step_audition < 0) ? 1 : 0;
    m->bank_next_ready = 1;
    m->leds_dirty = 1;
    return 0;
}

/* 2 段階目: 置き場と入れ替える (オーディオスレッド)。メモリ確保もファイル I/O もしない。
 * ロード直後はパッチ選択を解除 (素通し) し、編集対象は P01 (SPEC §5) */
static void bank_swap_rt(fxm_t *m) {
    bank_stage_t *st = m->bank_stage;
    if (!st || !m->bank_next_ready) return;
    m->bank_next_ready = 0;
    m->bank_queued = 0;
    /* Audition (停止中に STEP を押さえてパターンを試聴) は解除する */
    if (m->step_audition >= 0) { m->seq_running = 0; m->seq_patch_active = 0; }
    m->step_audition = -1; m->audition_return = -1; m->aud_stack_n = 0;
    m->pv_step = -1; m->pv_patch = -1; m->pv_ret_patch = -1; m->pv_ret_active = 0;
    for (int k = 0; k < 4; k++) m->pv_lanes[k] = -1;
    /* 前のバンクの未保存ぶんを覚えておく (書くのは UI スレッド) */
    store_writeback(m);
    /* 前のバンクは 32 パッチ全部を書く (終了時と同じ。ユーザー指定 2026-12-04): 編集の印の付け漏れがあっても失わないように。
     * 読み取り専用 (Factory) なら書かない (store の readonly が止める) */
    memset(st->old_dirty, 1, sizeof st->old_dirty);
    st->old_seq_dirty = m->seq_dirty;
    memset(m->save_dirty, 0, sizeof m->save_dirty);
    m->save_pending = 0; m->dirty = 0; m->seq_dirty = 0;
    /* 入れ替え。サンプルの一覧も次のバンクのものへ (PREV ← CUR ← NEXT。前のバンクの未保存ぶんは PREV の名前で書く) */
    sfx_smp_commit_next();
    memset(m->smp_touched, 0, sizeof m->smp_touched);
    st->tmp_store = m->store; m->store = st->store; st->store = st->tmp_store;
    st->tmp_seq = m->seq;     m->seq = st->seq;     st->seq = st->tmp_seq;
    m->bank_old_flush = 1;
    m->bank_root = st->ref.root;
    snprintf(m->bank_name, sizeof m->bank_name, "%s", st->ref.name);
    snprintf(m->bank_dir, sizeof m->bank_dir, "%s", st->dir);
    m->bank_ro = (st->ref.root == FXM_BANK_FACTORY);
    m->bank_rec_dirty = 1;
    /* 演奏・編集の状態を起動直後と同じに戻す */
    m->cur_patch = 0;
    m->work = m->store.patches[0];
    m->patch_active = 0; m->toggle_user_on = 0;
    m->held_pad = -1; m->pad_stack_n = 0; m->pad_step_head = -1;
    m->pending_patch = -1; m->sw_state = SW_IDLE; m->fade = 1.f;
    m->punch_q_want = -1; m->punch_q_patch = -1; m->punch_q_off_next = 0; m->punch_q_on = 0;
    m->edit_row = -1; m->common_row = -1; m->fxsel_row = -1; m->range_row = -1; m->ka_patch = -1; m->list_open = 0;
    m->sel_patch = -1; m->view_patch = -1; m->step_sel_patch = -1;
    m->seq_pending_prepare = -1;
    m->seq_switch_pending = -1; m->seq_oneshot = -1; m->seq_oneshot_pending = -1;
    m->copy_src_step = -1; m->copy_src_slot = -1; m->copy_src_row = -1; m->copy_row_src = -1; m->copy_src_patch = -1;
    m->amt_rec = 0;
    engine_apply_patch(m);
    apply_mapped_params(m);
    m->pool_prewarmed = 0;                 /* 新しいバンクのパッチの FX を、status のたびに 1 つずつ確保し直す */
    m->bank_swap_count++;
    m->bank_swap_at = now_samples(m);
    /* "Bank load queued" はここで消え、完了メッセージに替わる。サンプルの取り込みに失敗していたらそちらを出す */
    bank_msg_show(m, st->import_failed ? BMSG_SMP_ERR : st->done_msg);
    m->leds_dirty = 1;
}

/* Save: いまの 32 パッチ + 16 パターンを User/<name> へ書く。保存後はそのバンクがカレントになる。
 * 戻り値 0 = 済んだ / 1 = ファイルは書いた。開いているバンクの付け替え (オーディオスレッド) 待ち / -1 = 失敗。UI スレッド */
static int bank_save_to(fxm_t *m, const char *name) {
    store_writeback(m);
    char actual[FXM_BANK_NAME_LEN];
    int exists = fxm_bank_user_find_ci(&m->bank_roots, name, actual);
    int to_current = (m->bank_root == FXM_BANK_USER && exists && !strcmp(actual, m->bank_name));
    if (to_current) {
        int bad = 0;
        if (fxm_store_save(&m->store) != 0) bad = 1;
        if (seq_store_save(&m->seq) != 0) bad = 1;
        memset(m->save_dirty, 0, sizeof m->save_dirty);
        m->save_pending = 0; m->dirty = 0; m->seq_dirty = 0;
        return bad ? -1 : 0;
    }
    /* 別のバンクへ。サンプルの一覧の NEXT を使うので、ロード待ちがある間はできない */
    if (m->bank_next_ready) return -1;
    if (m->bank_old_flush) bank_old_flush_step(m, 1);
    char dst[FXM_BANK_DIR_LEN];
    if (fxm_bank_dir(&m->bank_roots, FXM_BANK_USER, name, dst, sizeof dst) != 0) return -1;
    /* いまのバンクのフォルダごとコピーして (samples/ などを持っていく)、その上にメモリの内容を書く。同名があれば先に消す (= 上書き) */
    if (m->bank_dir[0] && fxm_bank_is_bank(m->bank_dir)) {
        if (fxm_bank_copy_to_user(&m->bank_roots, m->bank_dir, name) != 0) return -1;
    } else {
        if (fxm_bank_mkdir_p(m->bank_roots.user) != 0) return -1;
        if (exists && fxm_bank_user_delete(&m->bank_roots, actual) != 0) return -1;
        if (fxm_mkdir(dst) != 0) return -1;
    }
    /* メモリの内容の写しを作り、新しいバンクのサンプルの一覧 (NEXT) に合わせてから書く。
     * 残っている user/ のサンプルは新しいバンクへ取り込み、参照を bank/ に書き換える (SPEC §8) */
    fxm_store_t *cs = (fxm_store_t *)malloc(sizeof *cs);
    seq_store_t *cq = (seq_store_t *)malloc(sizeof *cq);
    if (!cs || !cq) { free(cs); free(cq); return -1; }
    *cs = m->store; *cq = m->seq;
    fxm_store_set_dir(cs, dst); cs->readonly = 0;
    seq_store_set_dir(cq, dst); cq->readonly = 0;
    char sd[FXM_BANK_DIR_LEN + 16];
    if (g_bank_flat_test) sd[0] = 0; else snprintf(sd, sizeof sd, "%s/samples", dst);
    sfx_smp_scan(SFX_SMP_NEXT, sd);
    int k = g_bank_flat_test ? 0 : store_rebase_samples(m, cs, dst, SFX_SMP_CUR, SFX_SMP_NEXT, 0);
    int bad = 0;
    sfx_smp_ctx_use(SFX_SMP_NEXT);
    if (fxm_store_save(cs) != 0) bad = 1;
    sfx_smp_ctx_use(SFX_SMP_CUR);
    if (seq_store_save(cq) != 0) bad = 1;
    free(cs); free(cq);
    if (bad) return -1;
    /* 開いているバンクの付け替えと、鳴っているパッチの値の付け替えはオーディオスレッドで (smp_remap_rt) */
    m->smp_ov_patch = -1; m->smp_ov_rows = 0; m->smp_ov_all = 1;
    m->smp_point_ref.root = FXM_BANK_USER;
    snprintf(m->smp_point_ref.name, sizeof m->smp_point_ref.name, "%s", name);
    m->smp_point_req = 1;
    m->save_phase = (k < 0) ? 2 : 1;                /* 2 = サンプルの取り込みに失敗したものがある */
    m->smp_remap_req = 1;
    return 1;
}

static void sys_name_commit(fxm_t *m, const char *raw);
/* UI スレッド (get_param "status") から。要求を 1 つ実行する */
static void bank_pending_flush(fxm_t *m) {
    if (m->bank_rec_dirty) { m->bank_rec_dirty = 0; sys_settings_save(m); }
    /* 命名画面の OK: ここ (UI スレッド) で確定する (同名の確認にフォルダを読むため) */
    if (m->name_commit_req) {
        m->name_commit_req = 0;
        if (m->name_active && m->name_for != NAME_FOR_NONE) sys_name_commit(m, m->name_buf);
    }
    /* 別のバンクへの Save の 2 段階目: オーディオスレッドの付け替えが済んだら完了 */
    if (m->save_phase) {
        if (m->smp_remap_req) return;
        int failed = (m->save_phase == 2);
        m->save_phase = 0;
        memset(m->save_dirty, 0, sizeof m->save_dirty);
        m->save_pending = 0; m->dirty = 0; m->seq_dirty = 0;
        if (m->bank_rec_dirty) { m->bank_rec_dirty = 0; sys_settings_save(m); }
        bank_msg_show(m, failed ? BMSG_SMP_ERR : BMSG_SAVED);
        if (m->sys_level == 2) m->sys_level = 1;
        m->leds_dirty = 1;
        return;
    }
    if (m->bank_old_flush && !m->bank_req) bank_old_flush_step(m, 0);
    int req = m->bank_req;
    if (req == BREQ_NONE) return;
    /* サンプルの取り込みの付け替え待ちの間は、一覧の NEXT を使う要求を次の回へ延ばす */
    if (m->smp_remap_req && req != BREQ_SCAN) return;
    m->bank_req = BREQ_NONE;
    int ok = 1;
    if (req == BREQ_SCAN) { bank_list_build(m); return; }
    if (req == BREQ_LOAD) {
        ok = bank_stage_load(m, &m->bank_req_ref, 0) == 0;
    } else if (req == BREQ_COPY_LOAD) {
        /* Factory を User/<name> としてコピーし、それをロードする */
        char src[FXM_BANK_DIR_LEN];
        ok = fxm_bank_dir(&m->bank_roots, m->bank_req_ref.root, m->bank_req_ref.name, src, sizeof src) == 0 &&
             !bank_is_current(m, FXM_BANK_USER, m->bank_req_name) &&
             fxm_bank_copy_to_user(&m->bank_roots, src, m->bank_req_name) == 0;
        if (ok) {
            fxm_bank_ref_t nr; nr.root = FXM_BANK_USER; snprintf(nr.name, sizeof nr.name, "%s", m->bank_req_name);
            ok = bank_stage_load(m, &nr, 1) == 0;
            /* Factory を User バンクとして保存してロード: 完了メッセージは "Bank Saved!" (ユーザー指定) */
            if (ok && m->bank_stage) m->bank_stage->done_msg = BMSG_SAVED;
        }
    } else if (req == BREQ_SAVE) {
        int r = bank_save_to(m, m->bank_req_name);
        if (r == 1) return;                         /* 付け替え待ち。完了は上の save_phase で */
        ok = (r == 0);
        if (ok) bank_msg_show(m, BMSG_SAVED);
    } else if (req == BREQ_RENAME) {
        int cur = bank_is_current(m, FXM_BANK_USER, m->bank_req_ref.name);
        ok = fxm_bank_user_rename(&m->bank_roots, m->bank_req_ref.name, m->bank_req_name) == 0;
        if (ok && cur) {
            bank_point_to(m, FXM_BANK_USER, m->bank_req_name);   /* settings.txt の記録も書き直す */
            /* bank/ のサンプルの場所も変わる: 同じ内容の一覧を新しい場所で作り直し、オーディオスレッドで入れ替える */
            if (!g_bank_flat_test && !m->bank_next_ready) {
                if (m->bank_old_flush) bank_old_flush_step(m, 1);
                char sd[FXM_BANK_DIR_LEN + 16];
                bank_samples_dir(m, m->bank_dir, sd, sizeof sd);
                sfx_smp_scan(SFX_SMP_NEXT, sd);
                m->smp_ov_patch = -1; m->smp_ov_rows = 0; m->smp_ov_all = 0; m->smp_point_req = 0;
                m->smp_remap_req = 1;
            }
        }
        if (ok) bank_msg_show(m, BMSG_RENAMED);
    } else if (req == BREQ_DELETE) {
        ok = !bank_in_use(m, FXM_BANK_USER, m->bank_req_ref.name) &&
             fxm_bank_user_delete(&m->bank_roots, m->bank_req_ref.name) == 0;
        if (ok) bank_msg_show(m, BMSG_DELETED);
    }
    /* 終わったら File の項目へ戻る。失敗は通知する */
    if (m->sys_level == 2) m->sys_level = 1;
    if (!ok) dlg_notice(m, "Failed.", 0);
    m->leds_dirty = 1;
}

/* ---- 命名画面 (v1.10.0 Phase 4、SPEC §6) -----------------------------------------------
 * 8 列 × 4 行 = 32 セル。セル 0..25 = 文字 (ページで変わる)、26 = ページ送り ("...")、27〜29 = space (3 セル分の 1 つのキー)、
 * 30 = 1 文字削除 ("<-")、31 = 確定 ("OK")。パッドは画面と同じ並び (上段の左から)。
 * 操作: ジョグ = カーソル移動 / ジョグ押し込み・パッド = そのセルを入力 / "..." と Shift + ジョグ = ページ送り / Back = キャンセル。
 * パッドはオーディオスレッドに届くので、ここではファイルに触らない (確定は name_commit_req を立てて UI スレッドへ)。 */
#define NAME_N_PAGES   4
#define NAME_N_CHARS   26
#define NAME_CELL_PAGE 26
#define NAME_CELL_SPACE 27
#define NAME_CELL_BS   30
#define NAME_CELL_OK   31
static const char *const NAME_PAGES[NAME_N_PAGES] = {
    "abcdefghijklmnopqrstuvwxyz",
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ",
    "0123456789",
    "-_.()[]{}+=&%$#@!~^',;",          /* 禁止文字 / \ : * ? " < > | は並べない */
};
static const char *const NAME_PAGE_LABEL[NAME_N_PAGES] = { "abc", "ABC", "123", "#+=" };
/* セルの文字 (0 = 空のセル / 文字のセルではない) */
static char name_cell_char(int page, int cell) {
    if (cell < 0 || cell >= NAME_N_CHARS || page < 0 || page >= NAME_N_PAGES) return 0;
    return cell < (int)strlen(NAME_PAGES[page]) ? NAME_PAGES[page][cell] : 0;
}
/* ジョグが止まるセルか (空のセルは飛ばす。space は 27 だけ) */
static int name_cell_stop(int page, int cell) {
    if (cell < NAME_N_CHARS) return name_cell_char(page, cell) != 0;
    return cell == NAME_CELL_PAGE || cell == NAME_CELL_SPACE || cell == NAME_CELL_BS || cell == NAME_CELL_OK;
}
static void name_set_page(fxm_t *m, int page) {
    m->name_page = ((page % NAME_N_PAGES) + NAME_N_PAGES) % NAME_N_PAGES;
    /* カーソルが空のセルになったら、そのページの最後の文字へ */
    while (m->name_cur > 0 && !name_cell_stop(m->name_page, m->name_cur)) m->name_cur--;
    m->leds_dirty = 1;
}
static void name_open(fxm_t *m, const char *initial) {
    m->name_active = 1;
    m->name_page = 0; m->name_cur = 0; m->name_commit_req = 0;
    snprintf(m->name_buf, sizeof m->name_buf, "%.*s", FXM_BANK_NAME_MAX, initial ? initial : "");   /* 20 文字を超える既存名は先頭 20 文字 */
    m->name_len = (int)strlen(m->name_buf);
    m->leds_dirty = 1;
}
static void name_close(fxm_t *m) { m->name_active = 0; m->name_commit_req = 0; m->leds_dirty = 1; }
/* セルを入力する (ジョグ押し込み / パッド) */
static void name_cell_press(fxm_t *m, int cell) {
    if (cell == 28 || cell == 29) cell = NAME_CELL_SPACE;
    m->leds_dirty = 1;
    if (cell == NAME_CELL_PAGE) { name_set_page(m, m->name_page + 1); return; }
    if (cell == NAME_CELL_BS) { if (m->name_len > 0) m->name_buf[--m->name_len] = 0; return; }
    if (cell == NAME_CELL_OK) {
        /* 空 (空白だけも含む) では確定できない */
        int any = 0;
        for (int i = 0; i < m->name_len; i++) if (m->name_buf[i] != ' ') any = 1;
        if (any) m->name_commit_req = 1;
        return;
    }
    char c = (cell == NAME_CELL_SPACE) ? ' ' : name_cell_char(m->name_page, cell);
    if (!c) return;                                   /* 空のセル */
    if (m->name_len >= FXM_BANK_NAME_MAX) return;     /* 21 文字目は無視 */
    if (c == '.' && m->name_len == 0) return;         /* 先頭の "." は無視 (隠しフォルダになる) */
    m->name_buf[m->name_len++] = c;
    m->name_buf[m->name_len] = 0;
}
static void name_jog_turn(fxm_t *m, int delta) {
    if (m->shift_held) { name_set_page(m, m->name_page + (delta > 0 ? 1 : -1)); return; }   /* 1 ノッチで 1 ページ (巡回) */
    int dir = delta > 0 ? 1 : -1, n = delta > 0 ? delta : -delta;
    for (int k = 0; k < n; k++) {
        int c = m->name_cur + dir;
        while (c >= 0 && c <= NAME_CELL_OK && !name_cell_stop(m->name_page, c)) c += dir;
        if (c < 0 || c > NAME_CELL_OK) break;          /* 両端で止まる */
        m->name_cur = c;
    }
    m->leds_dirty = 1;
}
/* パッドの色 (ユーザー指定): 文字 = 白 / 空のセル = 消灯。固定のキーは、ユーザーが 2026-12-03 に示した 4 色を
 * その並び順のまま "..." / space / "<-" / OK に割り当てる (#ABEA29 緑 / #FFBF46 黄 / #50ABCA 青 / #EA5B50 赤)。
 * それぞれ最も近いパレット色を使う。(最初の指定は "..." = 黄・space = 緑だったが、画像の並び順どおりに、と訂正された) */
#define NAME_RGB_PAGE  0xAB, 0xEA, 0x29
#define NAME_RGB_SPACE 0xFF, 0xBF, 0x46
#define NAME_RGB_BS    0x50, 0xAB, 0xCA
#define NAME_RGB_OK    0xEA, 0x5B, 0x50
static void name_render_leds(fxm_t *m) {
    uint8_t col[FXM_N_PADS];
    for (int i = 0; i < FXM_N_PADS; i++) {
        if (i < NAME_N_CHARS)          col[i] = name_cell_char(m->name_page, i) ? fxm_led_white : fxm_led_off;
        else if (i == NAME_CELL_PAGE)  col[i] = fxm_rgb_to_palette(NAME_RGB_PAGE);
        else if (i == NAME_CELL_BS)    col[i] = fxm_rgb_to_palette(NAME_RGB_BS);
        else if (i == NAME_CELL_OK)    col[i] = fxm_rgb_to_palette(NAME_RGB_OK);
        else                           col[i] = fxm_rgb_to_palette(NAME_RGB_SPACE);
    }
    fxm_leds_render_keys(&m->leds, col);
}

/* 名前が決まった (命名画面の OK → bank_pending_flush から。テスト用の set_param "sys_name_test" も呼ぶ)。UI スレッドで */
static void sys_name_commit(fxm_t *m, const char *raw) {
    int why = m->name_for;
    m->name_for = NAME_FOR_NONE;
    name_close(m);
    dlg_close(m);
    if (why == NAME_FOR_NONE) return;
    char name[FXM_BANK_NAME_LEN], line[24], actual[FXM_BANK_NAME_LEN];
    if (!fxm_bank_name_trim(raw, name)) { dlg_notice(m, "Invalid name.", 0); return; }
    int exists = fxm_bank_user_find_ci(&m->bank_roots, name, actual);
    snprintf(m->dlg_name, sizeof m->dlg_name, "%s", name);
    m->dlg_ref = m->name_ref;
    if (why == NAME_FOR_RENAME) {
        if (!strcmp(name, m->name_ref.name)) return;                       /* 変えていない */
        int self = exists && !strcmp(actual, m->name_ref.name);            /* 大文字小文字だけの変更 */
        if (exists && !self) {
            /* 上書きで消えるのがカレントバンクなら不可 (Delete と同じ) */
            if (bank_in_use(m, FXM_BANK_USER, actual)) { dlg_notice(m, "Load another bank", "first."); return; }
            dlg_name_line(line, sizeof line, actual, "");
            dlg_open(m, 1, DACT_RENAME, line, "exists. Overwrite?", 0);
            return;
        }
        m->bank_req_ref = m->name_ref;
        snprintf(m->bank_req_name, sizeof m->bank_req_name, "%s", name);
        m->bank_req = BREQ_RENAME;
        return;
    }
    /* Save to New / Factory からのコピー: 必ず確認する。同名があれば上書きの確認 */
    int act = (why == NAME_FOR_SAVE_NEW) ? DACT_SAVE : DACT_COPY_LOAD;
    if (exists && bank_in_use(m, FXM_BANK_USER, actual) && !(why == NAME_FOR_SAVE_NEW && bank_is_current(m, FXM_BANK_USER, actual))) {
        dlg_notice(m, "Load another bank", "first."); return;              /* カレントバンクを消して作り直すことになるので不可 */
    }
    if (exists) {
        dlg_name_line(line, sizeof line, actual, "");
        dlg_open(m, 1, act, line, "exists. Overwrite?", 0);
    } else {
        dlg_name_line(line, sizeof line, name, "?");
        dlg_open(m, 1, act, "Save as", line, 0);
    }
}
/* 名前の入力を始める = 命名画面を開く。Rename は既存名が入った状態で開く (新規は空) */
static void sys_name_begin(fxm_t *m, int why, const fxm_bank_ref_t *ref) {
    m->name_for = why;
    if (ref) m->name_ref = *ref;
    name_open(m, (why == NAME_FOR_RENAME && ref) ? ref->name : "");
}

/* 一覧 (階層 2) でジョグを押し込んだ */
static void sys_list_select(fxm_t *m) {
    if (m->sys_list_cur < 0 || m->sys_list_cur >= m->sys_list_n) return;
    const fxm_bank_ref_t ref = m->sys_list_row[m->sys_list_cur].ref;
    int is_new = m->sys_list_row[m->sys_list_cur].is_new;
    char line[24];
    m->dlg_ref = ref;
    snprintf(m->dlg_name, sizeof m->dlg_name, "%s", ref.name);
    switch (m->sys_list_kind) {
        case SYS_FILE_LOAD:
            if (ref.root == FXM_BANK_FACTORY) {
                /* 「このバンクは自動保存されません。User バンクとして保存し直しますか？」(SPEC §3)。画面のフォントは英数字だけ */
                dlg_open(m, 1, DACT_FACTORY, "This bank is", "Protected. Save as", "a User bank?");   /* 文言はユーザー指定 (2026-12-03) */
            } else {
                m->bank_req_ref = ref; m->bank_req = BREQ_LOAD;
            }
            break;
        case SYS_FILE_SAVE:
            if (is_new) { sys_name_begin(m, NAME_FOR_SAVE_NEW, 0); break; }
            if (!bank_is_current(m, ref.root, ref.name) && bank_in_use(m, ref.root, ref.name)) { dlg_notice(m, "Load another bank", "first."); break; }
            dlg_name_line(line, sizeof line, ref.name, "?");
            dlg_open(m, 1, DACT_SAVE, "Overwrite", line, 0);
            break;
        case SYS_FILE_RENAME:
            if (!bank_is_current(m, ref.root, ref.name) && bank_in_use(m, ref.root, ref.name)) { dlg_notice(m, "Load another bank", "first."); break; }
            sys_name_begin(m, NAME_FOR_RENAME, &ref);
            break;
        case SYS_FILE_DELETE:
            if (bank_in_use(m, ref.root, ref.name)) { dlg_notice(m, "Load another bank", "first."); break; }
            dlg_name_line(line, sizeof line, ref.name, "?");
            dlg_open(m, 1, DACT_DELETE, "Delete", line, 0);
            break;
        default: break;
    }
}
/* ダイアログで決定した。ok = 1: OK / 0: Cancel (Back も Cancel) */
static void sys_dlg_decide(fxm_t *m, int ok) {
    int type = m->dlg_type, act = m->dlg_act;
    dlg_close(m);
    if (type == 2) { m->name_for = NAME_FOR_NONE; return; }      /* 通知は閉じるだけ */
    if (act == DACT_FACTORY) {
        /* OK → 名前を付けて User バンクとして作り、それをロード。Cancel / Back → 何もせず一覧へ戻る
         * (ユーザー指定 2026-12-02: 保存先の無い状態を作らない。SPEC §3 の「Cancel → 読み取り専用でロード」は廃止) */
        if (ok) sys_name_begin(m, NAME_FOR_FACTORY_COPY, &m->dlg_ref);
        return;
    }
    if (!ok) return;
    snprintf(m->bank_req_name, sizeof m->bank_req_name, "%s", m->dlg_name);
    m->bank_req_ref = m->dlg_ref;
    if (act == DACT_SAVE)           m->bank_req = BREQ_SAVE;
    else if (act == DACT_RENAME)    m->bank_req = BREQ_RENAME;
    else if (act == DACT_DELETE)    m->bank_req = BREQ_DELETE;
    else if (act == DACT_COPY_LOAD) m->bank_req = BREQ_COPY_LOAD;
}

static void *fxm_create(const char *module_dir, const char *config_json) {
    (void)config_json;
    fxm_t *m = (fxm_t *)calloc(1, sizeof(fxm_t));
    if (!m) return 0;
    /* -1 が「無し」を意味する状態は calloc の 0 では不正なので明示する */
    m->edit_row = -1; m->common_row = -1; m->fxsel_row = -1; m->range_row = -1;
    m->pad_step_head = -1;
    m->step_sel_patch = -1;
    for (int r = 0; r < FXM_N_ROWS; r++) m->row_gate[r] = 1.f;
    m->beat_led_off_at = -1.0; m->beat_led_last_step = -1;
    m->help_lang = 1;      /* 既定は日本語 */

    m->host = g_host;
    m->sr = (g_host && g_host->sample_rate > 0) ? g_host->sample_rate : 44100;
    m->fpb = (g_host && g_host->frames_per_block > 0) ? g_host->frames_per_block : 128;
    /* 【重要】sr を決めた後で初期化する。sr=0 のまま初期化すると係数が壊れ、
     * FX Focus を動かした瞬間に出力が無音になる (v0.92 の不具合)。 */
    for (int r = 0; r < FXM_N_ROWS; r++) focus_init(&m->row_focus[r], m->sr);
    looper_init(&m->looper, m->sr);
    m->looper_settings = 0;
    /* 起動直後は Patch Mode で始める (v1.2.1)。
     * 演奏の入口はパッチ選択なので、Edit Mode から Session を押す手間を省く。 */
    m->patch_mode = 1;
    m->sys_menu = 0; m->seq_mode_direct = 0; m->punch_quantize = 0;
    m->seq_switch_pending = -1;
    m->punch_q_want = -1; m->punch_q_patch = -1;
    m->punch_q_off_next = 0; m->punch_q_on = 0;
    snprintf(m->module_dir, sizeof(m->module_dir), "%s", module_dir ? module_dir : ".");
    sfx_set_module_dir(m->module_dir);   /* Sampler のファクトリーサンプル (<module_dir>/samples) 用 (v1.9.28) */

    fxm_clock_init(&m->clk, m->sr);
    fxm_clock_set_internal_bpm(&m->clk, g_default_bpm);      /* 既定 140 BPM (v1.13.7) */
    fxm_leds_init(&m->leds, m->host);
    /* 【v1.9.32 で修正】入力履歴は FX を確保する (prepare_patch_pool / prepare_sequence_pool) より「前」に作る。
     * FX は確保した瞬間に set_history で履歴の長さを覚える (TapeStop / Reverse / Roll)。v1.9.31 までは
     * 履歴を作る前に起動時のパッチの FX を確保していたため、長さ 0 を覚えてしまい、
     * 起動時に確保された TapeStop は読み出し位置が壊れて約 -21dB の揺れる音しか出さなかった
     * (Trigger が RUN でも。モジュールを起動し直すまで直らない。後から確保された FX は正常) */
    m->hist.len = 20 * m->sr + MAX_FRAMES;
    m->histL = (float *)calloc((size_t)m->hist.len, sizeof(float));
    m->histR = (float *)calloc((size_t)m->hist.len, sizeof(float));
    m->hist.L = m->histL; m->hist.R = m->histR; m->hist.widx = 0;
    for (int r = 0; r < FXM_N_ROWS; r++) {
        m->rowHist[r].len = m->hist.len;
        m->rowHistL[r] = (float *)calloc((size_t)m->hist.len, sizeof(float));
        m->rowHistR[r] = (float *)calloc((size_t)m->hist.len, sizeof(float));
        m->rowHist[r].L = m->rowHistL[r];
        m->rowHist[r].R = m->rowHistR[r];
        m->rowHist[r].widx = 0;
    }
    pool_init(m);

    /* v1.10.0: パッチとシーケンスはバンクのフォルダから読む。どのバンクかは bank_boot が決める */
    int bank_rec_dirty = bank_boot(m);
    /* Sampler のサンプルの一覧 (bank → user → factory) を、開くバンクで作ってからパッチを読む (Phase 5) */
    m->smp_ov_patch = -1;
    {
        char sd[FXM_BANK_DIR_LEN + 16];
        bank_samples_dir(m, m->bank_dir, sd, sizeof sd);
        sfx_smp_scan(SFX_SMP_CUR, sd);
        sfx_smp_ctx_use(SFX_SMP_CUR);
    }
    fxm_store_init(&m->store, m->bank_dir[0] ? m->bank_dir : m->module_dir);
    m->store.readonly = m->bank_ro;
    if (m->bank_dir[0]) fxm_store_load(&m->store);   /* 無ければ空パッチ群のまま */
    /* 初回シードで作ったバンク: 残っている user/ のサンプルを取り込む (SPEC §8「バンクをコピーするとき」) */
    if (m->bank_boot == FXM_BANK_BOOT_SEEDED && store_rebase_samples(m, &m->store, m->bank_dir, SFX_SMP_CUR, SFX_SMP_CUR, 1) < 0)
        bank_msg_show(m, BMSG_SMP_ERR);
    /* 初回シードで Factory01 が無かった: 既定のパッチ 32 個を書いて、次の起動でもバンクとして見えるようにする */
    if (m->bank_boot == FXM_BANK_BOOT_SEEDED_EMPTY) fxm_store_save(&m->store);
    m->cur_patch = 0;
    m->work = m->store.patches[0];
    prepare_patch_pool(m, &m->work);
    /* シーケンスが参照するパッチも起動時に確保しておく。
     * オーディオスレッドからの切替は確保済みのパッチにしか行えないため、
     * これが無いと「起動直後にクロックを受けて走り出したとき、
     * 確保済みの1種類しかトリガーされない」ことになる。 */
    prepare_sequence_pool(m, m->seq_index);
    for (int k = 0; k < 4; k++) m->kamt[k] = 0.f;
    m->ext_cc = 1;                          /* 既定: K5〜K8 = CC1〜CC4 (v1.9.42。以前は K8 = CC1) */
    m->ka_patch = -1;
    m->cursor_knob = 7;
    for (int k = 0; k < 4; k++) m->slew_serial[k] = 0xFFFFFFFFu;
    /* 127 が v0.7 相当。254 = その半分の移動量。外部CCは常に128段階(仕様上の上限) */
    m->amount_steps = 254;
    m->param_steps = 200;
    m->jog_click_cc = -1;
    m->jog_click_held = 0;
    /* 起動ごとに違う並びになるよう、アドレスを種に混ぜる */
    m->color_seed = (unsigned)((uintptr_t)m >> 4) ^ 0x9E3779B9u;
    fxm_autobpm_init(&m->autobpm, m->sr);
    m->patch_active = 1;
    m->prev_patch_active = 1;
    m->prev_cur_patch = 0;
    m->prev_seq_step = -1;
    m->rec_start_step = -1;
    m->step_audition = -1;
    m->led_fast_patch = -1;
    m->audition_return = -1;
    m->aud_stack_n = 0;
    m->pv_step = -1; m->pv_patch = -1; m->pv_ret_patch = -1; m->pv_ret_active = 0;
    for (int k = 0; k < 4; k++) m->pv_lanes[k] = -1;
    for (int k = 0; k < 4; k++) m->lk_act[k] = -1;
    m->copy_src_step = -1;
    m->patch_behaviour = 0;
    m->copy_src_slot = -1;
    m->copy_src_row = -1;
    m->copy_row_src = -1;
    m->copy_src_patch = -1;
    m->bypass = 0.f;
    m->fade = 1.f;
    m->pending_patch = -1;
    m->edit_row = -1; m->fxsel_row = -1; m->range_row = -1;
    m->touched_knob = -1;
    m->session_down_time = 0.0;
    m->tap_last = -1e12;
    m->held_pad = -1;
    m->pad_step_head = -1;
    m->pad_stack_n = 0;
    seq_store_init(&m->seq, m->bank_dir[0] ? m->bank_dir : m->module_dir);
    m->seq.readonly = m->bank_ro;
    /* System Settings の既定値は必ず読み込みの「前」に置く。
     * v1.9.27〜30 は clock_out_user = 1 を読み込みの後に書いていて、MIDI Clock Out を Off で保存しても
     * 再起動すると On に戻っていた (v1.9.31 で修正) */
    m->clock_out_user = 1;     /* 既定 On */
    m->line_in_user = 1;       /* 既定 On (v1.11.0 でユーザー指示により Off から変更。v1.9.31〜v1.10.0 は Off) */
    m->view_mode = VIEW_NORMAL; view_init(&m->view, (int)m->sr);
    m->refresh_ms = 20;        /* 既定 50fps (ユーザーが実機で 80 / 40 / 20ms を比べて決定) */
    m->ng_thr_k = 0; m->ng_atk_k = NG_ATK_DEF; m->ng_hold_k = NG_HOLD_DEF; m->ng_rel_k = NG_REL_DEF;   /* Noise Gate: 既定 Off */
    m->bpm_auto = 1;           /* BPM は auto が既定 (v1.11.0、ユーザー仕様)。settings.txt の bpm_auto があればそれ */
    m->osc_vol_db = 0;         /* OSC 音量オフセット: 起動のたびに 0dB (保存しない。v1.9.38) */
    m->osc_vol_g = 1.f;
    sys_settings_load(m);      /* System Settings を復元 */
    { const subfx_class_t *gc = subfx_find("gate"); m->ng_fx = gc ? gc->create((int)m->sr) : 0; ng_apply(m); }
    /* 記録と違うバンクを開いた (記録なし / 消えていた / 初回シード) なら、開いたバンクを記録する。
     * 他の項目を既定値で上書きしないよう、必ず sys_settings_load の後で */
    if (bank_rec_dirty) sys_settings_save(m);
    poll_move_clock_output(m, 1);   /* Move 本体の MIDI Clock Out を起動時に 1 度読む (v1.9.27) */
    if (m->bank_dir[0]) seq_store_load(&m->seq);   /* sequences/ が無いバンクは初期状態のまま (SPEC §1) */
    m->seq_index = 0;
    m->seq_oneshot = -1;
    m->seq_oneshot_pending = -1;
    m->seq_step = 0;
    m->seq_phase = 0.0;
    m->swing = 0.5f;
    m->seq_cur_patch = -1;
    m->step_gate_src = -1;
    /* v1.9.12: 既定は追従しない。ui.js が SEQ_FOLLOW_HOST を送ってから決まる。
     * 既定を 1 にしていた頃は、ui.js が (クロック送出のために) 追従を切るまでの間に Move の再生を検知して
     * 勝手に走り出し、そのまま Move とずれた位置で自走していた */
    m->seq_follow_host = 0;
    m->follow_req = 0;
    m->seq_poll_count = 1;
    m->seq_lock = 0.02f;
    m->clock_out = 0;
    m->clock_out_req = 0;
    m->line_in_ok = 0;         /* ui.js が検出結果を送るまでは混ぜない */
    m->sel_patch = -1;
    m->view_patch = -1;
    m->seq_pending_prepare = -1;
    /* 初回のノブ操作で dt≈0 と判定され最大加速が掛かるのを防ぐ */
    for (int k = 0; k < 8; k++) m->knobs[k].last_time = -1e12;
    engine_apply_patch(m);
    m->leds_dirty = 1;
    logf_host(m, "freakytweaker: create_instance ok (sr=%d fpb=%d dir=%s)",
              m->sr, m->fpb, m->module_dir);
    if (!g_bank_flat_test)
        logf_host(m, "freakytweaker: bank %s/%s (boot=%d ro=%d) dir=%s",
                  m->bank_root == FXM_BANK_NONE ? "-" : fxm_bank_root_name(m->bank_root),
                  m->bank_name, m->bank_boot, m->bank_ro, m->bank_dir);
    return m;
}

static void fxm_destroy(void *inst) {
    fxm_t *m = (fxm_t *)inst;
    if (!m) return;
    save_now(m);
    if (m->seq_dirty) seq_store_save(&m->seq);
    fxm_leds_clear_all(&m->leds);
    looper_free(&m->looper);
    { const subfx_class_t *gc = subfx_find("gate"); if (gc && m->ng_fx) gc->destroy(m->ng_fx); m->ng_fx = 0; }
    /* 終了: 未保存があれば書く (もう音は出ないので構わない) */
    store_writeback(m);
    for (int i = 0; i < FXM_N_PATCHES; i++)
        if (m->save_dirty[i] || m->save_pending) fxm_store_save_one(&m->store, i);
    /* バンクを入れ替えた直後に終了した場合: 前のバンクの未保存ぶんも書く */
    if (m->bank_old_flush) bank_old_flush_step(m, 1);
    if (m->bank_rec_dirty) sys_settings_save(m);
    free(m->bank_stage);
    pool_destroy_all(m);
    free(m->histL); free(m->histR);
    for (int r = 0; r < FXM_N_ROWS; r++) { free(m->rowHistL[r]); free(m->rowHistR[r]); }
    free(m);
}

static void fxm_handle_midi(fxm_t *m, const uint8_t *msg, int len, int source) {
    if (!m || len < 1) return;
    uint8_t status = msg[0];

    /* --- realtime clock (どのソースでも受理; メインは external) --- */
    if (status >= 0xF8) {
        fxm_clock_on_realtime(&m->clk, status);
        /* 外部MIDIのトランスポートでシーケンサも動かす */
        if (status == 0xFA) {                 /* Start: 頭出しして走行 */
            m->seq_running = 1;
            m->seq_step = 0;
            m->seq_phase = 0.0;
            m->leds_dirty = 1;
        } else if (status == 0xFB) {          /* Continue */
            m->seq_running = 1;
            m->leds_dirty = 1;
        } else if (status == 0xFC) {          /* Stop */
            m->seq_running = 0;
            m->patch_active = 0;
            m->seq_rec = 0;
            m->punch_rec = 0;
            m->leds_dirty = 1;
        }
        return;
    }
    if (len < 3) return;
    uint8_t type = status & 0xF0;
    uint8_t d1 = msg[1], d2 = msg[2];

    /* 完了メッセージ ("Bank Loaded!" など) は、ボタン / パッドを押したら消す (ユーザー指定)。押したボタンの動作はそのまま行う。
     * エンコーダの回転 (ノブ CC71〜78 / ジョグ) とノブのタッチ (ノート 0〜9) は「ボタンを押した」に数えない */
    if (m->bank_msg && source == MOVE_MIDI_SOURCE_INTERNAL && d2 > 0 &&
        ((type == 0x90 && d1 >= 10) || (type == 0xB0 && !(d1 >= CC_KNOB1 && d1 <= CC_KNOB8) && d1 != CC_JOG))) {
        m->bank_msg = BMSG_NONE;
        m->leds_dirty = 1;
    }

    if (source != MOVE_MIDI_SOURCE_INTERNAL) {
        /* external/host: FX Amount CC のみ拾う (EXTERNAL=2, HOST=3) */
        if (type == 0xB0 && d1 >= (uint8_t)m->ext_cc && d1 <= (uint8_t)m->ext_cc + 3)
            { m->kamt[d1 - m->ext_cc] = (float)d2 / 127.f; m->slew_on[d1 - m->ext_cc] = 0; }
        return;
    }

    /* --- internal (Move hardware) --- */
    /* 命名画面の間、パッドはキー (画面のグリッドと 1 対 1)。パンチインやパッチ選択はしない。
     * 確認ダイアログ / 通知が重なっている間は何も入力しない */
    if (m->sys_menu && m->name_active && (type == 0x90 || type == 0x80) && d1 >= FXM_PAD_BASE && d1 < FXM_PAD_BASE + FXM_N_PADS) {
        int row = 0, col = 0;
        if (type == 0x90 && d2 > 0 && !m->dlg_type && fxm_note_to_rowcol(d1, &row, &col)) {
            int c = row * 8 + col;
            if (c == 28 || c == 29) c = NAME_CELL_SPACE;
            /* パッドで入力したら、画面のカーソルもそのセルへ動かす (ユーザー指定 2026-12-03)。空のセルへは動かさない */
            if (name_cell_stop(m->name_page, c)) m->name_cur = c;
            name_cell_press(m, c);
        }
        return;
    }
    /* ステップボタンは機種/経路によって CC でも Note でも来る。
     * パッドが Note 68-99 なのと同じ扱いで、Note 16-31 も受け付ける。 */
    if ((type == 0x90 || type == 0x80) && d1 >= CC_STEP1 && d1 <= CC_STEP16) {
        handle_step_cc(m, d1 - CC_STEP1, (type == 0x90) ? d2 : 0);
        return;
    }

    if (type == 0x90 && d2 > 0 && d1 > 7 && m->common_row >= 0) {
        /* Common 画面中のパッド押下: 範囲選択やパッチ切替はさせず、画面を閉じる。
         * v1.9.33 (ユーザー指示): Edit Mode の開始・終了パッドなら、Edit Mode に戻らず直接その端点の Morph Edit を開く
         * (以前は 1 回目で閉じるだけで、もう 1 回押す必要があった)。Delete / Copy / Shift を押している間は従来どおり閉じるだけ
         * (Delete + 開始パッド = 行のクリア などを Common 画面から誤って起こさない) */
        m->common_row = -1;
        m->leds_dirty = 1;
        int prow, pcol;
        if (!m->patch_mode && !m->delete_held && !m->copy_held && !m->shift_held && !m->session_held &&
            fxm_note_to_rowcol((int)d1, &prow, &pcol)) {
            const fxm_row_t *rw = &edit_target(m)->rows[prow];
            if (rw->start_pos >= 0 && rw->end_pos > rw->start_pos && (pcol == rw->start_pos || pcol == rw->end_pos)) {
                m->edit_row = prow;
                m->edit_endpoint = (pcol == rw->start_pos) ? 0 : 1;
            }
        }
        return;
    }
    if (type == 0x90 && d2 > 0) {
        if (d1 <= 7) {                       /* ノブタッチ (note 0..7 = ノブ1..8) */
            m->touch_mask |= 1 << d1;
            /* Delete を押しながら FX Amount のノブに触れた = そのノブのオートメーションを消す */
            if (knob_is_amount(m, (int)d1) && m->delete_held) {
                m->touched_knob = (int)d1;
                delete_with_amount_knob(m, (int)d1);
                return;
            }
            if (knob_is_amount(m, (int)d1)) m->cursor_knob = (int)d1;   /* パッドにこのノブの位置を出す */
            /* Knob Assign: Delete + K1〜K4 = その Slot を K8 (初期値) へ */
            if (m->ka_patch >= 0 && m->delete_held && d1 <= 3) {
                m->touched_knob = (int)d1;
                ka_set_knob(m, (int)d1, 7);
                return;
            }
            m->touched_knob = (int)d1;
            /* Common 画面で「一覧から選ぶ」パラメータ (Sampler の Sample) に触れたら
             * 全画面の一覧を出す。どのノブがそれに当たるかは common_target で引く
             * (v1.9.9 で先頭に Amt Curve が入り、Sampler の Sample は K1 → K2 になった) */
            m->list_open = 0;
            if (m->common_row >= 0 && d1 < 7) {
                int idx = m->active_fx[m->common_row];
                if (idx >= 0) {
                    const subfx_class_t *c = subfx_get(idx);
                    void *fx = m->fx_pool[m->common_row][idx];
                    int t = common_target(c, fx, (int)d1);
                    if (t >= 0 && fx && c->list_count && c->list_count(fx, t, 0) > 0) {
                        m->list_open = 1;
                        m->list_knob = (int)d1;
                        m->list_param = t;
                    }
                }
            }
            m->leds_dirty = 1;
            if (d1 == 7) m->leds_dirty = 1;  /* FX Amount: カーソル表示を出す */
            /* Delete + タッチ = そのパラメータを初期値へ (編集画面のみ) */
            if (m->delete_held && d1 < 7 && (m->edit_row >= 0 || m->common_row >= 0))
                reset_param_to_default(m, (int)d1);
            return;
        }
        handle_pad_press(m, d1);
        return;
    }
    if ((type == 0x90 && d2 == 0) || type == 0x80) {
        {
            /* パッドを離したら「押しっぱなし + STEP」の対象を解除する。
             * (Session を押していない通常の押下でも held_pad を立てているので、
             *  離しも同じく無条件で処理する) */
            int r3, c3;
            if (d1 > 7 && fxm_note_to_rowcol((int)d1, &r3, &c3)) {
                int p3 = r3 * 8 + c3;
                if (m->held_pad == p3) {
                    /* Step Rec 中は「パッドを押して離す = そのパッチを選ぶ」(方式3)。
                     * 離しても選択を保持し、次に押した STEP へ書き込む。 */
                    if (seq_mode_step_rec(m)) m->step_sel_patch = p3;
                    m->held_pad = -1; m->pad_step_head = -1;
                }
            }
        }
        if (d1 <= 7) m->touch_mask &= ~(1 << d1);
        if (d1 <= 7 && m->touched_knob == (int)d1) {
            m->touched_knob = -1;
            if (d1 >= 4) m->leds_dirty = 1;  /* カーソルを消す */
            if (m->list_open) { m->list_open = 0; m->leds_dirty = 1; }   /* 離したら一覧を閉じる */
        }
        {   /* パッチモードの色編集: パッドを離したら保存して解除 */
            int r2, c2;
            if (m->pad_stack_n > 0 && fxm_note_to_rowcol((int)d1, &r2, &c2)) {
                int p = r2 * 8 + c2;
                int found = -1;
                for (int i = 0; i < m->pad_stack_n; i++) if (m->pad_stack[i] == p) found = i;
                if (found >= 0) {
                    for (int i = found; i < m->pad_stack_n - 1; i++)
                        m->pad_stack[i] = m->pad_stack[i + 1];
                    m->pad_stack_n--;

                    if (m->pad_stack_n > 0) {
                        /* まだ押さえているパッドがある → そこへ戻る */
                        int top = m->pad_stack[m->pad_stack_n - 1];
                        m->held_pad = top;
                        request_patch_switch(m, top);
                        m->patch_active = 1;
                    } else {
                        m->held_pad = -1;
                        if (effective_behaviour(m) == 1) {   /* PUNCH IN: 全部離したら解除 */
                            if (m->punch_quantize && m->seq_running) {
                                if (m->punch_q_want == 1) {
                                    /* まだ鳴っていない ON がある → 先に鳴らし、
                                     * 止めるのはその次の境界にする。
                                     * こうすると境界の直前に離しても空振りしない。 */
                                    m->punch_q_off_next = 1;
                                } else {
                                    /* 鳴っている最中に離した → 次の境界で止める */
                                    m->punch_q_want = 0;
                                }
                            } else {
                                m->patch_active = 0;
                            }
                        }
                    }
                    m->leds_dirty = 1;
                    save_now(m);
                }
            }
        }
        return;
    }
    if (type == 0xB0) {
        /* ---- ヘルプ表示中の入力 ----
         * Up/Down: 8ドットずつスクロール (押しっぱなしで連続)
         * K1〜8 : 2ドット/ノッチ (加速あり)
         * ジョグ: 8ドット/ノッチ (handle_jog 側)
         * それ以外のボタン: ヘルプを閉じる (そのボタン自体の動作はしない) */
        if (m->help_open) {
            if (d1 == CC_UP || d1 == CC_DOWN) {
                int dir = (d1 == CC_DOWN) ? +1 : -1;
                if (d2 > 0) {
                    help_scroll_by(m, dir * HELP_STEP_BTN);
                    m->help_btn_dir = dir;
                    m->help_btn_next = now_samples(m) + ms_to_samples(m, 400);  /* 初回はやや待つ */
                } else if (m->help_btn_dir == dir) {
                    m->help_btn_dir = 0;
                }
                return;
            }
            if (d1 >= 71 && d1 <= 77) {                  /* K1〜K7 (K8 は FX Amount 専用) */
                int delta = decode_rel(d2);
                if (delta == 0) return;
                float acc = knob_accel(m, d1 - 71);
                int step = (int)((float)delta * HELP_STEP_KNOB * acc);
                if (step == 0) step = delta;             /* 加速<1 でも最低1ドット動かす */
                help_scroll_by(m, step);
                return;
            }
            if (d1 == 78) {
                /* K8 はヘルプ中も FX Amount として働く (スクロールには使わない) */
                handle_knob_cc(m, 7, d2);
                return;
            }
            if (d1 == CC_JOG) { handle_jog(m, d2); return; }
            /* 左右カーソルで表示言語を切り替える (左=英語 / 右=日本語)。
             * ヘルプは閉じない。 */
            if (d1 == CC_LEFT || d1 == CC_RIGHT) {
                if (d2 > 0) {
                    m->help_lang = (d1 == CC_LEFT) ? 0 : 1;
                    m->leds_dirty = 1;
                }
                return;
            }
            if (d1 == CC_HELP && !m->shift_held) { /* ヘルプボタンはトグルとして下で処理する */ }
            else if (d2 > 0) {
                /* 他のボタンの押下 → ヘルプを閉じる。そのボタンの動作は行わない */
                m->help_open = 0;
                m->help_btn_dir = 0;
                m->leds_dirty = 1;
                return;
            } else {
                return;                                  /* 離しは無視 */
            }
        }

        /* ---- Knob Assign 画面中の入力 (v1.9.42。System Settings と同じ扱い) ----
         * ノブ・ジョグ・ヘルプ・Delete (K1〜K4 を K8 へ戻す修飾キー)・Shift (Shift + パッドで対象切替) 以外の
         * ボタンを押したら閉じる (そのボタンの動作はしない)。ノブに触れながらの + / − は値の操作 */
        if (m->ka_patch >= 0 && type == 0xB0 && d2 > 0) {
            int is_knob  = (d1 >= 71 && d1 <= 78);
            int is_jog   = (d1 == CC_JOG);
            int is_help  = (d1 == CC_HELP);
            int is_delete = (d1 == CC_DELETE);
            int is_shift = (d1 == CC_SHIFT);
            int is_step  = ((d1 == CC_UP || d1 == CC_DOWN) && m->touched_knob >= 0 && m->touched_knob <= 3);
            if (!is_knob && !is_jog && !is_help && !is_delete && !is_shift && !is_step) {
                m->ka_patch = -1;
                m->leds_dirty = 1;
                return;
            }
        }

        /* ---- System Settings 中の入力 (v1.10.0 Phase 2: ジョグだけで操作する。SPEC §4) ----
         *   ジョグ回転 = 項目移動 / 値の変更、ジョグ押し込み = 決定 / 値編集の開始・確定、Back = 1 階層戻る (最上段で閉じる)、
         *   Delete + ジョグ押し込み = 既定値へ。ノブ 1〜8 と + / − での操作は廃止 (ノブは FX Amount だけが従来どおり効く)。
         *   それ以外のボタンは従来どおり「閉じるだけ」(そのボタンの動作はしない)。ヘルプ (Mute) / Delete / Shift は閉じない */
        if (m->sys_menu && type == 0xB0) {
            if (d1 == CC_JOG) { sys_jog_turn(m, decode_rel(d2)); return; }
            if (m->jog_click_cc >= 0 && d1 == (uint8_t)m->jog_click_cc) {
                if (d2 > 0) sys_jog_press(m);
                return;                       /* タップテンポ / 長押し (BPM auto) にはしない */
            }
            if (d1 == CC_BEHAVIOUR && d2 > 0) { sys_back(m); return; }
            int is_knob  = (d1 >= 71 && d1 <= 78);
            int is_help  = (d1 == CC_HELP);
            int is_delete = (d1 == CC_DELETE);   /* Delete + ジョグ押し込みの修飾キー */
            int is_shift = (d1 == CC_SHIFT);     /* Shift + Mute で閉じるための修飾キー */
            if (!is_knob && !is_help && !is_delete && !is_shift && d2 > 0) {
                m->sys_menu = 0; m->sys_edit = 0;
                m->dlg_type = 0; m->name_for = 0; m->name_active = 0; m->name_commit_req = 0;
                if (m->sys_level == 2) m->sys_level = 1;
                m->leds_dirty = 1;
                return;
            }
        }

        /* ---- Looper Settings 画面中の入力 ----
         * K1〜3 とジョグ以外のボタンを押したら閉じる (そのボタンの動作はしない)。
         * ヘルプ (Mute) だけは残す — 将来ここにヘルプ画像を出すため。 */
        if (m->looper_settings && type == 0xB0) {
            int is_knob  = (d1 >= 71 && d1 <= 78);
            int is_jog   = (d1 == CC_JOG);
            int is_help  = (d1 == CC_HELP);
            if (!is_knob && !is_jog && !is_help && d2 > 0) {
                m->looper_settings = 0;
                /* v1.10.0 (ユーザー仕様): Shift + Mute は Looper Settings からでも System Settings へ。
                 * Shift は従来どおりここで閉じて飲み込むので、「その Shift がまだ押されている」ことだけ覚える */
                if (d1 == CC_SHIFT) m->ls_shift = 1;
                m->leds_dirty = 1;
                return;
            }
        }

        /* ---- Common 編集画面中の入力 ----
         * K1〜K7 とジョグ以外の**あらゆるボタン押下**で閉じる (Shift 単体は除く)。
         * Shift+Track のトグルは handle_track_cc 側で処理するので、
         * Shift 押下中の Track はここで閉じずに通す。 */
        if (m->common_row >= 0 && d2 > 0) {
            int is_knob = (d1 >= 71 && d1 <= 78);
            int is_jog  = (d1 == CC_JOG);
            int is_shift = (d1 == CC_SHIFT);
            /* Delete は「Delete + K1〜7 でパラメータを初期値へ」の修飾キーなので、
             * Common 画面を閉じない (Morph 画面と同じ操作にする) */
            int is_delete = (d1 == CC_DELETE);
            /* ヘルプはどの画面からでも開ける。Common 画面も閉じない
             * (閉じてしまうと Common 画面のヘルプが読めない) */
            int is_help = (d1 == CC_HELP);
            int is_track = (d1 >= CC_TRACK1 && d1 <= CC_TRACK1 + 3) || (d1 >= 40 && d1 <= 43);
            /* ノブに触れながらの + / − は値の操作なので閉じない (v1.9.9) */
            int is_step = ((d1 == CC_UP || d1 == CC_DOWN) && m->touched_knob >= 0 && m->touched_knob < 7);
            if (!is_knob && !is_jog && !is_shift && !is_delete && !is_help && !is_step &&
                !(is_track && m->shift_held)) {
                m->common_row = -1;
                m->leds_dirty = 1;
                /* そのボタン自体の動作は行わない (誤操作防止)。
                 * Track も同様に「閉じるだけ」にする。押した時点で閉じ、
                 * 離したときのミュートも起こさないよう、押下を記録しておく。
                 * (以前は Track だけ通常処理へ流していたため、離した時点で
                 *  ミュートがかかってしまった) */
                if (is_track) {
                    int track = (d1 >= CC_TRACK1 && d1 <= CC_TRACK1 + 3) ? (3 - (d1 - CC_TRACK1)) : -1;
                    if (track >= 0) {
                        m->track_held[track] = 1;
                        m->track_used_as_modifier[track] = 1;   /* 離しても何もしない */
                    }
                }
                return;
            }
        }

        if (m->jog_click_cc >= 0 && d1 == (uint8_t)m->jog_click_cc) {
            if (d2 > 0) {
                m->jog_click_held = 1;
                m->jog_click_turned = 0;
                m->jog_down_time = now_samples(m);
                m->jog_longpress_done = 0;
                /* FX選択中は押した瞬間に確定する (従来どおり)。
                 * 確定でFX選択を抜けるので、この押し込みはBPM微調整にも
                 * タップにも使わない。 */
                if (m->fxsel_row >= 0) {
                    handle_jog_click(m);
                    m->jog_click_turned = 1;   /* 離してもタップにしない */
                }
            } else {
                /* 回さず・長押しでもないときだけタップテンポ */
                if (m->jog_click_held && !m->jog_click_turned &&
                    !m->jog_longpress_done && m->fxsel_row < 0)
                    handle_tap_tempo(m);
                m->jog_click_held = 0;
            }
            return;
        }
        switch (d1) {
            /* 左右カーソルでの Behaviour 切替は Mute ボタンへ移管した (v0.37) */
            case CC_LOOP:
                m->loop_held = d2 > 0;
                if (d2 > 0) {
                    if (m->delete_held) {
                        /* Delete + Loop: 録音済みのループを消す */
                        looper_clear(&m->looper);
                        m->leds_dirty = 1;
                    } else if (m->shift_held) {
                        /* Shift + Loop: Looper Settings 画面 */
                        m->looper_settings = !m->looper_settings; m->ka_patch = -1;
                        m->leds_dirty = 1;
                    } else {
                        /* 録音を始める (走行中は次に頭へ戻ったとき)。
                         * 長さは今の BPM から決まるので、先にテンポを渡す。 */
                        looper_set_tempo(&m->looper, fxm_effective_bpm(m, 0));
                        looper_trigger(&m->looper, m->seq_running);
                        m->leds_dirty = 1;
                    }
                }
                return;
            case CC_SAMPLING:
                m->sampling_held = d2 > 0;
                return;
            case CC_COPY:
                m->copy_held = d2 > 0;
                if (!m->copy_held) m->copy_src_step = -1;
                if (!m->copy_held) {          /* 離したらコピー元の選択を解除 */
                    m->copy_src_slot = -1;
                    m->copy_src_row = -1;
                    m->copy_row_src = -1;
                    m->copy_src_patch = -1;
                }
                return;
            case CC_DELETE:
                /* Shift + Delete = 現在のシーケンスを初期化する。
                 * 走行中でも使えるようにして、演奏中に作り直せるようにする。 */
                if (d2 > 0 && m->shift_held && allow_seq_edit(m)) {
                    seq_pattern_t *p = seq_current(m);
                    for (int i = 0; i < SEQ_STEPS; i++) seq_clear_gate(p, i);
                    m->seq_dirty = 1;
                    m->leds_dirty = 1;
                    seq_store_save(&m->seq);
                    m->seq_dirty = 0;
                    return;
                }
                m->delete_held = d2 > 0;
                if (d2 > 0 && !in_edit_mode(m) && m->ka_patch < 0) {
                    /* Delete を押した時点で、いま ON になっている FX を強制的に切る。
                     * v1.9.42: Knob Assign 画面では「Delete + K1〜K4 で K8 へ」の修飾キーなので切らない。
                     * 「とりあえず素通しに戻したい」瞬間の非常口 (v1.4.3)。
                     * クォンタイズ待ちのキューも捨てる (あとから鳴り出さないように)。
                     * v1.9.10: Patch Mode / Patch Select (走行中を含む) のときだけ。Edit Mode では
                     * Delete を修飾キー (Delete + Track / パッドで FX クリアなど) に使うので切らない */
                    m->patch_active = 0;
                    m->toggle_user_on = 0;
                    m->punch_q_want = -1;
                    m->punch_q_off_next = 0;
                    m->punch_q_on = 0;
                    m->leds_dirty = 1;
                }
                /* 先に FX Amount のノブへ触れていたなら、そのノブのオートメーションを消す (どのモードでも) */
                if (d2 > 0) {
                    int hit = 0;
                    for (int k = 4; k < 8; k++)
                        if ((m->touch_mask & (1 << k)) && knob_is_amount(m, k)) { delete_with_amount_knob(m, k); hit = 1; }
                    if (hit) return;
                    /* Knob Assign: K1〜K4 に触れてから Delete = その Slot を K8 へ */
                    if (m->ka_patch >= 0 && m->touched_knob >= 0 && m->touched_knob <= 3) { ka_set_knob(m, m->touched_knob, 7); return; }
                }
                return;
            case CC_SESSION: {
                /* 押しっぱなし = PATCH SELECT。
                 * 短く押して離す(SESSION_TAP_MS以内) = PATCH MODE をラッチ。
                 * 2度押しから変更 (v0.37)。 */
                int down = d2 > 0;
                if (down) {
                    m->session_held = 1;
                    m->session_used_as_modifier = 0;
                    m->session_suppress_tap = 0;
                    m->session_down_time = now_samples(m);
                    /* 別画面へ遷移する操作は、今の画面を即キャンセルして
                     * そちらを優先表示する (表示と内部状態の不一致を防ぐ) */
                    if (m->fxsel_row >= 0) { m->fxsel_row = -1; m->leds_dirty = 1; }
                    if (m->edit_row >= 0) { m->edit_row = -1; m->leds_dirty = 1; save_now(m); }
                    if (m->patch_mode) {
                        /* パッチモード中のShift押下 → 通常モードへ戻る。
                         * 【v1.5】Behaviour はそのまま保つ。以前は Toggle へ戻していたが、
                         * Punch-In で組んでいる最中に Edit Mode を覗くだけで
                         * 設定が変わってしまい、戻すたびに掛け直す必要があった。
                         * パッチは自動で ON にしない。OFF にした FX が勝手に
                         * 鳴り出すのは事故のもとなので、有効化は明示操作に委ねる。 */
                        m->patch_mode = 0;
                        m->held_pad = -1;
                        /* 押した瞬間に解除したので、離したときの短押し判定で
                         * 再びラッチしないようにする。
                         * session_used_as_modifier はパッド操作でも立つため、
                         * ラッチ抑止専用のフラグを分けて持つ。 */
                        m->session_suppress_tap = 1;
                        m->leds_dirty = 1;
                        return;
                    }
                } else {
                    m->session_held = 0;
                    m->held_pad = -1;
                    m->pad_stack_n = 0;
                    if (!m->session_used_as_modifier && !m->session_suppress_tap) {
                        /* 押していた時間が短ければ PATCH MODE へ入る */
                        double held = now_samples(m) - m->session_down_time;
                        if (held <= ms_to_samples(m, SESSION_TAP_MS))
                            m->patch_mode = 1;
                    }
                }
                m->leds_dirty = 1;
                return;
            }
            case CC_SHIFT:
                m->shift_held = d2 > 0;
                m->ls_shift = 0;
                if (!m->shift_held) m->shift_turned = 0;
                m->leds_dirty = 1;
                return;
            case CC_BEHAVIOUR:
                m->behaviour_held = d2 > 0;
                /* PATCH MODE 中に、押すたび TOGGLE ↔ PUNCH IN。
                 * 走行中でも Rec が消えていれば切り替えられる (v1.3)。
                 * Rec 点灯中は Punch-In 固定なので受け付けない。 */
                if (d2 > 0 && m->patch_mode && !(m->seq_running && (m->seq_rec || m->punch_rec))) {
                    m->patch_behaviour = m->patch_behaviour ? 0 : 1;
                    if (m->patch_behaviour == 1) {
                        m->patch_active = 0;   /* PUNCH IN の既定は全解除 */
                        m->held_pad = -1;
                        m->toggle_user_on = 0;
                    }
                    m->leds_dirty = 1;
                }
                return;
            case CC_LEFT:
            case CC_RIGHT: {
                int dir = (d1 == CC_LEFT) ? -1 : +1;
                /* 押している間、100msごとに1ずつ動かし、800msで±8に達して止まる。
                 * 一気に±8だと大きすぎて拍合わせに使いにくかった。 */
                if (d2 > 0) {
                    m->nudge_dir = dir;
                    m->bpm_nudge = (float)dir;      /* 押した瞬間に1段目 */
                    m->nudge_next = now_samples(m) + ms_to_samples(m, NUDGE_STEP_MS);
                } else if (m->nudge_dir == dir) {
                    m->nudge_dir = 0;
                    m->bpm_nudge = 0.f;             /* 離したら即座に戻る */
                }
                m->leds_dirty = 1;
                return;
            }
            case CC_UP:
            case CC_DOWN: {
                /* ノブに触れながら + (Up) / − (Down) = その値を最小単位で動かす。押しっぱなしでリピート。
                 * ノブに触れていなければ OSC の音量オフセット (Edit Mode / Morph Edit / Patch Mode のときだけ。v1.9.38) */
                int dir = (d1 == CC_UP) ? +1 : -1;
                if (d2 > 0) {
                    if (step_btn_allowed(m)) {
                        step_touched_knob(m, dir);
                        m->step_btn_dir = dir;
                        m->step_btn_knob = m->touched_knob;
                        m->step_btn_next = now_samples(m) + ms_to_samples(m, STEP_BTN_DELAY_MS);
                    } else if (osc_vol_allowed(m)) {
                        osc_vol_step(m, dir);
                        m->vol_btn_dir = dir;
                        m->vol_btn_next = now_samples(m) + ms_to_samples(m, STEP_BTN_DELAY_MS);
                    }
                } else {
                    if (m->step_btn_dir == dir) m->step_btn_dir = 0;
                    if (m->vol_btn_dir == dir) m->vol_btn_dir = 0;
                }
                m->leds_dirty = 1;
                return;
            }
            case CC_HELP:
                m->back_held = d2 > 0;
                if (d2 > 0) {
                    if (m->shift_held || m->ls_shift) {
                        /* ls_shift = Looper Settings を Shift で閉じた直後 (その Shift は押されたまま)。
                         * Shift + Mute = System Menu の開閉 (v1.3.1)。
                         * Shift + STEP2 だとパターン 2 を選べなくなるので移した。 */
                        m->sys_menu = !m->sys_menu; m->ka_patch = -1;
                        if (m->sys_menu) {
                            /* v1.10.0 (ユーザー仕様): どの画面にいても、元の画面の状態を消して System Settings へ移る。
                             * 閉じても元の画面 (FX Select / Morph Param Edit / Common / Looper Settings) へは戻らない。
                             * Edit Mode / Patch Mode の別 (patch_mode) はそのまま */
                            m->fxsel_row = -1;
                            if (m->edit_row >= 0) { m->edit_row = -1; save_now(m); }   /* Session で抜けるときと同じ */
                            m->common_row = -1;
                            m->range_row = -1; m->range_start_tmp = -1;
                            m->list_open = 0;
                            m->looper_settings = 0;
                            m->leds_dirty = 1;
                        }
                        m->ls_shift = 0;
                        m->sys_edit = 0;      /* 階層とカーソルは覚えたまま。値の編集だけは終える */
                        m->dlg_type = 0; m->name_for = 0; m->name_active = 0; m->name_commit_req = 0;
                        if (m->sys_level == 2) m->sys_level = 1;   /* バンク一覧は覚えない (中身が変わりうる) */
                    } else {
                        /* 押すたびにヘルプの開閉を切り替える。位置は保持する。 */
                        m->help_open = !m->help_open;
                        m->help_btn_dir = 0;
                    }
                }
                m->leds_dirty = 1;
                return;
            case CC_UNDO:
                m->undo_held = d2 > 0;
                return;
            case CC_REC:
                m->step_sel_patch = -1;   /* モードが変わるので方式3の選択は解除 */
                if (d2 > 0) {
                    m->rec_held = 1;
                    /* Punch-In Rec 中なら Rec単押しで解除 */
                    if (m->punch_rec) {
                        m->punch_rec = 0;
                    } else {
                        /* 押した瞬間に Rec をトグル。
                         * この後 Play を押すと Punch-In Rec へ移る。 */
                        m->seq_rec = !m->seq_rec;
                    }
                    m->rec_start_step = -1;
                } else {
                    m->rec_held = 0;
                }
                m->leds_dirty = 1;
                return;
            case CC_PLAY:
                m->step_sel_patch = -1;   /* 同上 */
                m->toggle_user_on = 0;    /* 走行の開始/停止で持ち越さない */
                /* 停止すると seq_advance が回らず「頭に戻る」瞬間も来ないので、
                 * Looper の予約は解除する (待ち続けて録音が始まらなくなる) */
                if (d2 > 0 && m->seq_running) m->looper.armed = 0;
                /* Play は Freaky Tweaker のシーケンサ専用。
                 * button_passthrough を外してあるので Move 本体には届かず、
                 * Move標準シーケンサは動かない。 */
                if (d2 > 0) {
                    /* MIDI Clock Delay のプリロール中にもう一度 Play = 取り消す (Stop はクロック側が送る) */
                    if (m->preroll_left > 0.0) {
                        m->preroll_left = 0.0;
                        m->preroll_rec = 0;
                        m->leds_dirty = 1;
                        return;
                    }
                    /* 待機中にもう一度 Play (Rec+Play も) = 待機を取り消す */
                    if (m->play_armed) {
                        m->play_armed = 0;
                        m->play_armed_rec = 0;
                        m->leds_dirty = 1;
                        return;
                    }
                    /* 停止中に押したとき、Move が再生中なら、Move の次の小節の頭まで待つ (v1.9.12)。
                     * 小節の頭を過ぎた直後でも、厳密に次の小節まで待つ。Move は止まっていれば今までどおり即座に */
                    if (!m->seq_running && !m->seq_follow_host) {
                        double hb = (m->host && m->host->get_beat_position) ? m->host->get_beat_position() : -1.0;
                        if (hb >= 0.0) {
                            m->play_armed = 1;
                            m->play_armed_rec = m->rec_held ? 1 : 0;
                            m->play_armed_beat = (floor(hb / 4.0) + 1.0) * 4.0;
                            m->leds_dirty = 1;
                            return;
                        }
                    }
                    /* MIDI Clock Delay がマイナス: 先にクロックを走らせ、その時間が経ってからシーケンスを走らせる (v1.9.23) */
                    if (!m->seq_running && m->clock_out && m->clock_delay_ms < 0 && m->step_audition < 0) {
                        m->preroll_total = (double)(-m->clock_delay_ms) * 0.001 * (double)m->sr;
                        m->preroll_left = m->preroll_total;
                        m->preroll_rec = m->rec_held ? 1 : 0;
                        m->leds_dirty = 1;
                        return;
                    }
                    if (m->rec_held) {
                        /* Rec + Play = Punch-In Rec。
                         * 停止中なら走らせ、走行中ならそのまま録音へ入る。 */
                        m->punch_rec = 1;
                        m->rec_start_step = -1;
                        if (!m->seq_running) {
                            m->seq_running = 1;
                            m->seq_step = 0;
                            m->seq_phase = 0.0;
                            m->seq_pos = 0.0;
                        }
                    } else {
                        m->seq_running = !m->seq_running;
                        m->seq_by_follow = 0;
                        if (m->seq_running) {
                            m->seq_step = 0;
                            m->seq_phase = 0.0;
                            m->seq_pos = 0.0;
                        } else {
                            m->host_lock = 0;
                            /* 停止したら録音も終わる */
                            m->patch_active = 0;
                            m->seq_rec = 0;
                            m->punch_rec = 0;
                        }
                    }
                    m->leds_dirty = 1;
                }
                return;
            case CC_JOG: handle_jog(m, d2); return;
            default: break;
        }
        if (d1 >= CC_STEP1 && d1 <= CC_STEP16) {
            handle_step_cc(m, d1 - CC_STEP1, d2);
            return;
        }
        if (d1 >= CC_TRACK1 && d1 <= CC_TRACK4) {
            /* constants.mjs: MoveRow4=40(最下段) .. MoveRow1=43(最上段)
             * 画面表示は上から row0..row3 なので反転して対応付ける */
            handle_track_cc(m, 3 - (d1 - CC_TRACK1), d2);
            return;
        }
        if (d1 >= CC_KNOB1 && d1 <= CC_KNOB8) { handle_knob_cc(m, d1 - CC_KNOB1, d2); return; }
    }
}

static void fxm_on_midi(void *inst, const uint8_t *msg, int len, int source) {
    fxm_t *m = (fxm_t *)inst;
    if (!m || len < 1) return;
    static int logged_first = 0;
    if (!logged_first) {
        logged_first = 1;
        logf_host(m, "freakytweaker: first on_midi src=%d st=%02x", source, msg[0]);
    }
    fxm_handle_midi(m, msg, len, source);
}

/* ui.jsからの転送MIDI: "s,d1,d2;s,d1,d2;..." (10進) を内部MIDIとして処理 */
static void handle_midi_param(fxm_t *m, const char *val) {
    const char *p = val;
    while (p && *p) {
        int s = -1, d1 = 0, d2 = 0;
        if (sscanf(p, "%d,%d,%d", &s, &d1, &d2) >= 1 && s >= 0) {
            uint8_t msg[3] = { (uint8_t)s, (uint8_t)d1, (uint8_t)d2 };
            int len = (s >= 0xF8) ? 1 : 3;
            fxm_handle_midi(m, msg, len, MOVE_MIDI_SOURCE_INTERNAL);
        }
        p = strchr(p, ';');
        if (p) p++;
    }
}

/* パラメータをFXへ適用 (ブロック毎) */
/* その行の FX が Common の key を持ち、ON (>= 0.5) になっているか ("sync" / "triplet") */
static int row_common_on(const subfx_class_t *c, const fxm_row_t *rw, const char *key) {
    for (int p = 0; p < c->n_params && p < SFX_MAX_PARAMS; p++)
        if (c->params[p].common && strcmp(c->params[p].key, key) == 0)
            return rw->start_val[p] >= 0.5f;
    return 0;
}
static int row_sync_on(const subfx_class_t *c, const fxm_row_t *rw) { return row_common_on(c, rw, "sync"); }

static void apply_mapped_params(fxm_t *m) {   /* 前方宣言あり */
    float bpm = fxm_effective_bpm(m, 0);
    for (int r = 0; r < FXM_N_ROWS; r++) {
        int idx = m->active_fx[r];
        if (idx < 0) continue;
        const subfx_class_t *c = subfx_get(idx);
        void *fx = m->fx_pool[r][idx];
        if (!fx) continue;
        if (c->set_tempo) c->set_tempo(fx, bpm);
        if (c->set_swing) c->set_swing(fx, m->swing);
        if (c->set_midi_out) c->set_midi_out(fx, midi_tool_send, m);
        if (c->set_mute) c->set_mute(fx, m->row_mute[r] ? 1 : 0);
        if (c->set_phase) c->set_phase(fx, m->seq_pos, m->seq_running);
        int vslot = row_return_slot(m, r);
        int sslot = row_send_slot(m, r);
        int np = c->n_params;
        for (int p = 0; p < np && p < SFX_MAX_PARAMS; p++) {
            if (p == vslot || p == sslot) continue;   /* send/return はホストが処理 */
            /* Sync のような ON/OFF は中間値に意味がないので、
             * 終端に達した時点で切り替える (線形補間だと途中で勝手にONになる) */
            float v;
            if (c->params[p].common)
                v = m->work.rows[r].start_val[p];          /* Common: モーフィングしない */
            else if (strcmp(c->params[p].key, "sync") == 0)
                v = fxm_map_switch(&m->work.rows[r], p, row_amt(m, &m->work.rows[r]));
            else if (c->params[p].syncable == 2 && row_sync_on(c, &m->work.rows[r]))
                /* Sync 中の Time (Delay / TapeEcho): 開始・終了を音符に揃えて、間は連続に (v1.9.10)。
                 * 格子の段数は Triplet で変わる (v1.9.20: 通常 12 段 / 三連符 8 段) */
            {
                /* v1.9.45: 一覧の一部だけを使う FX (Warp の LoopLen = 1/128〜1/4) はその段数で格子を作る */
                int tri = row_common_on(c, &m->work.rows[r], "triplet");
                int cnt = sfx_div_count(tri, 0);
                int lim = tri ? c->sync_div_triplet_n : c->sync_div_straight_n;
                if (lim > 0 && lim < cnt) cnt = lim;
                v = fxm_map_value_grid(&m->work.rows[r], p, row_amt(m, &m->work.rows[r]), cnt - 1);
            }
            else
                v = fxm_map_value(&m->work.rows[r], p, row_amt(m, &m->work.rows[r]));
            /* パッチが無効(素通し)の間は trigger を立てない。
             * 立てたままだと裏でRoll等が回り続け、パッチを有効にした瞬間に
             * ループの途中から鳴ってタイミングがずれる。 */
            if (!m->patch_active && strcmp(c->params[p].key, "trigger") == 0) v = 0.f;
            c->set_param(fx, p, v);
        }
        /* ゲート型FX (Dub Siren など) には有効/無効をそのまま伝える。
         * その前に、シーケンスのトリガーかどうかを渡す (Seq Trig Dly はシーケンスのときだけ。v1.9.26) */
        if (c->set_seq_trig) c->set_seq_trig(fx, m->gate_from_seq);
        if (c->set_gate) c->set_gate(fx, m->patch_active ? 1 : 0);
        {
        }
    }
}

/* end_of_chain FX として動作する。
 * 引数のバッファには「Move本体の音 + 外部入力を含む最終ミックス」が入っており、
 * これをin-placeで書き換える。generator(render_block)方式だと外部入力しか
 * 触れなかったが、この方式なら Move の内蔵音源やサンプルにもFXがかかる。 */
/* シーケンスが参照する全パッチのFXを事前確保する。
 * オーディオスレッドでの切替時に確保が発生しないようにするため、
 * シーケンス切替時とステップ編集時にMIDIスレッドから呼ぶ。 */
static void prepare_sequence_pool(fxm_t *m, int seq_index) {
    if (seq_index < 0 || seq_index >= SEQ_COUNT) return;
    const seq_pattern_t *p = &m->seq.pat[seq_index];
    for (int k = 0; k < SEQ_STEPS; k++) {
        int pt = p->steps[k].patch;
        if (pt >= 0 && pt < FXM_N_PATCHES)
            prepare_patch_pool(m, &m->store.patches[pt]);
    }
}

/* シーケンス走行中の Behaviour は Rec の状態で決まる。
 *   Rec OFF → TOGGLE   (パッドで選んで固定。もう一度押すと解除)
 *   Rec ON  → PUNCH IN (押している間だけ有効 = そのまま録音される)
 * 走行中に手動でTOGGLE/PUNCH INを切り替えられると、録音の可否と
 * パッドの効き方が別々に決まって分かりにくくなるため、一本化した。 */
/* 走行中の3モードと、その場での挙動 (v0.80 で整理):
 *
 *   Rec=OFF        … シーケンスの再生・確認。Behaviour は強制 Punch-In。
 *                    手動パンチインは可 (押している間だけ優先、離すとシーケンスへ戻る)。
 *                    シーケンス入力は不可 (Rec が OFF なのに記録されるのはおかしい)。
 *                    Session + パッド は FX を有効化せず、そのパッチを選ぶだけ。
 *   Step Rec       … ステップ入力専用。手動パンチインは不可。
 *                    入力は 3 方式 (STEP+パッド / パッド+STEP / パッド選択→STEP)。
 *   Punch-In Rec   … パンチインの記録とステップ入力の両方。
 *                    ステップ入力は「STEP 押しながらパッド」だけ (方式1)。
 *                    パッド起点の方式 2/3 はリアルタイムのパンチイン記録になる。
 */
static int seq_mode_step_rec(const fxm_t *m) { return m->seq_running && m->seq_rec && !m->punch_rec; }
static int seq_mode_punch_rec(const fxm_t *m) { return m->seq_running && m->punch_rec; }

/* 手動パンチインを受け付けるか。
 *   Rec=OFF      … 可。押している間だけ手動が優先され、離すとシーケンス制御に戻る
 *   Step Rec     … 不可 (ステップ入力専用の画面)
 *   Punch-In Rec … 可 (記録もされる)
 * 停止中は従来どおり Behaviour (Toggle / Punch-In) に従う。 */
static int allow_manual_punch(const fxm_t *m) {
    return !seq_mode_step_rec(m);
}
/* パッド起点のステップ入力 (方式 2/3) を受け付けるか */
static int allow_pad_step_input(const fxm_t *m) {
    if (!m->seq_running) return 1;             /* 停止中は従来どおり可 */
    return seq_mode_step_rec(m);               /* 走行中は Step Rec のときだけ */
}
/* パターンへのあらゆる変更 (書き込み・削除・ゲート長変更・シフト・コピー) を許可するか。
 * 走行中の Rec=OFF は「再生・確認」の画面なので、中身は一切変えさせない。 */
static int allow_seq_edit(const fxm_t *m) {
    /* 走行中でも停止中でも、Rec が点いていなければパターンを変更させない。
     * 停止中も「シーケンスの確認」の状態なので、記録も削除もできないほうが一貫する。
     * 編集したいときは Rec を点けてから。 */
    return m->seq_rec || m->punch_rec;
}

/* STEP 起点のステップ入力 (方式 1) を受け付けるか */
static int allow_step_pad_input(const fxm_t *m) {
    if (!m->seq_running) return 1;
    return seq_mode_step_rec(m) || seq_mode_punch_rec(m);
}

static int effective_behaviour(fxm_t *m) {
    /* 走行中でも Rec が消えていれば、停止中と同じく Toggle / Punch-In を選べる (v1.3)。
     * Rec 点灯中 (Step Rec / Punch-In Rec) は従来どおり Punch-In 固定。 */
    if (m->seq_running && (m->seq_rec || m->punch_rec)) return 1;
    return m->patch_behaviour;
}

/* 編集対象のパッチ。
 * 【重要】分岐するのは「シーケンスが走行を支配している間」だけ。
 * 常時 sel_patch を見ると、シーケンスを止めた後も古い選択が残り続け、
 * 通常編集が別のパッチに書き込まれてしまう
 * (v0.30で「違うFXの編集画面が出る/FX SELECTが効かない」原因になっていた)。 */
/* 表示・編集の対象パッチ番号。
 * シーケンス走行中は鳴っているパッチが目まぐるしく変わるため、
 * view_patch に固定して画面と編集が揺れないようにする。 */
static int edit_target_index(fxm_t *m) {
    if (seq_owns_transport(m) && m->view_patch >= 0 &&
        m->view_patch < FXM_N_PATCHES)
        return m->view_patch;
    return m->cur_patch;
}
static fxm_patch_t *edit_target(fxm_t *m) {
    int idx = edit_target_index(m);
    if (idx != m->cur_patch && idx >= 0 && idx < FXM_N_PATCHES)
        return &m->store.patches[idx];
    return &m->work;
}

/* 現在のシーケンスパターン (1周モード中はそちら) */
static seq_pattern_t *seq_current(fxm_t *m) {
    int idx = (m->seq_oneshot >= 0) ? m->seq_oneshot : m->seq_index;
    if (idx < 0 || idx >= SEQ_COUNT) idx = 0;
    return &m->seq.pat[idx];
}

/* 1ステップ(16分)のサンプル数。MIDIクロック優先、無ければ内部/Link BPM。 */
/* 実効BPM。FXモードでは realtime が届かないため、ホストのテンポを優先する。
 * 戻り値 synced に「外部/ホストのクロックに追従しているか」を返す。 */
/* ナッジを乗せた最終的なBPM。20-300 に収める。 */
static float fxm_apply_nudge(const fxm_t *m, float bpm) {
    float b = bpm + m->bpm_nudge;
    if (b < 20.f) b = 20.f;
    if (b > 300.f) b = 300.f;
    return b;
}

static float fxm_effective_bpm(fxm_t *m, int *synced) {
    if (m->clk.have_clock) {                     /* generator時代の経路 (念のため) */
        if (synced) *synced = 1;
        return fxm_apply_nudge(m, fxm_clock_bpm(&m->clk));
    }
    if (m->host && m->host->get_bpm) {
        float b = m->host->get_bpm();
        /* トランスポートが走っている = ホストのクロックに追従している */
        int running = (m->host->get_beat_position && m->host->get_beat_position() >= 0.0);
        if (b >= 20.f && running) {
            if (synced) *synced = 1;
            return fxm_apply_nudge(m, b);
        }
    }
    if (m->bpm_auto) {
        float b = fxm_autobpm_get(&m->autobpm);
        if (b >= 20.f) {
            if (synced) *synced = 0;
            return fxm_apply_nudge(m, b);
        }
    }
    if (synced) *synced = 0;
    return fxm_apply_nudge(m, m->clk.internal_bpm);
}

static double seq_step_samples(fxm_t *m) {
    float bpm = fxm_effective_bpm(m, 0);
    if (bpm < 20.f) bpm = 120.f;
    return (60.0 / bpm / 4.0) * m->sr;
}

/* スイングを反映したステップ長。偶数番(0起点)は伸び、奇数番は縮む。 */
static double seq_step_len(fxm_t *m, int step) {
    double base = seq_step_samples(m);
    double sw = (double)m->swing;          /* 0.5 = ストレート */
    if (sw < 0.5) sw = 0.5;
    if (sw > 0.75) sw = 0.75;
    double ratio = sw / 0.5;               /* 1.0 .. 1.5 */
    return ((step & 1) == 0) ? base * ratio : base * (2.0 - ratio);
}

/* シーケンサを frames ぶん進め、そのブロックで有効なパッチを決める */
/* シーケンサが走行中なら、パターンの中身の有無に関わらず制御を持つ。
 * 以前は「空のパターンなら手動を邪魔しない」としていたが、その場合
 * TOGGLE で選んだFXが走行中ずっと鳴り続けてしまう。
 * 走行中に「何も仕込まれていないステップ = 素通し」を徹底するため、
 * 空でも制御を持たせる (v0.41)。 */
static int seq_owns_transport(fxm_t *m) {
    return m->seq_running;
}

/* 停止中の Step Rec で STEP を押さえている間の試聴 (v1.9.47、ユーザー指定 1-B)。
 * Rec ON (Punch-In Rec ではない) で停止中に STEP を押さえると、そのステップにゲートがあれば、
 * そのパッチをそのステップのロック値 (K5〜K8 の記録。無いノブは今の値) で鳴らす。離すと元のパッチ・ON/OFF へ戻す。
 * 走行中は何も変えない (シーケンスが鳴らしている)。オーディオスレッドから毎ブロック呼ぶ */
static void step_preview_update(fxm_t *m) {
    int want = -1, patch = -1;
    if (!m->seq_running && m->step_audition < 0 &&
        !m->shift_held && !m->copy_held && !m->undo_held && !m->delete_held) {
        int f = plock_first_step(m);
        if (f >= 0) {
            patch = seq_patch_at(seq_current(m), f);
            if (patch >= 0) want = f;
        }
    }
    if (m->seq_running && m->pv_step >= 0) {
        /* 押さえたまま走り出した: 以後はシーケンスに任せる (戻さない) */
        m->pv_step = -1; m->pv_patch = -1;
        for (int k = 0; k < 4; k++) m->pv_lanes[k] = -1;
        return;
    }
    if (want >= 0) {
        if (m->pv_step < 0) {
            /* 始まり: 戻す先を覚える */
            m->pv_ret_patch = (m->pending_patch >= 0) ? m->pending_patch : m->cur_patch;
            m->pv_ret_active = m->patch_active;
        } else {
            /* 試聴中にパッドなどで元の状態が変えられたら、戻す先もそれに合わせる
             * (試聴は毎ブロック patch_active = 1 にするので、0 になっていたら誰かが消した) */
            if (!m->patch_active) m->pv_ret_active = 0;
            if (m->pending_patch >= 0 && m->pending_patch != m->pv_patch) m->pv_ret_patch = m->pending_patch;
        }
        m->pv_step = want; m->pv_patch = patch;
        seq_step_t *st = &seq_current(m)->steps[want];
        int h = seq_gate_head_of(seq_current(m), want);
        for (int k = 4; k < 8; k++) {
            int lv = (h >= 0) ? seq_current(m)->steps[h].lock[k - 4] : -1;   /* v1.9.49: ゲートのロックが先 */
            m->pv_lanes[k - 4] = (int16_t)(lv >= 0 ? lv : *seq_lane(st, k));
        }
        if (m->cur_patch != patch && m->pending_patch != patch) request_patch_switch_rt(m, patch);
        if (m->cur_patch == patch || m->pending_patch == patch) m->patch_active = 1;
        return;
    }
    if (m->pv_step >= 0) {
        /* 離した (またはゲートが消えた / Rec が消えた): 元へ戻す */
        m->pv_step = -1; m->pv_patch = -1;
        for (int k = 0; k < 4; k++) m->pv_lanes[k] = -1;
        m->patch_active = m->pv_ret_active;
        if (m->pv_ret_patch >= 0 && m->pv_ret_patch != m->cur_patch) request_patch_switch_rt(m, m->pv_ret_patch);
        m->leds_dirty = 1;
    }
}

/* v1.9.49: 再生中のパラメータロック (ユーザー指定)。シーケンスが鳴らしているゲートの頭にロックがあれば、
 * そのゲートの間 (頭から最後まで) ノブの値をロック値で上書きする (row_amt / amt_display)。kamt (ノブ・オートメーションの値) は
 * 触らないので、ゲートが終わるとロック前の値に戻る。ゲートの途中でオートメーションが kamt を動かしても、鳴るのはロック値。
 * 手動のパッド (シーケンスに制御が無いとき) と停止中は掛けない。毎ブロック */
static void gate_lock_update(fxm_t *m) {
    int16_t nl[4] = { -1, -1, -1, -1 };
    if (m->seq_running && m->seq_owns_now && m->seq_patch_active) {
        seq_pattern_t *p = seq_current(m);
        int h = seq_gate_head_of(p, m->seq_step);
        if (h >= 0) for (int k = 0; k < 4; k++) nl[k] = p->steps[h].lock[k];
    }
    for (int k = 0; k < 4; k++) if (nl[k] != m->lk_act[k]) { m->lk_act[k] = nl[k]; m->leds_dirty = 1; }
}

/* シーケンサを frames ぶん進める。
 *
 * 【設計】歩進は必ず**サンプルクロック**で行い、ホストの拍位置は
 * 「ゆっくり引き込むための基準」としてだけ使う (PLL的)。
 * get_beat_position() を毎ブロック読んでそこから位置を直接求めると、
 * 操作が激しくなったときにAPIの取得が滞ってそのまま歩進が遅れ、
 * マスターとズレていく (v0.30で実際に発生)。
 * サンプル基準なら処理の重さに影響されず、拍位置は誤差の補正にのみ効く。 */
/* USB-MIDIパケットで外部へ1バイトのリアルタイムメッセージを送る。
 *
 * 【重要】ヘッダは (cable << 4) | CIN。**外部ポートはケーブル2**。
 * ケーブル0で送るとMove内部宛てになり、外部には出ない
 * (v0.32でクロックが出なかった原因)。
 * 既存モジュールも `2 << 4 | 0x0b` の形で送っている
 * (src/modules/controller/ui.js)。
 * CIN 0x0F = 1バイトメッセージ。overtake_midi_send_external は
 * ロックフリーのリングバッファなのでオーディオスレッドから呼べる。 */
#define FXM_EXT_CABLE 2
static void clock_send(fxm_t *m, uint8_t status) {
    if (!m->host || !m->host->midi_send_external) return;
    uint8_t pkt[4] = { (FXM_EXT_CABLE << 4) | 0x0F, status, 0x00, 0x00 };
    m->host->midi_send_external(pkt, 4);
}

/* MIDI Tool からのチャンネルメッセージ送出。クロックと同じ外部ポートへ。
 * CIN は status の上位 4 ビット (Note On = 0x9 など) をそのまま使う。 */
static void midi_tool_send(void *ctx, uint8_t status, uint8_t d1, uint8_t d2) {
    fxm_t *m = (fxm_t *)ctx;
    if (!m->host || !m->host->midi_send_external) return;
    uint8_t cin = (status >> 4) & 0x0F;
    uint8_t pkt[4] = { (uint8_t)((FXM_EXT_CABLE << 4) | cin), status, (uint8_t)(d1 & 0x7F), (uint8_t)(d2 & 0x7F) };
    m->host->midi_send_external(pkt, 4);
}

/* テンポ LED (CC 21 = MoveStep6UI) を内部ポートへ送る。
 * midi_send_internal はロックフリーなのでオーディオスレッドから呼べる。 */
#define BEAT_LED_CC     21
#define BEAT_LED_ON_MS  10
/* テンポ LED は ui.js が setButtonLED で送る (DSP から直接送ると
 * シムの LED キャッシュと食い違い、届かないことがある)。
 * ここでは点灯状態を持つだけで、status の "beat" として公開する。 */
static void beat_led_send(fxm_t *m, int on) { m->beat_led_sent = on ? 1 : 0; }
static void beat_led_advance(fxm_t *m, int frames) {
    double now = now_samples(m);
    /* 消灯タイミング */
    if (m->beat_led_off_at >= 0.0 && now >= m->beat_led_off_at) {
        beat_led_send(m, 0);
        m->beat_led_off_at = -1.0;
    }
    int fire = 0;
    if (m->seq_running && m->step_audition < 0) {
        /* 走行中: STEP 1/5/9/13 (0-origin で 0/4/8/12) に入った瞬間 */
        if (m->seq_step != m->beat_led_last_step) {
            m->beat_led_last_step = m->seq_step;
            if ((m->seq_step & 3) == 0) fire = 1;
        }
        m->beat_acc = 0.0;   /* 停止中の拍カウンタは走行中に持ち越さない */
    } else {
        m->beat_led_last_step = -1;
        float bpm = fxm_effective_bpm(m, 0);
        if (bpm < 20.f) bpm = 120.f;
        double quarter = (60.0 / bpm) * m->sr;
        m->beat_acc += (double)frames;
        if (m->beat_acc >= quarter) { m->beat_acc -= quarter; fire = 1; }
    }
    if (fire) {
        beat_led_send(m, 1);
        m->beat_led_count++;
        m->beat_led_off_at = now + ms_to_samples(m, BEAT_LED_ON_MS);
    }
}

/* スイングを外した位置 (16 分単位、0..16)。偶数ステップは伸び、奇数ステップは縮む (seq_step_len と同じ比率)。
 * 送出クロックはスイングしないので、tick はこの位置から作る (v1.9.21)。 */
static double seq_straight_pos(const fxm_t *m, double pos) {
    double sw = (double)m->swing;
    if (sw < 0.5) sw = 0.5;
    if (sw > 0.75) sw = 0.75;
    double ratio = sw / 0.5;                       /* 1.0 .. 1.5 */
    int st = (int)pos;
    double f = pos - (double)st;
    double pair = (double)(st & ~1);
    return (st & 1) ? pair + ratio + f * (2.0 - ratio) : pair + f * ratio;
}

/* 24ppqn のMIDIクロックを送出する。
 * 【v1.9.21】走行中は、シーケンス自身の位置 (スイングを外したもの) が n/6 ステップを越えたブロックで n 番目の tick を送る。
 * v1.9.20 までは走行中もクロックを独立したサンプル累積で作っていたため、シーケンス側だけがずれると
 * (スイングの積算誤差、Move の小節への引き込み) 差がそのまま開いた。位置から作れば原理的にずれない。
 * さらに Start の直後に 0 番目の tick を送る。多くの機器は Start 後の最初の F8 を頭として数えるので、
 * v1.9.20 までは 1 tick ぶん (120 BPM で 20.8ms) 遅れて走らせていた。
 * 【v1.9.23】MIDI Clock Delay: クロックの位置 = シーケンスの位置 − Delay (ステップ換算)。
 *   + … シーケンスが Delay ぶん進んだところで Start と 0 番目の tick を送る
 *   − … Play でまず Start と tick を送り (プリロール)、Delay が経ってからシーケンスが走る
 * 位置の差で作るので、何分走らせても差は Delay のまま (旧 MIDI Sync Delay は累積器にオフセットを足してずれた)。
 * 走行中に値を変えるとその場で効く (+ へ回すと tick が少し止まり、− へ回すと数 tick まとめて出る) */
static void clock_out_advance(fxm_t *m, int frames) {
    /* シーケンスの位置 (スイングを外し、16 ステップの周回数で折り返さない) は、クロックを送っていなくても
     * 走り出したブロックから数えておく (+ の Delay では、クロックより先にシーケンスが走るため) */
    if (m->seq_running) {
        double sp = seq_straight_pos(m, m->seq_pos);
        if (!m->clock_trk) { m->clock_trk = 1; m->clock_laps = 0; }
        else if (sp < m->clock_prev - (double)SEQ_STEPS / 2.0) m->clock_laps++;      /* 16 → 0 の折り返し */
        else if (sp > m->clock_prev + (double)SEQ_STEPS / 2.0) m->clock_laps--;      /* 頭の直前へ戻された */
        /* クロックがまだ走っていない (= この走行の頭、または + の Delay で Start を待っている 100ms 以内) なら
         * 周回数は 0。停止と再開が同じブロックに入る (テストで 2 回続けて Play を押す等) と
         * clock_trk が前の走行の周回数を持ち越し、Start 直後に tick がまとめて出てしまうため */
        if (!m->clock_started) m->clock_laps = 0;
        m->clock_prev = sp;
        m->clock_straight = (double)m->clock_laps * (double)SEQ_STEPS + sp;
    } else {
        m->clock_trk = 0;
    }

    if (!m->clock_out) {
        if (m->clock_started) { clock_send(m, 0xFC); m->clock_started = 0; }
        return;
    }
    /* STEP押しっぱなしの一時再生ではクロックを送らない。
     * 短いStart/Stopが連発されると外部機器が混乱するため。 */
    if (m->step_audition >= 0) {
        if (m->clock_started) { clock_send(m, 0xFC); m->clock_started = 0; }
        return;
    }

    float bpm = fxm_effective_bpm(m, 0);
    if (bpm < 20.f) bpm = 120.f;
    double tick = (60.0 / bpm / 24.0) * m->sr;     /* 1 tick = 4分音符の 1/24 */
    if (tick < 1.0) tick = 1.0;
    double step_samples = tick * 6.0;              /* スイングを外した 1 ステップ (16 分) */

    /* クロックの位置 (16 分単位)。走っていなければ負 (= 送らない) */
    int prerolling = (m->preroll_left > 0.0);
    double cpos = -1.0;
    int active = 0;
    if (prerolling) {
        cpos = (m->preroll_total - m->preroll_left) / step_samples;
        active = 1;
    } else if (m->seq_running) {
        /* Move の小節に合わせて走っているとき・追従モードでは Delay を使わない */
        int d = (m->host_lock || m->seq_follow_host) ? 0 : m->clock_delay_ms;
        cpos = m->clock_straight - (double)d * 0.001 * (double)m->sr / step_samples;
        active = 1;
    }

    if (!active && m->clock_started) {
        clock_send(m, 0xFC);            /* Stop (プリロール中の取り消しも) */
        m->clock_started = 0;
        m->clock_acc = 0.0;             /* 停止中の自走は Stop から数え直す */
    }
    if (active && !m->clock_started && cpos >= 0.0) {
        clock_send(m, 0xFA);            /* Start。0 番目 (頭) の tick は下で同じブロックに送る */
        m->clock_started = 1;
        m->clock_next_tick = 0;
    }

    if (m->clock_started) {
        int guard = 0;
        while ((double)m->clock_next_tick <= cpos * 6.0 + 1e-6 && guard++ < 64) {
            clock_send(m, 0xF8);
            m->clock_next_tick++;
        }
        /* 位置が 1 拍以上飛んだ (Move の小節へ大きく合わせ直した等) ときは溜め込まずに捨てる。
         * それより小さい飛びは、その場でまとめて送って位相を保つ */
        if ((double)m->clock_next_tick < cpos * 6.0 - 24.0)
            m->clock_next_tick = (long)floor(cpos * 6.0) + 1;
        return;
    }

    /* 停止中 (と、+ の Delay で Start を待っている間): クロック自体は常時送出する。
     * 一般的なクロックマスターの挙動で、外部機器が停止中でも
     * テンポを掴んでおける。走行を待つ実装だと、Playを押すまで
     * 外部機器がテンポを知れない。 */
    m->clock_acc += (double)frames;
    int guard = 0;
    while (m->clock_acc >= tick && guard++ < 64) {
        m->clock_acc -= tick;
        clock_send(m, 0xF8);
    }
}

/* 追従するか = SEQ_FOLLOW_HOST && !クロック送出 (v1.9.13)。
 * 【重要】ui.js の set_param とオーディオは非同期で、その間にもブロックが走る。v1.9.12 までは
 * 「追従 ON → (数ブロック) → クロック送出 ON で追従 OFF」の間に Move の再生を検知して走り出し、
 * 追従が切れても seq_have_beat と拍の原点が残った。そのため起動時に勝手に走り出し、
 * その後 Play で Move の小節から走らせても、残った原点へ引き込まれて STEP 6 や 11 から始まっていた。
 * 追従が切れたら原点を捨て、追従が走らせた走行なら止める。 */
static void update_follow(fxm_t *m) {
    /* 追従するかは ui.js の要求 (clock_out_req) で決める。System Settings で送出を切った・Move が送出している
     * ときも Play の挙動 (Move の小節から走る等) は変えない (v1.9.27) */
    int f = (m->follow_req && !m->clock_out_req) ? 1 : 0;
    if (m->seq_follow_host && !f) {
        m->seq_have_beat = 0;
        if (m->seq_by_follow && m->seq_running) {
            m->seq_running = 0;
            m->seq_patch_active = 0;
            m->leds_dirty = 1;
        }
        m->seq_by_follow = 0;
    }
    m->seq_follow_host = f;
}

static void seq_advance(fxm_t *m, int frames) {
    double adv = (double)frames;       /* このブロックでシーケンスを進めるサンプル数 */
    /* --- MIDI Clock Delay のプリロール (v1.9.23): 残りが尽きたサンプルからシーケンスを走らせる --- */
    if (m->preroll_left > 0.0) {
        if (!m->clock_out || m->seq_running) {
            m->preroll_left = 0.0;         /* クロック送出を切った / 別の経路で走り出した */
        } else {
            m->preroll_left -= (double)frames;
            if (m->preroll_left > 0.0) return;
            adv = -m->preroll_left;        /* 走り出してからこのブロックの終わりまで */
            m->preroll_left = 0.0;
            m->seq_running = 1;
            m->seq_by_follow = 0;
            m->seq_step = 0;
            m->seq_phase = 0.0;
            m->seq_pos = 0.0;
            if (m->preroll_rec) { m->punch_rec = 1; m->rec_start_step = -1; }
            m->preroll_rec = 0;
            m->leds_dirty = 1;
        }
    }
    /* --- Play のクォンタイズ: Move の小節の頭を待つ (待機中だけは毎ブロック拍位置を読む) --- */
    if (m->play_armed) {
        double hb = (m->host && m->host->get_beat_position) ? m->host->get_beat_position() : -1.0;
        if (hb < 0.0 || m->seq_running) {
            /* 待機中に Move が止まった (または別の経路で走り出した) → 待機を取り消す */
            m->play_armed = 0; m->play_armed_rec = 0; m->leds_dirty = 1;
        } else {
            float bpm = fxm_effective_bpm(m, 0);
            if (bpm < 20.f) bpm = 120.f;
            double half_block = (double)frames * 0.5 * (double)bpm / 60.0 / (double)m->sr;   /* 半ブロックぶんの拍 */
            /* 小節の頭に一番近いブロックで走り出す (ずれは最大で半ブロック = 約 1.5ms) */
            if (hb + half_block >= m->play_armed_beat) {
                m->play_armed = 0;
                m->seq_running = 1;
                m->seq_step = 0;
                m->seq_phase = 0.0;
                double pos = (hb - m->play_armed_beat) * 4.0;
                m->seq_pos = pos > 0.0 ? pos : 0.0;
                m->host_lock = 1;
                m->host_lock_origin = m->play_armed_beat;
                m->seq_have_beat = 0;        /* 追従モードの原点が残っていても使わない */
                m->seq_by_follow = 0;
                m->seq_poll_count = 8;
                if (m->play_armed_rec) { m->punch_rec = 1; m->rec_start_step = -1; }
                m->play_armed_rec = 0;
                m->leds_dirty = 1;
            }
        }
    }

    /* --- ホストのトランスポート状態を間引いて確認する --- */
    int host_running = -1;          /* -1 = 不明 */
    double host_beat = -1.0;
    if ((m->seq_follow_host || m->host_lock) && m->host && m->host->get_beat_position) {
        if (--m->seq_poll_count <= 0) {
            m->seq_poll_count = 8;  /* 約23ms毎。毎ブロック呼ばない */
            host_beat = m->host->get_beat_position();
            host_running = (host_beat >= 0.0) ? 1 : 0;
        }
    }
    /* Move の小節に合わせて走り出したあと Move が止まったら、合わせるのをやめて自走に戻る */
    if (m->host_lock && host_running == 0) m->host_lock = 0;

    /* ここから下の「Move が走り出したら頭出し / 止まったら停止」は追従モードだけ
     * (host_lock で拍位置を読んでいるときに反応すると、走り出した位置を上書きしてしまう) */
    if (m->seq_follow_host && host_running == 1) {
        if (!m->seq_have_beat) {
            /* 走り始め: 原点を合わせて頭出しする */
            m->seq_have_beat = 1;
            m->seq_running = 1;
            m->seq_by_follow = 1;
            m->seq_beat_origin = host_beat;
            m->seq_pos = 0.0;
            m->seq_step = 0;
            m->leds_dirty = 1;
        }
    } else if (m->seq_follow_host && host_running == 0 && m->seq_have_beat) {
        m->seq_have_beat = 0;
        m->seq_running = 0;
        m->seq_patch_active = 0;
        m->leds_dirty = 1;
        return;
    }

    if (!m->seq_running) {
        m->seq_patch_active = 0;
        m->host_lock = 0;
        return;
    }

    /* --- サンプルクロックで自走 (スイングを反映) ---
     * 【v1.9.21】ブロックをステップの境目で分けて、それぞれのステップの長さで進める。
     * v1.9.20 までは「ブロック先頭のステップの長さ」でブロック全体を進めていたため、スイング中は
     * 境目をまたぐたびに次のステップを違う長さで進め、その誤差が補正されずに溜まっていた
     * (実測: 120 BPM・Swing 60% で 10 分後に送出クロックより 878ms 先行。ユーザーの実機でも Swing 58% でずれた)。 */
    {
        double left = adv;
        int guard = 0;
        while (left > 0.0 && guard++ < 64) {
            int st = (int)m->seq_pos;
            double step_len = seq_step_len(m, st);
            if (step_len < 1.0) step_len = 1.0;
            double need = ((double)(st + 1) - m->seq_pos) * step_len;   /* このステップの終わりまでのサンプル数 */
            if (need > left) { m->seq_pos += left / step_len; left = 0.0; }
            else { m->seq_pos = (double)(st + 1); left -= need; }
        }
    }

    /* --- 拍位置で補正 (取得できたときだけ) ---
     * 追従モード (seq_follow_host) と、Move の小節で走り出したとき (host_lock) の両方 */
    if (host_running == 1 && (m->seq_have_beat || m->host_lock)) {
        double origin = m->host_lock ? m->host_lock_origin : m->seq_beat_origin;
        double target = (host_beat - origin) * 4.0;
        if (target >= 0.0) {
            /* target は増え続けるが seq_pos は 0..16 で折り返すので、
             * 誤差も同じ周期で折り返してから比べる。
             * (これをしないと1周ごとに16ずつ誤差が開いて見える) */
            double err = target - m->seq_pos;
            err = fmod(err, (double)SEQ_STEPS);
            if (err > SEQ_STEPS / 2.0) err -= SEQ_STEPS;
            if (err < -SEQ_STEPS / 2.0) err += SEQ_STEPS;
            m->diag_err_last = err;
            m->diag_host_beat = host_beat;
            if (err > m->diag_err_max) m->diag_err_max = err;
            if (-err > m->diag_err_max) m->diag_err_max = -err;
            /* スイングは意図的に拍からずらすものなので、
             * 補正は「小節単位の大きなズレ」だけを対象にする。 */
            double tol = (m->swing > 0.505f) ? 2.0 : 1.0;
            if (m->seq_lock <= 0.f) {
                /* lock=0: ホスト拍位置を完全に無視して自走する。
                 * ホスト側の拍位置が操作で揺れる場合の切り分け/回避用。 */
            } else if (err > tol || err < -tol) {
                m->seq_pos = target;          /* 大きくずれたら即合わせる */
            } else {
                m->seq_pos += err * (double)m->seq_lock;
            }
        }
    }

    while (m->seq_pos >= (double)SEQ_STEPS) m->seq_pos -= (double)SEQ_STEPS;
    if (m->seq_pos < 0.0) m->seq_pos = 0.0;

    int step = (int)m->seq_pos;
    if (step >= SEQ_STEPS) step = SEQ_STEPS - 1;
    if (step != m->seq_step) {
        m->seq_step = step;
        m->step_serial++;
        m->leds_dirty = 1;
        /* Punch-In Quantize: 周期の境界で、キューの内容を効かせる。
         * 刻みは 1/16 〜 1bar (punch_q_steps が STEP 数を返す)。
         *
         *   ON のキュー          → 鳴らす。離されていれば次の境界で止める
         *   OFF のキューだけ     → 止める
         *
         * 押した回数を順に追うのではなく「最後にどうなったか」で決めるので、
         * 連打しても遅れが溜まらない。 */
        int qn = punch_q_steps(m);
        if (qn > 0 && (m->seq_step % qn) == 0) {
            if (m->punch_q_want == 1) {
                /* 【重要】すでに鳴っていても、新しい ON のキューなら
                 * いったんゲートを落としてから上げ直す。
                 * Sampler のように「ゲートの立ち上がり」で発音する FX は、
                 * patch_active が 1 のままだと再トリガーされず、
                 * 連打しても 1 回しか鳴らない。 */
                if (m->patch_active) retrigger_gate_fx(m);
                request_patch_switch_rt(m, m->punch_q_patch);
                m->patch_active = 1;
                m->punch_q_on = 1;
                /* 鳴らす前に離されていたら、止めるのは次の境界 */
                m->punch_q_want = m->punch_q_off_next ? 0 : -1;
                m->punch_q_off_next = 0;
            } else if (m->punch_q_want == 0) {
                m->patch_active = 0;
                m->punch_q_on = 0;
                m->punch_q_want = -1;
            }
        }

        if (step == 0) {
            /* バンクのロード待ち: 次の小節の頭 = ここで入れ替える (この後の処理は新しいバンクのパターンで進む) */
            if (m->bank_next_ready) bank_swap_rt(m);
            looper_on_seq_start(&m->looper);     /* 予約されていれば録音開始 */
            if (m->seq_switch_pending >= 0) {    /* Standard: 1 周の頭でパターン切替 */
                m->seq_index = m->seq_switch_pending;
                m->seq_switch_pending = -1;
                m->seq_oneshot = -1;
                m->leds_dirty = 1;
            }
            if (m->seq_oneshot >= 0) {           /* 1周終わった → 元へ */
                m->seq_index = m->seq_oneshot_return;
                m->seq_oneshot = -1;
            }
            if (m->seq_oneshot_pending >= 0) {   /* 1巡の頭から差し替え */
                m->seq_oneshot_return = m->seq_index;
                m->seq_oneshot = m->seq_oneshot_pending;
                m->seq_oneshot_pending = -1;
            }
        }
    }
    m->seq_phase = m->seq_pos - (double)step;

    int p = seq_patch_at(seq_current(m), m->seq_step);
    m->seq_cur_patch = p;
    m->seq_patch_active = (p >= 0);

    /* ゲートの先頭に到達した瞬間を記録する。
     * 同じパッチを隙間なく並べた場合、patch_active も cur_patch も変わらないため
     * 切り替わり検出だけでは Trigger が再度立ち上がらない。
     * ゲート頭では必ず演奏状態をリセットして、毎回頭から効くようにする。 */
    m->seq_gate_head = (p >= 0 && seq_current(m)->steps[m->seq_step].patch >= 0);
    /* FX Amount のオートメーション: 記録があるステップに来たら反映する。
     * Rec を押しながらノブを回している最中は、手の操作を優先して上書きしない。 */
    for (int k = 4; k < 8; k++) {      /* v1.9.42: ノブごとの記録 */
        int a = *seq_lane(&seq_current(m)->steps[m->seq_step], k);
        if (a >= 0 && !(m->sampling_held && (m->touch_mask & (1 << k)))) {
            float to = (float)a / 1000.f;
            double len = slew_ratio(m->slew_k) * seq_step_samples(m);
            if (len < 1.0) {
                m->kamt[k - 4] = to;           /* Slew 0%: これまでどおり (ステップの間は毎ブロックこの値にする) */
                m->slew_on[k - 4] = 0;
            } else if (m->slew_serial[k - 4] == m->step_serial) {
                continue;                      /* このステップの移動は始めた (移動中 / 着いた / 手で止めた) */
            } else if (m->kamt[k - 4] == to) {
                m->slew_serial[k - 4] = m->step_serial;
                m->slew_on[k - 4] = 0;
            } else {
                m->slew_serial[k - 4] = m->step_serial;
                /* Automation Slew (v1.9.43、ユーザー指定): ステップの頭で、いまの値 (1 つ前の値。移動中ならその途中の値) から
                 * このステップの値へ向けて、1 ステップの x% の時間をかけて直線で着く */
                m->slew_from[k - 4] = m->kamt[k - 4];
                m->slew_to[k - 4] = to;
                m->slew_pos[k - 4] = 0.0;
                m->slew_len[k - 4] = len;
                m->slew_on[k - 4] = 1;
            }
            m->leds_dirty = 1;
        }
    }
}

/* 次の周回 (STEP 16 → 1 をまたいだ先) で使われるパターン。seq_advance の step 0 の処理と同じ順で決める */
static seq_pattern_t *seq_next_lap(fxm_t *m) {
    int idx = m->seq_index, osh = m->seq_oneshot;
    if (m->seq_switch_pending >= 0) { idx = m->seq_switch_pending; osh = -1; }
    if (osh >= 0) { idx = m->seq_oneshot_return; osh = -1; }
    if (m->seq_oneshot_pending >= 0) osh = m->seq_oneshot_pending;
    int use = (osh >= 0) ? osh : idx;
    if (use < 0 || use >= SEQ_COUNT) use = 0;
    return &m->seq.pat[use];
}

/* --- 先読み発音 (v1.9.25) ---
 * Seq Trig Dly がマイナスの行 (Sampler / MIDI Note) は、シーケンスのゲートの頭より |Delay| ms 早く鳴らす。
 * 走行中にこの先のステップを見て、ゲートの頭まで |Delay| ms を切ったブロックで FX の prefire を呼ぶ。
 * 手動のパッド・停止中・STEP の一時再生では呼ばない (先読みできないので従来どおり即時)。
 *   A. 頭のパッチ = いま読み込まれているパッチ (cur_patch) … 有効 / 無効 (空きステップ) どちらでもそのまま呼ぶ
 *   B. 別のパッチで、いま素通し (空きステップ) … そのパッチへ先に切り替えてから呼ぶ (素通し中なので音は変わらない。
 *      前のパッチの余韻が |Delay| ぶん早く切れる)
 *   C. 別のパッチが鳴っている最中 (ゲートが隙間なく続く) … 切り替えると前のパッチが早く切れるので、先読みしない (頭で即時) */
static void seq_prefire(fxm_t *m) {
    if (!m->seq_running || m->step_audition >= 0 || !m->seq_owns_now) return;
    float bpm = fxm_effective_bpm(m, 0);
    if (bpm < 20.f) bpm = 120.f;
    double step_ms = 60000.0 / (double)bpm / 4.0;                  /* スイングを外した 16 分 */
    double sw = (double)m->swing;
    if (sw < 0.5) sw = 0.5;
    if (sw > 0.75) sw = 0.75;
    double ratio = sw / 0.5;
    double s_now = seq_straight_pos(m, m->seq_pos);
    double now = now_samples(m);
    for (int j = 1; j <= 8; j++) {
        int kk = m->seq_step + j;                                  /* 16 以上 = 次の周回 */
        double start = (double)(kk & ~1) + ((kk & 1) ? ratio : 0.0);
        double dt_ms = (start - s_now) * step_ms;
        if (dt_ms <= 0.0) continue;
        if (dt_ms > 100.0) break;                                  /* Seq Trig Dly は -100ms まで */
        const seq_pattern_t *pat = (kk >= SEQ_STEPS) ? seq_next_lap(m) : seq_current(m);
        int P = pat->steps[kk % SEQ_STEPS].patch;
        if (P < 0 || P >= FXM_N_PATCHES) continue;
        double target = now + dt_ms * 0.001 * (double)m->sr;       /* ゲートの頭の時刻 */
        for (int r = 0; r < FXM_N_ROWS; r++) {
            const fxm_patch_t *pp = (P == m->cur_patch) ? &m->work : &m->store.patches[P];
            const fxm_row_t *rw = &pp->rows[r];
            int idx = subfx_index_of(rw->fx_id);
            if (idx < 0 || idx >= FXM_MAX_FX) continue;
            const subfx_class_t *c = subfx_get(idx);
            if (!c->prefire) continue;
            float dly = 0.f;
            for (int q = 0; q < c->n_params && q < SFX_MAX_PARAMS; q++)
                if (c->params[q].common && !strcmp(c->params[q].key, "trigdly")) dly = (rw->start_val[q] - 0.5f) * 200.f;
            if (dly >= 0.f || dt_ms > (double)(-dly)) continue;    /* まだ早い */
            if (fabs(target - m->pf_target[r]) < 0.5 * step_ms * 0.001 * (double)m->sr) continue;   /* この頭は済み */
            if (P != m->cur_patch) {
                if (m->patch_active || m->pending_patch >= 0) { m->pf_target[r] = target; continue; }   /* C */
                request_patch_switch_rt(m, P);                                                          /* B */
                if (m->cur_patch != P) continue;                   /* 切り替えられなかった (準備中など)。次のブロックでもう一度 */
            }
            if (m->active_fx[r] != idx || !m->fx_pool[r][idx]) continue;
            c->prefire(m->fx_pool[r][idx]);
            m->pf_target[r] = target;
        }
    }
}

/* 出口のクリップ (v1.9.30)。|x| ≤ −1 dBFS はそのまま、その上は傾き 1 で滑らかにつないで 1.0 に漸近させる */
#define OUT_CLIP_KNEE 0.8912509f           /* −1 dBFS */
static inline float out_clip(float x) {
    float a = fabsf(x);
    if (a <= OUT_CLIP_KNEE) return x;
    float y = OUT_CLIP_KNEE + (1.f - OUT_CLIP_KNEE) * tanhf((a - OUT_CLIP_KNEE) / (1.f - OUT_CLIP_KNEE));
    return x < 0.f ? -y : y;
}

static void fxm_process_block(void *inst, int16_t *io, int frames) {
    fxm_t *m = (fxm_t *)inst;
    if (!m || frames <= 0) return;
    if (frames > MAX_FRAMES) frames = MAX_FRAMES;

    fxm_clock_advance(&m->clk, frames);
    m->diag_blocks++;
    m->diag_frames += frames;
    fxm_check_longpress(m);

    /* --- シーケンサ ---
     * 手動でパッドを押している間は手動が勝つ (押下スタックが空でないとき)。
     * それ以外はシーケンスが有効なパッチを決める。
     * ステップが空の区間は素通し。 */
    /* バンクのロード待ち (2 段階目): 止まっているとき (と Audition 中) はすぐ入れ替える。
     * 走行中は seq_advance が次の小節の頭で入れ替える。Play で止めた場合も、次のブロックのここで入る */
    if (m->bank_next_ready && (!m->seq_running || m->step_audition >= 0)) bank_swap_rt(m);
    /* サンプルを取り込んだ / 別のバンクへ Save した: 一覧が替わるので、値を付け替える (Phase 5) */
    if (m->smp_remap_req) smp_remap_rt(m);
    seq_advance(m, frames);
    /* Automation Slew の移動を進める (ブロック単位。値はこのあと apply_mapped_params で使う) */
    for (int i = 0; i < 4; i++) {
        if (!m->slew_on[i]) continue;
        if (m->sampling_held && (m->touch_mask & (1 << (i + 4)))) { m->slew_on[i] = 0; continue; }   /* 記録中の手の操作が優先 */
        m->slew_pos[i] += (double)frames;
        double t = m->slew_pos[i] / m->slew_len[i];
        if (t >= 1.0) { m->kamt[i] = m->slew_to[i]; m->slew_on[i] = 0; }
        else m->kamt[i] = m->slew_from[i] + (m->slew_to[i] - m->slew_from[i]) * (float)t;
        m->leds_dirty = 1;
    }
    clock_out_advance(m, frames);
    beat_led_advance(m, frames);
    looper_set_tempo(&m->looper, fxm_effective_bpm(m, 0));
    /* パターンが空のシーケンスでは手動操作を邪魔しない。
     * 何も仕込まれていないと毎ステップ「空=素通し」になり、
     * TOGGLEで選んだパッチが離した瞬間に解除されてMOMENTARYのように見えるため。 */
    /* --- DELETE 押下中は、走行位置が通過したゲートを消す ---
     * 先頭に達したらそのゲートひとかたまり、伸長部分に達したらそこから後ろを
     * 切り落とす。走らせながら「消したいところでDeleteを押しっぱなし」にできる。 */
    /* 【削除済み】以前は「Delete 押しっぱなしで、走行が通過したステップを消す」
     * 機能があったが、次の理由で外した:
     *   - Shift + Delete でパターン全体を一括削除できる
     *   - Delete + FX Amount タッチ (オートメーション消去) と押し方がぶつかる
     * 個別のステップは Delete + STEP で消せる。 */

    /* --- リアルタイム録音 ---
     * 走行中にRecが点いている間、パンチインを「押していた長さ」ごと
     * ゲートとして記録する。押した瞬間の位置を起点にし、ステップが進むたびに
     * ゲートを伸ばし、離した時点で確定する。 */
    if (m->punch_rec && m->seq_running) {
        int held = (m->pad_stack_n > 0) ? m->pad_stack[m->pad_stack_n - 1] : -1;

        if (held >= 0 && held < FXM_N_PATCHES) {
            if (m->rec_start_step < 0 || held != m->rec_patch) {
                /* 押し始め (またはパンチイン先の変更) → 新しいゲートを開始 */
                m->rec_start_step = m->seq_step;
                m->rec_patch = held;
                m->rec_len = 1;
                seq_set_gate(seq_current(m), m->rec_start_step,
                             m->rec_start_step, m->rec_patch);
                m->seq_dirty = 1;
                m->leds_dirty = 1;
            } else if (m->seq_step != m->prev_seq_step) {
                /* 押しっぱなしでステップが進んだ → ゲートを1つ伸ばす */
                if (m->rec_len < SEQ_STEPS) {
                    m->rec_len++;
                    int end = m->rec_start_step + m->rec_len - 1;
                    while (end >= SEQ_STEPS) end -= SEQ_STEPS;
                    seq_set_gate(seq_current(m), m->rec_start_step, end, m->rec_patch);
                    m->seq_dirty = 1;
                    m->leds_dirty = 1;
                }
            }
        } else if (m->rec_start_step >= 0) {
            m->rec_start_step = -1;      /* 離した → ゲート確定 */
        }
    } else if (m->rec_start_step >= 0) {
        m->rec_start_step = -1;
    }

    /* パッドを押している間は手動(パンチイン)が優先。
     * 離すとシーケンスの制御に戻る。
     * ただし Step Rec 中は手動パンチインを受け付けないので、パッドを押していても
     * シーケンスに制御を渡し続ける (パッドはステップ入力のためのもの)。 */
    /* クォンタイズ待ちの ON/OFF が残っている間は、シーケンスに制御を渡さない。
     * 渡すと空ステップで patch_active が 0 に上書きされ、
     * 「押したのに鳴らない」ことがある (v1.3.9)。 */
    /* キューが残っている間と、鳴っている間は、シーケンスに制御を渡さない。
     * 渡すと空ステップで patch_active が 0 に上書きされ、鳴らない。 */
    int q_busy = punch_q_steps(m) > 0 && ((m->punch_q_want >= 0) || m->punch_q_on);
    int seq_owns = seq_owns_transport(m) && !q_busy &&
                   (m->pad_stack_n == 0 || !allow_manual_punch(m));
    m->seq_owns_now = seq_owns;
    /* シーケンスが鳴らしているときだけ 1。手動のパッド・Punch-In Quantize のキュー・Toggle で自分で ON にしたもの・停止中は 0 */
    m->gate_from_seq = (seq_owns && m->seq_running && m->seq_patch_active && m->step_audition < 0) ? 1 : 0;
    if (seq_owns) {
        if (m->seq_patch_active) {
            if (m->seq_cur_patch != m->cur_patch && m->pending_patch < 0)
                request_patch_switch_rt(m, m->seq_cur_patch);
            m->patch_active = 1;
            /* シーケンスのゲートが鳴らした時点で、TOGGLE の「ユーザーが ON にした」
             * 状態は終わりにする (v1.9.0)。
             * 残したままだと、この後の空ステップで下の `!toggle_user_on` が効かず、
             * **シーケンスが鳴らしたパッチ**が ON のまま居座る。
             * 空のシーケンスで Toggle → Undo+STEP (1 周再生) → 空のシーケンスへ復帰、
             * の流れで原音が戻らなかった原因 (最後に鳴ったのが Roll / TapeStop /
             * Gate などだと無音になる)。下のコメントの意図
             * 「ユーザーが自分で ON にしたものだけ続ける」に合わせる。 */
            m->toggle_user_on = 0;
            /* 【表示は追従させない】
             * シーケンスが鳴らすパッチは目まぐるしく変わるので、画面や
             * パッド表示をそれに追従させると、デフォルト画面でも編集画面でも
             * 表示がステップ毎に切り替わって操作できない。
             * 表示対象(view_patch)が未設定のときだけ初期値として拾い、
             * 以後はユーザーがパッドで選んだときにのみ更新する。 */
            if (m->view_patch < 0) m->view_patch = m->seq_cur_patch;
        } else if (effective_behaviour(m) == 1) {
            /* PUNCH IN: 空のステップは素通し */
            m->patch_active = 0;
        } else {
            /* TOGGLE: 空のステップではユーザーが選んだ状態を保つ (v1.3.7)。
             * 一律に 0 にしていたため、走行中は Toggle を選んでも
             * Punch-In と同じ挙動になっていた。
             * ただし、シーケンスが鳴らしたパッチはそのまま残さない
             * (ユーザーが自分で ON にしたものだけ続ける)。 */
            if (!m->toggle_user_on) m->patch_active = 0;
        }
    }

    /* パッチが解除された瞬間、確保済みFXの演奏状態を定常へ戻す。
     * 素通し中もFXは回り続けるため、例えばTapeStopは停止途中の状態のまま
     * スピンアップに StopSpd ぶんの時間がかかる。その途中で選び直すと
     * 中間状態から始まってしまうので、解除時に即座に戻しておく。
     * 入力履歴は消さない (消すと選び直した瞬間に効果がかからなくなる)。
     * オーディオスレッドで呼ぶが、release は状態変数を書くだけで確保は行わない。 */
    /* 呼ぶ条件は2つ:
     *   (a) パッチが解除された (素通しに戻った)
     *   (b) 別のパッチへ切り替わった
     * (b) が無いと、Reverse/TapeStop を隙間なくステップに並べたときに
     * patch_active が 1 のまま連続するため Trigger が再度立ち上がらず、
     * 2つ目以降が発火しない。切り替わりの瞬間に演奏状態だけ戻すことで、
     * 毎回きちんと頭から効く (入力履歴は保持したまま)。 */
    step_preview_update(m);   /* 停止中の Step Rec: 押さえている STEP のパッチを試聴 (v1.9.47) */
    gate_lock_update(m);      /* 再生中のゲートのパラメータロック (v1.9.49) */
    int gate_restart = (m->seq_gate_head && m->seq_step != m->prev_seq_step);
    if ((m->prev_patch_active && !m->patch_active) ||
        (m->patch_active && m->cur_patch != m->prev_cur_patch) ||
        gate_restart) {
        for (int r = 0; r < FXM_N_ROWS; r++) {
            for (int i = 0; i < subfx_count() && i < FXM_MAX_FX; i++) {
                void *fx = m->fx_pool[r][i];
                if (!fx) continue;
                const subfx_class_t *c = subfx_get(i);
                if (c->release) c->release(fx);
            }
        }
    }
    /* patch_active の**立ち上がり**では、ゲート型 FX にそれを伝える。
     * 同じパッチを OFF → ON すると request_patch_switch は何もせず、
     * apply_mapped_params も走らないので、set_gate(1) が届かなかった
     * (MIDI Note が Toggle で鳴らない原因。v1.6.1)。
     * 立ち下がりは上の release 経路と apply_mapped_params が面倒を見る。 */
    if (m->patch_active && !m->prev_patch_active) {
        for (int r = 0; r < FXM_N_ROWS; r++) {
            int idx = m->active_fx[r];
            if (idx < 0) continue;
            const subfx_class_t *c = subfx_get(idx);
            void *fx = m->fx_pool[r][idx];
            if (fx && c->set_seq_trig) c->set_seq_trig(fx, m->gate_from_seq);
            if (fx && c->set_gate) c->set_gate(fx, 1);
        }
    }
    m->prev_patch_active = m->patch_active;
    m->prev_cur_patch = m->cur_patch;
    m->prev_seq_step = m->seq_step;

    /* FX Amountカーソル: タッチ中は即座に最大、離したらフェードアウト(約450ms)。
     * 変化している間はLEDを描き直す。 */
    {
        int show = ((m->touch_mask >> 4) & amount_knob_mask(m)) && m->fxsel_row < 0
                    && !m->patch_mode && !m->session_held;
        float prev = m->cursor_level;
        if (show) {
            m->cursor_level = 1.f;
        } else if (m->cursor_level > 0.f) {
            float tau = 0.225f;
            m->cursor_level -= (float)frames / (tau * (float)m->sr);
            if (m->cursor_level < 0.f) m->cursor_level = 0.f;
        }
        if (m->cursor_level != prev) m->leds_dirty = 1;
    }

    /* 入力 = 渡されたバッファ (Move本体の音 + MEバス) */
    const float k = 1.f / 32768.f;
    for (int n = 0; n < frames; n++) {
        m->dryL[n] = io[2 * n] * k;
        m->dryR[n] = io[2 * n + 1] * k;
    }

    /* ヘルプ: Up/Down 押しっぱなしの連続スクロール */
    if (m->help_open && m->help_btn_dir != 0) {
        double now = now_samples(m);
        while (now >= m->help_btn_next) {
            help_scroll_by(m, m->help_btn_dir * HELP_STEP_BTN);
            m->help_btn_next += ms_to_samples(m, HELP_BTN_REPEAT_MS);
        }
    }

    /* ノブ + / −: 押しっぱなしのリピート。ノブから指を離した・画面が変わったら止める */
    if (m->step_btn_dir != 0) {
        if (m->touched_knob != m->step_btn_knob || !step_btn_allowed(m)) {
            m->step_btn_dir = 0;
        } else {
            double now = now_samples(m);
            int guard = 0;
            while (now >= m->step_btn_next && guard++ < 8) {
                step_touched_knob(m, m->step_btn_dir);
                m->step_btn_next += ms_to_samples(m, STEP_BTN_REPEAT_MS);
            }
            if (now >= m->step_btn_next) m->step_btn_next = now + ms_to_samples(m, STEP_BTN_REPEAT_MS);
        }
    }

    /* OSC 音量 + / −: 押しっぱなしのリピート (ノブの + / − と同じ間隔)。画面が変わったら止める */
    if (m->vol_btn_dir != 0) {
        if (!osc_vol_allowed(m) || step_btn_allowed(m)) {
            m->vol_btn_dir = 0;
        } else {
            double now = now_samples(m);
            int guard = 0;
            while (now >= m->vol_btn_next && guard++ < 8) {
                osc_vol_step(m, m->vol_btn_dir);
                m->vol_btn_next += ms_to_samples(m, STEP_BTN_REPEAT_MS);
            }
            if (now >= m->vol_btn_next) m->vol_btn_next = now + ms_to_samples(m, STEP_BTN_REPEAT_MS);
        }
    }

    /* ナッジを段階的に進める (100msごとに1、±8で頭打ち) */
    if (m->nudge_dir != 0) {
        double now = now_samples(m);
        while (now >= m->nudge_next && fabsf(m->bpm_nudge) < 8.f) {
            m->bpm_nudge += (float)m->nudge_dir;
            m->nudge_next += ms_to_samples(m, NUDGE_STEP_MS);
            m->leds_dirty = 1;
        }
        if (fabsf(m->bpm_nudge) > 8.f) m->bpm_nudge = (float)(m->nudge_dir * 8);
    }

    /* 共有入力履歴へ原音を書く。パッチの有効/無効に関係なく常時。
     * (行ごとの履歴は、各行の入力ソースが決まった時点で書く) */
    for (int n = 0; n < frames; n++) {
        m->histL[m->hist.widx] = m->dryL[n];
        m->histR[m->hist.widx] = m->dryR[n];
        if (++m->hist.widx >= m->hist.len) m->hist.widx = 0;
    }


    /* Line In を合流させる (System Settings の Line In = On のときだけ。既定は v1.11.0 から On)。
     * 【経緯】v1.9.27 までは常に合流させていたが、Move の Sampling 画面のモニターを On にしていると外部入力は既に
     * 最終ミックスに入っていて、同じ音が 2 回足された (約 +5dB。ユーザーの実機)。v1.9.28 で削除し、v1.9.31 で
     * 「モニターを使わずにモジュールで入力を拾いたい」ときのための設定として戻した (ユーザー指示)。
     * ケーブル接続を検出しているときだけ混ぜる (未接続時の audio_in は内蔵マイクで、スピーカーとフィードバックするため) */
    if (m->line_in_user && m->line_in_ok && m->host && m->host->mapped_memory) {
        const int16_t *in = (const int16_t *)(m->host->mapped_memory + m->host->audio_in_offset);
        if (m->ng_thr_k > 0 && m->ng_fx) {
            /* Noise Gate (v1.11.0): Line In の音だけをゲートに通してから足す。Off (ng_thr_k == 0) のときは通さない */
            const subfx_class_t *gc = subfx_find("gate");
            for (int n = 0; n < frames; n++) { m->ngL[n] = in[2 * n] * k; m->ngR[n] = in[2 * n + 1] * k; }
            if (gc) gc->process(m->ng_fx, m->ngL, m->ngR, frames);
            for (int n = 0; n < frames; n++) { m->dryL[n] += m->ngL[n]; m->dryR[n] += m->ngR[n]; }
        } else {
        for (int n = 0; n < frames; n++) {
            m->dryL[n] += in[2 * n] * k;
            m->dryR[n] += in[2 * n + 1] * k;
        }
        }
    }

    /* Auto BPM は常時検出しておく (auto へ切り替えた瞬間から使える)。
     * 【重要】Line In を合流させた**後**に置くこと (v1.9.19)。以前は合流の前にあったため、
     * Line In につないだ外部の音を一切聞いておらず、auto にしても初期 BPM のまま動かなかった。
     * Looper の出力は混ぜない (ループの自分の音でテンポを決めてしまわないように) */
    fxm_autobpm_process(&m->autobpm, m->dryL, m->dryR, frames);

    /* Looper は FX の**前**に掛ける。
     * 「原音とループを混ぜたもの」が FX チェーンへ入るので、ループにも FX が乗る。
     * 【重要】Line In を合流させた**後**に置くこと。
     * ここより前だと Looper が Line In を録れず、Mix を上げても
     * Line In の音がそのまま残って「何も変わらない」ように聞こえる。
     * 共有履歴 (上) には Looper を通す前の音を書く。ループの出力が履歴に
     * 混ざると、Roll や TapeStop が自分の出力を掴んでしまうため。 */

    looper_set_tempo(&m->looper, fxm_effective_bpm(m, 0));
    looper_process(&m->looper, m->dryL, m->dryR, frames);

    /* --- 入力レベルの常時監視 (v1.9.0) ---
     * Gate (effgate) は「過去 1 小節の平均音量」を基準に切る。FX 側だけで測ると、
     * パンチインした瞬間 (= インスタンスの確保直後、または reset 直後) は
     * 平均が 0 から始まり、Threshold も 0 → 最初の 1 小節ほど効果がかからない。
     * そこでホストが FX の有無に関係なく常時測っておき、FX には
     * set_input_level で「今の平均」を渡して初期値にさせる。
     * 測る対象は FX チェーンへ入る音 (Line In / Looper 合流後の原音)。
     * 窓・検出方法は effgate と同じ (max(|L|,|R|) の二乗を 1 小節で平均)。 */
    {
        float mbpm = fxm_effective_bpm(m, 0);
        if (mbpm < 20.f) mbpm = 120.f;
        float a = 1.f - expf(-1.f / (4.f * 60.f / mbpm * (float)m->sr));
        float ms = m->in_mean_sq;
        for (int n = 0; n < frames; n++) {
            float in = fmaxf(fabsf(m->dryL[n]), fabsf(m->dryR[n]));
            ms += a * (in * in - ms);
        }
        m->in_mean_sq = ms;
    }

    apply_mapped_params(m);
    seq_prefire(m);           /* Seq Trig Dly がマイナスの行: ゲートの頭を先読みして早く鳴らす (v1.9.25) */

    /* --- 解除後も「まだ鳴らしたい」FX がいるか (PitchShifter の Bend(Fall)) ---
     * いる間は、**パッチ全体を有効なときと同じに扱う** (v1.9.7)。
     * 素通しへのクロスフェードを待たせるだけでは足りない: 余韻を持つ行 (has_tail / Send / OSC) は
     * 解除と同時に入力を 0 にされるので、その行が Bend(Fall) 中の行と繋がっていると
     * (例: PitchShifter の後ろに Delay(Insert)) チェーンごと無音になる。
     * 実機で「Fall の時間ぶん無音になり、戻り切ってから音が出る」と報告された不具合。
     * 判定はブロックごとに 1 回。ここは apply_mapped_params の後なので、
     * set_gate(0) が届いた直後の状態で判定できる (解除したブロックから効く)。 */
    int hold_rel = 0;
    if (!m->patch_active) {
        for (int r = 0; r < FXM_N_ROWS && !hold_rel; r++) {
            int idx = m->active_fx[r];
            if (idx < 0) continue;
            const subfx_class_t *c = subfx_get(idx);
            void *fx = m->fx_pool[r][idx];
            if (fx && c->hold_release && c->hold_release(fx)) hold_rel = 1;
        }
    }
    /* 以降、音声経路は「有効」として扱う (表示・LED・シーケンサは patch_active のまま) */
    const int audio_active = m->patch_active || hold_rel;

    /* 確保済みだが今アクティブでない履歴系FXにも、原音を流し込んで
     * バッファを最新に保つ。これにより、どのタイミングでパッチを選んでも
     * TapeStop/Roll/BeatRepeat が「その瞬間から」正しく効く。
     * 出力は捨てる (スクラッチバッファで処理する)。 */
    for (int r = 0; r < FXM_N_ROWS; r++) {
        for (int i = 0; i < subfx_count() && i < FXM_MAX_FX; i++) {
            if (i == m->active_fx[r]) continue;
            void *fx = m->fx_pool[r][i];
            if (!fx) continue;
            const subfx_class_t *c = subfx_get(i);
            if (!c->keeps_history) continue;
            memcpy(m->primeL, m->dryL, (size_t)frames * sizeof(float));
            memcpy(m->primeR, m->dryR, (size_t)frames * sizeof(float));
            c->process(fx, m->primeL, m->primeR, frames);
        }
    }

    /* --- シグナルフロー ---------------------------------------------
     * ・FX未アサインの行は「無いもの」として完全にスキップする
     * ・insertタイプFX(in_gain/out_gainを持つ) は、直前の「有効な行」の
     *   出力にインサートする。インサート先はミックスから外れる。
     *   row0 のinsertは常に原音にインサートする。
     * ・sendタイプFX(send/returnを持つ) は常に原音から分岐し、ミックスに加算
     * ・ミュートの扱いは行の種類で変わる:
     *     insert行のミュート … その行をバイパス(信号は素通りして次へ)
     *     send行/原音行のミュート … その行の出力は無音。
     *       そこにインサートしている行にも無音が渡る(接続先は変えない)
     * ----------------------------------------------------------------- */
    int consumed[FXM_N_ROWS] = { 0 };
    /* v1.9.37: OSC 由来のチェーン。OSC (Sound Generator) 行と、その出力を入力に受ける行 (Insert の連なり) に立つ。
     * パッチ無効中、OSC 行へ入る外部入力は 0 に絞られるので、このチェーンを流れるのは OSC の余韻だけになる。
     * その余韻は後ろの Insert FX を通したまま鳴らし続ける (ユーザー指示: 外部入力はすぐ素通し、OSC は余韻が消えるまで FX を通す) */
    int derived[FXM_N_ROWS] = { 0 };
    float osc_g_next = m->osc_vol_g;   /* OSC 行が複数でも同じ追従をするよう、ブロックの最後に一度だけ進める */
    int produced[FXM_N_ROWS] = { 0 };   /* ミックス候補になった行 */
    memset(m->tailL, 0, (size_t)frames * sizeof(float));
    memset(m->tailR, 0, (size_t)frames * sizeof(float));

    /* パッチ切替の swap はブロック先頭でだけ行う (フェードが 0 に達した次のブロック)。
     * こうすると、このブロックの行処理は最初から新パッチの FX で走り、
     * 出力は fade=0 から滑らかに立ち上がる。 */
    if (m->sw_state == SW_SWAP) {
        m->cur_patch = m->pending_patch;
        m->pending_patch = -1;
        m->work = m->store.patches[m->cur_patch];
        engine_apply_patch(m);
        /* 切り替わりの release (演奏状態を定常へ戻す) はここで行う (v1.9.25)。
         * 以前は次のブロックで「cur_patch が変わった」を見て release していたため、ここの apply_mapped_params の
         * set_gate(1) で 1 発鳴らした 3ms 後に、release → set_gate(1) でもう 1 発鳴っていた
         * (鳴っているパッチから隙間なく Sampler / MIDI Note のパッチへ移るとき。MIDI Note に release を足して表に出た) */
        if (m->patch_active) {
            for (int r = 0; r < FXM_N_ROWS; r++)
                for (int i = 0; i < subfx_count() && i < FXM_MAX_FX; i++) {
                    void *fx = m->fx_pool[r][i];
                    if (!fx) continue;
                    const subfx_class_t *c = subfx_get(i);
                    if (c->release) c->release(fx);
                }
            m->prev_cur_patch = m->cur_patch;
        }
        apply_mapped_params(m);
        m->fade = 0.f;
        m->sw_state = SW_FADE_IN;
    }

    /* 行ごとの入力履歴を先に進めておく。
     * 行がスキップされる場合 (空行・ミュート・素通し) でも履歴の時間軸を
     * 止めないため。ここでは「原音」を書き、insert 行で実際の入力が
     * 判明したら下で上書きする。 */
    for (int r = 0; r < FXM_N_ROWS; r++) {
        sfx_history_t *rh = &m->rowHist[r];
        int w = rh->widx;
        for (int n = 0; n < frames; n++) {
            m->rowHistL[r][w] = m->dryL[n];
            m->rowHistR[r][w] = m->dryR[n];
            if (++w >= rh->len) w = 0;
        }
        rh->widx = w;
    }

    for (int r = 0; r < FXM_N_ROWS; r++) {
        const fxm_row_t *rw = &m->work.rows[r];
        int idx = m->active_fx[r];

        if (!row_present(m, r)) continue;          /* 空の行はスキップ */

        int is_insert = row_is_insert(m, r);
        int muted = m->row_mute[r];

        if (is_insert && muted) continue;          /* insertのミュート = バイパス */

        /* --- 入力ソースを決める --- */
        const float *sL = m->dryL, *sR = m->dryR;
        int in_derived = 0;      /* 入力が OSC 由来のチェーン (パッチ無効中は OSC の余韻だけ) */
        if (is_insert) {
            /* 直前の「produced な行」を探す。見つからなければ原音。 */
            for (int j = r - 1; j >= 0; j--) {
                if (produced[j]) {
                    sL = m->rowL[j]; sR = m->rowR[j];
                    consumed[j] = 1;
                    in_derived = derived[j];
                    break;
                }
            }
        }

        /* この行が実際に受け取る入力を、行専用の履歴へ書く。
         * Insert 行は「直前行の出力」が入力なので、原音だけの共有履歴では
         * 中身が食い違い、Delay の Wet が原音の遅延音になってしまう。 */
        if (sL != m->dryL) {
            /* insert 行で入力が原音でない場合のみ、書いたばかりの区間を上書きする */
            sfx_history_t *rh = &m->rowHist[r];
            int w = rh->widx - frames;
            while (w < 0) w += rh->len;
            for (int n = 0; n < frames; n++) {
                m->rowHistL[r][w] = sL[n];
                m->rowHistR[r][w] = sR[n];
                if (++w >= rh->len) w = 0;
            }
        }

        /* --- ミュートの扱い ---
         * send行 … 無音を出力 (その送りを止める)
         * DRY行(FX未アサイン) … **無音にせず入力をそのまま通す**。
         *   DRY行のミュートは「音量マッピングを外す」という意味にする。
         *   無音にすると原音が消えてしまい、素通しさせたいのに何も聞こえない。 */
        int is_dry_row = (idx < 0 || !m->fx_pool[r][idx]);
        if (muted && is_dry_row) {
            memcpy(m->rowL[r], m->dryL, (size_t)frames * sizeof(float));
            memcpy(m->rowR[r], m->dryR, (size_t)frames * sizeof(float));
            produced[r] = 1;
            continue;
        }
        if (muted) {
            memset(m->rowL[r], 0, (size_t)frames * sizeof(float));
            memset(m->rowR[r], 0, (size_t)frames * sizeof(float));
            produced[r] = 1;
            continue;
        }

        /* --- FX未アサインの原音行: 音量のみ適用して素通し --- */
        if (is_dry_row) {
            float v0 = fxm_map_value(rw, 0, row_amt(m, rw));
            for (int n = 0; n < frames; n++) {
                m->rowL[r][n] = m->dryL[n] * v0;
                m->rowR[r][n] = m->dryR[n] * v0;
            }
            produced[r] = 1;
            continue;
        }

        /* --- 入力ゲイン → FX → 出力ゲイン --- */
        int sslot = row_send_slot(m, r);
        float send = (sslot >= 0) ? fxm_map_value(rw, sslot, row_amt(m, rw)) : 1.f;
        /* 余韻を残す行: Send 行 / OSC 行 / 余韻を持つ Insert (Delay 等) */
        const subfx_class_t *cls = subfx_get(idx);
        int tail_row = (!row_is_insert(m, r) || row_is_osc(m, r) || cls->has_tail);
        derived[r] = (cls->category == SFX_CAT_OSC) || in_derived;
        /* 入力が OSC の余韻だけの行は、パッチ無効中も入力を絞らない (Delay 等も余韻を受け続ける。ユーザー決定 2-A) */
        const int keep_in = in_derived;
        /* パッチ無効中は送りを 0 にして、溜まった余韻だけを鳴らし切る。
         * Insert の空間系は send スロットが無いので入力を直接 0 にする。
         * 【重要】この 0↔1 を瞬時に切り替えると、Insert の空間系 (Delay 等) では
         * 入力そのものが 1 サンプルで 0 → 原音へ飛び、Mix 0% でもプツッと鳴る。
         * 行ごとの gate_gain で 5ms かけて追従させる。 */
        float gate_target = (!audio_active && tail_row && !row_is_osc(m, r) && !keep_in) ? 0.f : 1.f;
        float ga = 1.f - expf(-1.f / (0.005f * (float)m->sr));
        /* 共有履歴から読む FX は send を 0 にしても履歴経由で鳴り続ける
         * (履歴はホストが常時書いているため)。取り込み量も 0 にする。 */
        if (cls->set_history_gain)
            cls->set_history_gain(m->fx_pool[r][idx],
                                  (!audio_active && tail_row && !row_is_osc(m, r) && !keep_in) ? 0.f : 1.f);
        for (int n = 0; n < frames; n++) {
            m->row_gate[r] += ga * (gate_target - m->row_gate[r]);
            m->tmpL[n] = sL[n] * send * m->row_gate[r];
            m->tmpR[n] = sR[n] * send * m->row_gate[r];
        }
        /* OSC は原音に足す型なので、無効中は原音(0)へ足させて出力だけ取り出す。
         * 【重要】memset で 1 サンプルに 0 へ落とすとプツッと鳴る
         * (入力音があるときのパンチインで顕著だった)。
         * 他の行と同じく row_gate で 5ms かけて絞る。 */
        if (row_is_osc(m, r)) {
            float g_target = (audio_active || keep_in) ? 1.f : 0.f;   /* 前段が OSC の余韻なら絞らない (v1.9.37) */
            for (int n = 0; n < frames; n++) {
                m->osc_in_gain[r] += ga * (g_target - m->osc_in_gain[r]);
                m->tmpL[n] *= m->osc_in_gain[r];
                m->tmpR[n] *= m->osc_in_gain[r];
            }
        }

        /* --- FX Focus: FX へ入れる帯域と、素通しする帯域に分ける ---
         * 通過帯域だけを FX に通し、阻止帯域は原音のまま後で足し戻す。
         * Send 行では「送り込む音だけを絞る」形になる (原音は別途ミックスされるため)。
         * OSC 行は入力を持たないので対象外。Flat のときは分割自体を行わない。 */
        /* Trigger 系 (Roll / BeatRepeat / Reverse / TapeStop / Warp / RhythmicGate = "trigger" パラメータを持つ Insert) が
         * OSC の後ろにあるとき、パッチ無効中は効果を止めて素通しで余韻を通す (ユーザー決定 1-B。
         * 解除で演奏状態が戻り、例えば TapeStop がもう一度止まり始めるなど、故障に見える動きになるため)。
         * 1 サンプルで切り替えるとプツッと鳴るので、FX の音 → 入力へ 5ms で寄せる */
        int trig_row = in_derived && cls->category == SFX_CAT_DEFAULT && row_slot_by_key(m, r, "trigger") >= 0;
        float byp_target = (trig_row && !audio_active) ? 1.f : 0.f;
        int use_byp = trig_row && (byp_target > 0.f || m->trig_byp[r] > 0.f);
        if (!trig_row) m->trig_byp[r] = 0.f;
        if (use_byp) {
            memcpy(m->bypL, m->tmpL, (size_t)frames * sizeof(float));
            memcpy(m->bypR, m->tmpR, (size_t)frames * sizeof(float));
        }

        int use_focus = !row_is_osc(m, r) && !focus_is_flat(rw->fx_focus);
        if (use_focus) {
            focus_split(&m->row_focus[r], rw->fx_focus, m->tmpL, m->tmpR,
                        m->tmpL, m->tmpR, m->focusL, m->focusR, frames);
        }

        /* 常時監視している入力レベルを渡す (使うのは Gate のみ。上の監視部を参照) */
        if (cls->set_input_level)
            cls->set_input_level(m->fx_pool[r][idx], m->in_mean_sq);
        /* OSC の音量オフセット (v1.9.38): OSC は入力に自分の音を足す型なので、「出力 − 入力」= OSC の音だけに掛ける */
        const int osc_gain_row = (cls->category == SFX_CAT_OSC);
        if (osc_gain_row) {
            memcpy(m->bypL, m->tmpL, (size_t)frames * sizeof(float));
            memcpy(m->bypR, m->tmpR, (size_t)frames * sizeof(float));
        }
        subfx_get(idx)->process(m->fx_pool[r][idx], m->tmpL, m->tmpR, frames);
        if (osc_gain_row) {
            const float gt = powf(10.f, (float)m->osc_vol_db / 20.f);
            float g = m->osc_vol_g;
            if (g != gt || gt != 1.f) {
                for (int n = 0; n < frames; n++) {
                    g += ga * (gt - g);
                    m->tmpL[n] = m->bypL[n] + (m->tmpL[n] - m->bypL[n]) * g;
                    m->tmpR[n] = m->bypR[n] + (m->tmpR[n] - m->bypR[n]) * g;
                }
            }
            osc_g_next = g;
        }

        /* 阻止帯域 (FX を通さなかったぶん) を戻す */
        if (use_focus) {
            for (int n = 0; n < frames; n++) {
                m->tmpL[n] += m->focusL[n];
                m->tmpR[n] += m->focusR[n];
            }
        }
        if (use_byp) {
            for (int n = 0; n < frames; n++) {
                m->trig_byp[r] += ga * (byp_target - m->trig_byp[r]);
                float b = m->trig_byp[r];
                m->tmpL[n] = m->tmpL[n] * (1.f - b) + m->bypL[n] * b;
                m->tmpR[n] = m->tmpR[n] * (1.f - b) + m->bypR[n] * b;
            }
            if (byp_target == 0.f && m->trig_byp[r] < 1e-4f) m->trig_byp[r] = 0.f;
        }

        int vslot = row_return_slot(m, r);
        float vol = 1.f;
        if (vslot >= 0) {
            float v = fxm_map_value(rw, vslot, row_amt(m, rw));
            vol = row_return_is_gain(m, r) ? sfx_out_gain(v) : v;
        }
        for (int n = 0; n < frames; n++) {
            m->rowL[r][n] = m->tmpL[n] * vol;
            m->rowR[r][n] = m->tmpR[n] * vol;
        }
        produced[r] = 1;

        /* 余韻を別に集める。send はリバーブ/ディレイの wet 出力そのもの。
         * OSC 由来のチェーンの行はここでは集めない (v1.9.37): チェーンの最後の出力を下でまとめて扱う。
         * 以前は OSC 行の生の出力を集めていたため、後ろの Insert FX (Filter 等) を通らない余韻が鳴っていた */
        if (tail_row && !derived[r]) {
            for (int n = 0; n < frames; n++) {
                m->tailL[n] += m->rowL[r][n];
                m->tailR[n] += m->rowR[r][n];
            }
        }
    }

    /* OSC 音量の追従を進める。OSC 行が無いブロックでは目標値に揃えておく (次に OSC が現れたとき古い値から滑らないように) */
    {
        int any_osc = 0;
        for (int r = 0; r < FXM_N_ROWS; r++) if (m->active_fx[r] >= 0 && subfx_get(m->active_fx[r])->category == SFX_CAT_OSC) any_osc = 1;
        m->osc_vol_g = any_osc ? osc_g_next : powf(10.f, (float)m->osc_vol_db / 20.f);
    }

    /* どの行も出力しない構成 (例: insert FXを全てミュート) では原音を通す。
     * そうしないと無音になってしまう。 */
    {
        int any = 0;
        for (int r = 0; r < FXM_N_ROWS; r++) if (produced[r] && !consumed[r]) any = 1;
        if (!any) {
            memcpy(m->rowL[0], m->dryL, (size_t)frames * sizeof(float));
            memcpy(m->rowR[0], m->dryR, (size_t)frames * sizeof(float));
            produced[0] = 1;
            consumed[0] = 0;
        }
    }

    /* mix */
    float mixL[MAX_FRAMES], mixR[MAX_FRAMES];
    memset(mixL, 0, (size_t)frames * sizeof(float));
    memset(mixR, 0, (size_t)frames * sizeof(float));

    /* Row 0 は本来「原音 (DRY)」を担う行。
     * ここに Send FX を置くと原音がミックスから消えて無音になっていた。
     * Send は「原音を残したまま重ねる」ものなので、Row 0 が Send のときは
     * 原音を別途足す (Slot 2〜4 に置いたときと同じ聞こえ方になる)。
     * Insert なら原音を加工した結果が出るので足さない。 */
    if (row_present(m, 0) && m->active_fx[0] >= 0 && !row_is_insert(m, 0)) {
        for (int n = 0; n < frames; n++) { mixL[n] += m->dryL[n]; mixR[n] += m->dryR[n]; }
    }

    /* derL/R = OSC 由来のチェーンの最後の出力 (mix の一部)。パッチ無効中は OSC の余韻を FX に通した音 */
    float derL[MAX_FRAMES], derR[MAX_FRAMES];
    memset(derL, 0, (size_t)frames * sizeof(float));
    memset(derR, 0, (size_t)frames * sizeof(float));
    for (int r = 0; r < FXM_N_ROWS; r++) {
        if (consumed[r] || !produced[r]) continue;
        for (int n = 0; n < frames; n++) {
            mixL[n] += m->rowL[r][n];
            mixR[n] += m->rowR[r][n];
        }
        if (derived[r]) {
            for (int n = 0; n < frames; n++) {
                derL[n] += m->rowL[r][n];
                derR[n] += m->rowR[r][n];
            }
        }
    }

    /* patch switch fade (10ms) */
    /* 3ms。長いとパッチ選択からFXが効き始めるまでの遅れになり、
     * Roll等のリズム系でタイミングがずれて聞こえる。 */
    float fade_step = 1.f / (0.003f * (float)m->sr);
    for (int n = 0; n < frames; n++) {
        if (m->sw_state == SW_FADE_OUT) {
            m->fade -= fade_step;
            if (m->fade <= 0.f) {
                m->fade = 0.f;
                /* 【重要】ここで swap すると、このブロックの mix は既に旧パッチの FX で
                 * 計算済みなのに fade が増え始め、旧 FX の音がフェードインしてから
                 * 次ブロックで新パッチの音へ**ブロック境界で飛ぶ** (プツッの原因)。
                 * swap はブロック先頭 (下の SW_SWAP) で行い、このブロックは 0 のまま出す。 */
                m->sw_state = SW_SWAP;
            }
        } else if (m->sw_state == SW_FADE_IN) {
            m->fade += fade_step;
            if (m->fade >= 1.f) { m->fade = 1.f; m->sw_state = SW_IDLE; }
        }
        /* SW_SWAP の間 (フェードが 0 に達してから次ブロック先頭まで) は fade=0 のまま */
        mixL[n] *= m->fade;
        mixR[n] *= m->fade;
        derL[n] *= m->fade;
        derR[n] *= m->fade;
    }

    /* パッチ無効時は外部入力をそのまま出す。
     * FX自体は回し続け(テイルの整合とCPU変動の回避)、出力だけを
     * 10msでクロスフェードして切り替える。 */
    {
        /* 上で求めた audio_active を使う (解除後も鳴らしたい FX がいる間は素通しへ切り替えない) */
        float target = audio_active ? 0.f : 1.f;
        /* 方向でフェード時間を変える:
         *   パンチイン (bypass 1→0) は 1ms で立ち上がりを速く
         *   解除       (bypass 0→1) は 3ms (Warp 解除のノイズは release 側の修正で解消したので短く戻した) */
        float bstep_out = 1.f / (0.003f * (float)m->sr);   /* 解除: bypass を上げる (3ms) */
        float bstep_in  = 1.f / (0.001f * (float)m->sr);   /* パンチイン: bypass を下げる */
        for (int n = 0; n < frames; n++) {
            if (m->bypass < target) {
                m->bypass += bstep_out;
                if (m->bypass > target) m->bypass = target;
            } else if (m->bypass > target) {
                m->bypass -= bstep_in;
                if (m->bypass < target) m->bypass = target;
            }
            /* 線形クロスフェード。
             * 等パワー (cos/sin) も試したが、Wet が原音の加工 (Filter/Saturator 等) の
             * ときに中間で約3dB膨らむのが実機で気になった。
             * 相関の低い FX (Delay/Reverb) では線形だと中間で凹むが、
             * フェード時間を 3ms まで短くしたので目立たない。 */
            /* フェードカーブは行の FX で切り替える:
             *   Wet が原音の加工 (Filter/Saturator 等、相関が高い) … 線形 (等パワーだと中間で膨らむ)
             *   Wet が原音と無相関 (Delay/Reverb/Tape Echo 等、has_tail や Send) … 等パワー
             *     (線形だと中間で約 3dB 凹み、パンチイン/解除で「引っ込む」ように聞こえる) */
            float b = m->bypass;
            float g_fx, g_dry;
            if (m->fade_equal_power) { g_fx = cosf(b * 1.5707963f); g_dry = sinf(b * 1.5707963f); }
            else                     { g_fx = 1.f - b;             g_dry = b; }
            /* 素通し側は「原音 + Send/OSC の余韻」。
             * これで指を離しても Send のリバーブ尾や Dub Siren の Decay が
             * 途中で切れず、Insert だけが即バイパスされる。 */
            /* OSC 由来のチェーンはクロスフェードせず常にそのまま出す (v1.9.37)。
             * 有効中は FX の音の一部、無効中は OSC の余韻を後ろの FX に通した音。外部入力はそこへ入らない
             * (OSC 行の入力を 5ms で 0 に絞るので) ので、素通し側の原音と二重にならない */
            mixL[n] = (mixL[n] - derL[n]) * g_fx + derL[n] + (m->dryL[n] + m->tailL[n]) * g_dry;
            mixR[n] = (mixR[n] - derR[n]) * g_fx + derR[n] + (m->dryR[n] + m->tailR[n]) * g_dry;
        }
    }

    /* float → int16 (soft clip)
     * 【v1.9.30】−1 dBFS までは素通しにし、それを超えた部分だけを 0 dBFS へ向けて丸める (out_clip)。
     * v1.9.29 までは全体に tanh を掛けていたため、FX を通していない素通しの音でも大きいほど削れていた
     * (正弦波のピーク −6 / −3 / −1 dBFS で RMS −0.52 / −0.98 / −1.48 dB)。
     * Line In (TR-909) のように大きく入ってくる音だけが、モジュールを起動すると約 −2 dB 小さくなっていた (ユーザーの実機)。 */
    for (int n = 0; n < frames; n++) {
        float l = out_clip(mixL[n]);
        float r = out_clip(mixR[n]);
        io[2 * n]     = (int16_t)(l * 32767.f);
        io[2 * n + 1] = (int16_t)(r * 32767.f);
        mixL[n] = l; mixR[n] = r;       /* View 用: クリップ後の値 (この後 mix は使わない) */
    }
    /* View > Mode (v1.11.0): FX を通った後の出力を表示用に溜める (リングと列の更新だけ。FFT は読み出し側) */
    view_feed(&m->view, mixL, mixR, frames, fxm_effective_bpm(m, 0), m->patch_active);
    if (m->view_mode == VIEW_LOUDNESS) view_loud_feed(&m->view, mixL, mixR, frames);

    /* LEDs */
    /* v1.13.3 (ユーザー指定): 再生中 (v1.13.3 は Step Rec = Rec 点灯だけ、v1.13.5 から Rec 消灯も) に、再生位置のステップに入っているパッチのパッドを 50ms 周期で速く点滅させる。
     * ゲートが続いている間ずっと。パッドにパッチを並べる表示 (Patch Mode / Session 押下中) のときだけ */
    {
        int want = -1;
        /* v1.13.4: Audition (停止中に STEP を押さえて試聴) の速い点滅も同じ仕組みにした */
        /* v1.13.5 (ユーザー指定): Rec が消えている再生中も同じ。Punch-In Rec だけは対象外 */
        if (((m->seq_running && !m->punch_rec) || m->step_audition >= 0) && (m->session_held || m->patch_mode) && m->fxsel_row < 0 &&
            !(m->sys_menu && m->name_active))
            want = seq_patch_at(seq_current(m), m->seq_step);
        if (want != m->led_fast_patch) { m->led_fast_patch = want; m->leds_dirty = 1; }
    }
    if (m->leds_dirty) {
        m->leds.fast_pad = -1;
        /* 命名画面の間はパッドをキーとして光らせる (Phase 4) */
        if (m->sys_menu && m->name_active) {
            name_render_leds(m);
        } else
        /* FX SELECT表示中はパッドも通常表示にする (画面とパッドの不一致を防ぐ) */
        if ((m->session_held || m->patch_mode) && m->fxsel_row < 0) {
            /* 表示用に現在パッチの最新状態を反映してから描画 */
            m->store.patches[m->cur_patch] = m->work;
            /* 点滅は「今どのパッチを編集しているか」を示す。
             * シーケンス走行中は鳴っているパッチが目まぐるしく変わるので、
             * 選択したパッチ(view_patch)を点滅させ続ける。
             * そうしないと「シーケンスを鳴らしながらパラメータを編集する」
             * ときに、どれを編集中か分からなくなる。
             * 停止中は従来どおり、有効なパッチだけを点滅させる。 */
            if (m->step_audition >= 0) {
                /* Audition 中: シーケンスに置かれたパッチを 50ms 間隔で速く点滅。
                 * 終わると下の通常表示に戻る = 最後に選んでいたパッチの点滅へ復帰 */
                fxm_leds_render_patchmap_audition(&m->leds, m->store.patches,
                                                  FXM_N_PATCHES, seq_current(m),
                                                  m->sr, m->seq_step);
                fxm_leds_set_fast(&m->leds, m->store.patches, FXM_N_PATCHES, m->led_fast_patch);
            } else {
                /* 走行中は「表示対象のパッチ」を点滅させる。
                 * それが今鳴っているかどうかで見え方を変える:
                 *   鳴っている   … 点灯 ⇄ 消灯 (従来の点滅)
                 *   選択のみ     … 100% ⇄ 50% の揺らぎ */
                int blink, active;
                if (seq_owns_transport(m) && m->view_patch >= 0) {
                    blink = m->view_patch;
                    active = m->patch_active && (m->cur_patch == m->view_patch);
                } else {
                    blink = m->patch_active ? m->cur_patch : -1;
                    active = m->patch_active;
                }
                fxm_leds_render_patchmap(&m->leds, m->store.patches, FXM_N_PATCHES, blink, active);
                fxm_leds_set_fast(&m->leds, m->store.patches, FXM_N_PATCHES, m->led_fast_patch);
            }
        } else {
            fxm_leds_render(&m->leds, edit_target(m),
                            m->edit_row, m->edit_row >= 0 ? m->edit_endpoint : -1,
                            m->kamt[m->cursor_knob - 4], m->cursor_level);
        }
        m->leds_dirty = 0;
    }
    fxm_leds_tick(&m->leds, frames, m->sr);
}

static void fxm_set_param(void *inst, const char *key, const char *val) {
    fxm_t *m = (fxm_t *)inst;
    if (!m || !key || !val) return;
    if (strcmp(key, "midi") == 0) {
        handle_midi_param(m, val);
    } else if (strcmp(key, "amount") == 0) {
        for (int k = 0; k < 4; k++) m->kamt[k] = sfx_clamp01((float)atoi(val) / 127.f);   /* 全ノブ */
    } else if (strcmp(key, "ext_cc") == 0) {
        int cc = atoi(val);
        if (cc >= 0 && cc <= 127) m->ext_cc = cc;
    } else if (strcmp(key, "patch") == 0) {
        request_patch_switch(m, atoi(val));
    } else if (strcmp(key, "amount_steps") == 0) {
        int v = atoi(val);
        if (v >= 32 && v <= 8192) m->amount_steps = v;
    } else if (strcmp(key, "param_steps") == 0) {
        int v = atoi(val);
        if (v >= 32 && v <= 8192) m->param_steps = v;
    } else if (strcmp(key, "seq_follow_host") == 0) {
        m->follow_req = atoi(val) ? 1 : 0;
        update_follow(m);
    } else if (strcmp(key, "line_in_ok") == 0) {
        m->line_in_ok = atoi(val) ? 1 : 0;       /* ui.js の host_line_in_connected() (1 秒ごと) */
    } else if (strcmp(key, "move_settings_path") == 0) {
        /* テスト用: Move の Settings.json の場所を差し替えて、すぐ読み直す */
        snprintf(g_move_settings_path, sizeof(g_move_settings_path), "%s", val);
        poll_move_clock_output(m, 1);
    } else if (strcmp(key, "clock_out") == 0) {
        m->clock_out_req = atoi(val) ? 1 : 0;
        clock_out_update(m);
        /* マスターとして送出する間はホストの拍位置に追従しない。
         * 自分が基準なので、追従すると 二重の基準ができて揺れる。 */
        update_follow(m);
    } else if (strcmp(key, "seq_lock") == 0) {
        float v = (float)atof(val);
        if (v >= 0.f && v <= 1.f) m->seq_lock = v;
    } else if (strcmp(key, "help_max_scroll") == 0) {
        int v = atoi(val);
        /* 画面ごとにヘルプの行数が違うので、下限が縮んだらスクロール位置も詰める
         * (長い画面から短い画面へ移ったとき、何も無い領域が出ないように) */
        /* 画像版ヘルプは縦2000pxを超える。上限は十分大きく取る。
         * (2000 で弾いていたため画像版でスクロールできなかった) */
        if (v >= 0 && v <= 100000) {
            m->help_max_scroll = v;
            if (m->help_scroll > v) { m->help_scroll = v; m->leds_dirty = 1; }
        }
    } else if (strcmp(key, "swing") == 0) {
        float v = (float)atof(val);
        if (v >= 0.5f && v <= 0.75f) m->swing = v;
    } else if (strcmp(key, "bpm") == 0) {
        fxm_clock_set_internal_bpm(&m->clk, (float)atof(val));
    } else if (strcmp(key, "sys_name_test") == 0) {
        /* テスト用: 名前の入力待ち (Save to New / Rename / Factory からのコピー) に名前を渡す。命名画面は Phase 4 */
        if (m->name_for != NAME_FOR_NONE) sys_name_commit(m, val);     /* 命名画面を通さずに確定する */
    } else if (strcmp(key, "jog_click_cc") == 0) {
        int cc = atoi(val);
        if (cc >= 0 && cc <= 127) m->jog_click_cc = cc;
    }
}

/* 表示用の整形。
 * 【重要】format_value はFXインスタンスの現在状態(Syncなど)を見るため、
 * そのままだと「表示している端点のSync」ではなく「今鳴っている側のSync」で
 * 整形されてしまう。開始と終了でSyncが違う場合に表示が食い違うので、
 * 一時的にその端点の値を流し込んでから整形し、すぐ元に戻す。 */
static void format_at_endpoint(fxm_t *m, const subfx_class_t *c, void *fx,
                               const fxm_row_t *rw, int endpoint, int slot,
                               char *out, int outlen) {
    /* Sync のようにモードを決めるパラメータを、その端点の値で一時設定する */
    int mode_slots[SFX_MAX_PARAMS], n_mode = 0;
    for (int p = 0; p < c->n_params && p < SFX_MAX_PARAMS; p++)
        if (!strcmp(c->params[p].key, "sync")) mode_slots[n_mode++] = p;

    for (int i = 0; i < n_mode; i++) {
        int p = mode_slots[i];
        float v = endpoint == 0 ? rw->start_val[p] : rw->end_val[p];
        c->set_param(fx, p, v);
    }

    float v = endpoint == 0 ? rw->start_val[slot] : rw->end_val[slot];
    c->format_value(fx, slot, v, out, outlen);

    /* 元の(=現在鳴っている)状態へ戻す。戻さないと音のSyncが変わってしまう。 */
    for (int i = 0; i < n_mode; i++) {
        int p = mode_slots[i];
        float cur = fxm_map_switch(rw, p, row_amt(m, rw));
        c->set_param(fx, p, cur);
    }
}

/* status: canvas.js が1秒間隔でポーリングして表示に使う */
static int build_status(fxm_t *m, char *buf, int buflen) {
    char rows[512] = "";
    int off = 0;
    fxm_patch_t *et = edit_target(m);
    for (int r = 0; r < FXM_N_ROWS; r++) {
        const fxm_row_t *rw = &et->rows[r];
        const subfx_class_t *c = subfx_find(rw->fx_id);
        off += snprintf(rows + off, sizeof(rows) - (size_t)off,
            "%s{\"fx\":\"%s\",\"mode\":\"%s\",\"start\":%d,\"end\":%d}",
            r ? "," : "",
            c ? c->name : (r == 0 ? "DRY" : "-"),
            (c && c->category == SFX_CAT_OSC) ? "osc"
                : (rw->mode == ROW_MODE_INSERT ? "ins" : "send"),
            rw->start_pos, rw->end_pos);
        if (off >= (int)sizeof(rows) - 1) break;
    }
    /* Sampler のファイル一覧 (全画面表示用)。開いているときだけ中身を出す。
     * {"cur":N,"n":M,"items":[...]} で、items は cur の前後 7 件ぶん。 */
    char listjs[640] = "null";
    if (m->list_open && m->common_row >= 0 && !m->sys_menu) {   /* v1.10.0: System Settings が上に出ている間は出さない */
        int idx = m->active_fx[m->common_row];
        void *fx = (idx >= 0) ? m->fx_pool[m->common_row][idx] : 0;
        const subfx_class_t *c = (idx >= 0) ? subfx_get(idx) : 0;
        if (fx && c && c->list_count && c->list_name) {
            int cur = 0;
            int n = c->list_count(fx, m->list_param, &cur);
            if (n > 0) {
                /* 画面は 7 行。フォルダの変わり目には見出しを 1 行挟むので、「ファイルの番号」と「画面の行」は一致しない。
                 * 【v1.9.30】行で数えて切り出し、選択中の行 (sel) を UI へ渡す。v1.9.29 までは UI が
                 * 「first + 行番号 == cur」で枠を描いていたため、見出しがあると枠が見出しや別のファイルに当たり、
                 * 選んだものと鳴るものが違って見え、カーソルがファイルを飛ばすように見えた
                 * (user/ と factory/ の見出しが常に出るようになって、どの一覧でも起きるようになった) */
                int row_of_cur = 0, total_rows = 0;
                for (int i = 0; i < n; i++) {
                    char tmp[40];
                    if (c->list_header && c->list_header(fx, m->list_param, i, tmp, sizeof tmp)) total_rows++;
                    if (i == cur) row_of_cur = total_rows;
                    total_rows++;
                }
                int first_row = row_of_cur - 3;
                if (first_row > total_rows - 7) first_row = total_rows - 7;
                if (first_row < 0) first_row = 0;
                int lo = 0;
                lo += snprintf(listjs + lo, sizeof(listjs) - (size_t)lo,
                               "{\"cur\":%d,\"n\":%d,\"sel\":%d,\"items\":[", cur, n, row_of_cur - first_row);
                int wrote = 0, row = 0;
                for (int i = 0; i < n && wrote < 7; i++) {
                    char nm[40];
                    if (c->list_header && c->list_header(fx, m->list_param, i, nm, sizeof nm)) {
                        if (row >= first_row && wrote < 7) {
                            for (char *q = nm; *q; q++) if (*q == '"' || *q == '\\') *q = '_';
                            lo += snprintf(listjs + lo, sizeof(listjs) - (size_t)lo, "%s\"%s/\"", wrote ? "," : "", nm);
                            wrote++;
                        }
                        row++;
                    }
                    if (row >= first_row && wrote < 7) {
                        c->list_name(fx, m->list_param, i, nm, sizeof nm);
                        for (char *q = nm; *q; q++) if (*q == '"' || *q == '\\') *q = '_';
                        lo += snprintf(listjs + lo, sizeof(listjs) - (size_t)lo, "%s\"%s\"", wrote ? "," : "", nm);
                        wrote++;
                    }
                    row++;
                    if (lo >= (int)sizeof(listjs) - 48) break;
                }
                snprintf(listjs + lo, sizeof(listjs) - (size_t)lo, "]}");
            }
        }
    }
    /* バンク一覧 (System Settings の階層 2、Phase 3)。Sampler の一覧と同じ形 (見出し = "Factory/" "User/"、その下に字下げ)。
     * 今のバンクには "*" を付ける。7 行の窓で切り出し、選択中の行を sel で渡す */
    if (m->sys_menu && m->sys_level == 2) {
        int n = m->sys_list_n, cur = m->sys_list_cur;
        int row_of_cur = 0, total_rows = 0, prev_root = -99;
        for (int i = 0; i < n; i++) {
            if (m->sys_list_row[i].ref.root != prev_root) { total_rows++; prev_root = m->sys_list_row[i].ref.root; }
            if (i == cur) row_of_cur = total_rows;
            total_rows++;
        }
        int first_row = row_of_cur - 3;
        if (first_row > total_rows - 7) first_row = total_rows - 7;
        if (first_row < 0) first_row = 0;
        int lo = snprintf(listjs, sizeof listjs, "{\"cur\":%d,\"n\":%d,\"sel\":%d,\"title\":\"%s\",\"items\":[",
                          cur, n, n > 0 ? row_of_cur - first_row : -1, sys_item_name(m->sys_list_kind));
        int wrote = 0, row = 0; prev_root = -99;
        for (int i = 0; i < n && wrote < 7; i++) {
            if (m->sys_list_row[i].ref.root != prev_root) {
                prev_root = m->sys_list_row[i].ref.root;
                if (row >= first_row && wrote < 7) {
                    lo += snprintf(listjs + lo, sizeof(listjs) - (size_t)lo, "%s\"%s/\"", wrote ? "," : "", fxm_bank_root_name(prev_root));
                    wrote++;
                }
                row++;
            }
            if (row >= first_row && wrote < 7) {
                char nm[24];
                if (m->sys_list_row[i].is_new) snprintf(nm, sizeof nm, "  <Save to New>");
                else snprintf(nm, sizeof nm, " %c%.19s", bank_is_current(m, m->sys_list_row[i].ref.root, m->sys_list_row[i].ref.name) ? '*' : ' ',
                              m->sys_list_row[i].ref.name);
                for (char *q = nm; *q; q++) if (*q == '"' || *q == '\\') *q = '_';
                lo += snprintf(listjs + lo, sizeof(listjs) - (size_t)lo, "%s\"%s\"", wrote ? "," : "", nm);
                wrote++;
            }
            row++;
        }
        snprintf(listjs + lo, sizeof(listjs) - (size_t)lo, "]}");
    }
    char touch[96] = "null";
    if (m->touched_knob >= 0 && m->edit_row >= 0) {
        /* タッチ中ノブの現在エンドポイント値を表示用に整形。
         * v1.9.9: ノブ → パラメータの対応を edit_knob_slot で引く (以前はノブ番号をそのまま
         * パラメータ番号に使っていたため、先頭に Common を持つ FX では別のパラメータの値が出ていた) */
        char vs[32] = "";
        float v;
        knob_value_text(m, m->touched_knob, &v, vs, sizeof(vs));
        snprintf(touch, sizeof(touch), "{\"knob\":%d,\"value\":\"%s\"}", m->touched_knob + 1, vs);
    } else if (m->touched_knob >= 0 && m->touched_knob < 7 &&
               (m->common_row >= 0 || m->looper_settings || m->ka_patch >= 0)) {
        /* Common / System Settings / Looper Settings でも、触れているノブの行に
         * カーソルを出す (v1.6.3)。値は一覧側 (pvals) に出ているので knob だけ渡す。 */
        snprintf(touch, sizeof(touch), "{\"knob\":%d,\"value\":\"\"}", m->touched_knob + 1);
    }
    int eff_synced = 0;
    float eff_bpm = fxm_effective_bpm(m, &eff_synced);

    /* 編集中の行のパラメータ名と現在値 (EDIT専用画面用) */
    /* FX Amount のオートメーションが現在のパターンに入っているか (ノブ下 LED 用) */
    int amt_rec_now = 0, arec = 0;     /* arec: 記録のあるノブ (bit k-4 = ノブ k)。v1.9.42 */
    {
        seq_pattern_t *sp = &m->seq.pat[m->seq_index];
        for (int i = 0; i < SEQ_STEPS; i++)
            for (int k = 4; k < 8; k++) if (*seq_lane(&sp->steps[i], k) >= 0 || (sp->steps[i].patch >= 0 && sp->steps[i].lock[k - 4] >= 0)) arec |= 1 << (k - 4);
        amt_rec_now = arec ? 1 : 0;
    }
    /* ノブアサイン (v1.9.42): 今のパッチ (ゲージ・LED 用) と、Knob Assign で編集中のパッチ */
    char kajs[160];
    {
        const fxm_patch_t *kp = ka_target(m);
        int ka_asg[4];
        for (int r = 0; r < 4; r++) ka_asg[r] = kp ? fxm_row_knob(&kp->rows[r]) + 1 : 0;
        snprintf(kajs, sizeof kajs,
                 "\"amts\":[%.3f,%.3f,%.3f,%.3f],\"kasg\":[%d,%d,%d,%d],\"amask\":%d,\"arec\":%d,\"ka\":%d,\"ka_asg\":[%d,%d,%d,%d],",
                 amt_display(m, 4), amt_display(m, 5), amt_display(m, 6), amt_display(m, 7),
                 fxm_row_knob(&m->work.rows[0]) + 1, fxm_row_knob(&m->work.rows[1]) + 1,
                 fxm_row_knob(&m->work.rows[2]) + 1, fxm_row_knob(&m->work.rows[3]) + 1,
                 amount_knob_mask(m), arec, m->ka_patch, ka_asg[0], ka_asg[1], ka_asg[2], ka_asg[3]);
    }

    /* 走行中 & Rec=OFF で、入力済みの STEP を押しっぱなしにしている間だけ、
     * そのステップに割り当てられたパッチを示す (UI がパッドを点滅させる)。
     * 記録も削除もできない画面なので、「何が入っているか」の確認用。 */
    int step_peek = -1;
    if (m->seq_running && !m->seq_rec && !m->punch_rec) {
        const seq_pattern_t *sp = &m->seq.pat[m->seq_index];
        for (int i = 0; i < SEQ_STEPS; i++) {
            if (!m->step_held[i]) continue;
            int head = seq_gate_head_of((seq_pattern_t *)sp, i);
            if (head >= 0 && sp->steps[head].patch >= 0) {
                /* 【重要】UI へは「LED 配列のインデックス」で渡す。
                 * パッチ番号は row*8+col、LED 配列は上下が逆 ((3-row)*8+col) なので
                 * そのまま渡すと違うパッドが光る。 */
                int pt = sp->steps[head].patch;
                step_peek = (3 - (pt / 8)) * 8 + (pt % 8);
                break;
            }
        }
    }

    char pnames[320] = "", pvals[320] = "", pnorm[192] = "";

    /* System Settings の表示 (v1.10.0 Phase 2): いまの階層の行。最上段 = カテゴリ名 (値なし)、その下 = 項目名と値
     * (File 配下の動作は値なし)。pnorm は出さない (ノブを使わないので、ノブの LED は点けない) */
    if (m->sys_menu) {
        int no = 0, vo = 0;
        if (m->sys_level == 2) {
            /* バンク一覧は list で渡す */
        } else if (m->sys_level == 0) {
            for (int i = 0; i < SYS_N_CATS; i++) {
                no += snprintf(pnames + no, sizeof(pnames) - (size_t)no, "%s\"%s\"", i ? "," : "", SYS_CATS[i].name);
                vo += snprintf(pvals + vo, sizeof(pvals) - (size_t)vo, "%s\"\"", i ? "," : "");
            }
        } else if (m->sys_sub) {
            for (int i = 0; i < SYS_NG_N; i++) {
                char v[24];
                sys_item_value(m, SYS_NG_THR + i, v, sizeof v);
                no += snprintf(pnames + no, sizeof(pnames) - (size_t)no, "%s\"%s\"", i ? "," : "", sys_item_name(SYS_NG_THR + i));
                vo += snprintf(pvals + vo, sizeof(pvals) - (size_t)vo, "%s\"%s\"", i ? "," : "", v);
            }
        } else {
            const sys_cat_t *c = &SYS_CATS[m->sys_cat];
            for (int i = 0; i < c->n; i++) {
                char v[24];
                sys_item_value(m, c->items[i], v, sizeof v);
                no += snprintf(pnames + no, sizeof(pnames) - (size_t)no, "%s\"%s\"", i ? "," : "", sys_item_name(c->items[i]));
                vo += snprintf(pvals + vo, sizeof(pvals) - (size_t)vo, "%s\"%s\"", i ? "," : "", v);
            }
        }
    }
    /* Knob Assign 画面 (Shift + パッド、v1.9.42): 行 = "N:FX 名"、値 = "K5"〜"K8" */
    if (m->ka_patch >= 0 && !m->sys_menu) {
        const fxm_patch_t *kp = ka_target(m);
        int no = 0, vo = 0, zo = 0;
        for (int r = 0; r < FXM_N_ROWS && kp; r++) {
            const subfx_class_t *c = subfx_find(kp->rows[r].fx_id);
            int k = fxm_row_knob(&kp->rows[r]);
            no += snprintf(pnames + no, sizeof(pnames) - (size_t)no, "%s\"%d:%s\"", r ? "," : "", r + 1, c ? c->name : "-");
            vo += snprintf(pvals + vo, sizeof(pvals) - (size_t)vo, "%s\"K%d\"", r ? "," : "", k + 1);
            zo += snprintf(pnorm + zo, sizeof(pnorm) - (size_t)zo, "%s%.3f", r ? "," : "", (double)(k - 4) / 3.0);
        }
    }
    /* Looper Settings 画面 (Shift + Loop) の表示。
     * v1.10.0: System Settings を開いている間は書かない (下の一覧も同じ)。ui.js は System Settings を先に描くので、
     * ここで pnames / pvals を書き換えると「System Settings の枠に別の画面の項目」が出てしまう (実機報告) */
    if (m->looper_settings && !m->sys_menu) {
        static const char *MODEN[2] = { "Repitch", "Stretch" };
        snprintf(pnames, sizeof(pnames), "\"Loop Len\",\"Mode\",\"Fade\"");
        snprintf(pvals, sizeof(pvals), "\"%dbar\",\"%s\",\"%.0f%%\"",
                 looper_bars(m->looper.len_n),
                 MODEN[looper_mode_of(m->looper.mode_dirty ? m->looper.mode_pending
                                                            : m->looper.mode_n)],
                 (double)(m->looper.fade_n * 100.f));
        snprintf(pnorm, sizeof(pnorm), "%.3f,%.3f,%.3f",
                 (double)m->looper.len_n,
                 (double)(m->looper.mode_dirty ? m->looper.mode_pending : m->looper.mode_n),
                 (double)m->looper.fade_n);
    }
    /* EDIT (Start/End) は Common を除いた一覧、Common 画面は Common だけの一覧。
     * どちらも K1.. がその一覧の並び順に対応する。 */
    int list_row = (m->sys_menu || m->ka_patch >= 0) ? -1 : (m->common_row >= 0) ? m->common_row : m->edit_row;
    int list_common = (m->common_row >= 0);
    int et_fx = (list_row >= 0) ? subfx_index_of(et->rows[list_row].fx_id) : -1;
    if (list_row >= 0 && et_fx >= 0) {
        int idx = et_fx;
        {
            const subfx_class_t *c = subfx_get(idx);
            const fxm_row_t *rw = &et->rows[list_row];
            int o = 0, o2 = 0, o3 = 0, n = 0;
            /* Common 画面の並びは common_target をそのまま使う (Amt Curve → FX Focus → FX の Common。
             * curve_last の FX は Amt Curve が最後)。Amt Curve と FX Focus はホストが持つ行の設定。 */
            if (list_common) {
                void *fxi = m->fx_pool[list_row][idx];
                for (int k = 0; k < 16; k++) {
                    int t = common_target(c, fxi, k);
                    if (t == CT_NONE) break;
                    const char *nm; char vs[32] = ""; float v;
                    if (t == CT_CURVE) { nm = "Amt Curve"; fxm_curve_format(rw->amt_curve, vs, sizeof(vs)); v = 0.5f + 0.5f * rw->amt_curve; }
                    else if (t == CT_FOCUS) { nm = "FX Focus"; focus_format(rw->fx_focus, vs, sizeof(vs)); v = rw->fx_focus; }
                    else { nm = c->params[t].name; v = rw->start_val[t]; format_at_endpoint(m, c, fxi, rw, 0, t, vs, sizeof(vs)); }
                    o  += snprintf(pnames + o, sizeof(pnames) - (size_t)o, "%s\"%s\"", n ? "," : "", nm);
                    o2 += snprintf(pvals + o2, sizeof(pvals) - (size_t)o2, "%s\"%s\"", n ? "," : "", vs);
                    o3 += snprintf(pnorm + o3, sizeof(pnorm) - (size_t)o3, "%s%.3f", n ? "," : "", v);
                    n++;
                }
            }
            for (int p = 0; p < c->n_params && p < SFX_MAX_PARAMS && !list_common; p++) {
                if (c->params[p].common) continue;
                /* モードによって使わないパラメータは隠す (Sampler の Mode など) */
                if (c->param_visible && m->fx_pool[list_row][idx] &&
                    !c->param_visible(m->fx_pool[list_row][idx], p)) continue;
                int ep = list_common ? 0 : m->edit_endpoint;
                float v = (ep == 0) ? rw->start_val[p] : rw->end_val[p];
                char vs[32] = "";
                format_at_endpoint(m, c, m->fx_pool[list_row][idx], rw, ep, p, vs, sizeof(vs));
                o  += snprintf(pnames + o, sizeof(pnames) - (size_t)o,
                               "%s\"%s\"", n ? "," : "", c->params[p].name);
                o2 += snprintf(pvals + o2, sizeof(pvals) - (size_t)o2,
                               "%s\"%s\"", n ? "," : "", vs);
                o3 += snprintf(pnorm + o3, sizeof(pnorm) - (size_t)o3,
                               "%s%.3f", n ? "," : "", v);
                n++;
            }
        }
    } else if (m->edit_row == 0 && !m->sys_menu) {
        /* FX未アサインの原音行: 音量のみ */
        const fxm_row_t *rw = &et->rows[0];
        float v = (m->edit_endpoint == 0) ? rw->start_val[0] : rw->end_val[0];
        snprintf(pnames, sizeof(pnames), "\"Volume\"");
        snprintf(pvals, sizeof(pvals), "\"%.0f%%\"", v * 100.f);
        snprintf(pnorm, sizeof(pnorm), "%.3f", v);
    }

    /* System Settings の位置 (v1.10.0 Phase 2): "sys":[階層, カテゴリ, その階層のカーソル, 値を編集中か]。
     * **開いている間だけ出す**: status は約 1KB あり、常に足すと 1024 バイトの受け側で末尾の rows が切れる
     * (テストの多くが char b[1024] で受けている。開いている間の status は、6 項目を並べていた v1.9.51 より短い) */
    char extra[720];
    {
        int eo = snprintf(extra, sizeof extra, "%s", kajs);
        if (m->view_mode) eo += snprintf(extra + eo, sizeof extra - (size_t)eo, "\"view\":%d,", m->view_mode);   /* Normal のときは出さない */
        if (m->refresh_ms != 20) eo += snprintf(extra + eo, sizeof extra - (size_t)eo, "\"poll\":%d,", m->refresh_ms);   /* 既定 (20ms) のときは出さない */
        if (m->sys_menu) {
            int cur = m->sys_level == 0 ? m->sys_cat : (m->sys_level == 1 ? (m->sys_sub ? m->sys_sub_cur : m->sys_cur[m->sys_cat]) : m->sys_list_cur);
            /* 5 つ目 = Noise Gate のページにいるか (v1.11.0。題を "Noise Gate" にする) */
            eo += snprintf(extra + eo, sizeof extra - (size_t)eo, "\"sys\":[%d,%d,%d,%d,%d],", m->sys_level, m->sys_cat, cur, m->sys_edit, (m->sys_level == 1 && m->sys_sub) ? 1 : 0);
            /* 確認ダイアログ (t = 1: Cancel / OK、sel = 選んでいる方) / 通知 (t = 2) */
            if (m->dlg_type) {
                char ms[3][24];
                for (int i = 0; i < 3; i++) { snprintf(ms[i], sizeof ms[i], "%s", m->dlg_msg[i]); for (char *q = ms[i]; *q; q++) if (*q == '"' || *q == '\\') *q = '_'; }
                eo += snprintf(extra + eo, sizeof extra - (size_t)eo, "\"dlg\":{\"t\":%d,\"sel\":%d,\"msg\":[\"%s\",\"%s\",\"%s\"]},",
                               m->dlg_type, m->dlg_sel, ms[0], ms[1], ms[2]);
            }
        }
        /* 命名画面: t = 見出し / s = 入力中の名前 / pg = ページ / lbl = ページの名前 / k = そのページの 26 セルの文字 (空は空白) / cur = カーソルのセル */
        if (m->sys_menu && m->name_active) {
            char nm[FXM_BANK_NAME_MAX + 1], keys[NAME_N_CHARS + 1];
            snprintf(nm, sizeof nm, "%s", m->name_buf);
            for (char *q = nm; *q; q++) if (*q == '"' || *q == '\\') *q = '_';
            for (int i = 0; i < NAME_N_CHARS; i++) { char c = name_cell_char(m->name_page, i); keys[i] = c ? c : ' '; }
            keys[NAME_N_CHARS] = 0;
            eo += snprintf(extra + eo, sizeof extra - (size_t)eo, "\"name\":{\"t\":\"%s\",\"s\":\"%s\",\"pg\":%d,\"lbl\":\"%s\",\"k\":\"%s\",\"cur\":%d},",
                           m->name_for == NAME_FOR_RENAME ? "Rename" : "Save to New", nm, m->name_page, NAME_PAGE_LABEL[m->name_page], keys, m->name_cur);
        }
        /* 走行中のロード待ち: 画面に "Bank load queued" を、切り替わるまで出す (System Settings を閉じても) */
        if (m->bank_queued) eo += snprintf(extra + eo, sizeof extra - (size_t)eo, "\"bank_q\":1,");
        /* 読み取り専用のバンク (Factory) を開いている: 画面に "!Not saved!" (SPEC §7)。そのときだけ出す */
        if (m->bank_ro && m->bank_root == FXM_BANK_FACTORY) eo += snprintf(extra + eo, sizeof extra - (size_t)eo, "\"bank_ro\":1,");
        /* 完了メッセージ: 出している間だけ (時間が過ぎたら消す) */
        if (m->bank_msg && now_samples(m) >= m->bank_msg_until) m->bank_msg = BMSG_NONE;
        if (m->bank_msg) eo += snprintf(extra + eo, sizeof extra - (size_t)eo, "\"bank_done\":\"%s\",", bank_msg_text(m->bank_msg));
        (void)eo;
    }
    return snprintf(buf, (size_t)buflen,
        "{\"patch\":%d,\"amount\":%.3f,\"bpm\":%.1f,\"clock\":%d,"
        "\"edit_row\":%d,\"edit_end\":%d,\"common_row\":%d,\"fxsel_row\":%d,\"fxsel_idx\":%d,\"fade_ep\":%d,\"beat\":%d,\"beat_n\":%d,\"step_sel\":%d,\"amt_rec\":%d,\"step_peek\":%d,\"help_lang\":%d,\"loop_state\":%d,\"loop_armed\":%d,\"loop_len\":%d,\"loop_pos\":%d,\"loop_bars\":%d,\"loop_mix\":%.3f,\"loop_set\":%d,\"sys_menu\":%d,\"seq_direct\":%d,\"punch_q\":%d,\"list\":%s,"
        "\"touch\":%s,\"pnames\":[%s],\"pvals\":[%s],\"pnorm\":[%s],"
        "\"patch_mode\":%d,\"shift\":%d,\"shift_key\":%d,\"modified\":%d,\"col\":[%d,%d,%d],"
        "\"patch_active\":%d,\"behaviour\":%d,\"line_in\":%d,\"osc_vol\":%d,\"osc_vol_seq\":%d,\"sel_patch\":%d,"
        "\"view_patch\":%d,\"clock_out\":%d,\"seq_rec\":%d,\"punch_rec\":%d,\"help\":%d,"
        "\"nudge\":%.0f,\"bpm_auto\":%d,\"show_swing\":%d,\"help_scroll\":%d,"
        "\"seq_run\":%d,\"play_armed\":%d,\"seq\":%d,\"seq_step\":%d,\"swing\":%.3f,\"oneshot\":%d,"
        "\"oneshot_pending\":%d,"
        "\"mutes\":[%d,%d,%d,%d],"
        "%s\"rows\":[%s]}",
        m->cur_patch, m->kamt[3], eff_bpm, eff_synced,
        m->edit_row, m->edit_row >= 0 ? m->edit_endpoint : -1, m->common_row,
        m->fxsel_row, m->fxsel_idx, m->fade_equal_power, m->beat_led_sent, m->beat_led_count,
        m->step_sel_patch, amt_rec_now, step_peek, m->help_lang,
        looper_state(&m->looper), m->looper.armed,
        m->looper.loop_len, (int)m->looper.play_pos,
        /* 【重要】設定 (len_n) ではなく、実際に録音した長さを出す。
         * 録音後に Loop Len を変えても、鳴っているループの長さは変わらない。 */
        m->looper.rec_bars,
        (double)m->looper.mix, m->looper_settings,
        m->sys_menu, m->seq_mode_direct, m->punch_quantize, listjs,
        touch, pnames, pvals, pnorm,
        /* shift = Session&Note (画面切替用の旧名) / shift_key = 本物の MoveShift */
        m->patch_mode, m->session_held, m->shift_held, m->work.modified,
        m->work.col_r, m->work.col_g, m->work.col_b,
        m->patch_active,
        effective_behaviour(m),
        (m->line_in_user && m->line_in_ok) ? 1 : 0,
        m->osc_vol_db, m->osc_vol_seq,
        edit_target_index(m),
        m->view_patch, m->clock_out, m->seq_rec, m->punch_rec, m->help_open,
        m->bpm_nudge, m->bpm_auto,
        (m->shift_held && m->shift_turned) ? 1 : 0, m->help_scroll,
        m->seq_running, m->play_armed, m->seq_index, m->seq_step, m->swing, m->seq_oneshot,
        m->seq_oneshot_pending,
        m->row_mute[0], m->row_mute[1], m->row_mute[2], m->row_mute[3],
        extra, rows);
}

static int fxm_get_param(void *inst, const char *key, char *buf, int buflen) {
    fxm_t *m = (fxm_t *)inst;
    if (!m || !key || !buf || buflen <= 0) return -1;

    poll_move_clock_output(m, 0);   /* Move 本体の MIDI Clock Out (1 秒ごと。v1.9.27) */

    /* オーディオスレッドで確保待ちになったパッチをここで確保する。
     * get_param は ui.js から定期的に呼ばれるので、確保はUIスレッドで行われる。 */
    if (m->seq_pending_prepare >= 0) {
        int p = m->seq_pending_prepare;
        m->seq_pending_prepare = -1;
        if (p < FXM_N_PATCHES) prepare_patch_pool(m, &m->store.patches[p]);
    }
    /* 起動後、status 取得のたびに 1 パッチずつ FX を確保していく (約 80ms 間隔)。
     * FX の create (Delay 1.4MB、Shimmer 数MB の calloc) をパンチイン時 (オーディオ
     * スレッド) に走らせると、初めて使うパッチでドロップアウトする。
     * 一括で確保すると 1 回の get_param が長くなりすぎるので分散させる
     * (v0.78 では一括確保が on_midi 側にも入ってしまい起動しなかった)。 */
    if (m->pool_prewarmed < FXM_N_PATCHES + SEQ_COUNT) {
        int i = m->pool_prewarmed++;
        if (i < FXM_N_PATCHES) {
            if (m->store.patches[i].used) prepare_patch_pool(m, &m->store.patches[i]);
        } else {
            prepare_sequence_pool(m, i - FXM_N_PATCHES);
        }
    }
    static int logged_first = 0;
    if (!logged_first) {
        logged_first = 1;
        logf_host(m, "freakytweaker: first get_param key=%s buflen=%d", key, buflen);
    }
    if (strcmp(key, "ping") == 0)
        return snprintf(buf, (size_t)buflen, "pong");
    /* Patch Mode の表示用データ (View > Mode が Normal 以外のときに ui.js が 80ms ごとに読む) */
    if (strcmp(key, "view") == 0)
        return view_format(&m->view, m->view_mode, now_samples(m), buf, buflen);
    if (strcmp(key, "amount") == 0)
        return snprintf(buf, (size_t)buflen, "%d", (int)(m->kamt[3] * 127.f + 0.5f));   /* K8 */
    if (strcmp(key, "ext_cc") == 0)
        return snprintf(buf, (size_t)buflen, "%d", m->ext_cc);
    if (strcmp(key, "amount_steps") == 0)
        return snprintf(buf, (size_t)buflen, "%d", m->amount_steps);
    if (strcmp(key, "patch") == 0)
        return snprintf(buf, (size_t)buflen, "%d", m->cur_patch);
    if (strcmp(key, "bank") == 0) {
        /* 今のバンク (v1.10.0 Phase 1。診断とテスト用)。"<root>/<name> ro=<0|1> boot=<FXM_BANK_BOOT_*>"。
         * 何も開けていないときは "- ro=1 boot=-1" */
        if (m->bank_root == FXM_BANK_NONE)
            return snprintf(buf, (size_t)buflen, "- ro=%d boot=%d", m->bank_ro, m->bank_boot);
        return snprintf(buf, (size_t)buflen, "%s/%s ro=%d boot=%d",
                        fxm_bank_root_name(m->bank_root), m->bank_name, m->bank_ro, m->bank_boot);
    }
    if (strcmp(key, "bank_diag") == 0)      /* テスト / 診断用 (Phase 3) */
        return snprintf(buf, (size_t)buflen, "swaps=%d at=%.0f ready=%d queued=%d oldflush=%d req=%d",
                        m->bank_swap_count, m->bank_swap_at, m->bank_next_ready, m->bank_queued, m->bank_old_flush, m->bank_req);
    if (strcmp(key, "status") == 0) save_pending_flush(m);
    if (strcmp(key, "status") == 0) bank_pending_flush(m);     /* バンクの一覧 / ロード / 保存など (v1.10.0 Phase 3) */
    if (strcmp(key, "status") == 0)
        return build_status(m, buf, buflen);
    if (strcmp(key, "leds") == 0)
        return fxm_leds_serialize(&m->leds, buf, buflen);
    if (strcmp(key, "steps") == 0) {
        m->store.patches[m->cur_patch] = m->work;
        fxm_leds_render_steps(&m->leds, m->store.patches, seq_current(m),
                              m->seq_step, m->seq_running,
                              /* シーケンス選択表示にする条件:
                               *   Shift/Undo 押下中 (切替・1周再生の対象を示す)
                               *   停止中 (Behaviour に関わらず。v1.2.1)
                               *   Audition 中
                               * 停止中は「どのパターンがあるか」を見たい場面なので、
                               * 走行中に Shift を押したときと同じ表示にする。
                               * 打ち込み中 (Rec 点灯) は入力状態を出す。 */
                              (m->shift_held || m->undo_held ||
                               (!m->seq_running && !m->seq_rec && !m->punch_rec) ||
                               m->step_audition >= 0),
                              &m->seq, m->seq_index,
                              seq_owns_transport(m) ? m->sel_patch : -1);
        return fxm_step_serialize(&m->leds, buf, buflen);
    }
    if (strcmp(key, "syncdiag") == 0) {
        /* 同期の実測値。ui.js の SHOW_SYNC_DEBUG で画面に出す。 */
        int n = snprintf(buf, (size_t)buflen,
            "{\"err\":%.3f,\"errmax\":%.3f,\"pos\":%.3f,\"beat\":%.3f,"
            "\"blocks\":%ld,\"frames\":%ld,\"bpm\":%.1f}",
            m->diag_err_last, m->diag_err_max, m->seq_pos, m->diag_host_beat,
            m->diag_blocks, m->diag_frames, fxm_effective_bpm(m, 0));
        m->diag_err_max = 0.0;      /* 読むたびにリセット */
        m->diag_blocks = 0;
        m->diag_frames = 0;
        return n;
    }
    if (strcmp(key, "fx_list") == 0) {
        /* 名前とカテゴリ (0=Insert 1=Send 2=Sound Generator)。
         * UI はカテゴリが変わる位置に見出し行を挟んで表示する。 */
        int off = snprintf(buf, (size_t)buflen, "[");
        for (int i = 0; i < subfx_visible_count(); i++) {   /* 非表示 FX は一覧に出さない */
            const subfx_class_t *c = subfx_get(i);
            int cat = 0;
            if (c->category == SFX_CAT_OSC) cat = 2;
            else if (c->category == SFX_CAT_MIDI) cat = 3;
            else {
                for (int p = 0; p < c->n_params; p++)
                    if (strcmp(c->params[p].key, "send") == 0) { cat = 1; break; }
            }
            off += snprintf(buf + off, (size_t)(buflen - off), "%s{\"n\":\"%s\",\"c\":%d}",
                            i ? "," : "", c->name, cat);
        }
        off += snprintf(buf + off, (size_t)(buflen - off), "]");
        return off;
    }
    return -1;
}

/* ---- エントリポイント -------------------------------------------------
 * 既定は audio_fx_api_v2 (end_of_chain FX)。この形でロードされると、shim が
 * 「Move本体の音 + 外部入力を合成した最終ミックス」を process_block に
 * in-place で渡してくれる (schwung_shim.c: overtake_dsp_fx / overtake_fx_eoc)。
 *
 * ただし end_of_chain と overtake のFXモードは docs/MODULES.md に記載が無い
 * 新しめの機能で、古い Schwung には存在しない。その場合 dsp.so がロードされず
 * 画面が "ping:null" のままになる。
 * その環境向けの回避策として、-DFXM_GENERATOR_MODE=1 でビルドすると
 * 従来どおり generator (move_plugin_init_v2 / render_block) として動作する。
 * ただし generator では Line In しか処理できず、Move本体の音にはFXがかからない。
 * ---------------------------------------------------------------------- */
#if FXM_GENERATOR_MODE

static int fxm_get_error(void *inst, char *buf, int buflen) {
    (void)inst;
    if (!buf || buflen <= 0) return -1;
    buf[0] = '\0';
    return 0;
}

/* generator版: Line In をmailboxから読み、出力バッファへ書く */
static void fxm_render_block(void *inst, int16_t *out, int frames) {
    fxm_t *m = (fxm_t *)inst;
    if (!m || frames <= 0) return;
    if (frames > MAX_FRAMES) frames = MAX_FRAMES;
    const int16_t *in = 0;
    if (m->host && m->host->mapped_memory)
        in = (const int16_t *)(m->host->mapped_memory + m->host->audio_in_offset);
    for (int n = 0; n < frames; n++) {
        out[2 * n]     = in ? in[2 * n]     : 0;
        out[2 * n + 1] = in ? in[2 * n + 1] : 0;
    }
    fxm_process_block(inst, out, frames);
}

static plugin_api_v2_t g_api = {
    .api_version      = MOVE_PLUGIN_API_VERSION_2,
    .create_instance  = fxm_create,
    .destroy_instance = fxm_destroy,
    .on_midi          = fxm_on_midi,
    .set_param        = fxm_set_param,
    .get_param        = fxm_get_param,
    .get_error        = fxm_get_error,
    .render_block     = fxm_render_block,
};

plugin_api_v2_t *move_plugin_init_v2(const host_api_v1_t *host) {
    g_host = host;
    return &g_api;
}

#else

static audio_fx_api_v2_t g_api = {
    .api_version      = AUDIO_FX_API_VERSION_2,
    .create_instance  = fxm_create,
    .destroy_instance = fxm_destroy,
    .process_block    = fxm_process_block,
    .set_param        = fxm_set_param,
    .get_param        = fxm_get_param,
    .on_midi          = fxm_on_midi,
};

audio_fx_api_v2_t *move_audio_fx_init_v2(const host_api_v1_t *host) {
    g_host = host;
    return &g_api;
}

#endif /* FXM_GENERATOR_MODE */
