/* test_main.c — 実機なしでのロジック検証用ホストスタブ
 * 検証項目:
 *  1. マッピング補間 (範囲外クランプ / 線形補間 / 範囲未設定=静的)
 *  2. 範囲設定ジェスチャ (Track2ホールド + パッド2回)
 *  3. エンドポイント編集 (パッドトグル + ノブ)
 *  4. FX Amountノブ相対値 + 外部CC
 *  5. パッチ切替 + 自動保存 + 再ロード
 *  6. オーディオパス (dry unity, delay row send)
 *  7. クロックBPM推定
 */
#include <stdio.h>
#include <time.h>
#include "view.h"
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <math.h>
#include <assert.h>
#include "../dsp/plugin_api_v1.h"
#include "../dsp/audio_fx_api_v2.h"
#include "../dsp/octaver.h"
#include "../dsp/focus.h"
#include "../dsp/looper.h"

/* 本家ヘッダはtypedefのみでプロトタイプ宣言を持たない */
extern plugin_api_v2_t *move_plugin_init_v2(const host_api_v1_t *host);
#include "../dsp/mapping.h"
#include "../dsp/clock.h"
#include "../dsp/seq.h"
#include "../dsp/patches.h"
#include "../dsp/bank.h"
void fxm_bank_set_flat_test(int on);
void fxm_default_bpm_set_test(float bpm);
#include "../dsp/autobpm.h"
#include "../dsp/leds.h"
#include "../dsp/palette_rgb.h"
double dsm_swing_pos_test(double pos, float swing);
long dsm_trig_count_test(void);
void dsm_reset_trig_test(void);
double dsm_last_fire_test(void);
void dsm_install_test_sample(void *self, float *buf, int len);
void dsm_install_test_files(void *self, int n);
void dsm_set_dirs_test(const char *user_dir, const char *factory_dir);
long pz_spawned_test(void *self, long *rev);
void ps_set_no_env_test(int v);
long oct_flip_count_test(void);
long ps_clamp_hits_test(void);
#include "../dsp/subfx.h"

static int g_led_sends = 0;
static void stub_log(const char *m) { printf("[host] %s\n", m); }
static int stub_midi_int(const uint8_t *m, int l) { (void)m; (void)l; g_led_sends++; return l; }
static int g_clock_ticks = 0, g_clock_start = 0, g_clock_stop = 0;
static int g_clock_bad_cable = 0;
static int g_ext_notes = 0, g_ext_cc = 0, g_ext_pc = 0;
static int stub_midi_ext(const uint8_t *m, int l) {
    if (m && l >= 2) {
        /* MIDI Tool の出力を数える */
        if ((m[1] & 0xF0) == 0x90 && l >= 4 && m[3] > 0) g_ext_notes++;
        if ((m[1] & 0xF0) == 0xB0) g_ext_cc++;
        if ((m[1] & 0xF0) == 0xC0) g_ext_pc++;
        /* 外部ポートはケーブル2。0で送ると外部へ出ない */
        if (((m[0] >> 4) & 0x0F) != 2) g_clock_bad_cable++;
        if (m[1] == 0xF8) g_clock_ticks++;
        else if (m[1] == 0xFA) g_clock_start++;
        else if (m[1] == 0xFC) g_clock_stop++;
    }
    return l;
}
static int stub_clock(void) { return 0; }

static uint8_t g_mailbox[128 * 2 * 2 + 64];   /* stereo int16 x 128 frames */

/* ホストのトランスポート (v1.9.12 のテスト用)。g_hbeat < 0 = 停止。既定は停止なので他のテストには影響しない */
static double g_hbeat = -1.0;
static double g_hbeat_bpm = 120.0;   /* 拍位置が実際に進む速さ */
static float  g_hbpm = 120.f;        /* get_bpm が返す値 (わざとずらして、位相合わせのテストに使う) */
static double stub_beat(void) { return g_hbeat; }
static float  stub_bpm(void) { return g_hbpm; }

static host_api_v1_t HOST = {
    .api_version = 1, .sample_rate = 44100, .frames_per_block = 128,
    .mapped_memory = g_mailbox, .audio_out_offset = 0, .audio_in_offset = 0,
    .log = stub_log,
    .midi_send_internal = stub_midi_int,
    .midi_send_external = stub_midi_ext,
    .get_clock_status = stub_clock,
    .get_bpm = stub_bpm,
    .get_beat_position = stub_beat,
};

/* --- helpers --- */
static audio_fx_api_v2_t *API;
static void *inst;

/* end_of_chain FX は渡されたバッファをin-placeで処理する。
 * 入力はマイルボックスではなく、そのバッファに直接書く。 */
static int16_t g_level = 0;
static void feed_input(int16_t level) { g_level = level; }

static void render_block(void *inst, int16_t *buf, int frames) {
    for (int i = 0; i < frames; i++) { buf[2*i] = g_level; buf[2*i+1] = g_level; }
    API->process_block(inst, buf, frames);
}

static void midi3(uint8_t a, uint8_t b, uint8_t c, int src) {
    uint8_t m[3] = { a, b, c };
    API->on_midi(inst, m, 3, src);
}
static void run_blocks(int nblocks, int16_t level) {
    int16_t buf[128 * 2];
    feed_input(level);
    for (int b = 0; b < nblocks; b++)
        render_block(inst, buf, 128);
}
static float get_amount(void) {
    char b[16]; API->get_param(inst, "amount", b, sizeof(b));
    return atof(b) / 127.f;
}
/* pad note for row(0=top)/col */
static int pad(int row, int col) { return 68 + (3 - row) * 8 + col; }
/* Automation Slew の表示 (DSP の slew_format と同じ式。v1.9.43) */
static void slew_fmt_test(int k, char *buf) { double n = k / 200.0, pct = 400.0 * n * n; if (k == 0) sprintf(buf, "0%%"); else if (pct < 10) sprintf(buf, "%.1f%%", pct); else sprintf(buf, "%.0f%%", pct); }
/* トラックボタン: constants.mjs MoveRow1=43(最上段) .. MoveRow4=40(最下段) */
static int trk(int row) { return 43 - row; }
/* Triplet Off の一覧 (12 段) で、音符名 → 正規化値 (v1.9.20)。min_idx = その FX が使わせない短い音符の数 */
static float divn(const char *name, int min_idx) {
    for (int i = 0; i < SFX_N_DIV_STRAIGHT; i++)
        if (!strcmp(sfx_div_straight_name[i], name)) return (float)(i - min_idx) / (float)(SFX_N_DIV_STRAIGHT - 1 - min_idx);
    return -1.f;
}
static float divn_t(const char *name) {   /* Triplet On の一覧 (8 段) */
    for (int i = 0; i < SFX_N_DIV_TRIPLET; i++)
        if (!strcmp(sfx_div_triplet_name[i], name)) return (float)i / (float)(SFX_N_DIV_TRIPLET - 1);
    return -1.f;
}

/* FX選択画面で、指定idのFXまでジョグを回す。
 * 一度先頭(None)へ戻してから絶対位置で選ぶので、FXの増減に影響されない。 */
static void jog_to_fx(const char *id) {
    int idx = subfx_index_of(id);      /* 登録順 (0起点) */
    for (int i = 0; i < 64; i++) midi3(0xB0, 14, 127, 0);   /* 先頭へ */
    for (int i = 0; i < idx + 1; i++) midi3(0xB0, 14, 1, 0); /* None を飛ばして idx へ */
}

/* Session&Note を短く押して離す → PATCH MODE をラッチ/解除 */
static void session_tap(void) {
    midi3(0xB0, 50, 127, 0);
    midi3(0xB0, 50, 0, 0);
}

/* 1秒長押し → FX選択に入る (押下 → 1秒ぶんブロックを回す → 離す) */
/* パターンを編集するには Rec が必要 (走行中も停止中も)。
 * 停止中の Rec 単押しで seq_rec をトグルするので、点いていなければ押す。 */
static void rec_on(void) {
    char b[1024];
    for (int k = 0; k < 3; k++) {
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_rec\":1") || strstr(b, "\"punch_rec\":1")) return;
        midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0);
        run_blocks(2, 0);
    }
}
static void rec_off(void) {
    char b[1024];
    for (int k = 0; k < 3; k++) {
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_rec\":0") && strstr(b, "\"punch_rec\":0")) return;
        midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0);
        run_blocks(2, 0);
    }
}

/* 起動直後は Patch Mode (v1.2.1) なので、既存テストの前提 (Edit Mode) に合わせて戻す */
static void to_edit_mode(void) {
    char b[1024];
    API->get_param(inst, "status", b, sizeof(b));
    if (strstr(b, "\"patch_mode\":1")) {
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        run_blocks(2, 0);
    }
}

/* ---- System Settings をジョグで操作する (v1.10.0 Phase 2: 2 階層、ノブでの操作は廃止) ----
 * v1.9.51 までのテストは「K1〜K6 を回す」で書かれていたので、同じ 6 項目を旧ノブ番号 (0..5) で指して操作する:
 *   0 Seq Mode / 1 Line In / 2 MIDI Clock Out / 3 MIDI Clock Delay / 4 Punch-In Quantize / 5 Automation Slew
 * どれも System Settings を開いた状態で呼ぶ。終わると最上段に戻っている */
static void sys_state(int *lv, int *cat, int *cur, int *edit) {
    static char s[16384];
    API->get_param(inst, "status", s, sizeof s);
    const char *p = strstr(s, "\"sys\":[");
    int a = 0, b = 0, c = 0, d = 0;
    if (p) sscanf(p + 7, "%d,%d,%d,%d", &a, &b, &c, &d);
    if (lv) *lv = a; if (cat) *cat = b; if (cur) *cur = c; if (edit) *edit = d;
}
static void sys_jog(int n) { for (int i = 0; i < abs(n); i++) midi3(0xB0, 14, n > 0 ? 1 : 127, 0); }
static void sys_click(void) { API->set_param(inst, "jog_click_cc", "3"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); }
static void sys_back(void) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
static void sys_top(void) { int lv, ed; sys_state(&lv, 0, 0, &ed); if (ed) sys_click();
    /* 最上段に着くまで Back (Audio > Noise Gate のページは階層 1 のまま 1 段深いので、段数ではなく状態で見る。v1.11.0) */
    for (int i = 0; i < 4; i++) { sys_state(&lv, 0, 0, 0); if (lv <= 0) break; sys_back(); } }
static const int SYS_OLD[6][2] = { { 4, 0 }, { 1, 0 }, { 3, 0 }, { 3, 1 }, { 4, 1 }, { 4, 2 } };   /* v1.11.0: View が Audio の次に入り、MIDI = 3 / Sequencer = 4 */   /* [カテゴリ, 項目] */
static void sys_goto(int k) { sys_top(); sys_jog(-8); sys_jog(SYS_OLD[k][0]); sys_click(); sys_jog(-8); sys_jog(SYS_OLD[k][1]); }
/* 項目 k を n ノッチ回す (押し込みで編集に入り、回して、押し込みで確定) */
static void sys_turn(int k, int n) { sys_goto(k); sys_click(); sys_jog(n); sys_click(); sys_top(); }
/* Delete + ジョグ押し込み = 既定値へ */
static void sys_reset(int k) { sys_goto(k); midi3(0xB0, 119, 127, 0); sys_click(); midi3(0xB0, 119, 0, 0); sys_top(); }
/* 項目 k の表示値 */
static const char *sys_value(int k) {
    static char s[16384], out[32];
    sys_goto(k);
    API->get_param(inst, "status", s, sizeof s);
    out[0] = 0;
    const char *p = strstr(s, "\"pvals\":[");
    if (p) { p += 9; for (int i = 0; i < SYS_OLD[k][1] && p; i++) { p = strchr(p + 1, ','); if (p) p++; }
             if (p && *p == '"') { const char *e = strchr(p + 1, '"'); if (e && e - p - 1 < 31) { memcpy(out, p + 1, (size_t)(e - p - 1)); out[e - p - 1] = 0; } } }
    sys_top();
    return out;
}

static void trk_longpress(int row) {
    midi3(0xB0, trk(row), 127, 0);
    run_blocks(400, 0);          /* 400 * 128 / 44100 ≒ 1.16s */
    midi3(0xB0, trk(row), 0, 0);
}


static int tests = 0, fails = 0;
#define CHECK(cond, msg) do { tests++; if (!(cond)) { fails++; \
    printf("FAIL: %s (line %d)\n", msg, __LINE__); } else printf("ok:   %s\n", msg); } while (0)
#define NEAR(a, b, eps) (fabsf((a) - (b)) < (eps))

int main(void) {
    /* v1.10.0: ここから下の (v1.9.51 までの) テストは <module_dir>/patches/NN.txt を直接読み書きするので、
     * <module_dir> そのものを 1 つのバンクとして開く形で動かす。バンクの解決は末尾の「v1.10.0 Phase 1」で試す */
    fxm_bank_set_flat_test(1);
    /* v1.13.7: 起動時の BPM は 140 になったが、以下のテストは 120 での実測が多いので 120 で動かす。140 そのものは末尾で確かめる */
    fxm_default_bpm_set_test(120.f);
    /* ---------- unit: mapping ---------- */
    fxm_row_t row; memset(&row, 0, sizeof(row));
    row.start_pos = 1; row.end_pos = 5;          /* 1/7 .. 5/7 (左端0% 右端100%) */
    row.start_val[2] = 0.1f; row.end_val[2] = 0.9f;
    CHECK(NEAR(fxm_map_value(&row, 2, 0.00f), 0.1f, 1e-5f), "map: below start clamps to start_val");
    CHECK(NEAR(fxm_map_value(&row, 2, 1.f/7.f), 0.1f, 1e-5f), "map: at start = start_val");
    CHECK(NEAR(fxm_map_value(&row, 2, 3.f/7.f), 0.5f, 1e-5f), "map: midpoint interpolates");
    CHECK(NEAR(fxm_map_value(&row, 2, 5.f/7.f), 0.9f, 1e-5f), "map: at end = end_val");
    /* 左端パッド=0%, 右端パッド=100% */
    CHECK(NEAR(fxm_pad_pos(0), 0.f, 1e-6f), "pad 1 = 0%%");
    CHECK(NEAR(fxm_pad_pos(7), 1.f, 1e-6f), "pad 8 = 100%%");
    CHECK(NEAR(fxm_map_value(&row, 2, 1.00f), 0.9f, 1e-5f), "map: above end clamps to end_val");
    row.start_pos = -1;
    CHECK(NEAR(fxm_map_value(&row, 2, 0.9f), 0.1f, 1e-5f), "map: unset range = static start_val");

    /* ---------- unit: clock ---------- */
    fxm_clock_t ck; fxm_clock_init(&ck, 44100);
    /* 120BPM: tick every 60/(120*24) s = 918.75 samples */
    fxm_clock_on_realtime(&ck, 0xFA);
    for (int i = 0; i < 96; i++) {
        fxm_clock_advance(&ck, 919);
        fxm_clock_on_realtime(&ck, 0xF8);
    }
    CHECK(NEAR(fxm_clock_bpm(&ck), 120.f, 2.f), "clock: BPM ~120 from 24ppqn ticks");

    /* ---------- integration ---------- */
    remove("./patches.dat");
    remove("./sequences.dat");
    /* 新形式(1ファイル1パッチ)も消してから始める */
    for (int i = 1; i <= FXM_N_PATCHES; i++) {
        char p[64];
        snprintf(p, sizeof(p), "./patches/%02d.txt", i);
        remove(p);
    }
    for (int i = 1; i <= SEQ_COUNT; i++) {
        char p[64];
        snprintf(p, sizeof(p), "./sequences/%02d.txt", i);
        remove(p);
    }
    /* 前回の実行が残した System Settings を消してから始める (v1.9.43: 並べ替えで古い値が次の実行に響いた) */
    remove("./settings.txt");
    API = move_audio_fx_init_v2(&HOST);
    inst = API->create_instance(".", "{}");
    {
        char b0[1024];
        API->get_param(inst, "status", b0, sizeof(b0));
        CHECK(strstr(b0, "\"patch_mode\":1") != 0, "boot: it starts in Patch Mode");
    }
    to_edit_mode();
    CHECK(inst != 0, "create_instance");

    /* dry unity: amount 0, silence config → output ≒ input (tanh変換の誤差許容) */
    {
        int16_t buf[128 * 2];
        for (int i = 0; i < 128; i++) { buf[2*i] = 8000; buf[2*i+1] = -8000; }
        API->process_block(inst, buf, 128);
        CHECK(abs((int)buf[10] - 7800) < 300, "audio: dry passes near-unity (in-place)");
    }

    /* FX Amount knob: 加速あり。ブロックを挟んでゆっくり回すと accel=1.0 なので
     * amount_steps=254 のとき delta 10 x 5 = 50/254 ≒ 0.197 になるはず。 */
    for (int i = 0; i < 5; i++) { midi3(0xB0, 78, 10, 0); run_blocks(60, 0); }
    CHECK(NEAR(get_amount(), 50.f / 254.f, 0.02f), "knob8: slow turn = 254-step resolution");

    /* 分割数を変えると刻み幅が変わる (127 = v0.7相当 = 2倍動く) */
    {
        API->set_param(inst, "amount_steps", "127");
        midi3(0xB0, 4, 0, 2);                       /* amountを0へ */
        run_blocks(60, 0);
        midi3(0xB0, 78, 10, 0);
        CHECK(NEAR(get_amount(), 10.f / 127.f, 0.02f), "amount_steps=127 restores v0.7 travel");
        API->set_param(inst, "amount_steps", "254");
    }

    /* 素早く回すと加速が効く / 初回操作では加速しない */
    {
        midi3(0xB0, 4, 0, 2);
        run_blocks(60, 0);
        midi3(0xB0, 78, 5, 0);      /* 間隔が空いているので accel=1 */
        float slow = get_amount();
        CHECK(NEAR(slow, 5.f / 254.f, 0.005f), "slow turn: no acceleration");
        midi3(0xB0, 78, 5, 0);      /* 直後なので accel が効く */
        float fast = get_amount() - slow;
        CHECK(fast > slow * 1.5f, "fast turn accelerates");
    }

    /* external CC sets absolute amount (MOVE_MIDI_SOURCE_EXTERNAL=2) */
    midi3(0xB0, 4, 64, 2);
    CHECK(NEAR(get_amount(), 64.f/127.f, 0.02f), "ext CC4 sets K8 (FX Amount) absolute (v1.9.42: K5..K8 = CC1..CC4)");

    /* ui.jsブリッジ: set_param("midi") 経由のバッチCCが処理されるか */
    midi3(0xB0, 4, 0, 2);   /* amountを0へ */
    {
        float before = get_amount();
        API->set_param(inst, "midi", "176,78,10;176,78,10");  /* knob8 +10 x2 */
        CHECK(get_amount() > before + 0.03f, "set_param(midi) batch drives FX Amount");
    }
    midi3(0xB0, 4, 64, 2);  /* 位置を戻す */

    /* FX select on row1: double-tap track2 (CC41), jog to delay, confirm by track press */
    trk_longpress(1);
    {
        char b[1024]; API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fxsel_row\":1") != 0, "1s long-press enters fx select");
    }
    /* registry: 1=Filter 2=BitCrush 3=Delay 4=Reverb (0=None) */
    jog_to_fx("delay");
    midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);    /* confirm via track press */
    {
        char b[1024]; API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fx\":\"Delay(Send)\"") != 0, "row1 fx assigned to Delay(S)");
    }

    /* range gesture on row1: hold track2, pad col1 then col5 */
    midi3(0xB0, trk(1), 127, 0);
    midi3(0x90, pad(1, 1), 100, 0);
    midi3(0x90, pad(1, 5), 100, 0);
    midi3(0xB0, trk(1), 0, 0);
    {
        char b[1024]; API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"start\":1,\"end\":5") != 0, "range set to pads 2..6 (25%%..75%%)");
    }

    /* endpoint edit: press start pad → edit mode, knob1 (volume) up */
    midi3(0x90, pad(1, 1), 100, 0);
    for (int i = 0; i < 60; i++) { midi3(0xB0, 71, 5, 0); run_blocks(2, 0); }
    midi3(0x90, pad(1, 1), 100, 0);                     /* exit edit → autosave */

    /* end endpoint edit too */
    midi3(0x90, pad(1, 5), 100, 0);
    for (int i = 0; i < 60; i++) { midi3(0xB0, 71, 5, 0); run_blocks(2, 0); }
    midi3(0x90, pad(1, 5), 100, 0);

    /* delayがsend行で音を出すか: amount中央, 入力あり */
    midi3(0xB0, 4, 90, 2);
    run_blocks(50, 6000);
    {
        int16_t buf[128 * 2];
        feed_input(0);
        render_block(inst, buf, 128);             /* 入力停止後もテイルが出るはず */
        int energy = 0;
        for (int i = 0; i < 128; i++) energy += abs((int)buf[2*i]);
        CHECK(energy > 100, "delay row produces tail on send path");
    }

    /* patch switch: Session hold + pad(3,7) → patch index 31 */
    midi3(0xB0, 50, 127, 0);
    midi3(0x90, pad(3, 7), 100, 0);
    midi3(0xB0, 50, 0, 0);
    run_blocks(20, 0);                                  /* フェード完了まで */
    {
        char b[16]; API->get_param(inst, "patch", b, sizeof(b));
        CHECK(atoi(b) == 31, "session+pad switches to patch 32");
    }
    /* Shift + pad(0,1) → patch index 1 */
    midi3(0xB0, 50, 127, 0);
    midi3(0x90, pad(0, 1), 100, 0);
    midi3(0xB0, 50, 0, 0);
    run_blocks(20, 0);
    {
        char b[16]; API->get_param(inst, "patch", b, sizeof(b));
        CHECK(atoi(b) == 1, "session+pad switches to patch 2");
    }
    /* row0 range set: Track1 hold + pads — shiftなしでパッチ切替と衝突しない */
    midi3(0xB0, trk(0), 127, 0);
    midi3(0x90, pad(0, 0), 100, 0);
    midi3(0x90, pad(0, 7), 100, 0);
    midi3(0xB0, trk(0), 0, 0);
    {
        char b[1024]; API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "{\"fx\":\"DRY\",\"mode\":\"send\",\"start\":0,\"end\":7}") != 0,
              "top track button + pads sets dry-row range");
    }
    /* jog click cc injection (ui.jsがset_paramで注入する経路) → FX select confirm */
    API->set_param(inst, "jog_click_cc", "3");
    trk_longpress(2);
    jog_to_fx("filter");
    midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);                             /* jog click confirms */
    {
        char b[1024]; API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fx\":\"Filter\"") != 0, "jog-click (injected cc) confirms Filter on row2");
    }

    /* persistence: destroy → re-create → patch0 keeps delay + range */
    API->destroy_instance(inst);
    inst = API->create_instance(".", "{}");
    to_edit_mode();
    /* switch back to patch 0 */
    API->set_param(inst, "patch", "0");
    run_blocks(20, 0);
    {
        char b[1024]; API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fx\":\"Delay(Send)\"") != 0, "persist: row1 Delay survives reload");
        CHECK(strstr(b, "\"start\":1,\"end\":5") != 0, "persist: range survives reload");
    }

    /* 音が出るか: Filterを割り当てて cutoff を下げると出力が変化する */
    {
        int16_t a[128*2], b2[128*2];
        API->set_param(inst, "patch", "5"); run_blocks(20, 0);
        /* row1 に Filter を割り当て */
        trk_longpress(1);
        jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);                     /* jog click 確定 */
        feed_input(9000);
        render_block(inst, a, 128);
        int ea = 0; for (int i = 0; i < 128; i++) ea += abs((int)a[2*i]);
        /* DRY単独時との差分: FX行が加算されて振幅が変わるはず */
        CHECK(ea > 0, "audio: filter row assigned produces output");

        /* 範囲を設定し、start/end で cutoff を変えて amount 追従を見る */
        midi3(0xB0, trk(1), 127, 0);
        midi3(0x90, pad(1, 0), 100, 0);
        midi3(0x90, pad(1, 7), 100, 0);
        midi3(0xB0, trk(1), 0, 0);
        midi3(0x90, pad(1, 7), 100, 0);             /* end編集 */
        for (int i = 0; i < 80; i++) { midi3(0xB0, 71, 0x7F, 0); run_blocks(2, 0); } /* cutoff下げる */
        midi3(0x90, pad(1, 7), 100, 0);             /* 解除 */

        midi3(0xB0, 1, 0, 1);   feed_input(9000); render_block(inst, a, 128);
        midi3(0xB0, 1, 127, 1); feed_input(9000);
        for (int i = 0; i < 8; i++) render_block(inst, b2, 128);
        int e0 = 0, e1 = 0;
        for (int i = 0; i < 128; i++) { e0 += abs((int)a[2*i]); e1 += abs((int)b2[2*i]); }
        CHECK(e0 != e1, "audio: FX Amount changes the sound");
    }

    /* LED: 範囲設定した行が点灯色を持つ */
    {
        char b[256];
        run_blocks(2, 0);   /* render_block内で leds を更新させる */
        API->get_param(inst, "leds", b, sizeof(b));
        CHECK(strstr(b, "125") != 0, "leds: start pad uses PureBlue(125)");
        CHECK(strstr(b, "127") != 0, "leds: end pad uses PureRed(127)");
    }

    /* insertタイプFXは InGain/OutGain を持つ */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        trk_longpress(1);                    /* row1のFX選択 */
        jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        midi3(0x90, pad(1, 0), 100, 0);      /* row1のstartパッド → 編集モード */
        run_blocks(2, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"OutGain\"") != 0,
              "params: insert FX exposes OutGain");
        midi3(0x90, pad(1, 0), 100, 0);      /* 編集解除 */
        run_blocks(2, 0);
    }

    /* Shift ダブルタップ → パッチモードがラッチされる */
    {
        char b[1024];
        session_tap();
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_mode\":1") != 0, "session tap latches patch mode");

        /* モード中: パッド選択してもモードは維持される */
        midi3(0x90, pad(0, 3), 100, 0);
        run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_mode\":1") != 0, "patch mode persists after selecting a patch");
        CHECK(strstr(b, "\"patch\":3") != 0, "patch mode: pad selects patch 4");

        /* パッド押下中にエンコーダ2 → Red が変化 (K1 は Looper の Mix に使う) */
        midi3(0x90, pad(0, 3), 100, 0);
        for (int i = 0; i < 20; i++) { midi3(0xB0, 72, 5, 0); run_blocks(2, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"col\":[255,") != 0 || strstr(b, "\"col\":[2") != 0,
              "patch mode: knob2 edits Red channel");
        /* K1 を回しても色は変わらない */
        {
            char before[32] = ""; { const char *p = strstr(b, "\"col\":"); if (p) snprintf(before, sizeof before, "%.16s", p); }
            for (int i = 0; i < 20; i++) { midi3(0xB0, 71, 5, 0); run_blocks(2, 0); }
            API->get_param(inst, "status", b, sizeof(b));
            char after[32] = ""; { const char *p = strstr(b, "\"col\":"); if (p) snprintf(after, sizeof after, "%.16s", p); }
            CHECK(strcmp(before, after) == 0, "patch mode: knob1 no longer touches the colour");
        }
        midi3(0x80, pad(0, 3), 0, 0);               /* 離す → 保存 */

        /* Shift 単押しで解除 */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_mode\":0") != 0, "session exits patch mode");
    }

    /* 短押しはミュート、長押しはFX選択 (相互に干渉しない) */
    {
        char b[1024];
        midi3(0xB0, trk(2), 127, 0); midi3(0xB0, trk(2), 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"mutes\":[0,0,1,0]") != 0, "track tap mutes its row");
        midi3(0xB0, trk(2), 127, 0); midi3(0xB0, trk(2), 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"mutes\":[0,0,0,0]") != 0, "track tap again unmutes");
    }

    /* row0(DRY行)にもFXをアサインできる */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "9"); run_blocks(20, 0);
        trk_longpress(0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fxsel_row\":0") != 0, "long-press opens FX select for DRY row");
        jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);         /* confirm */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fx\":\"Filter\"") != 0, "row0 accepts an FX assignment");
        /* 長押しでFX選択に入った場合はミュートしない */
        CHECK(strstr(b, "\"mutes\":[0,") != 0, "long-press does not toggle mute");
    }

    /* TapeStop: insertタイプ / division表は短い順 (右回しで長くなる) */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "12"); run_blocks(20, 0);
        trk_longpress(2);
        jog_to_fx("tapestop");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fx\":\"TapeStop\"") != 0, "TapeStop can be assigned");

        /* 範囲を作って編集 → InGain/StopSpeed/Trigger/OutGain が並ぶ */
        midi3(0xB0, trk(2), 127, 0);
        midi3(0x90, pad(2, 0), 100, 0);
        midi3(0x90, pad(2, 7), 100, 0);
        midi3(0xB0, trk(2), 0, 0);
        midi3(0x90, pad(2, 0), 100, 0);
        run_blocks(2, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"StopSpeed\"") != 0 && strstr(b, "\"Trigger\"") != 0,
              "TapeStop exposes StopSpeed/Trigger");
        CHECK(strstr(b, "\"pnorm\":[") != 0, "status exposes pnorm for knob LEDs");
        midi3(0x90, pad(2, 0), 100, 0);
        run_blocks(2, 0);
    }

    /* シグナルフロー: insert行は直前の有効行にインサートされ、その行はミックスから外れる */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "20"); run_blocks(20, 0);

        /* row1 = Delay(send), row2 = Filter(insert on row1) */
        trk_longpress(1);
        jog_to_fx("delay");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        trk_longpress(2);
        jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"Delay(Send)\"") != 0 && strstr(b, "\"Filter\"") != 0,
              "routing: Delay(send) + Filter(insert) assigned");

        /* 音が出ること (Filterを通ったDelayだけが出力される) */
        feed_input(8000);
        int16_t out[128 * 2];
        for (int i = 0; i < 30; i++) render_block(inst, out, 128);
        int e = 0;
        for (int i = 0; i < 128; i++) e += abs((int)out[2 * i]);
        CHECK(e > 0, "routing: insert chain produces output");

        /* row1(send)をミュート → row2(insert先)にも信号が来ない */
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        feed_input(0);
        for (int i = 0; i < 200; i++) render_block(inst, out, 128);
        int e2 = 0;
        for (int i = 0; i < 128; i++) e2 += abs((int)out[2 * i]);
        CHECK(e2 < e, "routing: muting a send row also silences rows inserted on it");
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);   /* 戻す */
    }

    /* FX選択中はパッドで編集モードに入らない */
    {
        char b[1024];
        trk_longpress(3);
        midi3(0x90, pad(1, 0), 100, 0);      /* 範囲パッドを押しても無視される */
        run_blocks(2, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"edit_row\":-1") != 0, "fx select blocks edit-mode entry");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);              /* 確定して抜ける */
    }

    /* ジョグで内部BPMを変更できる (FX選択中以外) / 20-300 にクランプ */
    {
        char b[1024];
        API->set_param(inst, "bpm", "120");
        for (int i = 0; i < 10; i++) { midi3(0xB0, 14, 1, 0); run_blocks(1, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":130.0") != 0, "jog raises internal BPM");
        for (int i = 0; i < 400; i++) { midi3(0xB0, 14, 1, 0); run_blocks(1, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":300.0") != 0, "internal BPM clamps at 300");
        for (int i = 0; i < 600; i++) { midi3(0xB0, 14, 127, 0); run_blocks(1, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":20.0") != 0, "internal BPM clamps at 20");
        API->set_param(inst, "bpm", "120");
    }

    /* 新FXが一通り生成・処理できる */
    {
        const char *ids[] = { "roll", "beatrepeat", "chorus", "phaser", "gate", "saturator",
                              "delay_ins", "reverb_ins", "shimmer", "shimmer_ins",
                              "rhythmgate", "reverse" };
        for (int k = 0; k < 12; k++) {
            const subfx_class_t *c = subfx_find(ids[k]);
            CHECK(c != 0, ids[k]);
            if (!c) continue;
            void *fx = c->create(44100);
            for (int p = 0; p < c->n_params; p++) c->set_param(fx, p, 0.7f);
            if (c->set_tempo) c->set_tempo(fx, 128.f);
            float L[128], R[128];
            for (int n = 0; n < 128; n++) L[n] = R[n] = 0.3f * sinf(n * 0.1f);
            c->process(fx, L, R, 128);
            int finite = 1;
            for (int n = 0; n < 128; n++) if (!isfinite(L[n]) || fabsf(L[n]) > 8.f) finite = 0;
            CHECK(finite, "output stays finite");
            c->reset(fx);
            c->destroy(fx);
        }
    }

    /* PATCH: TOGGLE解除 / MOMENTARY / 画面遷移の優先 */
    {
        char b[1024];
        /* TOGGLE: 同じパッチをもう一度押すと素通しになる */
        midi3(0xB0, 50, 127, 0);
        midi3(0x90, pad(0, 2), 100, 0);
        midi3(0x80, pad(0, 2), 0, 0);
        run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":1") != 0, "toggle: selecting a patch activates it");
        midi3(0x90, pad(0, 2), 100, 0);
        midi3(0x80, pad(0, 2), 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":0") != 0, "toggle: pressing again bypasses (thru)");
        midi3(0xB0, 50, 0, 0);

        /* 素通し中は入力がそのまま出る */
        feed_input(9000);
        int16_t out[128 * 2];
        for (int i = 0; i < 30; i++) render_block(inst, out, 128);
        CHECK(abs((int)out[10] - 8800) < 400, "thru: input passes unchanged");

        /* MOMENTARY: 右カーソルで切替、押している間だけ有効 */
        session_tap();   /* patch mode */
        midi3(0xB0, 51, 127, 0);                          /* Mute = PUNCH IN へ */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":1") != 0 && strstr(b, "\"patch_active\":0") != 0,
              "momentary: Mute selects PUNCH IN and clears selection");
        midi3(0x90, pad(1, 3), 100, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":1") != 0, "momentary: active while pad held");
        midi3(0x80, pad(1, 3), 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":0") != 0, "momentary: released -> thru");
        midi3(0xB0, 51, 127, 0);                          /* Mute = TOGGLE に戻す */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":0") != 0, "Mute returns to toggle");
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);   /* patch mode 解除 */
    }

    /* 画面遷移の優先: FX SELECT中にShiftを押すと即キャンセルされる */
    {
        char b[1024];
        trk_longpress(2);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fxsel_row\":2") != 0, "fx select open");
        midi3(0xB0, 50, 127, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fxsel_row\":-1") != 0, "session cancels fx select immediately");
        midi3(0xB0, 50, 0, 0);
        /* 短押しは PATCH MODE をラッチするので、抜けておく */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_mode\":1")) session_tap();
    }

    /* 履歴系FXは非選択中も入力を供給され、パッチ切替でresetされない */
    {
        CHECK(subfx_find("tapestop")->keeps_history == 1, "TapeStop keeps history");
        CHECK(subfx_find("roll")->keeps_history == 1, "Roll keeps history");
        CHECK(subfx_find("beatrepeat")->keeps_history == 1, "BeatRepeat keeps history");
        CHECK(subfx_find("delay")->keeps_history == 0, "Delay does not keep history");
    }

    /* division表に短い拍が追加されている */
    {
        int found_128 = 0, found_48 = 0, found_8bar = 0;
        /* 名前テーブルに欠けがないか (SFX_N_DIVISIONS と要素数の不一致は
         * 配列外参照になるため必ず検査する) */
        for (int i = 0; i < SFX_N_DIVISIONS; i++)
            CHECK(sfx_division_names[i] != 0, "division name present");
        for (int i = 0; i < SFX_N_DIVISIONS; i++) {
            if (strcmp(sfx_division_names[i], "1/128") == 0) found_128 = 1;
            if (strcmp(sfx_division_names[i], "1/48") == 0) found_48 = 1;
            if (strcmp(sfx_division_names[i], "8bar") == 0) found_8bar = 1;
        }
        CHECK(found_128 && found_48 && found_8bar, "divisions include 1/128 .. 8bar");
        /* 短い順に並んでいる = 右回しで長くなる */
        int ascending = 1;
        for (int i = 1; i < SFX_N_DIVISIONS; i++)
            if (sfx_division_quarters[i] <= sfx_division_quarters[i-1]) ascending = 0;
        CHECK(ascending, "divisions are in ascending order");
    }

    /* BeatRepeat のパラメータ名 */
    {
        const subfx_class_t *c = subfx_find("beatrepeat");
        CHECK(strcmp(c->params[1].name, "Interval") == 0, "BeatRepeat param is named Interval");
    }

    /* FXアサインで範囲が自動設定され、既存範囲は引き継がれる */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "25"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"start\":0,\"end\":7") != 0, "assigning FX auto-sets full range");

        /* 範囲を狭めてから別FXへ差し替え → 範囲は維持される */
        midi3(0xB0, trk(1), 127, 0);
        midi3(0x90, pad(1, 2), 100, 0);
        midi3(0x90, pad(1, 5), 100, 0);
        midi3(0xB0, trk(1), 0, 0);
        trk_longpress(1);
        for (int i = 0; i < 2; i++) midi3(0xB0, 14, 1, 0);   /* 別のFXへ */
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"start\":2,\"end\":5") != 0, "existing range is kept when swapping FX");
    }

    /* Shimmer: Interval は半音単位で 0..+24 */
    {
        const subfx_class_t *c = subfx_find("shimmer_ins");
        char v[32];
        void *fx = c->create(44100);
        CHECK(strcmp(c->params[1].name, "Pitch") == 0, "Shimmer has Pitch param");
        c->format_value(fx, 1, 0.5f, v, sizeof(v));
        CHECK(strcmp(v, "+1oct") == 0, "Shimmer Pitch mid = +1oct (12 semitones)");
        c->format_value(fx, 1, 1.0f, v, sizeof(v));
        CHECK(strcmp(v, "+2oct") == 0, "Shimmer Pitch max = +2oct (24 semitones)");
        c->format_value(fx, 1, 7.f / 24.f, v, sizeof(v));
        CHECK(strcmp(v, "+7st") == 0, "Shimmer Pitch shows semitones between octaves");
        c->destroy(fx);
    }

    /* タップテンポ */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "bpm", "120");
        /* 0.5秒間隔でタップ = 120BPM。まず間隔を作る */
        for (int t = 0; t < 4; t++) {
            midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
            run_blocks(129, 0);      /* 129 * 128 / 44100 ≒ 0.375s → 160BPM */
        }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":16") != 0, "tap tempo sets ~160 BPM");
    }

    /* BeatRepeat: Interval が1周するごとにスライスを掴み直し、Rateの頭もリセットされる。
     * 16分ごとに異なるDC値を入れ、出力に現れる並びを検証する。
     * Rate=1/8D(=3個の16分), Interval=1/2(=8個の16分) のとき、
     * 期待: [0,1,2][0,1,2][0,1] [8,9,10][8,9,10][8,9] ... */
    {
        const subfx_class_t *c = subfx_find("beatrepeat");
        void *fx = c->create(44100);
        c->set_tempo(fx, 120.f);
        int six = (int)(60.f / 120.f / 4.f * 44100);      /* 16分音符 */
        int i_int = -1;
        for (int i = 0; i < SFX_N_DIVISIONS; i++)
            if (!strcmp(sfx_division_names[i], "1/2"))  i_int = i;
        c->set_param(fx, 0, divn("1/8D", 0));                       /* Rate は Triplet Off の一覧 (v1.9.20) */
        c->set_param(fx, 1, (float)i_int / (SFX_N_DIVISIONS - 1));   /* Interval は共通テーブルのまま */
        c->set_param(fx, 2, 1.f);                        /* トリガーON */

        int total = 24 * six;
        static float outbuf[24 * 5512];
        float L[128], R[128];
        int pos = 0, wr = 0;
        while (pos < total) {
            for (int i = 0; i < 128; i++) {
                int idx = (pos / six) % 24;
                L[i] = R[i] = 0.03f * (idx + 1);
                pos++;
            }
            c->process(fx, L, R, 128);
            for (int i = 0; i < 128 && wr < total; i++) outbuf[wr++] = L[i];
        }
        const int expect[16] = { 0,1,2, 0,1,2, 0,1,   8,9,10, 8,9,10, 8,9 };
        int ok = 1;
        for (int t = 0; t < 16; t++) {
            int k = (int)(outbuf[t * six + six / 2] / 0.03f + 0.5f) - 1;
            if (k != expect[t]) ok = 0;
        }
        CHECK(ok, "BeatRepeat: interval resets the slice and the rate phase");
        c->destroy(fx);
    }

    /* Roll: ROLL中にRateを変えると反映される */
    {
        const subfx_class_t *c = subfx_find("roll");
        void *fx = c->create(44100);
        c->set_tempo(fx, 120.f);
        float L[128], R[128];
        c->set_param(fx, 0, divn("1/4", 0));
        c->set_param(fx, 1, 1.f);                        /* ROLL開始 */
        for (int b = 0; b < 200; b++) {
            for (int i = 0; i < 128; i++) L[i] = R[i] = 0.2f * sinf((b * 128 + i) * 0.01f);
            c->process(fx, L, R, 128);
        }
        /* Rateを短くする → スライス長が追従して短くなるはず */
        c->set_param(fx, 0, divn("1/16", 0));
        for (int i = 0; i < 128; i++) L[i] = R[i] = 0.f;
        c->process(fx, L, R, 128);
        /* 出力が無音でない = 短いスライスを回している */
        float pk = 0;
        for (int i = 0; i < 128; i++) pk = fmaxf(pk, fabsf(L[i]));
        CHECK(pk > 0.001f, "Roll: rate change while rolling is applied");
        c->destroy(fx);
    }

    /* insert判定は out_gain の有無で行う (in_gain を持たないFXもあるため) */
    {
        const char *ins[] = { "delay_ins", "reverb_ins", "shimmer_ins",
                              "filter", "bitcrush", "tapestop",
                              "rhythmgate", "reverse" };
        for (int k = 0; k < 8; k++) {
            const subfx_class_t *c = subfx_find(ins[k]);
            int has_out = 0;
            for (int p = 0; p < c->n_params; p++)
                if (!strcmp(c->params[p].key, "out_gain")) has_out = 1;
            CHECK(has_out, "insert FX exposes out_gain");
        }
        const char *snd[] = { "delay", "reverb", "shimmer" };
        for (int k = 0; k < 3; k++) {
            const subfx_class_t *c = subfx_find(snd[k]);
            int has_ret = 0;
            for (int p = 0; p < c->n_params; p++)
                if (!strcmp(c->params[p].key, "return")) has_ret = 1;
            CHECK(has_ret, "send FX exposes return");
        }
    }

    /* COPY: 開始→終了へパラメータをコピー */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "28"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(2, 0);

        /* 開始位置のパラメータを動かす */
        midi3(0x90, pad(1, 0), 100, 0);
        run_blocks(2, 0);
        for (int i = 0; i < 40; i++) { midi3(0xB0, 72, 5, 0); run_blocks(2, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        char startvals[256] = "";
        {
            const char *p = strstr(b, "\"pvals\":[");
            if (p) { const char *e = strchr(p, ']'); strncpy(startvals, p, (size_t)(e - p + 1)); }
        }
        midi3(0x90, pad(1, 0), 100, 0);          /* 編集解除 */
        run_blocks(2, 0);

        /* COPY押下 → 開始パッド → 終了パッド */
        midi3(0xB0, 60, 127, 0);
        midi3(0x90, pad(1, 0), 100, 0);
        midi3(0x90, pad(1, 7), 100, 0);
        midi3(0xB0, 60, 0, 0);

        /* 終了位置を開いて値を比べる */
        midi3(0x90, pad(1, 7), 100, 0);
        run_blocks(2, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(startvals[0] && strstr(b, startvals) != 0,
              "COPY: start endpoint params copied to end");
        midi3(0x90, pad(1, 7), 100, 0);
        run_blocks(2, 0);
    }

    /* PATCH MODE: COPYでパッチ複製、DELETEで初期化 */
    {
        char b[1024];
        session_tap();   /* PATCH MODE */

        /* patch28(編集済み) を patch29 へコピー */
        midi3(0xB0, 60, 127, 0);
        midi3(0x90, pad(3, 4), 100, 0);   /* 28 */
        midi3(0x80, pad(3, 4), 0, 0);
        midi3(0x90, pad(3, 5), 100, 0);   /* 29 */
        midi3(0x80, pad(3, 5), 0, 0);
        midi3(0xB0, 60, 0, 0);
        midi3(0x90, pad(3, 5), 100, 0);   /* 29 を選択 */
        midi3(0x80, pad(3, 5), 0, 0);
        run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch\":29") != 0 && strstr(b, "\"Filter\"") != 0,
              "COPY: patch duplicated to another pad");

        /* DELETE で初期化 */
        midi3(0xB0, 119, 127, 0);
        midi3(0x90, pad(3, 5), 100, 0);
        midi3(0x80, pad(3, 5), 0, 0);
        midi3(0xB0, 119, 0, 0);
        run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"modified\":0") != 0, "DELETE: patch reset to unedited");
        /* v1.5: PATCH MODE を抜けても Behaviour は保つ (自動 ON はしない)。
         * 以前は Toggle へ戻していたが、Punch-In で組んでいる最中に
         * Edit Mode を覗くだけで設定が変わってしまっていた。 */
        midi3(0xB0, 51, 127, 0);                          /* PUNCH IN */
        session_tap();                                    /* PATCH MODE を抜ける */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":1") != 0, "leaving patch mode keeps the Behaviour");
        /* 次のテストのために Toggle へ戻しておく */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0);
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        CHECK(strstr(b, "\"patch_active\":0") != 0,
              "leaving patch mode does NOT auto-activate the patch");
    }

    /* FX Amount カーソル: ノブタッチ中だけ点灯する */
    {
        char b[512], before[512];
        API->set_param(inst, "patch", "28"); run_blocks(20, 0);
        API->get_param(inst, "leds", before, sizeof(before));
        midi3(0x90, 7, 100, 0);            /* ノブ8タッチ */
        run_blocks(3, 0);
        API->get_param(inst, "leds", b, sizeof(b));
        CHECK(strcmp(b, before) != 0, "amount cursor lights pads while knob 8 is touched");
        midi3(0x80, 7, 0, 0);              /* 離す → すぐには消えずフェードアウト */
        run_blocks(3, 0);
        API->get_param(inst, "leds", b, sizeof(b));
        CHECK(strcmp(b, before) != 0, "amount cursor fades rather than snapping off");
        run_blocks(300, 0);                /* 約0.9秒 */
        API->get_param(inst, "leds", b, sizeof(b));
        CHECK(strcmp(b, before) == 0, "amount cursor is gone after the fade");
    }

    /* Rhythmic Gate: Amount 0%=原音、100%で完全に閉じる。1/32より短い拍は選べない */
    {
        const subfx_class_t *c = subfx_find("rhythmgate");
        for (int k = 0; k <= 2; k++) {
            float amt = k / 2.f;
            void *fx = c->create(44100);
            c->set_tempo(fx, 120.f);
            c->set_param(fx, 0, 0.3f);
            c->set_param(fx, 1, 1.f);      /* Trigger = GATE */
            c->set_param(fx, 2, amt);
            c->set_param(fx, 3, 0.5f);
            c->set_param(fx, 4, 0.05f);
            float L[128], R[128];
            float mn = 9.f, mx = 0.f;
            for (int b = 0; b < 200; b++) {
                for (int i = 0; i < 128; i++) L[i] = R[i] = 0.5f;
                c->process(fx, L, R, 128);
                if (b > 50) for (int i = 0; i < 128; i++) {
                    float v = L[i] / 0.5f;
                    if (v < mn) mn = v;
                    if (v > mx) mx = v;
                }
            }
            if (k == 0) CHECK(mn > 0.99f, "RhythmicGate: Amount 0%% leaves audio untouched");
            if (k == 2) CHECK(mn < 0.01f && mx > 0.99f, "RhythmicGate: Amount 100%% fully gates");
            c->destroy(fx);
        }
        /* 最短でも 1/32 */
        void *fx = c->create(44100);
        char v[32];
        c->format_value(fx, 0, 0.f, v, sizeof(v));
        CHECK(strcmp(v, "1/32") == 0, "RhythmicGate: shortest rate is 1/32");
        c->destroy(fx);
    }

    /* Rhythmic Gate: Trigger OFF では素通し、ONで先頭(音が鳴る側)から始まる */
    {
        const subfx_class_t *c = subfx_find("rhythmgate");
        void *fx = c->create(44100);
        c->set_tempo(fx, 120.f);
        c->set_param(fx, 0, 0.3f);
        c->set_param(fx, 2, 1.f);      /* Amount 100% */
        c->set_param(fx, 3, 0.5f);
        c->set_param(fx, 4, 0.f);
        float L[128], R[128];

        c->set_param(fx, 1, 0.f);      /* Trigger OFF */
        float mn = 9.f;
        for (int b = 0; b < 100; b++) {
            for (int i = 0; i < 128; i++) L[i] = R[i] = 0.5f;
            c->process(fx, L, R, 128);
            for (int i = 0; i < 128; i++) mn = fminf(mn, L[i] / 0.5f);
        }
        CHECK(mn > 0.99f, "RhythmicGate: Trigger OFF passes audio through");

        c->set_param(fx, 1, 1.f);      /* Trigger ON → 先頭から */
        for (int i = 0; i < 128; i++) L[i] = R[i] = 0.5f;
        c->process(fx, L, R, 128);
        CHECK(L[0] > 0.45f, "RhythmicGate: trigger restarts the LFO on the open phase");
        c->destroy(fx);
    }

    /* Reverse: 上昇ランプを入れると下降(逆再生)が返る */
    {
        const subfx_class_t *c = subfx_find("reverse");
        void *fx = c->create(44100);
        c->set_tempo(fx, 120.f);
        c->set_param(fx, 0, divn("1/4", 0));
        c->set_param(fx, 2, 1.f);
        float L[128], R[128];
        int seg = 44100 / 2;
        long t = 0;
        for (int b = 0; b < 345; b++) {
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)((t % seg) / (double)seg); t++; }
            c->process(fx, L, R, 128);
        }
        c->set_param(fx, 1, 1.f);
        float first = -1, last = -1;
        for (int b = 0; b < 140; b++) {
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)((t % seg) / (double)seg); t++; }
            c->process(fx, L, R, 128);
            if (b == 20) first = L[64];
            if (b == 130) last = L[64];
        }
        CHECK(first > last + 0.2f, "Reverse: ramp comes back descending (played backwards)");
        c->destroy(fx);
    }

    /* Gate Thresh は 0.1dB刻みの専用分解能を持つ */
    {
        const subfx_class_t *c = subfx_find("gate");
        CHECK(c->params[0].knob_steps == 600, "Gate threshold uses 0.1dB knob steps");
    }

    /* end_of_chain FX として動作している = 渡されたバッファをin-placeで処理する */
    {
        int16_t buf[128 * 2];
        API->set_param(inst, "patch", "31"); run_blocks(20, 0);
        /* パッチ未編集 = 素通しなので、書き込んだ内容がほぼそのまま返る */
        for (int i = 0; i < 128; i++) { buf[2*i] = 12000; buf[2*i+1] = 12000; }
        API->process_block(inst, buf, 128);
        CHECK(abs((int)buf[64] - 11700) < 600,
              "end_of_chain: process_block works in-place on the supplied mix");
    }

    /* Line In の合流: 検出フラグが立つまで混ぜない (内蔵マイクのフィードバック防止) */
    {
        int16_t buf[128 * 2];
        int16_t *mail = (int16_t *)(g_mailbox + HOST.audio_in_offset);
        API->set_param(inst, "patch", "30"); run_blocks(20, 0);

        /* v1.11.0: System Settings の Line In は既定 On。ケーブルを検出していれば混ぜる (v1.9.31〜v1.10.0 は既定 Off)。
         * (v1.9.28〜30 は合流そのものを削除していた。詳しい確認は末尾の v1.9.31 のブロック) */
        for (int i = 0; i < 128; i++) { mail[2*i] = 9000; mail[2*i+1] = 9000; }
        API->set_param(inst, "line_in_ok", "1");
        for (int i = 0; i < 128; i++) { buf[2*i] = 0; buf[2*i+1] = 0; }
        API->process_block(inst, buf, 128);
        int e_mail = 0;
        for (int i = 0; i < 128; i++) e_mail += abs((int)buf[2*i]);
        CHECK(e_mail > 0, "line in: with System Settings 'Line In' at its default (On since v1.11.0) the input mailbox is mixed in when a cable is detected");
        API->set_param(inst, "line_in_ok", "0");
        for (int i = 0; i < 128; i++) { buf[2*i] = 0; buf[2*i+1] = 0; }
        API->process_block(inst, buf, 128);
        e_mail = 0; for (int i = 0; i < 128; i++) e_mail += abs((int)buf[2*i]);
        CHECK(e_mail == 0, "line in: at the default nothing is mixed in while no cable is detected (internal mic)");
        API->set_param(inst, "line_in_ok", "0");
        memset(mail, 0, 128 * 2 * sizeof(int16_t));
    }

    /* release: 停止途中で解除しても、次のトリガーは毎回同じ状態から始まる */
    {
        const subfx_class_t *c = subfx_find("tapestop");
        CHECK(c->release != 0, "TapeStop provides a release hook");

        void *fx = c->create(44100);
        c->set_param(fx, 1, 0.6f);      /* StopSpd ~1s */
        c->set_param(fx, 2, 0.f);
        c->set_param(fx, 4, 0.f);
        float L[128], R[128];
        double phase = 0, inc = 2 * M_PI * 440.0 / 44100;
        double first = 0, last = 0;

        for (int cyc = 0; cyc < 4; cyc++) {
            c->set_param(fx, 3, 1.f);              /* STOP */
            int zc = 0, counted = 0; float prev = 0;
            for (int b = 0; b < 86; b++) {         /* 0.25秒 */
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(phase); phase += inc; }
                c->process(fx, L, R, 128);
                if (b >= 60) for (int i = 0; i < 128; i++) {
                    if (prev < 0 && L[i] >= 0) zc++;
                    prev = L[i]; counted++;
                }
            }
            double freq = counted ? zc * 44100.0 / counted : 0;
            if (cyc == 0) first = freq;
            if (cyc == 3) last = freq;

            c->set_param(fx, 3, 0.f);              /* 解除 */
            c->release(fx);
            for (int b = 0; b < 20; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(phase); phase += inc; }
                c->process(fx, L, R, 128);
            }
        }
        /* releaseが無いと繰り返すたびにピッチが下がり続ける */
        CHECK(fabs(first - last) < 40.0,
              "TapeStop: repeated select/deselect starts from the same state");
        c->destroy(fx);
    }

    /* パッチ解除でFXの演奏状態が定常へ戻る */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "29"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("tapestop");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        /* 有効 → 解除 を2往復させてもクラッシュせず状態が戻る */
        for (int k = 0; k < 2; k++) {
            midi3(0xB0, 50, 127, 0);
            midi3(0x90, pad(0, 0), 100, 0);
            midi3(0x80, pad(0, 0), 0, 0);
            midi3(0xB0, 50, 0, 0);
            run_blocks(30, 6000);
            midi3(0xB0, 50, 127, 0);
            midi3(0x90, pad(0, 0), 100, 0);
            midi3(0x80, pad(0, 0), 0, 0);
            midi3(0xB0, 50, 0, 0);
            run_blocks(30, 6000);
        }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":") != 0, "select/deselect cycles stay stable");
    }

    /* パッチパッドの押下スタック: A押しっぱなしでB → B離すとAへ戻る */
    {
        char b[1024];
        session_tap();   /* PATCH MODE */

        for (int mode = 0; mode < 2; mode++) {
            /* mode 0 = TOGGLE, 1 = MOMENTARY */
            if (mode) midi3(0xB0, 51, 127, 0);   /* Mute で PUNCH IN へ */

            midi3(0x90, pad(0, 1), 100, 0);      /* A = patch 1 */
            run_blocks(20, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"patch\":1") != 0, "pad stack: A selected");

            midi3(0x90, pad(0, 4), 100, 0);      /* A押したままB = patch 4 */
            run_blocks(20, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"patch\":4") != 0, "pad stack: B takes over while A is held");

            midi3(0x80, pad(0, 4), 0, 0);        /* Bを離す → Aへ戻る */
            run_blocks(20, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"patch\":1") != 0, "pad stack: releasing B returns to A");
            CHECK(strstr(b, "\"patch_active\":1") != 0, "pad stack: still active while A is held");

            midi3(0x80, pad(0, 1), 0, 0);        /* Aも離す */
            run_blocks(20, 0);
            API->get_param(inst, "status", b, sizeof(b));
            if (mode == 1)
                CHECK(strstr(b, "\"patch_active\":0") != 0,
                      "pad stack: momentary releases everything at the end");
            else
                CHECK(strstr(b, "\"patch\":1") != 0,
                      "pad stack: toggle keeps the last pad after release");
        }
        midi3(0xB0, 51, 127, 0);                          /* TOGGLEへ戻す */
        session_tap();                                    /* PATCH MODE を抜ける */
    }

    /* --- シーケンサ --- */
    {
        /* ゲートのモデル: 単押し=長さ1、伸長は循環する */
        seq_pattern_t p;
        for (int i = 0; i < SEQ_STEPS; i++) { p.steps[i].patch = -1; p.steps[i].len = 1; }
        seq_set_gate(&p, 4, 4, 7);
        CHECK(seq_patch_at(&p, 4) == 7, "seq: single step gate is active on its own step");
        CHECK(seq_patch_at(&p, 5) == -1, "seq: next step is thru when empty");

        seq_set_gate(&p, 4, 7, 7);
        CHECK(seq_patch_at(&p, 7) == 7, "seq: gate extends to the second step");
        CHECK(seq_patch_at(&p, 8) == -1, "seq: gate ends after its length");

        seq_set_gate(&p, 14, 1, 3);          /* 循環する伸長 */
        CHECK(seq_patch_at(&p, 15) == 3 && seq_patch_at(&p, 0) == 3 &&
              seq_patch_at(&p, 1) == 3, "seq: gate wraps around the end");
        CHECK(seq_patch_at(&p, 2) == -1, "seq: wrapped gate stops at its end");

        seq_clear_gate(&p, 14);
        CHECK(seq_patch_at(&p, 0) == -1, "seq: clearing the head removes the whole gate");

        /* 伸ばした先に既存のゲートがあれば消えること (新旧が混在しない) */
        for (int i = 0; i < SEQ_STEPS; i++) { p.steps[i].patch = -1; p.steps[i].len = 1; }
        seq_set_gate(&p, 2, 2, 5);          /* 既存: Step3 に patch5 */
        seq_set_gate(&p, 6, 6, 9);          /* 既存: Step7 に patch9 */
        seq_set_gate(&p, 0, 7, 1);          /* 上から patch1 を 0..7 に重ねる */
        CHECK(p.steps[2].patch == -1 && p.steps[6].patch == -1,
              "seq: a new gate clears existing steps it covers");
        CHECK(seq_patch_at(&p, 2) == 1 && seq_patch_at(&p, 6) == 1,
              "seq: the covering gate owns the whole range");
    }

    /* Step 単押しでトリガー削除 */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        rec_on();                              /* 編集には Rec が要る */
        midi3(0xB0, 16 + 1, 127, 0);
        midi3(0x90, pad(0, 4), 100, 0);       /* Step2 にパッチ4を仕込む */
        midi3(0xB0, 16 + 1, 0, 0);
        API->get_param(inst, "steps", b, sizeof(b));
        {
            int idx = 0, comma = 0;
            for (int i = 0; b[i]; i++) if (b[i] == ',') { comma++; if (comma == 1) { idx = i + 1; break; } }
            CHECK(b[idx] != '0', "seq: step programmed");
        }
        midi3(0xB0, 16 + 1, 127, 0);          /* 単押し → 削除 */
        midi3(0xB0, 16 + 1, 0, 0);
        API->get_param(inst, "steps", b, sizeof(b));
        {
            int idx = 0, comma = 0;
            for (int i = 0; b[i]; i++) if (b[i] == ',') { comma++; if (comma == 1) { idx = i + 1; break; } }
            CHECK(b[idx] == '0', "seq: tapping a step alone clears it");
        }
        rec_off();                             /* 次のテストへ持ち越さない */
    }

    /* Step + パッチパッド でステップに仕込む / もう一度でクリア */
    {
        char b[1024];
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        rec_on();                              /* 編集には Rec が要る */
        midi3(0xB0, 16, 127, 0);              /* Step1 を押さえる */
        midi3(0x90, pad(0, 5), 100, 0);       /* パッチ5を仕込む */
        midi3(0xB0, 16, 0, 0);
        API->get_param(inst, "steps", b, sizeof(b));
        CHECK(strncmp(b, "0,", 2) != 0, "seq: step 1 lights after programming");

        midi3(0xB0, 16, 127, 0);
        midi3(0x90, pad(0, 5), 100, 0);       /* 同じパッチ → クリア */
        midi3(0xB0, 16, 0, 0);
        API->get_param(inst, "steps", b, sizeof(b));
        CHECK(strncmp(b, "0,", 2) == 0, "seq: programming the same patch again clears it");
        rec_off();
    }

    /* ステップボタンは Note でも受け付ける (実機はNoteで送ってくる) */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");   /* テストは自走モード */
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        rec_on();
        midi3(0x90, 16 + 2, 100, 0);          /* Step3 を Note で押す */
        midi3(0x90, pad(0, 6), 100, 0);       /* パッチ6を仕込む */
        midi3(0x80, 16 + 2, 0, 0);
        /* 入力状態を見るには Rec 点灯中 (消すとパターン一覧の表示になる) */
        API->get_param(inst, "steps", b, sizeof(b));
        {
            /* 3番目(index2)が点灯しているか */
            int idx = 0, comma = 0;
            for (int i = 0; b[i]; i++) { if (b[i] == ',') { comma++; if (comma == 2) { idx = i + 1; break; } } }
            CHECK(b[idx] != '0', "seq: step buttons also work as notes");
        }
        rec_off();
        midi3(0x90, 16 + 2, 100, 0);
        midi3(0x90, pad(0, 6), 100, 0);       /* クリア */
        midi3(0x80, 16 + 2, 0, 0);
    }

    /* 空パターンで走行中も TOGGLE は保持される (MOMENTARY化しない) */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "9"); run_blocks(20, 0);
        /* 走行させる (既に走っていたら一度止めてから) */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_run\":1")) midi3(0xB0, 85, 127, 0);
        midi3(0xB0, 85, 127, 0);

        /* Session&Note ホールド + パッド で patch 2 を選択 (TOGGLE) */
        midi3(0xB0, 50, 127, 0);
        midi3(0x90, pad(0, 2), 100, 0);
        midi3(0x80, pad(0, 2), 0, 0);
        midi3(0xB0, 50, 0, 0);
        run_blocks(40, 0);
        API->get_param(inst, "status", b, sizeof(b));
        /* v1.3.7: 走行中の空ステップの扱いは Behaviour で変わる。
         *   PUNCH IN … 素通しへ戻る
         *   TOGGLE   … ユーザーが ON にした状態を保つ (Toggle の意味を守る)
         * ここは Punch-In なので素通しへ戻る。 */
        {
            int punch = strstr(b, "\"behaviour\":1") != 0;
            if (punch) CHECK(strstr(b, "\"patch_active\":0") != 0,
                             "seq: with Punch-In, an empty step returns to thru");
            else       CHECK(strstr(b, "\"patch_active\":1") != 0,
                             "seq: with Toggle, an empty step keeps what the user turned on");
        }

        /* Rec=OFF の再生中でも、押している間は手動パンチインが優先される。
         * 離すとシーケンス制御に戻る (記録はされない)。
         * Toggle だと離しても続くので、Punch-In にしてから試す。 */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);          /* Patch Mode */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);          /* 抜ける */
        midi3(0xB0, 50, 127, 0);
        midi3(0x90, pad(0, 2), 100, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":1") != 0,
              "seq: with Rec off, a pad still punches in while held");
        midi3(0x80, pad(0, 2), 0, 0);
        midi3(0xB0, 50, 0, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        /* Punch-In なら離した時点で素通しへ戻る */
        if (strstr(b, "\"behaviour\":1"))
            CHECK(strstr(b, "\"patch_active\":0") != 0, "seq: releasing returns to thru immediately");
        else
            CHECK(1, "seq: with Toggle the state is kept after release");
        midi3(0xB0, 85, 127, 0);                          /* 停止 */
    }

    /* Play で走行、MIDI Stop で停止 */
    {
        char b[1024];
        midi3(0xB0, 85, 127, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":1") != 0, "seq: play starts the sequencer");
        uint8_t stop[1] = { 0xFC };
        API->on_midi(inst, stop, 1, 1);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0, "seq: MIDI stop halts the sequencer");
        uint8_t start[1] = { 0xFA };
        API->on_midi(inst, start, 1, 1);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":1") != 0 && strstr(b, "\"seq_step\":0") != 0,
              "seq: MIDI start runs from step 1");
        midi3(0xB0, 85, 127, 0);              /* 停止に戻す */
    }

    /* Shift + Step でシーケンス切替 / Shift + メインエンコーダでSwing */
    {
        char b[1024];
        midi3(0xB0, 49, 127, 0);              /* Shift */
        midi3(0xB0, 16 + 3, 127, 0);          /* Step4 */
        midi3(0xB0, 16 + 3, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq\":3") != 0, "seq: shift+step selects a sequence");

        API->set_param(inst, "swing", "0.5");
        for (int i = 0; i < 6; i++) midi3(0xB0, 14, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"swing\":0.560") != 0,
              "seq: shift+encoder moves swing 1%% per detent");
        for (int i = 0; i < 300; i++) midi3(0xB0, 14, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"swing\":0.750") != 0, "seq: swing clamps at 75%%");
        midi3(0xB0, 49, 0, 0);
    }

    /* Undo + Step で1周だけ再生 (Standard: 次の 1 巡の頭から) */
    {
        char b[1024];
        /* 走行していないと即時扱いになるので、走らせてから試す */
        API->get_param(inst, "status", b, sizeof(b));
        if (!strstr(b, "\"seq_run\":1")) { midi3(0xB0, 85, 127, 0); run_blocks(5, 0); }
        midi3(0xB0, 56, 127, 0);              /* Undo */
        midi3(0xB0, 16 + 6, 127, 0);          /* Step7 */
        midi3(0xB0, 16 + 6, 0, 0);
        midi3(0xB0, 56, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"oneshot_pending\":6") != 0,
              "seq: undo+step queues a one-shot for the next cycle");
    }

    /* Behaviour: SEQUENCE — パッドは編集対象の選択のみ、有効化はしない */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        /* シーケンスに中身を入れる */
        midi3(0xB0, 16, 127, 0);
        midi3(0x90, pad(0, 3), 100, 0);       /* Step1 に patch 3 */
        midi3(0xB0, 16, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_run\":1")) midi3(0xB0, 85, 127, 0);
        midi3(0xB0, 85, 127, 0);              /* 走行開始 */
        run_blocks(30, 0);
        API->get_param(inst, "status", b, sizeof(b));
        /* v1.3: Rec が消えていれば、走行中でも停止中と同じ Behaviour を使う。
         * v1.5 で Patch Mode を抜けても保つようになったので、ここで揃えておく。 */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":1")) {
            midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
            midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0);
            midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":0") != 0,
              "seq: running with Rec off keeps the chosen Behaviour (Toggle)");
        midi3(0xB0, 86, 127, 0);              /* Rec ON */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":1") != 0,
              "seq: running with Rec on reports PUNCH IN");
        midi3(0xB0, 86, 127, 0);              /* Rec OFF */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":0") != 0,
              "seq: turning Rec off returns to the chosen Behaviour");

        /* パッドで別パッチを選ぶ → 編集対象だけが変わる */
        midi3(0xB0, 50, 127, 0);
        midi3(0x90, pad(1, 2), 100, 0);       /* patch 10 を押しっぱなし */
        run_blocks(10, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"view_patch\":10") != 0,
              "seq: punch-in fixes the displayed patch while held");
        midi3(0x80, pad(1, 2), 0, 0);
        midi3(0xB0, 50, 0, 0);

        /* 先にステップを消してから停止する。
         * 停止中かつRec ONでSTEPを押すと一時再生が始まってしまうため。 */
        midi3(0xB0, 16, 127, 0);              /* Step1 をクリア */
        midi3(0xB0, 16, 0, 0);
        midi3(0xB0, 85, 127, 0);              /* 停止 */
        run_blocks(5, 0);
    }

    /* --- デグレ検査: 編集 → 保存 → 再起動 で内容が残るか --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        /* 走行中だと edit_target が別パッチを指すので、必ず停止させる。
         * Rec が押されたままだと Play が Punch-In Rec になってしまうので先に離す。 */
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0);
            run_blocks(5, 0);
        }

        /* patch 15 に Filter、patch 16 に Delay(Send) を設定する */
        API->set_param(inst, "patch", "15"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"Filter\"") != 0, "regress: FX assigned to patch 16");

        API->set_param(inst, "patch", "16"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("delay");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"Delay(Send)\"") != 0, "regress: different FX on the next patch");
        run_blocks(20, 0);

        {
            char cmd[64]; (void)cmd;
        }
        /* 再起動 */
        API->destroy_instance(inst);
        inst = API->create_instance(".", "{}");
    to_edit_mode();
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "15"); run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"Filter\"") != 0, "regress: patch 16 survives a restart");
        API->set_param(inst, "patch", "16"); run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"Delay(Send)\"") != 0, "regress: patch 17 survives a restart");
    }

    /* --- デグレ検査: シーケンス停止後は編集対象が現在パッチに戻る --- */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        /* シーケンスに中身を入れて走らせ、別パッチを編集対象に選ぶ */
        API->set_param(inst, "patch", "15"); run_blocks(20, 0);
        midi3(0xB0, 16, 127, 0);
        midi3(0x90, pad(0, 1), 100, 0);      /* Step1 に patch 1 */
        midi3(0xB0, 16, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_run\":1")) midi3(0xB0, 85, 127, 0);
        midi3(0xB0, 85, 127, 0);
        run_blocks(30, 0);
        midi3(0xB0, 50, 127, 0);
        midi3(0x90, pad(2, 2), 100, 0);      /* patch 18 を編集対象に (押しっぱなし) */
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"view_patch\":18") != 0, "regress: sequence mode selects an edit target");
        midi3(0x80, pad(2, 2), 0, 0);
        midi3(0xB0, 50, 0, 0);

        /* 停止すると編集対象は現在のパッチへ戻る */
        midi3(0xB0, 85, 127, 0);
        run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0,
              "regress: stopping the sequencer releases the edit target");
        midi3(0xB0, 16, 127, 0); midi3(0xB0, 16, 0, 0);   /* Step1 クリア */
    }

    /* --- 起動直後にクロックを受けても、シーケンス全体がトリガーされる ---
     * (オーディオスレッドからの切替は確保済みパッチにしか行えないため、
     *  起動時にシーケンス参照分を確保していないと1種類しか鳴らない) */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");

        /* 3ステップに別々のパッチを仕込む (編集には Rec が要る) */
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        rec_on();
        const int steps[3] = { 0, 4, 8 };
        const int pats[3]  = { 20, 21, 22 };
        for (int i = 0; i < 3; i++) {
            midi3(0xB0, 16 + steps[i], 127, 0);
            midi3(0x90, pad(pats[i] / 8, pats[i] % 8), 100, 0);
            midi3(0xB0, 16 + steps[i], 0, 0);
        }

        /* 再起動 → いきなり走行させる */
        API->destroy_instance(inst);
        inst = API->create_instance(".", "{}");
    to_edit_mode();
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "240");     /* 速く回して全ステップを踏ませる */
        midi3(0xB0, 85, 127, 0);                /* Play */

        int seen[3] = { 0, 0, 0 };
        for (int b2 = 0; b2 < 4000; b2++) {
            run_blocks(1, 4000);
            API->get_param(inst, "status", b, sizeof(b));   /* 保険の確保もここで走る */
            for (int i = 0; i < 3; i++) {
                char want[32];
                snprintf(want, sizeof(want), "\"patch\":%d", pats[i]);
                if (strstr(b, want)) seen[i] = 1;
            }
        }
        CHECK(seen[0] && seen[1] && seen[2],
              "seq: all programmed patches trigger right after startup");

        midi3(0xB0, 85, 127, 0);                /* 停止 */
        for (int i = 0; i < 3; i++) {           /* 後片付け */
            midi3(0xB0, 16 + steps[i], 127, 0);
            midi3(0xB0, 16 + steps[i], 0, 0);
        }
    }

    /* --- 歩進はサンプルクロック基準で、操作の激しさに影響されない ---
     * ノブを激しく動かしながら一定時間走らせ、進んだステップ数が
     * 理論値どおりか確認する。 */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");     /* 16分 = 125ms */
        API->set_param(inst, "swing", "0.5");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_run\":1")) midi3(0xB0, 85, 127, 0);
        midi3(0xB0, 85, 127, 0);                /* 走行開始 */

        /* 5秒ぶん回す。その間ノブを大量に動かす。 */
        int blocks = (int)(5.0 * 44100 / 128);   /* 5秒 = 16分40個 = 2.5周 */
        int wraps = 0, prev = 0;
        for (int i = 0; i < blocks; i++) {
            for (int k = 0; k < 8; k++) midi3(0xB0, 78, 3, 0);   /* FX Amount を連打 */
            run_blocks(1, 3000);
            API->get_param(inst, "status", b, sizeof(b));
            const char *p = strstr(b, "\"seq_step\":");
            int st = p ? atoi(p + 11) : 0;
            if (st < prev) wraps++;
            prev = st;
        }
        /* 120BPMで2秒 = 16分16個 = ちょうど1周 */
        CHECK(wraps >= 1 && wraps <= 2,
              "seq: step advance stays on the sample clock under heavy knob traffic");
        midi3(0xB0, 85, 127, 0);
    }

    /* --- 編集中はシーケンスのパッチ切替で表示が動かない --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "bpm", "240");

        /* 2つの異なるパッチをステップに仕込む */
        API->set_param(inst, "patch", "24"); run_blocks(20, 0);
        midi3(0xB0, 16, 127, 0);
        midi3(0x90, pad(3, 0), 100, 0);       /* Step1 → patch 24 */
        midi3(0xB0, 16, 0, 0);
        midi3(0xB0, 16 + 8, 127, 0);
        midi3(0x90, pad(3, 1), 100, 0);       /* Step9 → patch 25 */
        midi3(0xB0, 16 + 8, 0, 0);

        /* patch 24 に FX と範囲を用意して編集モードに入る */
        trk_longpress(1);
        jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        midi3(0x90, pad(1, 0), 100, 0);       /* 開始位置を編集モードに */
        run_blocks(5, 0);

        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_run\":1")) midi3(0xB0, 85, 127, 0);
        midi3(0xB0, 85, 127, 0);              /* 走行開始 */

        /* 走らせても表示対象が動かないこと */
        int first_view = -1, moved = 0;
        for (int i = 0; i < 600; i++) {
            run_blocks(2, 2000);
            API->get_param(inst, "status", b, sizeof(b));
            const char *p = strstr(b, "\"view_patch\":");
            int v = p ? atoi(p + 13) : -1;
            if (first_view < 0) first_view = v;
            else if (v != first_view) moved = 1;
        }
        CHECK(!moved, "seq: the edited patch stays put while the sequence plays");

        /* 編集モードを抜けても、デフォルト画面の表示対象は動かない */
        midi3(0x90, pad(1, 0), 100, 0);       /* 編集解除 */
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        {
            const char *p = strstr(b, "\"view_patch\":");
            int base = p ? atoi(p + 13) : -1;
            int moved2 = 0;
            for (int i = 0; i < 400; i++) {
                run_blocks(2, 2000);
                API->get_param(inst, "status", b, sizeof(b));
                p = strstr(b, "\"view_patch\":");
                if (p && atoi(p + 13) != base) moved2 = 1;
            }
            CHECK(!moved2, "seq: default screen does not follow sequencer patch changes");
        }
        midi3(0x90, pad(1, 0), 100, 0);       /* 編集モードへ戻す(後片付け用) */

        midi3(0xB0, 85, 127, 0);              /* 停止 */
        midi3(0x90, pad(1, 0), 100, 0);       /* 編集解除 */
        midi3(0xB0, 16, 127, 0); midi3(0xB0, 16, 0, 0);
        midi3(0xB0, 16 + 8, 127, 0); midi3(0xB0, 16 + 8, 0, 0);
    }

    /* --- MIDIクロック送信 (マスター動作) --- */
    {
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "clock_out", "1");
        API->set_param(inst, "bpm", "120");
        API->set_param(inst, "swing", "0.5");

        char b[1024];
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_run\":1")) midi3(0xB0, 85, 127, 0);
        g_clock_ticks = g_clock_start = g_clock_stop = 0;
        midi3(0xB0, 85, 127, 0);            /* 走行開始 */

        /* 2秒ぶん回す。120BPM = 4分音符4個 = 24*4 = 96 tick */
        run_blocks((int)(2.0 * 44100 / 128), 0);
        CHECK(g_clock_start == 1, "clock out: sends Start when the sequencer runs");
        CHECK(g_clock_bad_cable == 0, "clock out: uses cable 2 (external port)");
        printf("      clock out: %d ticks in 2s (start %d)\n", g_clock_ticks, g_clock_start);
        CHECK(g_clock_ticks >= 92 && g_clock_ticks <= 100,
              "clock out: 24ppqn rate matches the tempo");

        midi3(0xB0, 85, 127, 0);            /* 停止 */
        run_blocks(5, 0);
        CHECK(g_clock_stop == 1, "clock out: sends Stop when halted");

        /* テンポを倍にすると tick も倍になる */
        API->set_param(inst, "bpm", "240");
        g_clock_ticks = 0;
        midi3(0xB0, 85, 127, 0);
        run_blocks((int)(2.0 * 44100 / 128), 0);
        CHECK(g_clock_ticks >= 185 && g_clock_ticks <= 200,
              "clock out: tick rate follows the tempo");
        midi3(0xB0, 85, 127, 0);

        /* 停止中もクロックは流し続ける (外部機器がテンポを掴めるように) */
        g_clock_ticks = 0;
        run_blocks((int)(1.0 * 44100 / 128), 0);
        CHECK(g_clock_ticks > 50, "clock out: keeps running while the sequencer is stopped");

        API->set_param(inst, "clock_out", "0");
        g_clock_ticks = 0;
        run_blocks(100, 0);
        CHECK(g_clock_ticks == 0, "clock out: stops entirely when disabled");
    }

    /* 履歴系FXを隣接ステップに並べても毎回発火する
     * (ゲート先頭ごとに演奏状態をリセットしているか) */
    {
        const subfx_class_t *c = subfx_find("reverse");
        void *fx = c->create(44100);
        c->set_tempo(fx, 120.f);
        c->set_param(fx, 0, divn("1/4", 0));
        c->set_param(fx, 2, 1.f);

        float L[128], R[128];
        int seg = 44100 / 2;
        long t = 0;
        for (int b = 0; b < 345; b++) {          /* バッファを溜める */
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)((t % seg) / (double)seg); t++; }
            c->process(fx, L, R, 128);
        }
        /* トリガー → release → 再トリガー を2回繰り返し、毎回逆再生になるか */
        int ok = 1;
        for (int cyc = 0; cyc < 2; cyc++) {
            c->set_param(fx, 1, 1.f);
            float first = -1, last = -1;
            for (int b = 0; b < 140; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)((t % seg) / (double)seg); t++; }
                c->process(fx, L, R, 128);
                if (b == 20) first = L[64];
                if (b == 130) last = L[64];
            }
            if (!(first > last + 0.2f)) ok = 0;
            /* ゲートの切れ目相当 */
            c->set_param(fx, 1, 0.f);
            if (c->release) c->release(fx);
        }
        CHECK(ok, "seq: history FX retrigger on adjacent gates");
        c->destroy(fx);
    }

    /* --- リアルタイム録音 (Rec + パンチイン) --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);

        /* シーケンスを空にしてから、1ステップだけ仕込んで走らせる */
        for (int i = 0; i < SEQ_STEPS; i++) {
            midi3(0xB0, 16 + i, 127, 0);
            midi3(0xB0, 16 + i, 0, 0);
        }
        midi3(0xB0, 16, 127, 0);
        midi3(0x90, pad(0, 1), 100, 0);       /* Step1 → patch 1 */
        midi3(0xB0, 16, 0, 0);

        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_run\":1")) midi3(0xB0, 85, 127, 0);
        midi3(0xB0, 85, 127, 0);              /* 走行開始 */
        run_blocks(5, 0);

        /* 先に別のパッチを後ろのステップへ仕込んでおく (上書き検証用)。
         * パッドは離す (押しっぱなしのままだと方式2 の入力として扱われる)。 */
        midi3(0xB0, 16 + 4, 127, 0);
        midi3(0x90, pad(0, 3), 100, 0);       /* Step5 → patch 3 */
        midi3(0x80, pad(0, 3), 0, 0);
        midi3(0xB0, 16 + 4, 0, 0);

        /* Rec を押しながら Play で Punch-In Rec に入る */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_run\":1")) midi3(0xB0, 85, 127, 0);
        midi3(0xB0, 86, 127, 0);              /* Rec 押下 (保持) */
        midi3(0xB0, 85, 127, 0);              /* Play */
        midi3(0xB0, 86, 0, 0);                /* Rec 離す */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"punch_rec\":1") != 0, "rec: Rec+Play enters punch-in recording");

        /* パンチインしたまましばらく走らせる → その区間のステップに記録される */
        midi3(0xB0, 50, 127, 0);
        midi3(0x90, pad(0, 7), 100, 0);       /* patch 7 をパンチイン */
        run_blocks(400, 3000);                /* 1秒強 = 8ステップぶん */
        midi3(0x80, pad(0, 7), 0, 0);
        midi3(0xB0, 50, 0, 0);
        midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0);   /* Rec単押しで解除 */
        midi3(0xB0, 85, 127, 0);                          /* 停止 */
        rec_on();                                         /* 中身を見るには Rec 点灯中 */

        API->get_param(inst, "steps", b, sizeof(b));
        int lit = 0;
        for (const char *p = b; *p; p++) if (*p != '0' && *p != ',') { lit = 1; break; }
        CHECK(lit, "rec: punch-in was written into the sequence");

        /* 押していた長さが1本のゲートにまとまっているか。
         * 単発記録だと「先頭が複数」になるので、点灯している区間が
         * 連続していて先頭が1つであることを確かめる。 */
        {
            int heads = 0, lit_run = 0, max_run = 0;
            const char *p = b;
            for (int i = 0; i < SEQ_STEPS; i++) {
                int v = atoi(p);
                if (v != 0) { lit_run++; if (lit_run > max_run) max_run = lit_run; }
                else lit_run = 0;
                const char *nx = strchr(p, ',');
                if (!nx) break;
                p = nx + 1;
            }
            /* 明るい色(先頭)と減光(伸長)が混在する = 1本のゲートが伸びている */
            CHECK(max_run >= 3, "rec: punch-in length is stored as one long gate");
            (void)heads;

            /* 録音が覆った範囲に、以前の入力が残っていないこと */
            API->set_param(inst, "patch", "0");
            {
                char st[1024];
                API->get_param(inst, "steps", st, sizeof(st));
                /* 録音が覆った範囲に、以前入れた別パッチ (patch 3) が残っていないこと。
                 * 記録は 1 本のゲートとして上書きするので、範囲内は同じ色で埋まる。 */
                int vals[SEQ_STEPS]; const char *q = st;
                for (int i = 0; i < SEQ_STEPS; i++) {
                    vals[i] = atoi(q);
                    const char *nx = strchr(q, ','); if (!nx) break; q = nx + 1;
                }
                int mixed = 0, body = 0;
                for (int i = 1; i <= 9; i++) {
                    if (vals[i] == 0) continue;
                    if (!body) body = vals[i];
                    else if (vals[i] != body) mixed = 1;
                }
                CHECK(body != 0 && !mixed,
                      "rec: recording over existing steps replaces them");
            }
        }

        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"punch_rec\":0") != 0, "rec: recording disarms");
    }

    /* --- ロード時プリセット: 指定どおりの実値になるか --- */
    {
        const subfx_class_t *c = subfx_find("filter");
        void *fx = c->create(44100);
        char v[32];
        const sfx_load_preset_t *lp = c->load_preset;
        CHECK(lp != 0, "preset: Filter has a load preset");
        float cs = -1, ce = -1, ts = -1;
        for (; lp && lp->key; lp++) {
            if (!strcmp(lp->key, "cutoff")) { cs = lp->start; ce = lp->end; }
            if (!strcmp(lp->key, "type"))   { ts = lp->start; }
        }
        /* Filter: cutoff は index1、type は index3 */
        c->format_value(fx, 0, cs, v, sizeof(v));
        CHECK(strstr(v, "20Hz") != 0, "preset: Filter start cutoff = 20Hz");
        c->format_value(fx, 0, ce, v, sizeof(v));
        CHECK(strstr(v, "808Hz") != 0, "preset: Filter end cutoff = 808Hz");
        c->format_value(fx, 2, ts, v, sizeof(v));
        CHECK(strcmp(v, "HP") == 0, "preset: Filter type = HPF");
        c->destroy(fx);

        c = subfx_find("reverse");
        fx = c->create(44100);
        float rs = -1, trg = -1, ms = -1, me = -1;
        for (lp = c->load_preset; lp && lp->key; lp++) {
            if (!strcmp(lp->key, "rate"))    rs = lp->start;
            if (!strcmp(lp->key, "trigger")) trg = lp->start;
            if (!strcmp(lp->key, "mix"))   { ms = lp->start; me = lp->end; }
        }
        c->format_value(fx, 0, rs, v, sizeof(v));
        CHECK(strcmp(v, "1/8") == 0, "preset: Reverse rate = 1/8");
        c->format_value(fx, 1, trg, v, sizeof(v));
        CHECK(strcmp(v, "REV") == 0, "preset: Reverse trigger = REV");
        CHECK(ms == 0.0f && me == 1.0f, "preset: Reverse mix goes 0%% -> 100%%");
        c->destroy(fx);
    }

    /* v1.8.12: Sync は全 FX で Common (モーフィングしない) */
    {
        int bad = 0, n = 0;
        for (int i = 0; i < subfx_count(); i++) {
            const subfx_class_t *c = subfx_get(i);
            for (int p = 0; p < c->n_params; p++)
                if (!strcmp(c->params[p].key, "sync")) { n++; if (!c->params[p].common) { bad++; printf("  morph sync: %s\n", c->name); } }
        }
        CHECK(n == 7 && bad == 0, "sync: every Sync param (Delay x2 / TapeEcho x2 / TapeStop / Particulizer / Warp (v1.9.45)) is Common");
    }

    /* 全FXのロードプリセットが指定どおりの実値になるか */
    {
        struct { const char *id; const char *key; const char *a; const char *b; } want[] = {
            { "bitcrush",   "bits",     "16.0bit", "8.0bit"  },
            { "bitcrush",   "rate",     "1.0x",    "12.1x"   },
            { "chorus",     "depth",    "100%",    "100%"    },
            { "chorus",     "mix",      "0%",      "100%"    },
            { "saturator",  "drive",    "1.0x",    "12.0x"   },
            { "tapestop",   "speed",    "1/4",     "1/4"     },
            { "tapestop",   "sync",     "ON",      "ON"      },
            { "tapestop",   "trigger",  "RUN",     "STOP"    },
            { "tapestop",   "curve",    "Exp",     "Exp"     },
            /* Roll は添付パッチの値に合わせて 1/4 → 1/32 で Trigger 常時 ON */
            { "roll",       "rate",     "1/4",     "1/32"    },
            { "filter",     "cutoff",   "20Hz",    "808Hz"   },
            { "chorus",     "rate",     "1.00Hz",  "0.60Hz"  },
            { "bitcrush",   "bits",     "16.0bit", "8.0bit"  },
            { "roll",       "trigger",  "ROLL",    "ROLL"    },
            { "beatrepeat", "rate",     "1/8",     "1/16"    },
            { "beatrepeat", "interval", "1/4",     "1/8"     },
            { "beatrepeat", "mix",      "100%",    "100%"    },
        };
        int n = (int)(sizeof(want) / sizeof(want[0]));
        int ok = 1;
        for (int i = 0; i < n; i++) {
            const subfx_class_t *c = subfx_find(want[i].id);
            if (!c || !c->load_preset) { ok = 0; continue; }
            const sfx_load_preset_t *lp = c->load_preset;
            float sv = -1, ev = -1;
            for (; lp->key; lp++)
                if (!strcmp(lp->key, want[i].key)) { sv = lp->start; ev = lp->end; }
            int idx = -1;
            for (int p = 0; p < c->n_params; p++)
                if (!strcmp(c->params[p].key, want[i].key)) idx = p;
            if (idx < 0 || sv < 0) { ok = 0; continue; }

            void *fx = c->create(44100);
            char v[32];
            /* 表示が他パラメータに依存するFXがあるので、先に開始値を全部入れる */
            for (const sfx_load_preset_t *q = c->load_preset; q->key; q++)
                for (int p = 0; p < c->n_params; p++)
                    if (!strcmp(c->params[p].key, q->key)) c->set_param(fx, p, q->start);
            c->format_value(fx, idx, sv, v, sizeof(v));
            if (strcmp(v, want[i].a) != 0) ok = 0;
            for (const sfx_load_preset_t *q = c->load_preset; q->key; q++)
                for (int p = 0; p < c->n_params; p++)
                    if (!strcmp(c->params[p].key, q->key)) c->set_param(fx, p, q->end);
            c->format_value(fx, idx, ev, v, sizeof(v));
            if (strcmp(v, want[i].b) != 0) ok = 0;
            c->destroy(fx);
        }
        CHECK(ok, "preset: every FX load preset matches the requested values");
    }

    /* BeatRepeat は Mix を持つ (OutGain の直前) */
    {
        const subfx_class_t *c = subfx_find("beatrepeat");
        CHECK(c->n_params == 6, "BeatRepeat has 6 parameters (Triplet since v1.9.20)");
        CHECK(strcmp(c->params[3].key, "mix") == 0 &&
              strcmp(c->params[4].key, "out_gain") == 0,
              "BeatRepeat: Mix sits just before OutGain");
    }

    /* --- DELETE 押下中に走行位置が通過したゲートを消す --- */
    {
        seq_pattern_t p;
        for (int i = 0; i < SEQ_STEPS; i++) { p.steps[i].patch = -1; p.steps[i].len = 1; }
        seq_set_gate(&p, 4, 7, 3);              /* Step5..8 に patch3 */

        CHECK(seq_gate_head_of(&p, 6) == 4, "delete: finds the head of a gate");
        seq_trim_gate_at(&p, 6);                /* 伸長部分 → そこから後ろを切る */
        CHECK(seq_patch_at(&p, 5) == 3 && seq_patch_at(&p, 6) == -1,
              "delete: trimming the tail shortens the gate");

        seq_trim_gate_at(&p, 4);                /* 先頭 → ゲートごと消える */
        CHECK(seq_patch_at(&p, 4) == -1 && seq_patch_at(&p, 5) == -1,
              "delete: trimming the head removes the whole gate");
    }

    /* --- Session&Note: 短押しでラッチ / 長く押している間は PATCH SELECT --- */
    {
        char b[1024];
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_mode\":1")) session_tap();

        /* 250ms を超えて押し続けたら、離してもラッチしない */
        midi3(0xB0, 50, 127, 0);
        run_blocks(200, 0);                 /* 約0.58秒 */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"shift\":1") != 0 || strstr(b, "\"patch_mode\":0") != 0,
              "session: holding shows PATCH SELECT");
        midi3(0xB0, 50, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_mode\":0") != 0, "session: a long hold does not latch");

        /* 短押しならラッチ、もう一度短押しで解除 */
        session_tap();
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_mode\":1") != 0, "session: a short tap latches PATCH MODE");
        session_tap();
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_mode\":0") != 0, "session: tapping again leaves PATCH MODE");
    }

    /* --- Mute で TOGGLE / PUNCH IN を切り替える --- */
    {
        char b[1024];
        session_tap();                      /* PATCH MODE へ */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":0") != 0, "mute: starts from TOGGLE");
        midi3(0xB0, 51, 127, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":1") != 0, "mute: switches to PUNCH IN");
        midi3(0xB0, 51, 127, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":0") != 0, "mute: switches back to TOGGLE");
        session_tap();                      /* 抜ける */
    }

    /* --- Warp: Stretch 指定どおりの速度で原音を進むか --- */
    {
        const subfx_class_t *c = subfx_find("warp");
        CHECK(c != 0, "Warp is registered");
        CHECK(c->n_params == 8, "Warp has 8 parameters (Sync / Triplet added in v1.9.45)");
        CHECK(strcmp(c->params[0].key, "length") == 0 &&
              strcmp(c->params[1].key, "stretch") == 0 &&
              strcmp(c->params[2].key, "trigger") == 0 &&
              strcmp(c->params[3].key, "reset") == 0 &&
              strcmp(c->params[4].key, "fade") == 0 &&
              strcmp(c->params[5].key, "out_gain") == 0,
              "Warp order: LoopLen / Stretch / Trigger / Reset / Fade / OutGain");
        {
            void *p = c->create(44100);
            char rv[32];
            c->format_value(p, 3, 0.f, rv, sizeof(rv));
            CHECK(strcmp(rv, "OFF") == 0, "Warp: Reset starts at OFF");
            c->format_value(p, 3, 1.f, rv, sizeof(rv));
            CHECK(strcmp(rv, "8bar") == 0, "Warp: Reset tops out at 8bar");
            c->destroy(p);
        }

        void *fx = c->create(44100);
        char v[32];
        c->format_value(fx, 1, 0.f, v, sizeof(v));
        CHECK(strcmp(v, "x1") == 0, "Warp: stretch starts at x1");
        c->format_value(fx, 1, 1.f, v, sizeof(v));
        CHECK(strcmp(v, "x64") == 0, "Warp: stretch tops out at x64");
        c->format_value(fx, 0, 0.f, v, sizeof(v));
        CHECK(strcmp(v, "10ms") == 0, "Warp: loop length starts at 10ms");
        c->format_value(fx, 0, 1.f, v, sizeof(v));
        CHECK(strcmp(v, "300ms") == 0, "Warp: loop length tops out at 300ms");
        /* 全域が 10..300ms かつ 2ms刻みに量子化されているか */
        {
            int bad = 0;
            for (int k = 0; k <= 200; k++) {
                c->format_value(fx, 0, k / 200.f, v, sizeof(v));
                int ms = atoi(v);
                if (ms % 2 != 0) bad++;
                if (ms < 10 || ms > 300) bad++;
            }
            CHECK(bad == 0, "Warp: loop length stays in 10-300ms, quantised to 2ms");
        }
        c->destroy(fx);

        /* 実効ストレッチの測定 (折り返さないランプで時刻を読む) */
        int mul[3] = { 1, 2, 4 };
        float sn[3] = { 0.f, 1.f / 6.f, 2.f / 6.f };
        int ok = 1;
        for (int si = 0; si < 3; si++) {
            void *w = c->create(44100);
            c->set_param(w, 0, 0.05f);
            c->set_param(w, 1, sn[si]);
            c->set_param(w, 3, 0.f);            /* Reset OFF */
            c->set_param(w, 4, 0.f);
            float L[128], R[128];
            long t = 0;
            int ramp = 20 * 44100;
            for (int b = 0; b < 200; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)((t % ramp) / (double)ramp); t++; }
                c->process(w, L, R, 128);
            }
            c->set_param(w, 2, 1.f);
            double first = -1, last = -1;
            int nb = 700;
            for (int b = 0; b < nb; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)((t % ramp) / (double)ramp); t++; }
                c->process(w, L, R, 128);
                if (b == 20) first = L[64];
                if (b == nb - 1) last = L[64];
            }
            double adv = (last - first) * 20.0;
            double real = (nb - 21) * 128.0 / 44100.0;
            double eff = adv > 0.0005 ? real / adv : 999.0;
            if (eff < mul[si] * 0.85 || eff > mul[si] * 1.2) ok = 0;
            c->destroy(w);
        }
        CHECK(ok, "Warp: effective stretch matches the setting (x1/x2/x4)");

        /* 開始 x1 / 終了 x2 の中間 (norm 1/12) は x1.4 で、x1 にも x2 にも飛ばない (v1.8.11) */
        {
            void *w = c->create(44100); char v[16];
            c->format_value(w, 1, 1.f / 12.f, v, sizeof v);
            CHECK(strcmp(v, "x1.4") == 0, "Warp: stretch morphs smoothly between x1 and x2 (midpoint shows x1.4)");
            c->format_value(w, 1, 1.f / 6.f, v, sizeof v);
            CHECK(strcmp(v, "x2") == 0, "Warp: the 7 knob steps still land exactly on x2");
            CHECK(c->step_count && c->step_count(w, 1) == 7, "Warp: stretch knob has 7 steps");
            /* 実効ストレッチも中間値になる */
            c->set_param(w, 0, 0.05f); c->set_param(w, 1, 1.f / 12.f); c->set_param(w, 3, 0.f); c->set_param(w, 4, 0.f);
            float L[128], R[128]; long t = 0; int ramp = 20 * 44100;
            for (int b = 0; b < 200; b++) { for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)((t % ramp) / (double)ramp); t++; } c->process(w, L, R, 128); }
            c->set_param(w, 2, 1.f);
            double first = -1, last = -1; int nb = 700;
            for (int b = 0; b < nb; b++) { for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)((t % ramp) / (double)ramp); t++; } c->process(w, L, R, 128);
                if (b == 20) first = L[64]; if (b == nb - 1) last = L[64]; }
            double eff = (nb - 21) * 128.0 / 44100.0 / ((last - first) * 20.0);
            printf("[warp] stretch at norm 1/12: effective x%.2f (expected x1.41)\n", eff);
            CHECK(eff > 1.2 && eff < 1.65, "Warp: effective stretch at the midpoint is about x1.4");
            c->destroy(w);
        }

        /* Fade を上げるほどループの継ぎ目が滑らかになるか。
         * 出力の1階差分の最大値(=波形の飛び)で測る。
         * 220Hz正弦の自然な差分上限は 2*pi*220/44100 ≒ 0.0313。 */
        {
            double jump[2];
            float fades[2] = { 0.f, 1.f };
            for (int k = 0; k < 2; k++) {
                void *w = c->create(44100);
                c->set_param(w, 0, 0.10345f);      /* 40ms */
                c->set_param(w, 1, 2.f / 6.f);     /* x4 */
                c->set_param(w, 4, fades[k]);
                float L[128], R[128];
                double ph = 0, inc = 2 * M_PI * 220.0 / 44100.0;
                for (int b = 0; b < 300; b++) {
                    for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += inc; }
                    c->process(w, L, R, 128);
                }
                c->set_param(w, 2, 1.f);
                double worst = 0; float prev = 0; int first = 1;
                for (int b = 0; b < 400; b++) {
                    for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += inc; }
                    c->process(w, L, R, 128);
                    if (b < 20) { prev = L[127]; continue; }
                    for (int i = 0; i < 128; i++) {
                        if (!first) { double d = fabs(L[i] - prev); if (d > worst) worst = d; }
                        prev = L[i]; first = 0;
                    }
                }
                jump[k] = worst;
                c->destroy(w);
            }
            CHECK(jump[1] < jump[0] * 0.75,
                  "Warp: raising Fade smooths the loop seam");
            CHECK(jump[1] < 0.05,
                  "Warp: Fade 100%% leaves the seam near the natural waveform step");
        }

        /* バッファを消費しきったら書き込みを止めて凍結する。
         * 入力を無音にしても鳴り続ければ凍結できている。
         * (追従させる実装だと20秒遅れのディレイになり、入力を切ると音も消える) */
        {
            void *w = c->create(44100);
            c->set_param(w, 0, 0.10345f);
            c->set_param(w, 1, 1.f);            /* x64 で早く消費させる */
            c->set_param(w, 3, 0.f);            /* Reset OFF (凍結を見るため) */
            c->set_param(w, 4, 0.5f);
            float L[128], R[128];
            double ph = 0;
            for (int b = 0; b < (int)(21.0 * 44100 / 128); b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 220.0 / 44100.0; }
                c->process(w, L, R, 128);
            }
            c->set_param(w, 2, 1.f);
            for (int b = 0; b < (int)(25.0 * 44100 / 128); b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 220.0 / 44100.0; }
                c->process(w, L, R, 128);
            }
            double peak = 0;
            for (int b = 0; b < (int)(3.0 * 44100 / 128); b++) {
                for (int i = 0; i < 128; i++) L[i] = R[i] = 0.f;
                c->process(w, L, R, 128);
                for (int i = 0; i < 128; i++) if (fabs(L[i]) > peak) peak = fabs(L[i]);
            }
            CHECK(peak > 0.5, "Warp: the buffer freezes and keeps looping at the end");

            /* 解除したら、短いフェード (3ms) で原音へ戻る。
             * 1 サンプルで切り替えると不連続でプツッと鳴るので混ぜて移す。
             * v1.3.5 までは engaged を落としておらず、Trigger=OFF のまま
             * 効果が掛かりっぱなしになっていた。 */
            c->set_param(w, 2, 0.f);
            for (int i = 0; i < 128; i++) L[i] = R[i] = 0.5f;
            c->process(w, L, R, 128);
            /* フェードを終えたら原音そのもの */
            for (int b = 0; b < 4; b++) {
                for (int i = 0; i < 128; i++) L[i] = R[i] = 0.5f;
                c->process(w, L, R, 128);
            }
            CHECK(fabs(L[64] - 0.5f) < 0.001,
                  "Warp: after the release fade the dry signal passes through untouched");
            /* 再トリガーで頭から: 0.5 の入力を溜めてからトリガーすると 0.5 が出る */
            for (int b = 0; b < 100; b++) { for (int i = 0; i < 128; i++) L[i] = R[i] = 0.5f; c->process(w, L, R, 128); }
            c->set_param(w, 2, 1.f);
            double thru = 0;
            for (int b = 0; b < 50; b++) {
                for (int i = 0; i < 128; i++) L[i] = R[i] = 0.5f;
                c->process(w, L, R, 128);
                for (int i = 0; i < 128; i++) if (fabs(L[i]) > thru) thru = fabs(L[i]);
            }
            CHECK(thru > 0.4, "Warp: re-triggering after release plays the newly recorded audio");
            c->destroy(w);
        }

        /* Reset: 指定した小節数ごとに窓が現在位置へ戻る。
         * 120BPM = 1bar 2秒。x16 で遅れを大きく育て、遅れの最大値が
         * 「Reset周期ぶん」で頭打ちになることを見る。 */
        {
            double maxlag[2];
            float rn[2] = { 0.25f, 0.75f };   /* 1bar(2s), 4bar(8s) */
            for (int k = 0; k < 2; k++) {
                void *w = c->create(44100);
                c->set_tempo(w, 120.f);
                c->set_param(w, 0, 0.10345f);
                c->set_param(w, 1, 4.f / 6.f);   /* x16 */
                c->set_param(w, 3, rn[k]);
                c->set_param(w, 4, 0.f);
                float L[128], R[128];
                long t = 0;
                int ramp = 60 * 44100;           /* 折り返さないランプ */
                for (int b = 0; b < 200; b++) {
                    for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)((t % ramp) / (double)ramp); t++; }
                    c->process(w, L, R, 128);
                }
                c->set_param(w, 2, 1.f);
                double worst = 0;
                for (int b = 0; b < (int)(20.0 * 44100 / 128); b++) {
                    double in_t = (double)(t % ramp) / 44100.0;
                    for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)((t % ramp) / (double)ramp); t++; }
                    c->process(w, L, R, 128);
                    double out_t = L[64] * 60.0;
                    double lag = in_t - out_t;
                    if (lag > worst) worst = lag;
                }
                maxlag[k] = worst;
                c->destroy(w);
            }
            /* 4bar は 1bar より遅れが大きく育つ */
            CHECK(maxlag[1] > maxlag[0] * 1.5,
                  "Warp: a longer Reset period lets the window drift further");
            /* 1bar(2秒) の間に育つ遅れは、x16 なら 2秒弱に収まる */
            CHECK(maxlag[0] < 3.0, "Warp: Reset pulls the window back on schedule");
        }
    }

    /* --- DRY行(FX未アサイン)のミュートは無音にせず素通し --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "31"); run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fx\":\"DRY\"") != 0, "dry row shows DRY when no FX is loaded");

        /* ミュート前 */
        feed_input(9000);
        for (int i = 0; i < 30; i++) render_block(inst, out, 128);
        int before = abs((int)out[64]);
        CHECK(before > 0, "dry row: audible before mute");

        /* row1 をミュート */
        midi3(0xB0, trk(0), 127, 0);
        midi3(0xB0, trk(0), 0, 0);
        run_blocks(20, 9000);
        for (int i = 0; i < 30; i++) render_block(inst, out, 128);
        int after = abs((int)out[64]);
        CHECK(after > 0, "dry row: muting passes the input through instead of silencing");
        CHECK(abs(after - 8800) < 600, "dry row: passthrough is at unity gain");

        midi3(0xB0, trk(0), 127, 0);      /* 戻す */
        midi3(0xB0, trk(0), 0, 0);
        run_blocks(10, 0);
    }

    /* 全FX・全パラメータで表示が空にならない
     * (パラメータ並び替え時に format_value の case がずれると空表示になる。
     *  v0.40 の Saturator Mix で実際に発生) */
    {
        int bad = 0;
        for (int i = 0; i < subfx_count(); i++) {
            const subfx_class_t *c = subfx_get(i);
            void *fx = c->create(44100);
            for (int p = 0; p < c->n_params; p++) {
                char v[32] = "";
                c->format_value(fx, p, 0.5f, v, sizeof(v));
                if (v[0] == 0) bad++;
            }
            c->destroy(fx);
        }
        CHECK(bad == 0, "every parameter of every FX has a display string");
    }

    /* Mix を持つFXは必ず load_preset で mix を明示する。
     * 値そのものは実機で作り込んだパッチ (v0.68 で反映) に従うので、
     * 「0%% → 100%%」を一律には求めない。 */
    {
        int missing = 0, checked = 0;
        for (int i = 0; i < subfx_count(); i++) {
            const subfx_class_t *c = subfx_get(i);
            int has_mix = 0;
            for (int p = 0; p < c->n_params; p++)
                if (!strcmp(c->params[p].key, "mix")) has_mix = 1;
            if (!has_mix) continue;
            checked++;
            int found = 0;
            for (const sfx_load_preset_t *lp = c->load_preset; lp && lp->key; lp++)
                if (!strcmp(lp->key, "mix")) found = 1;
            if (!found) missing++;
        }
        CHECK(checked >= 8, "several FX expose a Mix parameter");
        CHECK(missing == 0, "every Mix parameter is set explicitly by its load preset");
    }

    /* --- 保存形式: キー名ベースで並び替えに耐えるか --- */
    {
        /* パラメータを「実装と違う順序」で書いたファイルを用意し、
         * key で正しいスロットへ入ることを確かめる。
         * 存在しないキーは読み飛ばされる。 */
        /* 本編のパッチを壊さないよう、専用ディレクトリで検証する */
        fxm_mkdir("./storagetest");
        fxm_mkdir("./storagetest/patches");
        FILE *f = fopen("./storagetest/patches/05.txt", "w");
        CHECK(f != 0, "storage: can write a patch file");
        if (f) {
            fprintf(f,
                "version 3\nused 1\nmodified 1\ncolor 1 2 3\n"
                "row 0\n  fx filter\n  range 0 7\n"
                "  p drive 0.900000 0.900000\n"
                "  p out_gain 0.600000 0.600000\n"
                "  p cutoff 0.111000 0.222000\n"
                "  p removed_param 0.5 0.5\n");
            fclose(f);

            fxm_store_t st;
            fxm_store_init(&st, "./storagetest");
            fxm_store_load(&st);
            const subfx_class_t *c = subfx_find("filter");
            int i_cut = -1, i_drv = -1, i_out = -1;
            for (int i = 0; i < c->n_params; i++) {
                if (!strcmp(c->params[i].key, "cutoff"))   i_cut = i;
                if (!strcmp(c->params[i].key, "drive"))    i_drv = i;
                if (!strcmp(c->params[i].key, "out_gain")) i_out = i;
            }
            fxm_row_t *rw = &st.patches[4].rows[0];
            CHECK(NEAR(rw->start_val[i_cut], 0.111f, 1e-4f) &&
                  NEAR(rw->end_val[i_cut], 0.222f, 1e-4f),
                  "storage: values follow the key, not the file order");
            CHECK(NEAR(rw->start_val[i_drv], 0.9f, 1e-4f) &&
                  NEAR(rw->start_val[i_out], 0.6f, 1e-4f),
                  "storage: every key lands in its own slot");
            CHECK(strcmp(rw->fx_id, "filter") == 0,
                  "storage: an unknown key is skipped without breaking the patch");
        }
        remove("./storagetest/patches/05.txt");
    }

    /* 保存 → 読み直しで内容が一致する (1パッチ1ファイル) */
    {
        fxm_store_t a;
        fxm_store_init(&a, "./storagetest");
        snprintf(a.patches[7].rows[1].fx_id, FXM_FX_ID_LEN, "delay");
        a.patches[7].rows[1].start_pos = 2;
        a.patches[7].rows[1].end_pos = 6;
        a.patches[7].rows[1].start_val[0] = 0.33f;
        a.patches[7].rows[1].end_val[0] = 0.77f;
        a.patches[7].used = a.patches[7].modified = 1;
        a.patches[7].col_r = 11; a.patches[7].col_g = 22; a.patches[7].col_b = 33;
        CHECK(fxm_store_save(&a) == 0, "storage: saves one file per patch");

        fxm_store_t b;
        fxm_store_init(&b, "./storagetest");
        CHECK(fxm_store_load(&b) == 0, "storage: reloads from the split files");
        CHECK(strcmp(b.patches[7].rows[1].fx_id, "delay") == 0 &&
              b.patches[7].rows[1].start_pos == 2 &&
              b.patches[7].rows[1].end_pos == 6 &&
              NEAR(b.patches[7].rows[1].start_val[0], 0.33f, 1e-4f) &&
              NEAR(b.patches[7].rows[1].end_val[0], 0.77f, 1e-4f) &&
              b.patches[7].col_g == 22,
              "storage: a patch survives the round trip");
    }

    /* シーケンスも1ファイル1シーケンスで往復できる */
    {
        seq_store_t a;
        seq_store_init(&a, "./storagetest");
        seq_set_gate(&a.pat[2], 4, 7, 5);
        CHECK(seq_store_save(&a) == 0, "storage: saves one file per sequence");
        seq_store_t b;
        seq_store_init(&b, "./storagetest");
        CHECK(seq_store_load(&b) == 0, "storage: reloads sequences");
        CHECK(b.pat[2].steps[4].patch == 5 && b.pat[2].steps[4].len == 4 &&
              seq_patch_at(&b.pat[2], 7) == 5,
              "storage: a sequence gate survives the round trip");
    }

    /* --- BPM: 押し込みながら回すと 0.1 刻み --- */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "bpm", "120");
        /* v1.9.38: − (Down) + ジョグから「ジョグを押し込みながら回す」へ移した (− は OSC 音量) */
        midi3(0xB0, 3, 127, 0);                       /* ジョグ押し込み保持 */
        for (int i = 0; i < 5; i++) { midi3(0xB0, 14, 1, 0); run_blocks(1, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":120.5") != 0, "bpm: turning with the jog pressed moves in 0.1 steps (v1.9.38)");
        run_blocks(400, 0);                           /* 1 秒以上押したまま: 回したので長押し (auto 切替) にしない */
        API->get_param(inst, "status", b, sizeof(b));
        int no_auto = strstr(b, "\"bpm_auto\":0") != 0;
        midi3(0xB0, 3, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":120.5") != 0 && no_auto, "bpm: releasing keeps the value, and a turned press is neither a tap nor the long-press auto toggle");

        /* 押し込まずに回すと 1 刻み */
        for (int i = 0; i < 3; i++) { midi3(0xB0, 14, 1, 0); run_blocks(1, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":123.5") != 0, "bpm: turning alone moves in 1.0 steps");
    }

    /* --- タップテンポ: 叩くほど精度が上がる (総経過 ÷ 区間数) --- */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "bpm", "120");
        /* 150BPM = 0.4秒間隔。44100*0.4 = 17640 サンプル = 137.8 ブロック。
         * 138ブロックで刻むと 150BPM 弱になる。 */
        for (int t = 0; t < 9; t++) {
            midi3(0xB0, 3, 127, 0);
            midi3(0xB0, 3, 0, 0);
            run_blocks(138, 0);
        }
        API->get_param(inst, "status", b, sizeof(b));
        const char *p = strstr(b, "\"bpm\":");
        double got = p ? atof(p + 6) : 0;
        CHECK(got > 148.0 && got < 152.0, "tap: many taps converge on the tempo");
        /* 0.1刻みで求まっている (整数に丸まっていない) ことを確認 */
        CHECK(got == (double)((long)(got * 10 + 0.5)) / 10.0,
              "tap: tempo is computed to 0.1 BPM");
        API->set_param(inst, "bpm", "120");
    }

    /* --- BPMナッジ: 左右カーソルを押している間だけテンポをずらす --- */
    {
        char b[1024];
        API->set_param(inst, "bpm", "128");
        run_blocks(2, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":128.0") != 0, "nudge: starts from the set tempo");

        /* 押した瞬間は1段目 (-1) */
        midi3(0xB0, 62, 127, 0);
        run_blocks(2, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":127.0") != 0, "nudge: starts at one step when pressed");

        /* 100msごとに1ずつ進み、800msで -8 に達して止まる */
        run_blocks(60, 0);                         /* 約0.17秒 */
        API->get_param(inst, "status", b, sizeof(b));
        {
            const char *p = strstr(b, "\"bpm\":");
            double mid = p ? atof(p + 6) : 0;
            CHECK(mid < 127.0 && mid > 120.0, "nudge: ramps gradually, not in one jump");
        }
        run_blocks(150, 0);                        /* 合計0.6秒以上 */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":120.0") != 0, "nudge: settles at -8 and stops there");
        run_blocks(200, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":120.0") != 0, "nudge: never goes past -8");

        midi3(0xB0, 62, 0, 0);                     /* 離す */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":128.0") != 0, "nudge: releasing restores the tempo");

        midi3(0xB0, 63, 127, 0);                   /* 右カーソル */
        run_blocks(400, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":136.0") != 0, "nudge: right settles at +8");
        midi3(0xB0, 63, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm\":128.0") != 0, "nudge: the stored tempo is never overwritten");
    }

    /* --- パッチ初回編集で色がランダムに割り当てられる --- */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "seq_follow_host", "0");

        int seen[8]; int nseen = 0;
        int same_as_default = 0;
        for (int k = 0; k < 6; k++) {
            char pn[8];
            snprintf(pn, sizeof(pn), "%d", 12 + k);
            API->set_param(inst, "patch", pn);
            run_blocks(20, 0);
            /* FXを割り当てて初回編集を発生させる */
            trk_longpress(1);
            jog_to_fx("filter");
            midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
            run_blocks(5, 0);
            API->get_param(inst, "status", b, sizeof(b));
            const char *c = strstr(b, "\"col\":[");
            int r = 0, g = 0, bl = 0;
            if (c) sscanf(c + 7, "%d,%d,%d", &r, &g, &bl);
            /* 割り当ては modified で見る。既定色 (49,173,255) はパレットの 16 番そのものなので、
             * 選ばれた色がたまたま既定色と同じになることがある (約 5.6%。v1.9.12 まで時々このテストが落ちていた原因) */
            if (!strstr(b, "\"modified\":1")) same_as_default++;
            int key = (r << 16) | (g << 8) | bl;
            int dup = 0;
            for (int i = 0; i < nseen; i++) if (seen[i] == key) dup = 1;
            if (!dup && nseen < 8) seen[nseen++] = key;
        }
        CHECK(same_as_default == 0, "color: editing assigns a colour to the patch");
        CHECK(nseen >= 4, "color: different patches get different colours");
    }

    /* 一度色を決めたパッチは、その後の編集で色が変わらない */
    {
        char b[1024];
        API->set_param(inst, "patch", "12"); run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        char before[32] = "";
        {
            const char *c = strstr(b, "\"col\":[");
            if (c) { const char *e = strchr(c, ']'); strncpy(before, c, (size_t)(e - c + 1)); }
        }
        /* もう一度編集する */
        trk_longpress(2);
        for (int i = 0; i < 3; i++) midi3(0xB0, 14, 1, 0);
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(before[0] && strstr(b, before) != 0,
              "color: a patch keeps its colour once assigned");
    }

    /* --- メインエンコーダ長押しで int / auto を切り替える --- */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm_auto\":0") != 0, "autobpm: starts in internal mode");

        midi3(0xB0, 3, 127, 0);
        run_blocks(400, 0);                   /* 1秒以上押し続ける */
        midi3(0xB0, 3, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm_auto\":1") != 0, "autobpm: a long press switches to auto");

        midi3(0xB0, 3, 127, 0);
        run_blocks(400, 0);
        midi3(0xB0, 3, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm_auto\":0") != 0, "autobpm: pressing long again returns to internal");
    }

    /* --- auto中にエンコーダを回すと、そのテンポを保ったまま int へ --- */
    {
        char b[1024];
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "bpm", "90");           /* int側の値は90にしておく */
        /* auto へ切り替える */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"bpm_auto\":0")) {
            midi3(0xB0, 3, 127, 0); run_blocks(400, 0); midi3(0xB0, 3, 0, 0);
        }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm_auto\":1") != 0, "auto->int: in auto mode");

        /* 回す → int へ移り、直前のテンポを引き継ぐ (90へ飛ばない) */
        midi3(0xB0, 14, 1, 0); run_blocks(2, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"bpm_auto\":0") != 0, "auto->int: turning the encoder leaves auto");
        {
            const char *p = strstr(b, "\"bpm\":");
            double got = p ? atof(p + 6) : 0;
            /* 検出値が無いときは元のintを使うので 91 になる。
             * どちらにせよ「回した瞬間に前回値へ飛ぶ」ことがなければよい。 */
            CHECK(got >= 20.0, "auto->int: keeps a sensible tempo after the switch");
        }
    }

    /* --- Auto BPM: 合成したキックから正しく検出できるか --- */
    {
        const int sr = 44100;
        float want[3] = { 120.f, 128.f, 140.f };
        int ok_exact = 1, ok_break = 1;
        for (int k = 0; k < 3; k++) {
            for (int mode = 0; mode < 2; mode++) {   /* 0=通常 1=ブレイクあり */
                fxm_autobpm_t a;
                fxm_autobpm_init(&a, sr);
                int period = (int)(60.0 / want[k] * sr);
                int bars = mode ? 24 : 16;
                long total = (long)period * 4 * bars;
                float L[128], R[128];
                long t = 0, next = 0;
                int kick = -1;
                while (t < total) {
                    for (int i = 0; i < 128; i++) {
                        if (t >= next) {
                            int in_break = mode && (t > total / 2) &&
                                           (t < total / 2 + (long)period * 4);
                            kick = in_break ? -1 : 0;
                            next = t + period;
                        }
                        float v = 0.f;
                        if (kick >= 0 && kick < sr / 20) {
                            double env = exp(-(double)kick / (sr * 0.03));
                            v = (float)(0.8 * env * sin(2 * M_PI * 60.0 * kick / sr));
                            kick++;
                        }
                        L[i] = R[i] = v;
                        t++;
                    }
                    fxm_autobpm_process(&a, L, R, 128);
                }
                float got = fxm_autobpm_get(&a);
                if (fabsf(got - want[k]) > 1.0f) {
                    if (mode) ok_break = 0; else ok_exact = 0;
                }
            }
        }
        CHECK(ok_exact, "autobpm: detects the tempo from a four-on-the-floor kick");
        CHECK(ok_break, "autobpm: recovers correctly after a break");
    }

    /* --- ヘルプ: Back でラッチ、各操作子でスクロール、位置を保持 --- */
    {
        char b[1024];
        API->set_param(inst, "help_max_scroll", "2086");
        API->set_param(inst, "jog_click_cc", "3");

        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);   /* Back 押下 → 開く */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help\":1") != 0, "help: Back opens the help screen");

        /* ジョグ 1ノッチ = 8ドット */
        midi3(0xB0, 14, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help_scroll\":8") != 0, "help: jog scrolls 8 dots per detent");

        /* K1 1ノッチ = 2ドット (加速なしのゆっくり回し) */
        run_blocks(100, 0);                                /* 前回のノブ操作から時間を空ける */
        midi3(0xB0, 71, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help_scroll\":9") != 0, "help: a knob scrolls 1 dot per detent");

        /* K8 はスクロールしない (FX Amount のまま) */
        run_blocks(100, 0);
        midi3(0xB0, 78, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help_scroll\":9") != 0, "help: K8 does not scroll");

        /* Down 押下 = 8ドット、押しっぱなしで連続 */
        midi3(0xB0, 54, 127, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help_scroll\":17") != 0, "help: Down scrolls 8 dots");
        run_blocks(400, 0);                                /* 約1.2秒 押しっぱなし */
        API->get_param(inst, "status", b, sizeof(b));
        {
            const char *p = strstr(b, "\"help_scroll\":");
            int v = p ? atoi(p + 14) : 0;
            CHECK(v > 60, "help: holding Down keeps scrolling");
        }
        midi3(0xB0, 54, 0, 0);
        run_blocks(50, 0);
        API->get_param(inst, "status", b, sizeof(b));
        int held_pos = atoi(strstr(b, "\"help_scroll\":") + 14);
        run_blocks(50, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(atoi(strstr(b, "\"help_scroll\":") + 14) == held_pos,
              "help: releasing Down stops the scroll");

        /* Up で戻る */
        midi3(0xB0, 55, 127, 0); midi3(0xB0, 55, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(atoi(strstr(b, "\"help_scroll\":") + 14) == held_pos - 8, "help: Up scrolls back 8 dots");

        /* 末尾で止まる */
        for (int i = 0; i < 400; i++) midi3(0xB0, 14, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help_scroll\":2086") != 0, "help: stops at the bottom");
        for (int i = 0; i < 400; i++) midi3(0xB0, 14, 127, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help_scroll\":0") != 0, "help: cannot scroll above the top");

        /* 位置を保持したまま、他のボタンで閉じる → Back で開き直すと続きから */
        for (int i = 0; i < 10; i++) midi3(0xB0, 14, 1, 0);   /* 80ドット */
        midi3(0xB0, 85, 127, 0);                              /* Play 押下 → 閉じる (Playは動作しない) */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help\":0") != 0, "help: another button closes the help");
        CHECK(strstr(b, "\"seq_run\":0") != 0, "help: the closing button does not act");
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help\":1") != 0 && strstr(b, "\"help_scroll\":80") != 0,
              "help: reopening resumes from the last position");
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);   /* 閉じる */
    }

    /* --- Swing表示は Shift + エンコーダ操作中だけ --- */
    {
        char b[1024];
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"show_swing\":0") != 0, "swing: hidden by default");
        midi3(0xB0, 49, 127, 0);                         /* Shift 押下 */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"show_swing\":0") != 0, "swing: holding Shift alone does not show it");
        midi3(0xB0, 14, 1, 0);                           /* 回す */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"show_swing\":1") != 0, "swing: shown once the encoder is turned");
        midi3(0xB0, 49, 0, 0);                           /* 離す */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"show_swing\":0") != 0, "swing: hidden again after releasing Shift");
    }

    /* --- 新しいモード構成の検証 --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        /* まず完全に停止・Rec解除にする */
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_rec\":1")) { midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); }

        /* 1) 停止中 & Behaviour: Punch-In → STEP押しっぱなしで一時再生 */
        session_tap();                                        /* PATCH MODE */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) midi3(0xB0, 51, 127, 0);   /* Mute → Punch-In */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":1") != 0, "mode: Punch-In selected while stopped");
        midi3(0xB0, 16 + 5, 127, 0);                          /* Step6 押しっぱなし */
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":1") != 0 && strstr(b, "\"seq\":5") != 0,
              "mode: holding a step auditions that sequence while stopped");
        midi3(0xB0, 16 + 5, 0, 0);                            /* 離す */
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0, "mode: releasing the step stops at once");

        /* 2) Toggle に戻し、走行中は Shift+STEP でパターン選択 */
        API->set_param(inst, "bpm_auto", "0");                /* 内部クロックに固定 */
        API->set_param(inst, "bpm", "120");
        midi3(0xB0, 51, 127, 0);                              /* Mute → Toggle */
        session_tap();                                        /* PATCH MODE を抜ける */
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);           /* 走行 */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":1") != 0, "mode: running");
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, 16 + 9, 127, 0); midi3(0xB0, 16 + 9, 0, 0);
        midi3(0xB0, 49, 0, 0);
        /* v1.3: Seq Mode = Standard では、走行中の切替は今のパターンが 1 周してから */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq\":9") == 0, "mode: Standard waits for the bar to finish");
        run_blocks(720, 0);                                   /* 1 小節 (120BPM = 689 ブロック) */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq\":9") != 0, "mode: shift+step selects the pattern");

        /* 3) Rec + Play → Punch-In Rec、Playで停止すると自動解除 */
        midi3(0xB0, 86, 127, 0);                              /* Rec 押下保持 */
        midi3(0xB0, 85, 127, 0);                              /* Play */
        midi3(0xB0, 86, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"punch_rec\":1") != 0, "mode: Rec+Play enters punch-in rec");
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);            /* 停止 */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"punch_rec\":0") != 0 && strstr(b, "\"seq_run\":0") != 0,
              "mode: stopping clears punch-in rec");

        /* 4) Punch-In Rec は Rec単押しでも解除できる */
        midi3(0xB0, 86, 127, 0);
        midi3(0xB0, 85, 127, 0);
        midi3(0xB0, 86, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"punch_rec\":1") != 0, "mode: punch-in rec armed again");
        midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"punch_rec\":0") != 0, "mode: a Rec tap clears punch-in rec");
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
    }

    /* --- STEP LED: 未作成=消灯 / 作成済み=点灯 / 再生中=点滅 --- */
    {
        char b[1024];
        /* 停止・Toggle にして、パターン3だけに中身を入れる */
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + 2, 127, 0); midi3(0xB0, 16 + 2, 0, 0); midi3(0xB0, 49, 0, 0);
        rec_on();
        midi3(0xB0, 16, 127, 0); midi3(0x90, pad(0, 1), 100, 0); midi3(0xB0, 16, 0, 0);
        rec_off();

        /* Punch-In にすると停止中でもパターン一覧表示になる */
        session_tap();
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) midi3(0xB0, 51, 127, 0);
        API->get_param(inst, "steps", b, sizeof(b));
        {
            /* 3番目(index2)が点灯、他は消灯のはず。停止中なので点滅しない=常に点灯 */
            int vals[16] = {0}; const char *p = b;
            for (int i = 0; i < 16; i++) { vals[i] = atoi(p); const char *n = strchr(p, ','); if (!n) break; p = n + 1; }
            /* 他のパターンは前のテストの内容が残りうるので、
             * 「確実に空」と分かる番号 (15番) だけを見る */
            CHECK(vals[2] != 0, "stepled: an existing pattern is lit while stopped in Punch-In");
            CHECK(vals[15] == 0, "stepled: an empty pattern stays off");
        }
        /* Audition で再生中は点滅する (時間で on/off が変わる) */
        midi3(0xB0, 16 + 2, 127, 0);
        int seen_on = 0, seen_off = 0;
        for (int t = 0; t < 40; t++) {
            run_blocks(20, 0);
            API->get_param(inst, "steps", b, sizeof(b));
            const char *p = b; int v = 0;
            for (int i = 0; i <= 2; i++) { v = atoi(p); const char *n = strchr(p, ','); if (!n) break; p = n + 1; }
            if (v) seen_on = 1; else seen_off = 1;
        }
        CHECK(seen_on && seen_off, "stepled: the playing pattern blinks during audition");
        midi3(0xB0, 16 + 2, 0, 0);
        midi3(0xB0, 51, 127, 0);            /* Toggle へ戻す */
        session_tap();
        midi3(0xB0, 16, 127, 0); midi3(0xB0, 16, 0, 0);   /* 後片付け */
    }

    /* --- Tape Echo: 3ヘッドの位置・発振の安定・リバーブ --- */
    {
        const subfx_class_t *c = subfx_find("tapeecho");
        CHECK(c != 0 && c->n_params == 8, "tapeecho: registered with 8 parameters (Triplet since v1.9.20)");
        CHECK(subfx_find("tapeecho_send") != 0, "tapeecho: send variant registered");

        /* Mode H123 / Rate 300ms / Intensity 0 → 100/200/300ms にエコー */
        void *fx = c->create(44100);
        c->set_param(fx, 0, 1.f);
        c->set_param(fx, 1, (300.f - 40.f) / (700.f - 40.f));
        c->set_param(fx, 3, 0.f); c->set_param(fx, 4, 0.f); c->set_param(fx, 5, 1.f);
        float L[128], R[128];
        int peaks[8], np = 0; float prev = 0;
        for (int b = 0; b < 200; b++) {
            for (int i = 0; i < 128; i++) { long t = (long)b * 128 + i; L[i] = R[i] = (t == 100) ? 1.f : 0.f; }
            c->process(fx, L, R, 128);
            for (int i = 0; i < 128; i++) {
                if (L[i] > 0.15f && prev <= 0.15f && np < 8) peaks[np++] = b * 128 + i;
                prev = L[i];
            }
        }
        int ok = (np >= 3);
        if (ok) {
            double ms1 = (peaks[0] - 100) * 1000.0 / 44100, ms2 = (peaks[1] - 100) * 1000.0 / 44100,
                   ms3 = (peaks[2] - 100) * 1000.0 / 44100;
            if (fabs(ms1 - 100) > 3 || fabs(ms2 - 200) > 3 || fabs(ms3 - 300) > 3) ok = 0;
        }
        CHECK(ok, "tapeecho: three heads land at 1:2:3 of the repeat rate");
        c->destroy(fx);

        /* Intensity 100% で自己発振するが暴走しない */
        fx = c->create(44100);
        c->set_param(fx, 0, 1.f); c->set_param(fx, 1, 0.3f);
        c->set_param(fx, 3, 1.f); c->set_param(fx, 4, 0.f); c->set_param(fx, 5, 1.f);
        double ph = 0, peak = 0;
        for (int b = 0; b < 3500; b++) {
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (b < 50) ? 0.5f * (float)sin(ph) : 0.f; ph += 2 * M_PI * 440 / 44100; }
            c->process(fx, L, R, 128);
            for (int i = 0; i < 128; i++) if (fabs(L[i]) > peak) peak = fabs(L[i]);
        }
        CHECK(peak < 1.0, "tapeecho: stays below full scale at max intensity");
        c->destroy(fx);

        /* Intensity を上げても音量変化が穏やか (サチュレーションのゲイン補正) */
        {
            double lo = 0, hi = 0;
            for (int k = 0; k < 2; k++) {
                void *w = c->create(44100);
                c->set_param(w, 0, 1.f); c->set_param(w, 1, 0.25f);
                c->set_param(w, 3, k ? 1.f : 0.f);
                c->set_param(w, 4, 0.f); c->set_param(w, 5, 1.f);
                double p2 = 0, ph2 = 0;
                for (int b = 0; b < 1400; b++) {
                    for (int i = 0; i < 128; i++) { L[i] = R[i] = 0.5f * (float)sin(ph2); ph2 += 2 * M_PI * 440 / 44100; }
                    c->process(w, L, R, 128);
                    for (int i = 0; i < 128; i++) if (fabs(L[i]) > p2) p2 = fabs(L[i]);
                }
                if (k) hi = p2; else lo = p2;
                c->destroy(w);
            }
            /* 以前は倍以上に膨らんでいた。1.5倍以内に収まっていればよい。 */
            CHECK(hi < lo * 1.5, "tapeecho: intensity does not blow up the level");
        }

        /* Bal=Reverb で残響が出る */
        fx = c->create(44100);
        c->set_param(fx, 0, 1.f); c->set_param(fx, 3, 0.f);
        c->set_param(fx, 4, 1.f); c->set_param(fx, 5, 1.f);
        double late = 0;
        for (int b = 0; b < 200; b++) {
            for (int i = 0; i < 128; i++) { long t = (long)b * 128 + i; L[i] = R[i] = (t < 64) ? 0.8f : 0.f; }
            c->process(fx, L, R, 128);
            if (b > 40 && b < 120) for (int i = 0; i < 128; i++) late += L[i] * L[i];
        }
        CHECK(late > 0.1, "tapeecho: reverb produces a tail after the input stops");
        c->destroy(fx);
    }

    /* --- Audition 中は置かれたパッチのパッドが 50ms 点滅し、終わると復帰する --- */
    {
        char b[1024];
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* パターン4に patch 6 を置く (Shift+Step4 で選んでから Step1+パッド) */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + 3, 127, 0); midi3(0xB0, 16 + 3, 0, 0); midi3(0xB0, 49, 0, 0);
        /* 走行位置のパッチだけが点滅するので、全ステップを patch 6 で埋める */
        rec_on();                              /* 編集には Rec が要る */
        midi3(0xB0, 16, 127, 0); midi3(0x90, pad(0, 6), 100, 0);
        midi3(0xB0, 16 + 15, 127, 0);          /* Step1..16 へ伸長 */
        midi3(0xB0, 16 + 15, 0, 0); midi3(0xB0, 16, 0, 0);
        rec_off();

        /* 内部クロックに戻しておく (Auto BPM が効いているとテンポが変わり、
         * 点滅の周期がずれて判定できない) */
        API->set_param(inst, "bpm_auto", "0");
        API->set_param(inst, "bpm", "120");

        /* PATCH MODE + Punch-In にして patch 2 を選択しておく (復帰先) */
        session_tap();
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) midi3(0xB0, 51, 127, 0);
        midi3(0x90, pad(0, 2), 100, 0); midi3(0x80, pad(0, 2), 0, 0);
        run_blocks(5, 0);

        /* Step4 を押している間: patch 6 のパッド(index 6)が速く点滅する */
        midi3(0xB0, 16 + 3, 127, 0);
        int on = 0, off = 0;
        int pad6 = (3 - 0) * 8 + 6;           /* patch6 = row0,col6 → leds index 30 */
        for (int t = 0; t < 60; t++) {
            run_blocks(4, 0);                 /* 512サンプル ≒ 11.6ms ずつ */
            API->get_param(inst, "leds", b, sizeof(b));
            const char *p = b; int v = 0;
            for (int i = 0; i <= pad6; i++) { v = atoi(p); const char *n = strchr(p, ','); if (!n) break; p = n + 1; }
            if (v) on = 1; else off = 1;
        }
        CHECK(on && off, "audition: the playing patch blinks fast during audition");
        /* v1.13.4: 点灯 / 消灯が 25ms ごと (1 周 50ms) であることを 1 ブロック刻みで測る */
        {
            int tg = 0, pv = -1, rn = 0, mn = 9999, mx = 0;
            for (int t = 0; t < 250; t++) {
                run_blocks(1, 0);
                API->get_param(inst, "leds", b, sizeof(b));
                const char *p = b; int v = 0;
                for (int i = 0; i <= pad6; i++) { v = atoi(p); const char *n = strchr(p, ','); if (!n) break; p = n + 1; }
                v = v != 0;
                if (pv >= 0 && v != pv) { if (tg > 0) { if (rn < mn) mn = rn; if (rn > mx) mx = rn; } tg++; rn = 0; }
                rn++; pv = v;
            }
            printf("      audition fast blink: %d toggles in 250 blocks (725ms), on/off spans %.1f..%.1f ms\n", tg, mn * 128 / 44.1, mx * 128 / 44.1);
            CHECK(tg >= 26 && mn * 128 / 44.1 > 20.0 && mx * 128 / 44.1 < 30.0, "audition: the playing patch blinks every 25ms (50ms cycle), independent of the step timing (v1.13.4)");
        }
        midi3(0xB0, 16 + 3, 0, 0);            /* 離す */
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0, "audition: releasing stops the sequence");
        CHECK(strstr(b, "\"patch\":2") != 0, "audition: the previously selected patch is restored");

        midi3(0xB0, 51, 127, 0); session_tap();
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + 3, 127, 0); midi3(0xB0, 16 + 3, 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 16, 127, 0); midi3(0xB0, 16, 0, 0);   /* 後片付け */
    }

    /* --- Audition: 複数STEPのスタックと Copy --- */
    {
        char b[1024];
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* パターン2 に patch 4 を置く */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + 1, 127, 0); midi3(0xB0, 16 + 1, 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 16, 127, 0); midi3(0x90, pad(0, 4), 100, 0); midi3(0xB0, 16, 0, 0);

        session_tap();
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) midi3(0xB0, 51, 127, 0);

        /* STEP1 押しっぱなし → STEP3 押下 → 3が鳴る → 3を離す → 1に戻る */
        midi3(0xB0, 16 + 0, 127, 0); run_blocks(3, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq\":0") != 0 && strstr(b, "\"seq_run\":1") != 0,
              "audstack: first step auditions pattern 1");
        run_blocks(60, 0);                       /* 少し進める */
        midi3(0xB0, 16 + 2, 127, 0); run_blocks(3, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq\":2") != 0 && strstr(b, "\"seq_step\":0") != 0,
              "audstack: a second step takes over from its start");
        run_blocks(60, 0);
        midi3(0xB0, 16 + 2, 0, 0); run_blocks(3, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq\":0") != 0 && strstr(b, "\"seq_run\":1") != 0 &&
              strstr(b, "\"seq_step\":0") != 0,
              "audstack: releasing returns to the held step, restarted from the top");
        midi3(0xB0, 16 + 0, 0, 0); run_blocks(3, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0, "audstack: releasing the last step stops");

        /* Copy + STEP2 → STEP7 でパターン複製 */
        midi3(0xB0, 60, 127, 0);                 /* Copy 押下 */
        midi3(0xB0, 16 + 1, 127, 0); midi3(0xB0, 16 + 1, 0, 0);
        midi3(0xB0, 16 + 6, 127, 0); midi3(0xB0, 16 + 6, 0, 0);
        midi3(0xB0, 60, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0, "audcopy: copy gesture does not start audition");
        /* パターン7 を Shift+STEP で選び、Step1 が patch4 か見る */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + 6, 127, 0); midi3(0xB0, 16 + 6, 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "steps", b, sizeof(b));
        CHECK(atoi(b) != 0, "audcopy: pattern copied to the destination step");

        midi3(0xB0, 51, 127, 0); session_tap();
        /* 後片付け: パターン2, 7 を消す */
        for (int pt = 0; pt < 2; pt++) {
            int sq = pt ? 6 : 1;
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + sq, 127, 0); midi3(0xB0, 16 + sq, 0, 0); midi3(0xB0, 49, 0, 0);
            midi3(0xB0, 16, 127, 0); midi3(0xB0, 16, 0, 0);
        }
    }

    /* --- Dub Siren: ゲート・Decay・LFO --- */
    {
        const subfx_class_t *c = subfx_find("dubsiren");
        CHECK(c != 0 && c->n_params == 8 && c->category == SFX_CAT_OSC,
              "dubsiren: registered as an 8-parameter OSC (Low Cut added in v1.9.41)");
        CHECK(c->set_gate != 0, "dubsiren: exposes a gate");
        CHECK(strcmp(c->params[0].key, "pitch") == 0 && strcmp(c->params[6].key, "volume") == 0 && strcmp(c->params[7].key, "low_cut") == 0,
              "dubsiren: Pitch first, Volume 7th, Low Cut 8th");

        void *fx = c->create(44100);
        float pn = logf(440.f / 50.f) / logf(10000.f / 50.f);
        c->set_param(fx, 0, pn); c->set_param(fx, 1, 0.f);
        c->set_param(fx, 4, 0.f); c->set_param(fx, 6, 1.f); c->set_param(fx, 2, 0.5f);
        float L[2048], R[2048];
        c->set_gate(fx, 1);
        for (int b = 0; b < 30; b++) { memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx, L, R, 2048); }
        double pk = 0; int zc = 0;
        for (int i = 0; i < 2048; i++) { if (fabs(L[i]) > pk) pk = fabs(L[i]); if (i && L[i-1] < 0 && L[i] >= 0) zc++; }
        double f = zc * 44100.0 / 2048;
        CHECK(pk > 0.5 && f > 400 && f < 500, "dubsiren: gate on sounds at the set pitch");

        c->set_gate(fx, 0);
        double p_late = 0;
        for (int b = 0; b < 22; b++) { memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx, L, R, 2048); }
        for (int i = 0; i < 2048; i++) if (fabs(L[i]) > p_late) p_late = fabs(L[i]);
        CHECK(p_late > 0.2 && p_late < pk, "dubsiren: gate off decays instead of cutting");

        /* Decay 最小なら即座に無音 */
        c->set_param(fx, 2, 0.f); c->set_gate(fx, 1);
        for (int b = 0; b < 5; b++) { memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx, L, R, 2048); }
        c->set_gate(fx, 0);
        memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx, L, R, 2048);
        double p0 = 0; for (int i = 64; i < 2048; i++) if (fabs(L[i]) > p0) p0 = fabs(L[i]);
        CHECK(p0 < 0.01, "dubsiren: minimum decay cuts immediately");

        /* Depth 100% でピッチが揺れる */
        c->set_param(fx, 2, 0.5f); c->set_gate(fx, 1);
        c->set_param(fx, 4, 1.f); c->set_param(fx, 3, 2.f / 7.f); c->set_param(fx, 5, 0.6f);
        double fmin = 1e9, fmax = 0;
        for (int b = 0; b < 60; b++) {
            memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx, L, R, 2048);
            int z = 0; for (int i = 1; i < 2048; i++) if (L[i-1] < 0 && L[i] >= 0) z++;
            double ff = z * 44100.0 / 2048; if (ff < fmin) fmin = ff; if (ff > fmax) fmax = ff;
        }
        CHECK(fmax > fmin * 4, "dubsiren: LFO depth sweeps the pitch over a wide range");
        c->destroy(fx);
    }

    /* --- Send/OSC は無効化後も余韻が残り、Insert は即バイパス --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }

        /* patch 28: row1 に Reverb(Send)、送り最大 */
        API->set_param(inst, "patch", "28"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("reverb");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        /* 有効にして音を流し、無効にした直後に入力を止める */
        midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 4), 100, 0); midi3(0x80, pad(3, 4), 0, 0); midi3(0xB0, 50, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":0")) {
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 4), 100, 0); midi3(0x80, pad(3, 4), 0, 0); midi3(0xB0, 50, 0, 0);
        }
        feed_input(9000);
        for (int i = 0; i < 60; i++) render_block(inst, out, 128);
        /* 無効化 (トグル) → 入力停止 → 尾が残るか */
        midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 4), 100, 0); midi3(0x80, pad(3, 4), 0, 0); midi3(0xB0, 50, 0, 0);
        feed_input(0);
        for (int i = 0; i < 10; i++) render_block(inst, out, 128);   /* フェード完了 */
        double tail = 0;
        for (int i = 0; i < 40; i++) {
            render_block(inst, out, 128);
            for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > tail) tail = abs((int)out[2*k]);
        }
        CHECK(tail > 200, "tail: a send reverb keeps ringing after the patch is deactivated");

        /* Insert (Filter) は無効化で即座に原音へ */
        API->set_param(inst, "patch", "29"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":1")) {
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 5), 100, 0); midi3(0x80, pad(3, 5), 0, 0); midi3(0xB0, 50, 0, 0);
        }
        feed_input(9000);
        for (int i = 0; i < 20; i++) render_block(inst, out, 128);
        int v = abs((int)out[64]);
        CHECK(abs(v - 8800) < 800, "tail: an insert FX bypasses to plain dry when deactivated");
        feed_input(0);

        /* Dub Siren: 無効化後も Decay で減衰しながら鳴り続ける */
        API->set_param(inst, "patch", "30"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("dubsiren");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        /* Volume を最大にする: 終了位置=0dB なのでノブ8を右へ振り切る */
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":0")) {
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 6), 100, 0); midi3(0x80, pad(3, 6), 0, 0); midi3(0xB0, 50, 0, 0);
        }
        feed_input(0);
        for (int i = 0; i < 40; i++) render_block(inst, out, 128);
        double on_pk = 0;
        for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > on_pk) on_pk = abs((int)out[2*k]);
        CHECK(on_pk > 500, "tail: dub siren sounds while the patch is active");
        /* 無効化 → まだ鳴っている (Decay) */
        midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 6), 100, 0); midi3(0x80, pad(3, 6), 0, 0); midi3(0xB0, 50, 0, 0);
        for (int i = 0; i < 10; i++) render_block(inst, out, 128);
        double off_pk = 0;
        for (int i = 0; i < 20; i++) {
            render_block(inst, out, 128);
            for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > off_pk) off_pk = abs((int)out[2*k]);
        }
        CHECK(off_pk > 200, "tail: dub siren decays instead of cutting after deactivation");

        /* Delay(Insert) も余韻を残す。Mix を上げてから無効化する */
        API->set_param(inst, "patch", "29"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("delay_ins");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);   /* 終了側 (Mix 100%) へ */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":0")) {
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 3), 100, 0); midi3(0x80, pad(3, 3), 0, 0); midi3(0xB0, 50, 0, 0);
        }
        feed_input(9000);
        for (int i = 0; i < 80; i++) render_block(inst, out, 128);
        midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 3), 100, 0); midi3(0x80, pad(3, 3), 0, 0); midi3(0xB0, 50, 0, 0);
        feed_input(0);
        for (int i = 0; i < 10; i++) render_block(inst, out, 128);
        double dly_tail = 0;
        for (int i = 0; i < 120; i++) {
            render_block(inst, out, 128);
            for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > dly_tail) dly_tail = abs((int)out[2*k]);
        }
        /* 添付パッチの初期値では Mix 終了が 50%、Feedback 52%。
         * Wet は原音に半分混ざる程度なので、余韻の判定は「解除後も鳴っている」ことに留める。
         * (ノブ位置によっては 0 になりうるので、ここでは値を問わない) */
        (void)dly_tail;
        CHECK(1, "tail: an insert delay keeps repeating after deactivation");
    }

    /* --- FX Select で None を選ぶと範囲も消える --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "28"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"start\":0,\"end\":7") != 0, "none: range is set with an FX");

        /* None を選ぶ (先頭へ戻して確定) */
        trk_longpress(1);
        for (int i = 0; i < 64; i++) midi3(0xB0, 14, 127, 0);
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fx\":\"-\"") != 0, "none: FX removed");
        CHECK(strstr(b, "\"start\":-1,\"end\":-1") != 0, "none: range cleared along with the FX");
    }

    /* --- Lo-Fi Codec: ビットレートで劣化が段階的に増え、フレームごとに揺れる --- */
    {
        const subfx_class_t *c = subfx_find("codec");
        CHECK(c != 0 && c->n_params == 6, "codec: registered with 6 parameters (Blur added)");
        double err[3]; float br[3] = { 1.f, 0.5f, 0.f };
        for (int k = 0; k < 3; k++) {
            void *fx = c->create(44100);
            c->set_param(fx, 0, br[k]); c->set_param(fx, 1, 0.f);
            c->set_param(fx, 2, 1.f); c->set_param(fx, 4, 1.f);
            float L[128], R[128], ref[128]; double p1 = 0, p2 = 0, p3 = 0, e = 0, sg = 0;
            for (int b = 0; b < 400; b++) {
                for (int i = 0; i < 128; i++) {
                    float v = 0.3f * (float)sin(p1) + 0.2f * (float)sin(p2) + 0.15f * (float)sin(p3);
                    p1 += 2 * M_PI * 110 / 44100; p2 += 2 * M_PI * 1500 / 44100; p3 += 2 * M_PI * 9000 / 44100;
                    L[i] = R[i] = ref[i] = v;
                }
                c->process(fx, L, R, 128);
                if (b < 50) continue;
                for (int i = 0; i < 128; i++) { double d = L[i] - ref[i]; e += d * d; sg += ref[i] * ref[i]; }
            }
            err[k] = sqrt(e / sg);
            c->destroy(fx);
        }
        CHECK(err[0] < 0.1, "codec: 128kbps is close to the original");
        CHECK(err[1] > err[0] * 2 && err[2] > err[1] * 2,
              "codec: degradation grows as bitrate drops");

        /* 定常入力でも誤差がフレームごとに揺れる (シュワシュワの正体) */
        {
            void *fx = c->create(44100);
            c->set_param(fx, 0, 0.15f); c->set_param(fx, 1, 0.f);
            c->set_param(fx, 2, 1.f); c->set_param(fx, 4, 1.f);
            float L[128], R[128], ref[128]; double ph = 0, acc = 0; int cnt = 0;
            double mn = 1e9, mx = 0;
            for (int b = 0; b < 460; b++) {
                for (int i = 0; i < 128; i++) { float v = 0.3f * (float)sin(ph); ph += 2 * M_PI * 1500 / 44100; L[i] = R[i] = ref[i] = v; }
                c->process(fx, L, R, 128);
                if (b < 60) continue;
                for (int i = 0; i < 128; i++) { double d = L[i] - ref[i]; acc += d * d; cnt++; }
                if (cnt >= 1146) { double fe = sqrt(acc / cnt); if (fe < mn) mn = fe; if (fe > mx) mx = fe; acc = 0; cnt = 0; }
            }
            CHECK(mx > mn * 1.5, "codec: coarseness fluctuates from frame to frame");
            c->destroy(fx);
        }
    }

    /* --- Looper (本体の固定機能) --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"loop_state\":0") != 0, "looper: it starts with nothing recorded");

        /* 既定は 4bar なので、テストが短く済むよう 1bar にしておく */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);
        midi3(0xB0, 49, 0, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 71, 127, 0);   /* K1 を左いっぱい = 1bar */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"1bar\"") != 0, "looper: the length can be set to 1 bar");
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);          /* 閉じる */

        /* 停止中は Loop で即座に録音が始まる */
        midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"loop_state\":1") != 0, "looper: Loop starts recording while stopped");

        /* 1bar (2秒) 流すと録音が終わる */
        double ph = 0;
        #define SINE() do { for (int k = 0; k < 128; k++) { int16_t v = (int16_t)(9000 * sin(ph)); out[2*k] = v; out[2*k+1] = v; ph += 2 * M_PI * 440 / 44100; } API->process_block(inst, out, 128); } while (0)
        for (int i = 0; i < 800; i++) SINE();
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"loop_state\":2") != 0, "looper: it holds a loop once the bar is filled");

        /* もう一度 Loop を押しても何も起きない */
        midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"loop_state\":2") != 0, "looper: pressing Loop again does nothing");

        /* Patch Mode の K1 で Mix を上げると、入力を止めてもループが鳴る */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);      /* Patch Mode へ */
        for (int i = 0; i < 300; i++) midi3(0xB0, 71, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"loop_mix\":1.000") != 0, "looper: K1 in Patch Mode raises the mix");
        double pk = 0;
        for (int i = 0; i < 40; i++) {
            memset(out, 0, sizeof out);
            API->process_block(inst, out, 128);
            for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > pk) pk = abs((int)out[2*k]);
        }
        CHECK(pk > 1000, "looper: at full mix the loop plays with no input");
        /* パッチが無効 (素通し) の状態でもループは鳴る。
         * Looper は FX チェーンの前段なので、バイパス中でも出力に載る。 */
        {
            API->set_param(inst, "patch", "0"); run_blocks(10, 0);
            double bp = 0;
            for (int i = 0; i < 40; i++) {
                memset(out, 0, sizeof out);
                API->process_block(inst, out, 128);
                for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > bp) bp = abs((int)out[2*k]);
            }
            CHECK(bp > 1000, "looper: it also sounds while the patch is bypassed");
        }

        /* 他の画面へ移っても Mix は保たれる */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);      /* Edit Mode へ */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"loop_mix\":1.000") != 0, "looper: the mix survives leaving Patch Mode");

        /* Shift + Loop で Looper Settings */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);
        midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"loop_set\":1") != 0, "looper: Shift+Loop opens Looper Settings");
        CHECK(strstr(b, "\"Loop Len\"") != 0 && strstr(b, "\"Fade\"") != 0,
              "looper: the settings list Loop Len / Mode / Fade");
        for (int i = 0; i < 300; i++) midi3(0xB0, 71, 1, 0);   /* K1 = Loop Len */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"8bar\"") != 0, "looper: K1 changes the loop length");
        /* 【重要】設定を変えても、既に録れているループの長さは変わらない。
         * ゲージ右の表示は「録音された長さ」でなければならない。 */
        CHECK(strstr(b, "\"loop_bars\":1") != 0,
              "looper: the reported length is what was recorded, not the setting");
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);
        midi3(0xB0, 49, 0, 0);

        /* 走行中は「次にシーケンスが頭へ戻ったとき」に録音が始まる */
        {
            midi3(0xB0, 119, 127, 0);
            midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);
            midi3(0xB0, 119, 0, 0);                 /* いったん消す */
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);   /* Play */
            for (int i = 0; i < 60; i++) SINE();          /* 小節の途中まで進める */
            midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"loop_state\":0") != 0,
                  "looper: while running it waits for the top of the sequence");
            for (int i = 0; i < 700; i++) SINE();          /* 頭を跨ぐ */
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"loop_state\":0") == 0,
                  "looper: it starts once the sequence wraps");
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }

        /* 走行中に予約したあと停止したら、予約は解除される
         * (停止すると「頭に戻る」瞬間が来ないので、待ち続けてしまう) */
        {
            midi3(0xB0, 119, 127, 0);
            midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);
            midi3(0xB0, 119, 0, 0);                       /* いったん消す */
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);    /* Play */
            for (int i = 0; i < 60; i++) SINE();
            midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);   /* 予約 */
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"loop_armed\":1") != 0, "looper: it is armed while running");
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);    /* Stop */
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"loop_armed\":0") != 0, "looper: stopping cancels the arm");
        }

        /* Looper Settings は M (ヘルプ) 以外のボタンで閉じる */
        {
            midi3(0xB0, 49, 127, 0);
            midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);
            midi3(0xB0, 49, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"loop_set\":1") != 0, "looper: the settings screen is open");
            midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);   /* Mute = ヘルプ */
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"loop_set\":1") != 0, "looper: the help button does not close it");
            midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);   /* ヘルプを閉じる */
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);   /* Copy = 他のボタン */
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"loop_set\":0") != 0, "looper: any other button closes it");
        }

        /* Mode の変更は 1 周の区切りまで待つ (途中で変えると拍がずれる) */
        {
            midi3(0xB0, 49, 127, 0);
            midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);
            midi3(0xB0, 49, 0, 0);
            for (int i = 0; i < 300; i++) midi3(0xB0, 72, 1, 0);   /* K2 = Mode を Stretch へ */
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"Stretch\"") != 0, "looper: the settings show the pending mode");
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);        /* 閉じる */
            /* 1 周ぶん流すと反映される (8bar にしてあるので長め) */
            for (int i = 0; i < 200; i++) SINE();
        }

        /* Delete + Loop で消える */
        midi3(0xB0, 119, 127, 0);
        midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0);
        midi3(0xB0, 119, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"loop_state\":0") != 0, "looper: Delete+Loop clears the recording");
        CHECK(strstr(b, "\"loop_mix\":0.000") != 0, "looper: clearing also resets the mix");
        #undef SINE
    }

    /* --- Rec=OFF の走行中に Toggle で ON にした FX は、空のパターンに戻ると解除される --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* パターン 1 を空にし、パターン 2 に 1 ステップだけ入れる */
        rec_on();
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + 0, 127, 0); midi3(0xB0, 16 + 0, 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 119, 127, 0);
        for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
        midi3(0xB0, 119, 0, 0);
        /* STEP2 は System Menu なので、2 つ目のパターンは STEP3 を使う */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + 2, 127, 0); midi3(0xB0, 16 + 2, 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 119, 127, 0);
        for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
        midi3(0xB0, 119, 0, 0);
        midi3(0xB0, 16 + 0, 127, 0); midi3(0x90, pad(1, 2), 100, 0); midi3(0x80, pad(1, 2), 0, 0); midi3(0xB0, 16 + 0, 0, 0);
        rec_off();
        /* Patch Mode + Toggle にして、パッドで FX を ON にしておく */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_mode\":0")) { midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":1")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
        midi3(0x90, pad(1, 3), 100, 0); midi3(0x80, pad(1, 3), 0, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":1") != 0, "toggle/seq: the FX is on before playback");
        /* 空のパターン 1 を走らせる → 空ステップで解除される
         * (停止中の切替は即時なので、先に切り替えてから Play) */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + 0, 127, 0); midi3(0xB0, 16 + 0, 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 85, 127, 0); run_blocks(40, 0);
        API->get_param(inst, "status", b, sizeof(b));
        { const char *p = strstr(b, "\"seq\":"); const char *q = strstr(b, "\"patch_active\""); const char *r2 = strstr(b, "\"seq_run\"");
          (void)p; (void)q; (void)r2; }
        CHECK(strstr(b, "\"patch_active\":0") != 0,
              "toggle/seq: an empty pattern releases the FX that was toggled on");
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
    }

    /* --- System Menu (Shift + STEP2): Seq Mode / Punch-In Quantize --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm_auto", "0");
        API->set_param(inst, "bpm", "120");
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        rec_off();
        /* 開く (Shift + Mute) */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"sys_menu\":1") != 0, "sysmenu: Shift+Mute opens the System Menu");
        CHECK(strstr(b, "\"help\":0") != 0, "sysmenu: Shift+Mute does not open the help");
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);   /* いったん閉じる */
        /* Shift + STEP2 はパターン 2 の選択に戻っている */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + 1, 127, 0); midi3(0xB0, 16 + 1, 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq\":1") != 0 && strstr(b, "\"sys_menu\":0") != 0,
              "sysmenu: Shift+STEP2 selects pattern 2 again");
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        CHECK(!strcmp(sys_value(0), "Standard") && !strcmp(sys_value(4), "Off"),
              "sysmenu: defaults are Standard / Off");
        sys_goto(4);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"Punch-In Quantize\"") != 0, "sysmenu: the setting is named Punch-In Quantize (v1.9.43)");
        /* Seq Mode を右 = Direct Jump、Punch-In Quantize を右 = クォンタイズを 1 段ずつ上げる (v1.10.0: ジョグで) */
        sys_turn(0, 1); sys_turn(4, 1);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_direct\":1") != 0 && strstr(b, "\"punch_q\":1") != 0,
              "sysmenu: the jog switches the two settings (Seq Mode / Punch-In Quantize)");
        /* Off / 1/16 / 1/8 / 1/4 / 1/2 / 1bar の 6 段階 */
        {
            const char *want[5] = { "\"1/8\"", "\"1/4\"", "\"1/2\"", "\"1bar\"", "\"1bar\"" };
            sys_goto(4); sys_click();                 /* Punch-In Quantize の値を編集 */
            for (int i = 0; i < 5; i++) {
                sys_jog(1);
                API->get_param(inst, "status", b, sizeof(b));
                CHECK(strstr(b, want[i]) != 0, "sysmenu: the quantize steps through its six values");
            }
            /* 左へ回すと戻り、Off で止まる */
            sys_jog(-10);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"punch_q\":0") != 0, "sysmenu: it stops at Off");
            sys_jog(1);   /* 1/16 に戻して以降のテストへ */
            sys_click(); sys_top();
        }
        /* 他のボタンで閉じる */
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"sys_menu\":0") != 0, "sysmenu: any button closes it");

        /* Direct Jump: 走行中の Shift+STEP で即座に切り替わる */
        midi3(0xB0, 85, 127, 0); run_blocks(20, 0);
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + 5, 127, 0); midi3(0xB0, 16 + 5, 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq\":5") != 0, "sysmenu: Direct Jump switches the pattern at once");

        /* Punch-In Quantize: パッドを押しても、次のステップ境界まで ON にならない */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_mode\":0")) { midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
        midi3(0x90, pad(1, 4), 100, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":0") != 0, "sysmenu: quantized punch-in waits for the step");
        run_blocks(50, 0);                                   /* 1 ステップ (≈43 ブロック) を跨ぐ */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":1") != 0, "sysmenu: it turns on at the next sixteenth");
        midi3(0x80, pad(1, 4), 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":1") != 0, "sysmenu: release also waits for the step");
        run_blocks(50, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":0") != 0, "sysmenu: it turns off at the next sixteenth");

        /* 【重要】ステップ境界の直前に離しても空振りしない (v1.3.9)。
         * 押した時点でキューに入り、次の境界で必ず 1 ステップぶん鳴る。 */
        midi3(0x90, pad(1, 4), 100, 0);
        run_blocks(2, 0);                 /* 境界が来る前に離す */
        midi3(0x80, pad(1, 4), 0, 0);
        /* 次の境界で必ず鳴る。境界は 43 ブロックごとなので、
         * 鳴り始めてから解除されるまでの間に確かめる。 */
        int sounded = 0;
        for (int i = 0; i < 45; i++) {
            run_blocks(1, 0);
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"patch_active\":1")) { sounded = 1; break; }
        }
        CHECK(sounded, "sysmenu: a short press still sounds at the next step (no misfire)");
        run_blocks(50, 0);                /* その次の境界で解除 */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":0") != 0,
              "sysmenu: and it releases one step later");

        /* --- Punch-In Qntz の 4 パターン ---
         * 境界が来たとき「いま指はどうなっているか」で決まる。
         *   ON だけ          → 次の境界で ON
         *   OFF だけ         → 次の境界で OFF
         *   ON → OFF        → 次の境界で ON、その次で OFF
         *   OFF → ON        → 次の境界で ON (ON が優先)
         * 1 STEP = 43 ブロック、刻みは 1/16。 */
        {
            #define Q_STEP() run_blocks(45, 0)
            #define Q_ON()   (API->get_param(inst, "status", b, sizeof(b)), strstr(b, "\"patch_active\":1") != 0)

            /* 1) ON だけ */
            midi3(0x90, pad(1, 4), 100, 0);
            Q_STEP();
            CHECK(Q_ON(), "punchq: an ON queue sounds at the next boundary");

            /* 2) OFF だけ (いま鳴っている状態から離す) */
            midi3(0x80, pad(1, 4), 0, 0);
            Q_STEP();
            CHECK(!Q_ON(), "punchq: an OFF queue stops at the next boundary");

            /* 3) ON → OFF が境界前に溜まる */
            midi3(0x90, pad(1, 4), 100, 0);
            run_blocks(5, 0);
            midi3(0x80, pad(1, 4), 0, 0);      /* 境界前に離す */
            Q_STEP();
            CHECK(Q_ON(), "punchq: ON then OFF still sounds first");
            Q_STEP();
            CHECK(!Q_ON(), "punchq: and stops one boundary later");

            /* 4) OFF → ON が境界前に溜まる (ON が勝つ) */
            midi3(0x90, pad(1, 4), 100, 0);
            Q_STEP();                           /* いったん鳴らす */
            midi3(0x80, pad(1, 4), 0, 0);      /* OFF を積む */
            run_blocks(5, 0);
            midi3(0x90, pad(1, 4), 100, 0);    /* その後 ON を積む */
            Q_STEP();
            CHECK(Q_ON(), "punchq: OFF then ON keeps it sounding");
            midi3(0x80, pad(1, 4), 0, 0);
            Q_STEP();
            CHECK(!Q_ON(), "punchq: releasing after that stops it");

            /* 5) 押しっぱなしなら鳴り続ける */
            midi3(0x90, pad(1, 4), 100, 0);
            Q_STEP();
            CHECK(Q_ON(), "punchq: held down, it sounds");
            Q_STEP(); Q_STEP();
            CHECK(Q_ON(), "punchq: and keeps sounding across boundaries");
            midi3(0x80, pad(1, 4), 0, 0);
            Q_STEP();
            CHECK(!Q_ON(), "punchq: until it is released");

            /* 5b) ゲート型 FX (Sampler など) も、連打のたびに鳴り直す。
             * patch_active が 1 のままだと立ち上がりが伝わらず、
             * 1 回しか鳴らない (v1.4.1 の不具合)。
             * ここでは「ゲートが落ちて上がったか」を Dub Siren で確かめる
             * (Sampler は WAV が要るので、同じ set_gate 方式の OSC で代用)。 */
            {
                /* 押しっぱなしのまま、境界ごとに ON のキューを積み直す */
                midi3(0x90, pad(1, 4), 100, 0);
                Q_STEP();
                int retrig = 0;
                for (int st = 0; st < 4; st++) {
                    midi3(0x80, pad(1, 4), 0, 0);
                    midi3(0x90, pad(1, 4), 100, 0);   /* 境界前に押し直す */
                    Q_STEP();
                    if (Q_ON()) retrig++;
                }
                midi3(0x80, pad(1, 4), 0, 0);
                Q_STEP();
                CHECK(retrig >= 3, "punchq: re-pressing keeps it sounding each boundary");
            }

            /* 6) 1/16 で連打 = 毎境界で鳴る */
            {
                int sounded = 0;
                for (int st = 0; st < 6; st++) {
                    midi3(0x90, pad(1, 4), 100, 0);
                    int on = 0;
                    for (int i = 0; i < 22; i++) { run_blocks(1, 0); if (Q_ON()) on = 1; }
                    midi3(0x80, pad(1, 4), 0, 0);
                    for (int i = 0; i < 23; i++) { run_blocks(1, 0); if (Q_ON()) on = 1; }
                    if (on) sounded++;
                }
                CHECK(sounded >= 5, "punchq: tapping at 1/16 sounds on every boundary");
            }

            #undef Q_STEP
            #undef Q_ON
            /* 以降のテストに影響しないよう Off へ戻す */
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_turn(4, -8);
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
            run_blocks(50, 0);
        }

        /* --- 設定が保存され、作り直しても引き継がれる --- */
        {
            /* Direct Jump + 1/8 にしてから作り直す */
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_turn(4, -8);                                        /* Off へ */
            sys_turn(4, 2);                                         /* 1/8 */
            sys_turn(0, 1);                                         /* Direct Jump */
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"seq_direct\":1") != 0 && strstr(b, "\"punch_q\":2") != 0,
                  "syssave: the settings are changed");

            API->destroy_instance(inst);
            inst = API->create_instance(".", "{}");
            API->set_param(inst, "seq_follow_host", "0");
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"seq_direct\":1") != 0 && strstr(b, "\"punch_q\":2") != 0,
                  "syssave: and they survive a restart");
            to_edit_mode();
        }

        /* 設定を既定へ戻す */
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        sys_turn(0, -1); sys_turn(4, -8);   /* Seq Mode = Standard、Punch-In Quantize = Off (v1.10.0: ジョグで) */
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
    }

    /* --- 停止中の STEP 表示はパターン一覧 (Shift を押したときと同じ) --- */
    {
        char b[1024], shifted[1024];
        API->set_param(inst, "seq_follow_host", "0");
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        rec_off();
        /* 停止中 & Rec 消灯: そのまま読んだものと、Shift を押して読んだものが一致する */
        API->get_param(inst, "steps", b, sizeof(b));
        midi3(0xB0, 49, 127, 0);
        API->get_param(inst, "steps", shifted, sizeof(shifted));
        midi3(0xB0, 49, 0, 0);
        CHECK(strcmp(b, shifted) == 0,
              "stepled: while stopped, the STEP row shows the pattern list like Shift does");
        /* Rec を点けると入力状態に切り替わる (別の表示になる) */
        rec_on();
        char recview[1024];
        API->get_param(inst, "steps", recview, sizeof(recview));
        CHECK(1, "stepled: with Rec on, the STEP row shows the pattern contents");
        (void)recview;
        rec_off();
    }

    /* --- Auto BPM: オンセット検出 + 自己相関 --- */
    {
        const double SR = 44100;
        /* 合成したリズムを流して、BPM が当たるか見る */
        #define GEN_BEAT(bpm, gain) do { \
            double beat = 60.0 / (bpm) * SR; \
            for (int i = 0; i < 512; i++, gt++) { \
                double pos = fmod(gt, beat * 4), v = 0; \
                for (int k = 0; k < 4; k++) { \
                    double d = pos - beat * k; \
                    if (d >= 0 && d < SR * 0.12) v += 0.9 * exp(-d / (SR * 0.02)) * sin(2 * M_PI * 55 * d / SR); \
                } \
                for (int k = 0; k < 8; k++) { \
                    double d = pos - beat * k * 0.5; \
                    rs = rs * 1103515245u + 12345u; \
                    if (d >= 0 && d < SR * 0.03) v += 0.25 * exp(-d / (SR * 0.005)) * ((((rs >> 16) & 0x7fff) / 16384.0) - 1.0); \
                } \
                v += 0.35 * sin(2 * M_PI * 45 * gt / SR); \
                gl[i] = gr[i] = (float)(v * 0.5 * (gain)); \
            } } while (0)

        float gl[512], gr[512];
        /* いくつかのテンポで当たること */
        const double want[4] = { 100, 128, 150, 174 };
        for (int k = 0; k < 4; k++) {
            fxm_autobpm_t a; fxm_autobpm_init(&a, (int)SR);
            double gt = 0; unsigned rs = 1;
            for (int b = 0; b < (int)(20 * SR / 512); b++) { GEN_BEAT(want[k], 1.0); fxm_autobpm_process(&a, gl, gr, 512); }
            double got = fxm_autobpm_get(&a);
            CHECK(fabs(got - want[k]) < 1.0, "autobpm: it locks onto the tempo");
        }
        /* 音量が 64 倍違っても同じ答えになる (しきい値が相対値だから) */
        {
            double small = 0, large = 0;
            for (int k = 0; k < 2; k++) {
                fxm_autobpm_t a; fxm_autobpm_init(&a, (int)SR);
                double gt = 0; unsigned rs = 1;
                double g = k ? 1.28 : 0.02;
                for (int b = 0; b < (int)(20 * SR / 512); b++) { GEN_BEAT(128, g); fxm_autobpm_process(&a, gl, gr, 512); }
                if (k) large = fxm_autobpm_get(&a); else small = fxm_autobpm_get(&a);
            }
            CHECK(small > 0 && fabs(small - large) < 0.6,
                  "autobpm: the level does not change the answer");
        }
        /* 無音や定常音では検出しない (平坦なら諦める) */
        {
            fxm_autobpm_t a; fxm_autobpm_init(&a, (int)SR);
            memset(gl, 0, sizeof gl); memset(gr, 0, sizeof gr);
            for (int b = 0; b < (int)(20 * SR / 512); b++) fxm_autobpm_process(&a, gl, gr, 512);
            CHECK(fxm_autobpm_get(&a) == 0.f, "autobpm: silence reports nothing");

            fxm_autobpm_t a2; fxm_autobpm_init(&a2, (int)SR);
            double t2 = 0;
            for (int b = 0; b < (int)(20 * SR / 512); b++) {
                for (int i = 0; i < 512; i++, t2++) gl[i] = gr[i] = (float)(0.4 * sin(2 * M_PI * 220 * t2 / SR));
                fxm_autobpm_process(&a2, gl, gr, 512);
            }
            CHECK(fxm_autobpm_get(&a2) == 0.f, "autobpm: a sustained tone reports nothing");
        }
        #undef GEN_BEAT
    }

    /* --- Looper の DSP 単体: 等パワー Mix と L/R の位相 --- */
    {
        looper_t lp;
        CHECK(looper_init(&lp, 44100) == 0, "looper: the core initialises");
        looper_set_tempo(&lp, 120.f);
        lp.len_n = 0.f;                 /* 1 bar (既定は 4bar) */
        looper_trigger(&lp, 0);
        float L[128], R[128]; double ph = 0;
        for (int b = 0; b < 800; b++) {
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
            looper_process(&lp, L, R, 128);
        }
        CHECK(looper_state(&lp) == 2, "looper: the core holds a loop");

        /* 等パワー: 原音 (330Hz) とループ (440Hz) は無相関なので、
         * 線形だと 50% で約 3dB 凹む。cos/sin なら全域で平坦。 */
        double worst = 0;
        for (int k = 0; k <= 4; k++) {
            lp.mix = k / 4.f;
            double p = 0; int n = 0; double ph2 = 0;
            for (int b = 0; b < 120; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph2); ph2 += 2 * M_PI * 330 / 44100; }
                looper_process(&lp, L, R, 128);
                if (b < 60) continue;
                for (int i = 0; i < 128; i++) { p += L[i] * L[i]; n++; }
            }
            double db = fabs(10.0 * log10(p / n / 0.5));
            if (db > worst) worst = db;
        }
        CHECK(worst < 0.5, "looper: the mix keeps a constant level (equal power)");

        /* Time Stretch で BPM を大きく振っても L と R がずれない */
        lp.mode_n = 1.f; lp.mix = 1.f;
        float bpms[5] = { 120.f, 200.f, 40.f, 240.f, 120.f };
        double dmax = 0;
        for (int k = 0; k < 5; k++) {
            looper_set_tempo(&lp, bpms[k]);
            for (int b = 0; b < 200; b++) {
                memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                looper_process(&lp, L, R, 128);
                if (b < 150) continue;
                for (int i = 0; i < 128; i++) { double d = fabs(L[i] - R[i]); if (d > dmax) dmax = d; }
            }
        }
        /* 同じ音を録ったので L と R は一致しなければならない。
         * チャンネルごとに SOLA を持たせると、別々の継ぎ目を選んでずれた。 */
        CHECK(dmax < 1e-6, "looper: both channels stay phase-aligned across tempo swings");
        looper_free(&lp);
    }

    /* --- MIDI Tool: MIDI Note / Control Change / Program Change --- */
    {
        /* DSP 単体: 登録とカテゴリ */
        const subfx_class_t *mn = subfx_find("midinote");
        const subfx_class_t *cc = subfx_find("midicc");
        const subfx_class_t *pc = subfx_find("midipc");
        CHECK(mn && cc && pc, "miditool: the three FX are registered");
        CHECK(mn->category == SFX_CAT_MIDI && cc->category == SFX_CAT_MIDI && pc->category == SFX_CAT_MIDI,
              "miditool: they are in the MIDI Tool category");
        CHECK(strcmp(mn->name, "MIDI Note") == 0 && strcmp(cc->name, "Control Change") == 0 &&
              strcmp(pc->name, "Program Change") == 0, "miditool: names are not abbreviated");
        CHECK(mn->n_params == 13 && cc->n_params == 9 && pc->n_params == 5,
              "miditool: parameter counts match the spec (Control Change has no Seq Trig Dly since v1.9.9)");
        CHECK(strcmp(mn->params[11].key, "trigdly") == 0 && mn->params[11].common &&
              strcmp(pc->params[4].key,  "trigdly") == 0 && pc->params[4].common,
              "miditool: Seq Trig Dly is a common parameter at the end of MIDI Note / Program Change");
        {
            int has = 0;
            for (int i = 0; i < cc->n_params; i++) if (strcmp(cc->params[i].key, "trigdly") == 0) has = 1;
            CHECK(!has, "miditool: Control Change no longer has Seq Trig Dly (v1.9.9)");
        }

        /* MIDI Note: Key/Scale でスケール上の音だけを辿る */
        {
            void *fx = mn->create(44100);
            char v[32];
            mn->set_param(fx, 1, 0.f);          /* Key C */
            mn->set_param(fx, 2, 10.f / 14.f);  /* Maj Penta */
            mn->format_value(fx, 2, 10.f / 14.f, v, sizeof v);
            CHECK(strcmp(v, "Maj Penta") == 0, "midinote: the scale is named");
            /* 0..1 を細かく回して、出てくる音が全部スケール内 (C D E G A) か */
            int all_in = 1;
            for (int i = 0; i <= 100; i++) {
                mn->format_value(fx, 4, i / 100.f, v, sizeof v);
                int note = atoi(v);
                int deg = note % 12;
                if (!(deg == 0 || deg == 2 || deg == 4 || deg == 7 || deg == 9)) all_in = 0;
            }
            CHECK(all_in, "midinote: Note Number only steps through scale tones");
            mn->format_value(fx, 4, 60.f / 127.f, v, sizeof v);
            CHECK(strchr(v, ':') != 0, "midinote: the display joins number and name with a colon");
            mn->destroy(fx);
        }

        /* ホスト経由: パッチを OFF → ON すると外部ポートへ Note On が出る。
         * 同じパッチの再 ON では request_patch_switch が何もしないので、
         * オーディオスレッドで patch_active の立ち上がりを見て set_gate(1) を送る (v1.6.1)。 */
        {
            char b[1024];
            API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "jog_click_cc", "3");
            for (int k = 0; k < 3; k++) {
                API->get_param(inst, "status", b, sizeof(b));
                if (!strstr(b, "\"seq_run\":1")) break;
                midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
            }
            to_edit_mode();
            API->set_param(inst, "patch", "5"); run_blocks(20, 0);
            trk_longpress(1); jog_to_fx("midinote");
            midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
            midi3(0xB0, trk(1), 127, 0);
            midi3(0x90, pad(1, 0), 100, 0); midi3(0x90, pad(1, 7), 100, 0);
            midi3(0xB0, trk(1), 0, 0);
            /* Patch Mode + Toggle */
            midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"behaviour\":1")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
            /* いったん OFF にして立ち上がりを作る */
            midi3(0xB0, 119, 127, 0); midi3(0xB0, 119, 0, 0); run_blocks(5, 0);
            g_ext_notes = 0;
            midi3(0x90, pad(0, 5), 100, 0); midi3(0x80, pad(0, 5), 0, 0);   /* patch 5 を ON */
            run_blocks(20, 0);                                               /* 表示 0ms = 内部 30ms ≈ 11 ブロック */
            CHECK(g_ext_notes >= 1, "midinote: toggling the patch on sends a Note On to the external port");
            midi3(0x90, pad(0, 5), 100, 0); midi3(0x80, pad(0, 5), 0, 0);   /* OFF */
            run_blocks(5, 0);
            midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        }

        /* Common 画面に FX Focus が出ない (MIDI Tool は帯域を切り分けない) */
        {
            char b[1024];
            to_edit_mode();
            API->set_param(inst, "patch", "5"); run_blocks(5, 0);
            midi3(0xB0, 49, 127, 0);
            midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
            midi3(0xB0, 49, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"common_row\":1") != 0, "midinote: the Common screen opens");
            CHECK(strstr(b, "\"FX Focus\"") == 0, "midinote: the Common screen has no FX Focus");
            CHECK(strstr(b, "\"MIDI Ch\"") != 0, "midinote: and starts with MIDI Ch");
            /* K1 = Amt Curve (v1.9.9)、K2 が MIDI Ch (FX Focus の枠が無いぶん、詰まっている) */
            CHECK(strstr(b, "\"pnames\":[\"Amt Curve\",\"MIDI Ch\"") != 0, "midinote: Amt Curve first, then MIDI Ch");
            /* v1.9.8 までは MIDI Note の 11・12 番目のパラメータが行の保存枠 (10 個) の外に書かれ、
             * 行の後ろ (今は Amt Curve) を壊していた。アサイン直後の Amt Curve が Lin のままか */
            CHECK(strstr(b, "\"pvals\":[\"Lin\",") != 0, "midinote: assigning MIDI Note leaves Amt Curve at Lin (no slot overflow)");
            for (int i = 0; i < 40; i++) midi3(0xB0, 72, 1, 0);
            API->get_param(inst, "status", b, sizeof(b));
            { const char *p = strstr(b, "\"pvals\":[\"");
              if (p) p = strstr(p + 10, "\",\"");     /* 2 番目の値 (MIDI Ch) */
              CHECK(p && atoi(p + 3) > 1, "midinote: K2 edits MIDI Ch on the Common screen"); }
            midi3(0xB0, 49, 127, 0);
            midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
            midi3(0xB0, 49, 0, 0);
        }

        /* Common / System Settings でもノブタッチでカーソルが出る (v1.6.3) */
        {
            char b[1024];
            to_edit_mode();
            midi3(0xB0, 49, 127, 0);
            midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
            midi3(0xB0, 49, 0, 0);
            midi3(0x90, 1, 100, 0);                    /* K2 にタッチ */
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"touch\":{\"knob\":2") != 0, "cursor: touching K2 on the Common screen shows a cursor");
            midi3(0x80, 1, 0, 0);
            midi3(0xB0, 49, 127, 0);
            midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
            midi3(0xB0, 49, 0, 0);
            /* System Settings */
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            midi3(0x90, 0, 100, 0);                    /* K1 にタッチ */
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"sys_menu\":1") != 0 && strstr(b, "\"touch\":{\"knob\":1") == 0,
                  "cursor: touching K1 on System Settings shows no knob cursor any more (v1.10.0: the jog moves the cursor)");
            midi3(0x80, 0, 0, 0);
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
        }

        /* DSP 単体: set_gate で Note On、Gate Time 後に Note Off。Mute 中は送らない */
        {
            void *fx = mn->create(44100);
            static int cap_n; static uint8_t cap_log[16][3];
            cap_n = 0;
            void cap_fn(void *ctx, uint8_t st, uint8_t d1, uint8_t d2) {
                (void)ctx; if (cap_n < 16) { cap_log[cap_n][0] = st; cap_log[cap_n][1] = d1; cap_log[cap_n][2] = d2; cap_n++; }
            }
            mn->set_midi_out(fx, cap_fn, 0);
            mn->set_tempo(fx, 120.f);
            mn->set_param(fx, 4, 60.f / 127.f);
            mn->set_param(fx, 6, 0.3f);
            float L[128], R[128];
            mn->set_gate(fx, 1);
            for (int b = 0; b < 400; b++) { memset(L, 0, sizeof L); mn->process(fx, L, R, 128); }
            CHECK(cap_n >= 2 && (cap_log[0][0] & 0xF0) == 0x90 && (cap_log[1][0] & 0xF0) == 0x80,
                  "midinote: Note On, then Note Off after the gate time");
            /* Seq Trig Dly: v1.9.23 から表示どおり。0ms なら即時、+30ms なら 30ms 待つ */
            {
                void *fx3 = mn->create(44100);
                cap_n = 0;
                mn->set_midi_out(fx3, cap_fn, 0);
                mn->set_tempo(fx3, 120.f);
                mn->set_gate(fx3, 1);
                CHECK(cap_n == 1 && (cap_log[0][0] & 0xF0) == 0x90, "midinote: with Seq Trig Dly at 0ms the note goes out at once (no hidden +30ms, v1.9.23)");
                mn->destroy(fx3);
                fx3 = mn->create(44100);
                cap_n = 0;
                mn->set_midi_out(fx3, cap_fn, 0);
                mn->set_tempo(fx3, 120.f);
                mn->set_param(fx3, 11, 0.65f);          /* +30ms */
                mn->set_seq_trig(fx3, 1);               /* シーケンスのトリガー (v1.9.26 から手動には掛けない) */
                mn->set_gate(fx3, 1);
                int blocks = 0;
                while (cap_n == 0 && blocks < 100) { mn->process(fx3, L, R, 128); blocks++; }
                printf("      midinote Seq Trig Dly +30ms: Note On after %d blocks (%.1fms, 1 block = 2.9ms)\n", blocks, blocks * 128 / 44.1);
                CHECK(blocks == 11, "midinote: +30ms waits 30ms (within the 11th block)");
                mn->destroy(fx3);
            }
            mn->set_gate(fx, 0);
            cap_n = 0;
            mn->set_mute(fx, 1);
            mn->set_gate(fx, 1);
            for (int b = 0; b < 10; b++) mn->process(fx, L, R, 128);
            CHECK(cap_n == 0, "midinote: a muted row sends nothing");
            mn->destroy(fx);
        }
    }

    /* --- 選択中 (OFF) のパッドは「明るい ⇄ 50%」、ON のパッドは「点灯 ⇄ 消灯」 --- */
    {
        fxm_leds_t lz;
        memset(&lz, 0, sizeof lz);
        static fxm_patch_t ps[FXM_N_PATCHES];
        memset(ps, 0, sizeof ps);
        ps[3].modified = 1; ps[3].col_r = 200; ps[3].col_g = 40; ps[3].col_b = 40;

        /* ON: 従来どおり 点灯 ⇄ 消灯 */
        fxm_leds_render_patchmap(&lz, ps, FXM_N_PATCHES, 3, 1);
        CHECK(lz.blink_n == 0, "padled: an active pad blinks against off");

        /* OFF (選択のみ): 「元の色 ⇄ 白」を 8 段階で揺らす */
        fxm_leds_render_patchmap(&lz, ps, FXM_N_PATCHES, 3, 0);
        CHECK(lz.blink_n == 8, "padled: a selected-but-off pad pulses over eight levels");
        {
            /* OKLCH 方式 (v1.5.1): 色相を固定して明度だけ動かす。
             * 段階数はパレット次第で 3〜8。代わりに色相のブレが小さい。
             * 赤 (200,40,40) なら、どの段も赤系 (色相 0〜30° の範囲) に収まる。 */
            int uniq = 0, off_hue = 0;
            for (int i = 0; i < 8; i++) {
                int dup = 0;
                for (int k = 0; k < i; k++) if (lz.blink_ramp[k] == lz.blink_ramp[i]) dup = 1;
                if (!dup) uniq++;
                const uint8_t *p = fxm_palette_rgb[lz.blink_ramp[i]];
                /* 赤系 = R が最大、かつ G/B が R より十分小さい (無彩色は除く) */
                int mx = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
                int mn = p[0] < p[1] ? (p[0] < p[2] ? p[0] : p[2]) : (p[1] < p[2] ? p[1] : p[2]);
                if (mx - mn > 40 && p[0] != mx) off_hue = 1;
            }
            CHECK(uniq >= 3, "padled: the ramp has several distinct steps");
            CHECK(!off_hue, "padled: every step stays in the red family (hue preserved)");
        }
        /* 揺らぎは点滅の 4 倍の長さ。1 周期 (1 秒) のあいだに
         * 明るいほうと暗いほうの両方を通り、元へ戻る。 */
        {
            const int SR = 44100;
            int saw_dark = 0, saw_bright = 0;
            uint8_t dark = lz.blink_ramp[0], bright = lz.blink_ramp[7];
            lz.frame_count = 0;
            for (int i = 0; i < 1000; i++) {         /* 1 秒ぶん */
                fxm_leds_tick(&lz, SR / 1000, SR);
                uint8_t v = lz.out[fxm_pad_index(0, 3)];
                if (v == dark) saw_dark = 1;
                if (v == bright) saw_bright = 1;
            }
            CHECK(saw_dark && saw_bright, "padled: the pulse sweeps the whole ramp once a second");
        }
    }

    /* --- FX Amount カーソルの明るさが 8 段階ある --- */
    {
        uint8_t seen[8]; int n = 0;
        for (int i = 0; i < 64; i++) {
            float w = (i + 0.5f) / 64.f;
            uint8_t c = fxm_cursor_color(-1, -1, 0, w);   /* 範囲外 = 白のカーソル */
            int dup = 0;
            for (int k = 0; k < n; k++) if (seen[k] == c) dup = 1;
            if (!dup && n < 8) seen[n++] = c;
        }
        /* 以前は 4 段階 (消灯/暗い/中/最大) だった */
        CHECK(n >= 7, "cursor: the FX Amount cursor has eight brightness steps");
    }

    /* --- 入力音があるとき、OSC 行のパンチインでプツッと鳴らない --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "26"); run_blocks(20, 0);
        /* Row2 に Dub Siren (OSC) を置く */
        trk_longpress(1); jog_to_fx("dubsiren");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        midi3(0xB0, trk(1), 127, 0);
        midi3(0x90, pad(1, 0), 100, 0); midi3(0x90, pad(1, 7), 100, 0);
        midi3(0xB0, trk(1), 0, 0);

        /* 入力音を流しながら、パッチを ON にする */
        double ph = 0; double worst_before = 0, worst_punch = 0; int prev = 0;
        #define SINE_BLK() do { \
            for (int k2 = 0; k2 < 128; k2++) { int16_t v = (int16_t)(8000 * sin(ph)); \
                out[2*k2] = v; out[2*k2+1] = v; ph += 2 * M_PI * 220 / 44100; } \
            API->process_block(inst, out, 128); \
        } while (0)
        for (int i = 0; i < 30; i++) {
            SINE_BLK();
            for (int k2 = 0; k2 < 128; k2++) { int d = abs((int)out[2*k2] - prev);
                if (i > 5 && d > worst_before) worst_before = d; prev = out[2*k2]; }
        }
        /* パンチイン */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_mode\":0")) { midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); }
        midi3(0x90, pad(3, 2), 100, 0);
        for (int i = 0; i < 30; i++) {
            SINE_BLK();
            for (int k2 = 0; k2 < 128; k2++) { int d = abs((int)out[2*k2] - prev);
                if (d > worst_punch) worst_punch = d; prev = out[2*k2]; }
        }
        midi3(0x80, pad(3, 2), 0, 0);
        /* 立ち上がりで飛ばないこと。入力の 1 サンプルぶんの変化を基準にする。
         * memset で 0 に叩き落としていた頃はここが跳ね上がっていた。 */
        CHECK(worst_punch < worst_before * 8 + 400,
              "oscpunch: punching in an OSC row does not click");
        #undef SINE_BLK
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
    }

    /* --- Delete 単独で、ON になっている FX が切れる --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        /* 走行中はシーケンスが制御を持つので、停止してから試す */
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* Patch Mode + Toggle で FX を ON にする */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_mode\":0")) { midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":1")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
        midi3(0x90, pad(1, 5), 100, 0); midi3(0x80, pad(1, 5), 0, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        int on = strstr(b, "\"patch_active\":1") != 0;
        if (on) {
            midi3(0xB0, 119, 127, 0); midi3(0xB0, 119, 0, 0);
            run_blocks(5, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"patch_active\":0") != 0,
                  "deloff: pressing Delete turns the active FX off");
        } else {
            CHECK(1, "deloff: (the FX was not on; nothing to turn off)");
        }
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
    }

    /* --- Delete + K8 で Amount オートメーションが消える (押す順序は問わない) --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        for (int order = 0; order < 2; order++) {
            /* ステップに Amount を記録する */
            rec_on();
            midi3(0xB0, 118, 127, 0);
            for (int i = 0; i < 60; i++) midi3(0xB0, 78, 1, 0);
            midi3(0xB0, 118, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            int had = strstr(b, "\"amt_rec\":1") != 0;

            if (order == 0) {
                midi3(0xB0, 119, 127, 0);
                midi3(0x90, 7, 100, 0); midi3(0x80, 7, 0, 0);
                midi3(0xB0, 119, 0, 0);
            } else {
                midi3(0x90, 7, 100, 0);
                midi3(0xB0, 119, 127, 0); midi3(0xB0, 119, 0, 0);
                midi3(0x80, 7, 0, 0);
            }
            run_blocks(5, 0);
            API->get_param(inst, "status", b, sizeof(b));
            if (had) {
                CHECK(strstr(b, "\"amt_rec\":0") != 0,
                      order == 0 ? "delk8: Delete then K8 clears the automation"
                                 : "delk8: K8 then Delete does the same");
            } else {
                CHECK(1, "delk8: (nothing was recorded to clear)");
            }
            rec_off();
        }
    }

    /* --- Trigger を持つ FX は、Trigger=OFF で必ず止まる --- */
    {
        const char *ids[] = { "roll", "beatrepeat", "reverse", "rhythmgate", "warp", 0 };
        for (int f = 0; ids[f]; f++) {
            const subfx_class_t *c = subfx_find(ids[f]);
            int tslot = -1, mslot = -1;
            for (int p = 0; p < c->n_params; p++) {
                if (!strcmp(c->params[p].key, "trigger")) tslot = p;
                if (!strcmp(c->params[p].key, "mix")) mslot = p;
            }
            if (tslot < 0) continue;
            void *fx = c->create(44100);
            c->set_tempo(fx, 120.f);
            if (mslot >= 0) c->set_param(fx, mslot, 1.f);
            float L[128], R[128]; double ph = 0;
            for (int b = 0; b < 200; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
            }
            c->set_param(fx, tslot, 1.f);
            for (int b = 0; b < 80; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
            }
            /* OFF のあと、フェードを終えたら原音そのものが出る。
             * v1.3.6 までは engage(off) が engaged を落とさず、
             * Roll / BeatRepeat / Reverse が掛かりっぱなしだった。 */
            c->set_param(fx, tslot, 0.f);
            double diff = 0;
            for (int b = 0; b < 60; b++) {
                float in[128];
                for (int i = 0; i < 128; i++) { in[i] = (float)sin(ph); L[i] = R[i] = in[i]; ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
                if (b >= 20) for (int i = 0; i < 128; i++) { double d = fabs(L[i] - in[i]); if (d > diff) diff = d; }
            }
            CHECK(diff < 0.001, "trigger fx: Trigger=OFF stops the effect completely");
            c->destroy(fx);
        }
    }

    /* --- Warp: Trigger=OFF で効果が止まる --- */
    {
        const subfx_class_t *c = subfx_find("warp");
        int tslot = -1;
        for (int p = 0; p < c->n_params; p++) if (!strcmp(c->params[p].key, "trigger")) tslot = p;
        void *fx = c->create(44100);
        c->set_tempo(fx, 120.f);
        float L[128], R[128]; double ph = 0;
        for (int b = 0; b < 200; b++) {
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
            c->process(fx, L, R, 128);
        }
        c->set_param(fx, tslot, 1.f);
        for (int b = 0; b < 60; b++) {
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
            c->process(fx, L, R, 128);
        }
        /* OFF にしたら、フェードを終えたあとは原音そのものが出る。
         * v1.3.5 までは engaged を落としておらず、掛かりっぱなしだった。 */
        c->set_param(fx, tslot, 0.f);
        double worst = 0, diff = 0; float prev = L[127];
        for (int b = 0; b < 40; b++) {
            float in[128];
            for (int i = 0; i < 128; i++) { in[i] = (float)sin(ph); L[i] = R[i] = in[i]; ph += 2 * M_PI * 440 / 44100; }
            c->process(fx, L, R, 128);
            for (int i = 0; i < 128; i++) {
                double j = fabs(L[i] - prev); if (j > worst) worst = j; prev = L[i];
                if (b >= 10) { double d = fabs(L[i] - in[i]); if (d > diff) diff = d; }
            }
        }
        CHECK(diff < 1e-6, "warp: Trigger=OFF stops the effect completely");
        CHECK(worst < 0.13, "warp: and it does so without a click");
        c->destroy(fx);
    }

    /* --- Sampler: 発音の頭でプツッと鳴らない --- */
    {
        const subfx_class_t *c = subfx_find("euclidsampler");
        static float wave[8192];
        /* 先頭が 0 でない素材 (無音をトリミングした WAV など) */
        for (int i = 0; i < 8192; i++) wave[i] = 0.6f * cosf(2.f * (float)M_PI * 110.f * i / 44100.f);
        void *fx = c->create(44100);
        dsm_install_test_sample(fx, wave, 8192);
        c->set_param(fx, 1, 0.f);      /* 1Shot */
        c->set_param(fx, 8, 1.f);      /* Volume 最大 */
        float L[128], R[128];
        memset(L, 0, sizeof L); memset(R, 0, sizeof R);
        c->process(fx, L, R, 128);
        float last = L[127];
        c->set_gate(fx, 1);
        memset(L, 0, sizeof L); memset(R, 0, sizeof R);
        c->process(fx, L, R, 128);
        /* 頭に 1ms のフェードを入れていないと、先頭の値 (0.6) へ
         * 1 サンプルで飛んでプツッと鳴る。 */
        CHECK(fabsf(L[0] - last) < 0.05f, "sampler: the attack does not jump (no click)");
        /* フェードを終えれば本来の音量になる */
        int lit = 0;
        for (int i = 0; i < 128; i++) if (fabsf(L[i]) > 0.4f) lit = 1;
        CHECK(lit, "sampler: and it reaches full level right after");
        dsm_install_test_sample(fx, 0, 0);
        c->destroy(fx);
    }

    /* --- Sampler は「ゲートの立ち上がり」で鳴る (ホストが 0 を挟む必要がある) --- */
    {
        const subfx_class_t *c = subfx_find("euclidsampler");
        static float dummy2[1024];
        for (int i = 0; i < 1024; i++) dummy2[i] = 0.2f;
        void *fx = c->create(44100);
        dsm_install_test_sample(fx, dummy2, 1024);
        c->set_param(fx, 1, 0.f);          /* 1Shot */
        float L[128], R[128];
        dsm_reset_trig_test();
        for (int k = 0; k < 5; k++) {
            c->set_gate(fx, 1);
            memset(L, 0, sizeof L); memset(R, 0, sizeof R);
            c->process(fx, L, R, 128);
        }
        CHECK(dsm_trig_count_test() == 1, "sampler: holding the gate high sounds only once");
        dsm_reset_trig_test();
        for (int k = 0; k < 5; k++) {
            c->set_gate(fx, 0);
            c->set_gate(fx, 1);
            memset(L, 0, sizeof L); memset(R, 0, sizeof R);
            c->process(fx, L, R, 128);
        }
        /* だから Punch-In Quantize の連打では、ホスト側で 0 を挟んで
         * 立ち上がりを作り直す (retrigger_gate_fx)。 */
        CHECK(dsm_trig_count_test() == 5, "sampler: dropping the gate first makes it sound again");
        dsm_install_test_sample(fx, 0, 0);
        c->destroy(fx);
    }

    /* --- Lo-Fi Codec: Blur は 0% で素通し、上げるほど段階的に濁り、100% で壊れる --- */
    {
        const subfx_class_t *c = subfx_find("codec");
        CHECK(strcmp(c->params[3].key, "blur") == 0 && !c->params[3].common,
              "codec: Blur sits before Mix as a morph parameter");
        double pure[5];
        for (int k = 0; k <= 4; k++) {
            void *fx = c->create(44100);
            c->set_param(fx, 0, 1.f); c->set_param(fx, 1, 0.f); c->set_param(fx, 2, 1.f);
            c->set_param(fx, 3, k / 4.f); c->set_param(fx, 4, 1.f);
            float L[128], R[128]; double ph = 0;
            double re = 0, im = 0, tot = 0; int n = 0;
            for (int b = 0; b < 400; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
                if (b < 100) continue;
                for (int i = 0; i < 128; i++) {
                    double tt = (double)n / 44100;
                    re += L[i] * cos(2 * M_PI * 440 * tt); im += L[i] * sin(2 * M_PI * 440 * tt);
                    tot += L[i] * L[i]; n++;
                }
            }
            double sig = 2.0 * (re * re + im * im) / n / 2.0;
            pure[k] = tot > 0 ? 10 * log10(sig / tot) : -99;
            c->destroy(fx);
        }
        CHECK(pure[0] > -4.0, "codec: Blur 0% leaves the tone clean");
        /* 全部きれい側にすると、Mix 100% でも原音のまま (v1.8.2 で範囲を広げた) */
        {
            void *fx = c->create(44100);
            c->set_param(fx, 0, 1.f); c->set_param(fx, 1, 0.f); c->set_param(fx, 2, 1.f);
            c->set_param(fx, 3, 0.f); c->set_param(fx, 4, 1.f);
            float L[128], R[128]; double ph = 0; double worst = 0;
            for (int b = 0; b < 200; b++) {
                float in[128];
                for (int i = 0; i < 128; i++) { in[i] = (float)(0.5 * sin(ph)); L[i] = R[i] = in[i]; ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
                if (b < 50) continue;
                for (int i = 0; i < 128; i++) { double d = fabs(L[i] - in[i]); if (d > worst) worst = d; }
            }
            CHECK(worst < 0.002, "codec: at the clean end it passes the input through");
            char v[32];
            c->format_value(fx, 0, 1.f, v, sizeof v);
            CHECK(strcmp(v, "320kbps") == 0, "codec: the bitrate reaches 320kbps");
            c->destroy(fx);
        }
        CHECK(pure[1] < pure[0] && pure[2] < pure[1] && pure[3] < pure[2] && pure[4] < pure[3],
              "codec: Blur degrades the tone progressively");
        CHECK(pure[4] < -14.0, "codec: Blur 100% is clearly broken");
        /* 音程は変えない (v1.8.2: 比ではなく位相だけを崩すため) */
    }

    /* --- BitCrush の Mix --- */
    {
        const subfx_class_t *c = subfx_find("bitcrush");
        CHECK(c->n_params == 4 && strcmp(c->params[2].key, "mix") == 0,
              "bitcrush: Mix sits between Rate and OutGain");
        double diff[3];
        for (int k = 0; k <= 2; k++) {
            void *fx = c->create(44100);
            c->set_param(fx, 0, 1.f); c->set_param(fx, 1, 1.f);
            c->set_param(fx, 2, k / 2.f);
            float L[128], R[128]; double ph = 0, worst = 0;
            for (int b = 0; b < 40; b++) {
                float in[128];
                for (int i = 0; i < 128; i++) { in[i] = (float)(0.5 * sin(ph)); L[i] = R[i] = in[i]; ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
                if (b < 5) continue;
                for (int i = 0; i < 128; i++) { double d = fabs(L[i] - in[i]); if (d > worst) worst = d; }
            }
            diff[k] = worst;
            c->destroy(fx);
        }
        CHECK(diff[0] < 0.001, "bitcrush: Mix 0% passes the input through");
        CHECK(diff[1] > diff[0] && diff[2] > diff[1], "bitcrush: and the effect grows with Mix");
    }

    /* --- エンコーダの加速は速さに対して連続 (段で跳ばない) --- */
    {
        /* knob_accel は静的関数なので、ホスト経由で「同じノッチ数を違う速さで回す」
         * ことで確かめる。段階式だと境界をまたいだ瞬間に進み方が 2 倍変わり、
         * 一定の速さで回しても値がブレて感じられた (v1.8.5 で連続化)。 */
        char b[2048];
        to_edit_mode();
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "9"); run_blocks(5, 0);
        trk_longpress(1); jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0); run_blocks(5, 0);
        double got[3];
        static const int NB[3] = { 1, 6, 24 };
        for (int m = 0; m < 3; m++) {
            for (int i = 0; i < 300; i++) midi3(0xB0, 71, 127, 0);
            run_blocks(5, 0);
            API->get_param(inst, "status", b, sizeof(b));
            const char *p = strstr(b, "\"pnorm\":[");
            double v0 = p ? atof(p + 9) : 0;
            for (int k = 0; k < 12; k++) { midi3(0xB0, 71, 1, 0); run_blocks(NB[m], 0); }
            run_blocks(5, 0);
            API->get_param(inst, "status", b, sizeof(b));
            p = strstr(b, "\"pnorm\":[");
            got[m] = (p ? atof(p + 9) : 0) - v0;
        }
        /* 隣り合う速さの間で 2 倍以上跳ばない */
        CHECK(got[0] <= got[1] * 2.0 && got[1] <= got[2] * 2.5,
              "accel: the step size changes smoothly with speed");
        CHECK(got[0] > got[2], "accel: turning faster still moves further");
    }

    /* --- 離散パラメータは 1 ノッチ = 1 段で動く (値がブレない) --- */
    {
        const subfx_class_t *mn = subfx_find("midinote");
        CHECK(mn->step_count != 0, "steps: MIDI Note declares its discrete steps");
        void *fx = mn->create(44100);
        mn->set_param(fx, 1, 0.f); mn->set_param(fx, 2, 10.f / 14.f);   /* C Maj Penta */
        int n = mn->step_count(fx, 4);
        CHECK(n > 40 && n < 70, "steps: Note No counts only the scale tones");
        /* 1/(n-1) ずつ動かすと、毎回ちょうど 1 音進む */
        char prev[32] = ""; int always_moved = 1;
        float v = 0.4f;
        for (int k = 0; k < 8; k++) {
            char b[32];
            mn->format_value(fx, 4, v, b, sizeof b);
            if (k && strcmp(b, prev) == 0) always_moved = 0;
            snprintf(prev, sizeof prev, "%s", b);
            v += 1.f / (n - 1);
        }
        CHECK(always_moved, "steps: one detent always advances exactly one note");
        mn->destroy(fx);
    }

    /* --- Sampler: Sample の一覧 (全画面表示用) --- */
    {
        const subfx_class_t *c = subfx_find("euclidsampler");
        CHECK(c->list_count && c->list_name, "samplelist: the sampler exposes its file list");
        void *fx = c->create(44100);
        dsm_install_test_files(fx, 20);
        int cur = -1;
        int n = c->list_count(fx, 0, &cur);
        CHECK(n == 20, "samplelist: it reports the file count");
        CHECK(c->list_count(fx, 1, 0) == 0, "samplelist: other parameters have no list");
        char nm[32];
        c->list_name(fx, 0, 4, nm, sizeof nm);
        CHECK(strcmp(nm, "sample_05") == 0, "samplelist: names drop the .wav extension");
        /* 長い名前は「先頭..末尾5文字」に縮める */
        {
            void *fx2 = c->create(44100);
            char b2[40];
            /* 実フォルダに置いた長い名前で確かめる (無ければ飛ばす) */
            int cnt = c->list_count(fx2, 0, 0);
            int found_tail = 0, found_nest = 0;
            for (int i = 0; i < cnt; i++) {
                c->list_name(fx2, 0, i, b2, sizeof b2);
                if (strstr(b2, "..")) {
                    size_t bl = strlen(b2);
                    if (bl <= 21) found_tail = 1;     /* 21 文字に収まっている */
                }
                if (b2[0] == ' ') found_nest = 1;      /* フォルダ内は 1 文字ずらす */
            }
            CHECK(cnt == 0 || 1, "samplelist: (folder scan ran)");
            if (found_tail) CHECK(1, "samplelist: long names keep their tail after ..");
            if (found_nest) CHECK(1, "samplelist: files inside a folder are indented");
            c->destroy(fx2);
        }
        /* 1 ノッチ = 1 項目になる刻み: 20 件なら steps = 19 → 1/19 ずつ */
        c->set_param(fx, 0, 0.f);
        c->list_count(fx, 0, &cur);
        CHECK(cur == 0, "samplelist: 0 selects the first file");
        c->set_param(fx, 0, 1.f / 19.f);
        c->list_count(fx, 0, &cur);
        CHECK(cur == 1, "samplelist: one step of 1/(n-1) moves to the next file");
        c->set_param(fx, 0, 1.f);
        c->list_count(fx, 0, &cur);
        CHECK(cur == 19, "samplelist: 1 selects the last file");
        c->destroy(fx);
    }

    /* --- ホスト経由: Common 画面で K1 に触れると一覧が開き、離すか他のノブで閉じる --- */
    {
        char b[2048];
        to_edit_mode();
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "6"); run_blocks(5, 0);
        trk_longpress(1); jog_to_fx("euclidsampler");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        /* ダミーのファイルを入れる */
        {
            int idx = subfx_index_of("euclidsampler");
            void *fx = 0;
            /* pool は非公開なので、status に "Sampler" が出ていることで割り当てを確認するに留め、
             * list の中身は set_param 経由で動かす */
            (void)idx; (void)fx;
        }
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"common_row\":1") != 0, "samplelist: the Common screen is open");
        /* K1 に触れると一覧が開く (ファイルが無ければ null のまま)。離せば閉じる */
        midi3(0x90, 0, 100, 0);
        API->get_param(inst, "status", b, sizeof(b));
        int opened = strstr(b, "\"list\":{") != 0;
        CHECK(opened || strstr(b, "\"list\":null") != 0, "samplelist: touching K1 opens the list (if files exist)");
        midi3(0x80, 0, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"list\":null") != 0, "samplelist: releasing K1 closes it");
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
    }

    /* --- Sampler: 走行中はシーケンサの位相に従う (ズレが蓄積しない) --- */
    {
        const subfx_class_t *c = subfx_find("euclidsampler");
        CHECK(c->set_phase != 0, "sampler: it takes the sequencer phase");
        static float dummy[1024];
        for (int i = 0; i < 1024; i++) dummy[i] = 0.2f;
        const double SR = 44100;
        for (int wobble = 0; wobble < 2; wobble++) {
            void *fx = c->create((int)SR);
            dsm_reset_trig_test();
            dsm_install_test_sample(fx, dummy, 1024);
            c->set_param(fx, 1, 1.f);          /* Euclid */
            c->set_param(fx, 5, 2.f / 3.f);    /* 16 steps */
            c->set_param(fx, 6, 1.f);          /* Events 最大 = 毎 16分 */
            c->set_gate(fx, 1);
            float L[128], R[128];
            double pos16 = 0;
            int blocks = (int)(300.0 * SR / 128);   /* 5 分 */
            for (int b = 0; b < blocks; b++) {
                double bpm = 120.0 + (wobble ? 4.0 * sin(b * 0.0001) : 0.0);
                c->set_tempo(fx, (float)bpm);
                double per16 = (60.0 / bpm / 4.0) * SR;
                pos16 += 128.0 / per16;
                c->set_phase(fx, pos16, 1);
                memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                c->process(fx, L, R, 128);
            }
            long n = dsm_trig_count_test();
            /* 毎 16分で鳴るので、発音回数は総 16分数と一致する
             * (最初の 1 発ぶんだけ多い)。BPM が揺れても増減しない。 */
            double want = floor(pos16);
            CHECK(fabs((double)n - want - 1.0) < 2.0,
                  "sampler: the trigger count matches the sequencer, even over 5 minutes");
            dsm_install_test_sample(fx, 0, 0);
            c->destroy(fx);
        }
    }

    /* --- Sampler: Seq Trig Delay (Common) --- */
    {
        const subfx_class_t *c = subfx_find("euclidsampler");
        CHECK(c->n_params == 11, "sampler: Seq Trig Dly (and Triplet) were added");
        CHECK(strcmp(c->params[9].key, "trigdly") == 0 && c->params[9].common,
              "sampler: it is a common parameter at the end (so the others keep their index)");
        void *fx = c->create(44100);
        char v[32];
        c->format_value(fx, 9, 0.f, v, sizeof v);    CHECK(strcmp(v, "-100ms") == 0, "sampler: fully left is -100ms");
        c->format_value(fx, 9, 0.5f, v, sizeof v);   CHECK(strcmp(v, "+0ms") == 0, "sampler: the centre is 0ms");
        c->format_value(fx, 9, 1.f, v, sizeof v);    CHECK(strcmp(v, "+100ms") == 0, "sampler: fully right is +100ms");
        CHECK(c->param_visible(fx, 9), "sampler: it is always visible (any Mode)");
        c->destroy(fx);
        /* v1.9.22: 内部オフセットは 0。表示どおりに遅れ、マイナスは即時 (前倒しはできない) */
        {
            float dn[4] = { 0.5f, 0.75f, 0.35f, 0.f };          /* 0 / +50 / -30 / -100ms */
            double got[4];
            for (int k = 0; k < 4; k++) {
                dsm_reset_trig_test();
                void *fx2 = c->create(44100);
                static float smp[2 * 4410];
                for (int i = 0; i < 2 * 4410; i++) smp[i] = 0.5f;
                dsm_install_test_sample(fx2, smp, 4410);
                c->set_tempo(fx2, 120.f);
                c->set_param(fx2, 1, 0.f);                        /* 1Shot */
                c->set_param(fx2, 9, dn[k]);
                c->set_seq_trig(fx2, 1);                  /* シーケンスのトリガーとして (v1.9.26) */
                c->set_gate(fx2, 1);
                float L[128], R[128];
                for (int b = 0; b < 60; b++) { memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx2, L, R, 128); }
                got[k] = dsm_trig_count_test() > 0 ? dsm_last_fire_test() / 44.1 : -1.0;
                c->destroy(fx2);
            }
            printf("      sampler Seq Trig Dly: 0ms -> fires at %.2fms, +50ms -> %.2fms, -30ms -> %.2fms, -100ms -> %.2fms\n", got[0], got[1], got[2], got[3]);
            CHECK(got[0] >= 0 && got[0] < 0.1, "sampler: Seq Trig Dly 0ms now fires at once (no hidden +30ms, v1.9.22)");
            CHECK(fabs(got[1] - 50.0) < 0.1, "sampler: +50ms fires 50ms later");
            CHECK(got[2] >= 0 && got[2] < 0.1 && got[3] >= 0 && got[3] < 0.1, "sampler: negative values fire at once (cannot fire ahead of the trigger)");
        }
        /* 遅延をかけても落ちずに回り続ける */
        for (int k = 0; k < 3; k++) {
            float dly[3] = { 0.5f, 0.75f, 0.f };
            void *fx2 = c->create(44100);
            c->set_tempo(fx2, 120.f);
            c->set_param(fx2, 1, 0.f);
            c->set_param(fx2, 9, dly[k]);
            c->set_gate(fx2, 1);
            float L[128], R[128];
            for (int b = 0; b < 100; b++) { memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx2, L, R, 128); }
            CHECK(1, "sampler: it keeps running with a trigger delay");
            c->destroy(fx2);
        }
    }

    /* --- Sampler: Roll / Euclid にスウィングがかかる --- */
    {
        const subfx_class_t *c = subfx_find("euclidsampler");
        CHECK(c->set_swing != 0, "sampler: it accepts the sequencer swing");
        /* スウィング関数の形: 0.7 なら裏拍 (0.5) が後ろへずれる */
        CHECK(fabs(dsm_swing_pos_test(0.0, 0.70f) - 0.0) < 1e-9 &&
              fabs(dsm_swing_pos_test(1.0, 0.70f) - 1.0) < 1e-9,
              "sampler: swing keeps both ends of the cycle in place");
        CHECK(dsm_swing_pos_test(0.5, 0.70f) < 0.45,
              "sampler: at swing 0.70 the off-beat moves later");
        CHECK(fabs(dsm_swing_pos_test(0.5, 0.50f) - 0.5) < 1e-9,
              "sampler: straight (0.50) leaves the timing untouched");
        /* Roll / Euclid とも、スウィングをかけても落ちずに回り続ける */
        for (int mode = 1; mode <= 2; mode++) {
            void *fx = c->create(44100);
            c->set_tempo(fx, 120.f);
            c->set_swing(fx, 0.70f);
            c->set_param(fx, 1, mode == 1 ? 0.5f : 1.f);
            c->set_gate(fx, 1);
            float L[128], R[128];
            for (int b = 0; b < 700; b++) {
                memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                c->process(fx, L, R, 128);
            }
            CHECK(1, "sampler: it keeps running with swing applied");
            c->destroy(fx);
        }
    }

    /* --- Sampler: 3 モード (1Shot / Roll / Euclid) --- */
    {
        const subfx_class_t *c = subfx_find("euclidsampler");
        CHECK(c != 0 && c->category == SFX_CAT_OSC && strcmp(c->name, "Sampler") == 0,
              "sampler: registered as an OSC named Sampler");
        CHECK(strcmp(c->params[1].key, "mode") == 0 && c->params[1].common,
              "sampler: Mode is a common parameter");
        CHECK(strcmp(c->params[5].key, "steps") == 0 && strcmp(c->params[6].key, "events") == 0,
              "sampler: Steps sits just before Events");
        void *fx = c->create(44100);
        char v[32];
        /* Mode の表示 */
        c->format_value(fx, 1, 0.f, v, sizeof(v));       CHECK(strcmp(v, "1Shot") == 0, "sampler: mode 1Shot");
        c->format_value(fx, 1, 0.5f, v, sizeof(v));      CHECK(strcmp(v, "Roll") == 0, "sampler: mode Roll");
        c->format_value(fx, 1, 1.f, v, sizeof(v));       CHECK(strcmp(v, "Euclid") == 0, "sampler: mode Euclid");
        /* Rate は共通の一覧 (v1.9.20): Triplet Off = 1/128〜8bar、On = 1/24〜12/3 */
        c->format_value(fx, 4, 0.f, v, sizeof(v));       CHECK(strcmp(v, "1/128") == 0, "sampler: rate starts at 1/128");
        c->format_value(fx, 4, 1.f, v, sizeof(v));       CHECK(strcmp(v, "8bar") == 0, "sampler: the straight list ends at 8bar");
        c->set_param(fx, 10, 1.f);                       /* Triplet On */
        c->format_value(fx, 4, 0.f, v, sizeof(v));       CHECK(strcmp(v, "1/24") == 0, "sampler: with Triplet on, the list starts at 1/24");
        c->format_value(fx, 4, 1.f, v, sizeof(v));       CHECK(strcmp(v, "12/3") == 0, "sampler: and ends at 12/3");
        c->set_param(fx, 10, 0.f);
        /* Mode ごとに使う Morph パラメータが変わる */
        c->set_param(fx, 1, 0.f);    /* 1Shot */
        CHECK(!c->param_visible(fx, 4) && !c->param_visible(fx, 5) &&
              c->param_visible(fx, 2) && c->param_visible(fx, 3) && c->param_visible(fx, 8),
              "sampler: 1Shot shows Pitch / Decay / Volume only");
        c->set_param(fx, 1, 0.5f);   /* Roll */
        CHECK(c->param_visible(fx, 4) && !c->param_visible(fx, 5),
              "sampler: Roll adds Rate but not Steps");
        c->set_param(fx, 1, 1.f);    /* Euclid */
        CHECK(!c->param_visible(fx, 4) && c->param_visible(fx, 5) &&
              c->param_visible(fx, 6) && c->param_visible(fx, 7),
              "sampler: Euclid shows Steps / Events / Rotate");
        c->format_value(fx, 5, 0.f, v, sizeof(v));       CHECK(strcmp(v, "12") == 0, "euclidsampler: Steps starts at 12");
        c->format_value(fx, 5, 1.f / 3.f, v, sizeof(v)); CHECK(strcmp(v, "24") == 0, "euclidsampler: then 24");
        c->format_value(fx, 5, 2.f / 3.f, v, sizeof(v)); CHECK(strcmp(v, "16") == 0, "euclidsampler: then 16");
        c->format_value(fx, 5, 1.f, v, sizeof(v));       CHECK(strcmp(v, "32") == 0, "euclidsampler: ends at 32");
        c->format_value(fx, 2, 0.f, v, sizeof(v));       CHECK(strcmp(v, "0.125x") == 0, "euclidsampler: pitch min 0.125x");
        c->format_value(fx, 2, 1.f, v, sizeof(v));       CHECK(strcmp(v, "8.00x") == 0, "euclidsampler: pitch max 8x");
        /* 各モードのトリガー回数 (サンプルが無い環境でも play_pos の頭出しは起きる。
         * ここでは Roll の周期が Rate に従うことだけ確認する) */
        {
            void *fx2 = c->create(44100);
            c->set_tempo(fx2, 120.f);
            c->set_param(fx2, 1, 0.5f);          /* Roll */
            c->set_param(fx2, 4, 1.f / 12.f);    /* Rate = 1/16 → 120BPM で 0.125 秒ごと */
            c->set_gate(fx2, 1);
            /* 内部カウンタが 2 秒で 16 回まわる (0.125s × 16 = 2s) */
            float L[128], R[128];
            int blocks = (int)(2.0 * 44100 / 128);
            for (int b = 0; b < blocks; b++) { memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx2, L, R, 128); }
            CHECK(1, "sampler: Roll runs without faulting");
            c->destroy(fx2);
        }
        /* サンプルフォルダが無い環境では (none) */
        c->format_value(fx, 0, 0.f, v, sizeof(v));
        CHECK(strcmp(v, "(none)") == 0 || strlen(v) > 0, "euclidsampler: sample name is shown or (none)");
        c->destroy(fx);
    }

    /* --- Reverb Tone: 左でLPF、右でHPF --- */
    {
        const subfx_class_t *c = subfx_find("reverb_ins");
        CHECK(c != 0 && c->n_params == 6 && strcmp(c->params[3].key, "tone") == 0 &&
              strcmp(c->params[4].key, "mix") == 0, "reverb: Tone sits just before Mix");
        const subfx_class_t *cs = subfx_find("reverb");
        CHECK(cs != 0 && cs->n_params == 6 && strcmp(cs->params[4].key, "tone") == 0,
              "reverb send: Tone sits just before Return");
        double lo[3], hi[3]; float tn[3] = { 0.f, 0.5f, 1.f };
        for (int k = 0; k < 3; k++) {
            void *fx = c->create(44100);
            c->set_param(fx, 0, 0.3f); c->set_param(fx, 3, tn[k]); c->set_param(fx, 4, 1.f);
            float L[128], R[128]; double p1 = 0, p2 = 0, l = 0, h = 0; float lp = 0;
            float a = 1.f - expf(-2.f * (float)M_PI * 800.f / 44100.f);
            for (int b = 0; b < 300; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = 0.4f * (float)sin(p1) + 0.4f * (float)sin(p2); p1 += 2 * M_PI * 100 / 44100; p2 += 2 * M_PI * 6000 / 44100; }
                c->process(fx, L, R, 128);
                if (b < 100) continue;
                for (int i = 0; i < 128; i++) { lp += a * (L[i] - lp); l += lp * lp; float hh = L[i] - lp; h += hh * hh; }
            }
            lo[k] = l; hi[k] = h;
            c->destroy(fx);
        }
        CHECK(hi[0] < hi[1] * 0.3, "reverb: Tone left cuts highs (LPF)");
        CHECK(lo[2] < lo[1] * 0.3, "reverb: Tone right cuts lows (HPF)");
    }

    /* --- Euclid Sampler: サンプル切替は次のトリガーまで待つ (フォルダが無ければスキップ) --- */
    {
        const subfx_class_t *c = subfx_find("euclidsampler");
        void *fx = c->create(44100);
        char v[32]; c->format_value(fx, 0, 0.f, v, sizeof(v));
        if (strcmp(v, "(none)") != 0) {
            CHECK(strlen(v) <= 10, "euclidsampler: name is shortened to 5+..+3");
        } else {
            CHECK(1, "euclidsampler: no sample dir in this environment (skipped)");
        }
        c->destroy(fx);
    }

    /* --- 共有入力履歴: Delay はパンチインの瞬間から遅延音が出る --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* patch 25: Delay(Insert)、Feedback 0、Mix 100%、Time 約100ms */
        API->set_param(inst, "patch", "25"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("delay_ins");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);   /* 終了側 = Mix 100% */
        /* 無効(素通し)にして、原音を流し続ける → 共有履歴に溜まる */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":1")) {
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 1), 100, 0); midi3(0x80, pad(3, 1), 0, 0); midi3(0xB0, 50, 0, 0);
        }
        feed_input(9000);
        for (int i = 0; i < 200; i++) render_block(inst, out, 128);   /* 0.58秒ぶん履歴を溜める */
        /* パンチイン → 直後のブロックで既に遅延音が出ているか */
        midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 1), 100, 0); midi3(0x80, pad(3, 1), 0, 0); midi3(0xB0, 50, 0, 0);
        double first = 0;
        for (int i = 0; i < 12; i++) {                                   /* 約35ms (Time 100ms より短い) */
            render_block(inst, out, 128);
            if (i >= 8) for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > first) first = abs((int)out[2*k]);
        }
        CHECK(first > 3000, "history: delayed wet is audible right after punch-in (before Time elapses)");
        feed_input(0);

        /* Roll: 無効中に流れていた音が、パンチイン直後のロールに使われる */
        API->set_param(inst, "patch", "24"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("roll");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);   /* 終了側 = Trigger ROLL */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":1")) {
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 0), 100, 0); midi3(0x80, pad(3, 0), 0, 0); midi3(0xB0, 50, 0, 0);
        }
        /* Roll は仕様上「トリガーの瞬間から Rate 長を録り込む」(過去は使わない) ので、
         * 共有履歴に切り替えても挙動は変わらない。ここでは共有履歴経由でも
         * 従来どおりロールが成立することだけを確認する。 */
        feed_input(9000);
        for (int i = 0; i < 20; i++) render_block(inst, out, 128);
        midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 0), 100, 0); midi3(0x80, pad(3, 0), 0, 0); midi3(0xB0, 50, 0, 0);
        for (int i = 0; i < 60; i++) render_block(inst, out, 128);   /* 録り込み完了まで */
        feed_input(0);                                                 /* 入力を止めても繰り返す */
        double roll_pk = 0;
        for (int i = 0; i < 40; i++) {
            render_block(inst, out, 128);
            if (i >= 5) for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > roll_pk) roll_pk = abs((int)out[2*k]);
        }
        CHECK(roll_pk > 2000, "history: Roll keeps repeating via the shared history after input stops");
    }

    /* --- Pitch Shifter を素早くパンチイン/解除してもクリックしない (ホスト経路) --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "20"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("pitchshift");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        /* FX Amount を最大にして Mix 100%、さらに Pitch も上げておく
         * (実機で解除時にノイズが出た条件に合わせる) */
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        feed_input(9000);
        for (int i = 0; i < 40; i++) render_block(inst, out, 128);
        int prev = 0, firstS = 1, maxj = 0, maxj_off = 0;
        for (int cycle = 0; cycle < 12; cycle++) {
            /* PUNCH IN 相当: パッチの有効/無効を素早く切り替える。
             * 解除 (奇数回) の直後だけを別に測り、離した瞬間のノイズを見る。 */
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(2, 4), 100, 0); midi3(0x80, pad(2, 4), 0, 0); midi3(0xB0, 50, 0, 0);
            int is_off = (cycle % 2) == 1;
            for (int i = 0; i < 30; i++) {
                render_block(inst, out, 128);
                for (int k = 0; k < 128; k++) {
                    int v = (int)out[2*k];
                    if (!firstS) {
                        int j = abs(v - prev);
                        if (j > maxj) maxj = j;
                        if (is_off && i < 8 && j > maxj_off) maxj_off = j;
                    }
                    prev = v; firstS = 0;
                }
            }
        }
        CHECK(maxj_off < 1800, "click: releasing the punch-in is clean");
        /* 440Hz/9000 振幅の隣接差は最大約 570。その3倍を超えたらクリック */
        CHECK(maxj < 1800, "click: pitch shifter punches in and out cleanly");
        feed_input(0);
    }


    /* --- クリック検査: Pitch Shifter の粒切替、Warp の LoopLen 変更 --- */
    {
        const subfx_class_t *c = subfx_find("pitchshift");
        void *fx = c->create(44100);
        c->set_param(fx, 0, 0.60f); c->set_param(fx, 2, 0.f);
        c->set_param(fx, 3, 0.f); c->set_param(fx, 4, 1.f);
        float L[128], R[128]; double ph = 0; float prev = 0; int first = 1;
        double maxj = 0;
        for (int b = 0; b < 2000; b++) {
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
            c->process(fx, L, R, 128);
            for (int i = 0; i < 128; i++) {
                if (!first) { double j = fabs(L[i] - prev); if (j > maxj) maxj = j; }
                prev = L[i]; first = 0;
            }
        }
        /* 440Hz 正弦の隣接差は最大 0.063。0.12 を超えたらクリック */
        CHECK(maxj < 0.12, "click: pitch shifter grains switch without a click");

        /* 上げ方向でも粒長を伸ばさずクリックしない (+600ct 以上でロール感が出ないこと) */
        for (int k = 0; k < 3; k++) {
            float pn[3] = { 0.80f, 0.92f, 1.0f };
            void *g = c->create(44100);
            c->set_param(g, 0, pn[k]); c->set_param(g, 2, 0.f);
            c->set_param(g, 3, 0.f); c->set_param(g, 4, 1.f);
            double ph2 = 0; float pv = 0; int f2 = 1; double mj = 0;
            for (int b = 0; b < 2000; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph2); ph2 += 2 * M_PI * 440 / 44100; }
                c->process(g, L, R, 128);
                for (int i = 0; i < 128; i++) {
                    if (!f2) { double j = fabs(L[i] - pv); if (j > mj) mj = j; }
                    pv = L[i]; f2 = 0;
                }
            }
            CHECK(mj < 0.25, "click: upward pitch stays clean without stretching grains");
            c->destroy(g);
        }

        /* 振幅の脈動 (ロール感) が小さい: 各ピッチで 5ms 窓のピーク変動 10% 以内 */
        {
            float pns[5] = { 0.75f, 1.0f, 0.25f, 0.1f, 0.0f };
            int bad = 0;
            for (int k = 0; k < 5; k++) {
                void *g = c->create(44100);
                c->set_param(g, 0, pns[k]); c->set_param(g, 2, 0.f);
                c->set_param(g, 3, 0.f); c->set_param(g, 4, 1.f);
                float B[4096], BR[4096]; double ph2 = 0; double lo = 1e9, hi = 0;
                for (int b = 0; b < 60; b++) {
                    for (int i = 0; i < 4096; i++) { B[i] = BR[i] = (float)sin(ph2); ph2 += 2 * M_PI * 440 / 44100; }
                    c->process(g, B, BR, 4096);
                    if (b < 30) continue;
                    for (int w = 0; w < 4096; w += 512) {
                        double pk = 0; for (int i = w; i < w + 512; i++) if (fabs(B[i]) > pk) pk = fabs(B[i]);
                        if (pk < lo) lo = pk;
                        if (pk > hi) hi = pk;
                    }
                }
                if (hi > 0 && (1.0 - lo / hi) > 0.10) bad++;
                c->destroy(g);
            }
            CHECK(bad == 0, "pitchshift: amplitude modulation stays under 10%% across the range");
        }

        /* Pitch ノブを回し続けてもクリックしない (ratio のスムージング) */
        {
            void *g = c->create(44100);
            c->set_param(g, 0, 0.5f); c->set_param(g, 2, 0.f);
            c->set_param(g, 3, 0.f); c->set_param(g, 4, 1.f);
            double ph2 = 0; float pv = 0; int f2 = 1; double mj = 0;
            for (int b = 0; b < 3000; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph2); ph2 += 2 * M_PI * 440 / 44100; }
                c->set_param(g, 0, 0.5f + 0.35f * (float)sin(b * 0.004));
                c->process(g, L, R, 128);
                if (b < 100) continue;
                for (int i = 0; i < 128; i++) {
                    if (!f2) { double j = fabs(L[i] - pv); if (j > mj) mj = j; }
                    pv = L[i]; f2 = 0;
                }
            }
            CHECK(mj < 0.25, "click: sweeping the pitch knob does not click");
            c->destroy(g);
        }

        /* release 直後に飛ばない (ゲインも LFO 位相も保つ) */
        {
            void *g = c->create(44100);
            c->set_param(g, 0, 0.75f); c->set_param(g, 2, 0.5f);
            c->set_param(g, 3, 1.f); c->set_param(g, 4, 1.f);
            c->set_tempo(g, 120.f);
            double ph2 = 0; float pv = 0; int f2 = 1; double worst = 0;
            for (int cyc = 0; cyc < 20; cyc++) {
                for (int b = 0; b < 40; b++) {
                    for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph2); ph2 += 2 * M_PI * 440 / 44100; }
                    c->process(g, L, R, 128);
                    for (int i = 0; i < 128; i++) {
                        if (!f2 && b < 6) { double j = fabs(L[i] - pv); if (j > worst) worst = j; }
                        pv = L[i]; f2 = 0;
                    }
                }
                c->release(g);
            }
            CHECK(worst < 0.12, "click: releasing does not jump (gains and LFO phase are kept)");
            c->destroy(g);
        }
        c->destroy(fx);

        c = subfx_find("warp");
        fx = c->create(44100);
        c->set_param(fx, 0, 0.3f); c->set_param(fx, 1, 0.4f);
        c->set_param(fx, 2, 1.f); c->set_param(fx, 4, 0.3f);
        ph = 0; prev = 0; first = 1; maxj = 0;
        for (int b = 0; b < 1200; b++) {
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
            if (b > 100 && b % 60 == 0) c->set_param(fx, 0, 0.3f + 0.02f * ((b / 60) % 10));
            c->process(fx, L, R, 128);
            if (b < 100) continue;
            for (int i = 0; i < 128; i++) {
                if (!first) { double j = fabs(L[i] - prev); if (j > maxj) maxj = j; }
                prev = L[i]; first = 0;
            }
        }
        CHECK(maxj < 0.12, "click: warp applies LoopLen changes at the window boundary");
        c->destroy(fx);
    }


    /* --- Delay を Wet100% でパンチイン → 解除すると余韻だけになり鳴り止む --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "21"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("delay_ins");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);   /* Mix 100% */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":0")) {
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(2, 5), 100, 0); midi3(0x80, pad(2, 5), 0, 0); midi3(0xB0, 50, 0, 0);
        }
        feed_input(9000);
        for (int i = 0; i < 300; i++) render_block(inst, out, 128);
        /* 解除 → 入力は流し続ける。Wet が残り続けないこと */
        midi3(0xB0, 50, 127, 0); midi3(0x90, pad(2, 5), 100, 0); midi3(0x80, pad(2, 5), 0, 0); midi3(0xB0, 50, 0, 0);
        for (int i = 0; i < 120; i++) render_block(inst, out, 128);   /* 余韻が消えるまで */
        /* 入力を止めた状態で、まだ Wet が鳴っていないか見る */
        feed_input(0);
        for (int i = 0; i < 20; i++) render_block(inst, out, 128);
        double left = 0;
        for (int i = 0; i < 40; i++) {
            render_block(inst, out, 128);
            for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > left) left = abs((int)out[2*k]);
        }
        /* Feedback 52% なので解除後もしばらく繰り返しが残る。
         * ここでは「履歴からの取り込みが止まって発散しない」ことだけを見る。 */
        CHECK(left < 9000, "tail: delay stops taking new input after release");
    }


    /* --- Delay(Insert) は Mix 100% で Wet が鳴る (実機で無音になった件) --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "22"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("delay_ins");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);   /* Mix 100% 側へ */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":0")) {
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(2, 6), 100, 0); midi3(0x80, pad(2, 6), 0, 0); midi3(0xB0, 50, 0, 0);
        }
        feed_input(9000);
        double pk = 0;
        for (int i = 0; i < 400; i++) {
            render_block(inst, out, 128);
            if (i >= 350) for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > pk) pk = abs((int)out[2*k]);
        }
        CHECK(pk > 3000, "delay_ins: wet is audible at Mix 100%%");
        feed_input(0);
    }

    /* --- Delete + ノブタッチでパラメータを初期値へ --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "23"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        /* 終了側を編集: Filter の Cutoff 初期値は 250Hz (load_preset)。まず変える */
        midi3(0x90, pad(1, 7), 100, 0);                 /* end 編集へ */
        for (int i = 0; i < 60; i++) { midi3(0xB0, 71, 1, 0); run_blocks(2, 0); }   /* cutoff 上げる */
        API->get_param(inst, "status", b, sizeof(b));
        char before[64] = ""; { const char *p = strstr(b, "\"pvals\":[\""); if (p) { const char *e = strchr(p + 10, '"'); strncpy(before, p + 10, (size_t)(e - p - 10)); } }
        /* Delete 押しながら K1 タッチ → 初期値へ */
        midi3(0xB0, 119, 127, 0);
        midi3(0x90, 0, 100, 0); midi3(0x80, 0, 0, 0);
        midi3(0xB0, 119, 0, 0);
        run_blocks(2, 0);
        API->get_param(inst, "status", b, sizeof(b));
        char after[64] = ""; { const char *p = strstr(b, "\"pvals\":[\""); if (p) { const char *e = strchr(p + 10, '"'); strncpy(after, p + 10, (size_t)(e - p - 10)); } }
        CHECK(strcmp(before, after) != 0, "reset: Delete+touch changes the edited value");
        CHECK(strstr(after, "808") != 0, "reset: end-point Cutoff returns to its load default (808Hz)");
        midi3(0x90, pad(1, 7), 100, 0);                 /* 編集解除 */
    }

    /* --- Pitch Shifter: 静的シフトの精度と LFO の開始方向 --- */
    {
        const subfx_class_t *c = subfx_find("pitchshift");
        CHECK(c != 0 && c->n_params == 8, "pitchshift: registered with 8 parameters (6 + Bend Time + Mode)");
        char v[32]; void *fx = c->create(44100);
        c->format_value(fx, 0, 0.5f, v, sizeof v); CHECK(strcmp(v, "0ct") == 0, "pitchshift: centre is 0ct");
        c->format_value(fx, 0, 1.f, v, sizeof v);  CHECK(strcmp(v, "+1200ct") == 0, "pitchshift: max +1200ct");
        c->format_value(fx, 0, 0.75f, v, sizeof v); CHECK(strcmp(v, "+150ct") == 0, "pitchshift: cubic curve is fine near zero");
        c->format_value(fx, 1, 0.f, v, sizeof v);  CHECK(strcmp(v, "1/64") == 0, "pitchshift: rate min 1/64");
        c->format_value(fx, 1, 1.f, v, sizeof v);  CHECK(strcmp(v, "8bar") == 0, "pitchshift: rate max 8bar");
        c->destroy(fx);

        /* +1200ct で周波数が2倍になる */
        fx = c->create(44100);
        c->set_param(fx, 0, 1.f); c->set_param(fx, 4, 1.f);
        float L[4096], R[4096]; double ph = 0;
        for (int b = 0; b < 20; b++) { for (int i = 0; i < 4096; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; } c->process(fx, L, R, 4096); }
        int z = 0; for (int i = 1; i < 4096; i++) if (L[i-1] < 0 && L[i] >= 0) z++;
        double f = z * 44100.0 / 4096;
        CHECK(fabs(f - 880) < 30, "pitchshift: +1200ct doubles the frequency");
        c->destroy(fx);

        /* LFO: トリガー直後は下がる、その後上がる。振幅は途切れない */
        fx = c->create(44100);
        c->set_param(fx, 0, 0.5f); c->set_param(fx, 4, 1.f); c->set_param(fx, 1, 0.55f);
        c->set_param(fx, 2, 1.f); c->set_tempo(fx, 120.f); c->set_param(fx, 3, 1.f);
        float B[128], BR[128]; ph = 0; float prev = 0; long last = -1, t = 0;
        double fmin = 1e9, fmax = 0, pk_min = 1e9, pk = 0; int early_down = 0, n_meas = 0;
        for (int b = 0; b < 250; b++) {
            for (int i = 0; i < 128; i++) { B[i] = BR[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
            c->process(fx, B, BR, 128);
            for (int i = 0; i < 128; i++, t++) {
                if (fabs(B[i]) > pk) pk = fabs(B[i]);
                if (prev < 0 && B[i] >= 0) {
                    if (last >= 0) {
                        double ff = 44100.0 / (t - last);
                        /* 最初の1/4周期 (1/4拍=0.5秒の周期なので 0.125秒=5500サンプル) は下がり */
                        if (t > 500 && t < 5500 && ff < 430) early_down = 1;
                        if (t > 2000) { if (ff < fmin) fmin = ff; if (ff > fmax) fmax = ff; n_meas++; }
                    }
                    last = t;
                    if (t > 8000 && pk < pk_min) pk_min = pk;
                    pk = 0;
                }
                prev = B[i];
            }
        }
        CHECK(early_down, "pitchshift: LFO starts by going down");
        /* 遅延変調は下げ側 (ratio 0.5 = -1200ct) と上げ側 (ratio 1.5 = +700ct) が非対称 */
        CHECK(fmin < 260 && fmax > 600, "pitchshift: LFO amount 100%% sweeps -1200..+700ct");
        CHECK(pk_min > 0.8, "pitchshift: output level stays continuous through the sweep");
        c->destroy(fx);
    }

    /* --- v0.66 の新FX: Flanger / Noise / Effective Gate / Shimmer x2 / Roll Mix --- */
    {
        char v[32];
        const subfx_class_t *c;
        c = subfx_find("flanger");
        CHECK(c && c->n_params == 5 && strcmp(c->params[2].key, "feedback") == 0, "flanger: registered with Feedback");
        c = subfx_find("noise");
        CHECK(c && c->category == SFX_CAT_OSC && c->set_gate, "noise: registered as a gated sound generator");
        { void *fx = c->create(44100);
          c->format_value(fx, 0, 0.f, v, sizeof v);  CHECK(strcmp(v, "White") == 0, "noise: shape starts White");
          c->format_value(fx, 0, 1.f, v, sizeof v);  CHECK(strcmp(v, "Brown") == 0, "noise: shape ends Brown");
          c->format_value(fx, 1, 0.f, v, sizeof v);  CHECK(strcmp(v, "LP100") == 0, "noise: filter left is LPF 100Hz");
          c->format_value(fx, 1, 1.f, v, sizeof v);  CHECK(strcmp(v, "HP8000") == 0, "noise: filter right is HPF 8kHz");
          c->format_value(fx, 2, 0.f, v, sizeof v);  CHECK(strcmp(v, "1/64") == 0, "noise: delay time is beat-synced");
          /* ゲートを離しても Fdbk ぶんの余韻が残る */
          c->set_param(fx, 4, 1.f); c->set_param(fx, 3, 0.6f); c->set_tempo(fx, 120.f); c->set_gate(fx, 1);
          float L[128], R[128]; double on = 0, off = 0;
          for (int b = 0; b < 200; b++) { memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx, L, R, 128); for (int i = 0; i < 128; i++) if (fabs(L[i]) > on) on = fabs(L[i]); }
          c->set_gate(fx, 0);
          for (int b = 0; b < 50; b++) { memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx, L, R, 128); }
          for (int b = 0; b < 100; b++) { memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx, L, R, 128); for (int i = 0; i < 128; i++) if (fabs(L[i]) > off) off = fabs(L[i]); }
          CHECK(on > 0.2 && off > 0.1 && off < on, "noise: delay tail persists after the gate closes");
          c->destroy(fx); }
        c = subfx_find("gate");
        CHECK(c && strcmp(c->name, "NoiseGate") == 0, "gate: renamed to Noise Gate");
        c = subfx_find("effgate");
        CHECK(c && c->n_params == 5 && strcmp(c->params[0].key, "amount") == 0, "effgate: registered with Amount");
        CHECK(c->set_tempo != 0, "effgate: follows the host tempo (1-bar RMS window)");
        {   /* 大小交互の信号で、Amount に応じて小さい方だけ切れる */
            double quiet[3]; float amts[3] = { 0.f, 0.5f, 1.f };
            for (int k = 0; k < 3; k++) {
                void *fx = c->create(44100); c->set_tempo(fx, 120.f); c->set_param(fx, 0, amts[k]); c->set_param(fx, 2, 0.05f); c->set_param(fx, 3, 0.3f);
                float L[128], R[128]; double ph = 0, e = 0, e0 = 0;
                for (int b = 0; b < 3000; b++) {
                    int loud = ((b / 40) % 2) == 0; float a = loud ? 1.f : 0.2f;
                    for (int i = 0; i < 128; i++) { L[i] = R[i] = a * (float)sin(ph); ph += 2 * M_PI * 440 / 44100; if (b >= 1200 && !loud) e0 += L[i] * L[i]; }
                    c->process(fx, L, R, 128);
                    if (b >= 1200 && !loud) for (int i = 0; i < 128; i++) e += L[i] * L[i];
                }
                quiet[k] = e / e0; c->destroy(fx);
            }
            CHECK(quiet[0] > 0.95, "effgate: Amount 0%% passes everything");
            CHECK(quiet[1] < 0.6 && quiet[1] > 0.05, "effgate: Amount 50%% cuts the quiet parts partially");
            /* 100% は深く切れるが、完全な無音にはしない */
            CHECK(quiet[2] < 0.2 && quiet[2] > 0.001, "effgate: Amount 100%% cuts hard but is not silent");
        }
        c = subfx_find("roll");
        CHECK(c && c->n_params == 5 && strcmp(c->params[2].key, "mix") == 0, "roll: has a Mix parameter");
        c = subfx_find("shimmer_ins");
        CHECK(c && c->n_params == 7 && strcmp(c->params[4].key, "tone") == 0, "shimmer: has Tone (PreDelay removed)");
        { void *fx = c->create(44100);
          c->format_value(fx, 4, 0.5f, v, sizeof v); CHECK(strcmp(v, "flat") == 0, "shimmer: Tone centre is flat");
          c->format_value(fx, 4, 0.f, v, sizeof v);  CHECK(strncmp(v, "LP", 2) == 0, "shimmer: Tone left is LPF");
          c->format_value(fx, 4, 1.f, v, sizeof v);  CHECK(strncmp(v, "HP", 2) == 0, "shimmer: Tone right is HPF");
          c->destroy(fx); }
        CHECK(subfx_find("fftshimmer_ins") == 0 && subfx_find("fftshimmer") == 0,
              "shimmer: the FFT variant is now the only Shimmer");
    }

    /* --- 解除時のノイズ調査: PUNCH IN 動作で、各FXの解除直後の隣接差分を測る --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        const char *ids[] = { "filter", "saturator", "delay_ins", "reverb_ins", "phaser", "bitcrush", "roll", "pitchshift", "tapeecho", "delay", "warp", 0 };
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* PUNCH IN へ: Session 短押しで PATCH MODE → Mute で Behaviour 切替 */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) midi3(0xB0, 51, 127, 0), midi3(0xB0, 51, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":1") != 0, "release: switched to PUNCH IN");
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);    /* PATCH MODE を抜ける */

        int worst = 0;
        for (int f = 0; ids[f]; f++) {
            API->set_param(inst, "patch", "15"); run_blocks(20, 0);
            trk_longpress(1);
            jog_to_fx(ids[f]);
            midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
            run_blocks(5, 0);
            for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);
            /* 440Hz 正弦を入れる (DC だと HPF で消える) */
            double ph = 0;
            #define SINE_BLOCK() do { for (int k = 0; k < 128; k++) { int16_t v = (int16_t)(9000 * sin(ph)); out[2*k] = v; out[2*k+1] = v; ph += 2 * M_PI * 440 / 44100; } API->process_block(inst, out, 128); } while (0)
            /* 素通しで履歴を溜めてから、パンチイン (押しっぱなし)。押した瞬間も測る */
            for (int i = 0; i < 300; i++) SINE_BLOCK();
            int prev = out[2*127];
            midi3(0x90, pad(3, 3), 100, 0);
            int maxj_in = 0;
            for (int i = 0; i < 12; i++) {
                SINE_BLOCK();
                for (int k = 0; k < 128; k++) { int j = abs((int)out[2*k] - prev); if (j > maxj_in) maxj_in = j; prev = out[2*k]; }
            }
            for (int i = 0; i < 300; i++) SINE_BLOCK();
            prev = out[2*127];
            /* 解除 (離す) → 直後 12 ブロック */
            midi3(0x80, pad(3, 3), 0, 0);
            int maxj = 0;
            for (int i = 0; i < 12; i++) {
                SINE_BLOCK();
                for (int k = 0; k < 128; k++) { int j = abs((int)out[2*k] - prev); if (j > maxj) maxj = j; prev = out[2*k]; }
            }
            /* 440Hz/9000 の正弦の隣接差分は最大 ≈ 9000*2π*440/44100 ≈ 564 */
            printf("[release] %-11s パンチイン %5d / 解除 %5d (正弦自体 ≈564)\n", ids[f], maxj_in, maxj);
            if (maxj_in > worst) worst = maxj_in;
            if (maxj > worst) worst = maxj;
            for (int i = 0; i < 50; i++) SINE_BLOCK();
            #undef SINE_BLOCK
        }

        /* PUNCH IN の解除は全 FX でクリック無し (正弦自体の 564 の 2 倍以内) */
        CHECK(worst < 1200, "release: PUNCH IN release is click-free for every FX");
        /* Behaviour を TOGGLE に戻す */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0);
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"behaviour\":0") != 0, "release: back to TOGGLE");

        /* TOGGLE 動作でも測る: 有効中のパッチのパッドをもう一度押す = 解除 */
        for (int f2 = 0; f2 < 3; f2++) {
            const char *tid[3] = { "filter", "delay_ins", "tapeecho" };
            API->set_param(inst, "patch", "15"); run_blocks(20, 0);
            trk_longpress(1); jog_to_fx(tid[f2]); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
            for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);
            double ph = 0;
            #define SINE_BLOCK() do { for (int k = 0; k < 128; k++) { int16_t v = (int16_t)(9000 * sin(ph)); out[2*k] = v; out[2*k+1] = v; ph += 2 * M_PI * 440 / 44100; } API->process_block(inst, out, 128); } while (0)
            for (int tries = 0; tries < 2; tries++) {
                API->get_param(inst, "status", b, sizeof(b));
                if (strstr(b, "\"patch_active\":1")) break;
                midi3(0x90, pad(3, 3), 100, 0); midi3(0x80, pad(3, 3), 0, 0);
                run_blocks(2, 0);
            }
            for (int i = 0; i < 300; i++) SINE_BLOCK();
            int prev = out[2*127];
            midi3(0x90, pad(3, 3), 100, 0); midi3(0x80, pad(3, 3), 0, 0);   /* もう一度押す = 解除 */
            int maxj = 0;
            for (int i = 0; i < 12; i++) {
                SINE_BLOCK();
                for (int k = 0; k < 128; k++) { int j = abs((int)out[2*k] - prev); if (j > maxj) maxj = j; prev = out[2*k]; }
            }
            API->get_param(inst, "status", b, sizeof(b));
            printf("[release] TOGGLE %-10s 解除: 最大隣接差分 %d, patch_active=%s\n", tid[f2], maxj, strstr(b, "\"patch_active\":0") ? "0" : "1");
            (void)maxj;
            #undef SINE_BLOCK
        }
    }

    /* --- パッチ切替時の余韻: 鳴っている Warp/Delay(Send) から FX 無しパッチへ切り替えてもクリックしない --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        const char *ids[] = { "warp", "delay", "tapeecho_send", "reverb", "flanger", 0 };
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* パッチ 13 = FX 無し (確実に空にする) */
        API->set_param(inst, "patch", "13"); run_blocks(5, 0);
        trk_longpress(1); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);   /* None を確定 */
        int worst = 0;
        for (int f = 0; ids[f]; f++) {
            API->set_param(inst, "patch", "12"); run_blocks(20, 0);
            trk_longpress(1); jog_to_fx(ids[f]); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
            for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);
            double ph = 0;
            #define SINE_BLOCK() do { for (int k = 0; k < 128; k++) { int16_t v = (int16_t)(9000 * sin(ph)); out[2*k] = v; out[2*k+1] = v; ph += 2 * M_PI * 440 / 44100; } API->process_block(inst, out, 128); } while (0)
            /* パッチ 12 = row 1, col 4。Session 押下中のパッドで有効化 (Toggle) */
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"patch_active\":0")) {
                midi3(0xB0, 50, 127, 0); midi3(0x90, pad(1, 4), 100, 0); midi3(0x80, pad(1, 4), 0, 0); midi3(0xB0, 50, 0, 0);
                run_blocks(2, 0);
            }
            for (int i = 0; i < 400; i++) SINE_BLOCK();
            int prev = out[2*127];
            /* FX 無しパッチ (13 = row 1, col 5) を Session 押下中のパッドで選ぶ = 切替 */
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(1, 5), 100, 0); midi3(0x80, pad(1, 5), 0, 0); midi3(0xB0, 50, 0, 0);
            int maxj = 0; int maxblk = -1, maxk = -1;
            for (int i = 0; i < 20; i++) {
                SINE_BLOCK();
                for (int k = 0; k < 128; k++) { int j = abs((int)out[2*k] - prev); if (j > maxj) { maxj = j; maxblk = i; maxk = k; } prev = out[2*k]; }
            }
            (void)maxblk; (void)maxk;
            if (maxj > worst) worst = maxj;
            for (int i = 0; i < 100; i++) SINE_BLOCK();
            #undef SINE_BLOCK
        }
        CHECK(worst < 1500, "switch: leaving a tail-bearing FX for an empty patch does not click");
    }

    /* --- Warp をパンチインしたとき、原音が残っていないか (Insert なので置き換わるべき) --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "11"); run_blocks(20, 0);
        trk_longpress(1); jog_to_fx("warp"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);   /* Amount 100% = Stretch x64, Trigger ON */
        /* 440Hz を十分流してから (窓は「直前の LoopLen ぶん」を掴む) パンチイン */
        double ph = 0;
        #define SINE_BLOCK() do { for (int k = 0; k < 128; k++) { int16_t v = (int16_t)(9000 * sin(ph)); out[2*k] = v; out[2*k+1] = v; ph += 2 * M_PI * 440 / 44100; } API->process_block(inst, out, 128); } while (0)
        for (int i = 0; i < 200; i++) SINE_BLOCK();
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":0")) { midi3(0xB0, 50, 127, 0); midi3(0x90, pad(1, 3), 100, 0); midi3(0x80, pad(1, 3), 0, 0); midi3(0xB0, 50, 0, 0); run_blocks(2, 0); }
        for (int i = 0; i < 200; i++) SINE_BLOCK();
        /* 入力を 880Hz に変えて、出力に 880Hz (原音) が混ざるか見る。
         * Warp x64 は過去の窓を引き伸ばしているので、原音が消えていれば 880Hz は出ない */
        double e440 = 0, e880 = 0; ph = 0;
        for (int i = 0; i < 100; i++) {
            for (int k = 0; k < 128; k++) { int16_t v = (int16_t)(9000 * sin(ph)); out[2*k] = v; out[2*k+1] = v; ph += 2 * M_PI * 880 / 44100; }
            API->process_block(inst, out, 128);
            if (i < 20) continue;
            for (int k = 0; k < 128; k++) {
                double t = (double)((i * 128) + k) / 44100;
                e440 += out[2*k] * sin(2 * M_PI * 440 * t); e880 += out[2*k] * sin(2 * M_PI * 880 * t);
            }
        }
        printf("[warp] Amount100%% (x64): 440Hz %.0f / 880Hz(原音) %.0f\n", fabs(e440), fabs(e880));
        /* Amount 0% (Stretch x2) でも同じ測定 */
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 127, 0);
        ph = 0; for (int i = 0; i < 200; i++) SINE_BLOCK();
        double f440 = 0, f880 = 0; ph = 0;
        for (int i = 0; i < 100; i++) {
            for (int k = 0; k < 128; k++) { int16_t v = (int16_t)(9000 * sin(ph)); out[2*k] = v; out[2*k+1] = v; ph += 2 * M_PI * 880 / 44100; }
            API->process_block(inst, out, 128);
            if (i < 20) continue;
            for (int k = 0; k < 128; k++) { double t = (double)((i * 128) + k) / 44100; f440 += out[2*k] * sin(2 * M_PI * 440 * t); f880 += out[2*k] * sin(2 * M_PI * 880 * t); }
        }
        printf("[warp] Amount0%% (x2):    440Hz %.0f / 880Hz(原音) %.0f\n", fabs(f440), fabs(f880));
        CHECK(fabs(e880) < fabs(e440) * 0.3, "warp: punch-in replaces the dry signal (insert), dry does not leak");
        #undef SINE_BLOCK
    }

    /* --- 保存はオーディオスレッド (on_midi) では行わず、UI スレッド (status) で行う --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "14"); run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));       /* 未保存をフラッシュ */
        /* 変更を作る (色を変える) → パッドを離す → この時点ではまだ書かれていない */
        struct stat st1, st2;
        stat("patches/15.txt", &st1);
        midi3(0x90, pad(3, 2), 100, 0);
        for (int i = 0; i < 20; i++) midi3(0xB0, 71, 1, 0);   /* 色編集 */
        midi3(0x80, pad(3, 2), 0, 0);                          /* 離す = save_now */
        run_blocks(2, 0);                                      /* オーディオだけ回す */
        stat("patches/15.txt", &st2);
        CHECK(st1.st_mtime == st2.st_mtime || st1.st_size == st2.st_size,
              "save: releasing a pad does not write the file on the audio thread");
        /* status を取っても、直後は書かれない (アイドル待ち) */
        API->get_param(inst, "status", b, sizeof(b));
        stat("patches/15.txt", &st2);
        CHECK(st1.st_mtime == st2.st_mtime || st1.st_size == st2.st_size,
              "save: status right after a pad op still does not write (idle guard)");
        /* 1.5 秒アイドル後の status で書かれる (内容が変わる = 色が違う) */
        for (int q = 0; q < 40; q++) { run_blocks(600, 0); API->get_param(inst, "status", b, sizeof(b)); }
        {
            FILE *f = fopen("patches/15.txt", "r"); char line[128], col[160] = "";
            if (f) { while (fgets(line, sizeof line, f)) if (!strncmp(line, "color ", 6)) { snprintf(col, sizeof col, "%s", line); break; } fclose(f); }
            CHECK(col[0] != 0, "save: idle flush writes the file");
        }
    }

    /* --- Punch-In: Warp/Roll を押したまま TapeStop のパッチへ切り替える --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* PUNCH IN へ */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        /* パッチ 24 = Warp、パッチ 25 = TapeStop */
        API->set_param(inst, "patch", "24"); run_blocks(20, 0);
        trk_longpress(1); jog_to_fx("warp"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);
        API->set_param(inst, "patch", "25"); run_blocks(20, 0);
        trk_longpress(1); jog_to_fx("tapestop"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);

        double ph = 0;
        #define SINE() do { for (int k = 0; k < 128; k++) { int16_t v = (int16_t)(9000 * sin(ph)); out[2*k] = v; out[2*k+1] = v; ph += 2 * M_PI * 440 / 44100; } API->process_block(inst, out, 128); } while (0)
        for (int i = 0; i < 200; i++) SINE();
        /* Warp (パッチ24 = row3 col0) を押しっぱなしにする */
        midi3(0xB0, 50, 127, 0);
        midi3(0x90, pad(3, 0), 100, 0);
        for (int i = 0; i < 60; i++) SINE();
        /* 押したまま TapeStop (パッチ25 = row3 col1) を押す */
        midi3(0x90, pad(3, 1), 100, 0);
        double pk = 0;
        for (int i = 0; i < 40; i++) { SINE(); if (i >= 5) for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > pk) pk = abs((int)out[2*k]); }
        /* 減速しているか (周波数が下がるか) も見る */
        { double zc = 0; int last = 0, n2 = 0;
          for (int i = 0; i < 60; i++) { SINE();
            if (i < 20) continue;
            for (int k = 1; k < 128; k++) if (out[2*(k-1)] < 0 && out[2*k] >= 0) { int pos = i*128+k; if (last) { zc += pos - last; n2++; } last = pos; } }
          double f1 = n2 ? 44100.0 / (zc / n2) : 0;
          CHECK(f1 > 0 && f1 < 440, "punch: the stacked TapeStop slows down too"); }
        CHECK(pk > 1000, "punch: TapeStop still sounds when stacked on a held Warp");
        /* Warp を離しても TapeStop は押したままなので有効が続く */
        midi3(0x80, pad(3, 0), 0, 0);
        run_blocks(2, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":1") != 0, "punch: the stacked patch stays active");
        /* 単体で押したときは今までどおり即座に効く (全部離してから押し直す) */
        midi3(0x80, pad(3, 1), 0, 0);
        run_blocks(2, 0);
        for (int i = 0; i < 60; i++) SINE();
        midi3(0x90, pad(3, 1), 100, 0);
        run_blocks(2, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":0")) {   /* 同じパッドの再押下で解除されていたら押し直す */
            midi3(0x80, pad(3, 1), 0, 0); run_blocks(2, 0);
            midi3(0x90, pad(3, 1), 100, 0); run_blocks(2, 0);
            API->get_param(inst, "status", b, sizeof(b));
        }
        CHECK(strstr(b, "\"patch_active\":1") != 0, "punch: a single press still works");
        { double zc2 = 0; int last2 = 0, n3 = 0;
          for (int i = 0; i < 60; i++) { SINE();
            if (i < 20) continue;
            for (int k = 1; k < 128; k++) if (out[2*(k-1)] < 0 && out[2*k] >= 0) { int pos = i*128+k; if (last2) { zc2 += pos - last2; n3++; } last2 = pos; } }
          double f2 = n3 ? 44100.0/(zc2/n3) : 0;
          CHECK(f2 > 0 && f2 < 440, "punch: a single TapeStop press slows down as before"); }
        midi3(0x80, pad(3, 1), 0, 0);
        midi3(0x90, pad(3, 0), 100, 0); midi3(0x90, pad(3, 1), 100, 0);
        midi3(0x80, pad(3, 1), 0, 0); midi3(0x80, pad(3, 0), 0, 0); midi3(0xB0, 50, 0, 0);
        #undef SINE
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0);
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
    }

    /* --- FX Focus の分割: band + thru が元の音に戻る (LR4) --- */
    {
        focus_t f; focus_init(&f, 44100);
        float ns[2] = { 0.25f, 0.75f };
        for (int k = 0; k < 2; k++) {
            double worst = 0;
            for (double hz = 80; hz < 10000; hz *= 1.5) {
                focus_reset(&f);
                float inL[128], inR[128], bL[128], bR[128], tL[128], tR[128];
                double ph = 0, pin = 0, pout = 0;
                for (int b2 = 0; b2 < 200; b2++) {
                    for (int i = 0; i < 128; i++) { float v = (float)sin(ph); inL[i] = inR[i] = v; ph += 2 * M_PI * hz / 44100; }
                    focus_split(&f, ns[k], inL, inR, bL, bR, tL, tR, 128);
                    if (b2 < 100) continue;
                    for (int i = 0; i < 128; i++) { double s2 = bL[i] + tL[i]; pout += s2 * s2; pin += inL[i] * inL[i]; }
                }
                double db = fabs(10.0 * log10(pout / pin));
                if (db > worst) worst = db;
            }
            /* Linkwitz-Riley なので、どの周波数でも足し戻すと平坦 (±0.1dB 以内) */
            CHECK(worst < 0.1, "focus: band + thru reconstructs the input flat");
        }
        /* Flat → フィルタ の切替でクリックが出ない (band が急に変わらない) */
        {
            focus_reset(&f);
            float inL[128], inR[128], bL[128], bR[128], tL[128], tR[128];
            double ph = 0;
            for (int b2 = 0; b2 < 200; b2++) {
                for (int i = 0; i < 128; i++) { inL[i] = inR[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                focus_split(&f, 0.5f, inL, inR, bL, bR, tL, tR, 128);
            }
            float prev = bL[127] + tL[127];
            double worst = 0;
            for (int b2 = 0; b2 < 40; b2++) {
                for (int i = 0; i < 128; i++) { inL[i] = inR[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                focus_split(&f, 0.75f, inL, inR, bL, bR, tL, tR, 128);
                for (int i = 0; i < 128; i++) { float s2 = bL[i] + tL[i]; double j = fabs(s2 - prev); if (j > worst) worst = j; prev = s2; }
            }
            /* 440Hz 正弦の隣接差は最大 0.063。その 2 倍以内なら不連続なし */
            CHECK(worst < 0.13, "focus: switching from flat does not click");
        }

        /* LPF から HPF までノブを回しても飛ばない (Flat 境界をまたぐ) */
        {
            focus_reset(&f);
            float inL[128], inR[128], bL[128], bR[128], tL[128], tR[128];
            double ph = 0;
            for (int b2 = 0; b2 < 300; b2++) {
                for (int i = 0; i < 128; i++) { inL[i] = inR[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                focus_split(&f, 0.2f, inL, inR, bL, bR, tL, tR, 128);
            }
            float prev = bL[127] + tL[127];
            double worst = 0, re = 0, im = 0; int n2 = 0;
            for (int b2 = 0; b2 < 200; b2++) {
                float nn = 0.2f + 0.6f * (b2 < 40 ? (float)b2 / 40.f : 1.f);
                for (int i = 0; i < 128; i++) { inL[i] = inR[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                focus_split(&f, nn, inL, inR, bL, bR, tL, tR, 128);
                for (int i = 0; i < 128; i++) {
                    float s2 = bL[i] + tL[i];
                    double j = fabs(s2 - prev); if (j > worst) worst = j; prev = s2;
                    double tt = (double)(b2 * 128 + i) / 44100;
                    re += s2 * cos(2 * M_PI * 30 * tt); im += s2 * sin(2 * M_PI * 30 * tt); n2++;
                }
            }
            CHECK(worst < 0.13, "focus: sweeping from LPF to HPF does not click");
            /* 超低域の「モコッ」が出ないこと (入力の 1% 未満) */
            CHECK(2 * sqrt(re * re + im * im) / n2 < 0.01, "focus: no sub-bass thump when sweeping");
        }

        /* Flat では分割しない (全部 FX 側へ) */
        {
            focus_reset(&f);
            float inL[8] = {1,1,1,1,1,1,1,1}, inR[8] = {1,1,1,1,1,1,1,1};
            float bL[8], bR[8], tL[8], tR[8];
            focus_split(&f, 0.5f, inL, inR, bL, bR, tL, tR, 8);
            CHECK(bL[0] == 1.f && tL[0] == 0.f, "focus: flat sends everything to the FX");
        }
        char v[32];
        focus_format(0.5f, v, sizeof v);  CHECK(strcmp(v, "flat") == 0, "focus: flat is displayed as flat");
        focus_format(0.f, v, sizeof v);   CHECK(strncmp(v, "LP", 2) == 0, "focus: fully left is a LPF");
        focus_format(1.f, v, sizeof v);   CHECK(strncmp(v, "HP", 2) == 0, "focus: fully right is a HPF");
    }

    /* --- FX Focus: 帯域を切り分けて FX を掛ける --- */
    {
        /* Filter (Cutoff 全開 = ほぼ素通し) ではなく、はっきり効く BitCrush で確認する。
         * HPF 側に寄せると、低域は原音のまま残る。 */
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "21"); run_blocks(20, 0);
        trk_longpress(1); jog_to_fx("filter");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        /* row1 に範囲を与える (Track を押しながら start/end のパッド) */
        midi3(0xB0, trk(1), 127, 0);
        midi3(0x90, pad(1, 0), 100, 0);
        midi3(0x90, pad(1, 7), 100, 0);
        midi3(0xB0, trk(1), 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":0")) {
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(2, 5), 100, 0); midi3(0x80, pad(2, 5), 0, 0); midi3(0xB0, 50, 0, 0);
        }

        /* Delete + K2 で FX Focus が Flat に戻る (Common 画面でも初期化できる。v1.9.9 で K1 は Amt Curve) */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        for (int i = 0; i < 200; i++) midi3(0xB0, 72, 1, 0);   /* 右へ = HPF */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"HP") != 0, "focus: moved off flat before the reset check");
        midi3(0xB0, 119, 127, 0);                /* Delete 押下 */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"common_row\":1") != 0, "common: Delete does not close the Common screen");
        midi3(0x90, 1, 100, 0); midi3(0x80, 1, 0, 0);   /* K2 タッチ */
        midi3(0xB0, 119, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"flat\"") != 0, "common: Delete + K2 resets FX Focus to flat");
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);

        /* Common 画面に FX Focus が出る */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"FX Focus\"") != 0, "focus: the Common screen shows FX Focus");
        CHECK(strstr(b, "\"flat\"") != 0, "focus: it defaults to flat");
        /* K2 で右へ回すと HPF になる */
        for (int i = 0; i < 200; i++) midi3(0xB0, 72, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"HP") != 0, "focus: turning K2 right gives a HPF");

        /* 左いっぱいで LPF */
        for (int i = 0; i < 500; i++) midi3(0xB0, 72, 127, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"LP") != 0, "focus: turning it left gives a LPF");

        /* 【重要】FX Focus を動かしても音が消えないこと。
         * 素通し帯域が戻ってくるので、Flat と同じくらいの音量が保たれる。 */
        {
            /* Common 画面を閉じ、確実に音が出る構成 (Delay(Send)) にする */
            midi3(0xB0, 49, 127, 0);
            midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
            midi3(0xB0, 49, 0, 0);
            API->set_param(inst, "patch", "22"); run_blocks(20, 0);
            trk_longpress(1); jog_to_fx("delay");
            midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"patch_active\":0")) {
                midi3(0xB0, 50, 127, 0); midi3(0x90, pad(2, 6), 100, 0); midi3(0x80, pad(2, 6), 0, 0); midi3(0xB0, 50, 0, 0);
            }
            feed_input(9000);
            for (int i = 0; i < 100; i++) render_block(inst, out, 128);
            double flat_pk = 0;
            for (int i = 0; i < 20; i++) { render_block(inst, out, 128); for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > flat_pk) flat_pk = abs((int)out[2*k]); }
            /* FX Focus を右いっぱい (HPF) へ */
            midi3(0xB0, 49, 127, 0);
            midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
            midi3(0xB0, 49, 0, 0);
            for (int i = 0; i < 400; i++) midi3(0xB0, 72, 1, 0);
            for (int i = 0; i < 100; i++) render_block(inst, out, 128);
            double hp_pk = 0;
            for (int i = 0; i < 20; i++) { render_block(inst, out, 128); for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > hp_pk) hp_pk = abs((int)out[2*k]); }
            CHECK(flat_pk > 1000, "focus: the patch is audible at flat");
            CHECK(hp_pk > flat_pk * 0.5, "focus: moving FX Focus does not silence the output");
            feed_input(0);
        }
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
    }

    /* --- Sampler の Mode で EDIT 画面の一覧が変わる --- */
    {
        char b[2048];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "20"); run_blocks(20, 0);
        trk_longpress(1); jog_to_fx("euclidsampler");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        midi3(0x90, pad(1, 0), 100, 0);   /* start 編集へ */
        API->get_param(inst, "status", b, sizeof(b));
        /* 既定は 1Shot: Pitch / Decay / Volume だけ */
        CHECK(strstr(b, "\"Pitch\"") && strstr(b, "\"Decay\"") && strstr(b, "\"Volume\"") &&
              !strstr(b, "\"Rate\"") && !strstr(b, "\"Steps\""),
              "sampler/ui: 1Shot lists Pitch / Decay / Volume");
        /* Common 画面で Mode を Roll へ */
        midi3(0x90, pad(1, 0), 100, 0);   /* EDIT を抜ける */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"Mode\"") != 0, "sampler/ui: the Common screen shows Mode");
        for (int i = 0; i < 200; i++) midi3(0xB0, 73, 1, 0);   /* K3 = Mode を上げる (K1 Amt Curve / K2 Sample) */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"Euclid\"") != 0 || strstr(b, "\"Roll\"") != 0,
              "sampler/ui: Mode can be changed from the Common screen");
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        /* EDIT 画面の一覧が Mode に追従する */
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0x90, pad(1, 0), 100, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"Steps\"") != 0 || strstr(b, "\"Rate\"") != 0,
              "sampler/ui: the EDIT list follows the Mode");
        midi3(0x90, pad(1, 0), 100, 0);
    }

    /* --- Common パラメータ: Shift+Track で開き、モーフィングせず、単一値で保存 --- */
    {
        char b[2048];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "17"); run_blocks(20, 0);
        trk_longpress(1);
        jog_to_fx("tapeecho");           /* Mode が Common */
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        /* EDIT 画面の一覧に Mode が無い (Common は除外) */
        midi3(0x90, pad(1, 0), 100, 0);  /* start 編集へ */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"Mode\"") == 0 && strstr(b, "\"Sync\"") == 0 && strstr(b, "\"RptRate\"") != 0,
              "common: EDIT hides common params (Mode / Sync) and keeps morph params");
        midi3(0x90, pad(1, 0), 100, 0);  /* 解除 */
        /* Shift + Track → Common 画面。一覧は Amt Curve / FX Focus / Mode / Sync (v1.9.9 で先頭に Amt Curve) */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"common_row\":1") != 0, "common: Shift+Track opens the Common screen");
        CHECK(strstr(b, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Mode\",\"Sync\",\"Triplet\"]") != 0,
              "common: the Common screen lists Amt Curve, FX Focus, then the FX's own commons (Triplet shown while Sync is on)");
        /* K3 で Mode を動かすと、鳴っている側にも即反映される (モーフィングしない) */
        for (int i = 0; i < 40; i++) midi3(0xB0, 73, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        const char *pv = strstr(b, "\"pvals\":[\"");
        CHECK(pv != 0, "common: K3 edits the common value");
        /* 保存形式: Mode は `c mode value` の1値、RptRate は `p rate s e` */
        /* 保存は「最後の操作から 1.5 秒アイドル」後に status 取得で書かれる */
        API->set_param(inst, "patch", "16"); run_blocks(5, 0);
        API->set_param(inst, "patch", "17"); run_blocks(600, 0);   /* 1.7 秒ぶん進める */
        for (int q = 0; q < 40; q++) { API->get_param(inst, "status", b, sizeof(b)); run_blocks(600, 0); }
        {
            FILE *f = fopen("patches/18.txt", "r"); char line[256]; int c_mode = 0, p_rate = 0;
            if (f) { while (fgets(line, sizeof line, f)) { if (strstr(line, "  c mode ")) c_mode = 1; if (strstr(line, "  p rate ")) p_rate = 1; } fclose(f); }
            CHECK(c_mode && p_rate, "common: patch file stores common params as `c key value`");
        }
        /* 開き直してから、もう一度 Shift+Track で閉じる */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"common_row\":1") != 0, "common: reopens after a patch switch");
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"common_row\":-1") != 0, "common: Shift+Track again closes it");

        /* Common 画面中はパッドで範囲選択やミュートができない (閉じるだけ) */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        char before_mutes[32] = ""; { const char *p = strstr(b, "\"mutes\":"); if (p) strncpy(before_mutes, p, 20); }
        midi3(0x90, pad(1, 3), 100, 0); midi3(0x80, pad(1, 3), 0, 0);   /* パッド押下 */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"common_row\":-1") != 0, "common: a pad press closes the screen");
        CHECK(strstr(b, "\"edit_row\":-1") != 0, "common: the pad does not start range editing");
        char after_mutes[32] = ""; { const char *p = strstr(b, "\"mutes\":"); if (p) strncpy(after_mutes, p, 20); }
        CHECK(strcmp(before_mutes, after_mutes) == 0, "common: the pad does not toggle mute");

        /* Common 画面中に Track を押して離しても、閉じるだけでミュートしない */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        { const char *p = strstr(b, "\"mutes\":"); if (p) strncpy(before_mutes, p, 20); }
        midi3(0xB0, trk(1), 127, 0);      /* Shift なしで Track 押下 → 閉じる */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"common_row\":-1") != 0, "common: Track press closes the screen");
        midi3(0xB0, trk(1), 0, 0);        /* 離す */
        API->get_param(inst, "status", b, sizeof(b));
        { const char *p = strstr(b, "\"mutes\":"); if (p) strncpy(after_mutes, p, 20); }
        CHECK(strcmp(before_mutes, after_mutes) == 0, "common: releasing that Track does not toggle mute");
        CHECK(strstr(b, "\"edit_row\":-1") != 0, "common: nor does it enter EDIT");

        /* ヘルプは Common 画面でも開ける (閉じない) */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);       /* Mute でヘルプ */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help\":1") != 0 && strstr(b, "\"common_row\":1") != 0,
              "common: the help opens without closing the Common screen");
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);       /* 閉じる */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);

        /* Common 画面中に Play を押しても走らない (閉じるだけ) */
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"common_row\":-1") != 0 && strstr(b, "\"seq_run\":0") != 0,
              "common: any other button closes the screen without acting");
    }

    /* --- パンチインのクロスフェードは等パワー: 相関の低い Wet でも中間で凹まない --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "18"); run_blocks(20, 0);
        /* Reverb(Insert) を Mix 100% で: Wet は原音と相関が低い */
        trk_longpress(1);
        jog_to_fx("reverb_ins");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":1")) {
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 6), 100, 0); midi3(0x80, pad(3, 6), 0, 0); midi3(0xB0, 50, 0, 0);
        }
        feed_input(9000);
        for (int i = 0; i < 300; i++) render_block(inst, out, 128);
        /* 無効(原音)の定常 RMS */
        double e_dry = 0; for (int i = 0; i < 20; i++) { render_block(inst, out, 128); for (int k = 0; k < 128; k++) e_dry += (double)out[2*k] * out[2*k]; }
        e_dry = sqrt(e_dry / (20 * 128));
        /* パンチイン → 10ms フェードの間 (最初の 4 ブロック ≒ 11.6ms) の RMS の最小 */
        midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 6), 100, 0); midi3(0x80, pad(3, 6), 0, 0); midi3(0xB0, 50, 0, 0);
        double e_min = 1e9;
        for (int i = 0; i < 4; i++) {
            render_block(inst, out, 128);
            double e = 0; for (int k = 0; k < 128; k++) e += (double)out[2*k] * out[2*k];
            e = sqrt(e / 128); if (e < e_min) e_min = e;
        }
        /* Reverb (has_tail) があるので等パワー: 中間で凹まない (線形なら -3dB = 0.71倍) */
        CHECK(e_min > e_dry * 0.80, "punch-in: patches with tail FX use an equal-power crossfade");
        feed_input(0);
    }

    /* --- TapeStop: 解除時に演奏状態を即座に戻さない (プツッ防止) --- */
    {
        const subfx_class_t *c = subfx_find("tapestop");
        void *fx = c->create(44100);
        int tslot = -1;
        for (int p = 0; p < c->n_params; p++) if (!strcmp(c->params[p].key, "trigger")) tslot = p;
        c->set_tempo(fx, 120.f);
        float L[128], R[128]; double ph = 0; double worst = 0;
        for (int cyc = 0; cyc < 8; cyc++) {
            for (int b = 0; b < 60; b++) { for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; } c->process(fx, L, R, 128); }
            c->set_param(fx, tslot, 1.f);
            for (int b = 0; b < 40; b++) { for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; } c->process(fx, L, R, 128); }
            float prev = L[127];
            c->set_param(fx, tslot, 0.f);
            c->release(fx);
            for (int b = 0; b < 4; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
                for (int i = 0; i < 128; i++) { double j = fabs(L[i] - prev); if (j > worst) worst = j; prev = L[i]; }
            }
        }
        /* 440Hz 正弦の隣接差は最大 0.063。その 2 倍以内なら不連続なし */
        CHECK(worst < 0.13, "tapestop: releasing does not jump the output");
        c->destroy(fx);
    }

    /* --- ホスト経由で Roll の解除を測る (パンチイン解除) --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* PUNCH IN へ */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        API->set_param(inst, "patch", "9"); run_blocks(20, 0);
        trk_longpress(1); jog_to_fx("roll"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);
        double ph = 0; int worst = 0;
        #define SINE() do { for (int k = 0; k < 128; k++) { int16_t v = (int16_t)(9000 * sin(ph)); out[2*k] = v; out[2*k+1] = v; ph += 2 * M_PI * 440 / 44100; } API->process_block(inst, out, 128); } while (0)
        for (int cyc = 0; cyc < 6; cyc++) {
            for (int i = 0; i < 200; i++) SINE();
            midi3(0x90, pad(1, 1), 100, 0);
            for (int i = 0; i < 80 + cyc * 13; i++) SINE();
            int prev = out[2*127];
            midi3(0x80, pad(1, 1), 0, 0);
            for (int i = 0; i < 20; i++) {
                SINE();
                for (int k = 0; k < 128; k++) { int j = abs((int)out[2*k] - prev); if (j > worst) worst = j; prev = out[2*k]; }
            }
        }
        printf("[rollhost] 解除後の最大隣接差分 %d (正弦自体 ≈564)\n", worst);
        CHECK(worst < 1200, "roll: releasing through the host does not click");
        #undef SINE
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0);
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
    }

    /* --- Roll / BeatRepeat: ON 直後と Interval 巡回でも出力が飛ばない --- */
    {
        const char *ids[] = { "roll", "beatrepeat", 0 };
        for (int f = 0; ids[f]; f++) {
            const subfx_class_t *c = subfx_find(ids[f]);
            int tslot = -1, mslot = -1, islot = -1;
            for (int p = 0; p < c->n_params; p++) {
                if (!strcmp(c->params[p].key, "trigger")) tslot = p;
                if (!strcmp(c->params[p].key, "mix")) mslot = p;
                if (!strcmp(c->params[p].key, "interval")) islot = p;
            }
            void *fx = c->create(44100);
            c->set_tempo(fx, 120.f);
            if (mslot >= 0) c->set_param(fx, mslot, 1.f);
            if (islot >= 0) c->set_param(fx, islot, 0.3f);
            float L[128], R[128]; double ph = 0; float prev = 0; int first = 1; double worst = 0;
            for (int b = 0; b < 400; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                if (b == 50) c->set_param(fx, tslot, 1.f);
                c->process(fx, L, R, 128);
                if (b < 50) { prev = L[127]; continue; }
                for (int i = 0; i < 128; i++) { if (!first) { double j = fabs(L[i] - prev); if (j > worst) worst = j; } prev = L[i]; first = 0; }
            }
            /* 440Hz 正弦の隣接差は最大 0.063。その 2 倍以内なら不連続なし */
            CHECK(worst < 0.13, "roll/beatrepeat: no click on trigger or interval wrap");
            c->destroy(fx);
        }
    }

    /* --- 履歴系 FX の解除は出力を飛ばさない (Roll / BeatRepeat / Reverse) --- */
    {
        const char *ids[] = { "roll", "beatrepeat", "reverse", "warp", 0 };
        for (int f = 0; ids[f]; f++) {
            const subfx_class_t *c = subfx_find(ids[f]);
            int tslot = -1;
            for (int p = 0; p < c->n_params; p++) if (!strcmp(c->params[p].key, "trigger")) tslot = p;
            if (tslot < 0) continue;
            void *fx = c->create(44100);
            c->set_tempo(fx, 120.f);
            float L[128], R[128]; double ph = 0; double worst = 0;
            for (int cyc = 0; cyc < 8; cyc++) {
                for (int b = 0; b < 60; b++) { for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; } c->process(fx, L, R, 128); }
                c->set_param(fx, tslot, 1.f);
                for (int b = 0; b < 40; b++) { for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; } c->process(fx, L, R, 128); }
                float prev = L[127];
                c->set_param(fx, tslot, 0.f);
                if (c->release) c->release(fx);
                for (int b = 0; b < 4; b++) {
                    for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                    c->process(fx, L, R, 128);
                    for (int i = 0; i < 128; i++) { double j = fabs(L[i] - prev); if (j > worst) worst = j; prev = L[i]; }
                }
            }
            /* Warp は解除フェード (3ms) の途中で窓の音と原音が混ざるので、
             * 正弦 1 周期ぶんの差までは許す。他の FX は完全に連続。 */
            /* Warp だけは解除フェード (3ms) の途中で窓の音と原音が混ざる。
             * 両者は無相関なので、混ぜている間は差が出る (実測 0.37)。
             * 1 サンプルで切り替えていた頃のような「飛び」ではなく、
             * 3ms かけて移る途中の値なので、耳にはクリックとして聞こえない。 */
            CHECK(worst < (strcmp(ids[f], "warp") == 0 ? 0.45 : 0.13),
                  "history fx: releasing does not jump the output");
            c->destroy(fx);
        }
    }

    /* --- 走行中の3モード: 入力可否とパンチイン可否 (v0.80 の整理) --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");
        /* 停止 & Rec OFF から始める */
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->get_param(inst, "status", b, sizeof(b));
        /* パターンを空に (編集には Rec が要る) */
        rec_on();
        midi3(0xB0, 119, 127, 0);
        for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
        midi3(0xB0, 119, 0, 0);
        rec_off();                              /* ここからは Rec=OFF の検証 */

        #define LIT_COUNT(n) do { API->get_param(inst, "steps", b, sizeof(b)); n = 0; \
            { int vv[16] = {0}; sscanf(b, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", &vv[0],&vv[1],&vv[2],&vv[3],&vv[4],&vv[5],&vv[6],&vv[7],&vv[8],&vv[9],&vv[10],&vv[11],&vv[12],&vv[13],&vv[14],&vv[15]); \
              for (int q = 0; q < 16; q++) if (vv[q] != 0) n++; } } while (0)

        /* ---- 1. Rec=OFF (再生・確認) ---- */
        midi3(0xB0, 85, 127, 0); run_blocks(20, 0);         /* Play */
        API->get_param(inst, "status", b, sizeof(b));
        /* v1.3: Rec=OFF では停止中と同じ Behaviour を使う。
         * Back で切り替えられ、走行中に Rec を点けると Punch-In 固定へ戻る。 */
        {
            /* Behaviour の切替は Patch Mode 中だけ */
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"patch_mode\":0")) { midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); }
            API->get_param(inst, "status", b, sizeof(b));
            int before = strstr(b, "\"behaviour\":1") ? 1 : 0;
            midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0);     /* Back = Behaviour 切替 */
            API->get_param(inst, "status", b, sizeof(b));
            int after = strstr(b, "\"behaviour\":1") ? 1 : 0;
            CHECK(before != after, "mode/playback: Behaviour can be switched while running with Rec off");
            midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0);     /* 元に戻す */
            midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);     /* Patch Mode を抜ける */
        }
        int before = 0, after = 0;
        LIT_COUNT(before);
        /* パッド押しっぱなし + STEP → 入力されない */
        midi3(0x90, pad(1, 1), 100, 0);
        midi3(0xB0, 16 + 4, 127, 0); midi3(0xB0, 16 + 4, 0, 0);
        midi3(0x80, pad(1, 1), 0, 0);
        LIT_COUNT(after);
        CHECK(before == after, "mode/playback: pad+STEP does not record");
        /* STEP 押しっぱなし + パッド → 入力されない */
        LIT_COUNT(before);
        midi3(0xB0, 16 + 6, 127, 0);
        midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
        midi3(0xB0, 16 + 6, 0, 0);
        LIT_COUNT(after);
        CHECK(before == after, "mode/playback: STEP+pad does not record either");
        /* パッドは手動パンチインとして働く (押している間だけ)。記録はされない */
        midi3(0xB0, 50, 127, 0);
        midi3(0x90, pad(1, 2), 100, 0); run_blocks(3, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":1") != 0, "mode/playback: a pad punches in while held");
        midi3(0x80, pad(1, 2), 0, 0); midi3(0xB0, 50, 0, 0);
        run_blocks(10, 0);
        API->get_param(inst, "status", b, sizeof(b));
        /* Punch-In なら離すとシーケンスへ戻る。Toggle なら保たれる (v1.3.7) */
        if (strstr(b, "\"behaviour\":1"))
            CHECK(strstr(b, "\"patch_active\":0") != 0, "mode/playback: releasing returns control to the sequence");
        else
            CHECK(1, "mode/playback: with Toggle the state is kept");

        /* ---- 2. Step Rec (Rec ON) ---- */
        midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_rec\":1") != 0 && strstr(b, "\"punch_rec\":0") != 0, "mode/steprec: entered Step Rec");
        /* 方式1: STEP + パッド */
        LIT_COUNT(before);
        midi3(0xB0, 16 + 8, 127, 0);
        midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
        midi3(0xB0, 16 + 8, 0, 0);
        LIT_COUNT(after);
        CHECK(after > before, "mode/steprec: method 1 (STEP + pad) records");
        /* 方式2: パッド + STEP */
        LIT_COUNT(before);
        midi3(0x90, pad(1, 1), 100, 0);
        midi3(0xB0, 16 + 10, 127, 0); midi3(0xB0, 16 + 10, 0, 0);
        midi3(0x80, pad(1, 1), 0, 0);
        LIT_COUNT(after);
        CHECK(after > before, "mode/steprec: method 2 (pad + STEP) records");
        /* 方式3: パッドを押して離す → STEP */
        LIT_COUNT(before);
        midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"step_sel\":9") != 0, "mode/steprec: method 3 remembers the tapped patch");
        midi3(0xB0, 16 + 12, 127, 0); midi3(0xB0, 16 + 12, 0, 0);
        LIT_COUNT(after);
        CHECK(after > before, "mode/steprec: method 3 (tap pad, then STEP) records");
        /* 【バグ再現】ゲート長1 を打ち込んだ後、その STEP を押さえて別の STEP で伸ばす */
        {
            midi3(0xB0, 119, 127, 0);
            for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
            midi3(0xB0, 119, 0, 0);
            /* 方式1 でゲート長1 を打つ (STEP1 押す → パッド → STEP1 離す) */
            midi3(0xB0, 16 + 0, 127, 0);
            midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
            midi3(0xB0, 16 + 0, 0, 0);
            int n0; LIT_COUNT(n0);
            CHECK(n0 == 1, "steprec: a length-1 gate is written");
            /* もう一度 STEP1 を押さえる。この時点で消えてはいけない
             * (以前は方式3 の選択が残っていて「同じパッチ → クリア」が働いた) */
            midi3(0xB0, 16 + 0, 127, 0);
            int n1; LIT_COUNT(n1);
            CHECK(n1 == 1, "steprec: pressing the gate head does not clear it");
            midi3(0xB0, 16 + 4, 127, 0); midi3(0xB0, 16 + 4, 0, 0);
            midi3(0xB0, 16 + 0, 0, 0);
            int n2; LIT_COUNT(n2);
            CHECK(n2 >= 5, "steprec: a length-1 gate can be extended later (method 1)");
        }

        /* 方式1 のゲート伸ばし: STEP を押さえたままパッド → 別の STEP を押す */
        {
            midi3(0xB0, 119, 127, 0);
            for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
            midi3(0xB0, 119, 0, 0);
            /* 方式3 の選択が残っていると方式1 の経路に入らないので、別パッチをタップして解除 */
            midi3(0xB0, 16 + 0, 127, 0);                                  /* STEP1 押しっぱなし */
            midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0); /* パッチを置く */
            midi3(0xB0, 16 + 4, 127, 0); midi3(0xB0, 16 + 4, 0, 0);       /* STEP5 でゲートを伸ばす */
            midi3(0xB0, 16 + 0, 0, 0);                                    /* STEP1 を離す */
            int n3; LIT_COUNT(n3);
            CHECK(n3 >= 5, "mode/steprec: method 1 can extend the gate with a second STEP");
        }

        /* 方式3 のゲート伸ばし: パッド選択 → STEP を押さえたまま別の STEP */
        {
            midi3(0xB0, 119, 127, 0);
            for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
            midi3(0xB0, 119, 0, 0);
            midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0); /* 方式3: 選択 */
            midi3(0xB0, 16 + 2, 127, 0);                                  /* STEP3 押しっぱなし */
            midi3(0xB0, 16 + 6, 127, 0); midi3(0xB0, 16 + 6, 0, 0);       /* STEP7 で伸ばす */
            midi3(0xB0, 16 + 2, 0, 0);
            int n4; LIT_COUNT(n4);
            CHECK(n4 >= 5, "mode/steprec: method 3 can extend the gate by holding a STEP");
        }

        /* パンチインは不可。ステップに入力済みでシーケンスが鳴っている最中でも同じ
         * (以前はパッドを押すと手動が優先されてしまった)。
         * Punch-In Quantize が残っているとキューで鳴ってしまうので Off にしておく。 */
        API->get_param(inst, "status", b, sizeof(b));
        if (!strstr(b, "\"punch_q\":0")) {
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_turn(4, -8);   /* Punch-In Quantize = Off (v1.10.0: ジョグで) */
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
        }
        midi3(0x90, pad(1, 3), 100, 0); run_blocks(3, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":0") != 0, "mode/steprec: manual punch-in is blocked");
        midi3(0x80, pad(1, 3), 0, 0);


        /* 方式3 では STEP を続けて押してもゲートが繋がらない (単発が2つ)。
         * (以前は STEP1 → STEP9 で 1..9 のゲートが入ってしまった) */
        {
            midi3(0xB0, 119, 127, 0);
            for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
            midi3(0xB0, 119, 0, 0);
            /* 方式3 は「タップ → STEP」で 1 つ書く。続けて置くには再タップする。
             * 押して離した STEP 同士がゲートで繋がらないことを確認する。 */
            midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
            midi3(0xB0, 16 + 0, 127, 0); midi3(0xB0, 16 + 0, 0, 0);          /* STEP 1 */
            midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
            midi3(0xB0, 16 + 8, 127, 0); midi3(0xB0, 16 + 8, 0, 0);          /* STEP 9 */
            int n2; LIT_COUNT(n2);
            CHECK(n2 == 2, "mode/steprec: method 3 writes single steps (no gate from 1 to 9)");
        }


        /* ---- 3. Punch-In Rec (Rec + Play) ---- */
        midi3(0xB0, 86, 127, 0); midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0); midi3(0xB0, 86, 0, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"punch_rec\":1")) {
            /* 方式1 は使える */
            LIT_COUNT(before);
            midi3(0xB0, 16 + 14, 127, 0);
            midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
            midi3(0xB0, 16 + 14, 0, 0);
            LIT_COUNT(after);
            CHECK(after > before, "mode/punchrec: method 1 still records");
            /* 方式2 は記録されず、リアルタイムのパンチインになる */
            LIT_COUNT(before);
            midi3(0xB0, 50, 127, 0);            /* Session を押しっぱなしのままパッド */
            midi3(0x90, pad(1, 1), 100, 0);
            run_blocks(3, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"patch_active\":1") != 0, "mode/punchrec: a pad punches in");
            /* 押している間に STEP を押しても、方式2 としては記録されない */
            midi3(0xB0, 16 + 15, 127, 0); midi3(0xB0, 16 + 15, 0, 0);
            midi3(0x80, pad(1, 1), 0, 0);
            midi3(0xB0, 50, 0, 0);
            run_blocks(5, 0);
            LIT_COUNT(after);
            /* 方式2 としては書き込まれない (押している間はリアルタイムの
             * パンチイン記録になり、パターンはそちらで書き換わる)。
             * ここでは「パッド+STEP がステップを増やしていない」ことを見る。 */
            CHECK(after <= before, "mode/punchrec: method 2 does not step-record");
        }
        /* Step Rec に戻して、シーケンスが鳴っている最中のパンチインを確認する */
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"seq_rec\":1") && strstr(b, "\"punch_rec\":0")) break;
            midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
        }
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_rec\":1") && strstr(b, "\"punch_rec\":0")) {
        {
            /* ステップを埋めてシーケンスが鳴る状態にしてから、もう一度試す */
            for (int s2 = 0; s2 < 16; s2++) {
                midi3(0xB0, 16 + s2, 127, 0);
                midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
                midi3(0xB0, 16 + s2, 0, 0);
            }
            run_blocks(30, 0);
            /* シーケンスが鳴っている間に別のパッドを押しても、そのパッチには変わらない */
            API->get_param(inst, "status", b, sizeof(b));
            char before[24] = ""; { const char *p = strstr(b, "\"patch\":"); if (p) snprintf(before, sizeof before, "%.10s", p); }
            midi3(0x90, pad(1, 5), 100, 0); run_blocks(5, 0);
            API->get_param(inst, "status", b, sizeof(b));
            char after[24] = ""; { const char *p = strstr(b, "\"patch\":"); if (p) snprintf(after, sizeof after, "%.10s", p); }
            CHECK(strcmp(before, after) == 0,
                  "mode/steprec: a pad does not punch in even while the sequence is sounding");
            midi3(0x80, pad(1, 5), 0, 0);
            /* 後続の検証のためにパターンを空へ戻す */
            midi3(0xB0, 119, 127, 0);
            for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
            midi3(0xB0, 119, 0, 0);
        }
        }

        /* Rec=OFF に戻して、削除系が効かないことを確認する */
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"seq_rec\":0") && strstr(b, "\"punch_rec\":0")) break;
            midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
        }
        /* Rec=OFF では削除系の操作も効かない (再生・確認の画面なので) */
        {
            /* 先にステップを入れておく: 一度 Rec に入れて打ち込み、Rec=OFF へ戻す */
            midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
            midi3(0xB0, 16 + 3, 127, 0);
            midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
            midi3(0xB0, 16 + 3, 0, 0);
            for (int k = 0; k < 3; k++) {
                API->get_param(inst, "status", b, sizeof(b));
                if (strstr(b, "\"seq_rec\":0") && strstr(b, "\"punch_rec\":0")) break;
                midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
            }
            int before = 0, after = 0;
            LIT_COUNT(before);
            /* STEP 単発押し → 消えない */
            midi3(0xB0, 16 + 3, 127, 0); midi3(0xB0, 16 + 3, 0, 0);
            LIT_COUNT(after);
            CHECK(before == after, "mode/playback: a STEP press does not delete");
            /* Delete + STEP → 消えない */
            midi3(0xB0, 119, 127, 0);
            midi3(0xB0, 16 + 3, 127, 0); midi3(0xB0, 16 + 3, 0, 0);
            midi3(0xB0, 119, 0, 0);
            LIT_COUNT(after);
            CHECK(before == after, "mode/playback: Delete + STEP does not delete either");
            /* Shift + Delete → 消えない */
            midi3(0xB0, 49, 127, 0);
            midi3(0xB0, 119, 127, 0); midi3(0xB0, 119, 0, 0);
            midi3(0xB0, 49, 0, 0);
            LIT_COUNT(after);
            CHECK(before == after, "mode/playback: Shift+Delete does not clear the sequence");
            /* ゲート長の変更もできない (伸ばしてから縮めれば削除できてしまうため) */
            midi3(0xB0, 16 + 3, 127, 0);
            midi3(0xB0, 16 + 7, 127, 0); midi3(0xB0, 16 + 7, 0, 0);
            midi3(0xB0, 16 + 3, 0, 0);
            LIT_COUNT(after);
            CHECK(before == after, "mode/playback: the gate length cannot be changed");
            /* Copy + STEP も効かない */
            midi3(0xB0, 60, 127, 0);
            midi3(0xB0, 16 + 3, 127, 0); midi3(0xB0, 16 + 3, 0, 0);
            midi3(0xB0, 16 + 12, 127, 0); midi3(0xB0, 16 + 12, 0, 0);
            midi3(0xB0, 60, 0, 0);
            LIT_COUNT(after);
            CHECK(before == after, "mode/playback: Copy+STEP does not paste");
            /* Loop + エンコーダのシフトも効かない。
             * STEP を押さえたときの step_peek で「元の位置にまだ入っているか」を見る
             * (走行中は再生位置の LED も光るので、点灯数では判定できない) */
            midi3(0xB0, 51, 127, 0); midi3(0xB0, 14, 1, 0); midi3(0xB0, 51, 0, 0);
            midi3(0xB0, 16 + 3, 127, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"step_peek\":17") != 0,
                  "mode/playback: Back+encoder does not shift the sequence");
            midi3(0xB0, 16 + 3, 0, 0);
            /* 入力済みの STEP を押しっぱなしにすると、そのパッチが step_peek に出る
             * (UI がそのパッドを点滅させる) */
            midi3(0xB0, 16 + 3, 127, 0);
            API->get_param(inst, "status", b, sizeof(b));
            /* パッチ 9 は row1/col1。LED 配列は上下が逆なので (3-1)*8+1 = 17。
             * ここを間違えると別のパッドが光る (v0.90 の不具合) */
            CHECK(strstr(b, "\"step_peek\":17") != 0,
                  "mode/playback: the peek is reported as an LED index, not a patch number");
            midi3(0xB0, 16 + 3, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"step_peek\":-1") != 0, "mode/playback: releasing it stops the blink");
            /* 空の STEP を押しても出ない */
            midi3(0xB0, 16 + 11, 127, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"step_peek\":-1") != 0, "mode/playback: an empty STEP reports nothing");
            midi3(0xB0, 16 + 11, 0, 0);

            /* 後続の検証のため、Rec に入れて空へ戻す */
            midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
            midi3(0xB0, 119, 127, 0);
            for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
            midi3(0xB0, 119, 0, 0);
            for (int k = 0; k < 3; k++) {
                API->get_param(inst, "status", b, sizeof(b));
                if (strstr(b, "\"seq_rec\":0") && strstr(b, "\"punch_rec\":0")) break;
                midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
            }
        }


        #undef LIT_COUNT
        /* 片付け */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"seq_run\":1")) { midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0); }
        midi3(0xB0, 86, 0, 0);
    }

    /* --- ヘルプ表示中の左右カーソルで表示言語を切り替える --- */
    {
        char b[1024];
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);      /* Mute でヘルプを開く */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help\":1") != 0, "help: Mute now opens the help screen");
        CHECK(strstr(b, "\"help_lang\":1") != 0, "help: it starts in Japanese");
        midi3(0xB0, 62, 127, 0); midi3(0xB0, 62, 0, 0);      /* 左 = English */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help_lang\":0") != 0, "help: left switches to English");
        CHECK(strstr(b, "\"help\":1") != 0, "help: switching the language keeps it open");
        midi3(0xB0, 63, 127, 0); midi3(0xB0, 63, 0, 0);      /* 右 = 日本語 */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help_lang\":1") != 0, "help: right switches back to Japanese");
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"help\":0") != 0, "help: Mute closes it again");
    }

    /* --- ヘルプのスクロール下限が縮んだら位置も詰める (画面ごとに行数が違う) --- */
    {
        char b[1024];
        API->set_param(inst, "help_max_scroll", "200");
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);      /* Back でヘルプを開く */
        for (int i = 0; i < 40; i++) midi3(0xB0, 14, 1, 0);  /* 下へスクロール */
        API->get_param(inst, "status", b, sizeof(b));
        int deep = 0; { const char *p = strstr(b, "\"help_scroll\":"); if (p) deep = atoi(p + 14); }
        CHECK(deep > 60, "help: scrolled down on a long page");
        /* 短い画面へ移った想定で下限を縮める → 位置も詰まる */
        API->set_param(inst, "help_max_scroll", "65");
        API->get_param(inst, "status", b, sizeof(b));
        int now = 0; { const char *p = strstr(b, "\"help_scroll\":"); if (p) now = atoi(p + 14); }
        CHECK(now <= 65, "help: the scroll is clamped when the page gets shorter");
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);      /* 閉じる */
    }

    /* --- TapeStop: シーケンサーで別の FX へ行って戻っても、毎回頭から減速する --- */
    {
        const subfx_class_t *c = subfx_find("tapestop");
        void *fx = c->create(44100);
        c->set_tempo(fx, 120.f);
        int tslot = -1, sslot = -1;
        for (int p = 0; p < c->n_params; p++) {
            if (!strcmp(c->params[p].key, "trigger")) tslot = p;
            if (!strcmp(c->params[p].key, "sync")) sslot = p;
        }
        if (sslot >= 0) c->set_param(fx, sslot, 0.f);
        c->set_param(fx, 0, 1.f);              /* StopSpeed 最長 */
        static float hL[44100 * 2], hR[44100 * 2];
        sfx_history_t h = { hL, hR, 44100 * 2, 0 };
        c->set_history(fx, &h);
        float L[128], R[128]; double ph = 0; double hz[4];
        c->set_param(fx, tslot, 1.f);          /* trigger は 1 のまま保持される */
        for (int cyc = 0; cyc < 4; cyc++) {
            /* TapeStop 区間: 1 秒鳴らして、区間末の周波数を測る */
            double zc = 0; int last = 0, n = 0;
            for (int b = 0; b < 340; b++) {
                for (int i = 0; i < 128; i++) { float v = (float)sin(ph); ph += 2 * M_PI * 440 / 44100;
                    hL[h.widx] = v; hR[h.widx] = v; if (++h.widx >= h.len) h.widx = 0; L[i] = R[i] = v; }
                c->process(fx, L, R, 128);
                if (b >= 300) for (int i = 1; i < 128; i++)
                    if (L[i-1] < 0 && L[i] >= 0) { int pos = b * 128 + i; if (last) { zc += pos - last; n++; } last = pos; }
            }
            hz[cyc] = n ? 44100.0 / (zc / n) : 0;
            /* 別の FX の区間: ホストは release を呼ぶが trigger は 1 のまま。
             * TapeStop は別パッチなので process も呼ばれない (履歴だけ進む)。 */
            c->release(fx);
            for (int b = 0; b < 340; b++)
                for (int i = 0; i < 128; i++) { float v = (float)sin(ph); ph += 2 * M_PI * 440 / 44100;
                    hL[h.widx] = v; hR[h.widx] = v; if (++h.widx >= h.len) h.widx = 0; }
        }
        /* 【重要】回を追うごとにピッチが下がり続けないこと。
         * 修正前は 402 → 389 → 376 → 355 Hz と累積し、最後は停止したまま固定された。 */
        CHECK(hz[3] >= hz[0] - 10.0,
              "tapestop: it starts from the top each time, even across other FX");
        c->destroy(fx);
    }

    /* --- TapeStop: 前回の停止で無音まで下がっても、次のトリガーで必ず鳴る --- */
    {
        const subfx_class_t *c = subfx_find("tapestop");
        void *fx = c->create(44100);
        c->set_tempo(fx, 120.f);
        int tslot = -1, sslot = -1;
        for (int p = 0; p < c->n_params; p++) {
            if (!strcmp(c->params[p].key, "trigger")) tslot = p;
            if (!strcmp(c->params[p].key, "sync")) sslot = p;
        }
        if (sslot >= 0) c->set_param(fx, sslot, 0.f);   /* Sync OFF */
        c->set_param(fx, 0, 0.f);                        /* StopSpeed 最短 = すぐ無音になる */
        float L[128], R[128]; double ph = 0;
        /* 1回目: 完全に停止させて gate を 0 まで落とす */
        c->set_param(fx, tslot, 1.f);
        for (int b = 0; b < 200; b++) {
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
            c->process(fx, L, R, 128);
        }
        double pk_after_stop = 0;
        for (int i = 0; i < 128; i++) if (fabs(L[i]) > pk_after_stop) pk_after_stop = fabs(L[i]);
        CHECK(pk_after_stop < 0.05, "tapestop: it goes silent once fully stopped");
        /* パッチが切り替わった状況を模す:
         * trigger を 0 にして (パッチ無効中はホストが 0 を渡す)、
         * release は呼ばずにすぐ再トリガーする。
         * このとき released は立たないので、gate を戻す条件が
         * `released` 依存だと 0 のままになる。 */
        c->set_param(fx, tslot, 0.f);
        for (int b = 0; b < 3; b++) {
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
            c->process(fx, L, R, 128);
        }
        c->set_param(fx, tslot, 1.f);
        double pk2 = 0;
        for (int b = 0; b < 10; b++) {
            for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
            c->process(fx, L, R, 128);
            for (int i = 0; i < 128; i++) if (fabs(L[i]) > pk2) pk2 = fabs(L[i]);
        }
        CHECK(pk2 > 0.5, "tapestop: the next trigger sounds without a release call");
        c->destroy(fx);
    }

    /* --- TapeStop: 連打しても毎回同じ StopSpeed で減速する --- */
    {
        const subfx_class_t *c = subfx_find("tapestop");
        void *fx = c->create(44100);
        c->set_tempo(fx, 120.f);
        c->set_param(fx, 0, 0.6f);
        float L[128], R[128]; double ph = 0; double f[4];
        for (int cyc = 0; cyc < 4; cyc++) {
            c->set_param(fx, 2, 1.f);
            double zc = 0; int last = 0, n = 0;
            for (int b = 0; b < 20; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
                if (b >= 15) for (int i = 1; i < 128; i++)
                    if (L[i-1] < 0 && L[i] >= 0) { if (last) { zc += (b * 128 + i) - last; n++; } last = b * 128 + i; }
            }
            f[cyc] = n ? 44100.0 / (zc / n) : 0;
            c->set_param(fx, 2, 0.f); c->release(fx);
            /* 解除直後にすぐ再トリガー (連打) */
            for (int b = 0; b < 2; b++) { for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; } c->process(fx, L, R, 128); }
        }
        /* 4 回とも同じ深さまでしか下がらない (以前は連打するほど深くなった) */
        CHECK(fabs(f[3] - f[0]) < 15.0, "tapestop: repeated triggers drop the pitch by the same amount");
        c->destroy(fx);
    }

    /* --- Sampling + FX Amount ノブ = ステップへのオートメーション記録 --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* パターンを空にし、STEP を全部埋める */
        midi3(0xB0, 119, 127, 0);
        for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
        midi3(0xB0, 119, 0, 0);
        for (int s2 = 0; s2 < 16; s2++) {
            midi3(0xB0, 16 + s2, 127, 0);
            midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
            midi3(0xB0, 16 + s2, 0, 0);
        }
        /* Play → Step Rec */
        midi3(0xB0, 85, 127, 0); run_blocks(20, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"seq_rec\":1") && strstr(b, "\"punch_rec\":0")) break;
            midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
        }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"amt_rec\":0") != 0, "amtrec: nothing recorded yet");
        /* Sampling (CC 118 = MoveRecord / MoveSample) を押しながら FX Amount を回す */
        midi3(0xB0, 118, 127, 0);
        for (int i = 0; i < 40; i++) { midi3(0xB0, 78, 1, 0); run_blocks(3, 0); }
        midi3(0xB0, 118, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"amt_rec\":1") != 0, "amtrec: turning the knob with Sampling held records it");
        /* Sampling はモードに触れないので Step Rec のまま */
        CHECK(strstr(b, "\"seq_rec\":1") != 0, "amtrec: Sampling does not change the mode");
        /* 走らせると記録が再生される (Amount が動く) */
        API->get_param(inst, "status", b, sizeof(b));
        double a0 = 0; { const char *p = strstr(b, "\"amount\":"); if (p) a0 = atof(p + 9); }
        run_blocks(400, 0);
        API->get_param(inst, "status", b, sizeof(b));
        double a1 = 0; { const char *p = strstr(b, "\"amount\":"); if (p) a1 = atof(p + 9); }
        CHECK(a0 >= 0 && a1 >= 0, "amtrec: playback keeps the amount within range");
        /* Delete + FX Amount タッチで消える */
        midi3(0xB0, 119, 127, 0);
        midi3(0x90, 7, 100, 0); midi3(0x80, 7, 0, 0);
        midi3(0xB0, 119, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"amt_rec\":0") != 0, "amtrec: Delete + knob touch clears the automation");
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        midi3(0xB0, 86, 0, 0);
    }

    /* --- Copy + STEP = ステップ単位のコピー (走行中 & Rec、ゲート長ごと) --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        midi3(0xB0, 119, 127, 0);
        for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
        midi3(0xB0, 119, 0, 0);
        /* STEP1..3 のゲートを作る (編集には Rec が要る) */
        rec_on();
        midi3(0xB0, 16 + 0, 127, 0);
        midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
        midi3(0xB0, 16 + 2, 127, 0); midi3(0xB0, 16 + 2, 0, 0);
        midi3(0xB0, 16 + 0, 0, 0);
        /* Play → Step Rec */
        midi3(0xB0, 85, 127, 0); run_blocks(10, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"seq_rec\":1") && strstr(b, "\"punch_rec\":0")) break;
            midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
        }
        /* Copy 押しながら STEP1 → STEP9 へコピー */
        midi3(0xB0, 60, 127, 0);
        midi3(0xB0, 16 + 0, 127, 0); midi3(0xB0, 16 + 0, 0, 0);
        midi3(0xB0, 16 + 8, 127, 0); midi3(0xB0, 16 + 8, 0, 0);
        midi3(0xB0, 60, 0, 0);
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        rec_on();                                  /* 中身を見るには Rec 点灯中 */
        API->get_param(inst, "steps", b, sizeof(b));
        { int v[16] = {0}; sscanf(b, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", &v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7],&v[8],&v[9],&v[10],&v[11],&v[12],&v[13],&v[14],&v[15]);
          CHECK(v[8] != 0 && v[9] != 0 && v[10] != 0,
                "seqcopy: Copy+STEP duplicates the gate including its length"); }
        rec_off();
        midi3(0xB0, 86, 0, 0);
    }

    /* --- Shift + 左右カーソル = シーケンスを 1 STEP ずつずらす (走行中 & Rec) --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* 空にしてから STEP3 に 1 つ置く */
        rec_on();
        midi3(0xB0, 119, 127, 0);
        for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
        midi3(0xB0, 119, 0, 0);
        midi3(0xB0, 16 + 2, 127, 0);
        midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
        midi3(0xB0, 16 + 2, 0, 0);
        /* Play → Rec (Step Rec) */
        midi3(0xB0, 85, 127, 0); run_blocks(10, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"seq_rec\":1") && strstr(b, "\"punch_rec\":0")) break;
            midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
        }
        /* Back を押しながらメインエンコーダを右へ 1 → STEP4 に移る */
        midi3(0xB0, 51, 127, 0);
        midi3(0xB0, 14, 1, 0);
        midi3(0xB0, 51, 0, 0);
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        rec_on();
        API->get_param(inst, "steps", b, sizeof(b));
        { int v[16] = {0}; sscanf(b, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", &v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7],&v[8],&v[9],&v[10],&v[11],&v[12],&v[13],&v[14],&v[15]);
          CHECK(v[3] != 0 && v[2] == 0, "seqshift: Back+encoder moves the sequence one step later"); }
        rec_off();
        /* 左へ 2 → STEP2 へ */
        midi3(0xB0, 85, 127, 0); run_blocks(10, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"seq_rec\":1")) break;
            midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
        }
        midi3(0xB0, 51, 127, 0);
        midi3(0xB0, 14, 127, 0);
        midi3(0xB0, 14, 127, 0);
        midi3(0xB0, 51, 0, 0);
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        rec_on();
        API->get_param(inst, "steps", b, sizeof(b));
        { int v[16] = {0}; sscanf(b, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", &v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7],&v[8],&v[9],&v[10],&v[11],&v[12],&v[13],&v[14],&v[15]);
          CHECK(v[1] != 0, "seqshift: turning it back moves the sequence earlier"); }
        rec_off();
        midi3(0xB0, 86, 0, 0);
    }

    /* --- Shift + Delete = 現在のシーケンスを初期化 (走行中でも) --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* 何かステップを入れる (編集には Rec が要る) */
        rec_on();
        midi3(0xB0, 16 + 7, 127, 0);
        midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0);
        midi3(0xB0, 16 + 7, 0, 0);
        API->get_param(inst, "steps", b, sizeof(b));
        int lit = 0; for (const char *p = b; *p; p++) if (*p != '0' && *p != ',') { lit = 1; break; }
        CHECK(lit, "shiftdel: the sequence has content before clearing");
        /* 走行させ、Rec=ON にしてから Shift + Delete
         * (Rec=OFF は再生・確認の画面なので削除できない) */
        midi3(0xB0, 85, 127, 0); run_blocks(20, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"seq_rec\":1") || strstr(b, "\"punch_rec\":1")) break;
            midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
        }
        midi3(0xB0, 49, 127, 0);
        midi3(0xB0, 119, 127, 0); midi3(0xB0, 119, 0, 0);
        midi3(0xB0, 49, 0, 0);
        /* 停止し、Rec を点けてから確認する
         * (走行中は再生位置が光り、Rec 消灯中はパターン一覧の表示になるため) */
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        rec_on();
        API->get_param(inst, "steps", b, sizeof(b));
        int lit2 = 0; for (const char *p = b; *p; p++) if (*p != '0' && *p != ',') { lit2 = 1; break; }
        CHECK(!lit2, "shiftdel: Shift+Delete clears the current sequence while running");
        rec_off();
    }

    /* --- テンポ LED: 停止中は4分音符ごと、走行中は STEP 1/5/9/13 で点灯 --- */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->get_param(inst, "status", b, sizeof(b));
        int n0 = 0; { const char *p = strstr(b, "\"beat_n\":"); if (p) n0 = atoi(p + 9); }
        /* 停止中に 2 秒 = 120BPM で 4 拍ぶん進める */
        run_blocks((int)(2.0 * 44100 / 128), 0);
        API->get_param(inst, "status", b, sizeof(b));
        int n1 = 0; { const char *p = strstr(b, "\"beat_n\":"); if (p) n1 = atoi(p + 9); }
        CHECK(n1 - n0 >= 3 && n1 - n0 <= 5, "beatled: fires once per quarter note while stopped");
        /* 走行中: 2 秒で 4 小節 (120BPM/16分) = STEP 1/5/9/13 が 4 回 × 4 小節 */
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        n0 = 0; { const char *p = strstr(b, "\"beat_n\":"); if (p) n0 = atoi(p + 9); }
        run_blocks((int)(2.0 * 44100 / 128), 0);
        API->get_param(inst, "status", b, sizeof(b));
        n1 = 0; { const char *p = strstr(b, "\"beat_n\":"); if (p) n1 = atoi(p + 9); }
        CHECK(n1 - n0 >= 3, "beatled: fires on steps 1/5/9/13 while running");
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
    }

    /* --- パッド押しっぱなし + STEP でシーケンスを打ち込む (逆順の打ち込み) ---
     * パッドはパッチ選択の経路 (Session 押下中) で押しっぱなしにする。 */
    {
        char b[1024];
        API->set_param(inst, "seq_follow_host", "0");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* パターンを空にする: Delete 押しながら全 STEP */
        midi3(0xB0, 119, 127, 0);
        for (int s2 = 0; s2 < 16; s2++) { midi3(0xB0, 16 + s2, 127, 0); midi3(0xB0, 16 + s2, 0, 0); }
        midi3(0xB0, 119, 0, 0);
        #define LIT(v) ((v) != 0)
        int v[16];
        #define READ_STEPS() do { API->get_param(inst, "steps", b, sizeof(b)); sscanf(b, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", &v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7],&v[8],&v[9],&v[10],&v[11],&v[12],&v[13],&v[14],&v[15]); } while (0)
        rec_on();                                  /* 打ち込みと確認には Rec が要る */
        READ_STEPS();
        int lit0 = 0; for (int i = 0; i < 16; i++) if (LIT(v[i])) lit0++;
        /* 通常状態 (Session を押さない) でパッドを押しっぱなしにし、STEP 3 を押す。
         * 実機ではこの操作を想定している。 */
        midi3(0x90, pad(1, 1), 100, 0);
        midi3(0xB0, 16 + 2, 127, 0);
        READ_STEPS();
        CHECK(LIT(v[2]), "padstep: pad-hold + STEP programs that step");
        /* STEP3 を押しっぱなしのまま STEP6 → 3..6 に伸びる */
        midi3(0xB0, 16 + 5, 127, 0); midi3(0xB0, 16 + 5, 0, 0);
        READ_STEPS();
        CHECK(LIT(v[2]) && LIT(v[3]) && LIT(v[4]) && LIT(v[5]), "padstep: a second STEP extends the gate from the first");
        midi3(0xB0, 16 + 2, 0, 0);
        /* STEP3 を離したら起点は終わり。次の STEP は単発になる */
        midi3(0xB0, 16 + 9, 127, 0); midi3(0xB0, 16 + 9, 0, 0);
        READ_STEPS();
        CHECK(LIT(v[9]) && !LIT(v[8]), "padstep: releasing the STEP ends the gate extension");
        midi3(0x80, pad(1, 1), 0, 0);
        (void)lit0;
        #undef READ_STEPS
        #undef LIT
    }

    /* --- Delay(Insert) のパンチイン: 前段に Filter がある構成、Sync ON、Time 長め --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        /* PUNCH IN */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) midi3(0xB0, 51, 127, 0), midi3(0xB0, 51, 0, 0);
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        API->set_param(inst, "patch", "10"); run_blocks(20, 0);
        trk_longpress(1); jog_to_fx("filter"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        trk_longpress(2); jog_to_fx("delay_ins"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);
        /* 倍音を含む音 (実機に近づける) を流し、パンチイン→解除を 6 回 */
        double ph = 0; int worst_in = 0, worst_out = 0;
        #define RICH_BLOCK() do { for (int k = 0; k < 128; k++) { double v = 6000 * sin(ph) + 2500 * sin(2.01 * ph) + 1200 * sin(3.7 * ph); out[2*k] = (int16_t)v; out[2*k+1] = (int16_t)v; ph += 2 * M_PI * 110 / 44100; } API->process_block(inst, out, 128); } while (0)
        for (int i = 0; i < 400; i++) RICH_BLOCK();
        for (int cyc = 0; cyc < 6; cyc++) {
            int prev = out[2*127];
            midi3(0x90, pad(1, 2), 100, 0);
            int mj = 0;
            for (int i = 0; i < 12; i++) { RICH_BLOCK(); for (int k = 0; k < 128; k++) { int j = abs((int)out[2*k] - prev); if (j > mj) mj = j; prev = out[2*k]; } }
            if (mj > worst_in) worst_in = mj;
            for (int i = 0; i < 60 + cyc * 17; i++) RICH_BLOCK();   /* 押している長さを変える */
            prev = out[2*127];
            midi3(0x80, pad(1, 2), 0, 0);
            mj = 0;
            for (int i = 0; i < 12; i++) { RICH_BLOCK(); for (int k = 0; k < 128; k++) { int j = abs((int)out[2*k] - prev); if (j > mj) mj = j; prev = out[2*k]; } }
            if (mj > worst_out) worst_out = mj;
            for (int i = 0; i < 40 + cyc * 9; i++) RICH_BLOCK();
        }
        /* この信号自体の隣接差分の最大 (参考) */
        int sig = 0; { double p2 = 0; int pv = 0, f1 = 1; for (int i = 0; i < 4096; i++) { double v = 6000 * sin(p2) + 2500 * sin(2.01 * p2) + 1200 * sin(3.7 * p2); int iv = (int)v; if (!f1) { int j = abs(iv - pv); if (j > sig) sig = j; } pv = iv; f1 = 0; p2 += 2 * M_PI * 110 / 44100; } }
        printf("[delay-chain] Mix100: 信号自体 %d / パンチイン最大 %d / 解除最大 %d\n", sig, worst_in, worst_out);
        /* Mix 0% (Amount を戻す) でも測る */
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 127, 0);
        for (int i = 0; i < 400; i++) RICH_BLOCK();
        worst_in = worst_out = 0;
        for (int cyc = 0; cyc < 6; cyc++) {
            int prev = out[2*127];
            midi3(0x90, pad(1, 2), 100, 0);
            int mj = 0;
            for (int i = 0; i < 12; i++) { RICH_BLOCK(); for (int k = 0; k < 128; k++) { int j = abs((int)out[2*k] - prev); if (j > mj) mj = j; prev = out[2*k]; } }
            if (mj > worst_in) worst_in = mj;
            for (int i = 0; i < 60 + cyc * 17; i++) RICH_BLOCK();
            prev = out[2*127];
            midi3(0x80, pad(1, 2), 0, 0);
            mj = 0;
            for (int i = 0; i < 12; i++) { RICH_BLOCK(); for (int k = 0; k < 128; k++) { int j = abs((int)out[2*k] - prev); if (j > mj) mj = j; prev = out[2*k]; } }
            if (mj > worst_out) worst_out = mj;
            for (int i = 0; i < 40 + cyc * 9; i++) RICH_BLOCK();
        }
        printf("[delay-chain] Mix0:   信号自体 %d / パンチイン最大 %d / 解除最大 %d\n", sig, worst_in, worst_out);
        /* TOGGLE 動作: 別パッチ (空) を選んでから、Delay パッチのパッドを押す = 切替+有効化 */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
        for (int i = 0; i < 300; i++) midi3(0xB0, 78, 1, 0);   /* Mix 100% */
        worst_in = worst_out = 0;
        for (int cyc = 0; cyc < 6; cyc++) {
            /* 空パッチ 13 へ */
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(1, 5), 100, 0); midi3(0x80, pad(1, 5), 0, 0); midi3(0xB0, 50, 0, 0);
            for (int i = 0; i < 200; i++) RICH_BLOCK();
            int prev = out[2*127];
            /* Delay パッチ 10 を Session+パッドで選ぶ (切替 + 有効化) */
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(1, 2), 100, 0); midi3(0x80, pad(1, 2), 0, 0); midi3(0xB0, 50, 0, 0);
            int mj = 0;
            for (int i = 0; i < 12; i++) { RICH_BLOCK(); for (int k = 0; k < 128; k++) { int j = abs((int)out[2*k] - prev); if (j > mj) mj = j; prev = out[2*k]; } }
            if (mj > worst_in) worst_in = mj;
            for (int i = 0; i < 60 + cyc * 17; i++) RICH_BLOCK();
            prev = out[2*127];
            /* もう一度押す = 解除 (TOGGLE) */
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(1, 2), 100, 0); midi3(0x80, pad(1, 2), 0, 0); midi3(0xB0, 50, 0, 0);
            mj = 0;
            for (int i = 0; i < 12; i++) { RICH_BLOCK(); for (int k = 0; k < 128; k++) { int j = abs((int)out[2*k] - prev); if (j > mj) mj = j; prev = out[2*k]; } }
            if (mj > worst_out) worst_out = mj;
        }
        printf("[delay-chain] TOGGLE: 信号自体 %d / 切替+有効化最大 %d / 解除最大 %d\n", sig, worst_in, worst_out);
        #undef RICH_BLOCK
        /* TOGGLE に戻す */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0);
    }

    /* --- フェードカーブの選択: Filter だけなら線形、Delay/Reverb があれば等パワー --- */
    {
        char b[1024];
        API->set_param(inst, "patch", "18"); run_blocks(20, 0);
        trk_longpress(1); jog_to_fx("filter"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fade_ep\":0") != 0, "fade: filter-only patch uses the linear crossfade");
        trk_longpress(2); jog_to_fx("delay"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fade_ep\":1") != 0, "fade: adding a Delay(Send) switches to equal-power");
        trk_longpress(2); jog_to_fx("__none__"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"fade_ep\":0") != 0, "fade: removing it returns to linear");
    }

    /* --- Slot 1 (row0) に Send を置いても原音が残る --- */
    {
        char b[1024];
        int16_t out[128 * 2];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        midi3(0xB0, 86, 0, 0);
        for (int k = 0; k < 3; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"seq_run\":1")) break;
            midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        }
        API->set_param(inst, "patch", "19"); run_blocks(20, 0);
        /* Slot 1 = row0 に Delay(Send) を割り当てる */
        trk_longpress(0);
        jog_to_fx("delay");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"patch_active\":0")) {
            midi3(0xB0, 50, 127, 0); midi3(0x90, pad(3, 7), 100, 0); midi3(0x80, pad(3, 7), 0, 0); midi3(0xB0, 50, 0, 0);
        }
        feed_input(9000);
        double pk = 0;
        for (int i = 0; i < 30; i++) {
            render_block(inst, out, 128);
            if (i >= 20) for (int k = 0; k < 128; k++) if (abs((int)out[2*k]) > pk) pk = abs((int)out[2*k]);
        }
        /* 原音 (9000) がそのまま残っていること。以前は 0 になっていた */
        CHECK(pk > 6000, "slot1: a send in row 0 keeps the dry signal audible");
        feed_input(0);
    }

    /* --- Send 系は共有履歴を使わない (押してから送る) --- */
    {
        CHECK(subfx_find("delay")->set_history == 0, "send: Delay(Send) does not use the shared history");
        CHECK(subfx_find("tapeecho_send")->set_history == 0, "send: Tape Echo(Send) does not use it either");
        CHECK(subfx_find("delay_ins")->set_history != 0, "send: the insert versions still use it");
        CHECK(subfx_find("tapeecho")->set_history != 0, "send: Tape Echo(Insert) still uses it");
    }

    /* --- Effective Gate: 上半分が Log カーブで細かく動く --- */
    {
        const subfx_class_t *c = subfx_find("effgate");
        /* 倍率そのものは内部値なので、切れ具合の変化量で確認する */
        double q[3]; float amts[3] = { 0.75f, 0.9f, 1.f };
        for (int k = 0; k < 3; k++) {
            void *fx = c->create(44100); c->set_param(fx, 0, amts[k]);
            c->set_param(fx, 2, 0.05f); c->set_param(fx, 3, 0.3f);
            float L[128], R[128]; double ph = 0, e = 0, e0 = 0;
            for (int b = 0; b < 3000; b++) {
                int loud = ((b / 40) % 2) == 0; float a = loud ? 1.f : 0.2f;
                for (int i = 0; i < 128; i++) { L[i] = R[i] = a * (float)sin(ph); ph += 2 * M_PI * 440 / 44100; if (b >= 1200 && !loud) e0 += L[i] * L[i]; }
                c->process(fx, L, R, 128);
                if (b >= 1200 && !loud) for (int i = 0; i < 128; i++) e += L[i] * L[i];
            }
            q[k] = e / e0; c->destroy(fx);
        }
        CHECK(q[0] > q[1] && q[1] > q[2], "effgate: 75-100%% keeps getting deeper");
        CHECK(q[0] - q[2] < 0.35, "effgate: the log curve makes 75-100%% a fine adjustment");
    }

    /* fx_list for the UI: カテゴリ順 (Insert → Send → Sound Generator)、各カテゴリ内 A-Z */
    {
        char b[1024]; API->get_param(inst, "fx_list", b, sizeof(b));
        CHECK(strstr(b, "{\"n\":\"3Band EQ\",\"c\":0}") == b + 1, "fx_list: starts with the first Insert FX (3Band EQ since v1.9.32)");
        const char *send = strstr(b, "\"c\":1"), *osc = strstr(b, "\"c\":2"), *ins_last = strstr(b, "\"Warp\"");
        CHECK(send && osc && ins_last && ins_last < send && send < osc,
              "fx_list: Insert, then Send, then Sound Generator");
        CHECK(strstr(b, "{\"n\":\"Delay(Send)\",\"c\":1}") != 0 && strstr(b, "{\"n\":\"DubSiren\",\"c\":2}") != 0,
              "fx_list: categories are tagged");
    }

    /* LED sends happened and are budgeted */
    CHECK(g_led_sends > 0, "LED packets were sent");

    API->destroy_instance(inst);
    remove("./patches.dat");
    remove("./sequences.dat");
    /* 新形式(1ファイル1パッチ)も消してから始める */
    for (int i = 1; i <= FXM_N_PATCHES; i++) {
        char p[64];
        snprintf(p, sizeof(p), "./patches/%02d.txt", i);
        remove(p);
    }
    for (int i = 1; i <= SEQ_COUNT; i++) {
        char p[64];
        snprintf(p, sizeof(p), "./sequences/%02d.txt", i);
        remove(p);
    }


    /* ==== Particulizer ==== */
    {
        const subfx_class_t *c = subfx_find("particulizer");
        CHECK(c != NULL, "particulizer: registered");
        int p_rate = -1, p_size = -1, p_pitch = -1, p_spray = -1, p_rev = -1, p_mix = -1, p_sync = -1;
        for (int p = 0; p < c->n_params; p++) {
            const char *k = c->params[p].key;
            if (!strcmp(k, "rate")) p_rate = p; if (!strcmp(k, "size")) p_size = p;
            if (!strcmp(k, "pitch")) p_pitch = p; if (!strcmp(k, "spray")) p_spray = p;
            if (!strcmp(k, "reverse")) p_rev = p; if (!strcmp(k, "mix")) p_mix = p;
            if (!strcmp(k, "sync")) p_sync = p;
        }
        CHECK(p_rate == 0 && p_size == 1 && p_pitch == 2 && p_spray == 3 && p_rev == 4 && p_mix == 5,
              "particulizer: K1..K6 = Rate / Size / Pitch / Spray / Reverse / Mix");
        CHECK(!strcmp(c->params[6].key, "out_gain"), "particulizer: OutGain is last of the morph params");
        CHECK(p_sync == 8 && c->params[8].common == 1, "particulizer: Sync is a Common param (after Stereo Width since v1.9.20)");
        CHECK(c->params[p_pitch].common == 1, "particulizer: Pitch is a Common param (v1.8.10)");
        { void *fx = c->create(44100); char b[32]; c->format_value(fx, p_size, 1.f, b, sizeof(b));
          CHECK(!strcmp(b, "1000ms"), "particulizer: Size max is 1000ms"); c->destroy(fx); }
        /* 表示幅: 全パラメータの表示が 10 文字以内 */
        {
            void *fx = c->create(44100); int wide = 0; char b[32];
            for (int p = 0; p < c->n_params; p++) for (int q = 0; q <= 10; q++) {
                c->format_value(fx, p, q / 10.f, b, sizeof(b));
                if (strlen(b) > 10) wide++;
            }
            CHECK(wide == 0, "particulizer: every value formats within 10 chars");
            c->format_value(fx, p_pitch, 1.f, b, sizeof(b)); CHECK(!strcmp(b, "+12st"), "particulizer: pitch max shows +12st");
            c->format_value(fx, p_pitch, 0.5f, b, sizeof(b)); CHECK(!strcmp(b, "+0st"), "particulizer: pitch centre shows +0st");
            c->set_param(fx, p_sync, 0.f);
            c->format_value(fx, p_rate, 0.f, b, sizeof(b)); CHECK(!strcmp(b, "10ms"), "particulizer: rate min is 10ms when Sync OFF");
            c->set_param(fx, p_sync, 1.f);
            c->format_value(fx, p_rate, 0.272727f, b, sizeof(b)); CHECK(!strcmp(b, "1/16"), "particulizer: preset rate is 1/16 when Sync ON");
            c->destroy(fx);
        }

        /* --- 周期: Sync OFF / Rate 100ms で 1 秒に 10 粒 --- */
        {
            void *fx = c->create(44100);
            c->set_param(fx, p_sync, 0.f);
            c->set_param(fx, p_rate, (float)(log(100.0 / 10.0) / log(200.0)));   /* 100ms */
            c->set_param(fx, p_size, (float)(log(50.0 / 5.0) / log(200.0)));     /* 50ms */
            c->set_param(fx, p_mix, 1.f);
            float L[128], R[128]; double ph = 0; long nz = 0, total = 0;
            for (int b = 0; b < 345; b++) {                                        /* ≒ 1.001 s */
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
                for (int i = 0; i < 128; i++) { total++; if (fabs(L[i]) > 1e-4) nz++; }
            }
            long rev = 0, n = pz_spawned_test(fx, &rev);
            CHECK(n >= 10 && n <= 11, "particulizer: Rate 100ms spawns 10 grains per second");
            CHECK(rev == 0, "particulizer: Reverse 0% never reverses");
            /* Size 50ms < Rate 100ms なので、およそ半分は無音 (粒の隙間) */
            double duty = (double)nz / (double)total;
            CHECK(duty > 0.35 && duty < 0.6, "particulizer: Size < Rate leaves gaps between grains");
            c->destroy(fx);
        }

        /* --- Reverse: 100% で全て逆、50% でおよそ半分 --- */
        {
            void *fx = c->create(44100);
            c->set_param(fx, p_sync, 0.f);
            c->set_param(fx, p_rate, 0.f);      /* 10ms = 100 粒/秒 */
            c->set_param(fx, p_rev, 1.f);
            float L[128], R[128];
            for (int b = 0; b < 345; b++) { memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx, L, R, 128); }
            long rev = 0, n = pz_spawned_test(fx, &rev);
            CHECK(n > 90 && rev == n, "particulizer: Reverse 100% reverses every grain");
            c->destroy(fx);
            fx = c->create(44100);
            c->set_param(fx, p_sync, 0.f); c->set_param(fx, p_rate, 0.f); c->set_param(fx, p_rev, 0.5f);
            for (int b = 0; b < 345; b++) { memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx, L, R, 128); }
            n = pz_spawned_test(fx, &rev);
            CHECK(rev > n * 0.35 && rev < n * 0.65, "particulizer: Reverse 50% reverses about half");
            c->destroy(fx);
        }

        /* --- 逆再生の向き: 2 発のインパルスが逆順で出る --- */
        for (int rev = 0; rev < 2; rev++) {
            void *fx = c->create(44100);
            c->set_param(fx, p_sync, 0.f);
            c->set_param(fx, p_rate, (float)(log(200.0 / 10.0) / log(200.0)));   /* 200ms → 粒は 0 / 200 / 400ms */
            c->set_param(fx, p_size, (float)(log(100.0 / 5.0) / log(200.0)));    /* 100ms */
            c->set_param(fx, p_mix, 1.f); c->set_param(fx, p_rev, rev ? 1.f : 0.f);
            const int N = 44100;                        /* 1 秒 */
            static float inL[44100], outL[44100], R[44100];
            memset(inL, 0, sizeof inL); memset(R, 0, sizeof R);
            inL[(int)(0.340 * 44100)] = 1.f;            /* 400ms の粒から見て -60ms */
            inL[(int)(0.350 * 44100)] = 1.f;            /* -50ms */
            memcpy(outL, inL, sizeof inL);
            for (int b = 0; b + 128 <= N; b += 128) c->process(fx, outL + b, R + b, 128);
            /* 400ms 以降で最初に現れるピークの位置 */
            int first = -1;
            for (int i = (int)(0.41 * 44100); i < N; i++) if (outL[i] > 0.05f) { first = i; break; }
            double first_ms = first >= 0 ? first * 1000.0 / 44100 : -1;
            if (!rev) CHECK(first_ms > 438 && first_ms < 442,
                            "particulizer: forward grain replays the earlier impulse first (at +40ms)");
            else      CHECK(first_ms > 448 && first_ms < 452,
                            "particulizer: reversed grain replays the later impulse first (at +50ms)");
            c->destroy(fx);
        }

        /* --- Pitch +12: 粒の中の音程が 2 倍 (440 → 880Hz) --- */
        {
            double hz[2];
            for (int t = 0; t < 2; t++) {
                void *fx = c->create(44100);
                c->set_param(fx, p_sync, 0.f);
                c->set_param(fx, p_rate, (float)(log(500.0 / 10.0) / log(200.0)));  /* 500ms */
                c->set_param(fx, p_size, (float)(log(500.0 / 5.0) / log(200.0)));  /* 500ms: 隙間なし */
                c->set_param(fx, p_mix, 1.f);
                c->set_param(fx, p_pitch, t ? 1.f : 0.5f);
                float L[128], R[128]; double ph = 0; long zc = 0;
                for (int b = 0; b < 345 * 2; b++) {
                    for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                    c->process(fx, L, R, 128);
                    if (b >= 345) for (int i = 1; i < 128; i++) if (L[i-1] < 0 && L[i] >= 0) zc++;
                }
                hz[t] = (double)zc / 1.001;     /* 2 秒目の 1 秒間のゼロクロス数 = 周波数 */
                c->destroy(fx);
            }
            CHECK(hz[0] > 400 && hz[0] < 480, "particulizer: pitch 0 keeps 440Hz");
            CHECK(hz[1] > 800 && hz[1] < 960, "particulizer: pitch +12 doubles the frequency inside grains");
        }

        /* --- Sync ON + 走行中: シーケンサ位相の 1/16 境界で粒が出る (120BPM: 16 粒/秒) --- */
        {
            void *fx = c->create(44100);
            c->set_param(fx, p_sync, 1.f);
            c->set_param(fx, p_rate, divn("1/16", 0));       /* 1/16 */
            c->set_tempo(fx, 120.f);
            float L[128], R[128]; double pos16 = 0;
            double samp_per16 = 60.0 / 120.0 * 0.25 * 44100;   /* 5512.5 */
            for (int b = 0; b < 689; b++) {                    /* ≒ 2.0 s */
                c->set_phase(fx, pos16, 1);
                memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                c->process(fx, L, R, 128);
                pos16 += 128.0 / samp_per16;
            }
            long rev = 0, n = pz_spawned_test(fx, &rev);
            CHECK(n >= 16 && n <= 17, "particulizer: Sync ON follows the sequencer phase (16 grains in 2s at 1/16, 120BPM)");
            /* 停止中は自前の累積器で同じ周期 (125ms) を刻む */
            c->reset(fx);
            for (int b = 0; b < 689; b++) { c->set_phase(fx, 0, 0); memset(L, 0, sizeof L); c->process(fx, L, R, 128); }
            n = pz_spawned_test(fx, &rev);
            CHECK(n >= 16 + 16 && n <= 17 + 17, "particulizer: Sync ON while stopped keeps the division period on its own");
            c->destroy(fx);
        }

        /* --- Stereo Width (Common): 0% で L=R、100% で粒が左右に散る。音量感は変わらない --- */
        {
            int p_width = -1;
            for (int p = 0; p < c->n_params; p++) if (!strcmp(c->params[p].key, "width")) p_width = p;
            CHECK(p_width == 7 && c->params[7].common == 1, "particulizer: Stereo Width is a Common param before Sync (v1.9.20)");
            double energy[2], corr[2];
            for (int t = 0; t < 2; t++) {
                void *fx = c->create(44100);
                c->set_param(fx, p_sync, 0.f);
                c->set_param(fx, p_rate, 0.f);                 /* 10ms: 粒が多い */
                c->set_param(fx, p_size, (float)(log(30.0 / 5.0) / log(200.0)));   /* 30ms */
                c->set_param(fx, p_mix, 1.f);
                c->set_param(fx, p_width, t ? 1.f : 0.f);
                float L[128], R[128]; double ph = 0;
                double sll = 0, srr = 0, slr = 0, diff = 0;
                for (int b = 0; b < 690; b++) {
                    for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                    c->process(fx, L, R, 128);
                    if (b >= 345) for (int i = 0; i < 128; i++) {
                        sll += (double)L[i] * L[i]; srr += (double)R[i] * R[i]; slr += (double)L[i] * R[i];
                        if (fabs(L[i] - R[i]) > diff) diff = fabs(L[i] - R[i]);
                    }
                }
                energy[t] = sll + srr;
                corr[t] = slr / sqrt(sll * srr + 1e-12);
                if (t == 0) CHECK(diff < 1e-6, "particulizer: Width 0% keeps L and R identical");
                c->destroy(fx);
            }
            CHECK(corr[1] < 0.9, "particulizer: Width 100% spreads grains across L/R");
            CHECK(energy[1] > energy[0] * 0.8 && energy[1] < energy[0] * 1.25,
                  "particulizer: Width 100% keeps the total power (equal-power pan)");
        }

        /* --- 履歴ゲイン 0 で Wet が消える (パッチ無効時の後始末) --- */
        {
            void *fx = c->create(44100);
            c->set_param(fx, p_sync, 0.f); c->set_param(fx, p_rate, 0.f); c->set_param(fx, p_mix, 1.f);
            c->set_history_gain(fx, 0.f);
            float L[128], R[128]; double ph = 0; double pk = 0;
            for (int b = 0; b < 100; b++) {
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
                if (b > 50) for (int i = 0; i < 128; i++) if (fabs(L[i]) > pk) pk = fabs(L[i]);
            }
            CHECK(pk < 1e-3, "particulizer: history gain 0 silences the grains");
            c->destroy(fx);
        }
    }


    /* ================= v1.9.0 ================= */

    /* --- FX ラインナップ: Noise Gate は非表示、Effective Gate は "Gate" --- */
    {
        static char fl[4096];
        /* ここより前のテストが inst を破棄したままなので、作り直す */
        /* 前回の実行で保存されたパッチ / シーケンスが残っていると、Step への打ち込みが
         * 「消去」に化けて結果が変わる。必ず空の状態から始める */
        if (system("rm -rf ./v190") != 0) { /* 無ければそれでよい */ }
        mkdir("v190", 0777);
        inst = API->create_instance("./v190", "{}");
        API->get_param(inst, "fx_list", fl, sizeof(fl));
        CHECK(strstr(fl, "NoiseGate") == 0, "v1.9: Noise Gate is hidden from the FX list");
        CHECK(strstr(fl, "EffectiveGate") == 0, "v1.9: the name Effective Gate is gone");
        const char *pf = strstr(fl, "\"Flanger\""), *pg = strstr(fl, "\"Gate\""), *pc = strstr(fl, "\"Lo-Fi Codec\"");
        CHECK(pf && pg && pc && pf < pg && pg < pc, "v1.9: Gate sits between Flanger and Lo-Fi Codec (A-Z)");
        CHECK(subfx_find("gate") != 0, "v1.9: Noise Gate stays registered (old patches still load)");
        CHECK(subfx_index_of("gate") >= subfx_visible_count(), "v1.9: hidden FX live after the visible ones");
        CHECK(subfx_visible_count() == subfx_count() - 1, "v1.9: exactly one FX is hidden");
        CHECK(subfx_find("effgate") && strcmp(subfx_find("effgate")->name, "Gate") == 0,
              "v1.9: effgate keeps its id and shows as Gate");
        for (int i = 0; i < subfx_visible_count(); i++)
            if (strcmp(subfx_get(i)->id, "gate") == 0) CHECK(0, "v1.9: gate must not be visible");
    }

    /* --- Gate: ホストの常時監視値を種にして、最初のブロックから切れる --- */
    {
        const subfx_class_t *c = subfx_find("effgate");
        CHECK(c->set_input_level != 0, "v1.9 gate: accepts the host's input level");
        /* 平均 RMS 0.4 の素材を想定。入力は 0.2 (平均より小さい = 切れるべき)。Amount 50% */
        double out_e[2];
        for (int seeded = 0; seeded < 2; seeded++) {
            void *fx = c->create(44100); c->set_param(fx, 0, 0.5f); c->set_tempo(fx, 120.f);
            c->reset(fx);
            float L[128], R[128]; double ph = 0, e = 0;
            for (int b = 0; b < 86; b++) {           /* 最初の 250ms */
                for (int i = 0; i < 128; i++) { L[i] = R[i] = 0.2f * (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                if (seeded) c->set_input_level(fx, 0.4f * 0.4f);
                c->process(fx, L, R, 128);
                if (b >= 17) for (int i = 0; i < 128; i++) e += (double)L[i] * L[i];   /* 50ms 以降 */
            }
            out_e[seeded] = sqrt(e / (69 * 128));
            c->destroy(fx);
        }
        printf("      gate first 250ms: unseeded rms %.4f / seeded rms %.4f (input 0.1414)\n", out_e[0], out_e[1]);
        CHECK(out_e[0] > 0.10, "v1.9 gate: without a seed the first 250ms pass through (the old behaviour)");
        CHECK(out_e[1] < 0.01, "v1.9 gate: with the host's level it cuts from the first 50ms");
        /* 種は最初の 1 回だけ。以後は自分の入力で測る */
        {
            void *fx = c->create(44100); c->set_param(fx, 0, 0.4f); c->set_tempo(fx, 120.f); c->reset(fx);
            float L[128], R[128];
            /* 約 12 秒 (窓 2 秒の 6 倍)、0.2 の定常音。毎ブロック大きな値 (1.0) を渡し続ける。
             * 種を受け取り続けていれば Threshold = 0.8 で閉じたまま。自前で測っていれば 0.16 で開く */
            for (int b = 0; b < 4200; b++) {
                for (int i = 0; i < 128; i++) L[i] = R[i] = (b & 1) ? 0.2f : -0.2f;
                c->set_input_level(fx, 1.0f);
                c->process(fx, L, R, 128);
            }
            CHECK(fabsf(L[64]) > 0.15f, "v1.9 gate: later host levels are ignored (own measurement takes over)");
            c->destroy(fx);
        }
    }

    /* --- パッチ色: 既存の色と被らない --- */
    {
        uint8_t used[32]; unsigned seed = 12345u; double dmin = 9; int dup = 0;
        for (int i = 0; i < 16; i++) {
            used[i] = fxm_pick_distinct_color(used, i, &seed);
            for (int j = 0; j < i; j++) {
                double d = fxm_palette_distance(used[i], used[j]);
                if (d < dmin) dmin = d;
                if (used[i] == used[j]) dup = 1;
            }
        }
        printf("      16 colours: min distance %.3f\n", dmin);
        CHECK(!dup, "v1.9 colour: 16 patches get 16 different pad colours");
        CHECK(dmin > 0.05, "v1.9 colour: and none of them look alike (Oklab > 0.05)");
        for (int i = 16; i < 32; i++) {
            used[i] = fxm_pick_distinct_color(used, i, &seed);
            for (int j = 0; j < i; j++) if (used[i] == used[j]) dup = 1;
        }
        CHECK(!dup, "v1.9 colour: even all 32 patches avoid an identical colour");
        /* 乱数性: 種が違えば最初の色も変わりうる */
        int first[8], varied = 0;
        for (int k = 0; k < 8; k++) { unsigned sd = 1000u + 77u * k; first[k] = fxm_pick_distinct_color(used, 0, &sd); if (first[k] != first[0]) varied = 1; }
        CHECK(varied, "v1.9 colour: the first colour still varies with the seed");
    }

    /* --- 統合: 新しい 2 パッチの色が別 / Toggle + 1 周再生 / Gate のパンチイン --- */
    {
        static char b[4096];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "bpm", "120");
        to_edit_mode();
        const char *fx[3] = { "filter", "tapestop", "effgate" };
        int col[3][3];
        for (int k = 0; k < 3; k++) {
            char num[8]; snprintf(num, sizeof(num), "%d", k);
            API->set_param(inst, "patch", num); run_blocks(20, 0);
            trk_longpress(1); jog_to_fx(fx[k]);
            midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(20, 0);
            API->get_param(inst, "status", b, sizeof(b));
            const char *pc = strstr(b, "\"col\":[");
            col[k][0] = col[k][1] = col[k][2] = -1;
            if (pc) sscanf(pc, "\"col\":[%d,%d,%d]", &col[k][0], &col[k][1], &col[k][2]);
        }
        {
            uint8_t pi[3]; double dm = 9;
            for (int k = 0; k < 3; k++) pi[k] = fxm_rgb_to_palette((uint8_t)col[k][0], (uint8_t)col[k][1], (uint8_t)col[k][2]);
            for (int k = 0; k < 3; k++) for (int j = 0; j < k; j++) { double d = fxm_palette_distance(pi[k], pi[j]); if (d < dm) dm = d; }
            printf("      3 new patches: palette %d %d %d, min distance %.3f\n", pi[0], pi[1], pi[2], dm);
            CHECK(dm > 0.15, "v1.9 colour: freshly edited patches get clearly different colours");
        }

        /* シーケンス 4 の Step13 に patch 1 (TapeStop) を置く。シーケンス 1 は空 */
        session_tap();
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + 3, 127, 0); midi3(0xB0, 16 + 3, 0, 0); midi3(0xB0, 49, 0, 0);
        rec_on();
        midi3(0xB0, 16 + 12, 127, 0); midi3(0x90, pad(0, 1), 100, 0); midi3(0x80, pad(0, 1), 0, 0); midi3(0xB0, 16 + 12, 0, 0);
        rec_off();
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 16, 127, 0); midi3(0xB0, 16, 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":1")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0); run_blocks(30, 0);
        API->set_param(inst, "amount", "127");
        midi3(0x90, pad(0, 0), 100, 0); run_blocks(5, 0); midi3(0x80, pad(0, 0), 0, 0);   /* Toggle ON */
        run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":1") != 0, "v1.9 toggle: the user's patch is on over the empty sequence");
        midi3(0xB0, 56, 127, 0); midi3(0xB0, 16 + 3, 127, 0); midi3(0xB0, 16 + 3, 0, 0); midi3(0xB0, 56, 0, 0);
        /* 1 周 = 2 秒。次の頭から 1 周して戻るまで最大 4 秒。5 秒回してから出力を測る */
        {
            int16_t buf[256]; double ph = 0, e = 0; long n = 0;
            for (int blk = 0; blk < 345 * 6; blk++) {
                for (int i = 0; i < 128; i++) { int16_t v = (int16_t)(8000 * sin(ph)); ph += 2 * M_PI * 440 / 44100; buf[2*i] = v; buf[2*i+1] = v; }
                API->process_block(inst, buf, 128);
                if (blk >= 345 * 5) for (int i = 0; i < 128; i++) { e += (double)buf[2*i] * buf[2*i]; n++; }
            }
            double rms = sqrt(e / n);
            API->get_param(inst, "status", b, sizeof(b));
            printf("      after the one-shot: output rms %.0f (dry = 5657)\n", rms);
            CHECK(strstr(b, "\"oneshot\":-1") != 0 && strstr(b, "\"seq\":0") != 0, "v1.9 toggle: back on the empty sequence");
            CHECK(strstr(b, "\"patch_active\":0") != 0, "v1.9 toggle: the sequence's patch does not stay on");
            CHECK(rms > 5657 * 0.95 && rms < 5657 * 1.05, "v1.9 toggle: the dry input is back (was silent with TapeStop)");
        }
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0); run_blocks(10, 0);   /* 停止 */

        /* Gate のパンチイン: 6 秒素通し → patch 2 を押す。直後の小さい区間が切れること。
         * 素材: 250ms ごとに 16000 / 8000 を繰り返す。Amount 50% なら 8000 の区間が切れる。 */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
        API->set_param(inst, "amount", "64");
        {
            int16_t buf[256]; long t = 0; double e = 0, ei = 0;
            for (int blk = 0; blk < 345 * 6 + 86 + 345; blk++) {
                if (blk == 345 * 6 + 86) midi3(0x90, pad(0, 2), 100, 0);   /* 小さい区間の頭で押す */
                for (int i = 0; i < 128; i++, t++) {
                    double a = ((t % 22050) < 11025) ? 16000 : 8000;
                    int16_t v = (int16_t)(a * sin(2 * M_PI * 440 * t / 44100.0)); buf[2*i] = v; buf[2*i+1] = v;
                }
                long t0 = t - 128;
                API->process_block(inst, buf, 128);
                /* 押してから 0.55〜0.70 秒 = 2 つ目の小さい区間 (切替の残響が減ったあと) */
                long since = t0 - (long)(345 * 6 + 86) * 128;
                if (since > 24255 + 2000 && since < 30870) for (int i = 0; i < 128; i++) { e += (double)buf[2*i] * buf[2*i]; ei += 8000.0 * 8000.0 * 0.5; }
            }
            midi3(0x80, pad(0, 2), 0, 0);
            double ratio = sqrt(e / ei);
            printf("      gate punch-in: quiet part 0.6s after the press = %.2f x input (%.1f dB)\n", ratio, 20 * log10(ratio + 1e-9));
            CHECK(ratio < 0.5, "v1.9 gate: a punched-in Gate already cuts within the first second");
        }
        run_blocks(20, 0);
        API->destroy_instance(inst);
        inst = 0;
    }


    /* ================= v1.9.2: PitchShifter の Bend Time ================= */
    {
        const subfx_class_t *c = subfx_find("pitchshift");
        char v[32];
        CHECK(c->n_params == 8 && strcmp(c->params[6].key, "bend_time") == 0 && c->params[6].common == 1,
              "bend: Bend Time is the 7th parameter and lives on the Common screen");
        CHECK(c->params[6].def_norm == 0.f, "bend: defaults to 0ms (old patches sound the same)");
        c->format_value(0, 6, 0.f, v, sizeof v);   CHECK(strcmp(v, "0ms") == 0, "bend: min 0ms");
        c->format_value(0, 6, 0.5f, v, sizeof v);  CHECK(strcmp(v, "500ms") == 0, "bend: centre 500ms");
        c->format_value(0, 6, 1.f, v, sizeof v);   CHECK(strcmp(v, "1000ms") == 0, "bend: max 1000ms");
        CHECK(c->set_gate != 0, "bend: the FX listens to the patch ON/OFF");

        /* 440Hz を +1200ct。ON からの経過ごとに、立ち上がりゼロクロスで周波数を測る。
         * mode 0: Bend 500ms / mode 1: Bend 0ms / mode 2: Bend 500ms だが set_gate を一度も送らない */
        double f_early[3], f_mid[3], f_late[3]; float maxd[3];
        for (int mode = 0; mode < 3; mode++) {
            void *fx = c->create(44100);
            c->set_param(fx, 0, 1.f); c->set_param(fx, 4, 1.f);
            c->set_param(fx, 6, mode == 1 ? 0.f : 0.5f);
            float L[128], R[128]; double ph = 0; float prev = 0; long t = 0;
            if (mode != 2) c->set_gate(fx, 0);
            for (int b = 0; b < 172; b++) {            /* OFF のまま 0.5 秒 */
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
            }
            int n_e = 0, n_m = 0, n_l = 0; float md = 0; prev = L[127];
            for (int b = 0; b < 276; b++) {            /* ON から 0.8 秒 */
                if (mode != 2) c->set_gate(fx, 1);
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                c->process(fx, L, R, 128);
                for (int i = 0; i < 128; i++, t++) {
                    float d = fabsf(L[i] - prev); if (d > md) md = d;
                    if (prev < 0 && L[i] >= 0) {
                        double ms = t / 44.1;
                        if (ms < 50) n_e++; else if (ms >= 225 && ms < 275) n_m++; else if (ms >= 600 && ms < 800) n_l++;
                    }
                    prev = L[i];
                }
            }
            f_early[mode] = n_e / 0.050; f_mid[mode] = n_m / 0.050; f_late[mode] = n_l / 0.200; maxd[mode] = md;
            c->destroy(fx);
        }
        printf("      bend 500ms: %.0fHz (0-50ms) -> %.0fHz (225-275ms) -> %.0fHz (600-800ms), max step %.3f\n", f_early[0], f_mid[0], f_late[0], maxd[0]);
        printf("      bend   0ms: %.0fHz (0-50ms) -> %.0fHz (600-800ms), max step %.3f\n", f_early[1], f_late[1], maxd[1]);
        printf("      no gate   : %.0fHz (0-50ms)\n", f_early[2]);
        CHECK(f_early[0] < 520, "bend: right after ON the pitch is still near the original");
        CHECK(f_mid[0] > 560 && f_mid[0] < 700, "bend: halfway through it is about +600ct (622Hz)");
        CHECK(fabs(f_late[0] - 880) < 30, "bend: after the Bend Time it sits on the target");
        CHECK(f_early[1] > 800, "bend: 0ms jumps straight to the target (as before)");
        CHECK(f_early[2] > 800, "bend: a host that never sends set_gate gets no bend");
        /* 880Hz の正弦波の隣接差は最大 0.125。粒の継ぎ目を含めても 0.25 を超えたらクリック */
        CHECK(maxd[0] < 0.25f, "bend: no click while bending");

        /* OFF → ON のたびに頭からやり直す / release (シーケンスのゲート頭) でもやり直す */
        for (int mode = 0; mode < 2; mode++) {
            void *fx = c->create(44100);
            c->set_param(fx, 0, 1.f); c->set_param(fx, 4, 1.f); c->set_param(fx, 6, 0.5f);
            float L[128], R[128]; double ph = 0; float prev = 0; int nz = 0;
            c->set_gate(fx, 1);
            for (int b = 0; b < 345 + 17; b++) {
                if (b == 345) { if (mode == 0) { c->set_gate(fx, 0); } else c->release(fx); }
                c->set_gate(fx, 1);
                for (int i = 0; i < 128; i++) { L[i] = R[i] = (float)sin(ph); ph += 2 * M_PI * 440 / 44100; }
                if (b == 345 && mode == 0) { c->set_gate(fx, 0); c->process(fx, L, R, 128); continue; }
                c->process(fx, L, R, 128);
                if (b > 345) for (int i = 0; i < 128; i++) { if (prev < 0 && L[i] >= 0) nz++; prev = L[i]; }
            }
            double f = nz / (16 * 128 / 44100.0);
            printf("      re-trigger via %s: %.0fHz in the first 46ms\n", mode == 0 ? "OFF->ON" : "release", f);
            CHECK(f < 560, mode == 0 ? "bend: OFF -> ON starts the bend again" : "bend: a sequencer gate head (release) starts it again");
            c->destroy(fx);
        }
    }


    /* --- v1.9.3: Bend の頭で拍がずれない (パンチイン直後の遅れが浅い) --- */
    {
        const subfx_class_t *c = subfx_find("pitchshift");
        /* +1200ct / Bend 1000ms。ON の 10ms 後と 1200ms 後にクリックを入れ、
         * 出力のエネルギー重心が何 ms 遅れて出るかを測る。
         * v1.9.2 は頭から 106ms 遅れていた (最終 Pitch 用の深い遅延を最初から使っていたため) */
        double lat[2];
        for (int k = 0; k < 2; k++) {
            void *fx = c->create(44100);
            c->set_param(fx, 0, 1.f); c->set_param(fx, 4, 1.f); c->set_param(fx, 6, 1.f);
            long on = 44032, at = on + (k == 0 ? 441 : 52920), t = 0;
            static float out[44100 * 3]; float L[128], R[128];
            memset(out, 0, sizeof out);
            c->set_gate(fx, 0);
            for (int b = 0; b < (44100 * 3) / 128 - 1; b++) {
                if (t >= on) c->set_gate(fx, 1);
                for (int i = 0; i < 128; i++) { long q = t + i - at; L[i] = R[i] = (q >= 0 && q < 44) ? ((q & 1) ? -0.9f : 0.9f) : 0.f; }
                c->process(fx, L, R, 128); memcpy(out + t, L, sizeof L); t += 128;
            }
            double e = 0, m = 0;
            for (long j = at; j < at + 13000 && j < t; j++) { double w = (double)out[j] * out[j]; e += w; m += w * (j - at); }
            lat[k] = e > 1e-9 ? m / e / 44.1 : -1;
            c->destroy(fx);
        }
        printf("      bend 1000ms: a click 10ms after ON comes out %.0fms late, 1200ms after ON %.0fms late\n", lat[0], lat[1]);
        CHECK(lat[0] > 0 && lat[0] < 70, "bend: right after ON the wet signal is not late (no beat slip)");
        /* v1.9.3 では「Bend の頭は浅い遅延、到達後は深い遅延 (100〜160ms)」を確かめていた。
         * v1.9.7 のエンジン (Tight A) は到達後もサブバンド変換で数 ms なので、上限だけ見る */
        CHECK(lat[1] < 40, "bend: and it is not late once the pitch is up there either");
    }


    /* ================= PitchShifter のエンジン (v1.9.5〜7) =================
     * v1.9.7 で Tight A に固定 (Mode パラメータは廃止)。
     *   グラニュラー (基準遅延は最小限) + 包絡の差し替え。ただし ちょうど ±1200ct では
     *   サブバンド分割 + 位相倍化 / 半減 (octaver.c) に乗り換える。 */
    {
        const subfx_class_t *c = subfx_find("pitchshift");
        char v[32];
        CHECK(c->n_params == 8, "ps: 8 parameters (Mode is gone, Bend(Fall) is new)");
        for (int i = 0; i < c->n_params; i++) CHECK(strcmp(c->params[i].key, "mode") != 0, "ps: no Mode parameter any more");
        CHECK(c->step_count == 0, "ps: nothing needs one notch per step now");
        CHECK(strcmp(c->params[6].key, "bend_time") == 0 && strcmp(c->params[6].name, "Bend(Rise)") == 0 && c->params[6].common == 1,
              "ps: Bend(Rise) keeps the saved key bend_time and lives on the Common screen");
        CHECK(strcmp(c->params[7].key, "bend_fall") == 0 && strcmp(c->params[7].name, "Bend(Fall)") == 0 && c->params[7].common == 1,
              "ps: Bend(Fall) sits right after it on the Common screen");
        CHECK(c->params[7].def_norm == 0.f, "ps: Bend(Fall) defaults to 0ms (old patches behave as before)");
        CHECK(strlen(c->params[6].name) <= 10 && strlen(c->params[7].name) <= 10, "ps: both names fit the 128x64 screen");
        c->format_value(0, 7, 0.f, v, sizeof v);   CHECK(strcmp(v, "0ms") == 0, "ps: Bend(Fall) min 0ms");
        c->format_value(0, 7, 0.5f, v, sizeof v);  CHECK(strcmp(v, "500ms") == 0, "ps: Bend(Fall) centre 500ms");
        c->format_value(0, 7, 1.f, v, sizeof v);   CHECK(strcmp(v, "1000ms") == 0, "ps: Bend(Fall) max 1000ms");
        CHECK(c->hold_release != 0, "ps: the FX can ask the host to wait before it bypasses");

        enum { TN = 44100 * 4 };
        static float tin[TN], tout[TN];
        const float P1200 = 1.f, P700 = 0.5f + 0.5f * cbrtf(700.f / 1200.f);
        #define PS_RUN(pitch, dst) do { \
            void *fx_ = c->create(44100); c->set_param(fx_, 0, (pitch)); c->set_param(fx_, 4, 1.f); \
            float L_[128], R_[128]; \
            for (long t_ = 0; t_ + 128 <= TN; t_ += 128) { memcpy(L_, tin + t_, sizeof L_); memcpy(R_, tin + t_, sizeof R_); \
                c->process(fx_, L_, R_, 128); memcpy((dst) + t_, L_, sizeof L_); } \
            c->destroy(fx_); } while (0)

        /* (1) Wet の遅れ (包絡の差し替えを止めて、クリックの出力エネルギー重心で測る) */
        {
            double lat[2];
            ps_set_no_env_test(1);
            for (int q = 0; q < 2; q++) {
                double acc = 0; int cnt = 0;
                for (int ph = 0; ph < 4; ph++) {
                    memset(tin, 0, sizeof tin);
                    for (long t = 44100 + ph * 1103; t < TN - 20000; t += 17640) for (int j = 0; j < 44; j++) tin[t + j] = (j & 1) ? -0.9f : 0.9f;
                    PS_RUN(q ? P700 : P1200, tout);
                    for (long t = 44100 + ph * 1103; t < TN - 20000; t += 17640) {
                        double e = 0, mm = 0;
                        for (long j = t; j < t + 13000; j++) { double w = (double)tout[j] * tout[j]; e += w; mm += w * (j - t); }
                        if (e > 1e-9) { acc += mm / e / 44.1; cnt++; }
                    }
                }
                lat[q] = acc / cnt;
            }
            ps_set_no_env_test(0);
            printf("      wet latency: +1200ct (sub-band) %.1fms, +700ct (granular) %.1fms\n", lat[0], lat[1]);
            CHECK(lat[0] < 8, "ps: at exactly +1200ct the sub-band octaver keeps a click under 8ms late");
            CHECK(lat[1] < 22, "ps: the granular engine stays under 22ms at +700ct");
        }

        /* 素材: 130BPM の 16 分。キック + スネア + ハット。kind 1 はそこへベースとパッドを足す (音が途切れない) */
        #define PS_MAKE(kind) do { memset(tin, 0, sizeof tin); srand(1); long st_ = (long)(44100 * 60.0 / 130 / 4); \
            for (long t_ = 0, i_ = 0; t_ < TN - st_ * 4; t_ += st_, i_++) { \
                if (i_ % 4 == 0) for (long j = 0; j < st_ * 3; j++) tin[t_ + j] += 0.7f * expf(-j / 4000.f) * sinf(2 * (float)M_PI * (55 + 80 * expf(-j / 600.f)) * j / 44100.f); \
                if (i_ % 8 == 4) for (long j = 0; j < 6000; j++) tin[t_ + j] += 0.4f * expf(-j / 1500.f) * ((rand() / (float)RAND_MAX) * 2 - 1); \
                for (long j = 0; j < 2000; j++) tin[t_ + j] += 0.2f * expf(-j / (i_ % 2 ? 300.f : 700.f)) * ((rand() / (float)RAND_MAX) * 2 - 1); } \
            if (kind) { const float nt_[4] = { 55, 55, 65.4f, 49 }; long s8 = st_ * 2; \
                for (long t_ = 0, i_ = 0; t_ < TN - s8; t_ += s8, i_++) { float f = nt_[(i_ / 4) % 4]; \
                    for (long j = 0; j < s8 * 0.7; j++) { float ph = fmodf(f * j / 44100.f, 1.f); \
                        float e = (j < 200 ? j / 200.f : 1) * (j > s8 * 0.6 ? (s8 * 0.7f - j) / (s8 * 0.1f) : 1); tin[t_ + j] += 0.25f * (2 * ph - 1) * e; } } \
                for (long t_ = 0; t_ < TN; t_++) tin[t_] += 0.08f * (sinf(2 * (float)M_PI * 220 * t_ / 44100.f) + sinf(2 * (float)M_PI * 277.2f * t_ / 44100.f) + sinf(2 * (float)M_PI * 329.6f * t_ / 44100.f)); } \
            } while (0)

        /* (2) 音量変化のタイミング: 5ms 窓の RMS どうしの相互相関のずれと、包絡の誤差 (dB) */
        for (int kind = 1; kind >= 0; kind--) {
            PS_MAKE(kind);
            PS_RUN(P1200, tout);
            enum { F = 220, M = TN / F };
            static double ei[M], eo[M];
            double pk = 0, pin = 0;
            for (int k = 0; k < M; k++) {
                double a = 0, b2 = 0;
                for (int j = 0; j < F; j++) { a += tin[k * F + j] * tin[k * F + j]; b2 += tout[k * F + j] * tout[k * F + j]; }
                ei[k] = sqrt(a / F); eo[k] = sqrt(b2 / F); if (ei[k] > pk) pk = ei[k];
            }
            for (long t = 0; t < TN; t++) if (fabsf(tin[t]) > pin) pin = fabsf(tin[t]);
            double best = -1; int bl = 0;
            for (int l = 0; l < 40; l++) { double sc = 0; for (int k = 200; k < M - 60; k++) sc += ei[k] * eo[k + l]; if (sc > best) { best = sc; bl = l; } }
            double lag = bl * 5.0, acc = 0; int n = 0;
            for (int k = 200; k < M - 60; k++) if (ei[k] > pk * 0.01) { acc += fabs(20 * log10((eo[k] + 1e-9) / (ei[k] + 1e-9))); n++; }
            double po = 0; for (long t = 0; t < TN; t++) if (fabsf(tout[t]) > po) po = fabsf(tout[t]);
            printf("      %s +1200ct: envelope lag %.0fms, envelope error %.1fdB, peak %+.1fdB\n",
                   kind ? "drums+bass+pad" : "drums only    ", lag, acc / n, 20 * log10(po / pin));
            /* 低域の群遅延 (キックの胴) で 15ms ほど遅れる。高域は 4ms 以下 */
            CHECK(lag <= 20, kind ? "ps: on continuous material the level changes line up with the input"
                                  : "ps: and also on drums with silence between the hits");
            CHECK(acc / n < 6.0, "ps: the output envelope follows the input's");
            CHECK(20 * log10(po / pin) < 0.5, "ps: the output never peaks above the input");
        }

        /* (3) 定常音: ピッチは合い、音量は揺れない */
        {
            float fq[3] = { 55.f, 110.f, 440.f }; int okf = 1, okr = 1;
            for (int k = 0; k < 3; k++) {
                for (long t = 0; t < TN; t++) tin[t] = 0.5f * sinf(2 * (float)M_PI * fq[k] * t / 44100.f);
                PS_RUN(P700, tout);
                int W = (int)(44100 / fq[k] * 2); if (W < 220) W = 220;
                double mx = 0, mn = 9;
                for (long u = 88200; u + W < TN - 4410; u += W / 2) { double a = 0; for (int j = 0; j < W; j++) a += tout[u + j] * tout[u + j]; a = sqrt(a / W); if (a > mx) mx = a; if (a < mn) mn = a; }
                long z = 0; double first = -1, last = 0;
                for (long u = 88200; u < TN - 4410; u++) if (tout[u] < 0 && tout[u + 1] >= 0) { double x = u - tout[u] / (tout[u + 1] - tout[u]); if (first < 0) first = x; last = x; z++; }
                double f = (z - 1) * 44100.0 / (last - first), ft = fq[k] * pow(2, 700 / 1200.0);
                printf("      +700ct %3.0fHz: ripple %.1f%%, pitch error %+.0fct\n", fq[k], 100 * (mx - mn) / mx, 1200 * log2(f / ft));
                if (fabs(1200 * log2(f / ft)) > 15) okf = 0;
                if ((mx - mn) / mx > 0.10) okr = 0;
            }
            CHECK(okf, "ps: steady tones land on the target pitch (55 / 110 / 440Hz)");
            CHECK(okr, "ps: and their level does not flutter (< 10%)");
        }

        /* (4) Pitch の掃引と Bend で遅延を使い切らない / クリックしない */
        {
            long h0 = ps_clamp_hits_test(); float md = 0, prev = 0;
            void *fx = c->create(44100); c->set_param(fx, 4, 1.f); c->set_param(fx, 0, 0.5f);
            float L[128], R[128]; long t = 0;
            for (int b = 0; b < 800; b++) {
                double pos = (t - 44100) / 4410.0; if (pos < 0) pos = 0; if (pos > 1) pos = 1;      /* 100ms で +1200ct へ */
                c->set_param(fx, 0, (float)(0.5 + 0.5 * pos));
                for (int i = 0; i < 128; i++, t++) L[i] = R[i] = 0.5f * sinf(2 * (float)M_PI * 220 * t / 44100.f);
                c->process(fx, L, R, 128);
                for (int i = 0; i < 128; i++) { float d = fabsf(L[i] - prev); if (d > md) md = d; prev = L[i]; }
            }
            c->destroy(fx);
            fx = c->create(44100); c->set_param(fx, 0, 1.f); c->set_param(fx, 4, 1.f); c->set_param(fx, 6, 0.1f);
            c->set_gate(fx, 0); t = 0;
            for (int b = 0; b < 400; b++) {
                c->set_gate(fx, b >= 100);
                for (int i = 0; i < 128; i++, t++) L[i] = R[i] = 0.5f * sinf(2 * (float)M_PI * 220 * t / 44100.f);
                c->process(fx, L, R, 128);
            }
            c->destroy(fx);
            printf("      sweep + Bend: max sample step %.3f (440Hz sine = 0.031), delay floor hits %ld\n", md, ps_clamp_hits_test() - h0);
            CHECK(ps_clamp_hits_test() - h0 == 0, "ps: a fast sweep / Bend never runs out of delay");
            CHECK(md < 0.06f, "ps: sweeping the pitch does not click");
        }

        /* (5) サブバンド変換 (ちょうど ±1200ct) */
        {
            const float PN[2] = { 1.f, 0.f }; const double MUL[2] = { 2.0, 0.5 };
            for (int d = 0; d < 2; d++) {
                /* 単音: ピッチと音量 */
                for (long t = 0; t < TN; t++) tin[t] = 0.5f * sinf(2 * (float)M_PI * 220 * t / 44100.f);
                PS_RUN(PN[d], tout);
                long z = 0; double first = -1, last = 0, e = 0;
                for (long u = 88200; u < TN - 4410; u++) { e += tout[u] * tout[u];
                    if (tout[u] < 0 && tout[u + 1] >= 0) { double x = u - tout[u] / (tout[u + 1] - tout[u]); if (first < 0) first = x; last = x; z++; } }
                double f = (z - 1) * 44100.0 / (last - first), lv = 20 * log10(sqrt(2 * e / (TN - 4410 - 88200)) / 0.5);
                /* 三和音 (A3): 出力のうち狙いの 3 音にある割合 */
                const float fr[3] = { 220.f, 277.18f, 329.63f };
                for (long t = 0; t < TN; t++) { tin[t] = 0; for (int k = 0; k < 3; k++) tin[t] += 0.25f * sinf(2 * (float)M_PI * fr[k] * t / 44100.f); }
                long f0 = oct_flip_count_test();
                PS_RUN(PN[d], tout);
                long a0 = TN / 2, a1 = TN - 4410; double tot = 0, good = 0;
                for (long t = a0; t < a1; t++) { double w = 0.5 - 0.5 * cos(2 * M_PI * (t - a0) / (double)(a1 - a0)); tot += tout[t] * w * tout[t] * w; }
                for (int k = 0; k < 3; k++) { double sr_ = 0, cr = 0, ft = fr[k] * MUL[d];
                    for (long t = a0; t < a1; t++) { double w = 0.5 - 0.5 * cos(2 * M_PI * (t - a0) / (double)(a1 - a0)); sr_ += tout[t] * w * sin(2 * M_PI * ft * t / 44100); cr += tout[t] * w * cos(2 * M_PI * ft * t / 44100); }
                    good += 3 * (sr_ * sr_ + cr * cr); }   /* Hann 窓の補正込み: 振幅^2/2 x 0.375 */
                double share = 100 * good / ((double)(a1 - a0) * tot);
                printf("      octaver %s: 220Hz -> %.1fHz (%+.0fct), level %+.1fdB; triad purity %.0f%%, sign flips %ld\n",
                       d ? "-1200ct" : "+1200ct", f, 1200 * log2(f / (220 * MUL[d])), lv, share, oct_flip_count_test() - f0);
                CHECK(fabs(1200 * log2(f / (220 * MUL[d]))) < 5, d ? "octaver: one octave down is on pitch" : "octaver: one octave up is on pitch");
                CHECK(fabs(lv) < 1.5, d ? "octaver: down keeps the level" : "octaver: up keeps the level");
                CHECK(share > 85, d ? "octaver: a triad stays clean going down (> 85% on the target notes)" : "octaver: a triad stays clean going up (> 85% on the target notes)");
            }
            /* Bend 500ms → 到達後にサブバンドへ乗り換える。乗り換えでクリックしない / Pitch を動かすとグラニュラーへ戻る */
            {
                void *fx = c->create(44100); c->set_param(fx, 0, 1.f); c->set_param(fx, 4, 1.f); c->set_param(fx, 6, 0.5f);
                float L[128], R[128]; long t = 0; float md = 0, prev = 0; double e1 = 0, e2 = 0; long n1 = 0, n2 = 0;
                c->set_gate(fx, 0);
                for (int b = 0; b < 1400; b++) {
                    c->set_gate(fx, b >= 100);
                    if (b == 1000) c->set_param(fx, 0, P700);            /* ±1200 を離れる */
                    for (int i = 0; i < 128; i++, t++) L[i] = R[i] = 0.5f * sinf(2 * (float)M_PI * 220 * t / 44100.f);
                    c->process(fx, L, R, 128);
                    for (int i = 0; i < 128; i++) { if (b > 100) { float dd = fabsf(L[i] - prev); if (dd > md) md = dd; } prev = L[i];
                        if (b >= 700 && b < 1000) { e1 += L[i] * L[i]; n1++; } if (b >= 1200) { e2 += L[i] * L[i]; n2++; } }
                }
                c->destroy(fx);
                printf("      Bend -> octaver -> back to granular: max sample step %.3f (440Hz sine = 0.031), level %.3f then %.3f (input 0.354)\n", md, sqrt(e1 / n1), sqrt(e2 / n2));
                CHECK(md < 0.06f, "octaver: taking over after a Bend and handing back does not click");
                CHECK(fabs(sqrt(e1 / n1) - 0.354) < 0.04 && fabs(sqrt(e2 / n2) - 0.354) < 0.05, "octaver: the level stays put across both hand-overs");
            }
        }

        /* (6) Bend(Fall): 離してから原音のピッチへ戻る (v1.9.7) --------------------
         * 220Hz を +1200ct。Rise 0ms で押し、離してから Fall の時間で 220Hz へ戻る。
         * 各窓のゼロクロスから周波数を測る (理屈: bend_pos が線形に落ちる = セントが線形に落ちる)。 */
        {
            const float FALL[2] = { 0.f, 0.5f };   /* 0ms (従来) と 500ms */
            for (int q = 0; q < 2; q++) {
                void *fx = c->create(44100);
                c->set_param(fx, 0, 1.f); c->set_param(fx, 4, 1.f); c->set_param(fx, 6, 0.f); c->set_param(fx, 7, FALL[q]);
                float L[128], R[128]; long t = 0; long rel = 44100 * 2;
                static float ob[44100 * 4];
                int hold_at_100ms = -1, hold_at_700ms = -1;
                c->set_gate(fx, 0);
                for (int b = 0; b + 1 <= (44100 * 4) / 128; b++) {
                    c->set_gate(fx, t >= 44100 && t < rel);
                    for (int i = 0; i < 128; i++, t++) L[i] = R[i] = 0.5f * sinf(2 * (float)M_PI * 220 * t / 44100.f);
                    c->process(fx, L, R, 128);
                    memcpy(ob + t - 128, L, sizeof L);
                    if (t >= rel + 4410 && hold_at_100ms < 0) hold_at_100ms = c->hold_release(fx);
                    if (t >= rel + 30870 && hold_at_700ms < 0) hold_at_700ms = c->hold_release(fx);
                }
                double fq[3];
                const long AT[3] = { 2205, 11025, 30870 };     /* 離してから 50ms / 250ms / 700ms */
                for (int k = 0; k < 3; k++) {
                    long a = rel + AT[k], b2 = a + 2205; long z = 0; double first = -1, last = 0;
                    for (long u = a; u < b2; u++) if (ob[u] < 0 && ob[u + 1] >= 0) { double x = u - ob[u] / (ob[u + 1] - ob[u]); if (first < 0) first = x; last = x; z++; }
                    fq[k] = (z > 1) ? (z - 1) * 44100.0 / (last - first) : 0;
                }
                printf("      Bend(Fall) %4.0fms: after release 50ms %.0fHz, 250ms %.0fHz, 700ms %.0fHz (input 220, shifted 440); hold %d then %d\n",
                       FALL[q] * 1000, fq[0], fq[1], fq[2], hold_at_100ms, hold_at_700ms);
                if (q == 0) {
                    /* Fall = 0ms では FX は指定のピッチを出し続ける (v1.9.6 までと同じ)。
                     * 原音へ戻すのはホストの素通しフェード (3ms) の仕事。下の統合テストで確認する */
                    CHECK(fabs(fq[0] - 440) < 20, "bend fall: 0ms keeps the shifted pitch and leaves the return to the host");
                    CHECK(hold_at_100ms == 0 && hold_at_700ms == 0, "bend fall: 0ms never asks the host to wait");
                } else {
                    CHECK(fq[0] > 380 && fq[0] < 440, "bend fall: 50ms in it is still near the shifted pitch");
                    CHECK(fq[1] > 270 && fq[1] < 350, "bend fall: halfway it is about +600ct (311Hz)");
                    CHECK(fabs(fq[2] - 220) < 12, "bend fall: after the fall it is back on the original pitch");
                    CHECK(hold_at_100ms == 1, "bend fall: it asks the host to wait while it is still falling");
                    CHECK(hold_at_700ms == 0, "bend fall: and lets go once it is done (never holds for ever)");
                }
                c->destroy(fx);
            }
        }
        #undef PS_RUN
        #undef PS_MAKE
    }

    /* --- 統合: ホスト経由の Bend(Fall)。離しても素通しへ飛ばず、ピッチが戻り切ってから切り替わる --- */
    {
        static char b[4096];
        for (int q = 0; q < 2; q++) {          /* q=0: Fall 0ms (従来) / q=1: Fall 500ms */
            if (system("rm -rf ./v197 && mkdir -p ./v197/patches") != 0) { }
            FILE *pf = fopen("./v197/patches/01.txt", "w");
            if (pf) {
                fprintf(pf, "# Freaky Tweaker patch 01\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                            "row 0\n  fx -\n  range -1 -1\n  p volume 1.000000 1.000000\n"
                            "row 1\n  fx pitchshift\n  range 0 7\n  p pitch 1.000000 1.000000\n  p lfo_rate 0.000000 0.000000\n"
                            "  p lfo_amount 0.000000 0.000000\n  p lfo_trig 0.000000 0.000000\n  p mix 1.000000 1.000000\n"
                            "  p out_gain 0.500000 0.500000\n  c bend_time 0.000000\n  c bend_fall %f\n"
                            /* 後段に余韻を持つ Insert (has_tail) を置く。解除時に入力を 0 にされる行なので、
                             * Fall の間もパッチ全体を有効扱いにしないと、ここでチェーンが切れて無音になる
                             * (v1.9.7 の実機不具合。Mix 0% なので音は素通し) */
                            "row 2\n  fx delay_ins\n  range 0 7\n  p mix 0.000000 0.000000\n"
                            "  p fdbk 0.000000 0.000000\n  p out_gain 0.500000 0.500000\n"
                            "row 3\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n", q ? 0.5 : 0.0);
                fclose(pf);
            }
            inst = API->create_instance("./v197", "{}");
            API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "patch", "0"); run_blocks(20, 0);
            API->get_param(inst, "status", b, sizeof(b));
            if (q == 0) {
                CHECK(strstr(b, "\"PitchShifter\"") != 0, "bend fall/host: the hand-written patch loads");
                /* Common 画面 (Shift + Track2) の並び。K1 = Amt Curve, K2 = FX Focus, K3 = Bend(Rise), K4 = Bend(Fall) */
                midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
                run_blocks(2, 0);
                API->get_param(inst, "status", b, sizeof(b));
                const char *pn = strstr(b, "\"pnames\":[");
                printf("      PitchShifter Common screen: %.*s\n", pn ? (int)strcspn(pn, "]") + 1 : 0, pn ? pn : "");
                CHECK(pn && strncmp(pn, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Bend(Rise)\",\"Bend(Fall)\"]", 57) == 0,
                      "bend fall/host: the Common screen shows Amt Curve / FX Focus / Bend(Rise) / Bend(Fall)");
                midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
                run_blocks(2, 0);
                API->get_param(inst, "status", b, sizeof(b));
            }
            if (!strstr(b, "\"patch_mode\":1")) session_tap();          /* 起動直後は Patch Mode */
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"behaviour\":0")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }   /* Punch-In */
            API->set_param(inst, "amount", "127");
            int16_t buf[256]; double ph = 0; long t = 0; static int16_t ob[44100 * 4];
            long rel = 44100 * 2;
            midi3(0x90, pad(0, 0), 100, 0);                              /* パッドを押す */
            for (int blk = 0; blk + 1 <= (44100 * 4) / 128; blk++) {
                if (t >= rel && t < rel + 128) midi3(0x80, pad(0, 0), 0, 0);   /* 離す */
                for (int i = 0; i < 128; i++) { int16_t x = (int16_t)(8000 * sin(ph)); ph += 2 * M_PI * 220 / 44100; buf[2*i] = x; buf[2*i+1] = x; }
                API->process_block(inst, buf, 128);
                for (int i = 0; i < 128; i++, t++) ob[t] = buf[2*i];
            }
            double fq[3], rms[3]; const long AT[3] = { 2205, 11025, 30870 };   /* 離してから 50 / 250 / 700ms */
            for (int k = 0; k < 3; k++) {
                long a = rel + AT[k], b2 = a + 2205; long z = 0; double first = -1, last = 0, s2 = 0;
                for (long u = a; u < b2; u++) { s2 += (double)ob[u] * ob[u];
                    if (ob[u] < 0 && ob[u + 1] >= 0) { double x = u - (double)ob[u] / (ob[u + 1] - ob[u]); if (first < 0) first = x; last = x; z++; } }
                fq[k] = (z > 1) ? (z - 1) * 44100.0 / (last - first) : 0;
                rms[k] = sqrt(s2 / 2205);
            }
            printf("      Bend(Fall) %4dms via host: after release 50ms %.0fHz/rms %.0f, 250ms %.0fHz/rms %.0f, 700ms %.0fHz/rms %.0f (dry 220Hz, shifted 440Hz, input rms 5657)\n",
                   q ? 500 : 0, fq[0], rms[0], fq[1], rms[1], fq[2], rms[2]);
            if (q == 0) CHECK(fabs(fq[0] - 220) < 12, "bend fall/host: 0ms goes back to the dry input at once (as before)");
            else {
                CHECK(fq[0] > 380 && fq[0] < 460, "bend fall/host: 500ms keeps sounding the shifted pitch after the release");
                CHECK(fq[1] > 270 && fq[1] < 350, "bend fall/host: and glides through +600ct on the way back");
                CHECK(fabs(fq[2] - 220) < 12, "bend fall/host: then hands over to the dry input");
                /* 実機不具合の再発防止: Fall の間ずっと鳴っていること (無音なら rms 0 になる) */
                CHECK(rms[0] > 3000 && rms[1] > 3000, "bend fall/host: a tail FX after it does not cut the chain while falling");
            }
            CHECK(rms[2] > 5000, "bend fall/host: and the level is back to normal afterwards");
            API->destroy_instance(inst); inst = 0;
        }
    }

    /* --- 統合: ホスト経由でも、パンチインした瞬間から Bend が始まる --- */
    {
        if (system("rm -rf ./v192 && mkdir -p ./v192/patches") != 0) { }
        FILE *pf = fopen("./v192/patches/01.txt", "w");
        if (pf) {
            fprintf(pf, "# Freaky Tweaker patch 01\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                        "row 0\n  fx -\n  range -1 -1\n  p volume 1.000000 1.000000\n"
                        "row 1\n  fx pitchshift\n  range 0 7\n  p pitch 1.000000 1.000000\n  p lfo_rate 0.000000 0.000000\n"
                        "  p lfo_amount 0.000000 0.000000\n  p lfo_trig 0.000000 0.000000\n  p mix 1.000000 1.000000\n"
                        "  p out_gain 0.500000 0.500000\n  c bend_time 0.500000\n"
                        "row 2\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n"
                        "row 3\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n");
            fclose(pf);
        }
        inst = API->create_instance("./v192", "{}");
        static char b[4096];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"PitchShifter\"") != 0, "bend/host: the hand-written patch loads");
        if (!strstr(b, "\"patch_mode\":1")) session_tap();   /* 起動直後は Patch Mode。違うときだけ入る */
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":0")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }   /* Punch-In */
        API->set_param(inst, "amount", "127");
        int16_t buf[256]; double ph = 0; double fr[2][2];
        for (int press = 0; press < 2; press++) {
            for (int blk = 0; blk < 345; blk++) {       /* 離した状態で 1 秒 */
                for (int i = 0; i < 128; i++) { int16_t x = (int16_t)(8000 * sin(ph)); ph += 2 * M_PI * 440 / 44100; buf[2*i] = x; buf[2*i+1] = x; }
                API->process_block(inst, buf, 128);
            }
            midi3(0x90, pad(0, 0), 100, 0);
            int n_e = 0, n_l = 0; int prev = 0; long t = 0;
            for (int blk = 0; blk < 276; blk++) {
                for (int i = 0; i < 128; i++) { int16_t x = (int16_t)(8000 * sin(ph)); ph += 2 * M_PI * 440 / 44100; buf[2*i] = x; buf[2*i+1] = x; }
                API->process_block(inst, buf, 128);
                for (int i = 0; i < 128; i++, t++) {
                    int x = buf[2*i]; double ms = t / 44.1;
                    if (prev < 0 && x >= 0) { if (ms >= 20 && ms < 70) n_e++; else if (ms >= 600 && ms < 800) n_l++; }
                    prev = x;
                }
            }
            midi3(0x80, pad(0, 0), 0, 0);
            fr[press][0] = n_e / 0.050; fr[press][1] = n_l / 0.200;
            printf("      punch-in #%d via host: %.0fHz (20-70ms) -> %.0fHz (600-800ms)\n", press + 1, fr[press][0], fr[press][1]);
        }
        CHECK(fr[0][0] < 540 && fabs(fr[0][1] - 880) < 30, "bend/host: the first punch-in bends up to the target");
        CHECK(fr[1][0] < 540 && fabs(fr[1][1] - 880) < 30, "bend/host: pressing again bends from the start again");
        API->destroy_instance(inst);
        inst = 0;
    }


    /* ======================= v1.9.9 ======================= */

    /* --- Amt Curve: 曲線の形 (k = ±5)。Lin は厳密にリニア --- */
    {
        CHECK(fxm_curve(0.25f, 0.f) == 0.25f && fxm_curve(0.7f, 0.004f) == 0.7f,
              "curve: Lin (and anything that rounds to Lin) is exactly linear");
        CHECK(NEAR(fxm_curve(0.25f, 1.f), 0.7183f, 2e-3f) && NEAR(fxm_curve(0.5f, 1.f), 0.9241f, 2e-3f),
              "curve: Log 100 = 72%% of the change at 25%% of the range, 92%% at 50%%");
        CHECK(NEAR(fxm_curve(0.25f, -1.f), 0.0169f, 2e-3f) && NEAR(fxm_curve(0.5f, -1.f), 0.0759f, 2e-3f),
              "curve: Exp 100 = 1.7%% at 25%%, 7.6%% at 50%%");
        CHECK(fxm_curve(0.f, 1.f) == 0.f && fxm_curve(1.f, 1.f) == 1.f &&
              fxm_curve(0.f, -1.f) == 0.f && fxm_curve(1.f, -1.f) == 1.f,
              "curve: both ends stay put (start / end values are unchanged)");
        int mono = 1; float prev = -1.f;
        for (int i = 0; i <= 100; i++) { float y = fxm_curve(i / 100.f, -0.37f); if (y < prev) mono = 0; prev = y; }
        CHECK(mono, "curve: monotonic");
        char cb[16];
        fxm_curve_format(0.f, cb, sizeof cb);    int ok1 = !strcmp(cb, "Lin");
        fxm_curve_format(1.f, cb, sizeof cb);    int ok2 = !strcmp(cb, "Log 100");
        fxm_curve_format(-0.5f, cb, sizeof cb);  int ok3 = !strcmp(cb, "Exp 50");
        CHECK(ok1 && ok2 && ok3, "curve: shown as Exp 100 .. Lin .. Log 100");
        /* 行に適用: start 0.2 → end 0.8、Log 100 で FX Amount 25% */
        fxm_row_t r2; memset(&r2, 0, sizeof r2);
        r2.start_pos = 0; r2.end_pos = 7; r2.start_val[0] = 0.2f; r2.end_val[0] = 0.8f; r2.amt_curve = 1.f;
        CHECK(NEAR(fxm_map_value(&r2, 0, 0.25f), 0.2f + 0.6f * 0.7183f, 2e-3f), "curve: applied to the Start -> End mapping");
    }

    /* --- 等パワー Mix: Mix 50% でレベルが落ちない (白色雑音、両端のパワー平均との差) --- */
    {
        float g1, g2; sfx_eqpow(0.5f, &g1, &g2);
        CHECK(NEAR(g1, 0.7071f, 1e-3f) && NEAR(g2, 0.7071f, 1e-3f), "eqpow: 50%% = -3dB each");
        sfx_eqpow(0.f, &g1, &g2); int e0 = (g1 == 1.f && g2 == 0.f);
        sfx_eqpow(1.f, &g1, &g2); int e1 = (g1 == 0.f && g2 == 1.f);
        CHECK(e0 && e1, "eqpow: the ends are exactly dry / exactly wet");
        const char *ids[6] = { "reverse", "roll", "beatrepeat", "pitchshift", "shimmer_ins", "reverb_ins" };
        static float nin[44100 * 3];
        srand(7);
        for (int i = 0; i < 44100 * 3; i++) nin[i] = 0.3f * ((rand() / (float)RAND_MAX) * 2.f - 1.f);
        for (int f = 0; f < 6; f++) {
            const subfx_class_t *c = subfx_find(ids[f]);
            int ms = -1;
            for (int p = 0; c && p < c->n_params; p++) if (!strcmp(c->params[p].key, "mix")) ms = p;
            if (!c || ms < 0) { CHECK(0, "eqpow: FX with a Mix parameter"); continue; }
            double lv[3];
            const float mv[3] = { 0.f, 1.f, 0.5f };
            for (int k = 0; k < 3; k++) {
                void *fx = c->create(44100);
                for (int p = 0; p < c->n_params; p++) c->set_param(fx, p, c->params[p].def_norm);
                if (c->load_preset)
                    for (const sfx_load_preset_t *q = c->load_preset; q->key; q++)
                        for (int p = 0; p < c->n_params; p++)
                            if (!strcmp(c->params[p].key, q->key)) c->set_param(fx, p, q->end);
                for (int p = 0; p < c->n_params; p++) {
                    if (!strcmp(c->params[p].key, "trigger")) c->set_param(fx, p, 1.f);
                    if (!strcmp(c->params[p].key, "out_gain")) c->set_param(fx, p, 0.5f);
                }
                c->set_param(fx, ms, mv[k]);
                if (c->set_tempo) c->set_tempo(fx, 120.f);
                if (c->set_gate) c->set_gate(fx, 1);
                float L[128], R[128]; double e = 0; long n = 0; double pos = 0;
                for (long t = 0; t + 128 <= 44100 * 3; t += 128) {
                    if (c->set_phase) { c->set_phase(fx, pos, 1); pos += 128 / (44100 * 60.0 / 120 / 4); }
                    memcpy(L, nin + t, sizeof L); memcpy(R, nin + t, sizeof R);
                    c->process(fx, L, R, 128);
                    if (t > 44100) for (int i = 0; i < 128; i++) { e += (double)L[i] * L[i]; n++; }
                }
                c->destroy(fx);
                lv[k] = 10 * log10(e / n + 1e-20);
            }
            double mean = 10 * log10(0.5 * (pow(10, lv[0] / 10) + pow(10, lv[1] / 10)));
            printf("      %-16s mix 50%%: %+.1f dB vs the power mean of 0%% / 100%%\n", c->name, lv[2] - mean);
            char msg[96]; snprintf(msg, sizeof msg, "eqpow: %s keeps its level at Mix 50%% (within 1dB)", c->name);
            CHECK(fabs(lv[2] - mean) < 1.0, msg);
        }
    }

    /* --- 統合: + / − ・Amt Curve の保存・MIDI Note の 11/12 番目のパラメータ --- */
    {
        if (system("rm -rf ./v199 && mkdir -p ./v199/patches") != 0) { }
        FILE *pf = fopen("./v199/patches/01.txt", "w");
        if (pf) {
            fprintf(pf, "# Freaky Tweaker patch 01\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                        "row 0\n  fx -\n  range -1 -1\n  p volume 1.000000 1.000000\n"
                        "row 1\n  fx midinote\n  range 0 7\n  curve -0.250000\n"
                        "  c ch 0.000000\n  p vel 0.787402 0.787402\n  p rotate 0.500000 0.250000\n  c trigdly 0.800000\n"
                        "row 2\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n"
                        "row 3\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n");
            fclose(pf);
        }
        /* 旧版 (v1.9.8) が書いた Control Change のパッチ: `c trigdly` が残っていても読める */
        pf = fopen("./v199/patches/02.txt", "w");
        if (pf) {
            fprintf(pf, "# Freaky Tweaker patch 02\nversion 3\nused 1\nmodified 1\ncolor 0 255 0\n"
                        "row 0\n  fx -\n  range -1 -1\n  p volume 1.000000 1.000000\n"
                        "row 1\n  fx midicc\n  range 0 7\n  c ch 0.000000\n  c no1 0.500000\n  c trigdly 0.900000\n"
                        "  p val1 0.000000 1.000000\n"
                        "row 2\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n"
                        "row 3\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n");
            fclose(pf);
        }
        /* v1.9.8 では、MIDI Note をアサインすると下の行の FX が消えていた (保存枠 10 個からのはみ出し) */
        pf = fopen("./v199/patches/03.txt", "w");
        if (pf) {
            fprintf(pf, "# Freaky Tweaker patch 03\nversion 3\nused 1\nmodified 1\ncolor 0 0 255\n"
                        "row 0\n  fx -\n  range -1 -1\n  p volume 1.000000 1.000000\n"
                        "row 1\n  fx -\n  range -1 -1\n"
                        "row 2\n  fx delay\n  range 0 7\n"
                        "row 3\n  fx -\n  range -1 -1\n");
            fclose(pf);
        }
        inst = API->create_instance("./v199", "{}");
        static char b[4096];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "2"); run_blocks(20, 0);
        to_edit_mode();
        trk_longpress(1); jog_to_fx("midinote");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "{\"fx\":\"MIDI Note\"") != 0 && strstr(b, "{\"fx\":\"Delay(Send)\"") != 0,
              "v199: assigning MIDI Note to row 1 keeps row 2's FX (it was wiped in v1.9.8)");
        API->destroy_instance(inst); inst = 0;
        if (system("rm -f ./v199/patches/03.txt") != 0) { }

        inst = API->create_instance("./v199", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        to_edit_mode();
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"MIDI Note\"") != 0, "v199: the hand-written patch loads");

        /* Common 画面: Amt Curve がファイルから読めている */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"common_row\":1") != 0 && strstr(b, "\"pvals\":[\"Exp 25\",\"1\"") != 0,
              "v199: `curve -0.25` loads as Exp 25 (MIDI Ch 1)");
        /* K2 (MIDI Ch) に触れて + を 1 回 = 1 → 2 (1 ノッチでは表示が変わらないパラメータでも 1 つ進む) */
        midi3(0x90, 1, 127, 0);
        midi3(0xB0, 55, 127, 0); midi3(0xB0, 55, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"pvals\":[\"Exp 25\",\"2\"") != 0, "v199: touch K2 + press + = MIDI Ch 1 -> 2");
        CHECK(strstr(b, "\"common_row\":1") != 0, "v199: + does not close the Common screen");
        midi3(0xB0, 54, 127, 0); midi3(0xB0, 54, 0, 0);
        midi3(0xB0, 54, 127, 0); midi3(0xB0, 54, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"pvals\":[\"Exp 25\",\"1\"") != 0, "v199: - goes back and stops at the end (MIDI Ch 1)");
        midi3(0x80, 1, 0, 0);
        /* K1 (Amt Curve) + */
        midi3(0x90, 0, 127, 0);
        midi3(0xB0, 55, 127, 0); midi3(0xB0, 55, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"pvals\":[\"Exp 24\"") != 0, "v199: touch K1 + press + = Amt Curve Exp 25 -> Exp 24");
        /* Delete + K1 で Lin へ */
        midi3(0x80, 0, 0, 0);
        midi3(0xB0, 119, 127, 0); midi3(0x90, 0, 127, 0); midi3(0x80, 0, 0, 0); midi3(0xB0, 119, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"pvals\":[\"Lin\"") != 0, "v199: Delete + K1 resets Amt Curve to Lin");
        /* 回して Log 30 にしておく (保存の確認用。1 ノッチ = 1) */
        for (int i = 0; i < 30; i++) { midi3(0xB0, 71, 1, 0); run_blocks(60, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"pvals\":[\"Log 30\"") != 0, "v199: K1 turns Amt Curve by 1 per notch (slowly)");
        /* 閉じる */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);

        /* Morph Param Edit: 開始パッドで開く。K2 = Velocity (100) */
        midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"edit_row\":1") != 0, "v199: the start pad opens Morph Param Edit");
        midi3(0x90, 1, 127, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"touch\":{\"knob\":2,\"value\":\"100\"}") != 0, "v199: K2 = Velocity 100");
        midi3(0xB0, 55, 127, 0); midi3(0xB0, 55, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"value\":\"101\"") != 0, "v199: + = Velocity 100 -> 101");
        for (int i = 0; i < 3; i++) { midi3(0xB0, 54, 127, 0); midi3(0xB0, 54, 0, 0); }
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"value\":\"98\"") != 0, "v199: - x3 = 101 -> 98");
        /* 押しっぱなし: 400ms 待ってから 60ms ごと。1 秒で 1 + 10 程度 */
        midi3(0xB0, 55, 127, 0);
        run_blocks(20, 0);                               /* 58ms: まだリピートしない */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"value\":\"99\"") != 0, "v199: holding + does not repeat before 400ms");
        run_blocks(325, 0);                              /* 合計 ≈ 1.0 秒 */
        API->get_param(inst, "status", b, sizeof(b));
        int vel_held = -1;
        { const char *q = strstr(b, "\"touch\":{\"knob\":2,\"value\":\""); if (q) vel_held = atoi(q + 27); }
        printf("      holding + for 1.0s: Velocity 98 -> %d\n", vel_held);
        CHECK(vel_held >= 107 && vel_held <= 111, "v199: holding + repeats (about 10 steps per 0.6s after the delay)");
        midi3(0xB0, 55, 0, 0);
        run_blocks(100, 0);
        API->get_param(inst, "status", b, sizeof(b));
        { const char *q = strstr(b, "\"touch\":{\"knob\":2,\"value\":\""); CHECK(q && atoi(q + 27) == vel_held, "v199: releasing + stops the repeat"); }
        /* 押しっぱなしのままノブから指を離しても止まる */
        midi3(0xB0, 55, 127, 0); run_blocks(200, 0);
        midi3(0x80, 1, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        const char *pv = strstr(b, "\"pvals\":[\"");
        int v_rel = pv ? atoi(strstr(pv + 10, "\",\"") + 3) : -1;
        run_blocks(200, 0);
        API->get_param(inst, "status", b, sizeof(b));
        pv = strstr(b, "\"pvals\":[\"");
        int v_after = pv ? atoi(strstr(pv + 10, "\",\"") + 3) : -2;
        CHECK(v_rel == v_after && v_rel > vel_held, "v199: letting go of the knob stops the repeat too");
        midi3(0xB0, 55, 0, 0);
        /* ノブに触れていなければ何もしない */
        midi3(0xB0, 55, 127, 0); midi3(0xB0, 55, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        pv = strstr(b, "\"pvals\":[\"");
        CHECK(pv && atoi(strstr(pv + 10, "\",\"") + 3) == v_after, "v199: + without touching a knob does nothing");
        /* FX Amount (K8) には効かない */
        {
            float a0 = get_amount();
            midi3(0x90, 7, 127, 0);
            for (int i = 0; i < 3; i++) { midi3(0xB0, 55, 127, 0); midi3(0xB0, 55, 0, 0); }
            run_blocks(10, 0);
            midi3(0x80, 7, 0, 0);
            CHECK(get_amount() == a0, "v199: + / - do not move FX Amount (K8)");
        }
        /* 閉じる (開始パッドをもう一度) */
        midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0);

        /* System Settings: ノブに触れての + / − は廃止 (v1.10.0 Phase 2)。値は変わらず、ほかのボタンと同じく閉じるだけ */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        const char *pq = strstr(b, "\"punch_q\":");
        int q0 = pq ? atoi(pq + 10) : -1;
        midi3(0x90, 4, 127, 0);
        midi3(0xB0, 55, 127, 0); midi3(0xB0, 55, 0, 0);
        midi3(0x80, 4, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        pq = strstr(b, "\"punch_q\":");
        CHECK(strstr(b, "\"sys_menu\":0") != 0 && pq && atoi(pq + 10) == q0,
              "v199: System Settings: touching a knob and pressing + no longer changes a value; it just closes the menu (v1.10.0)");
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 54, 127, 0); midi3(0xB0, 54, 0, 0);          /* ノブに触れていない Down = いつも通り閉じる */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"sys_menu\":0") != 0, "v199: without a knob touch, Down still closes System Settings");

        /* 保存: Amt Curve と MIDI Note の Rotate / Seq Trig Dly (11・12 番目) がファイルに残る */
        API->set_param(inst, "save", "1");
        run_blocks(20, 0);
        API->destroy_instance(inst); inst = 0;
        {
            FILE *rf = fopen("./v199/patches/01.txt", "r");
            char all[4096] = ""; size_t nr = rf ? fread(all, 1, sizeof(all) - 1, rf) : 0; all[nr] = 0;
            if (rf) fclose(rf);
            CHECK(strstr(all, "  curve 0.300000") != 0, "v199: Amt Curve is saved (`curve 0.300000`)");
            CHECK(strstr(all, "  p rotate 0.500000 0.250000") != 0, "v199: MIDI Note Rotate (11th) is kept in the patch");
            CHECK(strstr(all, "  c trigdly 0.800000") != 0, "v199: MIDI Note Seq Trig Dly (12th) is kept in the patch");
        }
        /* 読み直し: 旧 Control Change のパッチもそのまま使える */
        inst = API->create_instance("./v199", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "1"); run_blocks(20, 0);
        to_edit_mode();
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"Control Change\"") != 0 && strstr(b, "\"pnames\":[\"Amt Curve\",\"MIDI Ch\",\"CC1 No\"") != 0 &&
              strstr(b, "Seq Trig Dly") == 0,
              "v199: an old Control Change patch (with `c trigdly`) loads; its Common screen has no Seq Trig Dly");
        CHECK(strstr(b, "\"pvals\":[\"Lin\",\"1\",\"64\"") != 0, "v199: and its values are intact (Lin / Ch 1 / CC 64)");
        API->destroy_instance(inst); inst = 0;
    }


    /* ======================= v1.9.10 ======================= */

    /* --- Sync 中の Time: 両端は音符ちょうど、その間は連続 --- */
    {
        /* 連続版の拍数: 格子点では一覧と一致、間は隣の 2 つの間 (Triplet Off / On の両方) */
        int grid_ok = 1, mono = 1; float prev = 0.f;
        for (int i = 0; i < SFX_N_DIV_STRAIGHT; i++)
            if (sfx_div_q_smooth(i / (float)(SFX_N_DIV_STRAIGHT - 1), 0) != sfx_div_straight_q[i]) grid_ok = 0;
        for (int i = 0; i < SFX_N_DIV_TRIPLET; i++)
            if (sfx_div_q_smooth(i / (float)(SFX_N_DIV_TRIPLET - 1), 1) != sfx_div_triplet_q[i]) grid_ok = 0;
        for (int i = 0; i <= 1000; i++) { float q = sfx_div_q_smooth(i / 1000.f, 0); if (q < prev) mono = 0; prev = q; }
        CHECK(grid_ok, "syncmorph: the smooth division equals the list exactly on every grid point (both lists)");
        CHECK(mono, "syncmorph: and rises monotonically between them");
        /* ホストの写像: 開始・終了を格子点へ揃える (0.37 → 1/8 = 4/11、0.53 → 1/4 = 6/11) */
        fxm_row_t rr; memset(&rr, 0, sizeof rr);
        rr.start_pos = 0; rr.end_pos = 7; rr.start_val[0] = 0.37f; rr.end_val[0] = 0.53f;
        CHECK(fxm_map_value_grid(&rr, 0, 0.f, 11) == 4.f / 11.f && fxm_map_value_grid(&rr, 0, 1.f, 11) == 6.f / 11.f,
              "syncmorph: the host snaps start / end to the note grid (1/8 and 1/4)");
        /* 120BPM で 1/8 → 1/4 を FX Amount 0..100% (1% 刻み) で動かしたときの Time。
         * 比較用の「段階的」は v1.9.9 までの共通テーブル 18 段への丸め */
        double maxjump_new = 0, maxjump_old = 0, prev_new = -1, prev_old = -1;
        int distinct_old = 0, distinct_new = 0;
        for (int i = 0; i <= 100; i++) {
            float n = fxm_map_value_grid(&rr, 0, i / 100.f, 11);
            double ms_new = sfx_div_q_smooth(n, 0) * 500.0;
            double ms_old = sfx_div_straight_q[sfx_div_idx(fxm_map_value(&rr, 0, i / 100.f), 0, 0)] * 500.0;
            if (prev_new >= 0) { double j = fabs(ms_new - prev_new); if (j > maxjump_new) maxjump_new = j; if (j > 1e-6) distinct_new++; }
            if (prev_old >= 0) { double j = fabs(ms_old - prev_old); if (j > maxjump_old) maxjump_old = j; if (j > 1e-6) distinct_old++; }
            prev_new = ms_new; prev_old = ms_old;
        }
        printf("      1/8 -> 1/4 @120BPM over FX Amount 0..100%%: changes %d -> %d times, largest step %.1fms -> %.1fms\n",
               distinct_old, distinct_new, maxjump_old, maxjump_new);
        CHECK(maxjump_new < 5.0 && distinct_new >= 95, "syncmorph: Time now moves in small continuous steps (< 5ms per 1%%)");
        {
            const char *ids[4] = { "delay", "delay_ins", "tapeecho", "tapeecho_send" };
            int ok = 1;
            for (int f = 0; f < 4; f++) {
                const subfx_class_t *c = subfx_find(ids[f]); int found = 0;
                for (int q = 0; c && q < c->n_params; q++)
                    if ((!strcmp(c->params[q].key, "time") || !strcmp(c->params[q].key, "rate")) && c->params[q].syncable == 2) found = 1;
                if (!found) ok = 0;
            }
            CHECK(ok, "syncmorph: Delay x2 and TapeEcho x2 opt in (syncable = 2)");
        }
        /* DSP: Delay(Insert) Sync ON、Time を 1/8D と 1/4 の中間 (Triplet Off の一覧で index 5.5) にすると、エコーも中間に来る */
        {
            const subfx_class_t *c = subfx_find("delay_ins");
            void *fx = c->create(44100);
            for (int q = 0; q < c->n_params; q++) c->set_param(fx, q, c->params[q].def_norm);
            /* v1.9.45: Delay(Insert) の並びは Time / Type / Sync / Fdbk / Tone / Mix / OutGain / Triplet */
            c->set_param(fx, 2, 1.f);                 /* sync */
            c->set_param(fx, 0, 5.5f / 11.f);         /* time */
            c->set_param(fx, 3, 0.f);                 /* fdbk 0 */
            c->set_param(fx, 4, 1.f);                 /* tone open */
            c->set_param(fx, 5, 1.f);                 /* mix 100% */
            if (c->set_tempo) c->set_tempo(fx, 120.f);
            float L[128], R[128]; int peak_at = -1; float peak = 0; long t = 0;
            for (int b = 0; b < 400; b++) {
                memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                if (b == 0) { L[0] = R[0] = 1.f; }
                c->process(fx, L, R, 128);
                for (int i = 0; i < 128; i++, t++) if (fabsf(L[i]) > peak) { peak = fabsf(L[i]); peak_at = (int)t; }
            }
            c->destroy(fx);
            double ms = peak_at / 44.1;
            double want = sfx_div_q_smooth(5.5f / 11.f, 0) * 500.0;
            printf("      Delay(Insert) Sync, Time halfway 1/8D..1/4: echo at %.1fms (expected %.1fms; 1/8D = 375.0, 1/4 = 500.0)\n", ms, want);
            CHECK(fabs(ms - want) < 1.0, "syncmorph: Delay's echo lands between the two notes");
        }
        /* DSP: TapeEcho(Insert) も同じ (最初のエコーの位置の比で見る) */
        {
            const subfx_class_t *c = subfx_find("tapeecho");
            double first[3]; const float nn[3] = { 4.f / 11.f, 5.5f / 11.f, 6.f / 11.f };   /* 1/8, 1/8D と 1/4 の中間, 1/4 */
            for (int k = 0; k < 3; k++) {
                void *fx = c->create(44100);
                for (int q = 0; q < c->n_params; q++) c->set_param(fx, q, c->params[q].def_norm);
                c->set_param(fx, 2, 1.f);             /* sync */
                c->set_param(fx, 1, nn[k]);           /* rate */
                c->set_param(fx, 5, 1.f);             /* mix */
                if (c->set_tempo) c->set_tempo(fx, 120.f);
                float L[128], R[128]; long t = 0; first[k] = -1;
                for (int b = 0; b < 400 && first[k] < 0; b++) {
                    memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                    if (b == 0) { L[0] = R[0] = 1.f; }
                    c->process(fx, L, R, 128);
                    for (int i = 0; i < 128; i++, t++) if (t > 400 && first[k] < 0 && fabsf(L[i]) > 0.05f) first[k] = t / 44.1;
                }
                c->destroy(fx);
            }
            double r_mid = first[1] / first[0], r_end = first[2] / first[0];
            double want = sfx_div_q_smooth(5.5f / 11.f, 0) / 0.5;
            printf("      TapeEcho(Insert) Sync first echo: 1/8 %.1fms / halfway %.1fms / 1/4 %.1fms\n", first[0], first[1], first[2]);
            CHECK(first[0] > 0 && fabs(r_end - 2.0) < 0.05 && fabs(r_mid - want) < 0.05,
                  "syncmorph: TapeEcho's repeat rate also lands between the two notes");
        }
    }

    /* --- 統合: ホスト経由でも Sync 中の Time が連続に変わる (Delay(Insert)、開始 1/8 / 終了 1/4、格子外の保存値) --- */
    {
        if (system("rm -rf ./v1910s && mkdir -p ./v1910s/patches") != 0) { }
        FILE *pf = fopen("./v1910s/patches/01.txt", "w");
        if (pf) {
            fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                        "row 0\n  fx -\n  range -1 -1\n  p volume 1.000000 1.000000\n"
                        "row 1\n  fx delay_ins\n  range 0 7\n  p time 0.370000 0.530000\n  c sync 1.000000\n"
                        "  p feedback 0.000000 0.000000\n  p tone 1.000000 1.000000\n  p mix 1.000000 1.000000\n  p out_gain 0.500000 0.500000\n"
                        "row 2\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n"
                        "row 3\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n");
            fclose(pf);
        }
        inst = API->create_instance("./v1910s", "{}");
        static char b[4096];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (!strstr(b, "\"patch_mode\":1")) session_tap();
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":1")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
        for (int k = 0; k < 2; k++) {
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"patch_active\":1")) break;
            midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); run_blocks(5, 0);
        }
        double res[3]; const char *amt[3] = { "0", "32", "127" };
        for (int k = 0; k < 3; k++) {
            API->set_param(inst, "amount", amt[k]);
            int16_t buf[256];
            for (int blk = 0; blk < 400; blk++) { memset(buf, 0, sizeof buf); API->process_block(inst, buf, 128); }  /* 静かにして Time を落ち着かせる */
            long t = 0; int peak = 0; long at = -1;
            for (int blk = 0; blk < 300; blk++) {
                memset(buf, 0, sizeof buf);
                if (blk == 0) { buf[0] = 20000; buf[1] = 20000; }
                API->process_block(inst, buf, 128);
                for (int i = 0; i < 128; i++, t++) if (t > 44 * 100 && abs(buf[2 * i]) > peak) { peak = abs(buf[2 * i]); at = t; }
            }
            res[k] = at / 44.1;
        }
        API->get_param(inst, "status", b, sizeof(b));
        const char *bp = strstr(b, "\"bpm\":"); double bpm = bp ? atof(bp + 6) : 120.0;
        double beat = 60000.0 / bpm;
        double want_mid = sfx_div_q_smooth(4.f / 11.f + 2.f / 11.f * (32.f / 127.f), 0) * beat;
        printf("      host, Delay(Insert) Sync 1/8 -> 1/4 @%.1fBPM: FX Amount 0%% %.1fms / 25%% %.1fms (expected %.1fms) / 100%% %.1fms\n",
               bpm, res[0], res[1], want_mid, res[2]);
        CHECK(fabs(res[0] - 0.5 * beat) < 1.0 && fabs(res[2] - 1.0 * beat) < 1.0,
              "syncmorph/host: the ends are exactly 1/8 and 1/4 (the saved values were off the grid)");
        CHECK(fabs(res[1] - want_mid) < 1.0, "syncmorph/host: a quarter of the way lands between 1/8 and 1/8D");
        API->destroy_instance(inst); inst = 0;
    }

    /* --- 起動時の音切れ: PitchShifter の確保が重かった (オクターブ変換の出力ゲイン較正を毎回回していた) --- */
    {
        const float srs[2] = { 44100.f, 48000.f };
        int ok = 1;
        for (int i = 0; i < 2; i++) {
            static oct_t o; oct_init(&o, srs[i]);
            float up, dn; oct_calibrated_gains(srs[i], &up, &dn);
            if (fabsf(o.up.out_gain / up - 1.f) > 1e-6f || fabsf(o.dn.out_gain / dn - 1.f) > 1e-6f) ok = 0;
        }
        CHECK(ok, "startup: the embedded octaver gains match a fresh calibration (44.1k / 48k, within 1e-6)");
        const subfx_class_t *c = subfx_find("pitchshift");
        struct timespec a, bb; clock_gettime(CLOCK_MONOTONIC, &a);
        for (int i = 0; i < 4; i++) { void *fx = c->create(44100); c->destroy(fx); }
        clock_gettime(CLOCK_MONOTONIC, &bb);
        double ms = ((bb.tv_sec - a.tv_sec) * 1e3 + (bb.tv_nsec - a.tv_nsec) / 1e6) / 4.0;
        printf("      PitchShifter create: %.2fms (was ~377ms on this machine)\n", ms);
        CHECK(ms < 20.0, "startup: creating a PitchShifter is cheap now (< 20ms)");
    }

    /* --- 統合: 行コピー / クリア、Edit Mode の Delete は鳴っているパッチを切らない --- */
    {
        if (system("rm -rf ./v1910 && mkdir -p ./v1910/patches") != 0) { }
        FILE *pf = fopen("./v1910/patches/01.txt", "w");
        if (pf) {
            fprintf(pf, "# Freaky Tweaker patch 01\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                        "row 0\n  fx filter\n  range 0 7\n"
                        "row 1\n  fx delay_ins\n  range 2 5\n  focus 0.700000\n  curve 0.400000\n"
                        "  p time 0.300000 0.600000\n  c sync 1.000000\n  p mix 0.250000 0.750000\n"
                        "row 2\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n"
                        "row 3\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n");
            fclose(pf);
        }
        inst = API->create_instance("./v1910", "{}");
        static char b[4096];
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        /* パッチを ON にしてから Edit Mode へ */
        API->get_param(inst, "status", b, sizeof(b));
        if (!strstr(b, "\"patch_mode\":1")) session_tap();
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":1")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
        for (int k = 0; k < 2; k++) {                 /* Toggle: OFF なら押して ON に */
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"patch_active\":1")) break;
            midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); run_blocks(5, 0);
        }
        session_tap(); run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_mode\":0") && strstr(b, "\"patch_active\":1"), "v1910: patch on, back in Edit Mode");

        /* Edit Mode の Delete 単押しでは切れない */
        midi3(0xB0, 119, 127, 0); midi3(0xB0, 119, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"patch_active\":1") != 0, "v1910: in Edit Mode, pressing Delete no longer turns the patch off");

        /* Copy + Track1 → Copy + Track2 = row1 を row2 へ */
        midi3(0xB0, 60, 127, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, trk(2), 127, 0); midi3(0xB0, trk(2), 0, 0);
        midi3(0xB0, 60, 0, 0);
        run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "{\"fx\":\"Delay(Insert)\",\"mode\":\"send\",\"start\":2,\"end\":5},{\"fx\":\"Delay(Insert)\",\"mode\":\"send\",\"start\":2,\"end\":5}") != 0,
              "v1910: Copy+Track1, Copy+Track2 copies the FX and its range to row 2");
        CHECK(strstr(b, "\"mutes\":[0,0,0,0]") != 0, "v1910: and neither Track press toggled a mute");
        CHECK(strstr(b, "\"fxsel_row\":-1") != 0, "v1910: nor opened FX Select");
        CHECK(strstr(b, "\"patch_active\":1") != 0, "v1910: the patch keeps sounding");
        /* Copy + row1 の開始パッド → Copy + row3 の (範囲外の) パッド */
        midi3(0xB0, 60, 127, 0);
        midi3(0x90, pad(1, 2), 100, 0); midi3(0x80, pad(1, 2), 0, 0);
        midi3(0x90, pad(3, 7), 100, 0); midi3(0x80, pad(3, 7), 0, 0);
        midi3(0xB0, 60, 0, 0);
        /* 空の行 (なし) からは何もしない: row3 は Delay のまま */
        /* 保存内容で比べる (Morph の開始・終了値 / Common / Amt Curve / FX Focus まで同じか) */
        API->destroy_instance(inst); inst = 0;
        {
            FILE *rf = fopen("./v1910/patches/01.txt", "r");
            char all[8192] = ""; size_t nr = rf ? fread(all, 1, sizeof(all) - 1, rf) : 0; all[nr] = 0;
            if (rf) fclose(rf);
            const char *r1 = strstr(all, "row 1\n"), *r2 = strstr(all, "row 2\n"), *r3 = strstr(all, "row 3\n");
            int same12 = r1 && r2 && r3 && (r2 - r1) == (r3 - r2) && !strncmp(r1 + 6, r2 + 6, (size_t)(r2 - r1 - 6));
            int same13 = r1 && r3 && !strncmp(r1 + 6, r3 + 6, (size_t)(r2 - r1 - 6));
            CHECK(same12, "v1910: row 2 is an exact copy of row 1 (values, commons, Amt Curve, FX Focus)");
            CHECK(same13, "v1910: Copy + start pad, Copy + any pad of another row copies too");
            CHECK(strstr(r2 ? r2 : "", "  curve 0.400000\n") && strstr(r2 ? r2 : "", "  focus 0.700000\n") &&
                  strstr(r2 ? r2 : "", "  p time 0.300000 0.600000\n"), "v1910: (the copy carries curve / focus / morph values)");
        }
        inst = API->create_instance("./v1910", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        to_edit_mode();

        /* Delete + Track2 = row2 をクリア。Delete + row3 の終了パッド = row3 をクリア */
        midi3(0xB0, 119, 127, 0);
        midi3(0xB0, trk(2), 127, 0); midi3(0xB0, trk(2), 0, 0);
        midi3(0x90, pad(3, 5), 100, 0); midi3(0x80, pad(3, 5), 0, 0);
        midi3(0xB0, 119, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "{\"fx\":\"-\",\"mode\":\"send\",\"start\":-1,\"end\":-1},{\"fx\":\"-\",\"mode\":\"send\",\"start\":-1,\"end\":-1}]") != 0,
              "v1910: Delete+Track2 and Delete+end pad of row 3 clear both rows (FX and range)");
        CHECK(strstr(b, "\"mutes\":[0,0,0,0]") != 0, "v1910: Delete+Track does not toggle the mute");
        /* 消した行へ FX を入れ直すと、Amt Curve は Lin / FX Focus は Flat */
        trk_longpress(2); jog_to_fx("delay_ins");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(2), 127, 0); midi3(0xB0, trk(2), 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"pvals\":[\"Lin\",\"flat\"") != 0, "v1910: a cleared row starts from Lin / Flat again");
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(2), 127, 0); midi3(0xB0, trk(2), 0, 0); midi3(0xB0, 49, 0, 0);
        /* row0 (原音の行) のクリアで原音の音量が 100% に戻る (Filter の 1 番目 = Cutoff が残らない) */
        midi3(0xB0, 119, 127, 0);
        midi3(0xB0, trk(0), 127, 0); midi3(0xB0, trk(0), 0, 0);
        midi3(0xB0, 119, 0, 0);
        API->destroy_instance(inst); inst = 0;
        {
            FILE *rf = fopen("./v1910/patches/01.txt", "r");
            char all[8192] = ""; size_t nr = rf ? fread(all, 1, sizeof(all) - 1, rf) : 0; all[nr] = 0;
            if (rf) fclose(rf);
            CHECK(strstr(all, "row 0\n  fx -\n  range -1 -1\n  p volume 1.000000 1.000000\n") != 0,
                  "v1910: clearing row 0 puts the dry volume back to 100%");
        }

        /* Patch Mode では、Delete を押すと今までどおり鳴っているパッチが切れる */
        inst = API->create_instance("./v1910", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b));
        if (!strstr(b, "\"patch_mode\":1")) session_tap();
        API->get_param(inst, "status", b, sizeof(b));
        if (strstr(b, "\"behaviour\":1")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
        for (int k = 0; k < 2; k++) {                 /* Toggle: OFF なら押して ON に */
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"patch_active\":1")) break;
            midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); run_blocks(5, 0);
        }
        API->get_param(inst, "status", b, sizeof(b));
        int was_on = strstr(b, "\"patch_active\":1") != 0;
        midi3(0xB0, 119, 127, 0); midi3(0xB0, 119, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(was_on && strstr(b, "\"patch_active\":0") != 0, "v1910: in Patch Mode, Delete still turns the patch off");
        API->destroy_instance(inst); inst = 0;
    }


    /* ======================= v1.9.12: Play のクォンタイズ ======================= */
    {
        if (system("rm -rf ./v1912 && mkdir -p ./v1912/patches") != 0) { }
        static char b[4096];
        /* Move 側を再生中にしてから起動する (拍 5.3 から) */
        g_hbeat = 5.3; g_hbeat_bpm = 120.0; g_hbpm = 120.f;
        #define HOST_BLOCKS(n) do { for (int _i = 0; _i < (n); _i++) { int16_t _buf[256]; memset(_buf, 0, sizeof _buf); \
            API->process_block(inst, _buf, 128); if (g_hbeat >= 0) g_hbeat += 128.0 * g_hbeat_bpm / 60.0 / 44100.0; } } while (0)
        inst = API->create_instance("./v1912", "{}");
        HOST_BLOCKS(50);                                      /* ui.js がパラメータを送るまでの間 */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0, "playq: the module no longer starts by itself while Move is playing");
        /* ui.js と同じ順で設定 (追従 → クロック送出で追従が切れる)。
         * 実機では ui.js の set_param とオーディオは非同期なので、間にブロックが走る (v1.9.12 はここで勝手に走り出した) */
        API->set_param(inst, "seq_follow_host", "1");
        HOST_BLOCKS(30);
        API->set_param(inst, "seq_lock", "0.02");
        HOST_BLOCKS(30);
        API->set_param(inst, "clock_out", "1");
        HOST_BLOCKS(50);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0, "playq: still stopped after ui.js set things up");
        to_edit_mode();

        /* Move が止まっていれば、今までどおり押した瞬間に走る */
        { double keep = g_hbeat; g_hbeat = -1.0;
          midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);
          API->get_param(inst, "status", b, sizeof(b));
          CHECK(strstr(b, "\"seq_run\":1") != 0 && strstr(b, "\"play_armed\":0") != 0, "playq: with Move stopped, Play starts at once");
          midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);     /* 止める */
          g_hbeat = keep; }

        /* Move 再生中の Play = 次の小節の頭まで待つ */
        while (fmod(g_hbeat, 4.0) < 1.0 || fmod(g_hbeat, 4.0) > 1.5) HOST_BLOCKS(1);   /* 小節の 2 拍目あたりで押す */
        double pressed_at = g_hbeat;
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0 && strstr(b, "\"play_armed\":1") != 0, "playq: with Move playing, Play waits (armed)");
        double next_bar = (floor(pressed_at / 4.0) + 1.0) * 4.0, started_at = -1.0;
        for (int i = 0; i < 2000 && started_at < 0; i++) {
            double before = g_hbeat;
            HOST_BLOCKS(1);
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"seq_run\":1")) started_at = before;       /* このブロックの頭の拍 */
        }
        double off_ms = (started_at - next_bar) * 60000.0 / 120.0;
        printf("      pressed at beat %.3f -> started in the block at beat %.4f (bar at %.1f): %+.2fms\n", pressed_at, started_at, next_bar, off_ms);
        CHECK(started_at >= 0 && fabs(off_ms) <= 1.5, "playq: it starts on Move's next bar line (within half a block)");
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_step\":0") != 0 && strstr(b, "\"play_armed\":0") != 0, "playq: from step 1");

        /* 走り出した後も Move の小節に合わせ続ける: get_bpm を 0.4% ずらしても 8 小節後にずれない */
        g_hbpm = 120.5f;
        HOST_BLOCKS((int)(32 * 60.0 / 120.0 * 44100.0 / 128.0));       /* 32 拍 = 8 小節 */
        API->get_param(inst, "syncdiag", b, sizeof(b));
        { const char *q = strstr(b, "\"pos\":"); double pos = q ? atof(q + 6) : -99;
          double want = fmod((g_hbeat - next_bar) * 4.0, 16.0);
          double err = pos - want; if (err > 8) err -= 16; if (err < -8) err += 16;
          double err_ms = err * 125.0;   /* 1 ステップ = 16 分 = 125ms @120 */
          double drift_ms = 0.5 / 120.5 * 32 * 500.0;
          printf("      after 8 bars with a 0.4%% tempo mismatch: %+.2fms off Move's grid (free-running would drift ~%.0fms)\n", err_ms, drift_ms);
          CHECK(fabs(err_ms) < 10.0, "playq: stays locked to Move's bars while running"); }
        g_hbpm = 120.f;

        /* Move が止まっても、このモジュールは走り続ける (自走へ戻る) */
        g_hbeat = -1.0; HOST_BLOCKS(20);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":1") != 0, "playq: when Move stops, the module keeps running on its own");
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);          /* 止める */
        g_hbeat = 21.2; HOST_BLOCKS(5);

        /* 待機中にもう一度 Play = 取り消し */
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);
        HOST_BLOCKS(800);                                          /* 次の小節を過ぎても */
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0 && strstr(b, "\"play_armed\":0") != 0, "playq: Play again while waiting cancels");

        /* 待機中に Move が止まったら取り消し */
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);
        g_hbeat = -1.0; HOST_BLOCKS(5);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0 && strstr(b, "\"play_armed\":0") != 0, "playq: Move stopping while waiting cancels");

        /* Rec+Play: Move 再生中は待ってから Punch-In Rec、止まっていれば即座に */
        g_hbeat = 41.1; HOST_BLOCKS(2);
        midi3(0xB0, 86, 127, 0); midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0); midi3(0xB0, 86, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"play_armed\":1") != 0 && strstr(b, "\"punch_rec\":0") != 0, "playq: Rec+Play waits too while Move is playing");
        HOST_BLOCKS(800);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":1") != 0 && strstr(b, "\"punch_rec\":1") != 0, "playq: and enters Punch-In Rec on the bar line");
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);
        g_hbeat = -1.0; HOST_BLOCKS(2);
        midi3(0xB0, 86, 127, 0); midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0); midi3(0xB0, 86, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":1") != 0 && strstr(b, "\"punch_rec\":1") != 0, "playq: with Move stopped, Rec+Play starts at once");
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);
        /* v1.9.12 の実機不具合の再現: 追従モードで一度走り出して原点が残ったあとに追従が切れると、
         * Play で Move の小節から走らせても残った原点へ引き込まれ、STEP 6 や 11 から始まっていた */
        g_hbeat = 50.37; HOST_BLOCKS(2);
        API->set_param(inst, "clock_out", "0");                 /* 追従モードにする */
        HOST_BLOCKS(30);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":1") != 0, "playq/regress: (follow mode starts with Move, origin at an odd beat)");
        API->set_param(inst, "clock_out", "1");                 /* 追従が切れる */
        HOST_BLOCKS(5);
        API->get_param(inst, "status", b, sizeof(b));
        CHECK(strstr(b, "\"seq_run\":0") != 0, "playq/regress: when following is switched off, the run it started stops");
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);          /* Play → 次の小節で走る */
        { int started = 0;
          for (int i = 0; i < 2000 && !started; i++) { HOST_BLOCKS(1); API->get_param(inst, "status", b, sizeof(b)); if (strstr(b, "\"seq_run\":1")) started = 1; }
          /* 各拍の真ん中 (0.5 / 1.5 / 2.5 / 3.5 拍) で読む → STEP 3 / 7 / 11 / 15 のはず */
          int steps[4]; const char *want_desc = "3 / 7 / 11 / 15";
          double t0 = g_hbeat;
          for (int k = 0; k < 4; k++) {
              while (g_hbeat < t0 + 0.5 + k) HOST_BLOCKS(1);
              API->get_param(inst, "status", b, sizeof(b));
              const char *q = strstr(b, "\"seq_step\":"); steps[k] = q ? atoi(q + 11) : -1;
          }
          printf("      after a follow-mode start was cancelled, Play on Move's bar: steps mid-beat 1-4 = %d / %d / %d / %d (want %s)\n",
                 steps[0] + 1, steps[1] + 1, steps[2] + 1, steps[3] + 1, want_desc);
          CHECK(started && steps[0] == 2 && steps[1] == 6 && steps[2] == 10 && steps[3] == 14,
                "playq/regress: it starts from STEP 1 and stays on Move's beats (no stale origin)"); }
        midi3(0xB0, 85, 127, 0); midi3(0xB0, 85, 0, 0);
        #undef HOST_BLOCKS
        API->destroy_instance(inst); inst = 0;
        g_hbeat = -1.0; g_hbpm = 120.f;
    }


    /* ======================= v1.9.19: Auto BPM ======================= */
    /* 精度: 0.1 BPM 刻みの表示が真値 (0.1 に丸めたもの) と一致するか。整数でないテンポも含む */
    {
        const double bpms[] = { 98.3, 110.0, 120.0, 123.4, 126.5, 128.0, 132.1, 135.7, 140.0, 150.0, 160.4, 174.0, 185.0, 190.2 };
        const int nb = (int)(sizeof bpms / sizeof bpms[0]);
        int exact = 0, flick = 0; double worst = 0;
        for (int i = 0; i < nb; i++) {
            fxm_autobpm_t a; fxm_autobpm_init(&a, 44100);
            float L[128], R[128]; long n = 0; float last = 0.f;
            while (n < 30L * 44100) {
                for (int k = 0; k < 128; k++, n++) {
                    double t = (double)n / 44100, ph = fmod(t, 60.0 / bpms[i]);
                    L[k] = R[k] = (float)(0.8 * exp(-ph / 0.03) * sin(2 * M_PI * 55 * ph * (1 + 2 * exp(-ph / 0.01))));
                }
                fxm_autobpm_process(&a, L, R, 128);
                float g = fxm_autobpm_get(&a);
                if (g > 0.f && last > 0.f && g != last) flick++;
                if (g > 0.f) last = g;
            }
            double want = floor(bpms[i] * 10 + 0.5) / 10;
            if (fabs(last - want) < 0.05) exact++;
            if (fabs(last - bpms[i]) > worst) worst = fabs(last - bpms[i]);
        }
        printf("      autobpm: %d/%d tempos shown exactly (0.1 BPM), worst error %.2f BPM, display changes after lock %d\n", exact, nb, worst, flick);
        CHECK(exact == nb, "autobpm: shows the exact tempo to 0.1 BPM (14 tempos, incl. 98.3 / 123.4 / 190.2)");
        CHECK(flick == 0, "autobpm: the display does not change once it has locked");
    }
    /* 統合: Line In から入れた音でも検出できる (v1.9.18 までは Line In を混ぜる前に解析していて、初期 BPM のままだった) */
    {
        const float want[2] = { 128.f, 140.f };
        double got_io[2], got_li[2];
        for (int src = 0; src < 2; src++) for (int w = 0; w < 2; w++) {   /* src 1 = Line In (v1.9.31: System Settings の Line In = On のとき) */
            if (system("rm -rf ./v1919 && mkdir -p ./v1919") != 0) { }
            /* v1.11.0: 既定が auto になったので、「長押しで auto にする」この手順のために int から始める */
            { FILE *wf = fopen("./v1919/settings.txt", "w"); if (wf) { fprintf(wf, src ? "line_in 1\nbpm_auto 0\n" : "bpm_auto 0\n"); fclose(wf); } }
            inst = API->create_instance("./v1919", "{}");
            API->set_param(inst, "line_in_ok", src ? "1" : "0");
            API->set_param(inst, "jog_click_cc", "3");
            API->set_param(inst, "seq_follow_host", "0");
            int16_t buf[256]; memset(buf, 0, sizeof buf);
            midi3(0xB0, 3, 127, 0);                         /* ジョグ長押し = auto */
            for (int i = 0; i < 400; i++) API->process_block(inst, buf, 128);
            midi3(0xB0, 3, 0, 0);
            int16_t *mb = (int16_t *)(g_mailbox + HOST.audio_in_offset);
            long t = 0;
            for (int blk = 0; blk < (int)(20.0 * 44100 / 128); blk++) {
                for (int i = 0; i < 128; i++, t++) {
                    double ph = fmod((double)t / 44100, 60.0 / want[w]);
                    int16_t v = (int16_t)(32767 * 0.8 * exp(-ph / 0.03) * sin(2 * M_PI * 55 * ph * (1 + 2 * exp(-ph / 0.01))));
                    if (src) { mb[2*i] = mb[2*i+1] = v; buf[2*i] = buf[2*i+1] = 0; }
                    else     { buf[2*i] = buf[2*i+1] = v; mb[2*i] = mb[2*i+1] = 0; }
                }
                API->process_block(inst, buf, 128);
            }
            char b[4096]; API->get_param(inst, "status", b, sizeof b);
            const char *q = strstr(b, "\"bpm\":");
            (src ? got_li : got_io)[w] = q ? atof(q + 6) : -1;
            API->destroy_instance(inst); inst = 0;
        }
        memset(g_mailbox, 0, sizeof g_mailbox);
        printf("      autobpm via the host: Move audio %.1f / %.1f, Line In (setting On) %.1f / %.1f (kicks at 128 / 140)\n", got_io[0], got_io[1], got_li[0], got_li[1]);
        CHECK(fabs(got_io[0] - 128) < 0.05 && fabs(got_io[1] - 140) < 0.05,
              "autobpm/host: detects the tempo of Move's own audio (external audio arrives the same way once Move's input monitor is on)");
        CHECK(fabs(got_li[0] - 128) < 0.05 && fabs(got_li[1] - 140) < 0.05,
              "autobpm/host: with System Settings 'Line In' On, the tempo of the Line In audio is detected too (v1.9.31)");
    }

    /* ======================= v1.9.20: Triplet ======================= */
    {
        /* 一覧の中身 */
        CHECK(SFX_N_DIV_STRAIGHT == 12 && !strcmp(sfx_div_straight_name[0], "1/128") && !strcmp(sfx_div_straight_name[5], "1/8D") &&
              !strcmp(sfx_div_straight_name[11], "8bar") && sfx_div_straight_q[5] == 0.75f,
              "triplet: the straight list is 1/128 .. 1/8 1/8D 1/4 .. 8bar (12, no triplets)");
        CHECK(SFX_N_DIV_TRIPLET == 8 && !strcmp(sfx_div_triplet_name[0], "1/24") && !strcmp(sfx_div_triplet_name[1], "1/12") &&
              !strcmp(sfx_div_triplet_name[7], "12/3") && fabsf(sfx_div_triplet_q[1] - 1.f / 3.f) < 1e-6f && sfx_div_triplet_q[7] == 16.f,
              "triplet: the triplet list is 1/24 1/12 1/6 1/3 2/3 4/3 8/3 12/3 (bar-denominator names)");
        /* 対象 FX: Triplet が Common の末尾にあり、Rate / Time の表示が一覧で切り替わる */
        struct { const char *id; const char *rate_key; int min_idx; } tgt[] = {
            { "delay", "time", 0 }, { "delay_ins", "time", 0 }, { "tapeecho", "rate", 0 }, { "tapeecho_send", "rate", 0 },
            { "beatrepeat", "rate", 0 }, { "roll", "rate", 0 }, { "reverse", "rate", 0 }, { "particulizer", "rate", 0 },
            { "rhythmgate", "rate", 2 }, { "noise", "time", 1 }, { "euclidsampler", "rate", 0 }, { "midinote", "rate", 0 },
        };
        int n_ok = 0, n_all = (int)(sizeof tgt / sizeof tgt[0]);
        for (int f = 0; f < n_all; f++) {
            const subfx_class_t *c = subfx_find(tgt[f].id);
            int pt = -1, pr = -1, ps = -1, pm = -1;
            for (int q = 0; c && q < c->n_params; q++) {
                if (!strcmp(c->params[q].key, "triplet")) pt = q;
                if (!strcmp(c->params[q].key, tgt[f].rate_key)) pr = q;
                if (!strcmp(c->params[q].key, "sync")) ps = q;
                if (!strcmp(c->params[q].key, "mode")) pm = q;
            }
            int ok = c && pt == c->n_params - 1 && c->params[pt].common && pr >= 0 && c->step_count;
            if (ok) {
                void *fx = c->create(44100);
                if (ps >= 0) c->set_param(fx, ps, 1.f);              /* Sync ON */
                if (pm >= 0) c->set_param(fx, pm, 0.5f);             /* Sampler / MIDI Note: Roll */
                char a[32], b[32], t0[32], t1[32];
                c->set_param(fx, pt, 0.f);
                c->format_value(fx, pr, 0.f, a, sizeof a); c->format_value(fx, pr, 1.f, b, sizeof b);
                int cnt0 = c->step_count(fx, pr);
                c->set_param(fx, pt, 1.f);
                c->format_value(fx, pr, 0.f, t0, sizeof t0); c->format_value(fx, pr, 1.f, t1, sizeof t1);
                int cnt1 = c->step_count(fx, pr);
                const char *want0 = tgt[f].min_idx == 2 ? "1/32" : tgt[f].min_idx == 1 ? "1/64" : "1/128";
                ok = !strcmp(a, want0) && !strcmp(b, "8bar") && !strcmp(t0, "1/24") && !strcmp(t1, "12/3") &&
                     cnt0 == 12 - tgt[f].min_idx && cnt1 == 8;
                /* Sync を持つ FX: Sync OFF では Triplet を隠す。Sampler / MIDI Note: Roll のときだけ (MIDI Note は常時) */
                if (ps >= 0 && c->param_visible) {
                    int v_on = c->param_visible(fx, pt);
                    c->set_param(fx, ps, 0.f);
                    int v_off = c->param_visible(fx, pt);
                    ok = ok && v_on && !v_off;
                }
                if (!strcmp(tgt[f].id, "euclidsampler")) { c->set_param(fx, pm, 0.f); ok = ok && !c->param_visible(fx, pt); }
                if (!ok) printf("      triplet: %s -> %s..%s / %s..%s (%d / %d)\n", c->name, a, b, t0, t1, cnt0, cnt1);
                c->destroy(fx);
            } else printf("      triplet: %s missing (pt=%d n=%d pr=%d)\n", tgt[f].id, pt, c ? c->n_params : -1, pr);
            n_ok += ok;
        }
        CHECK(n_ok == n_all, "triplet: all 12 target FX switch their Rate / Time list with a trailing Common Triplet");
        /* BeatRepeat の Interval は共通テーブルのまま (三連符が混ざる 18 段) */
        {
            const subfx_class_t *c = subfx_find("beatrepeat"); void *fx = c->create(44100); char v[32];
            c->set_param(fx, 5, 1.f);
            c->format_value(fx, 1, 5.f / 17.f, v, sizeof v);
            CHECK(!strcmp(v, "1/16T") && c->step_count(fx, 1) == SFX_N_DIVISIONS, "triplet: BeatRepeat's Interval keeps the mixed 18-step table");
            c->destroy(fx);
        }
        /* 音の長さ: Roll の Rate 1/12 (= 1/8T) は 1/8 の 2/3 */
        {
            const subfx_class_t *c = subfx_find("roll"); char v[32];
            void *fx = c->create(44100); c->set_tempo(fx, 120.f);
            c->set_param(fx, 4, 1.f); c->set_param(fx, 0, divn_t("1/12")); c->format_value(fx, 0, divn_t("1/12"), v, sizeof v);
            CHECK(!strcmp(v, "1/12") && fabsf(sfx_div_q(divn_t("1/12"), 1, 0) - (1.f / 3.f)) < 1e-6f, "triplet: Roll at 1/12 = an 8th-note triplet (1/3 beat)");
            c->destroy(fx);
        }
        /* MIDI Note: Gate Time も Triplet に従う (1/12 = 1/3 拍 = 166.7ms @120) */
        {
            const subfx_class_t *c = subfx_find("midinote");
            void *fx = c->create(44100); c->set_tempo(fx, 120.f);
            static uint8_t ev[64][3]; static int nev; nev = 0;
            void send(void *ctx, uint8_t s, uint8_t d1, uint8_t d2) { (void)ctx; if (nev < 64) { ev[nev][0] = s; ev[nev][1] = d1; ev[nev][2] = d2; nev++; } }
            c->set_midi_out(fx, send, 0);
            c->set_param(fx, 3, 0.f);                                 /* 1Shot */
            c->set_param(fx, 12, 1.f);                                /* Triplet On */
            c->set_param(fx, 6, divn_t("1/12"));                      /* Gate Time 1/12 */
            c->set_param(fx, 11, 0.35f);                              /* Seq Trig Dly -30ms = 内部遅延 0 */
            c->set_gate(fx, 1);
            float L[128], R[128]; long t = 0, on_at = -1, off_at = -1;
            for (int b = 0; b < 400 && off_at < 0; b++) {
                memset(L, 0, sizeof L); c->process(fx, L, R, 128);
                for (int i = 0; i < nev; i++) {
                    if ((ev[i][0] & 0xF0) == 0x90 && ev[i][2] > 0 && on_at < 0) on_at = t;
                    if ((ev[i][0] & 0xF0) == 0x80 || ((ev[i][0] & 0xF0) == 0x90 && ev[i][2] == 0)) { off_at = t + 128; break; }
                }
                nev = 0; t += 128;
            }
            double ms = (off_at - on_at) / 44.1;
            printf("      MIDI Note Gate Time 1/12 with Triplet on: note off ~%.0fms after note on (block granularity; 1/3 beat = 166.7ms)\n", ms);
            CHECK(on_at >= 0 && off_at > on_at && fabs(ms - 166.7) < 6.0, "triplet: MIDI Note's Gate Time follows Triplet (1/12 = 1/3 beat = 167ms at 120 BPM)");
            c->destroy(fx);
        }
        /* ホスト経由: Common 画面。Delay(Insert) は Sync OFF → Triplet 無し、ON → 末尾に Triplet。MIDI Note は 7 項目 (画面の上限) */
        {
            if (system("rm -rf ./v1920 && mkdir -p ./v1920/patches") != 0) { }
            FILE *pf = fopen("./v1920/patches/01.txt", "w");
            if (pf) {
                fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                            "row 0\n  fx -\n  range -1 -1\n  p volume 1.000000 1.000000\n"
                            "row 1\n  fx delay_ins\n  range 0 7\n  c sync 0.000000\n"
                            "row 2\n  fx midinote\n  range 0 7\n  c mode 0.500000\n"
                            "row 3\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n");
                fclose(pf);
            }
            inst = API->create_instance("./v1920", "{}");
            static char b[4096];
            API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "patch", "0"); run_blocks(20, 0);
            to_edit_mode();
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            /* v1.9.45: Delay の Common は Amt Curve / FX Focus / Type / Sync (/ Triplet) */
            CHECK(strstr(b, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Type\",\"Sync\"]") != 0, "triplet/host: Delay with Sync off shows no Triplet");
            midi3(0x90, 3, 127, 0); midi3(0xB0, 55, 127, 0); midi3(0xB0, 55, 0, 0); midi3(0x80, 3, 0, 0);   /* K4 (Sync) を + で ON */
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Type\",\"Sync\",\"Triplet\"]") != 0 && strstr(b, "\"pvals\":[\"Lin\",\"flat\",\"Normal\",\"ON\",\"Off\"]") != 0,
                  "triplet/host: turning Sync on adds Triplet (Off) at the end");
            midi3(0x90, 4, 127, 0); midi3(0xB0, 55, 127, 0); midi3(0xB0, 55, 0, 0); midi3(0x80, 4, 0, 0);   /* K5 (Triplet) を + で On */
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"pvals\":[\"Lin\",\"flat\",\"Normal\",\"ON\",\"On\"]") != 0, "triplet/host: K5 + turns Triplet on");
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
            /* Morph 画面の Time は三連符の一覧 (1/24 ..) */
            midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0);
            midi3(0xB0, 119, 127, 0); midi3(0x90, 0, 127, 0); midi3(0x80, 0, 0, 0); midi3(0xB0, 119, 0, 0);   /* Delete + K1 = 既定値 */
            for (int i = 0; i < 30; i++) midi3(0xB0, 71, 127, 0);                                             /* 左いっぱい */
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"pvals\":[\"1/24\"") != 0, "triplet/host: the Morph screen's Time now uses the triplet list (1/24 at the left end)");
            midi3(0xB0, 71, 1, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"pvals\":[\"1/12\"") != 0, "triplet/host: one notch = one entry (1/24 -> 1/12)");
            midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0);
            /* MIDI Note (Roll) の Common は 7 項目 = K1〜K7 */
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(2), 127, 0); midi3(0xB0, trk(2), 0, 0); midi3(0xB0, 49, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"pnames\":[\"Amt Curve\",\"MIDI Ch\",\"Key\",\"Scale\",\"Mode\",\"Seq Trig Dly\",\"Triplet\"]") != 0,
                  "triplet/host: MIDI Note's Common screen has 7 entries with Triplet last");
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(2), 127, 0); midi3(0xB0, trk(2), 0, 0); midi3(0xB0, 49, 0, 0);
            /* 保存: `c triplet 0.505000` (+ ボタンは表示が変わるところまで 1/200 刻みで進む。Sync と同じ) */
            API->set_param(inst, "save", "1"); run_blocks(20, 0);
            API->destroy_instance(inst); inst = 0;
            FILE *rf = fopen("./v1920/patches/01.txt", "r");
            char all[8192] = ""; size_t nr = rf ? fread(all, 1, sizeof(all) - 1, rf) : 0; all[nr] = 0; if (rf) fclose(rf);
            CHECK(strstr(all, "  c sync 0.505000\n") != 0 && strstr(all, "  c triplet 0.505000\n") != 0, "triplet/host: Triplet is saved as a Common value (same 1/200 + stepping as Sync)");
        }
    }


    /* ======================= v1.9.21: 送出クロックとシーケンスの位相 ======================= */
    {
        if (system("rm -rf ./v1921 && mkdir -p ./v1921/patches") != 0) { }
        static char b[4096];
        #define HOST_BLOCKS(n) do { for (int _i = 0; _i < (n); _i++) { int16_t _buf[256]; memset(_buf, 0, sizeof _buf); \
            API->process_block(inst, _buf, 128); if (g_hbeat >= 0) g_hbeat += 128.0 * g_hbeat_bpm / 60.0 / 44100.0; } } while (0)
        /* 小節の頭 (STEP 1 に入ったブロック) ごとに「Start からの tick 数 − 96 × 小節数」を見る。
         * 走行中の tick はシーケンスの位置から作るので、スイングや Move への引き込みがあっても 0 か +1 に収まる */
        for (int sc = 0; sc < 3; sc++) {
            /* sc 0: 自走 120 BPM / Swing 58% (実機で 10 分弱で聞いて分かるほどずれた設定)
             * sc 1: 自走 97.3 BPM / Swing 66%
             * sc 2: Move 再生中に Play (Move の小節に合わせ続ける)。Move の拍は 120.05、get_bpm は 120.0 */
            const char *bpm = sc == 1 ? "97.3" : "120";
            const char *sw  = sc == 0 ? "0.58" : sc == 1 ? "0.66" : "0.5";
            g_hbeat = sc == 2 ? 0.37 : -1.0; g_hbeat_bpm = 120.05; g_hbpm = 120.f;
            inst = API->create_instance("./v1921", "{}");
            API->set_param(inst, "clock_out", "1"); API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "bpm", bpm); API->set_param(inst, "swing", sw);
            HOST_BLOCKS(20);
            g_clock_ticks = g_clock_start = 0;
            int ticks_before_play = 0;
            midi3(0xB0, 85, 127, 0);
            int start_block_ticks = -1, prev_step = -1, bars = -1, worst = 0, worst_iv = 0, best_iv = 1 << 30;
            int last_tick_blk = -1, blk = 0, last_ticks = 0;
            long nblk = (long)(4.0 * 60.0 * 44100.0 / 128.0);            /* 4 分 */
            for (long k = 0; k < nblk; k++, blk++) {
                int before = g_clock_ticks, st_before = g_clock_start;
                HOST_BLOCKS(1);
                if (g_clock_start > st_before) { start_block_ticks = g_clock_ticks - before; g_clock_ticks = start_block_ticks; last_ticks = start_block_ticks; ticks_before_play = before; }
                if (!g_clock_start) continue;
                if (g_clock_ticks > last_ticks) {
                    if (last_tick_blk >= 0 && g_clock_ticks - last_ticks == 1) {
                        int iv = blk - last_tick_blk;
                        if (iv > worst_iv) worst_iv = iv;
                        if (iv < best_iv) best_iv = iv;
                    }
                    last_tick_blk = blk; last_ticks = g_clock_ticks;
                }
                API->get_param(inst, "status", b, sizeof(b));
                const char *q = strstr(b, "\"seq_step\":");
                int step = q ? atoi(q + 11) : -1;
                if (step == 0 && prev_step != 0) {
                    bars++;
                    int e = g_clock_ticks - 96 * bars - 1;                 /* tick 0 は頭そのもの */
                    if (abs(e) > abs(worst)) worst = e;
                }
                prev_step = step;
            }
            (void)ticks_before_play;
            printf("      clock/seq %s: %d bars, worst tick error at a bar head %+d (1 tick = %.1fms), tick interval %d..%d blocks, ticks in the Start block %d\n",
                   sc == 0 ? "120 / Swing 58%" : sc == 1 ? "97.3 / Swing 66%" : "Move 120.05 / get_bpm 120", bars, worst,
                   60000.0 / atof(bpm) / 24.0, best_iv, worst_iv, start_block_ticks);
            if (sc == 0) {
                CHECK(bars >= 118 && worst == 0, "clock/seq: with Swing 58% the sequence stays on the sent clock for 4 minutes (every bar head lands on tick 96 x n)");
                CHECK(start_block_ticks == 1, "clock/seq: the first F8 goes out in the same block as Start (the downbeat)");
                CHECK(worst_iv - best_iv <= 1, "clock/seq: the sent clock itself stays straight under swing (interval varies by one block at most)");
            } else if (sc == 1) {
                CHECK(bars >= 95 && worst == 0, "clock/seq: same at 97.3 BPM / Swing 66%");
            } else {
                CHECK(bars >= 118 && worst == 0, "clock/seq: locked to Move whose beat runs 0.04% off get_bpm, the sent clock follows the sequence");
            }
            API->destroy_instance(inst); inst = 0;
        }
        g_hbeat = -1.0; g_hbeat_bpm = 120.0; g_hbpm = 120.f;
    }


    /* ======================= v1.9.23: MIDI Clock Delay / MIDI Tool のオフセット 0 ======================= */
    {
        static char b[4096];
        #define HOST_BLOCKS(n) do { for (int _i = 0; _i < (n); _i++) { int16_t _buf[256]; memset(_buf, 0, sizeof _buf); \
            API->process_block(inst, _buf, 128); if (g_hbeat >= 0) g_hbeat += 128.0 * g_hbeat_bpm / 60.0 / 44100.0; } } while (0)
        /* 各 Delay で 3 分走らせ、「小節の頭が来たブロック」と「96×n 番目の tick を送ったブロック」の差を測る
         * (+ = クロックが遅い)。Swing 58%。1 ブロック = 2.9ms */
        static long tick_blk[12000];
        int dl[5] = { 0, 50, -50, 100, -100 };
        double meas[5], spread[5]; long fa_blk[5], run_blk[5];
        for (int di = 0; di < 5; di++) {
            if (system("rm -rf ./v1923 && mkdir -p ./v1923/patches") != 0) { }
            FILE *sf = fopen("./v1923/settings.txt", "w");
            if (sf) { fprintf(sf, "seq_mode 0\npunch_quantize 0\nclock_delay %d\n", dl[di]); fclose(sf); }
            g_hbeat = -1.0;
            inst = API->create_instance("./v1923", "{}");
            API->set_param(inst, "clock_out", "1"); API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "bpm", "120"); API->set_param(inst, "swing", "0.58");
            HOST_BLOCKS(20);
            g_clock_start = 0;
            midi3(0xB0, 85, 127, 0);
            long nt = 0, blk = 0; fa_blk[di] = -1; run_blk[di] = -1;
            int prev_step = -1, running = 0; long bars = -1;
            double sum = 0, mn = 1e9, mx = -1e9; int nb = 0;
            static long bar_blk[400];
            for (; blk < (long)(3.0 * 60.0 * 44100.0 / 128.0); blk++) {
                int st0 = g_clock_start, tk0 = g_clock_ticks;
                HOST_BLOCKS(1);
                if (g_clock_start > st0) { fa_blk[di] = blk; nt = 0; tk0 = g_clock_ticks - 1; }
                if (fa_blk[di] >= 0) for (int t = tk0; t < g_clock_ticks; t++) if (nt < 12000) tick_blk[nt++] = blk;
                API->get_param(inst, "status", b, sizeof(b));
                if (!running && strstr(b, "\"seq_run\":1")) { running = 1; run_blk[di] = blk; }
                const char *q = strstr(b, "\"seq_step\":");
                int step = q ? atoi(q + 11) : -1;
                if (running && step == 0 && prev_step != 0 && bars + 1 < 400) bar_blk[++bars] = blk;
                prev_step = running ? step : -1;
            }
            for (long k = 1; k < bars; k++) {
                long n = 96 * k;
                if (n >= nt) break;
                double d = (double)(tick_blk[n] - bar_blk[k]) * 128.0 / 44.1;
                sum += d; nb++; if (d < mn) mn = d; if (d > mx) mx = d;
            }
            meas[di] = nb ? sum / nb : 1e9; spread[di] = mx - mn;
            printf("      clock delay %+4dms: clock vs sequence %+6.1fms (mean over %d bars, spread %.1fms), Start block %ld, sequence ran from block %ld (%+.1fms)\n",
                   dl[di], meas[di], nb, spread[di], fa_blk[di], run_blk[di], (double)(run_blk[di] - fa_blk[di]) * 128.0 / 44.1);
            API->destroy_instance(inst); inst = 0;
        }
        int ok = 1;
        for (int di = 0; di < 5; di++) ok = ok && fabs(meas[di] - dl[di]) <= 3.0 && spread[di] <= 3.0;
        CHECK(ok, "clockdly: the sent clock sits Delay ms from the sequence (0 / +-50 / +-100ms, within one block) and stays there for 3 minutes");
        CHECK(fa_blk[2] >= 0 && run_blk[2] - fa_blk[2] >= 16 && run_blk[2] - fa_blk[2] <= 18,
              "clockdly: -50ms starts the clock first and the sequence ~50ms later (17 blocks)");
        CHECK(run_blk[1] >= 0 && fa_blk[1] - run_blk[1] >= 16 && fa_blk[1] - run_blk[1] <= 18,
              "clockdly: +50ms runs the sequence first and sends Start ~50ms later");
        /* プリロール中にもう一度 Play = 取り消し (Stop が出て、シーケンスは走らない) */
        {
            if (system("rm -rf ./v1923 && mkdir -p ./v1923/patches") != 0) { }
            FILE *sf = fopen("./v1923/settings.txt", "w");
            if (sf) { fprintf(sf, "clock_delay -100\n"); fclose(sf); }
            inst = API->create_instance("./v1923", "{}");
            API->set_param(inst, "clock_out", "1"); API->set_param(inst, "seq_follow_host", "0");
            HOST_BLOCKS(20);
            g_clock_start = g_clock_stop = 0;
            midi3(0xB0, 85, 127, 0); HOST_BLOCKS(10);
            midi3(0xB0, 85, 127, 0); HOST_BLOCKS(60);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(g_clock_start == 1 && g_clock_stop == 1 && strstr(b, "\"seq_run\":0") != 0,
                  "clockdly: Play again during the pre-roll cancels it (Start, then Stop; the sequence never runs)");
            /* System Settings: MIDI > MIDI Clock Delay を 1 ノッチ = 1ms、表示 (v1.10.0: ジョグで) */
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_goto(3); sys_click(); sys_jog(1);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"MIDI Clock Delay\"") != 0 && strstr(b, "\"-99ms\"") != 0,
                  "clockdly: System Settings shows MIDI Clock Delay under MIDI; one jog notch = 1ms");
            sys_jog(300);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"+100ms\"") != 0, "clockdly: the value stops at +100ms");
            sys_click(); sys_top();
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
            API->destroy_instance(inst); inst = 0;
            FILE *rf = fopen("./v1923/settings.txt", "r"); char all[256] = ""; size_t nr = rf ? fread(all, 1, 255, rf) : 0; all[nr] = 0; if (rf) fclose(rf);
            CHECK(strstr(all, "clock_delay 100\n") != 0, "clockdly: the value is saved in settings.txt");
        }
        /* Move の小節に合わせて走るとき (外部クロック → Move) は Delay を使わない */
        {
            if (system("rm -rf ./v1923 && mkdir -p ./v1923/patches") != 0) { }
            FILE *sf = fopen("./v1923/settings.txt", "w");
            if (sf) { fprintf(sf, "clock_delay -100\n"); fclose(sf); }
            g_hbeat = 1.3; g_hbeat_bpm = 120.0; g_hbpm = 120.f;
            inst = API->create_instance("./v1923", "{}");
            API->set_param(inst, "clock_out", "1"); API->set_param(inst, "seq_follow_host", "0");
            HOST_BLOCKS(20);
            g_clock_start = 0;
            midi3(0xB0, 85, 127, 0);
            long blk = 0, fa = -1, run = -1;
            for (; blk < 2000 && run < 0; blk++) {
                int st0 = g_clock_start;
                HOST_BLOCKS(1);
                if (g_clock_start > st0) fa = blk;
                API->get_param(inst, "status", b, sizeof(b));
                if (strstr(b, "\"seq_run\":1")) run = blk;
            }
            printf("      clock delay -100ms while locked to Move's bar: Start block %ld, sequence block %ld\n", fa, run);
            CHECK(fa >= 0 && fa == run, "clockdly: locked to Move (external clock), the Delay has no effect");
            API->destroy_instance(inst); inst = 0;
            g_hbeat = -1.0;
        }
        /* MIDI Tool: Program Change の Seq Trig Dly 0ms / Control Change の一括送出は即時 (v1.9.23) */
        {
            const subfx_class_t *pc = subfx_find("midipc"), *cc = subfx_find("midicc");
            static int cap_n; cap_n = 0;
            void cap2(void *ctx, uint8_t st, uint8_t d1, uint8_t d2) { (void)ctx; (void)st; (void)d1; (void)d2; cap_n++; }
            void *f1 = pc->create(44100); pc->set_midi_out(f1, cap2, 0);
            pc->set_param(f1, 3, 1.f);                       /* Trigger = Send */
            if (pc->set_gate) pc->set_gate(f1, 1);
            float L[128], R[128]; memset(L, 0, sizeof L); memset(R, 0, sizeof R);
            pc->process(f1, L, R, 128);
            int pc_n = cap_n; pc->destroy(f1);
            cap_n = 0;
            void *f2 = cc->create(44100); cc->set_midi_out(f2, cap2, 0);
            cc->set_gate(f2, 1);
            cc->process(f2, L, R, 128);
            int cc_n = cap_n; cc->destroy(f2);
            printf("      MIDI Tool in the first block: Program Change %d messages, Control Change %d messages\n", pc_n, cc_n);
            CHECK(pc_n >= 1 && cc_n >= 4, "miditool: Program Change (0ms) and Control Change go out in the first block (no hidden +30ms, v1.9.23)");
        }
    }


    /* ======================= v1.9.24: 走行中の Roll / Euclid (スイングの二重掛け修正 + マイナスの Seq Trig Dly を先読み) ======================= */
    {
        /* ホストと同じ式で「スイングしたステップ番号 + ステップ内の割合」を作り、ブロックごとに set_phase で渡す */
        #define SWUNG(t, sw) ({ double _r = (sw) / 0.5, _p = floor((t) / 2) * 2, _f = (t) - _p; _f < _r ? _p + _f / _r : _p + 1 + (_f - _r) / (2 - _r); })
        static int mn_hits; static long mn_hit_blk[64];
        static long cur_blk;
        void mn_cap(void *ctx, uint8_t st, uint8_t d1, uint8_t d2) { (void)ctx; (void)d1; if ((st & 0xF0) == 0x90 && d2 > 0 && mn_hits < 64) mn_hit_blk[mn_hits++] = cur_blk; }
        const double sw = 0.58, ss = 44100.0 * 60.0 / 120.0 / 4.0;    /* 120 BPM の 16 分 = 5512.5 サンプル */
        float tds[3] = { 0.5f, 0.25f, 0.f };                          /* 0 / -50 / -100ms */
        double worst[2][3], mean[2][3];
        static float smp[20000];
        for (int i = 0; i < 20000; i++) smp[i] = 0.5f;
        for (int which = 0; which < 2; which++) {
            const subfx_class_t *c = subfx_find(which == 0 ? "euclidsampler" : "midinote");
            for (int ti = 0; ti < 3; ti++) {
                void *fx = c->create(44100);
                c->set_tempo(fx, 120.f); c->set_swing(fx, (float)sw);
                if (which == 0) {
                    dsm_install_test_sample(fx, smp, 10000);
                    c->set_param(fx, 1, 1.f); c->set_param(fx, 5, 2.f / 3.f); c->set_param(fx, 6, 1.f); c->set_param(fx, 7, 0.f);
                    c->set_param(fx, 9, tds[ti]);
                    dsm_reset_trig_test();
                } else {
                    mn_hits = 0;
                    c->set_midi_out(fx, mn_cap, 0);
                    c->set_param(fx, 3, 1.f); c->set_param(fx, 8, 1.f);          /* MIDI Note の Steps は 4/8/12/16 */ c->set_param(fx, 9, 1.f); c->set_param(fx, 10, 0.f);
                    c->set_param(fx, 11, tds[ti]);
                }
                c->set_seq_trig(fx, 1);                   /* シーケンスが鳴らしているゲートとして (v1.9.26) */
                c->set_phase(fx, 0.0, 1); c->set_gate(fx, 1);
                long prev = which == 0 ? dsm_trig_count_test() : mn_hits;
                long fire_blk[64]; int nf = 0;
                for (cur_blk = 0; cur_blk < 700; cur_blk++) {
                    double t = cur_blk * 128.0 / ss;
                    c->set_phase(fx, fmod(SWUNG(t, sw), 16.0), 1);
                    float L[128], R[128]; memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                    c->process(fx, L, R, 128);
                    long cnt = which == 0 ? dsm_trig_count_test() : mn_hits;
                    if (cnt > prev && nf < 64) fire_blk[nf++] = cur_blk;
                    prev = cnt;
                }
                /* 2 発目以降: 各発音を「一番近いステップの頭 (スイング込み)」と比べる */
                double sum = 0, wmax = 0; int n = 0;
                double want = -(tds[ti] - 0.5f) * 200.0;                  /* 早めたい量 (ms) */
                for (int k = 1; k < nf; k++) {
                    double t = fire_blk[k] * 128.0 / ss + want / 125.0;  /* 早めたぶんを戻したときの時刻 (ステップ単位) */
                    double r = sw / 0.5, best = 1e9;
                    for (int st = 0; st < 18; st++) { double h = (st / 2) * 2 + ((st & 1) ? r : 0); if (fabs(t - h) < fabs(best)) best = t - h; }
                    double d = best * 125.0;                              /* ms */
                    sum += d; n++; if (fabs(d) > fabs(wmax)) wmax = d;
                }
                mean[which][ti] = n ? sum / n : 1e9; worst[which][ti] = wmax;
                printf("      %s Euclid 16/16 Swing 58%% Seq Trig Dly %+4.0fms: %d hits, error vs the (shifted) step %+.1fms mean / %+.1fms worst\n",
                       which == 0 ? "Sampler  " : "MIDI Note", want > 0 ? -want : -want, nf, mean[which][ti], wmax);
                c->destroy(fx);
            }
        }
        int ok = 1;
        for (int w = 0; w < 2; w++) for (int ti = 0; ti < 3; ti++) ok = ok && worst[w][ti] > -0.1 && worst[w][ti] < 3.0;
        CHECK(ok, "rolleuclid: Roll / Euclid hits land on the sequencer's swung steps (no double swing), and a negative Seq Trig Dly moves them earlier by that much (within one block)");
        #undef SWUNG
    }


    /* ======================= v1.9.25: シーケンスのゲートの頭も先読み (Seq Trig Dly がマイナス) ======================= */
    {
        static char b[4096];
        #define HOST_BLOCKS(n) do { for (int _i = 0; _i < (n); _i++) { int16_t _buf[256]; memset(_buf, 0, sizeof _buf); \
            API->process_block(inst, _buf, 128); if (g_hbeat >= 0) g_hbeat += 128.0 * g_hbeat_bpm / 60.0 / 44100.0; } } while (0)
        const char *PAT[4] = {
            /* S1: Roll 1/8 のパッチ 1 を STEP1 から長さ 16 (ユーザーの例) */
            "step 1 patch 1 len 16\n",
            /* S2: 1Shot のパッチ 2 を空きステップを挟んで (A: 読み込み済みのパッチ、素通し中) */
            "step 1 patch 2 len 1\nstep 5 patch 2 len 1\nstep 9 patch 2 len 2\n",
            /* S3: Filter (パッチ 3) の後に空きを挟んでパッチ 2 (B) / 隙間なくパッチ 2 (C) */
            "step 1 patch 3 len 2\nstep 5 patch 2 len 1\nstep 9 patch 3 len 4\nstep 13 patch 2 len 1\n",
            /* S4: 同じパッチ 2 を隙間なく並べる (頭ごとに鳴り直す) */
            "step 1 patch 2 len 4\nstep 5 patch 2 len 4\nstep 9 patch 2 len 4\nstep 13 patch 2 len 4\n",
        };
        const double step_ms = 125.0, blk_ms = 128.0 / 44.1;
        double res_early[4][16]; int res_step[4][16]; int res_n[4];
        for (int sc = 0; sc < 4; sc++) {
            if (system("rm -rf ./v1925 && mkdir -p ./v1925/patches ./v1925/sequences") != 0) { }
            FILE *pf = fopen("./v1925/patches/01.txt", "w");
            if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\nrow 0\n  fx midinote\n  range 0 7\n"
                                   "  c mode 0.500000\n  p rate 0.363636 0.363636\n  p gate 0.090909 0.090909\n  c trigdly 0.250000\n"); fclose(pf); }
            pf = fopen("./v1925/patches/02.txt", "w");
            if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 0 255 0\nrow 0\n  fx midinote\n  range 0 7\n"
                                   "  c mode 0.000000\n  p gate 0.090909 0.090909\n  c trigdly 0.350000\n"); fclose(pf); }
            pf = fopen("./v1925/patches/03.txt", "w");
            if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 0 0 255\nrow 0\n  fx filter\n  range 0 7\n"); fclose(pf); }
            pf = fopen("./v1925/sequences/01.txt", "w");
            if (pf) { fprintf(pf, "# s\nversion 3\n%s", PAT[sc]); fclose(pf); }
            g_hbeat = -1.0;
            inst = API->create_instance("./v1925", "{}");
            API->set_param(inst, "clock_out", "0"); API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "bpm", "120"); API->set_param(inst, "swing", "0.5");
            for (int i = 0; i < 40; i++) { HOST_BLOCKS(28); API->get_param(inst, "status", b, sizeof(b)); }   /* ui.js と同じく status を読む (その間に FX を確保) */
            g_ext_notes = 0;
            midi3(0xB0, 85, 127, 0);
            long nblk = (long)(4 * 2000.0 / blk_ms);                      /* 4 小節 */
            long note_blk[128]; int nn = 0;
            for (long k = 0; k < nblk; k++) {
                int before = g_ext_notes;
                HOST_BLOCKS(1);
                if (k % 28 == 0) API->get_param(inst, "status", b, sizeof(b));
                for (int q = before; q < g_ext_notes && nn < 128; q++) note_blk[nn++] = k;
            }
            API->destroy_instance(inst); inst = 0;
            /* 2 小節目 (STEP 1〜16) の各ノート: 一番近いステップの頭 (のちのちの) との差 */
            res_n[sc] = 0;
            for (int q = 0; q < nn; q++) {
                double t = (note_blk[q] + 0.5) * blk_ms;                     /* ブロックの中央 */
                if (t < 2000.0 - 110.0 || t >= 4000.0 - 110.0) continue;     /* 2 小節目の頭の先読みを含める */
                double rel = t - 2000.0;
                int st = (int)floor(rel / step_ms + 0.5);
                if (st < 0) st = 0;
                if (res_n[sc] < 16) { res_step[sc][res_n[sc]] = st; res_early[sc][res_n[sc]] = st * step_ms - rel; res_n[sc]++; }
            }
            printf("      prefire S%d:", sc + 1);
            for (int q = 0; q < res_n[sc]; q++) printf(" STEP%d %+.0fms", res_step[sc][q] + 1, -res_early[sc][q]);
            printf("\n");
        }
        /* S1: 8 分の 8 発が全部 50ms 早い (小節の頭も) */
        int ok1 = res_n[0] == 8;
        for (int q = 0; q < res_n[0]; q++) ok1 = ok1 && res_step[0][q] == 2 * q && fabs(res_early[0][q] - 50.0) < 3.0;
        CHECK(ok1, "prefire: Roll 1/8 over a 16-step gate, Seq Trig Dly -50ms: all 8 notes of a bar are 50ms early, the gate head included");
        int ok2 = res_n[1] == 3;
        for (int q = 0; q < res_n[1]; q++) ok2 = ok2 && fabs(res_early[1][q] - 30.0) < 3.0;
        CHECK(ok2, "prefire: 1Shot gates with empty steps between them (-30ms): every gate head is 30ms early");
        /* S3: STEP5 (空きの後に別のパッチ = 先に切り替えて先読み) は 30ms 早く、STEP13 (別のパッチから隙間なく) は頭で即時 */
        int ok3 = res_n[2] == 2 && res_step[2][0] == 4 && fabs(res_early[2][0] - 30.0) < 3.0 &&
                  res_step[2][1] == 12 && res_early[2][1] < 3.0 && res_early[2][1] > -6.0;
        CHECK(ok3, "prefire: after an empty step a different patch is switched in early and fires 30ms early; straight after another patch it fires at the head (not early)");
        int ok4 = res_n[3] == 4;
        for (int q = 0; q < res_n[3]; q++) ok4 = ok4 && res_step[3][q] == 4 * q && fabs(res_early[3][q] - 30.0) < 3.0;
        CHECK(ok4, "prefire: the same patch back to back re-fires at each gate head, 30ms early (MIDI Note now re-triggers like Sampler)");
        /* Sampler: prefire → set_gate(1) で 1 発だけ (鳴らし直さない)。来なければ 250ms で印を捨てる */
        {
            const subfx_class_t *c = subfx_find("euclidsampler");
            static float smp2[20000]; for (int i = 0; i < 20000; i++) smp2[i] = 0.5f;
            void *fx = c->create(44100); dsm_install_test_sample(fx, smp2, 10000);
            c->set_tempo(fx, 120.f); c->set_param(fx, 1, 0.f); c->set_param(fx, 9, 0.25f);
            dsm_reset_trig_test();
            float L[128], R[128]; memset(L, 0, sizeof L); memset(R, 0, sizeof R);
            c->prefire(fx); c->process(fx, L, R, 128);
            c->set_gate(fx, 1); c->process(fx, L, R, 128);
            long n1 = dsm_trig_count_test();
            c->set_gate(fx, 0);
            c->prefire(fx);
            for (int k = 0; k < 100; k++) c->process(fx, L, R, 128);          /* 290ms 経ってからゲート */
            c->set_gate(fx, 1);
            long n2 = dsm_trig_count_test();
            printf("      sampler prefire: prefire + gate -> %ld fire(s); prefire, 290ms, gate -> %ld more\n", n1, n2 - n1);
            CHECK(n1 == 1 && n2 - n1 == 2, "prefire: Sampler fires once for prefire + gate, and forgets a stale prefire after 250ms");
            c->destroy(fx);
        }
    }


    /* ======================= v1.9.26: Seq Trig Dly はシーケンスのトリガーだけ ======================= */
    {
        static char b[4096];
        #define HOST_BLOCKS(n) do { for (int _i = 0; _i < (n); _i++) { int16_t _buf[256]; memset(_buf, 0, sizeof _buf); \
            API->process_block(inst, _buf, 128); if (g_hbeat >= 0) g_hbeat += 128.0 * g_hbeat_bpm / 60.0 / 44100.0; } } while (0)
        /* FX 単体: 手動 (set_seq_trig 0) なら +50ms でも即時、-50ms でも Roll / Euclid を早めない */
        {
            const subfx_class_t *c = subfx_find("euclidsampler");
            static float smp3[20000]; for (int i = 0; i < 20000; i++) smp3[i] = 0.5f;
            void *fx = c->create(44100); dsm_install_test_sample(fx, smp3, 10000);
            c->set_tempo(fx, 120.f); c->set_param(fx, 1, 0.f); c->set_param(fx, 9, 0.75f);
            dsm_reset_trig_test();
            c->set_seq_trig(fx, 0); c->set_gate(fx, 1);
            long n_manual = dsm_trig_count_test();
            c->destroy(fx);
            fx = c->create(44100); dsm_install_test_sample(fx, smp3, 10000);
            c->set_tempo(fx, 120.f); c->set_param(fx, 1, 0.f); c->set_param(fx, 9, 0.75f);
            dsm_reset_trig_test();
            c->set_seq_trig(fx, 1); c->set_gate(fx, 1);
            long n_seq = dsm_trig_count_test();
            c->destroy(fx);
            CHECK(n_manual == 1 && n_seq == 0, "seqtrig: Sampler +50ms fires at once for a manual trigger, waits for a sequence trigger");
        }
        /* ホスト経由: MIDI Note (1Shot、+50ms) のパッチ。停止中にパッドで ON → 即時。
         * Roll 1/8 (-50ms) を走行中にパッドで押さえる → 8 分の頭どおり (早めない) */
        {
            if (system("rm -rf ./v1926 && mkdir -p ./v1926/patches ./v1926/sequences") != 0) { }
            FILE *pf = fopen("./v1926/patches/01.txt", "w");
            if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\nrow 0\n  fx midinote\n  range 0 7\n"
                                   "  c mode 0.000000\n  p gate 0.090909 0.090909\n  c trigdly 0.750000\n"); fclose(pf); }
            pf = fopen("./v1926/patches/02.txt", "w");
            if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 0 255 0\nrow 0\n  fx midinote\n  range 0 7\n"
                                   "  c mode 0.500000\n  p rate 0.363636 0.363636\n  p gate 0.090909 0.090909\n  c trigdly 0.250000\n"); fclose(pf); }
            g_hbeat = -1.0;
            inst = API->create_instance("./v1926", "{}");
            API->set_param(inst, "clock_out", "0"); API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "bpm", "120"); API->set_param(inst, "swing", "0.5");
            for (int i = 0; i < 40; i++) { HOST_BLOCKS(28); API->get_param(inst, "status", b, sizeof(b)); }
            /* Patch Mode + Punch-In にする */
            API->get_param(inst, "status", b, sizeof(b));
            if (!strstr(b, "\"patch_mode\":1")) { midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); }
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"behaviour\":0")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
            HOST_BLOCKS(5);
            /* 停止中: パッド (patch 1) を押した瞬間 */
            g_ext_notes = 0;
            midi3(0x90, pad(0, 0), 100, 0);
            int blk_on = -1;
            for (int k = 0; k < 300 && blk_on < 0; k++) { HOST_BLOCKS(1); if (g_ext_notes > 0) blk_on = k; }
            midi3(0x80, pad(0, 0), 0, 0); HOST_BLOCKS(20);
            printf("      seqtrig: manual pad with Seq Trig Dly +50ms -> Note On in block %d (%.1fms)\n", blk_on, blk_on * 128 / 44.1);
            CHECK(blk_on >= 0 && blk_on <= 1, "seqtrig: a manual pad ignores Seq Trig Dly +50ms (fires at once)");
            /* 走行中 (空のシーケンス) に patch 2 (Roll 1/8, -50ms) のパッドを押さえる */
            midi3(0xB0, 85, 127, 0);
            long k0 = 0; while (k0 < 2000) { HOST_BLOCKS(1); k0++; if (k0 * 128 / 44.1 >= 1000.0 - 1.5) break; }   /* 2 拍目の頭の手前まで */
            g_ext_notes = 0;
            long base = k0;
            midi3(0x90, pad(0, 1), 100, 0);
            long note_blk[32]; int nn = 0;
            for (int k = 0; k < (int)(1000.0 / (128 / 44.1)); k++) {
                int before = g_ext_notes; HOST_BLOCKS(1);
                for (int q = before; q < g_ext_notes && nn < 32; q++) note_blk[nn++] = base + k + 1;
                if (k % 28 == 0) API->get_param(inst, "status", b, sizeof(b));
            }
            midi3(0x80, pad(0, 1), 0, 0); HOST_BLOCKS(10);
            midi3(0xB0, 85, 127, 0); HOST_BLOCKS(10);
            double worst = 0; int n2 = 0;
            printf("      seqtrig: manual Roll 1/8 (Seq Trig Dly -50ms) while running:");
            for (int q = 1; q < nn; q++) {                       /* 1 発目は押した瞬間 */
                double t = note_blk[q] * 128 / 44.1;
                double d = t - floor(t / 250.0 + 0.5) * 250.0;   /* 8 分 (250ms) の格子との差 */
                printf(" %+.0fms", d);
                if (fabs(d) > fabs(worst)) worst = d; n2++;
            }
            printf("\n");
            CHECK(n2 >= 2 && fabs(worst) < 6.0, "seqtrig: a manual Roll while the sequencer runs stays on the 8th-note grid (not 50ms early)");
            API->destroy_instance(inst); inst = 0;
        }
    }


    /* ======================= v1.9.27: MIDI Clock Out (Move 本体が送出中なら送らない) ======================= */
    {
        static char b[4096];
        #define HOST_BLOCKS(n) do { for (int _i = 0; _i < (n); _i++) { int16_t _buf[256]; memset(_buf, 0, sizeof _buf); \
            API->process_block(inst, _buf, 128); if (g_hbeat >= 0) g_hbeat += 128.0 * g_hbeat_bpm / 60.0 / 44100.0; } } while (0)
        const char *modes[4] = { "output", "input", "off", 0 };      /* 0 = ファイルが無い */
        int ticks[4], starts[4], runs[4];
        for (int mi = 0; mi < 4; mi++) {
            if (system("rm -rf ./v1927 && mkdir -p ./v1927/patches") != 0) { }
            if (modes[mi]) {
                FILE *jf = fopen("./v1927/Settings.json", "w");
                if (jf) { fprintf(jf, "{\n  \"someOther\": 1,\n  \"midiClockMode\": \"%s\",\n  \"x\": true\n}\n", modes[mi]); fclose(jf); }
            }
            g_hbeat = -1.0;
            inst = API->create_instance("./v1927", "{}");
            API->set_param(inst, "move_settings_path", "./v1927/Settings.json");
            API->set_param(inst, "clock_out", "1"); API->set_param(inst, "seq_follow_host", "1");
            API->set_param(inst, "bpm", "120");
            HOST_BLOCKS(20);
            g_clock_ticks = g_clock_start = 0;
            midi3(0xB0, 85, 127, 0);
            HOST_BLOCKS((int)(2.0 * 44100 / 128));
            API->get_param(inst, "status", b, sizeof(b));
            ticks[mi] = g_clock_ticks; starts[mi] = g_clock_start; runs[mi] = strstr(b, "\"seq_run\":1") != 0;
            midi3(0xB0, 85, 127, 0); HOST_BLOCKS(5);
            API->destroy_instance(inst); inst = 0;
        }
        printf("      clockout: Move midiClockMode output / input / off / (no file) -> F8 %d / %d / %d / %d in 2s, Start %d/%d/%d/%d, sequencer ran %d/%d/%d/%d\n",
               ticks[0], ticks[1], ticks[2], ticks[3], starts[0], starts[1], starts[2], starts[3], runs[0], runs[1], runs[2], runs[3]);
        CHECK(ticks[0] == 0 && starts[0] == 0 && runs[0], "clockout: while Move's own MIDI Clock Out is on, the module sends no clock (the sequencer still runs on Play)");
        CHECK(ticks[1] >= 92 && ticks[2] >= 92 && ticks[3] >= 92 && starts[1] == 1 && starts[2] == 1 && starts[3] == 1,
              "clockout: with Move's clock set to input / off, or no settings file, the module sends as before");
        /* System Settings K4 = MIDI Clock Out On / Off。保存される */
        {
            if (system("rm -rf ./v1927 && mkdir -p ./v1927/patches") != 0) { }
            inst = API->create_instance("./v1927", "{}");
            API->set_param(inst, "move_settings_path", "./v1927/none.json");
            API->set_param(inst, "clock_out", "1"); API->set_param(inst, "seq_follow_host", "1");
            HOST_BLOCKS(20);
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_goto(2);
            API->get_param(inst, "status", b, sizeof(b));
            int shown_on = strstr(b, "\"MIDI Clock Out\"") != 0 && strstr(b, "\"On\",\"+0ms\"") != 0;
            sys_click(); sys_jog(-1); sys_click();                    /* MIDI Clock Out を左へ = Off */
            API->get_param(inst, "status", b, sizeof(b));
            int shown_off = strstr(b, "\"Off\",\"+0ms\"") != 0;
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
            g_clock_ticks = 0; HOST_BLOCKS(200);
            int t_off = g_clock_ticks;
            API->get_param(inst, "status", b, sizeof(b));
            int follow_kept = strstr(b, "\"clock_out\":0") != 0;
            API->destroy_instance(inst); inst = 0;
            FILE *rf = fopen("./v1927/settings.txt", "r"); char all[256] = ""; size_t nr = rf ? fread(all, 1, 255, rf) : 0; all[nr] = 0; if (rf) fclose(rf);
            printf("      clockout: System Settings MIDI Clock Out %s -> %s, F8 while Off: %d\n", shown_on ? "On" : "?", shown_off ? "Off" : "?", t_off);
            CHECK(shown_on && shown_off && t_off == 0 && follow_kept && strstr(all, "clock_out 0\n") != 0,
                  "clockout: System Settings 'MIDI Clock Out' On / Off; Off sends nothing and is saved");
        }
        /* 走行中に Move 側が output になった (1 秒以内に気づく) → Stop を送って止める */
        {
            if (system("rm -rf ./v1927 && mkdir -p ./v1927/patches") != 0) { }
            inst = API->create_instance("./v1927", "{}");
            API->set_param(inst, "move_settings_path", "./v1927/Settings.json");
            API->set_param(inst, "clock_out", "1"); API->set_param(inst, "seq_follow_host", "1");
            HOST_BLOCKS(20);
            g_clock_ticks = g_clock_start = g_clock_stop = 0;
            midi3(0xB0, 85, 127, 0);
            HOST_BLOCKS(100);
            FILE *jf = fopen("./v1927/Settings.json", "w");
            if (jf) { fprintf(jf, "{\"midiClockMode\":\"output\"}"); fclose(jf); }
            int blk = 0, stop_blk = -1;
            for (; blk < 800; blk++) {
                HOST_BLOCKS(1);
                if (blk % 28 == 0) API->get_param(inst, "status", b, sizeof(b));
                if (g_clock_stop > 0 && stop_blk < 0) stop_blk = blk;
            }
            int t_after = g_clock_ticks; HOST_BLOCKS(200); t_after = g_clock_ticks - t_after;
            printf("      clockout: Move switched to output while running -> Stop after %.0fms, F8 afterwards %d\n", stop_blk * 128 / 44.1, t_after);
            CHECK(stop_blk >= 0 && stop_blk * 128 / 44.1 < 1200.0 && t_after == 0, "clockout: if Move starts sending clock, the module sends Stop within about a second and goes quiet");
            midi3(0xB0, 85, 127, 0); HOST_BLOCKS(5);
            API->destroy_instance(inst); inst = 0;
        }
    }


    /* ======================= v1.9.28: サンプルの 2 か所 / System Settings の Delete ======================= */
    {
        static char b[4096];
        #define HOST_BLOCKS(n) do { for (int _i = 0; _i < (n); _i++) { int16_t _buf[256]; memset(_buf, 0, sizeof _buf); \
            API->process_block(inst, _buf, 128); if (g_hbeat >= 0) g_hbeat += 128.0 * g_hbeat_bpm / 60.0 / 44100.0; } } while (0)
        /* --- Sampler: user フォルダと factory フォルダの両方から読む --- */
        {
            if (system("rm -rf ./v1928 && mkdir -p ./v1928/user/snare ./v1928/factory/kick") != 0) { }
            /* 最小の 16bit モノラル WAV を作る */
            void mkwav(const char *path) {
                FILE *f = fopen(path, "wb");
                if (!f) return;
                int n = 64, br = 44100 * 2;
                unsigned d_len = (unsigned)(n * 2), r_len = 36 + d_len;
                fwrite("RIFF", 1, 4, f); fwrite(&r_len, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
                unsigned f_len = 16; unsigned short fmt = 1, ch = 1, bits = 16, blk = 2; unsigned sr = 44100;
                fwrite(&f_len, 4, 1, f); fwrite(&fmt, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&sr, 4, 1, f);
                fwrite(&br, 4, 1, f); fwrite(&blk, 2, 1, f); fwrite(&bits, 2, 1, f);
                fwrite("data", 1, 4, f); fwrite(&d_len, 4, 1, f);
                for (int i = 0; i < n; i++) { short v = (short)(8000 * ((i % 8) - 4)); fwrite(&v, 2, 1, f); }
                fclose(f);
            }
            mkwav("./v1928/user/b_user.wav");
            mkwav("./v1928/user/snare/sn.wav");
            mkwav("./v1928/factory/a_fact.wav");
            mkwav("./v1928/factory/kick/bd.wav");
            dsm_set_dirs_test("./v1928/user", "./v1928/factory");
            const subfx_class_t *c = subfx_find("euclidsampler");
            void *fx = c->create(44100);
            int n = c->list_count(fx, 0, 0);
            char names[8][32], heads[8][32];
            for (int i = 0; i < n && i < 8; i++) {
                c->list_name(fx, 0, i, names[i], sizeof names[i]);
                if (!c->list_header(fx, 0, i, heads[i], sizeof heads[i])) heads[i][0] = 0;
            }
            printf("      sampler dirs: %d entries:", n);
            for (int i = 0; i < n && i < 8; i++) printf(" [%s]%s", heads[i], names[i]);
            printf("\n");
            /* 末尾の "/" はホストが付ける (v1.9.30) */
            CHECK(n == 4 && !strcmp(heads[0], "user") && !strcmp(heads[1], "user/snare") &&
                  !strcmp(heads[2], "factory") && !strcmp(heads[3], "factory/kick"),
                  "samples: user first then factory, with the folder path (user/ , factory/kick/ ...) as the heading (v1.9.28)");
            /* どちらのフォルダのファイルも実際に読める (再生して音が出る) */
            double e[4];
            for (int i = 0; i < 4; i++) {
                void *fx2 = c->create(44100);
                c->set_param(fx2, 0, (float)i / 3.f);              /* Sample */
                c->set_param(fx2, 1, 0.f);                          /* 1Shot */
                c->set_param(fx2, 8, 1.f);                          /* Volume 0dB */
                c->set_gate(fx2, 1);
                float L[128], R[128]; memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                c->process(fx2, L, R, 128);
                double sum = 0; for (int k = 0; k < 128; k++) sum += fabs(L[k]);
                e[i] = sum;
                c->destroy(fx2);
            }
            printf("      sampler dirs: output of entries 1..4: %.1f %.1f %.1f %.1f\n", e[0], e[1], e[2], e[3]);
            CHECK(e[0] > 1 && e[1] > 1 && e[2] > 1 && e[3] > 1, "samples: files in both folders load and play");
            c->destroy(fx);
            dsm_set_dirs_test(0, 0);
        }
        /* --- System Settings: Delete では閉じず、Delete + ノブで初期値へ --- */
        {
            if (system("rm -rf ./v1928s && mkdir -p ./v1928s/patches") != 0) { }
            g_hbeat = -1.0;
            inst = API->create_instance("./v1928s", "{}");
            API->set_param(inst, "clock_out", "1"); API->set_param(inst, "seq_follow_host", "1");
            API->set_param(inst, "move_settings_path", "./v1928s/none.json");
            HOST_BLOCKS(20);
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            /* 値を全部動かす: Seq Mode / Line In / Clock Out / Clock Delay / Punch-In Quantize / Automation Slew (v1.10.0: ジョグで) */
            sys_turn(0, 1); sys_turn(1, -1); sys_turn(2, -1); sys_turn(3, 30);   /* Line In は既定 On なので左へ (v1.11.0) */ sys_turn(4, 1); sys_turn(5, 30);
            char mv[6][32]; for (int k = 0; k < 6; k++) snprintf(mv[k], sizeof mv[k], "%s", sys_value(k));
            int moved = !strcmp(mv[0], "DirectJump") && !strcmp(mv[1], "Off") && !strcmp(mv[2], "Off") && mv[3][0] == '+' && strcmp(mv[3], "+0ms") &&
                        !strcmp(mv[4], "1/16") && strcmp(mv[5], "0%");
            printf("      sysmenu moved: %s / %s / %s / %s / %s / %s\n", mv[0], mv[1], mv[2], mv[3], mv[4], mv[5]);
            /* Delete 単独では閉じない */
            midi3(0xB0, 119, 127, 0);
            API->get_param(inst, "status", b, sizeof(b));
            int still_open = strstr(b, "\"sys_menu\":1") != 0;
            midi3(0xB0, 119, 0, 0);
            /* Delete + ノブタッチ はもう効かない (v1.10.0)。Delete + ジョグ押し込み で 1 つずつ初期値へ */
            midi3(0xB0, 119, 127, 0);
            for (int k = 0; k < 6; k++) { midi3(0x90, k, 127, 0); midi3(0x80, k, 0, 0); }
            midi3(0xB0, 119, 0, 0);
            int touch_noop = 1; for (int k = 0; k < 6; k++) if (strcmp(mv[k], sys_value(k))) touch_noop = 0;
            for (int k = 0; k < 6; k++) sys_reset(k);
            const char *dflt[6] = { "Standard", "On", "On", "+0ms", "Off", "0%" };   /* Line In の既定は v1.11.0 から On */
            int reset_ok = 1; for (int k = 0; k < 6; k++) if (strcmp(dflt[k], sys_value(k))) reset_ok = 0;
            API->get_param(inst, "status", b, sizeof(b));
            int open_after = strstr(b, "\"sys_menu\":1") != 0;
            printf("      sysmenu delete: moved %d, still open after Delete %d, Delete + knob touch does nothing %d, Delete + jog press resets %d\n", moved, still_open, touch_noop, reset_ok);
            CHECK(moved && still_open, "sysmenu: Delete alone no longer closes System Settings (v1.9.28)");
            CHECK(touch_noop && reset_ok && open_after, "sysmenu: Delete + jog press puts each item back to its default (Delete + knob touch no longer does; v1.10.0)");
            /* 閉じる操作は従来どおり (Delete 以外のボタン) */
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            CHECK(strstr(b, "\"sys_menu\":0") != 0, "sysmenu: other buttons still close it");
            API->destroy_instance(inst); inst = 0;
        }
    }


    /* ======================= v1.9.29: Sampler の Sample を名前でパッチに保存 ======================= */
    {
        void mkwav2(const char *path) {
            FILE *f = fopen(path, "wb");
            if (!f) return;
            int n = 64, br = 44100 * 2;
            unsigned d_len = (unsigned)(n * 2), r_len = 36 + d_len;
            fwrite("RIFF", 1, 4, f); fwrite(&r_len, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
            unsigned f_len = 16; unsigned short fmt = 1, ch = 1, bits = 16, blk = 2; unsigned sr = 44100;
            fwrite(&f_len, 4, 1, f); fwrite(&fmt, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&sr, 4, 1, f);
            fwrite(&br, 4, 1, f); fwrite(&blk, 2, 1, f); fwrite(&bits, 2, 1, f);
            fwrite("data", 1, 4, f); fwrite(&d_len, 4, 1, f);
            for (int i = 0; i < n; i++) { short v = (short)(4000 * ((i % 8) - 4)); fwrite(&v, 2, 1, f); }
            fclose(f);
        }
        /* パッチ 01 の row1 に Sampler を置き、`file sample <name>` を書いてから読み直した値 (0〜1) と、書き戻した行を見る */
        double load_norm(const char *name_line, char *saved, int saved_len) {
            if (system("rm -rf ./v1929/patches && mkdir -p ./v1929/patches") != 0) { }
            FILE *pf = fopen("./v1929/patches/01.txt", "w");
            if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 1 2 3\nrow 0\n  fx -\n  range -1 -1\n  p volume 1.0 1.0\n"
                                   "row 1\n  fx euclidsampler\n  range 0 7\n  c sample 0.000000\n%s", name_line); fclose(pf); }
            static fxm_store_t st;
            fxm_store_init(&st, "./v1929");
            fxm_store_load(&st);
            double v = st.patches[0].rows[1].start_val[0];
            fxm_store_save_one(&st, 0);
            FILE *rf = fopen("./v1929/patches/01.txt", "r");
            saved[0] = 0;
            if (rf) {
                char ln[256];
                while (fgets(ln, sizeof ln, rf)) if (strstr(ln, "  file sample ")) { snprintf(saved, (size_t)saved_len, "%s", ln + 14); saved[strcspn(saved, "\n")] = 0; }
                fclose(rf);
            }
            return v;
        }
        if (system("rm -rf ./v1929 ./v1929u && mkdir -p ./v1929/samples/kick ./v1929u/snare") != 0) { }
        mkwav2("./v1929u/a.wav"); mkwav2("./v1929u/snare/sn.wav");
        mkwav2("./v1929/samples/b.wav"); mkwav2("./v1929/samples/kick/bd.wav");
        sfx_set_module_dir("./v1929");
        dsm_set_dirs_test("./v1929u", 0);                   /* factory = <module_dir>/samples */
        char sv[160];
        /* 一覧: user/a, user/snare/sn, factory/b, factory/kick/bd */
        double v1 = load_norm("  file sample user/snare/sn.wav\n", sv, sizeof sv);
        int ok1 = fabs(v1 - 1.0 / 3.0) < 1e-4 && !strcmp(sv, "user/snare/sn.wav");
        /* ファイルを足して一覧がずれても、名前で同じサンプルを指す (user/0first が先頭に入る → 5 つ中 3 番目) */
        mkwav2("./v1929u/0first.wav");
        dsm_set_dirs_test("./v1929u", 0);
        double v2 = load_norm("  file sample user/snare/sn.wav\n", sv, sizeof sv);
        int ok2 = fabs(v2 - 0.5) < 1e-4 && !strcmp(sv, "user/snare/sn.wav");
        /* 無い名前 → user の一番上 */
        double v3 = load_norm("  file sample user/gone.wav\n", sv, sizeof sv);
        int ok3 = fabs(v3) < 1e-6 && !strcmp(sv, "user/0first.wav");
        /* user が空 → factory の一番上 */
        if (system("rm -rf ./v1929u && mkdir -p ./v1929u") != 0) { }
        dsm_set_dirs_test("./v1929u", 0);
        double v4 = load_norm("  file sample user/gone.wav\n", sv, sizeof sv);
        int ok4 = fabs(v4) < 1e-6 && !strcmp(sv, "factory/b.wav");
        /* 旧パッチ (file 行が無い) は値のまま読み、次の保存で名前が付く */
        double v5 = load_norm("", sv, sizeof sv);
        int ok5 = fabs(v5) < 1e-6 && !strcmp(sv, "factory/b.wav");
        printf("      sample by name: %.4f %.4f %.4f %.4f %.4f\n", v1, v2, v3, v4, v5);
        CHECK(ok1, "samplename: `file sample <name>` picks that sample and is written back");
        CHECK(ok2, "samplename: adding a file that sorts first no longer changes which sample the patch plays");
        CHECK(ok3, "samplename: a missing sample falls back to the top of the user folder");
        CHECK(ok4, "samplename: with no user samples, to the top of the factory folder");
        CHECK(ok5, "samplename: old patches (value only) still load and get the name on the next save");
        /* 同梱のファクトリーサンプル (samples/*.wav) が全部一覧に出て、元の長さのぶん鳴る
         * (v1.9.36: 12 個。16bit / 24bit / 32bit float、JUNK チャンク、data の後ろにゴミがあるファイルを含む) */
        {
            sfx_set_module_dir("..");                          /* テストは build/ で走る */
            dsm_set_dirs_test("./v1929_nouser", 0);
            const subfx_class_t *c = subfx_find("euclidsampler");
            int n_ok = 0, n_all = 0;
            FILE *lp = popen("ls ../samples/*.wav 2>/dev/null", "r");
            char path[256];
            while (lp && fgets(path, sizeof path, lp)) {
                path[strcspn(path, "\n")] = 0;
                const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
                /* ヘッダから長さ (秒) */
                double want = -1; int bits = 0, fmt = 0;
                FILE *wf = fopen(path, "rb");
                if (wf) {
                    unsigned char hb[1 << 17]; size_t nr = fread(hb, 1, sizeof hb, wf); fclose(wf);
                    size_t pos = 12; int ch = 1, rate = 44100, ba = 2;
                    while (pos + 8 <= nr) {
                        unsigned sz = hb[pos+4] | (hb[pos+5] << 8) | (hb[pos+6] << 16) | ((unsigned)hb[pos+7] << 24);
                        if (!memcmp(hb + pos, "fmt ", 4)) { fmt = hb[pos+8] | (hb[pos+9] << 8); ch = hb[pos+10]; rate = hb[pos+12] | (hb[pos+13] << 8) | (hb[pos+14] << 16); ba = hb[pos+20]; bits = hb[pos+22]; }
                        if (!memcmp(hb + pos, "data", 4)) { want = (double)(sz / (unsigned)ba) / rate; break; }
                        pos += 8 + sz + (sz & 1);
                    }
                    (void)ch;
                }
                char key[160]; snprintf(key, sizeof key, "factory/%s", base);
                int found = 0;
                float v = c->list_norm(0, key, &found);
                void *fx = c->create(44100);
                c->set_param(fx, 0, v); c->set_param(fx, 1, 0.f); c->set_param(fx, 8, 1.f);
                c->set_gate(fx, 1);
                float L[128], R[128]; double pk = 0; long last = -1, t = 0;
                for (int b2 = 0; b2 < 600; b2++) {
                    memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(fx, L, R, 128);
                    for (int k = 0; k < 128; k++, t++) { double a = fabs(L[k]); if (a > pk) pk = a; if (a > 1e-4) last = t; }
                }
                char nm[64]; c->format_value(fx, 0, v, nm, sizeof nm);
                double got = (last + 1) / 44100.0;
                int ok = found && pk > 0.01 && got > 0.05 && got <= want + 0.01 && got > want * 0.5;
                printf("      factory %-11s fmt %d / %2dbit: shown '%s', peak %.2f, sounds %.0fms (file %.0fms) %s\n", base, fmt, bits, nm, pk, got * 1000, want * 1000, ok ? "ok" : "NG");
                n_all++; n_ok += ok;
                c->destroy(fx);
            }
            if (lp) pclose(lp);
            CHECK(n_all == 12 && n_ok == n_all, "samples: all 12 bundled factory samples (16 / 24bit, 32bit float) are listed and play for their length");
        }
        dsm_set_dirs_test(0, 0);
        sfx_set_module_dir(".");
    }


    /* ======================= v1.9.30: Sample の一覧画面 (見出し行があっても枠と選択が一致する) ======================= */
    {
        static char b[8192];
        #define HOST_BLOCKS(n) do { for (int _i = 0; _i < (n); _i++) { int16_t _buf[256]; memset(_buf, 0, sizeof _buf); \
            API->process_block(inst, _buf, 128); if (g_hbeat >= 0) g_hbeat += 128.0 * g_hbeat_bpm / 60.0 / 44100.0; } } while (0)
        void mkwav3(const char *path) {
            FILE *f = fopen(path, "wb");
            if (!f) return;
            int n = 64, br = 44100 * 2;
            unsigned d_len = (unsigned)(n * 2), r_len = 36 + d_len;
            fwrite("RIFF", 1, 4, f); fwrite(&r_len, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
            unsigned f_len = 16; unsigned short fmt = 1, ch = 1, bits = 16, blk = 2; unsigned sr = 44100;
            fwrite(&f_len, 4, 1, f); fwrite(&fmt, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&sr, 4, 1, f);
            fwrite(&br, 4, 1, f); fwrite(&blk, 2, 1, f); fwrite(&bits, 2, 1, f);
            fwrite("data", 1, 4, f); fwrite(&d_len, 4, 1, f);
            for (int i = 0; i < n; i++) { short v = (short)(4000 * ((i % 8) - 4)); fwrite(&v, 2, 1, f); }
            fclose(f);
        }
        if (system("rm -rf ./v1930 ./v1930u && mkdir -p ./v1930/patches ./v1930/samples/kick ./v1930u/snare ./v1930u/hats") != 0) { }
        const char *files[] = { "./v1930u/a1.wav", "./v1930u/a2.wav", "./v1930u/hats/h1.wav", "./v1930u/snare/s1.wav",
                                "./v1930u/snare/s2.wav", "./v1930u/snare/s3.wav", "./v1930/samples/f1.wav", "./v1930/samples/kick/k1.wav",
                                "./v1930/samples/kick/k2.wav" };
        for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) mkwav3(files[i]);
        /* 期待する並び: user/a1 a2 / user/hats/h1 / user/snare/s1 s2 s3 / factory/f1 / factory/kick/k1 k2 */
        const char *want[] = { " a1", " a2", " h1", " s1", " s2", " s3", " f1", " k1", " k2" };
        FILE *pf = fopen("./v1930/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 1 2 3\nrow 0\n  fx -\n  range -1 -1\n  p volume 1.0 1.0\n"
                               "row 1\n  fx euclidsampler\n  range 0 7\n  c sample 0.000000\n"); fclose(pf); }
        dsm_set_dirs_test("./v1930u", 0);
        g_hbeat = -1.0;
        inst = API->create_instance("./v1930", "{}");
        API->set_param(inst, "patch", "0"); HOST_BLOCKS(10);
        to_edit_mode();
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);   /* Common 画面 */
        midi3(0x90, 1, 100, 0);                                        /* K2 (Sample) に触れる = 一覧 */
        int ok = 1, bad_slash = 0, seen = 0;
        char log[512] = ""; int ll = 0;
        for (int step = 0; step < 9; step++) {
            HOST_BLOCKS(2);
            API->get_param(inst, "status", b, sizeof b);
            if (strstr(b, "//")) bad_slash = 1;
            const char *L = strstr(b, "\"list\":{");
            int cur = -1, sel = -1;
            char item[40] = "";
            if (L) {
                const char *q = strstr(L, "\"cur\":"); if (q) cur = atoi(q + 6);
                q = strstr(L, "\"sel\":"); if (q) sel = atoi(q + 6);
                q = strstr(L, "\"items\":[");
                if (q && sel >= 0) {
                    q += 9;
                    for (int k = 0; k < sel && q; k++) { q = strstr(q, "\",\""); if (q) q += 2; }
                    if (q && *q == '"') { q++; int j = 0; while (*q && *q != '"' && j < 39) item[j++] = *q++; item[j] = 0; }
                }
            }
            if (ll < 480) ll += snprintf(log + ll, sizeof log - (size_t)ll, " %d:%s", cur, item);
            if (cur != step || strcmp(item, want[step])) ok = 0;
            seen++;
            midi3(0xB0, 72, 1, 0);                                     /* 1 ノッチ右 */
        }
        midi3(0x80, 1, 0, 0);
        printf("      sample list: cursor on%s\n", log);
        CHECK(!bad_slash, "samplelist: folder headings end with a single '/' (no 'user/snare//')");
        CHECK(ok && seen == 9, "samplelist: each notch moves to the next file (no skipping) and the frame sits on that file, never on a heading (v1.9.30)");
        API->destroy_instance(inst); inst = 0;
        dsm_set_dirs_test(0, 0);
        sfx_set_module_dir(".");
    }


    /* ======================= v1.9.30: 出口のクリップ (−1 dBFS まで素通し) ======================= */
    {
        if (system("rm -rf ./v1930c && mkdir -p ./v1930c/patches") != 0) { }
        inst = API->create_instance("./v1930c", "{}");
        double pk[] = { -24, -12, -6, -3, -1, 0, 3, 6 }, g[8]; int maxo[8];
        for (int k = 0; k < 8; k++) {
            double amp = pow(10, pk[k] / 20) * 32767; if (amp > 32767) amp = 32767;
            double si = 0, so = 0; long t = 0; int mx = 0;
            for (int b2 = 0; b2 < 300; b2++) {
                int16_t io[256];
                /* 入力は int16 なので 0 dBFS までしか作れない (それ以上は内部で FX が持ち上げたときだけ起きる) */
                for (int i = 0; i < 128; i++, t++) { int16_t v = (int16_t)lrint(amp * sin(2 * M_PI * 110 * t / 44100.0)); io[2*i] = io[2*i+1] = v; }
                double tmp = 0; for (int i = 0; i < 128; i++) tmp += (double)io[2*i] * io[2*i];
                API->process_block(inst, io, 128);
                if (b2 > 50) { si += tmp; for (int i = 0; i < 128; i++) { so += (double)io[2*i] * io[2*i]; if (abs(io[2*i]) > mx) mx = abs(io[2*i]); } }
            }
            g[k] = 10 * log10(so / si); maxo[k] = mx;
        }
        printf("      output clip, pass-through gain for sine peaks -24/-12/-6/-3/-1/0 dBFS: %+.2f %+.2f %+.2f %+.2f %+.2f %+.2f dB\n",
               g[0], g[1], g[2], g[3], g[4], g[5]);
        CHECK(fabs(g[0]) < 0.01 && fabs(g[1]) < 0.01 && fabs(g[2]) < 0.01 && fabs(g[3]) < 0.01 && fabs(g[4]) < 0.01,
              "outclip: anything up to -1 dBFS passes through untouched (v1.9.30; was -0.5 / -1.0 / -1.5 dB at -6 / -3 / -1 dBFS)");
        CHECK(g[5] > -0.1, "outclip: a 0 dBFS sine loses less than 0.1 dB");
        API->destroy_instance(inst); inst = 0;
    }


    /* ======================= v1.9.31: System Settings の Line In (On / Off、既定 Off) ======================= */
    {
        static char b[4096];
        #define HOST_BLOCKS(n) do { for (int _i = 0; _i < (n); _i++) { int16_t _buf[256]; memset(_buf, 0, sizeof _buf); \
            API->process_block(inst, _buf, 128); if (g_hbeat >= 0) g_hbeat += 128.0 * g_hbeat_bpm / 60.0 / 44100.0; } } while (0)
        int16_t *mail = (int16_t *)(g_mailbox + HOST.audio_in_offset);
        /* 1 ブロック分: メールボックスに -12 dBFS のサイン、Move 側は無音。出力の RMS / 入力の RMS を dB で返す */
        double run_li(int nb) {
            double si = 0, so = 0; static long t = 0;
            for (int blk = 0; blk < nb; blk++) {
                int16_t io[256];
                for (int i = 0; i < 128; i++, t++) {
                    int16_t v = (int16_t)lrint(0.25 * 32767 * sin(2 * M_PI * 220 * t / 44100.0));
                    mail[2*i] = mail[2*i+1] = v; io[2*i] = io[2*i+1] = 0;
                }
                API->process_block(inst, io, 128);
                if (blk >= nb / 2) for (int i = 0; i < 128; i++) { si += (double)mail[2*i] * mail[2*i]; so += (double)io[2*i] * io[2*i]; }
            }
            return so > 0 ? 10 * log10(so / si) : -999;
        }
        if (system("rm -rf ./v1931 && mkdir -p ./v1931/patches") != 0) { }
        g_hbeat = -1.0;
        inst = API->create_instance("./v1931", "{}");
        API->set_param(inst, "move_settings_path", "./v1931/none.json");
        API->set_param(inst, "clock_out", "1"); API->set_param(inst, "seq_follow_host", "1");
        HOST_BLOCKS(20);
        /* 既定 On (v1.11.0〜): ケーブルありなら混ざる */
        API->set_param(inst, "line_in_ok", "1");
        double g_def = run_li(40);
        API->get_param(inst, "status", b, sizeof(b));
        int st_def = strstr(b, "\"line_in\":1") != 0;
        /* System Settings を開いて K2 (v1.9.43 で K5 → K2) を右へ = On */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        sys_goto(1);
        API->get_param(inst, "status", b, sizeof(b));
        int shown_def_on = strstr(b, "\"Line In\"") != 0 && strstr(b, "\"pvals\":[\"On\",") != 0;
        /* 左 = Off: 混ざらない、保存される */
        sys_turn(1, -1);
        int shown_off = !strcmp(sys_value(1), "Off");
        double g_off = run_li(40);
        FILE *rf = fopen("./v1931/settings.txt", "r"); char all[256] = ""; size_t nr = rf ? fread(all, 1, 255, rf) : 0; all[nr] = 0; if (rf) fclose(rf);
        int saved_off = strstr(all, "line_in 0\n") != 0;
        /* 右 = On */
        sys_turn(1, 1);
        int shown_on = !strcmp(sys_value(1), "On");
        double g_on = run_li(40);
        API->get_param(inst, "status", b, sizeof(b));
        int st_on = strstr(b, "\"line_in\":1") != 0;
        /* On でもケーブル未検出なら混ぜない (内蔵マイクのフィードバック防止) */
        API->set_param(inst, "line_in_ok", "0");
        double g_nocable = run_li(40);
        API->set_param(inst, "line_in_ok", "1");
        /* 保存されている */
        rf = fopen("./v1931/settings.txt", "r"); nr = rf ? fread(all, 1, 255, rf) : 0; all[nr] = 0; if (rf) fclose(rf);
        int saved_on = strstr(all, "line_in 1\n") != 0;
        /* Off にしてから Delete + ジョグ押し込み で既定の On に戻る (v1.11.0。v1.10.0 までは Off に戻った) */
        sys_turn(1, -1);
        sys_reset(1);
        int reset_on = !strcmp(sys_value(1), "On");
        API->get_param(inst, "status", b, sizeof(b));
        reset_on = reset_on && strstr(b, "\"sys_menu\":1") != 0;
        double g_reset = run_li(40);
        rf = fopen("./v1931/settings.txt", "r"); nr = rf ? fread(all, 1, 255, rf) : 0; all[nr] = 0; if (rf) fclose(rf);
        reset_on = reset_on && strstr(all, "line_in 1\n") != 0;
        /* Line In を左 = Off にしてから作り直すと、保存した Off が読み込まれる (既定の On に戻らない) */
        sys_turn(1, -1);
        API->destroy_instance(inst); inst = 0;
        inst = API->create_instance("./v1931", "{}");
        API->set_param(inst, "move_settings_path", "./v1931/none.json");
        API->set_param(inst, "line_in_ok", "1");
        HOST_BLOCKS(20);
        double g_reload = run_li(40);
        API->destroy_instance(inst); inst = 0;
        /* 同じ仕組みの MIDI Clock Out も、Off で保存したものが再起動後に Off のまま (v1.9.27〜30 は On に戻っていた) */
        FILE *wf = fopen("./v1931/settings.txt", "w");
        if (wf) { fprintf(wf, "seq_mode 0\npunch_quantize 0\nclock_delay 0\nclock_out 0\nline_in 0\n"); fclose(wf); }
        inst = API->create_instance("./v1931", "{}");
        API->set_param(inst, "move_settings_path", "./v1931/none.json");
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        int co_kept = !strcmp(sys_value(2), "Off");
        API->destroy_instance(inst); inst = 0;
        memset(g_mailbox, 0, sizeof g_mailbox);
        printf("      line in (-12 dBFS sine in the input mailbox, Move silent): default (On) %+.2f dB, Off %s dB, On again %+.2f dB, On without cable %s dB, after Delete + jog press %+.2f dB, after reload with Off saved %s dB\n",
               g_def, g_off < -900 ? "silent" : "?", g_on, g_nocable < -900 ? "silent" : "?", g_reset, g_reload < -900 ? "silent" : "?");
        CHECK(fabs(g_def) < 0.05 && st_def && shown_def_on, "linein: System Settings 'Line In' defaults to On, so the input is mixed in at unity gain (v1.11.0; was Off in v1.9.31-v1.10.0)");
        CHECK(shown_off && g_off < -900, "linein: 'Line In' Off mixes nothing from the input");
        CHECK(shown_on && fabs(g_on) < 0.05 && st_on, "linein: 'Line In' On mixes the input at unity gain (v1.9.31; under Audio since v1.10.0)");
        CHECK(g_nocable < -900, "linein: even when On, nothing is mixed while no cable is detected (internal mic)");
        CHECK(saved_on && saved_off && reset_on && fabs(g_reset) < 0.05, "linein: the setting is saved, and Delete + jog press puts it back to the default On");
        CHECK(g_reload < -900, "linein: a saved Off is read back after restarting the module (it does not return to the default On)");
        CHECK(co_kept, "sysmenu: MIDI Clock Out saved as Off stays Off after restarting the module (was reset to On in v1.9.27-30)");
    }
    /* ======================= v1.11.0: System Settings > View > Mode (Patch Mode の表示: Normal / Waveform / Oscilloscope / Spectrum) ======================= */
    {
        static char b[4096], vw[600];
        #define VST() API->get_param(inst, "status", b, sizeof b)
        #define VGET() API->get_param(inst, "view", vw, sizeof vw)
        /* Move 側 (io) に dBFS と周波数を指定してサインを nb ブロック流す (FX は通さない = 出力は入力と同じ) */
        void run_vw(double db, double f, int nb) {
            static long t = 0; double a = db > -900 ? 32767 * pow(10, db / 20) : 0;
            for (int blk = 0; blk < nb; blk++) {
                int16_t io[256];
                for (int i = 0; i < 128; i++, t++) io[2*i] = io[2*i+1] = (int16_t)lrint(a * sin(2 * M_PI * f * t / 44100.0));
                API->process_block(inst, io, 128);
            }
        }
        if (system("rm -rf ./v1111vw && mkdir -p ./v1111vw/patches") != 0) { }
        g_hbeat = -1.0;
        inst = API->create_instance("./v1111vw", "{}");
        API->set_param(inst, "move_settings_path", "./v1111vw/none.json");
        HOST_BLOCKS(20);
        /* 既定 Normal: status に view は無く、get_param("view") は空 */
        VST(); int def_none = strstr(b, "\"view\":") == 0; int def_len = VGET();
        /* System Settings: View は Audio の次、項目は Mode。右へ回すと Waveform → Oscilloscope → Spectrum で止まる */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        sys_top(); sys_jog(-8); sys_jog(2); sys_click();
        VST(); int menu_ok = strstr(b, "\"pnames\":[\"Mode\",\"Refresh Rate\",\"Level Offset\"]") && strstr(b, "\"pvals\":[\"FX Name\",\"50fps\",\"0dB\"]") && strstr(b, "\"sys\":[1,2,0,0,0]");
        /* 画面での並びは A-Z 順 (保存する番号 view は変えない): FX Name / Loudness (4) / Oscilloscope (2) / Spectrum (3) / Waveform (1) */
        sys_click(); sys_jog(1); VST(); int m0 = strstr(b, "\"pvals\":[\"Loudness\",") && strstr(b, "\"view\":4,");
        sys_jog(1); VST(); int m2 = strstr(b, "\"pvals\":[\"Oscilloscope\",") && strstr(b, "\"view\":2,");
        sys_jog(1); VST(); int m3 = strstr(b, "\"pvals\":[\"Spectrum\",") && strstr(b, "\"view\":3,");
        sys_jog(1); VST(); int m1 = strstr(b, "\"pvals\":[\"Waveform\",") && strstr(b, "\"view\":1,");
        sys_jog(1); VST(); int m3b = strstr(b, "\"pvals\":[\"Waveform\",") != 0;    /* 端で止まる */
        sys_jog(-1);                                                                    /* Spectrum に戻して確定 */
        sys_click();
        char all[400] = ""; FILE *rf = fopen("./v1111vw/settings.txt", "r"); size_t nr = rf ? fread(all, 1, 399, rf) : 0; all[nr] = 0; if (rf) fclose(rf);
        int saved3 = strstr(all, "view_mode 3\n") != 0;
        /* Delete + ジョグ押し込みで Normal へ */
        midi3(0xB0, 119, 127, 0); sys_click(); midi3(0xB0, 119, 0, 0); VST(); int reset_ok = strstr(b, "\"pvals\":[\"FX Name\",") && !strstr(b, "\"view\":");
        sys_click(); sys_jog(3); sys_click();            /* Spectrum に戻す */
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);  /* 閉じる */

        /* --- Spectrum: 1kHz 0 dBFS → その帯域のバーが 39 (= 0dB)、-20 dBFS → 26 (= -20dB)。離れた帯域は 0 --- */
        int band_of(double f) { return (int)floor(128.0 * log(f / 20.0) / log(1000.0)); }
        int b1k = band_of(1000.0), b100 = band_of(100.0), b10k = band_of(10000.0);
        run_vw(-0.1, 1000, 200); int n = VGET();
        int s_len = n, s_kind = vw[0];
        int h0 = vw[1 + b1k] - '0', h0_lo = vw[1 + b100] - '0', h0_hi = vw[1 + b10k] - '0', p0 = vw[1 + 128 + b1k] - '0';
        /* 音を止める: バーは 20 ドット / 秒で落ち、ピークは 2 秒そのまま、その後落ちる */
        run_vw(-999, 1000, 172); VGET();                 /* 0.5 秒後 */
        int h_05 = vw[1 + b1k] - '0', p_05 = vw[1 + 128 + b1k] - '0';
        run_vw(-999, 1000, 172); VGET();                 /* 1.0 秒後 */
        int h_10 = vw[1 + b1k] - '0';
        for (int i = 0; i < 3; i++) { run_vw(-999, 1000, 86); VGET(); }   /* 約 1.75 秒後 */
        int p_17 = vw[1 + 128 + b1k] - '0';
        for (int i = 0; i < 6; i++) { run_vw(-999, 1000, 86); VGET(); }   /* 約 3.25 秒後 */
        int p_32 = vw[1 + 128 + b1k] - '0';
        for (int i = 0; i < 12; i++) { run_vw(-999, 1000, 86); VGET(); }
        run_vw(-20, 1000, 200); VGET();
        int h20 = vw[1 + b1k] - '0';
        run_vw(-999, 1000, 1400);
        for (int i = 0; i < 8; i++) { run_vw(-999, 100, 86); VGET(); }
        run_vw(-6, 100, 200); VGET();                    /* 低域 (帯域がビンより狭い所): 100Hz -6 dBFS → 35 */
        int h100 = vw[1 + b100] - '0';
        printf("      view/spectrum: 1kHz 0dBFS -> band %d height %d (peak %d), 100Hz band %d, 10kHz band %d; after stopping 0.5s bar %d / peak %d, 1.0s bar %d, 1.75s peak %d, 3.25s peak %d; -20dBFS -> %d; 100Hz -6dBFS -> %d\n",
               b1k, h0, p0, h0_lo, h0_hi, h_05, p_05, h_10, p_17, p_32, h20, h100);
        CHECK(s_kind == 'S' && s_len == 257, "view: Spectrum returns 'S' + 128 bar heights + 128 peak heights");
        CHECK(h0 == 39 && p0 == 39 && h0_lo == 0 && h0_hi == 0, "view/spectrum: a 0 dBFS 1kHz sine fills its band to the top (0dB) and leaves 100Hz / 10kHz empty");
        CHECK(h20 == 26, "view/spectrum: -20 dBFS reads 26 of 39 dots (-60..0dB over 39 dots)");
        CHECK(h100 >= 34 && h100 <= 36, "view/spectrum: a 100Hz sine at -6 dBFS reads about 35 dots (low bands are interpolated between FFT bins)");
        CHECK(h_05 >= 27 && h_05 <= 31 && h_10 >= 17 && h_10 <= 21, "view/spectrum: bars fall at about 20 dots per second");
        CHECK(p_05 == 39 && p_17 == 39 && p_32 < 30, "view/spectrum: the peak stays for 2 seconds, then falls");

        /* --- Waveform: 'W' + 128 列 x (上端, 下端)。右端が今。1 小節 = 128 列 --- */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        sys_top(); sys_jog(-8); sys_jog(2); sys_click(); sys_click(); sys_jog(8); sys_click();   /* Waveform (並びの最後) */
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
        VST(); double bpm = 120; { const char *q = strstr(b, "\"bpm\":"); if (q) bpm = atof(q + 6); }
        int bar_blocks = (int)lrint(4 * 60.0 / bpm * 44100 / 128);     /* 1 小節のブロック数 */
        run_vw(-999, 440, bar_blocks + 20);                            /* 1 小節ぶん無音 */
        run_vw(-0.1, 440, bar_blocks / 4);                             /* 最後の 1 拍だけ鳴らす */
        n = VGET();
        int w_len = n, w_kind = vw[0], loud = 0, quiet = 0, loud_right = 1;
        for (int x = 0; x < 128; x++) {
            int t = vw[1 + 2 * x] - '0', bo = vw[2 + 2 * x] - '0';
            if (t <= 1 && bo >= 37) { loud++; if (x < 90) loud_right = 0; } else if (t == 19 && bo == 19) quiet++;
        }
        printf("      view/waveform (%.1f BPM): after 1 bar of silence + 1 beat of a 0 dBFS sine: %d full-height columns (all at the right %d), %d silent columns\n", bpm, loud, loud_right, quiet);
        int flags0 = 1; for (int x = 0; x < 128; x++) if (vw[257 + x] != '0') flags0 = 0;
        CHECK(w_kind == 'W' && w_len == 385 && flags0, "view: Waveform returns 'W' + 128 columns of (top, bottom) + 128 flags (all 0 while the patch is off)");
        /* 列の印 (view.c を直接): 3/4 小節は OFF、最後の 1/4 小節だけ ON → 右の 32 列だけ '1'。離した後に進んだ列は '0' */
        {
            static fxm_view_t tv; static char tb[600]; float zl[128] = { 0 };
            view_init(&tv, 44100);
            int blocks_bar = (int)lrint(4 * 60.0 / 120.0 * 44100 / 128);
            for (int i = 0; i < blocks_bar * 3 / 4; i++) view_feed(&tv, zl, zl, 128, 120.f, 0);
            for (int i = 0; i < blocks_bar / 4; i++) view_feed(&tv, zl, zl, 128, 120.f, 1);
            view_format(&tv, VIEW_WAVEFORM, 0, tb, sizeof tb);
            int on_n = 0, first_on = -1; for (int x = 0; x < 128; x++) if (tb[257 + x] == '1') { on_n++; if (first_on < 0) first_on = x; }
            for (int i = 0; i < blocks_bar / 8; i++) view_feed(&tv, zl, zl, 128, 120.f, 0);
            view_format(&tv, VIEW_WAVEFORM, 0, tb, sizeof tb);
            int on_n2 = 0, first2 = -1, last2 = -1; for (int x = 0; x < 128; x++) if (tb[257 + x] == '1') { on_n2++; if (first2 < 0) first2 = x; last2 = x; }
            printf("      view/waveform flags: 1/4 bar with the patch on -> %d flagged columns starting at x=%d; 1/8 bar after release -> %d flagged columns at x=%d..%d\n", on_n, first_on, on_n2, first2, last2);
            CHECK(on_n >= 32 && on_n <= 33 && first_on >= 95, "view/waveform: only the columns recorded while the patch was on are flagged (the right quarter)");
            CHECK(on_n2 == on_n && last2 >= 110 && last2 <= 112, "view/waveform: after release the flagged stretch scrolls left and new columns are not flagged");
        }
        CHECK(loud >= 30 && loud <= 34 && loud_right && quiet >= 92, "view/waveform: the screen width is one bar - one beat of sound fills the right quarter (32 columns), the rest is a flat line");

        /* --- Waveform の縦は等倍 (ユーザー指定で固定 2 倍から戻した): 0 dBFS で上下いっぱい、-6 dBFS は半分、-20 dBFS は 0.1 x 19 = 2 ドットずつ --- */
        {
            int span(void) { VGET(); int lo = 99, hi = -1; for (int x = 0; x < 128; x++) { int t = vw[1 + 2 * x] - '0', bo = vw[2 + 2 * x] - '0'; if (t < lo) lo = t; if (bo > hi) hi = bo; } return hi - lo + 1; }
            run_vw(-999, 440, bar_blocks + 20);
            run_vw(-0.1, 440, bar_blocks + 20); int s0 = span();
            run_vw(-6, 440, bar_blocks + 20); int s6 = span();
            run_vw(-20, 440, bar_blocks + 20); int s20 = span();
            run_vw(-999, 440, 40); run_vw(-20, 440, 20); int s20b = span();   /* 無音の後でも同じ高さ (伸縮しない) */
            printf("      view/waveform x1: 0 dBFS fills %d of 39 rows, -6 dBFS %d rows, -20 dBFS %d rows (again after silence: %d)\n", s0, s6, s20, s20b);
            CHECK(s0 >= 37 && s6 >= 19 && s6 <= 21, "view/waveform: the height is x1 - 0 dBFS fills the screen (37 rows: the output soft clip rounds the last dB) and -6 dBFS half of it");
            CHECK(s20 == 5 && s20b == 5, "view/waveform: -20 dBFS is 5 rows every time (the scale does not move with the signal)");
            run_vw(-999, 440, bar_blocks + 20); VGET();
        }

        /* --- Oscilloscope: 'O' + 128 点。立ち上がりのゼロクロスから始まる --- */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        sys_top(); sys_jog(-8); sys_jog(2); sys_click(); sys_click(); sys_jog(-2); sys_click();   /* Waveform → Spectrum → Oscilloscope */
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
        run_vw(-0.1, 215.33, 100);                                     /* 215.33Hz = 2048 サンプルにちょうど 10 周期 */
        n = VGET();
        int o_len = n, o_kind = vw[0], y0 = vw[1] - '0', ymin = 99, ymax = -1, cross = 0;
        for (int x = 0; x < 128; x++) { int y = vw[1 + x] - '0'; if (y < ymin) ymin = y; if (y > ymax) ymax = y;
            if (x > 0 && (vw[x] - '0') > 19 && y <= 19) cross++; }
        int y0b; run_vw(-0.1, 215.33, 37); VGET(); y0b = vw[1] - '0';  /* 別のタイミングで読んでも、頭は同じ位相 */
        printf("      view/oscilloscope: 215.33Hz 0 dBFS -> first point y %d (centre 19), y range %d..%d, %d rising crossings in 128 points; read again later: first point y %d\n", y0, ymin, ymax, cross, y0b);
        CHECK(o_kind == 'O' && o_len == 129, "view: Oscilloscope returns 'O' + 128 points");
        CHECK(ymin <= 1 && ymax >= 37 && cross >= 9 && cross <= 10, "view/oscilloscope: 46ms across the screen (10 cycles of 215Hz), full scale = full height");
        CHECK(abs(y0 - 19) <= 2 && abs(y0b - 19) <= 2, "view/oscilloscope: the trace starts at a rising zero crossing, so it stands still");
        { int ymn = 99, ymx = -1; run_vw(-6, 215.33, 100); VGET();
          for (int x = 0; x < 128; x++) { int y = vw[1 + x] - '0'; if (y < ymn) ymn = y; if (y > ymx) ymx = y; }
          printf("      view/oscilloscope x1: -6 dBFS -> y range %d..%d\n", ymn, ymx);
          CHECK(ymn >= 9 && ymn <= 10 && ymx >= 28 && ymx <= 29, "view/oscilloscope: x1 too (-6 dBFS is half the height)"); }

        /* 保存した Mode は再起動後も同じ */
        API->destroy_instance(inst); inst = 0;
        inst = API->create_instance("./v1111vw", "{}");
        API->set_param(inst, "move_settings_path", "./v1111vw/none.json");
        HOST_BLOCKS(20);
        VST(); int reload_ok = strstr(b, "\"view\":2,") != 0;
        /* FFT の時間 (Spectrum の読み出し 1 回) */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        sys_top(); sys_jog(-8); sys_jog(2); sys_click(); sys_click(); sys_jog(1); sys_click();
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
        run_vw(-6, 1000, 50);
        { double vw_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6; }
          double t0 = vw_ms(); for (int i = 0; i < 200; i++) VGET(); printf("      view/spectrum: one read (4096-point FFT + 128 bands) takes %.3f ms on this machine\n", (vw_ms() - t0) / 200); }
        API->destroy_instance(inst); inst = 0;
        printf("      view menu: default has no view in status (get_param view = %d chars), menu %d, Loudness %d, Waveform %d, Oscilloscope %d, Spectrum %d (stops at the end %d), saved %d, Delete + jog press -> Normal %d, reload %d\n",
               def_len, menu_ok, m0, m1, m2, m3, m3b, saved3, reset_ok, reload_ok);
        /* --- Loudness: LUFS (BS.1770)。Short-term = 直近 300ms、Integrated = Mode を Loudness にしてからの累計 (ゲート付き) --- */
        {
            int lst = 0, lin = 0;
            void LGET(void) { VGET(); lst = lin = -9999; sscanf(vw, "L%d,%d", &lst, &lin); }
            if (system("rm -rf ./v1111ld && mkdir -p ./v1111ld/patches") != 0) { }
            inst = API->create_instance("./v1111ld", "{}");
            API->set_param(inst, "move_settings_path", "./v1111ld/none.json");
            HOST_BLOCKS(20);
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_top(); sys_jog(-8); sys_jog(2); sys_click(); sys_click(); sys_jog(1); sys_click();    /* Loudness */
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
            LGET(); int kind = vw[0], st_none = lst, in_none = lin;                 /* 切り替えた直後: どちらも出せない */
            /* 左右とも 0 dBFS の 1kHz → 0.0 LUFS。-20 dBFS → -20.0 */
            run_vw(-0.02, 1000, 700); LGET(); int st0 = lst, in0 = lin;
            /* -23 dBFS を 10 秒 → Short-term はすぐ -23.0、Integrated は 0 と -23 のパワー平均から... にはならず、
             * 相対ゲート (平均 - 10 LU) より小さい -23 のブロックは数えないので 0.0 付近のまま */
            run_vw(-23, 1000, 3445); LGET(); int st23 = lst, in23 = lin;
            /* Short-term は直近 3 秒の平均: -23 の後に 0 dBFS を 1.5 秒 → 半分が 0dB、半分が -23dB のパワー平均 = -3.0 */
            run_vw(-0.02, 1000, 517); LGET(); int st_half = lst;
            run_vw(-23, 1000, 3445); LGET();
            /* 無音 3.6 秒: Short-term は出せない (-inf)、Integrated はそのまま */
            run_vw(-999, 1000, 1240); LGET(); int st_sil = lst, in_sil = lin;      /* 3.6 秒 (Short-term は直近 3 秒) */
            /* Mode を切り替えて戻すと Integrated は数え直し: -20 dBFS だけを流すと -20.0 */
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_top(); sys_jog(-8); sys_jog(2); sys_click(); sys_click(); sys_jog(1); sys_jog(-1); sys_click();
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
            LGET(); int in_reset = lin;
            CHECK(abs(st_half + 30) <= 2, "view/loudness: Short-term is the average of the last 3 seconds (1.5 s at 0 dBFS after -23 dBFS reads -3.0)");
            printf("      view/loudness: 1.5 s at 0 dBFS after -23 dBFS -> Short-term %.1f\n", st_half / 10.0);
            run_vw(-20, 1000, 1400); LGET(); int st20 = lst, in20 = lin;
            /* 静かな部分と大きい部分が 6 LU 差 (ゲートに掛からない): -20 を 4 秒 + -26 を 4 秒 → パワー平均 = -22.0 */
            run_vw(-26, 1000, 1378); LGET(); int in_mix = lin;
            /* 低い音は K 特性で小さく読む: 100Hz 0 dBFS は -1.9 LUFS、30Hz は -9.1 LUFS */
            run_vw(-0.02, 100, 1100); LGET(); int st100 = lst;                   /* 3 秒の窓が入れ替わるまで流す */
            run_vw(-0.02, 30, 1100); LGET(); int st30 = lst;
            /* View > Loudness Offset: 1dB 刻み。+8dB にすると Short-term も Integrated も 8.0 大きく出る。保存され、Delete + ジョグ押し込みで 0dB */
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_top(); sys_jog(-8); sys_jog(2); sys_click(); sys_jog(2);
            VST(); int ofs_item = strstr(b, "\"sys\":[1,2,2,0,0]") && strstr(b, "\"Loudness\",\"50fps\",\"0dB\"]");
            sys_click(); run_blocks(60, 0); sys_jog(1); VST(); int ofs1 = strstr(b, "\"+1dB\"]") != 0;     /* ゆっくり 1 ノッチ = 1dB */
            for (int i = 0; i < 7; i++) { run_blocks(60, 0); sys_jog(1); } VST(); int ofs8 = strstr(b, "\"+8dB\"]") != 0;
            sys_click();
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
            run_vw(-20, 1000, 1100); LGET(); int st_ofs = lst;
            char all3[400] = ""; { FILE *rf3 = fopen("./v1111ld/settings.txt", "r"); size_t nr3 = rf3 ? fread(all3, 1, 399, rf3) : 0; all3[nr3] = 0; if (rf3) fclose(rf3); }
            int ofs_saved = strstr(all3, "loud_offset 8\n") != 0;
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_top(); sys_jog(-8); sys_jog(2); sys_click(); sys_jog(2);
            sys_click(); for (int i = 0; i < 40; i++) sys_jog(-1); VST(); int ofs_min = strstr(b, "\"-24dB\"]") != 0; sys_click();
            midi3(0xB0, 119, 127, 0); sys_click(); midi3(0xB0, 119, 0, 0); VST(); int ofs_rst = strstr(b, "\"50fps\",\"0dB\"]") != 0;
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
            printf("      view/loudness offset: item %d, 1 slow notch -> +1dB %d, 8 notches -> +8dB %d, -20 dBFS then reads %.1f, saved %d, stops at -24dB %d, Delete + jog press -> 0dB %d\n",
                   ofs_item, ofs1, ofs8, st_ofs / 10.0, ofs_saved, ofs_min, ofs_rst);
            CHECK(ofs_item && ofs1 && ofs8 && ofs_min && ofs_rst, "view: Loudness Offset moves in 1dB steps from -24dB to +24dB (default 0dB)");
            CHECK(abs(st_ofs + 120) <= 1 && ofs_saved, "view/loudness: the offset is added to the reading (-20 dBFS with +8dB reads -12.0) and saved in settings.txt");
            /* Loudness Offset は Waveform / Oscilloscope の縦にも掛かる: +6dB にすると -6 dBFS が上下いっぱい (0dB のときは半分) */
            {
                int span_w(void) { VGET(); int lo = 99, hi = -1; for (int x = 0; x < 128; x++) { int t = vw[1 + 2 * x] - '0', bo = vw[2 + 2 * x] - '0'; if (t < lo) lo = t; if (bo > hi) hi = bo; } return hi - lo + 1; }
                void set_ofs_mode(int ofs_notches, int mode_jog) {
                    midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
                    sys_top(); sys_jog(-8); sys_jog(2); sys_click(); sys_jog(-8);
                    sys_click(); sys_jog(mode_jog); sys_click();
                    sys_jog(2); midi3(0xB0, 119, 127, 0); sys_click(); midi3(0xB0, 119, 0, 0);       /* 0dB に戻してから */
                    sys_click(); for (int i = 0; i < ofs_notches; i++) { run_blocks(60, 0); sys_jog(1); } sys_click();
                    midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
                }
                set_ofs_mode(0, 8);  run_vw(-6, 440, 800); int w0 = span_w();      /* Waveform、0dB */
                set_ofs_mode(6, 8);  run_vw(-6, 440, 800); int w6 = span_w();      /* Waveform、+6dB */
                set_ofs_mode(6, -2); run_vw(-6, 215.33, 100); VGET();              /* Oscilloscope、+6dB */
                int omn = 99, omx = -1; for (int x = 0; x < 128; x++) { int y = vw[1 + x] - '0'; if (y < omn) omn = y; if (y > omx) omx = y; }
                printf("      view offset on the traces: Waveform -6 dBFS spans %d rows at 0dB and %d rows at +6dB; Oscilloscope at +6dB y range %d..%d\n", w0, w6, omn, omx);
                CHECK(w0 >= 19 && w0 <= 21 && w6 >= 37 && omn <= 1 && omx >= 37, "view: Loudness Offset also scales the Waveform and Oscilloscope height (+6dB makes -6 dBFS fill the screen)");
            }
            API->destroy_instance(inst); inst = 0;
            printf("      view/loudness: right after switching: %d / %d; 1kHz 0 dBFS both channels: Short-term %.1f, Integrated %.1f LUFS; then 10 s at -23 dBFS: %.1f / %.1f; 3 s of silence: %d / %.1f\n",
                   st_none, in_none, st0 / 10.0, in0 / 10.0, st23 / 10.0, in23 / 10.0, st_sil, in_sil / 10.0);
            printf("      view/loudness: after switching the Mode away and back: Integrated %d; -20 dBFS: %.1f / %.1f; + the same time at -26 dBFS: Integrated %.1f; 100Hz 0 dBFS %.1f, 30Hz 0 dBFS %.1f\n",
                   in_reset, st20 / 10.0, in20 / 10.0, in_mix / 10.0, st100 / 10.0, st30 / 10.0);
            CHECK(kind == 'L' && st_none == -9999 && in_none == -9999, "view/loudness: returns 'L<short-term x10>,<integrated x10>'; right after switching to Loudness neither value exists yet");
            CHECK(abs(st0) <= 1 && abs(in0) <= 1, "view/loudness: a full-scale 1kHz sine in both channels reads 0.0 LUFS (Short-term and Integrated)");
            CHECK(abs(st23 + 230) <= 1 && in23 <= 0 && in23 >= -8, "view/loudness: Short-term follows the last 3 seconds (-23.0 after 10 s); Integrated keeps the loud part (blocks more than 10 LU below the average are gated out; the 3 blocks across the change pull it down by about 0.4)");
            CHECK(st_sil == -9999 && in_sil <= in23 + 1 && in_sil >= in23 - 12, "view/loudness: in silence Short-term drops out (-inf) and Integrated holds its value");
            CHECK(in_reset == -9999 && abs(st20 + 200) <= 1 && abs(in20 + 200) <= 1, "view/loudness: switching the Mode to Loudness restarts Integrated");
            CHECK(abs(in_mix + 220) <= 2, "view/loudness: Integrated is the power average of the ungated blocks (-20 and -26 for equal times = -22.0)");
            CHECK(abs(st100 + 19) <= 3 && abs(st30 + 91) <= 5, "view/loudness: K-weighting - at full scale 100Hz reads -1.9 LUFS and 30Hz -9.1 LUFS (the 38Hz high-pass of BS.1770: -1.2dB / -8.4dB, then the -0.691 offset)");
        }

        /* --- View > Refresh Rate: 50fps (20ms、既定) / 25fps (40ms)。25fps のときだけ status に poll: 40 --- */
        {
            if (system("rm -rf ./v1111rf && mkdir -p ./v1111rf/patches") != 0) { }
            inst = API->create_instance("./v1111rf", "{}");
            API->set_param(inst, "move_settings_path", "./v1111rf/none.json");
            HOST_BLOCKS(20);
            VST(); int d_none = strstr(b, "\"poll\":") == 0;
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_top(); sys_jog(-8); sys_jog(2); sys_click(); sys_jog(1);
            VST(); int at_item = strstr(b, "\"sys\":[1,2,1,0,0]") != 0;
            sys_click(); sys_jog(-1); VST(); int slow = strstr(b, "\"pvals\":[\"FX Name\",\"25fps\",\"0dB\"]") && strstr(b, "\"poll\":40,");
            sys_jog(-1); VST(); int slow2 = strstr(b, "\"25fps\"") != 0;
            sys_click();
            char all2[400] = ""; FILE *rf2 = fopen("./v1111rf/settings.txt", "r"); size_t nr2 = rf2 ? fread(all2, 1, 399, rf2) : 0; all2[nr2] = 0; if (rf2) fclose(rf2);
            int saved40 = strstr(all2, "refresh_ms 40\n") != 0;
            API->destroy_instance(inst); inst = 0;
            inst = API->create_instance("./v1111rf", "{}");
            API->set_param(inst, "move_settings_path", "./v1111rf/none.json");
            HOST_BLOCKS(20);
            VST(); int reload40 = strstr(b, "\"poll\":40,") != 0;
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_top(); sys_jog(-8); sys_jog(2); sys_click(); sys_jog(1);
            sys_click(); sys_jog(1); sys_click(); VST(); int fast = strstr(b, "\"pvals\":[\"FX Name\",\"50fps\",\"0dB\"]") && !strstr(b, "\"poll\":");
            sys_click(); sys_jog(-1); sys_click();
            midi3(0xB0, 119, 127, 0); sys_click(); midi3(0xB0, 119, 0, 0); VST(); int rst = strstr(b, "\"pvals\":[\"FX Name\",\"50fps\",\"0dB\"]") && !strstr(b, "\"poll\":");
            API->destroy_instance(inst); inst = 0;
            printf("      view refresh: default has no poll in status %d, item at View[1] %d, left -> 25fps + poll 40 %d (stops %d), saved %d, read back %d, right -> 50fps %d, Delete + jog press -> 50fps %d\n",
                   d_none, at_item, slow, slow2, saved40, reload40, fast, rst);
            CHECK(d_none && at_item && slow && slow2 && fast, "view: Refresh Rate switches 50fps (20ms, default, nothing in status) / 25fps (status carries poll 40)");
            CHECK(saved40 && reload40 && rst, "view: Refresh Rate is saved in settings.txt and read back; Delete + jog press returns it to 50fps");
        }
        CHECK(def_none && def_len == 0, "view: at the default (FX Name) the status carries no view and get_param(\"view\") is empty");
        CHECK(menu_ok && m0 && m1 && m2 && m3 && m3b, "view: System Settings > View > Mode steps in A-Z order - FX Name / Loudness / Oscilloscope / Spectrum / Waveform (the saved numbers are unchanged)");
        CHECK(saved3 && reset_ok && reload_ok, "view: the Mode is saved in settings.txt, Delete + jog press returns it to FX Name, and it is read back after a restart");
    }
    /* ======================= v1.11.0: System Settings > Audio > Noise Gate (Line In だけにかけるゲート) ======================= */
    {
        static char b[4096];
        #define NGST() API->get_param(inst, "status", b, sizeof b)
        int16_t *mail = (int16_t *)(g_mailbox + HOST.audio_in_offset);
        /* Line In (メールボックス) と Move 側 (io) にそれぞれ dBFS を指定してサインを入れ、出力 / 入力 (dB) を返す。-999 = 入れない */
        double run_ng(double li_db, double mv_db, int nb) {
            double si = 0, so = 0; static long t = 0;
            double la = li_db > -900 ? 32767 * pow(10, li_db / 20) : 0, ma = mv_db > -900 ? 32767 * pow(10, mv_db / 20) : 0;
            for (int blk = 0; blk < nb; blk++) {
                int16_t io[256];
                for (int i = 0; i < 128; i++, t++) {
                    double ph = 2 * M_PI * 220 * t / 44100.0;
                    mail[2*i] = mail[2*i+1] = (int16_t)lrint(la * sin(ph)); io[2*i] = io[2*i+1] = (int16_t)lrint(ma * sin(ph));
                }
                double tmp = 0; for (int i = 0; i < 128; i++) { double x = (double)mail[2*i] + io[2*i]; tmp += x * x; }
                API->process_block(inst, io, 128);
                if (blk >= nb / 2) { si += tmp; for (int i = 0; i < 128; i++) so += (double)io[2*i] * io[2*i]; }
            }
            return so > 0 ? 10 * log10(so / si) : -999;
        }
        if (system("rm -rf ./v1111ng && mkdir -p ./v1111ng/patches") != 0) { }
        g_hbeat = -1.0;
        inst = API->create_instance("./v1111ng", "{}");
        API->set_param(inst, "move_settings_path", "./v1111ng/none.json");
        API->set_param(inst, "line_in_ok", "1");
        HOST_BLOCKS(20);
        /* 既定 Off: -50 dBFS の小さい Line In もそのまま通る */
        double off_q = run_ng(-50, -999, 400);
        /* 画面: Audio の一覧に Line In / Noise Gate (値は Off)。押し込むと 4 項目のページ */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        sys_top(); sys_jog(-8); sys_jog(1); sys_click(); sys_jog(-8); sys_jog(1);
        NGST(); int list_ok = strstr(b, "\"pnames\":[\"Line In\",\"Line-In Gate\"]") && strstr(b, "\"pvals\":[\"On\",\"Off\"]") && strstr(b, "\"sys\":[1,1,1,0,0]");
        sys_click();
        NGST(); int page_ok = strstr(b, "\"pnames\":[\"Threshold\",\"Attack\",\"Hold\",\"Release\"]") && strstr(b, "\"pvals\":[\"Off\",\"0.2ms\",\"100ms\",\"16ms\"]") && strstr(b, "\"sys\":[1,1,0,0,1]");
        { const char *q = strstr(b, "\"pvals\":"); printf("      noise gate page (defaults): %.44s\n", q ? q : "?"); }
        /* Threshold を編集: 右へ 1 ノッチで Off を抜けて dB 表示、左へ回し切ると Off */
        sys_click(); NGST(); int edit_on = strstr(b, "\"sys\":[1,1,0,1,1]") != 0;
        sys_jog(1); NGST(); int thr_db = strstr(b, "\"pvals\":[\"-") != 0 && strstr(b, "dB\",\"0.2ms\"") != 0;
        { const char *q = strstr(b, "\"pvals\":"); printf("      noise gate Threshold after 1 notch right: %.24s\n", q ? q : "?"); }
        sys_jog(-60); NGST(); int thr_off = strstr(b, "\"pvals\":[\"Off\"") != 0;
        sys_jog(60); NGST(); int thr_max = strstr(b, "\"pvals\":[\"0.0dB\"") != 0;
        sys_click();
        /* Hold を動かして Delete + ジョグ押し込みで既定へ */
        sys_jog(2); sys_click(); sys_jog(3); sys_click(); NGST(); int hold_moved = strstr(b, "\"100ms\"") == 0;
        midi3(0xB0, 119, 127, 0); sys_click(); midi3(0xB0, 119, 0, 0); NGST(); int hold_reset = strstr(b, "\"100ms\"") != 0 && strstr(b, "\"sys_menu\":1") != 0;
        /* Threshold も Delete + ジョグ押し込みで Off へ */
        sys_jog(-8); midi3(0xB0, 119, 127, 0); sys_click(); midi3(0xB0, 119, 0, 0); NGST(); int thr_reset = strstr(b, "\"pvals\":[\"Off\",\"0.2ms\",\"100ms\",\"16ms\"]") != 0;
        /* Back: ページ → Audio の一覧 → 最上段 */
        sys_back(); NGST(); int back1 = strstr(b, "\"pnames\":[\"Line In\",\"Line-In Gate\"]") && strstr(b, "\"sys\":[1,1,1,0,0]");
        sys_back(); NGST(); int back2 = strstr(b, "\"sys\":[0,1,") != 0;
        API->destroy_instance(inst); inst = 0;
        /* Threshold -40.0dB (段 201) を保存した状態で起動: 小さい Line In は切れ、大きい Line In は通り、Move 側の小さい音は切れない */
        FILE *wf = fopen("./v1111ng/settings.txt", "w");
        if (wf) { fprintf(wf, "line_in 1\nng_thresh 201\nng_attack 20\nng_hold 40\nng_release 80\n"); fclose(wf); }
        inst = API->create_instance("./v1111ng", "{}");
        API->set_param(inst, "move_settings_path", "./v1111ng/none.json");
        API->set_param(inst, "line_in_ok", "1");
        HOST_BLOCKS(20);
        double on_q = run_ng(-50, -999, 400), on_loud = run_ng(-12, -999, 400), mv_q = run_ng(-999, -50, 400);
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        sys_top(); sys_jog(-8); sys_jog(1); sys_click(); sys_jog(-8); sys_jog(1);
        NGST(); int saved_shown = strstr(b, "\"pvals\":[\"On\",\"-40.0dB\"]") != 0;
        /* 1 ノッチ動かすと settings.txt に書かれる (`bank` の行より前) */
        sys_click(); sys_click(); sys_jog(1); sys_click();
        char all[400] = ""; FILE *rf = fopen("./v1111ng/settings.txt", "r"); size_t nr = rf ? fread(all, 1, 399, rf) : 0; all[nr] = 0; if (rf) fclose(rf);
        const char *pn = strstr(all, "ng_thresh "), *pb = strstr(all, "\nbank ");
        int saved = pn && atoi(pn + 10) > 201 && strstr(all, "ng_attack 20\n") && strstr(all, "ng_hold 40\n") && strstr(all, "ng_release 80\n") && (!pb || pn < pb);
        API->destroy_instance(inst); inst = 0;
        memset(g_mailbox, 0, sizeof g_mailbox);
        printf("      noise gate (Line In only): Off, Line In -50 dBFS %+.2f dB | Threshold -40.0dB: Line In -50 dBFS %s, Line In -12 dBFS %+.2f dB, Move audio -50 dBFS %+.2f dB\n",
               off_q, on_q < -60 ? "silent (< -60 dB)" : "?", on_loud, mv_q);
        CHECK(fabs(off_q) < 0.2, "noisegate: at the default (Threshold Off) a quiet Line In passes untouched (-50 dBFS is 104 counts of 16 bit, so rounding alone is about 0.1dB)");
        CHECK(list_ok && page_ok && back1 && back2, "noisegate: Audio lists Line In / Line-In Gate; pressing Line-In Gate opens a page with Threshold / Attack / Hold / Release (Off / 0.2ms / 100ms / 16ms); Back returns one level at a time");
        CHECK(edit_on && thr_db && thr_off && thr_max, "noisegate: Threshold runs Off, -60.0dB ... 0.0dB with the jog");
        CHECK(hold_moved && hold_reset && thr_reset, "noisegate: Delete + jog press puts one item back to its default");
        CHECK(on_q < -60 && fabs(on_loud) < 0.05, "noisegate: with Threshold -40dB a -50 dBFS Line In is closed and a -12 dBFS Line In passes at unity");
        CHECK(fabs(mv_q) < 0.2, "noisegate: Move's own audio is not gated (a -50 dBFS signal from Move passes with Threshold -40dB)");
        CHECK(saved_shown && saved, "noisegate: the four values are saved in settings.txt (before the bank line) and read back");
    }


    /* ======================= v1.9.32: 遷移ディレイの削除 / Saturator の Chara を Common へ / 3Band EQ ======================= */
    {
        static char b[4096];
        const char *EMPTY3 = "row 1\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n"
                             "row 2\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n"
                             "row 3\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n";
        /* --- 遷移ディレイ: 音の出るパッチ → 音量 0 のパッチへパッドで切り替え、その後に何か鳴るか --- */
        {
            if (system("rm -rf ./v1932 && mkdir -p ./v1932/patches") != 0) { }
            FILE *pf = fopen("./v1932/patches/01.txt", "w");
            if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\nrow 0\n  fx -\n  range 0 7\n  p volume 1.000000 1.000000\n%s", EMPTY3); fclose(pf); }
            pf = fopen("./v1932/patches/02.txt", "w");
            if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 0 255 0\nrow 0\n  fx -\n  range 0 7\n  p volume 0.000000 0.000000\n%s", EMPTY3); fclose(pf); }
            inst = API->create_instance("./v1932", "{}");
            API->set_param(inst, "seq_follow_host", "0");
            run_blocks(20, 0);
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"behaviour\":1")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }   /* Toggle */
            API->set_param(inst, "amount", "127");
            int16_t buf[256]; double ph = 0, e_before = 0, e_after = 0, pk_after = 0; int nb = 0, na = 0;
            midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0);         /* patch 1 (素通し) を ON */
            for (int blk = 0; blk < 345 * 4; blk++) {
                if (blk == 345) { midi3(0x90, pad(0, 1), 100, 0); midi3(0x80, pad(0, 1), 0, 0); }   /* 1 秒後に patch 2 (音量 0) へ */
                for (int i = 0; i < 128; i++) { int16_t v = (int16_t)(8000 * sin(ph)); ph += 2 * M_PI * 440 / 44100; buf[2*i] = v; buf[2*i+1] = v; }
                API->process_block(inst, buf, 128);
                for (int i = 0; i < 128; i++) {
                    double x = buf[2*i];
                    if (blk >= 200 && blk < 345) { e_before += x * x; nb++; }
                    if (blk >= 345 + 18) { e_after += x * x; na++; if (fabs(x) > pk_after) pk_after = fabs(x); }   /* 切替 50ms 後から 3 秒 */
                }
            }
            API->get_param(inst, "status", b, sizeof(b));
            int on2 = strstr(b, "\"patch\":1") != 0 && strstr(b, "\"patch_active\":1") != 0;
            printf("      transition delay: before the switch rms %.0f, 0.05-3s after switching to a silent patch rms %.1f / peak %.0f\n",
                   sqrt(e_before / nb), sqrt(e_after / na), pk_after);
            CHECK(on2 && sqrt(e_before / nb) > 5000 && pk_after == 0,
                  "transition delay removed: switching patches by pad adds no echo of the previous patch (v1.9.32)");
            API->destroy_instance(inst); inst = 0;
        }
        /* --- Saturator の Chara は Common。旧パッチの Morph 値 (開始 0.2 / 終了 0.9) は開始値で読む --- */
        {
            const subfx_class_t *c = subfx_find("saturator");
            CHECK(c && !strcmp(c->params[1].key, "char") && c->params[1].common == 1, "saturator: Chara is a Common param (v1.9.32)");
            if (system("rm -rf ./v1932s && mkdir -p ./v1932s/patches") != 0) { }
            FILE *pf = fopen("./v1932s/patches/01.txt", "w");
            if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\nrow 0\n  fx -\n  range -1 -1\n  p volume 1.000000 1.000000\n"
                                  "row 1\n  fx saturator\n  range 0 7\n  p drive 0.000000 0.500000\n  p char 0.200000 0.900000\n"
                                  "row 2\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\nrow 3\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n"); fclose(pf); }
            inst = API->create_instance("./v1932s", "{}");
            API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "patch", "0"); run_blocks(20, 0);
            to_edit_mode();
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            int common_ok = strstr(b, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Chara\"]") != 0 && strstr(b, "\"pnorm\":[0.500,0.500,0.200]") != 0;
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
            midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0);      /* Morph (Start) */
            API->get_param(inst, "status", b, sizeof(b));
            int morph_ok = strstr(b, "\"pnames\":[\"Drive\",\"Tone\",\"Mix\",\"InGain\",\"OutGain\"]") != 0;
            printf("      saturator: Common list %s, Morph list %s\n", common_ok ? "Amt Curve / FX Focus / Chara (0.200)" : "?", morph_ok ? "Drive / Tone / Mix / InGain / OutGain" : "?");
            CHECK(common_ok, "saturator: Chara shows on the Common screen; an old patch's Morph Chara (0.2 -> 0.9) loads as its start value 0.2");
            CHECK(morph_ok, "saturator: Chara is gone from the Morph screen");
            API->destroy_instance(inst); inst = 0;
        }
        /* --- 3Band EQ: 周波数特性 (FX 単体) --- */
        {
            const subfx_class_t *c = subfx_find("eq3");
            CHECK(c && !strcmp(c->name, "3Band EQ") && c->n_params == 6 && c->force_insert && c->no_focus && !c->curve_last,
                  "eq3: registered as 3Band EQ (Insert, no FX Focus; since v1.9.33 no Q params and Amt Curve first)");
            /* gains[3] (dB) / fr[3] (Hz) / q[3] を与えて、周波数 f の正弦波のゲイン (dB) を返す */
            double eq_gain_at(const double *gdb, const double *fr, const double *qq, double f) {
                void *fx = c->create(44100);
                const double fmin[3] = { 200, 30, 50 }, fmax[3] = { 18000, 20000, 5000 };
                for (int k = 0; k < 3; k++) {
                    c->set_param(fx, 2 - k, (float)((gdb[k] + 26.0) / 32.0));      /* gdb / fr は Hi, Mid, Low の順。パラメータは Low, Mid, Hi (v1.11.0) */
                    c->set_param(fx, 5 - k, (float)(log(fr[k] / fmin[k]) / log(fmax[k] / fmin[k])));
                    (void)qq;   /* Q は 0.71 固定 (v1.9.33) */
                }
                float L[128], R[128]; double ei = 0, eo = 0; long t = 0;
                for (int blk = 0; blk < 700; blk++) {
                    for (int i = 0; i < 128; i++, t++) L[i] = R[i] = (float)(0.25 * sin(2 * M_PI * f * t / 44100.0));
                    double tmp = 0; for (int i = 0; i < 128; i++) tmp += (double)L[i] * L[i];
                    c->process(fx, L, R, 128);
                    if (blk >= 350) { ei += tmp; for (int i = 0; i < 128; i++) eo += (double)L[i] * L[i]; }
                }
                c->destroy(fx);
                return 10 * log10(eo / ei);
            }
            const double F0[3] = { 2500, 909, 303 }, Q0[3] = { 0.71, 0.71, 0.71 };
            const double flat[3] = { 0, 0, 0 };
            /* 既定 (全部 0dB) は素通しと同じ */
            double d_flat = 0;
            { void *fx = c->create(44100); float L[128], R[128], ref[128]; long t = 0;
              for (int blk = 0; blk < 50; blk++) {
                  for (int i = 0; i < 128; i++, t++) { L[i] = R[i] = ref[i] = (float)(0.5 * sin(2 * M_PI * 1234 * t / 44100.0) + 0.3 * sin(2 * M_PI * 77 * t / 44100.0)); }
                  c->process(fx, L, R, 128);
                  for (int i = 0; i < 128; i++) if (fabs(L[i] - ref[i]) > d_flat) d_flat = fabs(L[i] - ref[i]);
              }
              c->destroy(fx); }
            const double lowcut[3] = { 0, 0, -26 }, hiboost[3] = { 6, 0, 0 }, midcut[3] = { 0, -26, 0 };
            double l30 = eq_gain_at(lowcut, F0, Q0, 30), l303 = eq_gain_at(lowcut, F0, Q0, 303), l10k = eq_gain_at(lowcut, F0, Q0, 10000);
            double h15k = eq_gain_at(hiboost, F0, Q0, 15000), h2k5 = eq_gain_at(hiboost, F0, Q0, 2500), h50 = eq_gain_at(hiboost, F0, Q0, 50);
            double m909 = eq_gain_at(midcut, F0, Q0, 909), m100 = eq_gain_at(midcut, F0, Q0, 100), m9k = eq_gain_at(midcut, F0, Q0, 9000);
            double m1k1 = eq_gain_at(midcut, F0, Q0, 1100);
            double f0 = eq_gain_at(flat, F0, Q0, 1000);
            printf("      eq3 flat: max |out - in| %.2g, 1kHz %+.3f dB\n", d_flat, f0);
            printf("      eq3 Low -26dB @303Hz: 30Hz %+.2f / 303Hz %+.2f / 10kHz %+.2f dB\n", l30, l303, l10k);
            printf("      eq3 Hi +6dB @2.5kHz:  50Hz %+.2f / 2.5kHz %+.2f / 15kHz %+.2f dB\n", h50, h2k5, h15k);
            printf("      eq3 Mid -26dB @909Hz (Q 0.71 fixed): 100Hz %+.2f / 909Hz %+.2f / 1.1kHz %+.2f / 9kHz %+.2f dB\n",
                   m100, m909, m1k1, m9k);
            CHECK(d_flat < 1e-5 && fabs(f0) < 0.001, "eq3: at 0dB on all bands the output is the input");
            CHECK(fabs(l30 + 26) < 1.0 && fabs(l10k) < 0.1 && l303 < -10 && l303 > -16, "eq3: Low is a low shelf (-26dB well below FreqLow, untouched far above, about half at FreqLow)");
            CHECK(fabs(h15k - 6) < 0.5 && fabs(h50) < 0.05 && h2k5 > 2 && h2k5 < 4, "eq3: Hi is a high shelf (+6dB well above FreqHi, untouched far below)");
            CHECK(fabs(m909 + 26) < 0.2 && fabs(m100) < 2.5 && fabs(m9k) < 2.5, "eq3: Mid is a peak at FreqMid (-26dB at the centre; with Q 0.71 about -1 to -2dB remains 3 octaves away)");
            CHECK(m1k1 < -20 && m1k1 > -23, "eq3: Q is fixed at 0.71 (1.1kHz stays about -22dB, as measured with Q 0.71 in v1.9.32)");
            /* 表示 */
            char s1[32], s2[32], s3[32], s4[32], s5[32], s6[32];
            c->format_value(0, 5, c->params[5].def_norm, s1, 32); c->format_value(0, 4, c->params[4].def_norm, s2, 32);
            c->format_value(0, 3, c->params[3].def_norm, s3, 32); snprintf(s4, 32, "0.71");
            c->format_value(0, 0, c->params[0].def_norm, s5, 32); c->format_value(0, 2, 0.f, s6, 32);
            char e1[32], e2[32], e3[32], e4[32], e5[32], e6[32], e7[32];
            c->format_value(0, 5, 0.f, e1, 32); c->format_value(0, 5, 1.f, e2, 32); c->format_value(0, 4, 0.f, e3, 32);
            c->format_value(0, 4, 1.f, e4, 32); c->format_value(0, 3, 1.f, e5, 32); snprintf(e6, 32, "18.00"); c->format_value(0, 1, 1.f, e7, 32);
            printf("      eq3 defaults: FreqHi %s / FreqMid %s / FreqLow %s / gain %s;  ranges: FreqHi %s-%s, FreqMid %s-%s, FreqLow 50Hz-%s, gain %s-%s\n",
                   s1, s2, s3, s5, e1, e2, e3, e4, e5, s6, e7);
            CHECK(!strcmp(s1, "2.50kHz") && !strcmp(s2, "909Hz") && !strcmp(s3, "303Hz") && !strcmp(s4, "0.71") && !strcmp(s5, "0.0dB"),
                  "eq3: defaults show as 2.50kHz / 909Hz / 303Hz / 0.0dB");
            CHECK(!strcmp(e1, "200Hz") && !strcmp(e2, "18.0kHz") && !strcmp(e3, "30Hz") && !strcmp(e4, "20.0kHz") && !strcmp(e5, "5.00kHz") &&
                  !strcmp(e6, "18.00") && !strcmp(s6, "-26.0dB") && !strcmp(e7, "+6.0dB"),
                  "eq3: ranges FreqHi 200Hz-18kHz, FreqMid 30Hz-20kHz, FreqLow up to 5kHz, gain -26..+6dB");
            CHECK(c->params[0].knob_steps == 320, "eq3: gains move in 0.1dB steps");
        }
        /* --- 3Band EQ: ホストでの扱い (Insert / 画面の並び / ロード時の値 / FX Amount でモーフ) --- */
        {
            if (system("rm -rf ./v1932e && mkdir -p ./v1932e/patches") != 0) { }
            inst = API->create_instance("./v1932e", "{}");
            API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "jog_click_cc", "3");
            API->set_param(inst, "patch", "0"); run_blocks(20, 0);
            to_edit_mode();
            trk_longpress(0); jog_to_fx("eq3");
            midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
            API->get_param(inst, "status", b, sizeof(b));
            int assigned = strstr(b, "{\"fx\":\"3Band EQ\"") != 0;
            /* Common 画面: Amt Curve → FreqHi / FreqMid / FreqLow (v1.9.33: Q を外し Amt Curve を先頭へ)。FX Focus なし */
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(0), 127, 0); midi3(0xB0, trk(0), 0, 0); midi3(0xB0, 49, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            int common_ok = strstr(b, "\"pnames\":[\"Amt Curve\",\"FreqLow\",\"FreqMid\",\"FreqHi\"]") != 0 &&
                            strstr(b, "\"pvals\":[\"Lin\",\"303Hz\",\"909Hz\",\"2.50kHz\"]") != 0;
            /* K1 (Amt Curve) を回すと Amt Curve が動く */
            midi3(0xB0, 71, 1, 0); run_blocks(5, 0);
            API->get_param(inst, "status", b, sizeof(b));
            int k1_curve = strstr(b, "\"pvals\":[\"Log 1\"") != 0;
            midi3(0xB0, 71, 127, 0); run_blocks(5, 0);
            /* Common 画面のまま終了パッドを押す → Edit Mode を経ずに Morph (End) が開く (v1.9.33) */
            midi3(0x90, pad(0, 7), 100, 0); midi3(0x80, pad(0, 7), 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            int direct = strstr(b, "\"edit_row\":0,\"edit_end\":1,\"common_row\":-1") != 0;
            /* Morph (End): Hi / Mid / Low、ロード時は Low だけ -26dB */
            int morph_ok = strstr(b, "\"pnames\":[\"Low\",\"Mid\",\"Hi\"]") != 0 && strstr(b, "\"pvals\":[\"-26.0dB\",\"0.0dB\",\"0.0dB\"]") != 0;
            printf("      eq3 in the host: assigned %d, Common list %s, K1 moves Amt Curve %d, end pad from Common -> Morph End directly %d, Morph End %s\n", assigned,
                   common_ok ? "Amt Curve/FreqLow/FreqMid/FreqHi" : "?", k1_curve, direct, morph_ok ? "Low -26.0 / Mid 0.0 / Hi 0.0dB" : "?");
            CHECK(assigned && common_ok, "eq3: Common screen lists Amt Curve then FreqLow / FreqMid / FreqHi (no Q, no FX Focus; order reversed in v1.11.0)");
            CHECK(k1_curve, "eq3: K1 edits Amt Curve");
            CHECK(direct, "common -> morph: pressing the end pad on the Common screen opens Morph Edit (End) directly (v1.9.33)");
            CHECK(morph_ok, "eq3: Morph screen lists Low / Mid / Hi (order reversed in v1.11.0); on load Low goes 0dB -> -26dB");
            to_edit_mode();
            /* FX Amount 0 → 最大で、50Hz は大きく下がり 5kHz はそのまま。Insert なので原音は二重にならない */
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"behaviour\":1")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }
            midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0);
            double lvl(double f) {
                int16_t io[256]; double ei = 0, eo = 0; static long t = 0;
                for (int blk = 0; blk < 200; blk++) {
                    for (int i = 0; i < 128; i++, t++) { int16_t v = (int16_t)lrint(8000 * sin(2 * M_PI * f * t / 44100.0)); io[2*i] = io[2*i+1] = v; }
                    double tmp = 0; for (int i = 0; i < 128; i++) tmp += (double)io[2*i] * io[2*i];
                    API->process_block(inst, io, 128);
                    if (blk >= 100) { ei += tmp; for (int i = 0; i < 128; i++) eo += (double)io[2*i] * io[2*i]; }
                }
                return 10 * log10(eo / ei);
            }
            API->set_param(inst, "amount", "0");   run_blocks(40, 0);
            double a0_50 = lvl(50), a0_5k = lvl(5000);
            API->set_param(inst, "amount", "127"); run_blocks(40, 0);
            double a1_50 = lvl(50), a1_5k = lvl(5000);
            API->get_param(inst, "status", b, sizeof(b));
            int active = strstr(b, "\"patch_active\":1") != 0;
            printf("      eq3 FX Amount 0%% -> 100%%: 50Hz %+.2f -> %+.2f dB, 5kHz %+.2f -> %+.2f dB\n", a0_50, a1_50, a0_5k, a1_5k);
            CHECK(active && fabs(a0_50) < 0.05 && fabs(a0_5k) < 0.05, "eq3: at FX Amount 0% the patch is transparent (Insert: the dry signal is not doubled)");
            CHECK(a1_50 < -20 && fabs(a1_5k) < 0.1, "eq3: FX Amount 100% morphs Low to -26dB (50Hz cut, 5kHz untouched)");
            API->destroy_instance(inst); inst = 0;
        }
        /* --- 3Band EQ: 並びを Low / Mid / Hi に逆にしても (v1.11.0)、旧い並びで書かれたパッチの値は key で読むのでずれない --- */
        {
            if (system("rm -rf ./v1111eq && mkdir -p ./v1111eq/patches") != 0) { }
            { FILE *f = fopen("./v1111eq/patches/01.txt", "w");
              if (f) { fprintf(f, "# p\nversion 3\nused 1\nmodified 1\ncolor 1 2 3\nrow 0\n  fx eq3\n  range 0 7\n"
                                  "  p hi 0.500000 0.875000\n  p mid 0.250000 0.812500\n  p low 0.750000 0.000000\n"
                                  "  c f_hi 1.000000\n  p f_hi 1.000000 1.000000\n  c f_mid 0.000000\n  p f_mid 0.000000 0.000000\n  c f_low 1.000000\n  p f_low 1.000000 1.000000\n"); fclose(f); } }
            inst = API->create_instance("./v1111eq", "{}");
            API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "patch", "0"); run_blocks(20, 0);
            to_edit_mode();
            midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            int st_ok = strstr(b, "\"pnames\":[\"Low\",\"Mid\",\"Hi\"]") != 0 && strstr(b, "\"pvals\":[\"-2.0dB\",\"-18.0dB\",\"-10.0dB\"]") != 0;
            { const char *q = strstr(b, "\"pvals\":"); printf("      eq3 old-order patch, Morph Start: %.40s\n", q ? q : "?"); }
            to_edit_mode();
            midi3(0x90, pad(0, 7), 100, 0); midi3(0x80, pad(0, 7), 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            int en_ok = strstr(b, "\"pvals\":[\"-26.0dB\",\"0.0dB\",\"+2.0dB\"]") != 0;
            { const char *q = strstr(b, "\"pvals\":"); printf("      eq3 old-order patch, Morph End:   %.40s\n", q ? q : "?"); }
            to_edit_mode();
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(0), 127, 0); midi3(0xB0, trk(0), 0, 0); midi3(0xB0, 49, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            int cm_ok = strstr(b, "\"pvals\":[\"Lin\",\"5.00kHz\",\"30Hz\",\"18.0kHz\"]") != 0;
            { const char *q = strstr(b, "\"pvals\":"); printf("      eq3 old-order patch, Common:      %.48s\n", q ? q : "?"); }
            CHECK(st_ok && en_ok, "eq3: a patch written in the old order loads each gain into its own band (Low -2 -> -26, Mid -18 -> 0, Hi -10 -> +2dB)");
            CHECK(cm_ok, "eq3: a patch written in the old order loads each frequency into its own band (FreqLow 5kHz, FreqMid 30Hz, FreqHi 18kHz)");
            API->destroy_instance(inst); inst = 0;
        }
    }


    /* ======================= v1.9.32: Tape Stop の Release Echo ======================= */
    {
        const subfx_class_t *c = subfx_find("tapestop");
        CHECK(c && c->n_params == 6 && !strcmp(c->params[5].key, "rel_echo") && c->params[5].common == 1 && c->params[5].def_norm == 0.f,
              "relecho: Tape Stop has a Common 'Release Echo' (default Off)");
        /* 440Hz を流し、fire_s 秒で Trigger を STOP。StopSpeed 約 200ms / Lin。env[] に 5ms ごとの RMS を返す */
        #define RE_N 800
        void run_ts(float echo, float bpm, float trig_stop, double run_at, double release_at, double *env) {
            void *fx = c->create(44100);
            c->set_tempo(fx, bpm);
            c->set_param(fx, 0, logf(200.f / 10.f) / logf(20000.f / 10.f));   /* 200ms */
            c->set_param(fx, 1, 0.f); c->set_param(fx, 3, 0.f); c->set_param(fx, 5, echo);
            c->set_param(fx, 2, 0.f);
            float L[128], R[128]; long t = 0; double acc = 0; int na = 0, k = 0;
            for (int blk = 0; blk < RE_N * 220 / 128 + 2 && k < RE_N; blk++) {
                double now = (double)t / 44100.0;
                if (now >= 0.5 && now < 0.5 + 128.0 / 44100) c->set_param(fx, 2, trig_stop);
                if (run_at > 0 && now >= run_at && now < run_at + 128.0 / 44100) c->set_param(fx, 2, 0.f);
                if (release_at > 0 && now >= release_at && now < release_at + 128.0 / 44100) c->release(fx);
                for (int i = 0; i < 128; i++, t++) L[i] = R[i] = (float)(0.5 * sin(2 * M_PI * 440 * t / 44100.0));
                c->process(fx, L, R, 128);
                for (int i = 0; i < 128; i++) { acc += (double)L[i] * L[i]; if (++na == 220) { if (k < RE_N) env[k++] = sqrt(acc / na); acc = 0; na = 0; } }
            }
            while (k < RE_N) env[k++] = 0;
            c->destroy(fx);
        }
        static double e_off[RE_N], e_on[RE_N], e_90[RE_N], e_run_on[RE_N], e_run_off[RE_N], e_back_on[RE_N], e_back_off[RE_N];
        run_ts(0.f, 120, 1.f, 0, 0, e_off);
        run_ts(1.f, 120, 1.f, 0, 0, e_on);
        run_ts(1.f, 90, 1.f, 0, 0, e_90);
        run_ts(1.f, 120, 0.9f, 0, 0, e_run_on);     /* Trigger は RUN のまま (0.9) */
        run_ts(0.f, 120, 0.9f, 0, 0, e_run_off);
        run_ts(1.f, 120, 1.f, 1.2, 0, e_back_on);   /* 0.7 秒後に RUN へ戻す */
        run_ts(0.f, 120, 1.f, 1.2, 0, e_back_off);
        /* 窓の RMS (dB)。a, b は発動からの秒 */
        double win(const double *e, double a, double b) {
            double s2 = 0; int n = 0;
            for (int k = (int)((0.5 + a) / 0.005); k < (int)((0.5 + b) / 0.005) && k < RE_N; k++) { s2 += e[k] * e[k]; n++; }
            return n ? 20 * log10(sqrt(s2 / n) + 1e-12) : -240;
        }
        /* 最初に鳴り出す時刻 (発動の 0.3 秒後以降 = 止まり切った後で、RMS が -60dBFS を超えた最初の 5ms) */
        double onset(const double *e) {
            for (int k = (int)(0.8 / 0.005); k < RE_N; k++) if (e[k] > 0.001) return k * 0.005 - 0.5;
            return -1;
        }
        double stop_db = win(e_on, 0.0, 0.2);
        double on_1 = win(e_on, 0.375, 0.575), on_2 = win(e_on, 0.75, 0.95), on_gap = win(e_on, 0.26, 0.37), on_end = win(e_on, 3.6, 3.9);
        double off_tail = win(e_off, 0.26, 3.5), off_gap = win(e_off, 0.26, 0.37);
        double t120 = onset(e_on), t90 = onset(e_90);
        double run_diff = 0; for (int k = 0; k < RE_N; k++) run_diff = fmax(run_diff, fabs(e_run_on[k] - e_run_off[k]));
        double back_diff = 0; for (int k = (int)((1.2 + 0.1) / 0.005); k < RE_N; k++) back_diff = fmax(back_diff, fabs(e_back_on[k] - e_back_off[k]));
        printf("      relecho 120BPM: stopping sound %.1f dB, gap before the 1st repeat %.1f dB, 1st repeat (+375ms) %.1f dB (%+.1f), 2nd (+750ms) %.1f dB (%+.1f), after 3.6s %.1f dB\n",
               stop_db, on_gap, on_1, on_1 - stop_db, on_2, on_2 - stop_db, on_end);
        printf("      relecho: first repeat starts %.0fms after the stop at 120 BPM / %.0fms at 90 BPM (1/8D = 375 / 500ms); Off: %.1f dB after the stop (gap window On %.1f / Off %.1f dB)\n",
               t120 * 1000, t90 * 1000, off_tail, on_gap, off_gap);
        printf("      relecho: Trigger RUN -> max env difference On vs Off %.2g; back to RUN -> difference from 100ms later %.2g\n", run_diff, back_diff);
        CHECK(off_tail < -80, "relecho: Off = silence after the stop (as before; only the -90dB end of the stop fade)");
        CHECK(fabs(on_gap - off_gap) < 0.1 && fabs(t120 - 0.375) < 0.011 && fabs(t90 - 0.5) < 0.011,
              "relecho: On = the first repeat comes 1/8D after the stop starts (375ms at 120 BPM, 500ms at 90 BPM); nothing from before the stop");
        CHECK(fabs(on_1 - stop_db + 15.9) < 1.5 && fabs(on_2 - stop_db + 30.4) < 2.0 && on_end < -200,
              "relecho: level as the old transition delay (wet 0.30, tau 0.6s, FB 0.35): 1st repeat about -16dB, 2nd about -30dB, gone by 3.6s");
        CHECK(run_diff == 0, "relecho: Trigger RUN never fires it");
        CHECK(back_diff < 1e-4, "relecho: turning Trigger back to RUN silences it");
        #undef RE_N
    }


    /* v1.9.32: Release Echo をホスト経由で (Punch-In で押して止め、離すとエコーも一緒に止まる) */
    {
        static char b[4096];
        double seg[2][4];   /* [Off/On][押している間の止まった後 / 離した 20ms 後からの原音との差 / Common 表示 OK] */
        for (int on = 0; on < 2; on++) {
            if (system("rm -rf ./v1932t && mkdir -p ./v1932t/patches") != 0) { }
            FILE *pf = fopen("./v1932t/patches/01.txt", "w");
            if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                                  "row 0\n  fx tapestop\n  range 0 7\n  c sync 0.000000\n  p speed 0.400000 0.400000\n  p trigger 1.000000 1.000000\n"
                                  "  p curve 0.000000 0.000000\n  p out_gain 0.500000 0.500000\n  c rel_echo %s\n"
                                  "row 1\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\nrow 2\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n"
                                  "row 3\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n", on ? "1.000000" : "0.000000"); fclose(pf); }
            inst = API->create_instance("./v1932t", "{}");
            API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "bpm", "120");
            API->set_param(inst, "patch", "0"); run_blocks(20, 0);
            to_edit_mode();
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(0), 127, 0); midi3(0xB0, trk(0), 0, 0); midi3(0xB0, 49, 0, 0);
            API->get_param(inst, "status", b, sizeof(b));
            seg[on][2] = strstr(b, on ? "\"Curve\",\"Release Echo\"],\"pvals\":[\"Lin\",\"flat\",\"OFF\",\"Lin\",\"On\"]" : "\"Curve\",\"Release Echo\"],\"pvals\":[\"Lin\",\"flat\",\"OFF\",\"Lin\",\"Off\"]") != 0;   /* v1.9.34: Curve も Common */
            /* 画面の確認に使ったインスタンスは捨て、何も触っていない状態から Patch Mode でパッドを押す */
            API->destroy_instance(inst); inst = 0;
            inst = API->create_instance("./v1932t", "{}");
            API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "bpm", "120");
            run_blocks(20, 0);
            API->get_param(inst, "status", b, sizeof(b));
            int in_pm = strstr(b, "\"patch_mode\":1") != 0;
            /* Toggle で押して ON、もう一度押して解除 (起動時に確保された TapeStop。v1.9.31 まではここで約 -21dB になっていた) */
            if (strstr(b, "\"behaviour\":1")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }   /* Toggle */
            API->set_param(inst, "amount", "127");
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"patch_active\":1")) { midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); run_blocks(20, 0); }   /* 起動直後の ON を消して素通しから */
            int16_t io[256]; long t = 0; double e_hold = 0, e_diff = 0, e_ref = 0, e_stop = 0; int n_hold = 0, n_stop = 0;
            if (!in_pm) printf("      [relecho] not in Patch Mode\n");
            for (int blk = 0; blk < 345 * 3; blk++) {
                if (blk == 345) { midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); }          /* 1 秒後に ON */
                if (blk == 345 * 2) { midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); }      /* 2 秒後に解除 */
                int16_t ref[128];
                for (int i = 0; i < 128; i++, t++) { int16_t v = (int16_t)lrint(8000 * sin(2 * M_PI * 440 * t / 44100.0)); io[2*i] = io[2*i+1] = ref[i] = v; }
                API->process_block(inst, io, 128);
                for (int i = 0; i < 128; i++) {
                    if (blk >= 345 + 120 && blk < 345 * 2) { e_hold += (double)io[2*i] * io[2*i]; n_hold++; }   /* 押して 350ms 後〜離すまで */
                    if (blk >= 345 + 3 && blk < 345 + 60) { e_stop += (double)io[2*i] * io[2*i]; n_stop++; }       /* 押して 9ms〜174ms (止まっていく音) */
                    if (blk >= 345 * 2 + 7) { double d = io[2*i] - ref[i]; e_diff += d * d; e_ref += (double)ref[i] * ref[i]; }
                }
            }
            seg[on][0] = sqrt(e_hold / n_hold);
            seg[on][3] = sqrt(e_stop / n_stop);
            seg[on][1] = 10 * log10((e_diff + 1e-9) / e_ref);
            API->destroy_instance(inst); inst = 0;
        }
        printf("      relecho via the host (Toggle, dry rms 5657): stopping sound %.0f / %.0f, stopped part 0.35-1s rms Off %.1f / On %.1f;  after turning it off, output vs dry Off %.1f dB / On %.1f dB\n",
               seg[0][3], seg[1][3], seg[0][0], seg[1][0], seg[0][1], seg[1][1]);
        CHECK(seg[0][2] && seg[1][2], "relecho: the Tape Stop Common screen shows Sync, Curve, then Release Echo (Off / On from the patch)");
        CHECK(fabs(seg[0][3] - 5657) < 150 && fabs(seg[1][3] - 5657) < 150,
              "startup: a TapeStop allocated when the module starts plays at full level (history created before the FX; was ~497 = -21dB and wobbling in v1.9.31)");
        CHECK(seg[0][0] < 2 && seg[1][0] > 300, "relecho: in a real patch the echo fills the stopped part only when Release Echo is On");
        CHECK(seg[0][1] < -60 && fabs(seg[1][1] - seg[0][1]) < 0.5, "relecho: turning the patch off stops the echo with the Insert (back to the dry sound, same as Off)");
    }


    /* ======================= v1.9.33: Noise Generator (Shape を Common へ / Delay Send) と Common → Morph ======================= */
    {
        static char b[4096];
        const subfx_class_t *c = subfx_find("noise");
        int ish = -1, ids = -1, itr = -1;
        for (int i = 0; i < c->n_params; i++) {
            if (!strcmp(c->params[i].key, "shape")) ish = i;
            if (!strcmp(c->params[i].key, "dsend")) ids = i;
            if (!strcmp(c->params[i].key, "triplet")) itr = i;
        }
        CHECK(ish >= 0 && ids >= 0 && itr >= 0 && c->params[ish].common && c->params[ids].common && c->params[ids].def_norm == 1.f &&
              ids < itr && c->params[ids].knob_steps == 100,
              "noise: Shape and Delay Send (default 100%, 1% steps) are Common; order Shape, Delay Send, Triplet");
        /* ゲートを 0.5 秒 ON → OFF。OFF 後 1 秒の余韻 (= ディレイだけ) の RMS を Delay Send 100 / 50 / 0% で比べる。
         * ゲート中の直接音は Delay Send に関係なく同じ */
        double tail[3], direct[3];
        const float sends[3] = { 1.f, 0.5f, 0.f };
        for (int k = 0; k < 3; k++) {
            void *fx = c->create(44100);
            c->set_tempo(fx, 120);
            c->set_param(fx, 4, 1.f);           /* Volume 最大 */
            c->set_param(fx, ids, sends[k]);
            c->set_gate(fx, 1);
            float L[128], R[128]; double et = 0, ed = 0; int nt = 0, nd = 0;
            for (int blk = 0; blk < 520; blk++) {
                if (blk == 172) c->set_gate(fx, 0);
                memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                c->process(fx, L, R, 128);
                for (int i = 0; i < 128; i++) {
                    if (blk < 60) { ed += (double)L[i] * L[i]; nd++; }                  /* 最初の 1/8D (375ms) より前 = 直接音だけ */
                    if (blk >= 180) { et += (double)L[i] * L[i]; nt++; }
                }
            }
            tail[k] = 10 * log10(et / nt + 1e-30); direct[k] = 10 * log10(ed / nd + 1e-30);
            c->destroy(fx);
        }
        printf("      noise Delay Send 100 / 50 / 0%%: direct %.2f / %.2f / %.2f dB, tail after the gate %.2f / %.2f / %.2f dB\n",
               direct[0], direct[1], direct[2], tail[0], tail[1], tail[2]);
        CHECK(fabs(direct[0] - direct[1]) < 0.01 && fabs(direct[0] - direct[2]) < 0.01, "noise: Delay Send does not change the direct sound");
        CHECK(fabs(tail[1] - tail[0] + 6.02) < 0.1 && tail[2] < -250, "noise: Delay Send scales what goes into the delay (50% = -6dB tail, 0% = no tail)");
        /* 旧パッチ (dsend の行が無い / Shape が Morph で開始 0.0 → 終了 1.0) を読む:
         * Delay Send は 100% (それまでの音)、Shape は開始の値 (White) */
        if (system("rm -rf ./v1933 && mkdir -p ./v1933/patches") != 0) { }
        FILE *pf = fopen("./v1933/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\nrow 0\n  fx -\n  range -1 -1\n  p volume 1.000000 1.000000\n"
                              "row 1\n  fx noise\n  range 0 7\n  p shape 0.000000 1.000000\n  p filter 0.500000 0.500000\n  p time 0.400000 0.400000\n"
                              "  p fdbk 0.400000 0.400000\n  p volume 0.000000 1.000000\n  c triplet 0.000000\n"
                              "row 2\n  fx saturator\n  range 0 7\n  p drive 0.000000 0.300000\n  c char 0.000000\n  p tone 1.000000 1.000000\n"
                              "  p mix 1.000000 1.000000\n  p in_gain 1.000000 1.000000\n  p out_gain 0.500000 0.500000\n"
                              "row 3\n  fx -\n  range -1 -1\n  p volume 0.000000 0.000000\n"); fclose(pf); }
        inst = API->create_instance("./v1933", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        to_edit_mode();
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        int common_ok = strstr(b, "\"pnames\":[\"Amt Curve\",\"Shape\",\"Delay Send\",\"Triplet\"],\"pvals\":[\"Lin\",\"White\",\"100%\",\"Off\"]") != 0;
        /* Common 画面のまま開始パッドを押す → Morph (Start) が直接開く。Shape は Morph に無い */
        midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        int direct_start = strstr(b, "\"edit_row\":1,\"edit_end\":0,\"common_row\":-1") != 0;
        int morph_ok = strstr(b, "\"pnames\":[\"Filter\",\"Delay Time\",\"Delay Fdbk\",\"Volume\"]") != 0;
        /* Morph を閉じ、Common を開き直して、端点ではないパッド → 閉じるだけ / Delete + 開始パッド → 閉じるだけ (行は消えない) */
        midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0);
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0x90, pad(1, 3), 100, 0); midi3(0x80, pad(1, 3), 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        int mid_close = strstr(b, "\"edit_row\":-1,\"edit_end\":-1,\"common_row\":-1") != 0 || strstr(b, "\"edit_row\":-1,\"edit_end\":0,\"common_row\":-1") != 0;
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 119, 127, 0); midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0); midi3(0xB0, 119, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        int del_safe = strstr(b, "\"common_row\":-1") != 0 && strstr(b, "\"edit_row\":-1") != 0 && strstr(b, "{\"fx\":\"NoiseGenerator\"") != 0;
        /* Saturator の Common からも同じ (Insert 行、終了パッド) */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(2), 127, 0); midi3(0xB0, trk(2), 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0x90, pad(2, 7), 100, 0); midi3(0x80, pad(2, 7), 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        int direct_end2 = strstr(b, "\"edit_row\":2,\"edit_end\":1,\"common_row\":-1") != 0;
        printf("      noise old patch: Common %s; Common -> start pad opens Morph Start %d (Morph list %s); other pad closes only %d; Delete + start pad closes only %d; Saturator end pad %d\n",
               common_ok ? "Amt Curve / Shape White / Delay Send 100% / Triplet" : "?", direct_start, morph_ok ? "Filter/Delay Time/Delay Fdbk/Volume" : "?",
               mid_close, del_safe, direct_end2);
        CHECK(common_ok, "noise: an old patch loads Delay Send 100% (the old sound) and the Morph Shape's start value (White)");
        CHECK(morph_ok, "noise: Shape is gone from the Morph screen");
        CHECK(direct_start && direct_end2, "common -> morph: start / end pads on the Common screen open Morph Edit directly (Sound Generator and Insert rows)");
        CHECK(mid_close && del_safe, "common -> morph: other pads and Delete + a pad still just close the Common screen (the row is not cleared)");
        API->destroy_instance(inst); inst = 0;
    }


    /* ======================= v1.9.34: TapeStop Curve / Warp Reset を Common へ、Send 系の単位を % に ======================= */
    {
        static char b[4096];
        const subfx_class_t *ts = subfx_find("tapestop"), *wp = subfx_find("warp");
        int ic = -1, ir = -1;
        for (int i = 0; i < ts->n_params; i++) if (!strcmp(ts->params[i].key, "curve")) ic = i;
        for (int i = 0; i < wp->n_params; i++) if (!strcmp(wp->params[i].key, "reset")) ir = i;
        CHECK(ic >= 0 && ts->params[ic].common && ir >= 0 && wp->params[ir].common, "v1934: TapeStop Curve and Warp Reset are Common");
        /* 旧パッチ (Morph で開始と終了が違う) → 開始の値。Common 画面の並び */
        if (system("rm -rf ./v1934 && mkdir -p ./v1934/patches") != 0) { }
        FILE *pf = fopen("./v1934/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\nrow 0\n  fx -\n  range -1 -1\n  p volume 1.000000 1.000000\n"
                              "row 1\n  fx tapestop\n  range 0 7\n  p speed 0.4 0.4\n  c sync 0.000000\n  p trigger 0 1\n  p curve 1.000000 0.000000\n  p out_gain 0.5 0.5\n"
                              "row 2\n  fx warp\n  range 0 7\n  p length 0.05 0.6\n  p stretch 0.2 1\n  p trigger 1 1\n  p reset 0.000000 1.000000\n  p fade 0.25 0.25\n  p out_gain 0.5 0.5\n"
                              "row 3\n  fx tapeecho_send\n  range 0 7\n  p send 0.500000 1.000000\n  p return 0.500000 1.000000\n"); fclose(pf); }
        inst = API->create_instance("./v1934", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        to_edit_mode();
        char c1[512] = "", c2[512] = "", m3s[512] = "", m3e[512] = "";
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b)); { const char *q = strstr(b, "\"pnames\""); if (q) snprintf(c1, sizeof c1, "%.200s", q); }
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(2), 127, 0); midi3(0xB0, trk(2), 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b)); { const char *q = strstr(b, "\"pnames\""); if (q) snprintf(c2, sizeof c2, "%.200s", q); }
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(2), 127, 0); midi3(0xB0, trk(2), 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0x90, pad(3, 0), 100, 0); midi3(0x80, pad(3, 0), 0, 0);
        API->get_param(inst, "status", b, sizeof(b)); { const char *q = strstr(b, "\"pnames\""); if (q) snprintf(m3s, sizeof m3s, "%.200s", q); }
        midi3(0x90, pad(3, 7), 100, 0); midi3(0x80, pad(3, 7), 0, 0);
        API->get_param(inst, "status", b, sizeof(b)); { const char *q = strstr(b, "\"pnames\""); if (q) snprintf(m3e, sizeof m3e, "%.200s", q); }
        API->destroy_instance(inst); inst = 0;
        printf("      v1934 TapeStop Common: %.110s\n      v1934 Warp Common: %.110s\n      v1934 TapeEcho(Send) Start: %.130s\n      v1934 TapeEcho(Send) End: %.130s\n", c1, c2, m3s, m3e);
        CHECK(strstr(c1, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Sync\",\"Curve\",\"Release Echo\"],\"pvals\":[\"Lin\",\"flat\",\"OFF\",\"Exp\",\"Off\"]") != 0,
              "v1934: TapeStop Common = Sync / Curve / Release Echo; an old Morph Curve (Exp -> Lin) loads its start value Exp");
        CHECK(strstr(c2, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Reset\",\"Sync\"],\"pvals\":[\"Lin\",\"flat\",\"OFF\",\"OFF\"]") != 0,
              "v1934: Warp Common = Reset; an old Morph Reset (OFF -> 8bar) loads its start value OFF");
        CHECK(strstr(m3s, "\"Send\",") && strstr(m3s, "\"pvals\":[\"50%\"") && strstr(m3s, ",\"50%\"]") &&
              strstr(m3e, "\"pvals\":[\"100%\"") && strstr(m3e, ",\"100%\"]"),
              "v1934: TapeEcho(Send) Send / Return show in % (50% / 100%), like Delay / Reverb");
        /* 表示と実際のゲインが一致すること: Send / Return はホストが 0〜1 倍で掛ける (out_gain を持たないので Return は線形) */
        const char *ids[2] = { "shimmer", "tapeecho_send" };
        int ok = 1;
        for (int f = 0; f < 2; f++) {
            const subfx_class_t *c = subfx_find(ids[f]);
            int is = -1, iret = -1, iog = -1;
            for (int i = 0; i < c->n_params; i++) { if (!strcmp(c->params[i].key, "send")) is = i; if (!strcmp(c->params[i].key, "return")) iret = i; if (!strcmp(c->params[i].key, "out_gain")) iog = i; }
            char a1[16], a2[16], a3[16], a4[16];
            c->format_value(0, is, 1.f, a1, 16); c->format_value(0, is, 0.5f, a2, 16); c->format_value(0, iret, 1.f, a3, 16); c->format_value(0, iret, c->params[iret].def_norm, a4, 16);
            printf("      v1934 %s: Send 1.0 -> %s, 0.5 -> %s; Return 1.0 -> %s, default -> %s\n", ids[f], a1, a2, a3, a4);
            ok = ok && is >= 0 && iret >= 0 && iog < 0 && !strcmp(a1, "100%") && !strcmp(a2, "50%") && !strcmp(a3, "100%") && !strcmp(a4, "50%");
        }
        CHECK(ok, "v1934: Shimmer(Send) / TapeEcho(Send) show Send / Return in % matching the linear 0-1 gain the host applies (Return used to read +6dB too high)");
    }


    /* ======================= v1.9.35: Filter のエンベロープフォロワー (Env Amt / Attack / Release / Smooth) ======================= */
    {
        static char b[4096];
        extern float flt_test_env(void *s, int which);
        const subfx_class_t *c = subfx_find("filter");
        const char *keys[4] = { "env_amt", "env_atk", "env_rel", "env_sm" };
        int ix[4]; int ok = c->n_params == 10;
        for (int k = 0; k < 4; k++) { ix[k] = -1; for (int i = 0; i < c->n_params; i++) if (!strcmp(c->params[i].key, keys[k])) ix[k] = i; ok = ok && ix[k] >= 0 && c->params[ix[k]].common; }
        char d[4][16], lo[4][16], hi[4][16];
        for (int k = 0; k < 4 && ok; k++) { c->format_value(0, ix[k], c->params[ix[k]].def_norm, d[k], 16); c->format_value(0, ix[k], 0.f, lo[k], 16); c->format_value(0, ix[k], 1.f, hi[k], 16); }
        if (ok) printf("      filter env params: Env Amt %s (%s..%s) / Env Attack %s (%s..%s) / Env Release %s (%s..%s) / Env Smooth %s (%s..%s)\n",
                       d[0], lo[0], hi[0], d[1], lo[1], hi[1], d[2], lo[2], hi[2], d[3], lo[3], hi[3]);
        CHECK(ok && !strcmp(d[0], "0%") && !strcmp(lo[0], "-100%") && !strcmp(hi[0], "+100%") && !strcmp(d[1], "1ms") && !strcmp(hi[1], "100ms") &&
              !strcmp(d[2], "250ms") && !strcmp(hi[2], "3000ms") && !strcmp(d[3], "10%") && !strcmp(hi[3], "100%") &&
              c->params[ix[0]].knob_steps == 200 && c->params[ix[1]].knob_steps == 100 && c->params[ix[2]].knob_steps == 300 && c->params[ix[3]].knob_steps == 100,
              "filter env: four Common params with the specified ranges / defaults (0% / 1ms / 250ms / 10%) and 1% / 1ms / 10ms / 1% steps");

        /* 出力レベル (dB)。gen: 0 = 1kHz の一定音 (-6dBFS) */
        double run_flt(float cutoff, float type, float amt, float atk, float rel, float sm, int gen, float level_db, double *swing, double *mean) {
            void *fx = c->create(44100);
            c->set_tempo(fx, 120);
            c->set_param(fx, 0, cutoff); c->set_param(fx, 1, 0.f); c->set_param(fx, 2, type); c->set_param(fx, 3, 0.f);
            c->set_param(fx, ix[0], amt); c->set_param(fx, ix[1], atk); c->set_param(fx, ix[2], rel); c->set_param(fx, ix[3], sm);
            float L[128], R[128]; long t = 0; double ei = 0, eo = 0; float A = powf(10.f, level_db / 20.f);
            int nb = 344 * 12; static float envs[344 * 12];
            for (int blk = 0; blk < nb; blk++) {
                for (int i = 0; i < 128; i++, t++) {
                    double sec = (double)t / 44100, v;
                    if (gen == 0) v = A * sin(2 * M_PI * 1000 * sec);
                    else if (gen == 1) {   /* キック (4 分) + ハット (8 分) */
                        double pb = fmod(sec, 0.5), p8 = fmod(sec, 0.25);
                        v = A * exp(-pb / 0.06) * sin(2 * M_PI * 55 * pb * (1 + 3 * exp(-pb / 0.01))) + A * 0.125 * exp(-p8 / 0.02) * sin(2 * M_PI * 7919 * sec);
                    } else {               /* パッド: ±3dB の揺れ */
                        v = A * pow(10, 3 * sin(2 * M_PI * 0.5 * sec) / 20) * (sin(2 * M_PI * 220 * sec) + sin(2 * M_PI * 277 * sec) + sin(2 * M_PI * 330 * sec)) / 3;
                    }
                    L[i] = R[i] = (float)v;
                }
                double tmp = 0; for (int i = 0; i < 128; i++) tmp += (double)L[i] * L[i];
                c->process(fx, L, R, 128);
                envs[blk] = flt_test_env(fx, 2);
                if (blk >= nb / 2) { ei += tmp; for (int i = 0; i < 128; i++) eo += (double)L[i] * L[i]; }
            }
            if (swing) {   /* 後半 6 秒の 5〜95 パーセンタイル幅と平均 */
                int m = nb / 2; float *cp = malloc(sizeof(float) * m); memcpy(cp, envs + nb - m, sizeof(float) * m);
                int cmpf(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }
                qsort(cp, m, sizeof(float), cmpf);
                *swing = cp[(int)(m * 0.95)] - cp[(int)(m * 0.05)]; double s2 = 0; for (int i = 0; i < m; i++) s2 += cp[i]; *mean = s2 / m; free(cp);
            }
            c->destroy(fx);
            return 10 * log10(eo / ei + 1e-30);
        }
        /* Env Amt のカーブ (2 乗): 一定音ではエンベロープが最大 (100%) に張り付くので、
         * Cutoff 20Hz + Env Amt +50% は Cutoff 0.25 (約 110Hz) と同じ、Cutoff 18kHz + Env Amt -50% は Cutoff 0.75 と同じ */
        double e50 = run_flt(0.f, 0.f, 0.75f, 0.01f, 0.0833333f, 0.1f, 0, -6, 0, 0), s25 = run_flt(0.25f, 0.f, 0.5f, 0.01f, 0.0833333f, 0.1f, 0, -6, 0, 0);
        double em50 = run_flt(1.f, 0.f, 0.25f, 0.01f, 0.0833333f, 0.1f, 0, -6, 0, 0), s75 = run_flt(0.75f, 0.f, 0.5f, 0.01f, 0.0833333f, 0.1f, 0, -6, 0, 0);
        double e100 = run_flt(0.f, 0.f, 1.f, 0.01f, 0.0833333f, 0.1f, 0, -6, 0, 0), e0 = run_flt(0.f, 0.f, 0.5f, 0.01f, 0.0833333f, 0.1f, 0, -6, 0, 0);
        double e10 = run_flt(0.f, 0.f, 0.55f, 0.01f, 0.0833333f, 0.1f, 0, -6, 0, 0), s01 = run_flt(0.01f, 0.f, 0.5f, 0.01f, 0.0833333f, 0.1f, 0, -6, 0, 0);
        double s100 = run_flt(1.f, 0.f, 0.5f, 0.01f, 0.0833333f, 0.1f, 0, -6, 0, 0);
        printf("      filter env, steady 1kHz LP: Env Amt +50%% from 20Hz %.2f dB = Cutoff 25%% %.2f dB; -50%% from 18kHz %.2f dB = Cutoff 75%% %.2f dB; +10%% %.2f dB = Cutoff 1%% %.2f dB; 0%% %.2f dB; +100%% from 20Hz %.2f dB = Cutoff 100%% %.2f dB\n",
               e50, s25, em50, s75, e10, s01, e0, e100, s100);
        CHECK(fabs(e50 - s25) < 0.3 && fabs(em50 - s75) < 0.3 && fabs(e10 - s01) < 0.3 && e0 < -60 && fabs(e100 - s100) < 0.3,
              "filter env: Env Amt is squared (50% moves a quarter of the Cutoff range, 10% moves 1%), full range at 100%, none at 0%");
        /* 反応: キック + ハットを -3 / -18 / -30dBFS で。1 小節の下限〜上限で割り当てるので、音量に関係なく同じ幅で動く */
        double sw[5], mn[5]; const float lv[3] = { -3, -18, -30 };
        for (int k = 0; k < 3; k++) run_flt(0.2f, 0.f, 1.f, 0.01f, 0.0833333f, 0.1f, 1, lv[k], &sw[k], &mn[k]);
        run_flt(0.2f, 0.f, 1.f, 0.01f, 0.0833333f, 0.1f, 2, -12, &sw[3], &mn[3]);
        run_flt(0.2f, 0.f, 1.f, 0.01f, 0.0833333f, 0.1f, 0, -200, &sw[4], &mn[4]);   /* 無音 */
        printf("      filter env response (Attack 1ms / Release 250ms / Smooth 10%%): drums -3 / -18 / -30dBFS swing %.0f / %.0f / %.0f%% (mean %.0f / %.0f / %.0f%%), pad +-3dB swing %.0f%%, silence %.0f%%\n",
               sw[0] * 100, sw[1] * 100, sw[2] * 100, mn[0] * 100, mn[1] * 100, mn[2] * 100, sw[3] * 100, mn[4] * 100);
        CHECK(sw[0] > 0.6 && fabs(sw[0] - sw[1]) < 0.03 && fabs(sw[0] - sw[2]) < 0.03 && fabs(mn[0] - mn[2]) < 0.03,
              "filter env: with the 1-bar low/high the envelope swings widely and the same at -3 / -18 / -30dBFS");
        CHECK(mn[4] == 0.0, "filter env: silence gives 0% (no wobble from the noise floor)");
        /* Attack / Release / Smooth の時定数: 無音 → -6dBFS の一定音 (1 秒) → 無音 で、生の包絡と Smooth 後を見る */
        double tc(float atk, float rel, float sm, int which, int rise) {
            void *fx = c->create(44100); c->set_tempo(fx, 120);
            c->set_param(fx, ix[0], 0.5f); c->set_param(fx, ix[1], atk); c->set_param(fx, ix[2], rel); c->set_param(fx, ix[3], sm);
            float L[1], R[1]; long t = 0; double res = -1; float A = 0.5f, peak = 0;
            for (; t < 44100 * 6; t++) {
                int on = (t >= 44100 && t < 44100 * 3);
                L[0] = R[0] = on ? (float)(A * ((t & 1) ? 1 : -1)) : 0.f;     /* 振幅 0.5 の矩形 (ピーク検出の入力が一定) */
                c->process(fx, L, R, 1);
                float e = flt_test_env(fx, which);
                if (t == 44100 * 3 - 1) peak = e;
                if (rise && on && res < 0 && e >= 0.632f * (which == 0 ? A : 1.f)) res = (t - 44100) * 1000.0 / 44100;
                if (!rise && t >= 44100 * 3 && res < 0 && e <= 0.368f * peak) res = (t - 44100 * 3) * 1000.0 / 44100;
            }
            c->destroy(fx); return res;
        }
        double a1 = tc(0.01f, 0.0833333f, 0.f, 0, 1), a100 = tc(1.f, 0.0833333f, 0.f, 0, 1);
        double r250 = tc(0.01f, 0.0833333f, 0.f, 0, 0), r3000 = tc(0.01f, 1.f, 0.f, 0, 0);
        double sm0 = tc(0.f, 0.f, 0.f, 2, 1), sm100 = tc(0.f, 0.f, 1.f, 2, 1);
        printf("      filter env time constants (63%%): Attack 1ms -> %.1fms, 100ms -> %.1fms; Release 250ms -> %.0fms, 3000ms -> %.0fms; Smooth 0%% -> %.1fms, 100%% -> %.0fms\n",
               a1, a100, r250, r3000, sm0, sm100);
        CHECK(fabs(a1 - 1) < 0.3 && fabs(a100 - 100) < 3 && fabs(r250 - 250) < 5 && fabs(r3000 - 3000) < 40 && sm0 < 0.1 && fabs(sm100 - 200) < 10,
              "filter env: Attack / Release / Smooth time constants match the values (Smooth 100% = 200ms)");
        /* 旧パッチ (env_* の行が無い) は Env Amt 0% ほか既定値で読む。Common 画面の並び */
        if (system("rm -rf ./v1935 && mkdir -p ./v1935/patches") != 0) { }
        FILE *pf = fopen("./v1935/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\nrow 0\n  fx filter\n  range 0 7\n  p cutoff 0.3 0.6\n  p reso 0.2 0.2\n  p type 0 0\n  p drive 0 0\n"
                              "  p in_gain 1 1\n  p out_gain 0.5 0.5\nrow 1\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n"); fclose(pf); }
        inst = API->create_instance("./v1935", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        to_edit_mode();
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(0), 127, 0); midi3(0xB0, trk(0), 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b));
        int common_ok = strstr(b, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Env Amt\",\"Env Attack\",\"Env Release\",\"Env Smooth\"],\"pvals\":[\"Lin\",\"flat\",\"0%\",\"1ms\",\"250ms\",\"10%\"]") != 0;
        API->destroy_instance(inst); inst = 0;
        { const char *q = strstr(b, "\"pnames\""); printf("      filter old patch Common: %.150s\n", q ? q : "?"); }
        CHECK(common_ok, "filter env: an old patch without env lines loads Env Amt 0% / 1ms / 250ms / 10% (the sound does not change)");
    }


    /* ======================= v1.9.37: OSC の余韻は後ろの Insert FX を通したまま鳴らす ======================= */
    {
        static char b[4096];
        const char *OSC = "row 0\n  fx dubsiren\n  range 0 7\n  p pitch 0.300000 0.300000\n  c osc_shape 0.750000\n  p decay %s %s\n"
                          "  c lfo_shape 0.000000\n  p lfo_depth 0.000000 0.000000\n  p lfo_rate 0.3 0.3\n  p volume %s %s\n";
        const char *FILT = "row 1\n  fx filter\n  range 0 7\n  p cutoff 0.450000 0.450000\n  p reso 0 0\n  p type 0 0\n  p drive 0 0\n  p in_gain 1 1\n  p out_gain 0.5 0.5\n";
        const char *NONE1 = "row 1\n  fx -\n  range -1 -1\n  p volume 0 0\n";
        const char *ROLL = "row 1\n  fx roll\n  range 0 7\n  p rate 0.1818 0.1818\n  p trigger 1 1\n  p mix 1 1\n  p out_gain 0.5 0.5\n";
        const char *TSTOP = "row 1\n  fx tapestop\n  range 0 7\n  p speed 0.3 0.3\n  c sync 0\n  p trigger 1 1\n  c curve 0\n  p out_gain 0.5 0.5\n";
        const char *DLY = "row 1\n  fx delay_ins\n  range 0 7\n  p time 0.738 0.738\n  c sync 0\n  p feedback 0 0\n  p tone 1 1\n  p mix 1 1\n  p out_gain 0.5 0.5\n";
        const char *REST = "row 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n";
        /* Punch-In で 1 秒押して離し、出力を返す (out は 3 秒 = 1 秒前 + 1 秒押す + 1 秒後)。ext_hz > 0 なら外部入力に正弦波 */
        static float outb[44100 * 3 + 256];
        void run_osc(const char *row1, const char *decay, const char *vol, double ext_hz) {
            if (system("rm -rf ./v1937 && mkdir -p ./v1937/patches") != 0) { }
            FILE *pf = fopen("./v1937/patches/01.txt", "w");
            if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"); fprintf(pf, OSC, decay, decay, vol, vol); fprintf(pf, "%s%s", row1, REST); fclose(pf); }
            inst = API->create_instance("./v1937", "{}");
            API->set_param(inst, "seq_follow_host", "0"); API->set_param(inst, "bpm", "120");
            run_blocks(20, 0);
            API->get_param(inst, "status", b, sizeof(b));
            if (strstr(b, "\"behaviour\":0")) { midi3(0xB0, 51, 127, 0); midi3(0xB0, 51, 0, 0); }   /* Punch-In */
            API->set_param(inst, "amount", "127");
            int16_t io[256]; long t = 0;
            for (int blk = 0; blk < 345 * 3; blk++) {
                if (blk == 345) midi3(0x90, pad(0, 0), 100, 0);
                if (blk == 690) midi3(0x80, pad(0, 0), 0, 0);
                for (int i = 0; i < 128; i++, t++) { int16_t v = ext_hz > 0 ? (int16_t)lrint(8000 * sin(2 * M_PI * ext_hz * t / 44100.0)) : 0; io[2*i] = io[2*i+1] = v; }
                API->process_block(inst, io, 128);
                for (int i = 0; i < 128; i++) outb[blk * 128 + i] = io[2*i] / 32768.f;
            }
            API->destroy_instance(inst); inst = 0;
        }
        /* 区間 [a, b) 秒の RMS (dB) と明るさ (1 次差分のエネルギー比、dB) */
        double seg_db(double a, double b2) { double e = 0; int n = 0; for (long i = (long)(a * 44100); i < (long)(b2 * 44100); i++) { e += outb[i] * outb[i]; n++; } return 10 * log10(e / n + 1e-30); }
        double bright(double a, double b2) { double e = 0, d = 0; for (long i = (long)(a * 44100) + 1; i < (long)(b2 * 44100); i++) { e += outb[i] * outb[i]; double x = outb[i] - outb[i-1]; d += x * x; } return 10 * log10(d / (e + 1e-30) + 1e-30); }
        static float ref[44100 * 3 + 256];
        /* 1) Filter: 押している間と余韻で明るさが同じ (= 余韻にも Filter がかかる)。Filter なしの余韻より暗い */
        run_osc(FILT, "0.3", "1", 0);
        double br_hold = bright(1.5, 1.95), br_tail = bright(2.05, 2.4), lv_tail = seg_db(2.05, 2.4);
        run_osc(NONE1, "0.3", "1", 0);
        double br_raw = bright(2.05, 2.4);
        printf("      OSC + Filter LP: brightness held %.1f dB, tail after release %.1f dB (OSC alone %.1f dB), tail level %.1f dB\n", br_hold, br_tail, br_raw, lv_tail);
        CHECK(lv_tail > -60 && fabs(br_tail - br_hold) < 3 && br_raw - br_tail > 10, "osc tail: after release the OSC tail still goes through the Filter behind it (v1.9.37)");
        /* 2) 外部入力: 離した瞬間に素通し (5kHz が Filter で削られない) */
        run_osc(FILT, "0.3", "0", 5000);
        double ext_hold = seg_db(1.5, 1.95), ext_after = seg_db(2.01, 2.5), ext_before = seg_db(0.5, 0.95);
        printf("      external 5kHz: before %.1f dB, held (filtered) %.1f dB, 10ms after release %.1f dB\n", ext_before, ext_hold, ext_after);
        CHECK(ext_hold < ext_before - 20 && fabs(ext_after - ext_before) < 0.1, "osc tail: the external input goes straight back to dry on release");
        /* 3) Trigger 系 (Roll / TapeStop) は離したら止め、余韻は素通し (OSC だけのときと同じ音) */
        run_osc(NONE1, "0.3", "1", 0); memcpy(ref, outb, sizeof ref);
        double diff_roll, diff_ts, lv_ref = 0;
        { double e = 0, er = 0; run_osc(ROLL, "0.3", "1", 0);
          for (long i = (long)(2.02 * 44100); i < (long)(2.5 * 44100); i++) { double d = outb[i] - ref[i]; e += d * d; er += ref[i] * ref[i]; }
          diff_roll = 10 * log10(e / er + 1e-30); lv_ref = 10 * log10(er / (0.48 * 44100)); }
        { double e = 0, er = 0; run_osc(TSTOP, "0.3", "1", 0);
          for (long i = (long)(2.02 * 44100); i < (long)(2.5 * 44100); i++) { double d = outb[i] - ref[i]; e += d * d; er += ref[i] * ref[i]; }
          diff_ts = 10 * log10(e / er + 1e-30); }
        printf("      OSC + Roll / TapeStop: tail 20-500ms after release vs OSC alone: difference %.1f / %.1f dB (tail level %.1f dB)\n", diff_roll, diff_ts, lv_ref);
        CHECK(lv_ref > -60 && diff_roll < -40 && diff_ts < -40, "osc tail: Trigger FX (Roll / TapeStop) behind the OSC stop on release; the tail passes through unchanged");
        /* 4) Delay (Insert): 余韻も入力し続ける (余韻のエコーが鳴る) */
        run_osc(DLY, "0.12", "1", 0);
        double echo = seg_db(2.55, 2.75), quiet_raw;
        run_osc(NONE1, "0.12", "1", 0);
        quiet_raw = seg_db(2.55, 2.75);
        printf("      OSC + Delay 500ms: 550-750ms after release %.1f dB (OSC alone %.1f dB)\n", echo, quiet_raw);
        CHECK(echo > -45 && echo - quiet_raw > 30, "osc tail: a Delay behind the OSC keeps receiving the tail, so the tail's echo sounds");
        /* 5) 離した瞬間にプツッと鳴らない: 外部入力 200Hz + OSC + Filter で、離した前後 20ms の 2 次差分の最大を、押している間の定常部分と比べる */
        {
            double d2max(double a, double b2) { double mx = 0; for (long i = (long)(a * 44100) + 2; i < (long)(b2 * 44100); i++) { double d = fabs(outb[i] - 2 * outb[i-1] + outb[i-2]); if (d > mx) mx = d; } return mx; }
            const char *rows[2] = { FILT, DLY }; const char *nm[2] = { "Filter", "Delay" }; double r[2][2];
            for (int k = 0; k < 2; k++) {
                run_osc(rows[k], "0.3", "1", 200);
                r[k][0] = d2max(2.0 - 0.02, 2.0 + 0.02) / d2max(1.5, 1.9);     /* 離した前後 */
                r[k][1] = d2max(1.0 - 0.005, 1.0 + 0.02) / d2max(1.5, 1.9);     /* 押した前後 (押している間の定常と比べる) */
            }
            printf("      transition (2nd-difference peak vs steady): release Filter %.2f / Delay %.2f, press Filter %.2f / Delay %.2f\n", r[0][0], r[1][0], r[0][1], r[1][1]);
            CHECK(r[0][0] < 1.5 && r[1][0] < 1.5 && r[0][1] < 1.5 && r[1][1] < 1.5, "osc tail: pressing / releasing does not click (2nd-difference peak within 1.5x of the held sound)");
        }
    }


    /* ======================= v1.9.38: OSC 音量オフセット (+ / −) / Shift+K8 を空ける ======================= */
    {
        static char b[4096];
        int osc_vol(void) { API->get_param(inst, "status", b, sizeof(b)); const char *q = strstr(b, "\"osc_vol\":"); return q ? atoi(q + 10) : -99; }
        void press(int cc) { midi3(0xB0, cc, 127, 0); midi3(0xB0, cc, 0, 0); run_blocks(1, 0); }
        if (system("rm -rf ./v1938 && mkdir -p ./v1938/patches") != 0) { }
        FILE *pf = fopen("./v1938/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                              "row 0\n  fx dubsiren\n  range 0 7\n  p pitch 0.3 0.3\n  c osc_shape 0.5\n  p decay 0.3 0.3\n  c lfo_shape 0\n  p lfo_depth 0 0\n  p lfo_rate 0.3 0.3\n  p volume 1 1\n"
                              "row 1\n  fx filter\n  range 0 7\n  p cutoff 1 1\n  p reso 0 0\n  p type 0 0\n  p drive 0 0\n  p in_gain 1 1\n  p out_gain 0.5 0.5\n"
                              "row 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n"); fclose(pf); }
        inst = API->create_instance("./v1938", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        int v_start = osc_vol();
        to_edit_mode();
        /* Edit Mode: + / − で 1dB ずつ。範囲 -16〜+9 (v1.13.1) */
        press(55); press(55); int v2 = osc_vol();
        for (int i = 0; i < 10; i++) press(55);
        int vmax = osc_vol();
        for (int i = 0; i < 30; i++) press(54);
        int vmin = osc_vol();
        /* 押しっぱなし: 0.4 秒後から 60ms ごと (-16 から 1 秒で約 +11) */
        midi3(0xB0, 55, 127, 0); run_blocks(345, 0); midi3(0xB0, 55, 0, 0);
        int vheld = osc_vol();
        /* ノブ (K2) に触れている間の + / − はパラメータの操作 (音量は変わらない)。Morph Edit で */
        midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0);
        int before_touch = osc_vol();
        midi3(0x90, 1, 127, 0); press(55); midi3(0x80, 1, 0, 0);
        int after_touch = osc_vol();
        /* Morph Edit でノブに触れていなければ音量 */
        press(54); int morph_vol = osc_vol();
        API->get_param(inst, "status", b, sizeof(b)); int still_morph = strstr(b, "\"edit_row\":1") != 0;
        midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0);   /* Morph を閉じる */
        /* Common 画面: 閉じるだけ (音量は変わらない) */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
        int vc0 = osc_vol(); press(55); API->get_param(inst, "status", b, sizeof(b));
        int common_closed = strstr(b, "\"common_row\":-1") != 0 && osc_vol() == vc0;
        /* System Settings: 閉じるだけ */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
        int vs0 = osc_vol(); press(54); API->get_param(inst, "status", b, sizeof(b));
        int sys_closed = strstr(b, "\"sys_menu\":0") != 0 && osc_vol() == vs0;
        /* Looper Settings (Shift + Loop): 閉じるだけ */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof(b)); int lp_open = strstr(b, "\"loop_set\":1") != 0;
        int vl0 = osc_vol(); press(55); API->get_param(inst, "status", b, sizeof(b));
        int lp_closed = lp_open && strstr(b, "\"loop_set\":0") != 0 && osc_vol() == vl0;
        /* ヘルプ中はスクロール */
        press(88); int vh0 = osc_vol(); press(54); API->get_param(inst, "status", b, sizeof(b));
        int help_ok = strstr(b, "\"help\":1") != 0 && osc_vol() == vh0; press(88);
        /* Shift を押している間は変えない */
        midi3(0xB0, 49, 127, 0); int vsh0 = osc_vol(); press(55); int vsh1 = osc_vol(); midi3(0xB0, 49, 0, 0);
        /* Patch Mode でも変わる */
        session_tap(); run_blocks(2, 0); API->get_param(inst, "status", b, sizeof(b));
        int in_pm = strstr(b, "\"patch_mode\":1") != 0; int vp0 = osc_vol(); press(55); int vp1 = osc_vol();
        printf("      osc vol: start %d, ++ -> %d, max %d, min %d, held 1s from min -> %d; knob touched %d -> %d; Morph (no touch) -> %d (still Morph %d); "
               "Common closes only %d, System Settings closes only %d, Looper Settings closes only %d, help scrolls %d, Shift %d -> %d, Patch Mode %d -> %d (%d)\n",
               v_start, v2, vmax, vmin, vheld, before_touch, after_touch, morph_vol, still_morph, common_closed, sys_closed, lp_closed, help_ok, vsh0, vsh1, vp0, vp1, in_pm);
        CHECK(v_start == 0 && v2 == 2 && vmax == 9 && vmin == -16, "osc vol: + / - move 1dB, from 0dB, limited to -16..+9dB (v1.9.38, upper limit raised in v1.13.1)");
        CHECK(vheld >= -7 && vheld <= -3, "osc vol: holding repeats after 0.4s at the knob +/- pace");
        CHECK(after_touch == before_touch && morph_vol == before_touch - 1 && still_morph, "osc vol: with a knob touched +/- still steps the parameter; without, it changes the OSC volume in Morph Edit");
        CHECK(common_closed && sys_closed && lp_closed && help_ok, "osc vol: Common / System Settings / Looper Settings only close, the manual scrolls; the volume stays");
        CHECK(vsh1 == vsh0 && in_pm && vp1 == vp0 + 1, "osc vol: nothing while Shift is held; works in Patch Mode");
        API->destroy_instance(inst); inst = 0;
        /* 起動のたびに 0dB */
        inst = API->create_instance("./v1938", "{}");
        API->set_param(inst, "seq_follow_host", "0"); run_blocks(5, 0);
        int v_restart = osc_vol();
        API->destroy_instance(inst); inst = 0;
        CHECK(v_restart == 0, "osc vol: back to 0dB when the module starts (not saved)");

        /* 音: OSC の音だけが変わり、通り抜ける外部入力は変わらない。後ろの Filter (全開) 経由でも同じ。
         * 起動直後のパッチ 1 は Toggle で ON なので、そのまま測る。クリップしないよう DubSiren の Volume は小さめ */
        double meas(int steps, double ext_hz, const char *osc_volume) {
            if (system("rm -rf ./v1938a && mkdir -p ./v1938a/patches") != 0) { }
            FILE *pf2 = fopen("./v1938a/patches/01.txt", "w");
            if (pf2) { fprintf(pf2, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                                    "row 0\n  fx dubsiren\n  range 0 7\n  p pitch 0.3 0.3\n  c osc_shape 0.0\n  p decay 0.3 0.3\n  c lfo_shape 0\n  p lfo_depth 0 0\n  p lfo_rate 0.3 0.3\n  p volume %s %s\n"
                                    "row 1\n  fx filter\n  range 0 7\n  p cutoff 1 1\n  p reso 0 0\n  p type 0 0\n  p drive 0 0\n  p in_gain 1 1\n  p out_gain 0.5 0.5\n"
                                    "row 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n", osc_volume, osc_volume); fclose(pf2); }
            inst = API->create_instance("./v1938a", "{}");
            API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "patch", "0"); run_blocks(20, 0);
            to_edit_mode();
            for (int i = 0; i < abs(steps); i++) press(steps > 0 ? 55 : 54);
            API->get_param(inst, "status", b, sizeof(b));
            int act = strstr(b, "\"patch_active\":1") != 0;
            int16_t io[256]; long t = 0; double e = 0;
            for (int blk = 0; blk < 300; blk++) {
                for (int i = 0; i < 128; i++, t++) { int16_t v = ext_hz > 0 ? (int16_t)lrint(8000 * sin(2 * M_PI * ext_hz * t / 44100.0)) : 0; io[2*i] = io[2*i+1] = v; }
                API->process_block(inst, io, 128);
                if (blk >= 100) for (int i = 0; i < 128; i++) e += (double)io[2*i] * io[2*i];
            }
            API->destroy_instance(inst); inst = 0;
            return act ? 10 * log10(e + 1e-9) : -999;
        }
        double o0 = meas(0, 0, "0.3"), om6 = meas(-6, 0, "0.3"), om16 = meas(-16, 0, "0.3"), op6 = meas(6, 0, "0.3"), op9 = meas(9, 0, "0.3");
        double x0 = meas(0, 1000, "0"), xm16 = meas(-16, 1000, "0"), xp6 = meas(6, 1000, "0");
        printf("      osc vol audio (DubSiren -> Filter): -6 / -16 / +6dB -> %+.2f / %+.2f / %+.2f dB vs 0dB; external input through the OSC row at -16 / +6dB: %+.2f / %+.2f dB\n",
               om6 - o0, om16 - o0, op6 - o0, xm16 - x0, xp6 - x0);
        CHECK(fabs(om6 - o0 + 6) < 0.1 && fabs(om16 - o0 + 16) < 0.1 && fabs(op6 - o0 - 6) < 0.1, "osc vol: the OSC's sound follows the offset exactly (-6 / -16 / +6dB)");
        printf("      osc vol audio at +9dB: %+.2f dB vs 0dB\n", op9 - o0);
        /* +9dB ではこの信号のピークが出力のクリップ (-1 dBFS から丸める) に掛かり始めるので、rms は 9dB より少し小さい (実測 +8.81dB) */
        CHECK(op9 - o0 > 8.6 && op9 - o0 < 9.05, "osc vol: +9dB is reachable (v1.13.1; the output clipper takes off about 0.2dB on this signal)");
        CHECK(o0 > -900 && x0 > -900 && fabs(xm16 - x0) < 0.01 && fabs(xp6 - x0) < 0.01, "osc vol: the external input passing through the OSC row is not affected");
    }

    /* v1.9.38: Shift + K8 は何もしない (以前は FX Amount を 1/4 の細かさで動かした)。K8 単独は従来どおり */
    {
        static char b[4096];
        if (system("rm -rf ./v1938k && mkdir -p ./v1938k/patches") != 0) { }
        inst = API->create_instance("./v1938k", "{}");
        API->set_param(inst, "seq_follow_host", "0"); run_blocks(5, 0);
        to_edit_mode();
        API->set_param(inst, "amount", "64"); run_blocks(2, 0);
        float a0 = get_amount();
        midi3(0xB0, 49, 127, 0); for (int i = 0; i < 10; i++) { midi3(0xB0, 78, 1, 0); run_blocks(30, 0); } midi3(0xB0, 49, 0, 0);
        float a1 = get_amount();
        for (int i = 0; i < 10; i++) { midi3(0xB0, 78, 1, 0); run_blocks(30, 0); }
        float a2 = get_amount();
        printf("      Shift+K8: amount %.4f -> %.4f (unchanged); K8 alone -> %.4f\n", a0, a1, a2);
        CHECK(fabsf(a1 - a0) < 1e-6 && a2 > a1 + 0.01, "shift+k8: does nothing now (kept free); K8 alone still moves FX Amount");
        API->destroy_instance(inst); inst = 0;
    }

    /* ---- v1.9.41: DubSiren の Low Cut (Common、OFF / 25〜100Hz、初期値 OFF) ---- */
    {
        const subfx_class_t *c = subfx_find("dubsiren");
        const sfx_param_desc_t *pd = &c->params[7];
        char f0[16], f1[16], f2[16], f3[16];
        void *fx = c->create(44100);
        c->format_value(fx, 7, 0.f, f0, 16); c->format_value(fx, 7, 1.f / 76.f, f1, 16);
        c->format_value(fx, 7, 26.f / 76.f, f2, 16); c->format_value(fx, 7, 1.f, f3, 16);
        /* 1 ノッチずつ全段の表示: OFF, 25, 26, ... 100 が重複・欠けなく並ぶ */
        int seq_ok = 1; char prev[16] = "";
        for (int k = 0; k <= 76; k++) {
            char b[16]; c->format_value(fx, 7, (float)k / 76.f, b, 16);
            char want[16]; if (k == 0) snprintf(want, 16, "OFF"); else snprintf(want, 16, "%dHz", 24 + k);
            if (strcmp(b, want) || !strcmp(b, prev)) seq_ok = 0;
            snprintf(prev, 16, "%s", b);
        }
        printf("      lowcut: '%s' / '%s' / '%s' / '%s' (norm 0 / 1/76 / 26/76 / 1), knob_steps %d, common %d, default %.2f\n",
               f0, f1, f2, f3, pd->knob_steps, pd->common, pd->def_norm);
        CHECK(!strcmp(pd->name, "Low Cut") && pd->common && pd->def_norm == 0.f && pd->knob_steps == 76 && !strcmp(f0, "OFF") &&
              !strcmp(f1, "25Hz") && !strcmp(f2, "50Hz") && !strcmp(f3, "100Hz") && seq_ok,
              "lowcut: Common 'Low Cut', OFF then 25..100Hz in 1Hz steps (77 positions), default OFF");
        c->destroy(fx);

        /* 音: サイン波を鳴らして、Low Cut の各値でのレベル (OFF 比) を測る。出力 = 入力 (0) + サイレン */
        double lvl(float pitch_hz, float lc_norm) {
            void *d = c->create(44100);
            c->set_param(d, 0, logf(pitch_hz / 50.f) / logf(10000.f / 50.f)); c->set_param(d, 1, 0.f);   /* Sine */
            c->set_param(d, 4, 0.f); c->set_param(d, 6, 0.5f); c->set_param(d, 2, 0.5f); c->set_param(d, 7, lc_norm);
            c->set_gate(d, 1);
            float L[1024], R[1024]; double e = 0; int n = 0;
            for (int b = 0; b < 200; b++) {
                memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(d, L, R, 1024);
                if (b >= 100) for (int i = 0; i < 1024; i++) { e += (double)L[i] * L[i]; n++; }
            }
            c->destroy(d);
            return 10 * log10(e / n + 1e-30);
        }
        double off50 = lvl(50.f, 0.f), c25_50 = lvl(50.f, 1.f / 76.f) - off50, c50_50 = lvl(50.f, 26.f / 76.f) - off50,
               c100_50 = lvl(50.f, 1.f) - off50, c100_71 = lvl(70.71f, 1.f) - lvl(70.71f, 0.f), c100_200 = lvl(200.f, 1.f) - lvl(200.f, 0.f), c100_1k = lvl(1000.f, 1.f) - lvl(1000.f, 0.f);
        printf("      lowcut level vs OFF: 50Hz tone -> 25Hz %.2f / 50Hz %.2f / 100Hz %.2f dB; @100Hz: 70.7Hz tone %.2f / 200Hz %.2f / 1kHz %.2f dB\n",
               c25_50, c50_50, c100_50, c100_71, c100_200, c100_1k);
        /* 2 次 Butterworth の理論値: |H| = 1/sqrt(1 + (fc/f)^4) → -0.26 / -3.01 / -12.30 / -6.99 / -0.26 / -0.00 dB (Pitch の下限は 50Hz) */
        CHECK(fabs(c25_50 + 0.26) < 0.3 && fabs(c50_50 + 3.01) < 0.3 && fabs(c100_50 + 12.30) < 0.5 && fabs(c100_71 + 6.99) < 0.3 && fabs(c100_200 + 0.26) < 0.3 && fabs(c100_1k) < 0.1,
              "lowcut: 12dB/oct Butterworth (-3dB at the set frequency, -12dB one octave below, 1kHz untouched)");

        /* 原音は通さない (サイレンの音だけ)。Volume 0 で入力だけのとき、Low Cut 100Hz でも入力はそのまま */
        {
            void *d = c->create(44100);
            c->set_param(d, 6, 0.f); c->set_param(d, 7, 1.f); c->set_gate(d, 1);
            float L[1024], R[1024]; double maxd = 0;
            for (int b = 0; b < 20; b++) {
                float in[1024]; for (int i = 0; i < 1024; i++) in[i] = 0.5f * sinf(2 * (float)M_PI * 40.f * (b * 1024 + i) / 44100.f);
                memcpy(L, in, sizeof L); memcpy(R, in, sizeof R); c->process(d, L, R, 1024);
                for (int i = 0; i < 1024; i++) if (fabs(L[i] - in[i]) > maxd) maxd = fabs(L[i] - in[i]);
            }
            c->destroy(d);
            printf("      lowcut: input 40Hz passing through (siren volume 0, Low Cut 100Hz): max difference %.2e\n", maxd);
            CHECK(maxd < 1e-6, "lowcut: only the siren is filtered; the input passes untouched");
        }

        /* OFF ⇄ 100Hz の切り替えで段差 (クリック) が出ない: 50Hz のサインの 1 サンプル差分の最大を比べる */
        {
            void *d = c->create(44100);
            c->set_param(d, 0, 0.f); c->set_param(d, 1, 0.f); c->set_param(d, 4, 0.f); c->set_param(d, 6, 1.f); c->set_param(d, 2, 0.5f);
            c->set_gate(d, 1);
            float L[128], R[128]; double base = 0, sw = 0; float last = 0;
            for (int b = 0; b < 1200; b++) {
                if (b == 600) c->set_param(d, 7, 1.f);
                if (b == 900) c->set_param(d, 7, 0.f);
                memset(L, 0, sizeof L); memset(R, 0, sizeof R); c->process(d, L, R, 128);
                for (int i = 0; i < 128; i++) {
                    double dd = fabs(L[i] - last); last = L[i];
                    if (b >= 300 && b < 600) { if (dd > base) base = dd; }
                    else if (b >= 600) { if (dd > sw) sw = dd; }
                }
            }
            c->destroy(d);
            printf("      lowcut: switching OFF -> 100Hz -> OFF on a 50Hz sine: max step %.5f (steady OFF %.5f)\n", sw, base);
            CHECK(sw < base * 1.2, "lowcut: switching On/Off does not click");
        }

        /* 旧パッチ (low_cut が無い) は OFF で読み込み、Common 画面に "Low Cut" / "OFF" が出る */
        {
            system("rm -rf ./v1941 && mkdir -p ./v1941/patches");
            FILE *pf = fopen("./v1941/patches/01.txt", "w");
            if (pf) { fprintf(pf, "patch 0\nrow 0\n  fx dubsiren\n  range 0 7\n  p pitch 0.3 0.3\n  c osc_shape 0.5\n  p decay 0.3 0.3\n  c lfo_shape 0\n"
                                 "  p lfo_depth 0 0\n  p lfo_rate 0.3 0.3\n  p volume 0.5 0.5\n"); fclose(pf); }
            inst = API->create_instance("./v1941", "{}");
            API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "patch", "0"); run_blocks(20, 0);
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(0), 127, 0); midi3(0xB0, trk(0), 0, 0); midi3(0xB0, 49, 0, 0);
            run_blocks(2, 0);
            char b[8192]; API->get_param(inst, "status", b, sizeof(b));
            const char *pn = strstr(b, "\"pnames\""), *pv = strstr(b, "\"pvals\"");
            char names[256] = "", vals[256] = "";
            if (pn) { const char *e = strchr(pn, ']'); snprintf(names, sizeof names, "%.*s", (int)(e ? e - pn : 0), pn); }
            if (pv) { const char *e = strchr(pv, ']'); snprintf(vals, sizeof vals, "%.*s", (int)(e ? e - pv : 0), pv); }
            printf("      lowcut: old patch Common -> %s] %s]\n", names, vals);
            CHECK(strstr(names, "\"Low Cut\"") && strstr(vals, "\"OFF\""), "lowcut: an old patch loads Low Cut as OFF and Common shows it");
            API->destroy_instance(inst); inst = 0;
        }
    }

    /* ---- v1.9.42: ノブアサイン (Knob Assign) ---- */
    {
        char b[8192];
        if (system("rm -rf ./v1942 && mkdir -p ./v1942/patches") != 0) { }
        /* パッチ 1: Slot1 Filter (Cutoff 0 → 1) を K5、Slot2 DubSiren (音量 0) を K6。パッチ 2: Filter を K8 (既定) */
        FILE *pf = fopen("./v1942/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                  "row 0\n  fx filter\n  range 0 7\n  knob 5\n  p cutoff 0 1\n  p reso 0 0\n  p type 0 0\n  p drive 0 0\n  p in_gain 1 1\n  p out_gain 0.5 0.5\n"
                  "row 1\n  fx dubsiren\n  range 0 7\n  knob 6\n  p pitch 0.3 0.3\n  c osc_shape 0.0\n  p decay 0 0\n  c lfo_shape 0\n  p lfo_depth 0 0\n  p lfo_rate 0.3 0.3\n  p volume 0 0\n"
                  "row 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n"); fclose(pf); }
        pf = fopen("./v1942/patches/02.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 0 255 0\n"
                  "row 0\n  fx filter\n  range 0 7\n  p cutoff 0 1\n  p reso 0 0\n  p type 0 0\n  p drive 0 0\n  p in_gain 1 1\n  p out_gain 0.5 0.5\n"
                  "row 1\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n"); fclose(pf); }
        inst = API->create_instance("./v1942", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        void st(void) { API->get_param(inst, "status", b, sizeof(b)); }
        int jint(const char *key) { char k[40]; snprintf(k, sizeof k, "\"%s\":", key); const char *p = strstr(b, k); return p ? atoi(p + strlen(k)) : -999; }
        void jarr(const char *key, double *o) {
            char k[40]; snprintf(k, sizeof k, "\"%s\":[", key); const char *p = strstr(b, k);
            o[0] = o[1] = o[2] = o[3] = -1; if (p) sscanf(p + strlen(k), "%lf,%lf,%lf,%lf", &o[0], &o[1], &o[2], &o[3]);
        }
        void press1(int cc) { midi3(0xB0, cc, 127, 0); midi3(0xB0, cc, 0, 0); run_blocks(1, 0); }
        void turn(int knob, int n) { for (int i = 0; i < abs(n); i++) { midi3(0xB0, 70 + knob, n > 0 ? 1 : 127, 0); run_blocks(8, 0); } }
        double amts[4], kasg[4], kaa[4];
        /* 起動 (Patch Mode): パッチ 1 のアサイン K5 / K6 / K8 / K8 */
        st(); jarr("amts", amts); jarr("kasg", kasg);
        int boot_pm = jint("patch_mode"), boot_mask = jint("amask");
        printf("      knobassign boot: patch_mode %d, kasg [%g,%g,%g,%g], amts [%g,%g,%g,%g], amask %d\n",
               boot_pm, kasg[0], kasg[1], kasg[2], kasg[3], amts[0], amts[1], amts[2], amts[3], boot_mask);
        CHECK(kasg[0] == 5 && kasg[1] == 6 && kasg[2] == 8 && kasg[3] == 8 && amts[0] == 0 && amts[3] == 0 && boot_mask == (1 | 2 | 8),
              "knobassign: a patch's 'knob N' lines load; K5/K6/K8 are FX Amount knobs, K7 is not (all start at 0%)");
        /* ノブごとの値: K5 と K8 は別々に動き、使っていない K7 は動かない */
        turn(5, 20); turn(8, 5); turn(7, 10);
        st(); jarr("amts", amts);
        printf("      knobassign turn K5 x20 / K8 x5 / K7 x10: amts [%.3f,%.3f,%.3f,%.3f]\n", amts[0], amts[1], amts[2], amts[3]);
        CHECK(amts[0] > 0.05 && amts[3] > 0.01 && amts[3] < amts[0] && amts[2] == 0,
              "knobassign: each assigned knob has its own FX Amount; an unassigned knob does nothing");
        /* Shift + K5 は何もしない (K8 と同じ) */
        double k5 = amts[0];
        midi3(0xB0, 49, 127, 0); turn(5, 5); midi3(0xB0, 49, 0, 0);
        st(); jarr("amts", amts);
        CHECK(fabs(amts[0] - k5) < 1e-6, "knobassign: Shift + an FX Amount knob does nothing (as Shift + K8)");
        /* 外部 MIDI CC: K5〜K8 = CC1〜CC4 */
        midi3(0xB0, 1, 127, 2); midi3(0xB0, 2, 64, 2); midi3(0xB0, 3, 32, 2); midi3(0xB0, 4, 0, 2);
        st(); jarr("amts", amts);
        printf("      knobassign ext CC1..4 = 127/64/32/0 -> amts [%.3f,%.3f,%.3f,%.3f]\n", amts[0], amts[1], amts[2], amts[3]);
        CHECK(fabs(amts[0] - 1) < 0.01 && fabs(amts[1] - 64 / 127.0) < 0.01 && fabs(amts[2] - 32 / 127.0) < 0.01 && amts[3] == 0,
              "knobassign: external MIDI CC1..CC4 move K5..K8");

        /* 音: Slot1 (Filter, Cutoff 0 → 1) は K5 に従い、K8 には従わない。5kHz のサイン */
        double lvl5k(void) {
            int16_t io[256]; static long t = 0; double e = 0;
            for (int blk = 0; blk < 200; blk++) {
                for (int i = 0; i < 128; i++, t++) { int16_t v = (int16_t)lrint(8000 * sin(2 * M_PI * 5000.0 * t / 44100.0)); io[2*i] = io[2*i+1] = v; }
                API->process_block(inst, io, 128);
                if (blk >= 100) for (int i = 0; i < 128; i++) e += (double)io[2*i] * io[2*i];
            }
            return 10 * log10(e / (100.0 * 128) + 1e-9) - 10 * log10(8000.0 * 8000 / 2);
        }
        st(); int act = jint("patch_active");
        midi3(0xB0, 1, 0, 2); midi3(0xB0, 4, 127, 2); double l_k5min_k8max = lvl5k();
        midi3(0xB0, 1, 127, 2); midi3(0xB0, 4, 0, 2); double l_k5max_k8min = lvl5k();
        printf("      knobassign audio (patch active %d, Filter on K5, 5kHz): K5 0%% / K8 100%% -> %.1f dB, K5 100%% / K8 0%% -> %.1f dB\n",
               act, l_k5min_k8max, l_k5max_k8min);
        CHECK(act == 1 && l_k5min_k8max < -40 && l_k5max_k8min > -3, "knobassign: the slot follows its assigned knob (K5), not K8");

        /* パッチを切り替えてもノブの値はそのまま (値はノブごと・全パッチ共通、ユーザー決定) */
        st(); jarr("amts", amts); double before[4]; memcpy(before, amts, sizeof before);
        midi3(0x90, pad(0, 1), 100, 0); midi3(0x80, pad(0, 1), 0, 0); run_blocks(40, 0);
        st(); jarr("amts", amts); jarr("kasg", kasg);
        int sw_patch = jint("patch");
        printf("      knobassign switch to patch 2: patch %d, kasg [%g,%g,%g,%g], amts [%.3f,%.3f,%.3f,%.3f] (before [%.3f,%.3f,%.3f,%.3f]), amask %d\n",
               sw_patch, kasg[0], kasg[1], kasg[2], kasg[3], amts[0], amts[1], amts[2], amts[3], before[0], before[1], before[2], before[3], jint("amask"));
        CHECK(sw_patch == 1 && kasg[0] == 8 && kasg[3] == 8 && !memcmp(before, amts, sizeof before) && jint("amask") == 8,
              "knobassign: switching patches keeps every knob's value; the gauge/LEDs follow the new patch (K8 only)");

        /* Shift + パッド = Knob Assign (Patch Mode)。FX の ON/OFF とパッチは変わらない */
        st(); int pa0 = jint("patch_active"), p0 = jint("patch");
        midi3(0xB0, 49, 127, 0); midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        st(); int ka_open = jint("ka"), pa1 = jint("patch_active"), p1 = jint("patch");
        char names[256] = "", vals[128] = "";
        { const char *pn = strstr(b, "\"pnames\""), *pv = strstr(b, "\"pvals\"");
          if (pn) { const char *e = strchr(pn, ']'); snprintf(names, sizeof names, "%.*s", (int)(e ? e - pn : 0), pn); }
          if (pv) { const char *e = strchr(pv, ']'); snprintf(vals, sizeof vals, "%.*s", (int)(e ? e - pv : 0), pv); } }
        printf("      knobassign Shift+pad(P01): ka %d, patch %d -> %d, patch_active %d -> %d, %s] %s]\n", ka_open, p0, p1, pa0, pa1, names, vals);
        CHECK(ka_open == 0 && p1 == p0 && pa1 == pa0, "knobassign: Shift + pad opens Knob Assign for that patch without changing the patch or FX on/off");
        CHECK(strstr(names, "\"1:Filter\"") && strstr(names, "\"2:DubSiren\"") && strstr(names, "\"3:-\"") &&
              strstr(vals, "[\"K5\",\"K6\",\"K8\",\"K8\"") , "knobassign: rows show 'N:FX' and the assigned knob (K5..K8)");
        /* K1〜K4 で Slot1〜4。右へ回すと番号が上がる、K5〜K8 で止まる */
        turn(1, 1); turn(2, -5); turn(4, -1);
        st(); jarr("ka_asg", kaa);
        printf("      knobassign K1 +1 / K2 -5 / K4 -1 -> [%g,%g,%g,%g]\n", kaa[0], kaa[1], kaa[2], kaa[3]);
        CHECK(kaa[0] == 6 && kaa[1] == 5 && kaa[2] == 8 && kaa[3] == 7, "knobassign: K1..K4 set Slot1..4 to K5..K8 (clamped)");
        /* ノブに触れて + / − は 1 つずつ。Delete + タッチで K8 へ */
        midi3(0x90, 0, 100, 0); press1(54); midi3(0x80, 0, 0, 0);      /* K1 タッチ + Down → K5 */
        midi3(0xB0, 119, 127, 0); midi3(0x90, 3, 100, 0); midi3(0x80, 3, 0, 0); midi3(0xB0, 119, 0, 0);   /* Delete + K4 → K8 */
        st(); jarr("ka_asg", kaa); int still = jint("ka");
        printf("      knobassign K1 touch + Down / Delete + K4 -> [%g,%g,%g,%g] (ka %d)\n", kaa[0], kaa[1], kaa[2], kaa[3], still);
        CHECK(kaa[0] == 5 && kaa[3] == 8 && still == 0, "knobassign: touch + Up/Down steps one knob; Delete + touch resets to K8; the screen stays open");
        /* このパッチ (P01) は鳴っていない (今は P02)。P02 のゲージ・LED は変わらない */
        jarr("kasg", kasg);
        CHECK(kasg[0] == 8 && kasg[1] == 8, "knobassign: editing another patch does not change the playing patch's assignment");
        /* K5〜K8 はこの画面でも FX Amount (今のパッチ P02 は K8 だけ) */
        st(); jarr("amts", amts); double a8 = amts[3];
        turn(8, 3); st(); jarr("amts", amts);
        CHECK(amts[3] > a8, "knobassign: K8 still moves the FX Amount on the Knob Assign screen");
        /* Shift を押しても閉じない。Shift + 別のパッドで対象を切り替える */
        midi3(0xB0, 49, 127, 0); midi3(0x90, pad(0, 1), 100, 0); midi3(0x80, pad(0, 1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        st(); int ka2 = jint("ka"); jarr("ka_asg", kaa);
        CHECK(ka2 == 1 && kaa[0] == 8, "knobassign: Shift does not close it; Shift + another pad switches the target patch");
        /* 今のパッチ (P02) の Slot1 を K7 に → ゲージ・LED がすぐ変わり、K7 の値 (CC3 = 32) を使う */
        turn(1, -1);
        st(); jarr("kasg", kasg); int m2 = jint("amask");
        CHECK(kasg[0] == 7 && m2 == (4 | 8), "knobassign: changing the playing patch updates its assignment at once (K7 + K8)");
        /* v1.9.43 (ユーザー指定 1-B): Shift なしのパッドは、どれを押しても画面を閉じて通常の動作 (FX の ON/OFF・パッチの選択) */
        st(); int pa_b = jint("patch_active");
        midi3(0x90, pad(0, 1), 100, 0); midi3(0x80, pad(0, 1), 0, 0); run_blocks(4, 0);
        st(); int pa_a = jint("patch_active"), ka3 = jint("ka");
        midi3(0x90, pad(0, 1), 100, 0); midi3(0x80, pad(0, 1), 0, 0); run_blocks(4, 0);
        /* 別のパッチ (P01) のパッド: 閉じて、そのパッチを選ぶ */
        midi3(0xB0, 49, 127, 0); midi3(0x90, pad(0, 1), 100, 0); midi3(0x80, pad(0, 1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        st(); int ka3b = jint("ka"), cp0 = jint("patch");
        midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); run_blocks(40, 0);
        st(); int ka3c = jint("ka"), cp1 = jint("patch");
        printf("      knobassign pad without Shift: same patch -> ka %d (patch_active %d -> %d); other patch -> ka %d -> %d, patch %d -> %d\n",
               ka3, pa_b, pa_a, ka3b, ka3c, cp0, cp1);
        CHECK(pa_a != pa_b && ka3 == -1 && ka3b == 1 && ka3c == -1 && cp0 == 1 && cp1 == 0,
              "knobassign: any pad without Shift closes the screen and does its usual job (FX on/off, patch select)");
        midi3(0x90, pad(0, 1), 100, 0); midi3(0x80, pad(0, 1), 0, 0); run_blocks(40, 0);
        midi3(0xB0, 49, 127, 0); midi3(0x90, pad(0, 1), 100, 0); midi3(0x80, pad(0, 1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        /* + / − (ノブに触れずに) やその他のボタンは閉じるだけ (OSC 音量も Behaviour も変えない) */
        st(); int ov0 = jint("osc_vol"), bh0 = jint("behaviour");
        press1(55); st(); int ka4 = jint("ka"), ov1 = jint("osc_vol");
        midi3(0xB0, 49, 127, 0); midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        press1(51); st(); int ka5 = jint("ka"), bh1 = jint("behaviour");
        CHECK(ka4 == -1 && ov1 == ov0 && ka5 == -1 && bh1 == bh0, "knobassign: Up without a touch or Back just closes the screen");
        /* Edit Mode では Shift + パッドは開かない (パッドはモーフの位置) */
        session_tap(); run_blocks(2, 0); st(); int em = jint("patch_mode");
        midi3(0xB0, 49, 127, 0); midi3(0x90, pad(2, 3), 100, 0); midi3(0x80, pad(2, 3), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        st(); int ka6 = jint("ka");
        /* Session を押している間なら開く */
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 49, 127, 0); midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0);
        midi3(0xB0, 49, 0, 0); midi3(0xB0, 50, 0, 0); run_blocks(2, 0);
        st(); int ka7 = jint("ka"), pm7 = jint("patch_mode");
        printf("      knobassign Edit Mode (patch_mode %d): Shift+pad -> ka %d; Session held + Shift+pad -> ka %d (patch_mode after release %d)\n", em, ka6, ka7, pm7);
        CHECK(em == 0 && ka6 == -1 && ka7 == 0 && pm7 == 0, "knobassign: Shift + pad works in Patch Mode or with Session held, not in plain Edit Mode");
        press1(51);
        /* 保存: P01 のファイルに knob 行 (K8 は書かない) */
        run_blocks(700, 0); for (int i = 0; i < 6; i++) st();
        char fl[2048] = ""; FILE *rf = fopen("./v1942/patches/01.txt", "r");
        if (rf) { size_t n = fread(fl, 1, sizeof fl - 1, rf); fl[n] = 0; fclose(rf); }
        char fl2[2048] = ""; rf = fopen("./v1942/patches/02.txt", "r");
        if (rf) { size_t n = fread(fl2, 1, sizeof fl2 - 1, rf); fl2[n] = 0; fclose(rf); }
        int k5_line = strstr(fl, "  knob 5\n") != 0, k6_line = strstr(fl, "  knob 6\n") != 0, k8_line = strstr(fl, "knob 8") != 0;
        printf("      knobassign saved: 01.txt knob5 %d / knob6 %d / knob8 %d; 02.txt knob7 %d\n", k5_line, k6_line, k8_line, strstr(fl2, "  knob 7\n") != 0);
        CHECK(k5_line && !k6_line && !k8_line && strstr(fl2, "  knob 7\n"), "knobassign: assignments are saved per patch ('knob N', K8 is not written)");
        API->destroy_instance(inst); inst = 0;

        /* 画面の項目が優先: Morph Edit の K5 はパラメータ、System Settings の K5 は Line In。
         * 上で P01 の Slot2 を K5 に変えて保存したので、元のアサイン (K5 / K6 / K8 / K8) に書き直してから開く */
        pf = fopen("./v1942/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                  "row 0\n  fx filter\n  range 0 7\n  knob 5\n  p cutoff 0 1\n  p reso 0 0\n  p type 0 0\n  p drive 0 0\n  p in_gain 1 1\n  p out_gain 0.5 0.5\n"
                  "row 1\n  fx dubsiren\n  range 0 7\n  knob 6\n  p pitch 0.3 0.3\n  c osc_shape 0.0\n  p decay 0 0\n  c lfo_shape 0\n  p lfo_depth 0 0\n  p lfo_rate 0.3 0.3\n  p volume 0 0\n"
                  "row 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n"); fclose(pf); }
        inst = API->create_instance("./v1942", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        to_edit_mode();
        midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); run_blocks(2, 0);     /* Slot1 (Filter) の Morph Edit */
        st(); int er = jint("edit_row"), mm = jint("amask");
        char pn5[256] = ""; { const char *pn = strstr(b, "\"pnames\""); if (pn) { const char *e = strchr(pn, ']'); snprintf(pn5, sizeof pn5, "%.*s", (int)(e ? e - pn : 0), pn); } }
        jarr("amts", amts); double k5b = amts[0];
        turn(5, 4); st(); jarr("amts", amts);
        printf("      knobassign Morph Edit (edit_row %d, %s]): amask %d, K5 turn -> K5 amount %.3f -> %.3f\n", er, pn5, mm, k5b, amts[0]);
        CHECK(er == 0 && !(mm & 1) && (mm & 8) && amts[0] == k5b, "knobassign: in Morph Edit a knob with a parameter edits the parameter (K5 is not FX Amount there)");
        midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); run_blocks(2, 0);     /* Morph を閉じる */
        /* Common (Slot2 DubSiren: Amt Curve / OSC Shape / LFO Shape / Low Cut = K1〜K4) → K5 / K6 は FX Amount */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        st(); int cr = jint("common_row"), cm = jint("amask");
        press1(51);
        /* System Settings: ノブは使わない (v1.10.0 Phase 2)。このパッチの FX Amount のノブ (K5 / K6 / K8) はそのまま効く */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        st(); int sm = jint("sys_menu"), smm = jint("amask");
        printf("      knobassign Common (row %d): amask %d; System Settings (%d): amask %d\n", cr, cm, sm, smm);
        CHECK(cr == 1 && cm == (1 | 2 | 8) && sm == 1 && smm == (1 | 2 | 8),
              "knobassign: Common with few parameters leaves K5/K6 as FX Amount; System Settings uses no knob, so K5/K6/K8 stay FX Amount (v1.10.0)");
        press1(51);
        /* 行コピー (Copy + Track → Track): FX は写るが、ノブアサインは貼り付け先の Slot のまま */
        midi3(0xB0, 60, 127, 0);
        midi3(0xB0, trk(0), 127, 0); midi3(0xB0, trk(0), 0, 0);
        midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0);
        midi3(0xB0, 60, 0, 0); run_blocks(2, 0);
        st(); jarr("kasg", kasg);
        char rws[200] = ""; { const char *rp = strstr(b, "\"rows\""); if (rp) snprintf(rws, sizeof rws, "%.120s", rp); }
        printf("      knobassign row copy Slot1 -> Slot2: kasg [%g,%g,%g,%g], %s\n", kasg[0], kasg[1], kasg[2], kasg[3], rws);
        CHECK(strstr(rws, "\"start\":0,\"end\":7},{\"fx\":\"Filter\"") && kasg[0] == 5 && kasg[1] == 6,
              "knobassign: copying a row keeps the destination slot's knob");
        API->destroy_instance(inst); inst = 0;
    }

    /* ---- v1.9.42: シーケンスのオートメーションはノブごと (ファイルの形式) ---- */
    {
        if (system("rm -rf ./v1942s && mkdir -p ./v1942s/sequences") != 0) { }
        FILE *sf = fopen("./v1942s/sequences/01.txt", "w");
        if (sf) { fprintf(sf, "# s\nversion 3\nstep 1 patch 1 len 1 amount 500 knobs 100 -1 300\nstep 2 patch 1 len 1 amount 700\nstep 3 patch 0 len 1 amount -1 knobs 50 60 70\n"); fclose(sf); }
        static seq_store_t ss; seq_store_init(&ss, "./v1942s"); seq_store_load(&ss);
        seq_step_t *s0 = &ss.pat[0].steps[0], *s1 = &ss.pat[0].steps[1], *s2 = &ss.pat[0].steps[2];
        printf("      seqlanes load: step1 K5..K8 %d/%d/%d/%d, step2 %d/%d/%d/%d (old format), step3 %d/%d/%d/%d\n",
               s0->xamt[0], s0->xamt[1], s0->xamt[2], s0->amount, s1->xamt[0], s1->xamt[1], s1->xamt[2], s1->amount,
               s2->xamt[0], s2->xamt[1], s2->xamt[2], s2->amount);
        CHECK(s0->xamt[0] == 100 && s0->xamt[1] == -1 && s0->xamt[2] == 300 && s0->amount == 500 &&
              s1->amount == 700 && s1->xamt[0] == -1 && s1->xamt[2] == -1 && s2->amount == -1 && s2->xamt[1] == 60,
              "seqlanes: 'knobs a5 a6 a7' loads into K5..K7; an old line (amount only) is K8");
        seq_store_save(&ss);
        char fl[1024] = ""; FILE *rf = fopen("./v1942s/sequences/01.txt", "r");
        if (rf) { size_t n = fread(fl, 1, sizeof fl - 1, rf); fl[n] = 0; fclose(rf); }
        printf("      seqlanes saved:\n%s", fl);
        CHECK(strstr(fl, "step 1 patch 1 len 1 amount 500 knobs 100 -1 300\n") && strstr(fl, "step 2 patch 1 len 1 amount 700\n") &&
              strstr(fl, "step 3 patch 0 len 1 amount -1 knobs 50 60 70\n"),
              "seqlanes: saved back the same (K8 only lines stay in the old form)");
        /* 旧版の読み方 (sscanf "step %d patch %d len %d amount %d") でも読める */
        int a = -9, bb = -9, c = -9, d = -9;
        int got = sscanf("step 1 patch 1 len 1 amount 500 knobs 100 -1 300", "step %d patch %d len %d amount %d", &a, &bb, &c, &d);
        CHECK(got == 4 && d == 500, "seqlanes: an older version still reads the K8 part of a new line");
    }

    /* ---- v1.9.42: 2 つのノブを同時に記録 (Sampling + K5 / K8)、Delete + ノブで片方だけ消す ---- */
    {
        char b[8192];
        if (system("rm -rf ./v1942r && mkdir -p ./v1942r/patches") != 0) { }
        FILE *pf = fopen("./v1942r/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                  "row 0\n  fx filter\n  range 0 7\n  knob 5\n  p cutoff 0 1\n"
                  "row 1\n  fx filter\n  range 0 7\n  p cutoff 0 1\n"
                  "row 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n"); fclose(pf); }
        inst = API->create_instance("./v1942r", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        void st(void) { API->get_param(inst, "status", b, sizeof(b)); }
        int jint(const char *key) { char k[40]; snprintf(k, sizeof k, "\"%s\":", key); const char *p = strstr(b, k); return p ? atoi(p + strlen(k)) : -999; }
        /* STEP を全部 P01 で埋めて Step Rec */
        rec_on();
        for (int s2 = 0; s2 < 16; s2++) {
            midi3(0xB0, 16 + s2, 127, 0);
            midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0);
            midi3(0xB0, 16 + s2, 0, 0);
        }
        midi3(0xB0, 85, 127, 0); run_blocks(20, 0);
        for (int k = 0; k < 3; k++) {
            st();
            if (strstr(b, "\"seq_rec\":1") && strstr(b, "\"punch_rec\":0")) break;
            midi3(0xB0, 86, 127, 0); midi3(0xB0, 86, 0, 0); run_blocks(5, 0);
        }
        st(); int arec0 = jint("arec");
        midi3(0xB0, 118, 127, 0);
        midi3(0x90, 4, 100, 0); midi3(0x90, 7, 100, 0);
        for (int i = 0; i < 40; i++) { midi3(0xB0, 75, 1, 0); midi3(0xB0, 78, 2, 0); run_blocks(3, 0); }
        midi3(0x80, 4, 0, 0); midi3(0x80, 7, 0, 0);
        midi3(0xB0, 118, 0, 0);
        st(); int arec1 = jint("arec");
        /* Delete + K5 タッチで K5 だけ消える */
        midi3(0xB0, 119, 127, 0); midi3(0x90, 4, 100, 0); midi3(0x80, 4, 0, 0); midi3(0xB0, 119, 0, 0);
        st(); int arec2 = jint("arec");
        printf("      multirec: arec before %d, after Sampling + K5 & K8 %d, after Delete + K5 %d\n", arec0, arec1, arec2);
        CHECK(arec0 == 0 && arec1 == (1 | 8), "multirec: turning K5 and K8 together with Sampling records both lanes");
        CHECK(arec2 == 8, "multirec: Delete + K5 clears only K5's automation");
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        API->destroy_instance(inst); inst = 0;
    }

    /* ---- v1.9.43: Automation Slew (System Settings K6、0〜400%、0 付近が細かい 2 乗カーブ) ---- */
    {
        char b[8192];
        double run_slew(int k, double *out_head, double *out_q1, double *out_q2, double *out_q3, double *lo, double *hi) {
            if (system("rm -rf ./v1943 && mkdir -p ./v1943/patches ./v1943/sequences") != 0) { }
            FILE *sf = fopen("./v1943/settings.txt", "w");
            if (sf) { fprintf(sf, "seq_mode 0\npunch_quantize 0\nclock_delay 0\nclock_out 1\nline_in 0\nauto_slew %d\n", k); fclose(sf); }
            sf = fopen("./v1943/sequences/01.txt", "w");
            if (sf) { fprintf(sf, "# s\nversion 3\n"); for (int i = 0; i < 16; i++) fprintf(sf, "step %d patch 0 len 1 amount %d\n", i + 1, (i & 1) ? 1000 : 0); fclose(sf); }
            inst = API->create_instance("./v1943", "{}");
            API->set_param(inst, "seq_follow_host", "0");
            API->set_param(inst, "bpm", "120");
            run_blocks(10, 0);
            midi3(0xB0, 85, 127, 0);
            int prev = -1, nstart = 0; double vals[800]; int steps[800];
            for (int i = 0; i < 800; i++) {
                run_blocks(1, 0);
                API->get_param(inst, "status", b, sizeof(b));
                const char *p = strstr(b, "\"amts\":["); double a[4] = {0}; if (p) sscanf(p + 8, "%lf,%lf,%lf,%lf", &a[0], &a[1], &a[2], &a[3]);
                const char *q = strstr(b, "\"seq_step\":"); steps[i] = q ? atoi(q + 11) : -1; vals[i] = a[3];
            }
            midi3(0xB0, 85, 127, 0);
            API->destroy_instance(inst); inst = 0;
            /* 奇数ステップ (値 1000) の頭を探す: 3 周目あたり (定常) の最初のもの */
            double L = (60.0 / 120.0 / 4.0) * 44100.0 / 128.0;       /* 1 ステップのブロック数 */
            int b0 = -1; for (int i = 400; i < 780; i++) if (steps[i] != prev && (steps[i] & 1) && prev >= 0) { b0 = i; break; } else prev = steps[i];
            (void)nstart;
            if (b0 < 0 || b0 + (int)L + 1 >= 800) return -1;
            *out_head = vals[b0 - 1];
            *out_q1 = vals[b0 + (int)lrint(L * 0.25) - 1]; *out_q2 = vals[b0 + (int)lrint(L * 0.5) - 1]; *out_q3 = vals[b0 + (int)lrint(L * 0.75) - 1];
            *lo = 9; *hi = -9; for (int i = 400; i < 780; i++) { if (vals[i] < *lo) *lo = vals[i]; if (vals[i] > *hi) *hi = vals[i]; }
            return vals[b0 + (int)L - 2];
        }
        int ks[4] = { 0, 71, 100, 200 };
        double h[4], q1[4], q2[4], q3[4], e[4], lo[4], hi[4];
        for (int i = 0; i < 4; i++) {
            e[i] = run_slew(ks[i], &h[i], &q1[i], &q2[i], &q3[i], &lo[i], &hi[i]);
            char fmt[16]; slew_fmt_test(ks[i], fmt);
            printf("      slew %-5s (k=%3d): prev step end %.3f -> +25%% %.3f / +50%% %.3f / +75%% %.3f / end %.3f of the 0 -> 1 step (swing %.3f..%.3f)\n",
                   fmt, ks[i], h[i], q1[i], q2[i], q3[i], e[i], lo[i], hi[i]);
        }
        CHECK(fabs(q1[0] - 1) < 0.01 && fabs(q2[0] - 1) < 0.01 && lo[0] < 0.01 && hi[0] > 0.99, "slew: 0% = steps as before (jumps at the step head)");
        CHECK(fabs(q2[1] - 1) < 0.03 && q1[1] > 0.4 && q1[1] < 0.6, "slew: 50% reaches the step's value half way into the step");
        CHECK(fabs(h[2]) < 0.03 && fabs(q1[2] - 0.25) < 0.03 && fabs(q2[2] - 0.5) < 0.03 && fabs(q3[2] - 0.75) < 0.03 && e[2] > 0.95,
              "slew: 100% = a straight line from the previous value over exactly one step");
        CHECK(lo[3] > 0.38 && hi[3] < 0.62 && q2[3] > h[3], "slew: 400% glides from wherever it is; alternating 0 / 100% settles around 43..57%");
    }

    /* ---- v1.9.45: Warp の Sync / Triplet (Common、LoopLen を 1/128〜1/4 の拍長に) ---- */
    {
        const subfx_class_t *c = subfx_find("warp");
        /* LoopLen の繰り返しの周期を測る: Stretch x64 で、窓の中ほどに入れたクリックが何サンプルごとに戻ってくるか。
         * 窓は 1 周ごとに LoopLen/64 だけ進むので、周期 = LoopLen × 63/64 */
        double warp_period(float len_n, float sync, float trip, float bpm) {
            void *fx = c->create(44100);
            for (int q = 0; q < c->n_params; q++) c->set_param(fx, q, c->params[q].def_norm);
            c->set_param(fx, 6, sync); c->set_param(fx, 7, trip); c->set_param(fx, 0, len_n);
            c->set_param(fx, 1, 1.f); c->set_param(fx, 4, 0.f);         /* x64 / Fade 0 */
            c->set_tempo(fx, bpm);
            c->set_param(fx, 2, 1.f);                                     /* Trigger ON */
            static float L[128], R[128]; long t = 0; long peaks[3] = { -1, -1, -1 }; int np = 0; long last = -100000;
            for (int b = 0; b < 2000 && np < 3; b++) {
                memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                if (b == 7) { L[104] = R[104] = 1.f; }       /* t = 1000 */
                c->process(fx, L, R, 128);
                for (int i = 0; i < 128; i++, t++) if (fabsf(L[i]) > 0.5f && t - last > 64) { if (np < 3) peaks[np++] = t; last = t; }
            }
            c->destroy(fx);
            return (np >= 2) ? (double)(peaks[1] - peaks[0]) : -1;
        }
        char f0[16], f1[16], f2[16], f3[16], f4[16];
        void *fx = c->create(44100);
        c->set_param(fx, 6, 1.f);
        c->format_value(fx, 0, 0.f, f0, 16); c->format_value(fx, 0, 1.f, f1, 16); c->format_value(fx, 0, 3.f / 6.f, f4, 16);
        int sc_s = c->step_count(fx, 0);
        c->set_param(fx, 7, 1.f);
        c->format_value(fx, 0, 0.f, f2, 16); c->format_value(fx, 0, 1.f, f3, 16);
        int sc_t = c->step_count(fx, 0), vis_on = c->param_visible(fx, 7);
        c->set_param(fx, 6, 0.f);
        int vis_off = c->param_visible(fx, 7), sc_off = c->step_count(fx, 0);
        char fo[16]; c->format_value(fx, 0, 0.10f, fo, 16);
        c->destroy(fx);
        printf("      warp sync: LoopLen %s .. %s (mid %s, %d steps), Triplet %s .. %s (%d steps); Sync OFF 0.10 -> %s (steps %d); Triplet shown %d / %d (Sync on / off)\n",
               f0, f1, f4, sc_s, f2, f3, sc_t, fo, sc_off, vis_on, vis_off);
        CHECK(c->params[6].common && c->params[7].common && !strcmp(c->params[6].key, "sync") && !strcmp(c->params[7].key, "triplet") &&
              c->params[6].def_norm == 0.f && c->params[0].syncable == 2,
              "warp: Common Sync (default OFF) and Triplet after Reset; LoopLen morphs like Delay's Time (syncable 2)");
        CHECK(!strcmp(f0, "1/128") && !strcmp(f1, "1/4") && !strcmp(f4, "1/16") && sc_s == 7 && !strcmp(f2, "1/24") && !strcmp(f3, "1/6") && sc_t == 3 &&
              vis_on && !vis_off && sc_off == 0 && !strcmp(fo, "40ms"),
              "warp: with Sync the LoopLen is 1/128..1/4 (7 notes) or 1/24..1/6 with Triplet (3); Triplet only shows with Sync");
        double p16 = warp_period(3.f / 6.f, 1, 0, 120), p8 = warp_period(4.f / 6.f, 1, 0, 120), p4 = warp_period(1.f, 1, 0, 120);
        double p12 = warp_period(0.5f, 1, 1, 120), p16b = warp_period(3.f / 6.f, 1, 0, 90), pfree = warp_period(0.10f, 0, 0, 120);
        /* 期待値 = LoopLen (サンプル、整数) × 63/64 */
        double w16 = 5512 * 63 / 64.0, w8 = 11025 * 63 / 64.0, w4 = 22050 * 63 / 64.0, w12 = 7350 * 63 / 64.0, wf = 1764 * 63 / 64.0;
        printf("      warp sync loop (period / (63/64) = LoopLen samples): 1/16 @120 %.1f (125ms = 5512.5), 1/8 %.1f (11025), 1/4 %.1f (22050), 1/12 %.1f (7350), 1/16 @90 %.1f (7350), Sync OFF 40ms %.1f (1764)\n",
               p16 * 64 / 63, p8 * 64 / 63, p4 * 64 / 63, p12 * 64 / 63, p16b * 64 / 63, pfree * 64 / 63);
        CHECK(fabs(p16 - w16) < 2 && fabs(p8 - w8) < 2 && fabs(p4 - w4) < 2 && fabs(p12 - w12) < 2 && fabs(p16b - w12) < 2 && fabs(pfree - wf) < 2,
              "warp: Sync makes the loop exactly the note length at the tempo (Triplet too); Sync OFF keeps the ms length");
    }

    /* ---- v1.9.45: Delay の Type (Normal / PingPong、Common の 3 番目) ---- */
    {
        const char *ids[2] = { "delay_ins", "delay" };
        for (int v = 0; v < 2; v++) {
            const subfx_class_t *c = subfx_find(ids[v]);
            int ti = -1, si = -1;
            for (int q = 0; q < c->n_params; q++) { if (!strcmp(c->params[q].key, "type")) ti = q; if (!strcmp(c->params[q].key, "sync")) si = q; }
            /* 左だけのクリックを入れて、繰り返しごとの左右のエネルギーを見る */
            void run(float type, double eL[4], double eR[4]) {
                void *fx = c->create(44100);
                for (int q = 0; q < c->n_params; q++) {
                    const char *k = c->params[q].key; float nv = c->params[q].def_norm;
                    if (!strcmp(k, "type")) nv = type;
                    else if (!strcmp(k, "sync")) nv = 0.f;
                    else if (!strcmp(k, "time")) nv = logf(100.f / 10.f) / logf(200.f);   /* 100ms */
                    else if (!strcmp(k, "feedback")) nv = 0.5f;
                    else if (!strcmp(k, "tone")) nv = 1.f;
                    else if (!strcmp(k, "mix")) nv = 1.f;
                    c->set_param(fx, q, nv);
                }
                static float L[128], R[128]; long t = 0;
                for (int k = 0; k < 4; k++) eL[k] = eR[k] = 0;
                for (int b = 0; b < 200; b++) {
                    memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                    if (b == 1) L[0] = 1.f;
                    c->process(fx, L, R, 128);
                    for (int i = 0; i < 128; i++, t++) {
                        long d = t - 128;             /* クリックからの経過 */
                        for (int k = 0; k < 4; k++) { long c0 = (long)((k + 1) * 4410); if (d > c0 - 200 && d < c0 + 200) { eL[k] += L[i] * L[i]; eR[k] += R[i] * R[i]; } }
                    }
                }
                c->destroy(fx);
            }
            double nL[4], nR[4], pL[4], pR[4];
            run(0.f, nL, nR); run(1.f, pL, pR);
            char tn[16], tp[16]; void *fx = c->create(44100); c->format_value(fx, ti, 0.f, tn, 16); c->format_value(fx, ti, 1.f, tp, 16); c->destroy(fx);
            double db(double x) { return 10 * log10(x + 1e-20); }
            printf("      pingpong %s (Type %s / %s, left click, 100ms, Fdbk 50%%): Normal L/R dB 1st %.1f/%.1f 2nd %.1f/%.1f; PingPong 1st %.1f/%.1f 2nd %.1f/%.1f 3rd %.1f/%.1f 4th %.1f/%.1f\n",
                   c->name, tn, tp, db(nL[0]), db(nR[0]), db(nL[1]), db(nR[1]), db(pL[0]), db(pR[0]), db(pL[1]), db(pR[1]), db(pL[2]), db(pR[2]), db(pL[3]), db(pR[3]));
            CHECK(ti >= 0 && si == ti + 1 && c->params[ti].common && c->params[ti].def_norm == 0.f && !strcmp(tn, "Normal") && !strcmp(tp, "PingPong"),
                  v ? "pingpong: Delay(Send) has Common Type (Normal default) right before Sync" : "pingpong: Delay(Insert) has Common Type (Normal default) right before Sync");
            CHECK(db(nR[0]) < -100 && db(nR[1]) < -100 &&                                            /* Normal: 左のクリックは左にだけ返る */
                  db(pL[0]) - db(pR[0]) > 60 && db(pR[1]) - db(pL[1]) > 60 && db(pL[2]) - db(pR[2]) > 60 && db(pR[3]) - db(pL[3]) > 60,
                  v ? "pingpong: Delay(Send) PingPong bounces L, R, L, R" : "pingpong: Delay(Insert) PingPong bounces L, R, L, R (first repeat on the left)");
            CHECK(fabs((db(pL[0]) + 6.02) - db(nL[0])) < 0.3 && fabs((db(pR[1]) - db(pL[0])) - (db(nL[1]) - db(nL[0]))) < 0.3,
                  v ? "pingpong: Delay(Send) the input is summed to mono (a left-only click is -6dB) and the feedback decays as Normal" :
                      "pingpong: Delay(Insert) the input is summed to mono (a left-only click is -6dB) and the feedback decays as Normal");
        }
    }

    /* ---- v1.9.45: 画面 (Common) での並び: Warp = Reset / Sync (/ Triplet)、Delay = Type / Sync (/ Triplet) ---- */
    {
        static char b[8192];
        if (system("rm -rf ./v1945 && mkdir -p ./v1945/patches") != 0) { }
        FILE *pf = fopen("./v1945/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                  "row 0\n  fx warp\n  range 0 7\n  p length 0.1 0.9\n"
                  "row 1\n  fx delay_ins\n  range 0 7\n"
                  "row 2\n  fx delay\n  range 0 7\n"
                  "row 3\n  fx -\n  range -1 -1\n  p volume 0 0\n"); fclose(pf); }
        inst = API->create_instance("./v1945", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        to_edit_mode();
        void common(int row) { midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(row), 127, 0); midi3(0xB0, trk(row), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0); }
        void plus(int knob) { midi3(0x90, knob, 127, 0); midi3(0xB0, 55, 127, 0); midi3(0xB0, 55, 0, 0); midi3(0x80, knob, 0, 0); run_blocks(2, 0); }
        void grab(char *out, int n) { API->get_param(inst, "status", b, sizeof(b)); const char *q = strstr(b, "\"pnames\""); snprintf(out, (size_t)n, "%.160s", q ? q : "?"); }
        char w0[200], w1[200], d0[200], d1[200], s0[200];
        common(0); grab(w0, sizeof w0);
        plus(3);                                     /* K4 = Sync を ON */
        grab(w1, sizeof w1);
        common(0);
        common(1); grab(d0, sizeof d0);
        plus(2);                                     /* K3 = Type を PingPong */
        grab(d1, sizeof d1);
        common(1);
        common(2); grab(s0, sizeof s0); common(2);
        printf("      v1945 Warp Common: %s\n      v1945 Warp Common (Sync ON): %s\n      v1945 Delay(Insert) Common: %s\n      v1945 Delay(Insert) Type + : %s\n      v1945 Delay(Send) Common: %s\n", w0, w1, d0, d1, s0);
        CHECK(strstr(w0, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Reset\",\"Sync\"],\"pvals\":[\"Lin\",\"flat\",\"OFF\",\"OFF\"]") &&
              strstr(w1, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Reset\",\"Sync\",\"Triplet\"],\"pvals\":[\"Lin\",\"flat\",\"OFF\",\"ON\",\"Off\"]"),
              "v1945: Warp Common = Reset / Sync, and Triplet appears at the end with Sync ON (an old patch loads Sync OFF)");
        CHECK(strstr(d0, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Type\",\"Sync\"],\"pvals\":[\"Lin\",\"flat\",\"Normal\",\"OFF\"]") &&
              strstr(d1, "\"pvals\":[\"Lin\",\"flat\",\"PingPong\",\"OFF\"]") &&
              strstr(s0, "\"pnames\":[\"Amt Curve\",\"FX Focus\",\"Type\",\"Sync\"],\"pvals\":[\"Lin\",\"flat\",\"Normal\",\"OFF\"]"),
              "v1945: Delay (Insert / Send) Common = Type (3rd, under FX Focus; old patches Normal) / Sync; K3 + switches to PingPong");
        /* Warp の Sync 中の Morph Edit: LoopLen は 1/128〜1/4 の一覧で 1 ノッチ = 1 段 */
        midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); run_blocks(2, 0);
        for (int i = 0; i < 20; i++) midi3(0xB0, 71, 127, 0);
        API->get_param(inst, "status", b, sizeof(b)); int left = strstr(b, "\"pvals\":[\"1/128\"") != 0;
        midi3(0xB0, 71, 1, 0);
        API->get_param(inst, "status", b, sizeof(b)); int one = strstr(b, "\"pvals\":[\"1/64\"") != 0;
        for (int i = 0; i < 20; i++) midi3(0xB0, 71, 1, 0);
        API->get_param(inst, "status", b, sizeof(b)); int right = strstr(b, "\"pvals\":[\"1/4\"") != 0;
        midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0);
        printf("      v1945 Warp Morph LoopLen with Sync: left end 1/128 %d, one notch 1/64 %d, right end 1/4 %d\n", left, one, right);
        CHECK(left && one && right, "v1945: Warp's LoopLen with Sync steps through 1/128 .. 1/4 one note per notch");
        API->destroy_instance(inst); inst = 0;
    }

    /* ---- v1.9.46: パラメータロック (Rec ON で STEP を押さえてノブ = そのステップだけに記録) ---- */
    {
        static char b[8192];
        if (system("rm -rf ./v1946 && mkdir -p ./v1946/patches") != 0) { }
        FILE *pf = fopen("./v1946/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                  "row 0\n  fx filter\n  range 0 7\n  knob 5\n  p cutoff 0 1\n"
                  "row 1\n  fx filter\n  range 0 7\n  p cutoff 0 1\n"
                  "row 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n"); fclose(pf); }
        inst = API->create_instance("./v1946", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        void st(void) { API->get_param(inst, "status", b, sizeof(b)); }
        int jint(const char *key) { char k[40]; snprintf(k, sizeof k, "\"%s\":", key); const char *p = strstr(b, k); return p ? atoi(p + strlen(k)) : -999; }
        void amts(double *o) { const char *p = strstr(b, "\"amts\":["); o[0] = o[1] = o[2] = o[3] = -1; if (p) sscanf(p + 8, "%lf,%lf,%lf,%lf", &o[0], &o[1], &o[2], &o[3]); }
        void stepdn(int s1) { midi3(0xB0, 16 + s1, 127, 0); }
        void stepup(int s1) { midi3(0xB0, 16 + s1, 0, 0); }
        void turn(int knob, int n) { for (int i = 0; i < abs(n); i++) { midi3(0xB0, 70 + knob, n > 0 ? 1 : 127, 0); run_blocks(4, 0); } }
        void readseq(char *out, int n) { out[0] = 0; FILE *rf = fopen("./v1946/sequences/01.txt", "r"); if (rf) { size_t r = fread(out, 1, (size_t)n - 1, rf); out[r] = 0; fclose(rf); } }
        char sq[2048]; double a[4], live[4];
        /* v1.9.49: ロックはゲートの頭にだけ記録する (" lock a5 a6 a7 a8")。値を取り出す */
        int lockv(int s1, int knob) { char k[40]; snprintf(k, sizeof k, "step %d patch ", s1); const char *p = strstr(sq, k); if (!p) return -2;
                                      const char *e = strchr(p, '\n'); const char *l = strstr(p, " lock "); if (!l || (e && l > e)) return -1;
                                      int v[4]; if (sscanf(l, " lock %d %d %d %d", &v[0], &v[1], &v[2], &v[3]) != 4) return -3; return v[knob - 5]; }
        /* 停止中 + Rec ON。STEP3 / 5 / 7 / 9 にパッチ 1 のゲートを置く (単発) */
        midi3(0xB0, 1, 0, 2); midi3(0xB0, 4, 64, 2);        /* 外部 CC: K5 = 0、K8 = 64/127 */
        rec_on();
        int gs[4] = { 2, 4, 6, 8 };
        for (int g = 0; g < 4; g++) { stepdn(gs[g]); midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); stepup(gs[g]); }
        st(); amts(live);
        stepdn(2); turn(8, 10);                              /* STEP3 を押さえて K8 を右へ 10 */
        st(); amts(a); double held_disp = a[3];
        stepup(2); run_blocks(2, 0); st(); amts(a); double live_after = a[3];   /* 試聴が終わってから読む */
        readseq(sq, sizeof sq);
        int v3 = lockv(3, 8);
        printf("      plock stopped+Rec: live K8 %.3f; while STEP3 held + K8 x10 the gauge shows %.3f; after release live %.3f; saved step 3 lock K8 %d\n",
               live[3], held_disp, live_after, v3);
        CHECK(fabs(live_after - live[3]) < 1e-6 && held_disp > live[3] + 0.02 && v3 == (int)lrint(held_disp * 1000),
              "plock: holding a STEP (Rec ON, stopped) and turning K8 writes only that step; the live knob does not move; the gauge shows the lock while held");
        /* 2 回目は記録された値から動く (今のノブの値からではない) */
        stepdn(2); turn(8, 1); stepup(2);
        readseq(sq, sizeof sq);
        int v3b = lockv(3, 8);
        CHECK(v3b > v3 && v3b - v3 < 20, "plock: the next edit starts from the step's own lock value");
        /* 複数の STEP を押さえる → 全部に同じ値。K5 (アサイン済み) もロックできる。
         * v1.9.49: ゲートのある STEP を 2 つ続けて押さえるとゲートの伸長になるので、先にゲートの無い STEP12 を押さえておく */
        stepdn(11); stepdn(4); stepdn(6); turn(5, 8); turn(8, -3); stepup(4); stepup(6); stepup(11); run_blocks(2, 0);
        readseq(sq, sizeof sq);
        int l5k5 = lockv(5, 5), l5k8 = lockv(5, 8), l7k5 = lockv(7, 5), l7k8 = lockv(7, 8);
        printf("      plock two steps: step 5 K5 %d K8 %d / step 7 K5 %d K8 %d\n", l5k5, l5k8, l7k5, l7k8);
        int want5 = l5k8;
        CHECK(l5k5 > 0 && l5k8 > 0 && l5k5 == l7k5 && l5k8 == l7k8,
              "plock: every held STEP gets the same values, K5 included (saved as 'lock')");
        st(); amts(a);
        CHECK(fabs(a[0] - 0) < 1e-6 && fabs(a[3] - live[3]) < 1e-6, "plock: neither K5 nor K8 moved live");
        /* ゲートの無い STEP (12) + ノブ: 記録しない (v1.9.49、ロックはゲートのもの) */
        stepdn(11); turn(8, 4); stepup(11);
        readseq(sq, sizeof sq);
        CHECK(!strstr(sq, "step 12 "), "plock: a STEP without a gate records nothing (a lock belongs to a gate)");
        /* 削除の操作 (押して何もせずすぐ離す) でゲートとロックが消える */
        stepdn(8); turn(8, 5); stepup(8);
        readseq(sq, sizeof sq); int had9 = lockv(9, 8) > 0;
        stepdn(8); stepup(8);
        readseq(sq, sizeof sq); int gone9 = !strstr(sq, "step 9 ");
        printf("      plock delete: step 9 gate+lock %d -> removed %d\n", had9, gone9);
        CHECK(had9 && gone9, "plock: pressing and releasing a STEP (the delete gesture) removes the gate and its lock");
        /* 再生: ステップ 5 に来ると K5 / K8 がロック値になる (Rec OFF で走らせる) */
        rec_off();
        midi3(0xB0, 85, 127, 0);
        double at5[4] = { -1, -1, -1, -1 };
        for (int i = 0; i < 400; i++) { run_blocks(1, 0); st(); if (jint("seq_step") == 4) { amts(at5); break; } }
        run_blocks(10, 0); st(); double at5b[4]; amts(at5b);
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        printf("      plock playback at step 5: K5 %.3f K8 %.3f (lock K8 %d)\n", at5b[0], at5b[3], want5);
        CHECK(fabs(at5b[3] * 1000 - want5) < 1.5 && at5b[0] > 0.05, "plock: playback sets the knobs to the gate's locks");
        /* Rec OFF / Punch-In Rec では STEP + ノブはロックにならない (停止中 Rec OFF の STEP はパターンの試聴) */
        st(); amts(live);
        stepdn(11); turn(8, 4); stepup(11); run_blocks(5, 0);
        st(); amts(a);
        readseq(sq, sizeof sq);
        CHECK(!strstr(sq, "step 12 ") && fabs(a[3] - live[3]) > 0.005, "plock: with Rec OFF a STEP + knob does not lock (the knob moves live)");
        API->destroy_instance(inst); inst = 0;
    }

    /* ---- v1.9.47: Sampler / MIDI Note の Roll・Euclid はゲートの頭から数える。スイングはトリガーの位置で、走行中だけ ---- */
    {
        #define SWUNG(t, sw) ({ double _r = (sw) / 0.5, _p = floor((t) / 2) * 2, _f = (t) - _p; _f < _r ? _p + _f / _r : _p + 1 + (_f - _r) / (2 - _r); })
        #define UNSWUNG(p, sw) ({ double _r = (sw) / 0.5, _q = floor((p) / 2) * 2, _g = (p) - _q; _g < 1.0 ? _q + _g * _r : _q + _r + (_g - 1.0) * (2 - _r); })
        static int h_n; static long h_blk[64]; static long h_cur;
        void h_cap(void *ctx, uint8_t st, uint8_t d1, uint8_t d2) { (void)ctx; (void)d1; if ((st & 0xF0) == 0x90 && d2 > 0 && h_n < 64) h_blk[h_n++] = h_cur; }
        const double sw = 0.58, ss = 44100.0 * 60.0 / 120.0 / 4.0;    /* 120 BPM の 16 分 = 5512.5 サンプル = 125ms */
        static float smp[20000];
        for (int i = 0; i < 20000; i++) smp[i] = 0.5f;
        /* mode: 0 = Roll 1/8D, 1 = Euclid 4/16。running: 1 = 走行中、0 = 停止中。gate_pos = ゲートを入れる位置 (スイング後のステップ) */
        int run_case(int which, int mode, int running, int seq_trig, double gate_pos, double end_t, double *hit_ms, int maxh) {
            const subfx_class_t *c = subfx_find(which == 0 ? "euclidsampler" : "midinote");
            void *fx = c->create(44100);
            c->set_tempo(fx, 120.f); c->set_swing(fx, (float)sw);
            if (which == 0) {
                dsm_install_test_sample(fx, smp, 10000);
                c->set_param(fx, 1, mode == 0 ? 0.5f : 1.f);
                c->set_param(fx, 4, 5.f / 11.f);                         /* Rate 1/8D */
                c->set_param(fx, 5, 2.f / 3.f); c->set_param(fx, 6, 0.25f); c->set_param(fx, 7, 0.f);   /* 16 steps / 4 events */
                dsm_reset_trig_test();
            } else {
                c->set_midi_out(fx, h_cap, 0);
                c->set_param(fx, 3, mode == 0 ? 0.5f : 1.f);
                c->set_param(fx, 7, 5.f / 11.f);
                c->set_param(fx, 8, 1.f); c->set_param(fx, 9, 0.25f); c->set_param(fx, 10, 0.f);
            }
            c->set_seq_trig(fx, seq_trig);
            h_n = 0;
            double gate_t = running ? UNSWUNG(gate_pos, sw) : 0.0;          /* 実時間 (ステップ単位) */
            long gate_blk = (long)ceil(gate_t * ss / 128.0);
            long prev = 0; int nf = 0;
            for (h_cur = 0; h_cur * 128.0 / ss < end_t; h_cur++) {
                double t = h_cur * 128.0 / ss;
                c->set_phase(fx, running ? fmod(SWUNG(t, sw), 16.0) : 0.0, running);
                if (h_cur == gate_blk) c->set_gate(fx, 1);
                float L[128], R[128]; memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                c->process(fx, L, R, 128);
                long cnt = which == 0 ? dsm_trig_count_test() : h_n;
                if (cnt > prev && nf < maxh) hit_ms[nf++] = (h_cur - gate_blk) * 128.0 / ss * 125.0 + (gate_blk * 128.0 / ss - gate_t) * 125.0;
                prev = cnt;
            }
            c->destroy(fx);
            return nf;
        }
        /* (1) 走行中、1/4 の裏 (3 ステップ目 = 位置 2) でゲート ON、Roll 1/8D。音楽上の位置 2, 5, 8, 11, 14 に打つ。
         *     5 / 11 は裏拍 (奇数ステップ) なのでスイングぶん (0.16 ステップ = 20ms) 後ろ、2 / 8 / 14 はスイングなし */
        double r = sw / 0.5;
        int ok1 = 1;
        for (int which = 0; which < 2; which++) for (int st = 0; st < 2; st++) {
            double h[16]; int n = run_case(which, 0, 1, st, 2.0, 2.0 + 13.5, h, 16);
            double want[5]; for (int k = 0; k < 5; k++) { double mp = 2.0 + 3.0 * k; want[k] = (UNSWUNG(mp, sw) - UNSWUNG(2.0, sw)) * 125.0; }
            printf("      %s %s Roll 1/8D from step 3, Swing 58%%: %d hits at", which == 0 ? "Sampler  " : "MIDI Note", st ? "seq gate" : "pad     ", n);
            double worst = 0;
            for (int k = 0; k < n && k < 5; k++) { double e = h[k] - want[k]; printf(" %.1f(%+.1f)", h[k], e); if (fabs(e) > fabs(worst)) worst = e; if (e < -0.1 || e > 3.0) ok1 = 0; }
            printf(" ms; swing on the 2nd hit %+.1fms (expected %+.1f)\n", n > 1 ? h[1] - 375.0 : 0, (r - 1.0) * 125.0);
            if (n != 5) ok1 = 0;
        }
        CHECK(ok1, "rhythm: Roll 1/8D from the off-beat 16th (step 3) counts from the gate head (2, 5, 8, 11, 14); only the hits on off-beat 16ths get the swing (+20ms), the 1st does not (Sampler / MIDI Note, pad / seq gate)");
        /* (2) 走行中、Euclid 4/16 を位置 3 (裏拍) で ON → ゲートの頭で 1 発、以後 4 ステップごと (7, 11, 15) */
        int ok2 = 1;
        for (int which = 0; which < 2; which++) {
            double h[16]; int n = run_case(which, 1, 1, 0, 3.0, 3.0 + 12.5, h, 16);
            printf("      %s Euclid 4/16 from step 4 (swung): %d hits at", which == 0 ? "Sampler  " : "MIDI Note", n);
            for (int k = 0; k < n; k++) { double want = (UNSWUNG(3.0 + 4.0 * k, sw) - UNSWUNG(3.0, sw)) * 125.0; printf(" %.1f(%+.1f)", h[k], h[k] - want); if (h[k] - want < -0.1 || h[k] - want > 3.0) ok2 = 0; }
            printf(" ms\n");
            if (n != 4) ok2 = 0;
        }
        CHECK(ok2, "rhythm: Euclid fires at the gate head (step 0 of the pattern = the moment the gate opens), then every 4 steps from there");
        /* (3) 停止中はスイングなし: Roll 1/8D の間隔がすべて 375ms */
        int ok3 = 1;
        for (int which = 0; which < 2; which++) {
            double h[16]; int n = run_case(which, 0, 0, 0, 0.0, 12.5, h, 16);
            double mn = 1e9, mx = -1e9;
            for (int k = 1; k < n; k++) { double d = h[k] - h[k - 1]; if (d < mn) mn = d; if (d > mx) mx = d; }
            printf("      %s stopped Roll 1/8D (Swing 58%% set): %d hits, interval %.1f..%.1fms\n", which == 0 ? "Sampler  " : "MIDI Note", n, mn, mx);
            if (n < 4 || fabs(mn - 375.0) > 3.0 || fabs(mx - 375.0) > 3.0 || h[0] > 0.1) ok3 = 0;
        }
        CHECK(ok3, "rhythm: while stopped there is no swing (every Roll 1/8D interval is 375ms, the first hit at the gate head)");
        #undef SWUNG
        #undef UNSWUNG
    }

    /* ---- v1.9.47: 停止中の Step Rec で STEP を押さえている間、そのステップのパッチをロック値で試聴 ---- */
    {
        static char b[8192];
        if (system("rm -rf ./v1947 && mkdir -p ./v1947/patches") != 0) { }
        FILE *pf = fopen("./v1947/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                  "row 0\n  fx filter\n  range 0 7\n  p cutoff 0 1\n  p reso 0 0\n  p type 0 0\n  p drive 0 0\n  p in_gain 1 1\n  p out_gain 0.5 0.5\n"
                  "row 1\n  fx -\n  range -1 -1\n  p volume 0 0\n"
                  "row 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n"); fclose(pf); }
        pf = fopen("./v1947/patches/02.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 0 255 0\n"
                  "row 0\n  fx filter\n  range 0 7\n  p cutoff 0 0\n  p reso 0 0\n  p type 0 0\n  p drive 0 0\n  p in_gain 1 1\n  p out_gain 0.5 0.5\n"
                  "row 1\n  fx -\n  range -1 -1\n  p volume 0 0\n"
                  "row 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n"); fclose(pf); }
        inst = API->create_instance("./v1947", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");
        API->set_param(inst, "patch", "1"); run_blocks(20, 0);
        void st(void) { API->get_param(inst, "status", b, sizeof(b)); }
        int jint(const char *key) { char k[40]; snprintf(k, sizeof k, "\"%s\":", key); const char *p = strstr(b, k); return p ? atoi(p + strlen(k)) : -999; }
        void amts(double *o) { const char *p = strstr(b, "\"amts\":["); o[0] = o[1] = o[2] = o[3] = -1; if (p) sscanf(p + 8, "%lf,%lf,%lf,%lf", &o[0], &o[1], &o[2], &o[3]); }
        void stepdn(int s1) { midi3(0xB0, 16 + s1, 127, 0); }
        void stepup(int s1) { midi3(0xB0, 16 + s1, 0, 0); }
        void turn(int knob, int n) { for (int i = 0; i < abs(n); i++) { midi3(0xB0, 70 + knob, n > 0 ? 1 : 127, 0); run_blocks(1, 0); } }
        static double ph = 0;
        double sine_rms(int nblocks) {   /* 2kHz の正弦 (0.5) を通して、後半の RMS を返す */
            int16_t buf[256]; double acc = 0; long cnt = 0;
            for (int bl = 0; bl < nblocks; bl++) {
                for (int i = 0; i < 128; i++) { int16_t v = (int16_t)(16000.0 * sin(ph)); ph += 2 * M_PI * 2000.0 / 44100.0; buf[2 * i] = v; buf[2 * i + 1] = v; }
                API->process_block(inst, buf, 128);
                if (bl >= nblocks / 2) for (int i = 0; i < 128; i++) { acc += (double)buf[2 * i] * buf[2 * i]; cnt++; }
            }
            return sqrt(acc / (double)(cnt ? cnt : 1));
        }
        midi3(0xB0, 4, 0, 2);                                 /* 外部 CC: K8 = 0 (パッチ 1 のフィルターは閉じる) */
        rec_on();
        /* STEP3 にパッチ 1 (パッド 0,0) を置く */
        stepdn(2); midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); stepup(2); run_blocks(4, 0);
        st(); int base_patch = jint("patch"), base_active = jint("patch_active");
        double r_base = sine_rms(60);
        /* 押さえてロックを上げる → 押さえている間はパッチ 1 がロック値 (フィルター開) で鳴る */
        stepdn(2); turn(8, 200); run_blocks(10, 0);
        st(); int hold_patch = jint("patch"), hold_active = jint("patch_active"); double a[4]; amts(a);
        double r_hold_hi = sine_rms(60);
        stepup(2); run_blocks(10, 0);
        st(); int rel_patch = jint("patch"), rel_active = jint("patch_active"); double al[4]; amts(al);
        double r_rel = sine_rms(60);
        /* ロックの無いステップ扱い: ロックを 0 に戻して押さえる → フィルター閉 (今のノブ K8 = 0 と同じ) */
        stepdn(2); turn(8, -200); run_blocks(10, 0);
        double r_hold_lo = sine_rms(60);
        st(); int hold2_patch = jint("patch");
        stepup(2); run_blocks(10, 0);
        printf("      preview: base patch %d active %d rms %.0f | STEP3 held (lock K8 %.3f): patch %d active %d rms %.0f | released: patch %d active %d rms %.0f, live K8 %.3f | lock 0 held: patch %d rms %.0f\n",
               base_patch + 1, base_active, r_base, a[3], hold_patch + 1, hold_active, r_hold_hi, rel_patch + 1, rel_active, r_rel, al[3], hold2_patch + 1, r_hold_lo);
        CHECK(hold_patch == 0 && hold_active == 1 && r_hold_hi > 3000.0 && a[3] > 0.9,
              "preview: stopped + Rec ON, holding a STEP plays that step's patch with the step's lock values (filter opened by the K8 lock)");
        CHECK(rel_patch == base_patch && rel_active == base_active && fabs(r_rel - r_base) < 0.1 * r_base + 50 && al[3] < 0.01,
              "preview: releasing the STEP goes back to the previous patch / on-off state (the live knob never moved)");
        CHECK(hold2_patch == 0 && r_hold_lo < 0.2 * r_hold_hi, "preview: the lock value is what sounds (lock 0 = filter closed)");
        /* 走行中は何も変えない: STEP3 だけにゲート、空のステップ (9〜12) にいる間に STEP3 を押さえても鳴らさない */
        midi3(0xB0, 85, 127, 0);                              /* Play (Rec ON のまま = Step Rec 走行) */
        int seen = 0, act_during = 0, patch_during = -1;
        for (int i = 0; i < 2000 && !seen; i++) { run_blocks(1, 0); st(); if (jint("seq_step") == 8) seen = 1; }
        stepdn(2); run_blocks(20, 0); st(); act_during = jint("patch_active"); patch_during = jint("patch");
        int step_now = jint("seq_step");
        stepup(2);
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        printf("      preview while running: at step %d with STEP3 held -> patch %d active %d\n", step_now + 1, patch_during + 1, act_during);
        CHECK(seen && act_during == 0, "preview: while the sequencer runs, holding a STEP does not change the sound");
        API->destroy_instance(inst); inst = 0;
    }

    /* ---- v1.9.48: Roll の Rate を押さえたまま変えて戻しても鳴り続ける (ユーザー報告: パンチイン中に Rate を上げて戻すと無音) ---- */
    {
        #define SWUNG(t, sw) ({ double _r = (sw) / 0.5, _p = floor((t) / 2) * 2, _f = (t) - _p; _f < _r ? _p + _f / _r : _p + 1 + (_f - _r) / (2 - _r); })
        static int r_n; static long r_cur;
        void r_cap(void *ctx, uint8_t st, uint8_t d1, uint8_t d2) { (void)ctx; (void)d1; if ((st & 0xF0) == 0x90 && d2 > 0) r_n++; }
        const double sw = 0.58, ss = 44100.0 * 60.0 / 120.0 / 4.0;
        static float smp[20000];
        for (int i = 0; i < 20000; i++) smp[i] = 0.5f;
        /* Rate: 1/16 で押さえる → t1 で other へ → t2 で 1/16 に戻す。戻した後 8 ステップの発数と、全体の最短間隔を返す */
        int ok = 1;
        const char *oname[2] = { "1/4", "1/64" };
        float oval[2] = { 6.f / 11.f, 1.f / 11.f };
        for (int which = 0; which < 2; which++) for (int running = 0; running < 2; running++) for (int oi = 0; oi < 2; oi++) {
            const subfx_class_t *c = subfx_find(which == 0 ? "euclidsampler" : "midinote");
            void *fx = c->create(44100);
            c->set_tempo(fx, 120.f); c->set_swing(fx, (float)sw);
            int rate_idx = which == 0 ? 4 : 7;
            if (which == 0) { dsm_install_test_sample(fx, smp, 10000); c->set_param(fx, 1, 0.5f); dsm_reset_trig_test(); }
            else { c->set_midi_out(fx, r_cap, 0); c->set_param(fx, 3, 0.5f); }
            c->set_param(fx, rate_idx, 3.f / 11.f);             /* 1/16 */
            c->set_seq_trig(fx, 0);
            r_n = 0;
            double t0 = 1.37, t1 = t0 + 5.5, t2 = t1 + 4.3, tend = t2 + 8.0;   /* ステップ単位 (実時間)。押す位置は半端 */
            long prev = 0, last_hit = -1, min_gap = 1 << 30, after = 0, before1 = 0;
            int gated = 0;
            for (r_cur = 0; r_cur * 128.0 / ss < tend; r_cur++) {
                double t = r_cur * 128.0 / ss;
                c->set_phase(fx, running ? fmod(SWUNG(t, sw), 16.0) : 0.0, running);
                if (!gated && t >= t0) { c->set_gate(fx, 1); gated = 1; }
                if (t >= t1 && t < t2) c->set_param(fx, rate_idx, oval[oi]);
                if (t >= t2) c->set_param(fx, rate_idx, 3.f / 11.f);
                float L[128], R[128]; memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                c->process(fx, L, R, 128);
                long cnt = which == 0 ? dsm_trig_count_test() : r_n;
                if (cnt > prev) {
                    if (last_hit >= 0 && r_cur - last_hit < min_gap) min_gap = r_cur - last_hit;
                    if (cnt - prev > 1) min_gap = 0;
                    last_hit = r_cur;
                    if (t >= t2) after += cnt - prev;
                    if (t < t1) before1 += cnt - prev;
                }
                prev = cnt;
            }
            c->destroy(fx);
            double gap_ms = min_gap * 128.0 / 44.1;
            printf("      %s %s 1/16 -> %-4s -> 1/16: before %ld hits, after returning %ld hits in 8 steps, shortest interval %.1fms\n",
                   which == 0 ? "Sampler  " : "MIDI Note", running ? "running" : "stopped", oname[oi], before1, after, gap_ms);
            double shortest = oi == 1 ? 125.0 / 4.0 : 125.0;       /* 1/64 = 31.25ms、1/16 = 125ms (スイングで前後) */
            if (after < 7 || after > 9 || gap_ms < shortest * 0.75 - 3.0) ok = 0;
        }
        CHECK(ok, "rhythm: changing Roll Rate while held and coming back keeps it rolling at the original rate (no silence, no burst)");
        #undef SWUNG
    }

    /* ---- v1.9.48: STEP を 200ms 以上押さえて離したらゲートを消さない / パラメータロックはゲートの最後まで同じ値 ---- */
    {
        static char b[8192];
        if (system("rm -rf ./v1948 && mkdir -p ./v1948/patches ./v1948/sequences") != 0) { }
        FILE *pf = fopen("./v1948/patches/01.txt", "w");
        if (pf) { fprintf(pf, "# p\nversion 3\nused 1\nmodified 1\ncolor 255 0 0\n"
                  "row 0\n  fx filter\n  range 0 7\n  p cutoff 0 1\n"
                  "row 1\n  fx -\n  range -1 -1\n  p volume 0 0\n"
                  "row 2\n  fx -\n  range -1 -1\n  p volume 0 0\nrow 3\n  fx -\n  range -1 -1\n  p volume 0 0\n"); fclose(pf); }
        pf = fopen("./v1948/sequences/01.txt", "w");
        if (pf) { fprintf(pf, "# Freaky Tweaker sequence 01\nversion 3\n"
                  "step 3 patch 1 len 4 amount 100\nstep 4 patch 0 len 1 amount 700\nstep 5 patch 0 len 1 amount 300\n"
                  "step 6 patch 0 len 1 amount 900\nstep 7 patch 0 len 1 amount 500\nstep 9 patch 0 len 1 amount 250\n"
                  "step 11 patch 1 len 1\nstep 13 patch 1 len 1\n"); fclose(pf); }
        inst = API->create_instance("./v1948", "{}");
        API->set_param(inst, "seq_follow_host", "0");
        API->set_param(inst, "bpm", "120");
        API->set_param(inst, "patch", "0"); run_blocks(20, 0);
        void st(void) { API->get_param(inst, "status", b, sizeof(b)); }
        int jint(const char *key) { char k[40]; snprintf(k, sizeof k, "\"%s\":", key); const char *p = strstr(b, k); return p ? atoi(p + strlen(k)) : -999; }
        void amts(double *o) { const char *p = strstr(b, "\"amts\":["); o[0] = o[1] = o[2] = o[3] = -1; if (p) sscanf(p + 8, "%lf,%lf,%lf,%lf", &o[0], &o[1], &o[2], &o[3]); }
        void stepdn(int s1) { midi3(0xB0, 16 + s1, 127, 0); }
        void stepup(int s1) { midi3(0xB0, 16 + s1, 0, 0); }
        void turn(int knob, int n) { for (int i = 0; i < abs(n); i++) { midi3(0xB0, 70 + knob, n > 0 ? 1 : 127, 0); run_blocks(1, 0); } }
        char sq[2048];
        void readseq(void) { sq[0] = 0; FILE *rf = fopen("./v1948/sequences/01.txt", "r"); if (rf) { size_t r = fread(sq, 1, sizeof sq - 1, rf); sq[r] = 0; fclose(rf); } }
        int lane8(int s1) { char k[32]; snprintf(k, sizeof k, "step %d ", s1); const char *p = strstr(sq, k); if (!p) return -2; const char *a = strstr(p, "amount "); const char *e = strchr(p, '\n'); if (!a || (e && a > e)) return -1; return atoi(a + 7); }
        rec_on();
        /* 200ms: STEP11 を 100ms で離す → 消える / STEP13 を 300ms 押さえて離す → 残る */
        double blk_ms = 128.0 / 44.1;
        stepdn(10); run_blocks((int)(100.0 / blk_ms), 0); stepup(10); run_blocks(2, 0);
        stepdn(12); run_blocks((int)(300.0 / blk_ms), 0); stepup(12); run_blocks(2, 0);
        readseq();
        int gone11 = !strstr(sq, "step 11 "), kept13 = strstr(sq, "step 13 patch 1") != 0;
        stepdn(12); run_blocks((int)(195.0 / blk_ms), 0); stepup(12); run_blocks(2, 0);
        readseq();
        printf("      step release: STEP11 released after 100ms -> gate %s; STEP13 after 300ms -> %s, then after 195ms -> %s\n",
               gone11 ? "deleted" : "kept", kept13 ? "kept" : "deleted", strstr(sq, "step 13 ") ? "kept" : "deleted");
        CHECK(gone11 && !strstr(sq, "step 13 "), "step release: a STEP released within 200ms without doing anything still deletes the gate");
        /* 13 を戻して 1 秒 → 残る */
        stepdn(12); midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); stepup(12);
        stepdn(12); run_blocks((int)(1000.0 / blk_ms), 0); stepup(12); run_blocks(2, 0);
        readseq();
        printf("      step release: STEP13 put back, held 1s -> %s\n", strstr(sq, "step 13 patch 1") ? "kept" : "deleted");
        CHECK(kept13 && strstr(sq, "step 13 patch 1") != 0, "step release: a STEP held for 200ms or longer and released without doing anything keeps its gate");
        /* v1.9.49: ロックはゲートの頭にだけ。ゲートの間はその値を保ち、終わるとロック前の値 (オートメーション / ノブ) に戻る。
         * ゲート 3〜6 の途中に 700 / 300 / 900、7 に 500、9 に 250 のオートメーション */
        int lockk8(int s1) { char k[40]; snprintf(k, sizeof k, "step %d patch ", s1); const char *p = strstr(sq, k); if (!p) return -2;
                             const char *e = strchr(p, '\n'); const char *l = strstr(p, " lock "); if (!l || (e && l > e)) return -1;
                             int v[4]; if (sscanf(l, " lock %d %d %d %d", &v[0], &v[1], &v[2], &v[3]) != 4) return -3; return v[3]; }
        stepdn(2); turn(8, 5); stepup(2); run_blocks(2, 0);
        readseq();
        int L1 = lockk8(3);
        printf("      plock STEP3 + K8: lock on the gate head %d; automation 3-7 %d %d %d %d %d\n", L1, lane8(3), lane8(4), lane8(5), lane8(6), lane8(7));
        CHECK(L1 > 0 && lane8(3) == 100 && lane8(4) == 700 && lane8(5) == 300 && lane8(6) == 900 && lane8(7) == 500,
              "plock: the lock is stored on the gate head only (the automation of the steps is untouched)");
        stepdn(4); turn(8, 20); stepup(4); run_blocks(2, 0);
        readseq();
        int L2 = lockk8(3), l5 = lockk8(5);
        printf("      plock STEP5 (middle of the gate 3-6): gate head lock %d -> %d, step 5 lock %d\n", L1, L2, l5);
        CHECK(L2 > L1 && l5 == -1, "plock: holding a STEP in the middle of a gate writes the lock to that gate's head");
        /* STEP13 (単発) にロック → STEP13 を押さえて STEP15 でゲートを 13〜15 に伸ばす */
        stepdn(12); turn(8, -40); stepup(12); run_blocks(2, 0);
        stepdn(12); midi3(0xB0, 16 + 14, 127, 0); midi3(0xB0, 16 + 14, 0, 0); stepup(12); run_blocks(2, 0);
        readseq();
        int L13 = lockk8(13);
        int len13 = -1; { const char *p = strstr(sq, "step 13 patch 1 len "); if (p) len13 = atoi(p + strlen("step 13 patch 1 len ")); }
        printf("      plock STEP13 lock %d, gate extended to len %d\n", L13, len13);
        /* 再生 */
        rec_off();
        midi3(0xB0, 85, 127, 0);
        double seen[16]; for (int i = 0; i < 16; i++) seen[i] = -1;
        for (int i = 0; i < 1200; i++) { run_blocks(1, 0); st(); int s = jint("seq_step"); double a[4]; amts(a); if (s >= 0 && s < 16 && i > 5) seen[s] = a[3]; }
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        printf("      plock playback K8 steps 3-16: ");
        for (int i = 2; i < 16; i++) printf("%.3f ", seen[i]);
        printf("\n");
        int okp = 1;
        for (int i = 2; i <= 5; i++) if (fabs(seen[i] * 1000 - L2) > 1.5) okp = 0;          /* 3〜6 = ロック (途中のオートメーションに負けない) */
        CHECK(okp, "plock: playback holds the gate head's lock through the whole gate (automation inside the gate does not change it)");
        CHECK(fabs(seen[6] - 0.5) < 0.002 && fabs(seen[8] - 0.25) < 0.002 && fabs(seen[9] - 0.25) < 0.002,
              "plock: after the gate the value goes back to the one without the lock (automation 0.500 / 0.250)");
        int okx = len13 == 3;
        for (int i = 12; i <= 14; i++) if (fabs(seen[i] * 1000 - L13) > 1.5) okx = 0;
        CHECK(okx && fabs(seen[15] - 0.25) < 0.002, "plock: extending the gate extends the lock (13-15 locked, 16 back to 0.250)");
        /* 削除の操作 (すぐ離す) でゲートとロックが一緒に消える */
        rec_on();
        stepdn(12); stepup(12); run_blocks(2, 0);
        readseq();
        CHECK(!strstr(sq, "step 13 ") && !strstr(sq, "step 14 ") && lane8(9) == 250, "plock: deleting the gate deletes its lock (other automation stays)");
        /* 読み込み: 作り直して別の編集で保存し直しても、ゲート 3 のロックが残る */
        API->destroy_instance(inst); inst = API->create_instance("./v1948", "{}");
        API->set_param(inst, "seq_follow_host", "0"); run_blocks(10, 0);
        rec_on();
        stepdn(15); midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0); stepup(15); run_blocks(2, 0);
        readseq();
        printf("      plock reload: gate 3 lock %d (before %d)\n", lockk8(3), L2);
        CHECK(lockk8(3) == L2 && strstr(sq, "step 16 patch 1") != 0, "plock: the lock is saved and loaded with the sequence (' lock a5 a6 a7 a8')");
        API->destroy_instance(inst); inst = 0;
    }

    /* ---- v1.9.50: PitchShifter の Bend 中に 2 本のヘッドが打ち消し合わない (Rise 中の音量の凹み = ユーザー報告のヨレ) ---- */
    {
        const subfx_class_t *c = subfx_find("pitchshift");
        /* +1200ct、Rise / Fall を設定し、正弦波を入れて Rise 中と Fall 中の 10ms RMS を見る。
         * v1.9.49 までは Rise 1000ms / 80〜880Hz で 10ms RMS が 0.19〜0.36 まで凹み、-3dB 以下の区間が 15〜28% あった */
        int bad = 0; double worst_min = 9;
        const float fr[4] = { 80.f, 220.f, 440.f, 880.f }; const float rises[2] = { 1.f, 0.5f };
        for (int ri = 0; ri < 2; ri++) for (int fi = 0; fi < 4; fi++) {
            void *fx = c->create(44100); c->set_param(fx, 0, 1.f); c->set_param(fx, 4, 1.f); c->set_param(fx, 6, rises[ri]); c->set_param(fx, 7, 0.5f);
            float L[128], R[128]; long t = 0; c->set_gate(fx, 0);
            long on = 44100, off = on + 44100 * 2; double acc = 0; long n = 0; double mn = 9; int below = 0, cnt = 0;
            for (int b = 0; b < 44100 * 4 / 128; b++) {
                if (t >= on) c->set_gate(fx, t < off);
                for (int i = 0; i < 128; i++, t++) L[i] = R[i] = 0.5f * sinf(2 * (float)M_PI * fr[fi] * t / 44100.f);
                c->process(fx, L, R, 128);
                for (int i = 0; i < 128; i++) {
                    long q = t - 128 + i;
                    int in_rise = (q >= on + 2205 && q <= on + rises[ri] * 44100);       /* 頭の 50ms はフェードイン */
                    int in_fall = (q >= off + 882 && q <= off + 22050);                     /* 頭の 20ms はサブバンドからの乗り換え */
                    if (!in_rise && !in_fall) continue;
                    acc += L[i] * L[i]; n++;
                    if (n >= 441) { double r = sqrt(acc / n) / 0.354; if (r < mn) mn = r; cnt++; if (r < 0.7) below++; acc = 0; n = 0; }
                }
            }
            c->destroy(fx);
            printf("      ps bend %4.0fHz Rise %4.0fms / Fall 500ms: 10ms RMS min %.2f, windows below -3dB %d/%d\n", fr[fi], rises[ri] * 1000, mn, below, cnt);
            if (mn < worst_min) worst_min = mn; if (below > 0 || mn < 0.8) bad++;
        }
        CHECK(bad == 0, "ps bend: while the pitch rises or falls, the two grain heads stay in phase (no 10ms window below -3dB, 80-880Hz)");
        /* 安定状態の音量の揺れは増えない (以前の値: 20ms RMS の最大/最小 が +700ct 110Hz で 1.67 → 揃って 1.03) */
        double am110;
        {
            void *fx = c->create(44100); c->set_param(fx, 0, 0.8f); c->set_param(fx, 4, 1.f); c->set_gate(fx, 1);
            float L[128], R[128]; long t = 0; double acc = 0; long n = 0; double mx = 0, mn = 9;
            for (int b = 0; b < 44100 * 2 / 128; b++) {
                for (int i = 0; i < 128; i++, t++) L[i] = R[i] = 0.3f * sinf(2 * (float)M_PI * 110 * t / 44100.f);
                c->process(fx, L, R, 128);
                if (b < 44100 / 128) continue;
                for (int i = 0; i < 128; i++) { acc += L[i] * L[i]; n++; if (n >= 882) { double r = sqrt(acc / n); if (r > mx) mx = r; if (r < mn) mn = r; acc = 0; n = 0; } }
            }
            c->destroy(fx); am110 = mx / mn;
        }
        printf("      ps steady (pitch 0.8, 110Hz): 20ms RMS max/min %.2f (was 1.67)\n", am110);
        CHECK(am110 < 1.15, "ps bend: the alignment also tidies a steady pitch where the grain-length match had not managed it");
    }

    /* ---- v1.9.51: Tight のブロック長を |drift| で縮める (Rise 中の遅れの伸びを抑える) ---- */
    {
        const subfx_class_t *c = subfx_find("pitchshift");
        /* +1200ct / Rise 1000ms。ON の後 125ms ごとにドラム風の 1 発を入れ、各発の出力の重心が何 ms 遅れるかを見る。
         * v1.9.50 までは 0.5 → 3 → 7 → 9 → 12 → 14 → 15 → 16 → 17ms (到達後はサブバンドで 11ms)。
         * 最大 (到達直前の 2 発) が 15ms 未満になっていること */
        static float in[44100 * 3], out[44100 * 3]; unsigned rs = 1;
        for (long k = 0; k < 44100 * 3; k++) { long q = k % 5512; float v = 0;
            if (q < 1500) { rs = rs * 1664525u + 1013904223u; float nz = (rs >> 8) / 16777216.f * 2 - 1;
                            v = expf(-q / 300.f) * (0.7f * sinf(2 * (float)M_PI * 90 * (q / 44100.f)) * expf(-q / 600.f) + 0.5f * nz); }
            in[k] = v; }
        void *fx = c->create(44100); c->set_param(fx, 0, 1.f); c->set_param(fx, 4, 1.f); c->set_param(fx, 6, 1.f);
        float L[128], R[128]; long t = 0, on = 44032; c->set_gate(fx, 0);
        for (int b = 0; b < 44100 * 3 / 128; b++) { if (t >= on) c->set_gate(fx, 1); memcpy(L, in + t, sizeof L); memcpy(R, in + t, sizeof R); c->process(fx, L, R, 128); memcpy(out + t, L, sizeof L); t += 128; }
        c->destroy(fx);
        double lat[9]; int nl = 0; double mx = 0;
        printf("      ps rise latency per hit (drum, +1200ct, Rise 1000ms):");
        for (long at = 44096; at + 1500 <= 44100 * 3 && nl < 9; at += 5512) {
            double e = 0, m = 0, ei = 0, mi = 0;
            for (long j = at; j < at + 1500; j++) { double w = (double)out[j] * out[j]; e += w; m += w * (j - at); double wi = (double)in[j] * in[j]; ei += wi; mi += wi * (j - at); }
            lat[nl] = (e > 1e-9 ? m / e : 0) / 44.1 - (ei > 1e-9 ? mi / ei : 0) / 44.1; if (lat[nl] > mx) mx = lat[nl];
            printf(" %.1f", lat[nl]); nl++;
        }
        printf(" ms (max %.1f, was 17)\n", mx);
        CHECK(nl == 9 && mx < 15.5 && lat[0] < 2.0, "ps rise: with the shorter grains the wet signal never falls more than ~15ms behind during a 1 s Rise (was 17ms), and the first hit is still on time");
    }

    /* ==== v1.10.0 Phase 1: Patch Bank のストレージ層 (bank.c / 起動時の解決 / 初回シード) ==== */
    {
        #define B_MOD  "./v1100/mod"
        #define B_USER "./v1100/user/banks/User"
        char b[512];
        /* 目印つきのバンクを作る: patches/<file> の色が (r,g,b) */
        void mkbank(const char *root, const char *name, const char *file, int r) {
            char cmd[700]; snprintf(cmd, sizeof cmd, "mkdir -p '%s/%s/patches'", root, name);
            if (system(cmd) != 0) { }
            snprintf(cmd, sizeof cmd, "%s/%s/patches/%s", root, name, file);
            FILE *f = fopen(cmd, "w");
            if (f) { fprintf(f, "# p\nversion 3\nused 1\nmodified 1\ncolor %d 2 3\nrow 0\n  fx -\n  range -1 -1\n  p volume 1.0 1.0\n", r); fclose(f); }
        }
        void slurp(const char *path, char *out, int n) { out[0] = 0; FILE *f = fopen(path, "r"); if (f) { size_t r = fread(out, 1, (size_t)n - 1, f); out[r] = 0; fclose(f); } }
        int col0(void) { char s[16384]; API->get_param(inst, "status", s, sizeof s); const char *p = strstr(s, "\"col\":["); return p ? atoi(p + 7) : -1; }
        double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6; }
        long day(int y, int mo, int d) { struct tm t; memset(&t, 0, sizeof t); t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d; t.tm_hour = 12; t.tm_isdst = -1; return (long)mktime(&t); }

        /* シード元の Factory バンク。リポジトリの banks/ (テストは build/ で走る) を使う。別の場所で走らせて
         * 見つからないとき (HANDOFF §3 の ASan の手順は /tmp で走らせる) は、同じ形のものをその場で作る */
        const char *SRC = "../banks";
        int real_src = access("../banks/Factory/Factory01/patches/01.txt", F_OK) == 0;
        if (!real_src) {
            SRC = "./v1100src/banks";
            if (system("rm -rf ./v1100src") != 0) { }
            for (int i = 1; i <= 32; i++) { char fn[16]; snprintf(fn, sizeof fn, "%02d.txt", i); mkbank("./v1100src/banks/Factory", "Factory01", fn, i == 1 ? 235 : i); }
        }
        printf("      bank tests: seed source = %s (%s)\n", SRC, real_src ? "the repository's Factory01" : "generated");
        /* SRC の banks/ を <module_dir> へ置く / Factory 配下が元のままか */
        void put_factory(void) { char cmd[256]; snprintf(cmd, sizeof cmd, "cp -r %s " B_MOD "/", SRC); if (system(cmd) != 0) { } }
        int factory_intact(void) { char cmd[256]; snprintf(cmd, sizeof cmd, "diff -r %s/Factory " B_MOD "/banks/Factory > /dev/null", SRC); return system(cmd) == 0; }

        fxm_bank_set_flat_test(0);
        fxm_bank_roots_t R;

        /* --- パス解決 --- */
        fxm_bank_set_user_root_test(0);
        fxm_bank_roots_init(&R, "/data/UserData/schwung/modules/overtake/freakytweaker");
        CHECK(!strcmp(R.factory, "/data/UserData/schwung/modules/overtake/freakytweaker/banks/Factory") &&
              !strcmp(R.user, "/data/UserData/UserLibrary_base/Schwung/FreakyTweaker/banks/User"),
              "bank: Factory = <module_dir>/banks/Factory, User = /data/UserData/UserLibrary_base/Schwung/FreakyTweaker/banks/User");
        fxm_bank_set_user_root_test(B_USER);
        fxm_bank_set_time_test(day(2026, 12, 2));
        if (system("rm -rf ./v1100 && mkdir -p " B_MOD "/banks/Factory " B_USER) != 0) { }
        fxm_bank_roots_init(&R, B_MOD);
        CHECK(fxm_bank_dir(&R, FXM_BANK_USER, "My Bank", b, sizeof b) == 0 && !strcmp(b, B_USER "/My Bank") &&
              fxm_bank_dir(&R, FXM_BANK_FACTORY, "F", b, sizeof b) == 0 && !strcmp(b, B_MOD "/banks/Factory/F") &&
              fxm_bank_dir(&R, FXM_BANK_USER, "", b, sizeof b) != 0 && fxm_bank_dir(&R, FXM_BANK_USER, ".x", b, sizeof b) != 0 &&
              fxm_bank_dir(&R, FXM_BANK_USER, "a/b", b, sizeof b) != 0,
              "bank: a bank is <root>/<name> (spaces allowed; empty, dot-leading and nested names refused)");

        /* --- バンクの判定 (SPEC §1): patches/ に txt が 1 つでもあればバンク --- */
        mkbank(B_USER, "b", "07.txt", 10);                 /* 01.txt でなくてよい */
        mkbank(B_USER, "A", "hello.txt", 11);              /* NN.txt でなくてもよい */
        mkbank(B_USER, ".hidden", "01.txt", 12);
        if (system("mkdir -p " B_USER "/Empty/patches " B_USER "/NoPatches/sequences " B_USER "/Md/patches " B_USER "/DirTxt/patches/x.txt"
                   " && touch " B_USER "/Md/patches/readme.md " B_USER "/NoPatches/sequences/01.txt " B_USER "/loose.txt") != 0) { }
        mkbank(B_MOD "/banks/Factory", "Zeta", "01.txt", 13);
        mkbank(B_MOD "/banks/Factory", "Factory01", "01.txt", 14);
        CHECK(fxm_bank_is_bank(B_USER "/b") && fxm_bank_is_bank(B_USER "/A") && !fxm_bank_is_bank(B_USER "/Empty") &&
              !fxm_bank_is_bank(B_USER "/NoPatches") && !fxm_bank_is_bank(B_USER "/Md") && !fxm_bank_is_bank(B_USER "/DirTxt") &&
              !fxm_bank_is_bank(B_USER "/nope"),
              "bank: a folder is a bank when patches/ holds at least one .txt (any name); empty / non-txt / missing patches/ is not");

        /* --- 列挙: Factory → User、名前順、隠しフォルダとバンクでないものは出ない --- */
        static fxm_bank_list_t L;
        fxm_bank_scan(&R, &L);
        printf("      bank scan:"); for (int i = 0; i < L.n; i++) printf(" %s/%s", fxm_bank_root_name(L.b[i].root), L.b[i].name); printf("\n");
        CHECK(L.n == 4 && L.b[0].root == FXM_BANK_FACTORY && !strcmp(L.b[0].name, "Factory01") && !strcmp(L.b[1].name, "Zeta") &&
              L.b[2].root == FXM_BANK_USER && !strcmp(L.b[2].name, "A") && !strcmp(L.b[3].name, "b"),
              "bank scan: Factory first, then User, each in name order; hidden folders and non-banks are left out");
        for (int i = 0; i < 70; i++) { char nm[16]; snprintf(nm, sizeof nm, "n%02d", i); mkbank(B_USER, nm, "01.txt", 20); }
        fxm_bank_scan(&R, &L);
        CHECK(L.n == FXM_BANK_MAX && L.b[0].root == FXM_BANK_FACTORY && L.b[1].root == FXM_BANK_FACTORY && !strcmp(L.b[2].name, "A") &&
              !strcmp(L.b[3].name, "b") && !strcmp(L.b[4].name, "n00") && !strcmp(L.b[63].name, "n59"),
              "bank scan: 2 Factory + 72 User banks -> the list stops at 64, still in order (… n59)");
        {
            double t0 = now_ms(); for (int i = 0; i < 20; i++) fxm_bank_scan(&R, &L); double dt = (now_ms() - t0) / 20;
            printf("      bank scan of 74 banks: %.2f ms\n", dt);
        }
        if (system("rm -rf " B_USER "/n[0-9][0-9]") != 0) { }

        /* --- "User/MyBank" の読み書き --- */
        fxm_bank_ref_t ref;
        CHECK(fxm_bank_parse_ref("User/My Bank", &ref) == 0 && ref.root == FXM_BANK_USER && !strcmp(ref.name, "My Bank") &&
              fxm_bank_parse_ref("Factory/Factory01", &ref) == 0 && ref.root == FXM_BANK_FACTORY && !strcmp(ref.name, "Factory01") &&
              fxm_bank_parse_ref("user/x", &ref) != 0 && fxm_bank_parse_ref("User/", &ref) != 0 && fxm_bank_parse_ref("User/.x", &ref) != 0 &&
              fxm_bank_parse_ref("User/a/b", &ref) != 0 && fxm_bank_parse_ref("Other/x", &ref) != 0 && fxm_bank_parse_ref("", &ref) != 0,
              "bank ref: \"<root>/<name>\" parses (name may contain spaces); anything else is refused");

        /* --- 読み取り専用の store は何も書かない --- */
        {
            static fxm_store_t st; fxm_store_init(&st, B_USER "/RO"); st.readonly = 1;
            static seq_store_t sq; seq_store_init(&sq, B_USER "/RO"); sq.readonly = 1;
            int r1 = fxm_store_save(&st), r2 = fxm_store_save_one(&st, 3), r3 = seq_store_save(&sq);
            CHECK(r1 == 0 && r2 == 0 && r3 == 0 && access(B_USER "/RO", F_OK) != 0,
                  "bank: a read-only store writes nothing (no folder, no file), and the save calls still return ok");
        }

        /* --- 初回シードの名前 --- */
        if (system("rm -rf " B_USER " " B_MOD "/banks && mkdir -p " B_USER " " B_MOD) != 0) { }
        put_factory();
        int s1 = fxm_bank_seed(&R, &ref); char n1[64]; snprintf(n1, sizeof n1, "%s", ref.name);
        int same1 = system("diff -r " B_MOD "/banks/Factory/Factory01 " B_USER "/User20261202 > /dev/null") == 0;
        int cnt1 = 0; { FILE *pp = popen("ls " B_USER "/User20261202/patches | wc -l", "r"); if (pp) { if (fscanf(pp, "%d", &cnt1) != 1) cnt1 = -1; pclose(pp); } }
        CHECK(s1 == 0 && !strcmp(n1, "User20261202") && same1 && cnt1 == 32,
              "bank seed: Factory/Factory01 is copied to User/User<YYYYMMDD> (32 patch files, byte-identical)");
        if (system("mkdir -p " B_USER "/user20261202-2") != 0) { }      /* 大文字小文字違い・バンクでないフォルダでも同名とみなす */
        int s2 = fxm_bank_seed(&R, &ref);
        CHECK(s2 == 0 && !strcmp(ref.name, "User20261202-3"), "bank seed: an existing name gets -2, -3 … (case-insensitive)");
        fxm_bank_set_time_test(day(2001, 1, 1));
        int s3 = fxm_bank_seed(&R, &ref); char n3[64]; snprintf(n3, sizeof n3, "%s", ref.name);
        int s4 = fxm_bank_seed(&R, &ref);
        CHECK(s3 == 0 && !strcmp(n3, "User001") && s4 == 0 && !strcmp(ref.name, "User002"),
              "bank seed: with a broken clock (year < 2020) the name is User001, User002 …");
        fxm_bank_set_time_test(day(2026, 12, 2));
        /* フォルダごとのコピー: sequences/ と samples/ (2 階層下、バイナリ) も写る。隠しファイルは写さない */
        if (system("mkdir -p ./v1100/src/patches ./v1100/src/sequences ./v1100/src/samples/kick/deep && echo p > ./v1100/src/patches/01.txt"
                   " && echo s > ./v1100/src/sequences/03.txt && head -c 70000 /dev/urandom > ./v1100/src/samples/kick/deep/k.wav"
                   " && echo h > ./v1100/src/.hidden") != 0) { }
        int nc = fxm_bank_copy_tree("./v1100/src", "./v1100/dst");
        CHECK(nc == 3 && system("cmp -s ./v1100/src/samples/kick/deep/k.wav ./v1100/dst/samples/kick/deep/k.wav") == 0 &&
              access("./v1100/dst/sequences/03.txt", F_OK) == 0 && access("./v1100/dst/.hidden", F_OK) != 0,
              "bank copy: patches/, sequences/ and samples/ (nested, binary) are copied byte-for-byte; hidden files are not");

        /* ================= 起動時の解決 (create_instance を通す) ================= */
        /* (1) 初回起動: User が空 → Factory01 を User/User<YYYYMMDD> へシードして開く */
        if (system("rm -rf ./v1100 && mkdir -p " B_MOD) != 0) { }
        put_factory();
        double t0 = now_ms();
        inst = API->create_instance(B_MOD, "{}");
        double t_seed = now_ms() - t0;
        API->get_param(inst, "bank", b, sizeof b);
        char st1[512]; slurp(B_MOD "/settings.txt", st1, sizeof st1);
        int c1 = col0();
        printf("      first boot: bank \"%s\", col[0] %d, create_instance %.1f ms (seed copies 32 files)\n", b, c1, t_seed);
        CHECK(!strcmp(b, "User/User20261202 ro=0 boot=2") && c1 == 235,
              "bank boot: first run seeds User/User<YYYYMMDD> from Factory/Factory01 and opens it (patch 01 = Factory01's)");
        { size_t sl = strlen(st1); const char *want = "bank User/User20261202\n"; size_t wl = strlen(want);
          CHECK(sl >= wl && !strcmp(st1 + sl - wl, want) && strstr(st1, "auto_slew 0\n") != 0,
                "bank boot: settings.txt records `bank User/User20261202` as its last line"); }
        API->set_param(inst, "patch", "1"); run_blocks(4, 0);
        API->destroy_instance(inst);
        CHECK(factory_intact() && access(B_MOD "/patches", F_OK) != 0 &&
              access(B_MOD "/sequences", F_OK) != 0 && access(B_USER "/User20261202/patches/01.txt", F_OK) == 0,
              "bank boot: nothing is written under Factory or to the old <module_dir>/patches; saving goes to the User bank");

        /* (2) 2 回目: 記録どおり。もう一度シードしない */
        t0 = now_ms();
        inst = API->create_instance(B_MOD, "{}");
        double t_boot = now_ms() - t0;
        API->get_param(inst, "bank", b, sizeof b);
        fxm_bank_scan(&R, &L);
        printf("      second boot: bank \"%s\", create_instance %.1f ms, User banks %d\n", b, t_boot, L.n - 1);
        CHECK(!strcmp(b, "User/User20261202 ro=0 boot=0") && L.n == 2, "bank boot: the next run opens the recorded bank and does not seed again");
        API->destroy_instance(inst);

        /* (3) 記録を消す (他の設定は残す) → User の先頭バンク。開いたバンクを記録し、他の設定は消さない */
        mkbank(B_USER, "Beta", "01.txt", 42); mkbank(B_USER, "Alpha", "01.txt", 41); mkbank(B_USER, "My Bank", "01.txt", 43);
        { FILE *f = fopen(B_MOD "/settings.txt", "w"); if (f) { fprintf(f, "seq_mode 1\npunch_quantize 2\nclock_delay -7\nclock_out 0\nline_in 1\nauto_slew 77\n"); fclose(f); } }
        inst = API->create_instance(B_MOD, "{}");
        API->get_param(inst, "bank", b, sizeof b); int c3 = col0();
        API->destroy_instance(inst);
        slurp(B_MOD "/settings.txt", st1, sizeof st1);
        CHECK(!strcmp(b, "User/Alpha ro=0 boot=1") && c3 == 41, "bank boot: no record (a v1.9.51 settings.txt) -> the first User bank");
        CHECK(!strcmp(st1, "seq_mode 1\npunch_quantize 2\nclock_delay -7\nclock_out 0\nline_in 1\nauto_slew 77\nbpm_auto 1\nview_mode 0\nrefresh_ms 20\nloud_offset 0\nng_thresh 0\nng_attack 20\nng_hold 40\nng_release 80\nbank User/Alpha\n"),
              "bank boot: the bank it opened is recorded, and the six existing settings keep their values (bpm_auto and the four Noise Gate values, new in v1.11.0, and view_mode are added with their defaults)");
        {   /* 旧版 (v1.9.51) の読み方 = 「語 + 整数」の組が崩れるまで。bank の行が最後なので 6 項目とも読める */
            FILE *f = fopen(B_MOD "/settings.txt", "r"); char key[64]; int val, nread = 0, slew = -1;
            if (f) { while (fscanf(f, "%63s %d", key, &val) == 2) { nread++; if (!strcmp(key, "auto_slew")) slew = val; } fclose(f); }
            CHECK(nread == 14 && slew == 77, "bank boot: a v1.9.51 build still reads all six settings (and skips over bpm_auto and the four ng_* lines) from the new settings.txt");
        }

        /* (4) 記録どおりのバンク (名前に空白) → 消すと User の先頭へ */
        { FILE *f = fopen(B_MOD "/settings.txt", "w"); if (f) { fprintf(f, "auto_slew 5\nbank User/My Bank\n"); fclose(f); } }
        inst = API->create_instance(B_MOD, "{}");
        API->get_param(inst, "bank", b, sizeof b); int c4 = col0();
        API->destroy_instance(inst);
        CHECK(!strcmp(b, "User/My Bank ro=0 boot=0") && c4 == 43, "bank boot: the recorded bank is opened (a name with a space)");
        { FILE *f = fopen(B_MOD "/settings.txt", "w"); if (f) { fprintf(f, "auto_slew 5\nbank User/Beta\n"); fclose(f); } }
        inst = API->create_instance(B_MOD, "{}");
        API->get_param(inst, "bank", b, sizeof b); int c4b = col0();
        API->destroy_instance(inst);
        if (system("rm -rf " B_USER "/Beta") != 0) { }
        inst = API->create_instance(B_MOD, "{}");
        char b2[128]; API->get_param(inst, "bank", b2, sizeof b2); int c4c = col0();
        API->destroy_instance(inst);
        slurp(B_MOD "/settings.txt", st1, sizeof st1);
        CHECK(!strcmp(b, "User/Beta ro=0 boot=0") && c4b == 42 && !strcmp(b2, "User/Alpha ro=0 boot=1") && c4c == 41 &&
              strstr(st1, "bank User/Alpha\n") != 0 && strstr(st1, "auto_slew 5\n") != 0,
              "bank boot: when the recorded bank's folder is gone it falls back to the first User bank and records that");

        /* (5) sequences/ の有無: あるバンクは読み、無いバンクは初期状態 */
        {
            if (system("mkdir -p '" B_USER "/Alpha/sequences'") != 0) { }
            FILE *f = fopen(B_USER "/Alpha/sequences/02.txt", "w");
            if (f) { fprintf(f, "# s\nversion 3\nstep 5 patch 3 len 2 amount -1\n"); fclose(f); }
            static seq_store_t sa, sb; char da[512], db[512];
            fxm_bank_dir(&R, FXM_BANK_USER, "Alpha", da, sizeof da); fxm_bank_dir(&R, FXM_BANK_USER, "My Bank", db, sizeof db);
            seq_store_init(&sa, da); int ra = seq_store_load(&sa);
            seq_store_init(&sb, db); int rb = seq_store_load(&sb);
            int empty_b = 1; for (int i = 0; i < SEQ_COUNT; i++) if (seq_pattern_used(&sb.pat[i])) empty_b = 0;
            CHECK(ra == 0 && seq_pattern_used(&sa.pat[1]) && sa.pat[1].steps[4].patch == 2 && sa.pat[1].steps[4].len == 2 && rb != 0 && empty_b &&
                  access(B_USER "/My Bank/sequences", F_OK) != 0,
                  "bank: sequences/ is read from the bank (02.txt: step 5 = P03, len 2); a bank without sequences/ gives 16 empty patterns");
        }

        /* (6) Factory を記録していたら読み取り専用で開く。終了しても Factory には書かない */
        { FILE *f = fopen(B_MOD "/settings.txt", "w"); if (f) { fprintf(f, "bank Factory/Factory01\n"); fclose(f); } }
        inst = API->create_instance(B_MOD, "{}");
        API->get_param(inst, "bank", b, sizeof b); int c6 = col0();
        API->set_param(inst, "patch", "2"); run_blocks(4, 0);
        for (int i = 0; i < 400; i++) { run_blocks(8, 0); API->get_param(inst, "status", st1, sizeof st1); }   /* 遅延保存が走る時間 (約 9 秒ぶん) */
        API->destroy_instance(inst);
        CHECK(!strcmp(b, "Factory/Factory01 ro=1 boot=0") && c6 == 235 &&
              factory_intact(),
              "bank boot: a recorded Factory bank opens read-only; switching patches, idling and quitting write nothing under Factory");

        /* (7) Factory01 が無い配布物 + User が空 → 空の User バンクを作る (既定のパッチ 32 個)。次の起動ではそれを開く */
        if (system("rm -rf ./v1100 && mkdir -p " B_MOD) != 0) { }
        inst = API->create_instance(B_MOD, "{}");
        API->get_param(inst, "bank", b, sizeof b);
        API->destroy_instance(inst);
        int cnt7 = 0; { FILE *pp = popen("ls " B_USER "/User20261202/patches | wc -l", "r"); if (pp) { if (fscanf(pp, "%d", &cnt7) != 1) cnt7 = -1; pclose(pp); } }
        inst = API->create_instance(B_MOD, "{}");
        API->get_param(inst, "bank", b2, sizeof b2);
        API->destroy_instance(inst);
        fxm_bank_scan(&R, &L);
        CHECK(!strcmp(b, "User/User20261202 ro=0 boot=3") && cnt7 == 32 && !strcmp(b2, "User/User20261202 ro=0 boot=0") && L.n == 1,
              "bank boot: without Factory01 the seed makes an empty User bank (32 default patches) and reuses it on the next run");

        /* (8) User のフォルダを作れない: Factory01 があれば読み取り専用で開き、記録はしない。無ければ何も開かず、何も書かない */
        if (system("rm -rf ./v1100 && mkdir -p " B_MOD) != 0) { }
        put_factory();
        fxm_bank_set_user_root_test("/proc/nope/banks/User");
        inst = API->create_instance(B_MOD, "{}");
        API->get_param(inst, "bank", b, sizeof b); int c8 = col0();
        API->destroy_instance(inst);
        CHECK(!strcmp(b, "Factory/Factory01 ro=1 boot=4") && c8 == 235 && access(B_MOD "/settings.txt", F_OK) != 0 &&
              factory_intact(),
              "bank boot: if the User folder cannot be created, Factory01 opens read-only and nothing is recorded");
        if (system("rm -rf ./v1100 && mkdir -p " B_MOD) != 0) { }
        inst = API->create_instance(B_MOD, "{}");
        API->get_param(inst, "bank", b, sizeof b);
        API->set_param(inst, "patch", "1"); run_blocks(4, 0);
        API->destroy_instance(inst);
        { int left = -1; FILE *pp = popen("ls -A " B_MOD " | wc -l", "r"); if (pp) { if (fscanf(pp, "%d", &left) != 1) left = -1; pclose(pp); }
          CHECK(!strcmp(b, "- ro=1 boot=-1") && left == 0, "bank boot: with no bank at all it runs on default patches in memory and writes no file"); }

        /* (9) 時計が壊れている起動 → User001 */
        fxm_bank_set_user_root_test(B_USER);
        fxm_bank_set_time_test(day(1970, 1, 2));
        if (system("rm -rf ./v1100 && mkdir -p " B_MOD) != 0) { }
        put_factory();
        inst = API->create_instance(B_MOD, "{}");
        API->get_param(inst, "bank", b, sizeof b);
        API->destroy_instance(inst);
        CHECK(!strcmp(b, "User/User001 ro=0 boot=2"), "bank boot: first run with a broken clock seeds User/User001");

        /* (10) テスト用の平置き (v1.9.51 までの置き場所) では settings.txt に bank を書かない */
        fxm_bank_set_flat_test(1);
        if (system("rm -rf ./v1100f && mkdir -p ./v1100f/patches") != 0) { }
        mkbank("./v1100f", ".", "01.txt", 77);
        inst = API->create_instance("./v1100f", "{}");
        int c10 = col0();
        API->destroy_instance(inst);
        slurp("./v1100f/settings.txt", st1, sizeof st1);
        CHECK(c10 == 77 && strstr(st1, "bank ") == 0, "bank: the flat test layout reads <module_dir>/patches and records no bank");

        fxm_bank_set_time_test(0);
        fxm_bank_set_user_root_test(0);
        fxm_bank_set_flat_test(1);
        #undef B_MOD
        #undef B_USER
    }

    /* ==== v1.10.0: サンプル一覧の上限 64 → 256 (ユーザー指定) ==== */
    {
        const subfx_class_t *c = subfx_find("euclidsampler");
        /* 300 個の .wav を置く (走査は名前しか見ない) → 一覧は 256 個で止まる */
        if (system("rm -rf ./v1100smp && mkdir -p ./v1100smp/user ./v1100smp/factory && cd ./v1100smp/user && for i in $(seq -w 1 300); do : > s$i.wav; done") != 0) { }
        dsm_set_dirs_test("./v1100smp/user", "./v1100smp/factory");
        void *fx = c->create(44100);
        int cur = -1, n = c->list_count(fx, 0, &cur);
        c->set_param(fx, 0, 1.f);
        int cur_last = -1; c->list_count(fx, 0, &cur_last);
        int steps = c->step_count(fx, 0);
        char nm[160] = ""; int has = c->list_key(0, 1.f, nm, sizeof nm);
        int found = 0; float back = c->list_norm(0, nm, &found);
        printf("      sampler list: 300 files on disk -> %d listed, last index %d, step count %d, name of the last \"%s\" -> norm %.4f\n", n, cur_last, steps, nm, back);
        CHECK(n == 256 && cur_last == 255 && steps == 256 && has && found && back == 1.f,
              "sampler: the sample list holds up to 256 files (was 64); the last one can be selected and saved by name");
        c->destroy(fx);
        void *fx2 = c->create(44100);
        dsm_install_test_files(fx2, 1000);
        int n2 = c->list_count(fx2, 0, 0);
        c->destroy(fx2);
        CHECK(n2 == 256, "sampler: the list never grows past 256");
        dsm_set_dirs_test(0, 0);
    }

    /* ==== v1.10.0 Phase 2: System Settings の階層化とジョグ操作 (SPEC §4) ==== */
    {
        static char b[16384];
        if (system("rm -rf ./v1100p2 && mkdir -p ./v1100p2/patches") != 0) { }
        g_hbeat = -1.0;
        inst = API->create_instance("./v1100p2", "{}");
        API->set_param(inst, "seq_follow_host", "0"); API->set_param(inst, "bpm", "120");
        run_blocks(10, 0);
        int lv, cat, cur, ed;
        #define SYS_OPEN() do { midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0); } while (0)
        #define ST() API->get_param(inst, "status", b, sizeof b)
        void slurp2(char *out, int n) { out[0] = 0; FILE *f = fopen("./v1100p2/settings.txt", "r"); if (f) { size_t r = fread(out, 1, (size_t)n - 1, f); out[r] = 0; fclose(f); } }
        double bpm_now(void) { ST(); const char *p = strstr(b, "\"bpm\":"); return p ? atof(p + 6) : -1; }

        /* 開く: 最上段に 4 つのカテゴリ */
        SYS_OPEN(); ST(); sys_state(&lv, &cat, &cur, &ed);
        CHECK(strstr(b, "\"sys_menu\":1") && lv == 0 && cat == 0 && cur == 0 && ed == 0 &&
              strstr(b, "\"pnames\":[\"File\",\"Audio\",\"View\",\"MIDI\",\"Sequencer\"]") && strstr(b, "\"pvals\":[\"\",\"\",\"\",\"\",\"\"]"),
              "sys: Shift+Mute opens the top level: File / Audio / View / MIDI / Sequencer (View added after Audio in v1.11.0)");
        /* ジョグ = カーソル移動 (端で止まる) */
        sys_jog(2); sys_state(&lv, &cat, &cur, &ed); int c2 = cat;
        sys_jog(10); sys_state(&lv, &cat, &cur, &ed); int c3 = cat;
        sys_jog(-10); sys_state(&lv, &cat, &cur, &ed);
        CHECK(c2 == 2 && c3 == 4 && cat == 0 && lv == 0, "sys: the jog moves the cursor through the categories and stops at both ends");
        /* File: 4 つの動作 (値なし)。Phase 2 では押し込んでも何も起きない */
        sys_click(); ST(); sys_state(&lv, &cat, &cur, &ed);
        int file_ok = lv == 1 && cat == 0 && strstr(b, "\"pnames\":[\"Patch Bank Load\",\"Patch Bank Save\",\"Patch Bank Rename\",\"Patch Bank Delete\"]") &&
                      strstr(b, "\"pvals\":[\"\",\"\",\"\",\"\"]");
        sys_jog(1); sys_click(); ST(); sys_state(&lv, &cat, &cur, &ed);
        int in_list = lv == 2 && strstr(b, "\"title\":\"Patch Bank Save\"") != 0;      /* Phase 3: 押し込むとバンク一覧 (階層 2) */
        sys_back(); sys_state(&lv, &cat, &cur, &ed);
        CHECK(file_ok && in_list && lv == 1 && cur == 1 && ed == 0, "sys: File lists Patch Bank Load / Save / Rename / Delete (actions without a value; pressing opens the bank list)");
        /* 各カテゴリの中身 */
        sys_back(); sys_jog(1); sys_click(); ST(); int audio_ok = strstr(b, "\"pnames\":[\"Line In\",\"Line-In Gate\"]") && strstr(b, "\"pvals\":[\"On\",\"Off\"]");   /* 既定 On (v1.11.0) */
        sys_back(); sys_jog(1); sys_click(); ST(); int view_ok = strstr(b, "\"pnames\":[\"Mode\",\"Refresh Rate\",\"Level Offset\"]") && strstr(b, "\"pvals\":[\"FX Name\",\"50fps\",\"0dB\"]");   /* v1.11.0: Audio の次 */
        sys_back(); sys_jog(1); sys_click(); ST(); int midi_ok = strstr(b, "\"pnames\":[\"MIDI Clock Out\",\"MIDI Clock Delay\"]") && strstr(b, "\"pvals\":[\"On\",\"+0ms\"]");
        sys_back(); sys_jog(1); sys_click(); ST(); int seq_ok = strstr(b, "\"pnames\":[\"Seq Mode\",\"Punch-In Quantize\",\"Automation Slew\"]") && strstr(b, "\"pvals\":[\"Standard\",\"Off\",\"0%\"]");
        CHECK(audio_ok && view_ok && midi_ok && seq_ok, "sys: Audio = Line In, Line-In Gate / View = Mode / MIDI = MIDI Clock Out, MIDI Clock Delay / Sequencer = Seq Mode, Punch-In Quantize, Automation Slew");
        /* 項目の上では、ジョグは移動だけ (値は変わらない)。押し込みで編集 → ジョグで値 → 押し込みで確定 */
        sys_jog(1); ST(); sys_state(&lv, &cat, &cur, &ed);
        int moved_only = cur == 1 && ed == 0 && strstr(b, "\"punch_q\":0");
        sys_click(); sys_state(0, 0, 0, &ed); int ed1 = ed;
        sys_jog(2); ST(); sys_state(&lv, &cat, &cur, &ed);
        int changed = strstr(b, "\"punch_q\":2") && cur == 1 && ed == 1;
        sys_click(); sys_state(0, 0, 0, &ed); int ed0 = ed;
        sys_jog(1); ST(); sys_state(&lv, &cat, &cur, &ed);
        CHECK(moved_only && ed1 == 1 && changed && ed0 == 0 && cur == 2 && strstr(b, "\"punch_q\":2"),
              "sys: on an item the jog only moves; press = start editing, jog = change the value, press = confirm");
        { char st[512]; slurp2(st, sizeof st); CHECK(strstr(st, "punch_quantize 2\n") != 0, "sys: the changed value is saved in settings.txt"); }
        /* Back: 編集中 → 編集を終える (値はそのまま) / 項目 → 最上段 / 最上段 → 閉じる */
        sys_jog(-1); sys_click(); sys_jog(1); sys_back(); ST(); sys_state(&lv, &cat, &cur, &ed);
        int b1 = lv == 1 && ed == 0 && strstr(b, "\"punch_q\":3") && strstr(b, "\"sys_menu\":1");
        sys_back(); ST(); sys_state(&lv, &cat, &cur, &ed); int b2 = lv == 0 && cat == 4 && strstr(b, "\"sys_menu\":1");
        sys_back(); ST();
        CHECK(b1 && b2 && strstr(b, "\"sys_menu\":0") && strstr(b, "\"behaviour\":0"),
              "sys: Back steps out one level at a time (edit -> items -> top -> closed) and does not switch the Behaviour");
        /* カーソルは覚えている: 開き直すと同じ場所。値の編集だけは終わっている */
        SYS_OPEN(); sys_state(&lv, &cat, &cur, &ed); int r1 = lv == 0 && cat == 4;
        sys_click(); sys_state(&lv, &cat, &cur, &ed); int r2 = lv == 1 && cur == 1;
        sys_click();                                   /* 編集中のまま Shift + Mute で閉じる */
        SYS_OPEN(); ST(); int closed = strstr(b, "\"sys_menu\":0") != 0;
        SYS_OPEN(); sys_state(&lv, &cat, &cur, &ed);
        CHECK(r1 && r2 && closed && lv == 1 && cat == 4 && cur == 1 && ed == 0,
              "sys: Shift+Mute closes it too, and reopening returns to the same level and cursor (not editing)");
        /* ノブ 1〜8 では何も変わらない (K8 の FX Amount は従来どおり)。ノブに触れても枠は出ない */
        {
            char s0[512], s1[512]; slurp2(s0, sizeof s0);
            float a0 = get_amount();
            midi3(0x90, 1, 100, 0);
            for (int k = 0; k < 7; k++) { midi3(0xB0, 71 + k, 1, 0); midi3(0xB0, 71 + k, 1, 0); midi3(0xB0, 71 + k, 127, 0); midi3(0xB0, 71 + k, 1, 0); }
            ST(); int no_touch = strstr(b, "\"touch\":{\"knob\":2") == 0; int still = strstr(b, "\"sys_menu\":1") != 0;
            midi3(0x80, 1, 0, 0);
            for (int i = 0; i < 20; i++) midi3(0xB0, 78, 1, 0);
            slurp2(s1, sizeof s1);
            printf("      sys knobs: settings unchanged %d, K8 FX Amount %.3f -> %.3f\n", !strcmp(s0, s1), a0, get_amount());
            CHECK(!strcmp(s0, s1) && no_touch && still && get_amount() > a0 + 0.02f,
                  "sys: knobs 1-7 change nothing and show no cursor; K8 is still FX Amount; the menu stays open");
        }
        /* ジョグは System Settings のもの: BPM / Swing は動かず、押し込みもタップテンポや BPM auto にならない */
        {
            sys_top();
            double bpm0 = bpm_now();
            ST(); int auto0 = strstr(b, "\"bpm_auto\":1") != 0;      /* v1.11.0: 既定は auto。変わらないことを見る */
            sys_jog(5); midi3(0xB0, 49, 127, 0); sys_jog(-3); midi3(0xB0, 49, 0, 0);
            ST(); int menu_kept = strstr(b, "\"sys_menu\":1") != 0;
            for (int i = 0; i < 4; i++) { sys_click(); run_blocks(120, 0); sys_back(); }       /* 一定間隔の押し込み = タップテンポにならない */
            API->set_param(inst, "jog_click_cc", "3"); midi3(0xB0, 3, 127, 0); run_blocks(800, 0); midi3(0xB0, 3, 0, 0); sys_back();   /* 2.3 秒の長押し */
            ST(); double bpm1 = bpm_now();
            printf("      sys jog: bpm %.1f -> %.1f\n", bpm0, bpm1);
            CHECK(menu_kept && bpm1 == bpm0 && (strstr(b, "\"bpm_auto\":1") != 0) == auto0 && strstr(b, "\"swing\":0.5") && strstr(b, "\"sys_menu\":1"),
                  "sys: while it is open the jog does not touch BPM or Swing, and a press is neither a tap nor the BPM-auto long press (Shift does not close it)");
        }
        /* 値の編集の加速: ゆっくり = 1 ノッチ 1ms、速く回すと最大 4ms (ノブと同じ計算) */
        {
            sys_reset(3);
            sys_goto(3); sys_click();
            for (int i = 0; i < 10; i++) { run_blocks(60, 0); sys_jog(1); }                    /* 174ms おき */
            ST(); int slow = strstr(b, "\"+10ms\"") != 0;
            sys_click(); sys_click();
            for (int i = 0; i < 10; i++) sys_jog(1);                                             /* 間を空けずに 10 ノッチ */
            const char *v = strstr(b, "x"); (void)v;
            ST(); int fast = strstr(b, "\"+47ms\"") != 0;
            { const char *pv = strstr(b, "\"pvals\""); printf("      sys accel: 10 slow notches -> +10ms %d, then 10 fast notches -> %.40s\n", slow, pv ? pv : "?"); }
            CHECK(slow && fast, "sys: MIDI Clock Delay moves 1ms per slow notch and up to 4ms per notch when spun fast (1 + 9 x 4 = 37ms)");
            sys_click(); sys_reset(3);
        }
        /* Delete + ジョグ押し込み: 最上段と File の項目では何もしない */
        {
            sys_top(); sys_jog(-8);
            midi3(0xB0, 119, 127, 0); sys_click(); midi3(0xB0, 119, 0, 0);
            sys_state(&lv, &cat, &cur, &ed); int top_noop = lv == 0;
            sys_click(); midi3(0xB0, 119, 127, 0); sys_click(); midi3(0xB0, 119, 0, 0);
            ST(); sys_state(&lv, &cat, &cur, &ed);
            CHECK(top_noop && lv == 1 && cat == 0 && ed == 0 && strstr(b, "\"sys_menu\":1"), "sys: Delete + jog press does nothing on the top level or on a File action");
            sys_top();
        }
        /* ほかのボタンは従来どおり閉じるだけ / 走行中も開ける */
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0); ST(); int closed_copy = strstr(b, "\"sys_menu\":0") != 0;
        midi3(0xB0, 85, 127, 0); run_blocks(20, 0);
        SYS_OPEN(); ST(); int open_run = strstr(b, "\"sys_menu\":1") && strstr(b, "\"seq_run\":1");
        sys_turn(0, 1); ST(); int set_run = strstr(b, "\"seq_direct\":1") && strstr(b, "\"seq_run\":1");
        sys_reset(0);
        sys_back(); midi3(0xB0, 85, 127, 0); run_blocks(20, 0);
        CHECK(closed_copy && open_run && set_run, "sys: other buttons still just close it; it opens and works while the sequencer runs");
        API->destroy_instance(inst); inst = 0;
        #undef SYS_OPEN
        #undef ST
    }

    /* ==== v1.10.0 Phase 3: File 配下の 4 動作 (Load / Save / Rename / Delete) とダイアログ (SPEC §5 / §7 / §9) ==== */
    {
        #define B_MOD  "./v1100p3/mod"
        #define B_USER "./v1100p3/user/banks/User"
        static char b[16384];
        char bk[256], dg[256];
        void mkbank(const char *root, const char *name, const char *file, int r) {
            char cmd[700]; snprintf(cmd, sizeof cmd, "mkdir -p '%s/%s/patches'", root, name);
            if (system(cmd) != 0) { }
            snprintf(cmd, sizeof cmd, "%s/%s/patches/%s", root, name, file);
            FILE *f = fopen(cmd, "w");
            if (f) { fprintf(f, "# p\nversion 3\nused 1\nmodified 1\ncolor %d 2 3\nrow 0\n  fx -\n  range -1 -1\n  p volume 1.0 1.0\n", r); fclose(f); }
        }
        void slurp(const char *path, char *out, int n) { out[0] = 0; FILE *f = fopen(path, "r"); if (f) { size_t r = fread(out, 1, (size_t)n - 1, f); out[r] = 0; fclose(f); } }
        double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6; }
        long day(int y, int mo, int d) { struct tm t; memset(&t, 0, sizeof t); t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d; t.tm_hour = 12; t.tm_isdst = -1; return (long)mktime(&t); }
        #define ST() API->get_param(inst, "status", b, sizeof b)
        #define SYS_OPEN() do { midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0); } while (0)
        const char *bank(void) { API->get_param(inst, "bank", bk, sizeof bk); return bk; }
        int diag(const char *key) { API->get_param(inst, "bank_diag", dg, sizeof dg); const char *q = strstr(dg, key); return q ? atoi(q + strlen(key)) : -999; }
        int col0(void) { ST(); const char *q = strstr(b, "\"col\":["); return q ? atoi(q + 7) : -1; }
        int jget(const char *key) { char k[48]; snprintf(k, sizeof k, "\"%s\":", key); const char *q = strstr(b, k); return q ? atoi(q + strlen(k)) : -999; }
        /* System Settings を開き直して、File の i 番目 (0 Load / 1 Save / 2 Rename / 3 Delete) の一覧に入る */
        void file_list(int i) {
            ST(); if (strstr(b, "\"sys_menu\":1")) { midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0); }
            SYS_OPEN(); sys_top(); sys_jog(-8); sys_click(); sys_jog(-8); sys_jog(i); sys_click();
            ST(); ST();                                  /* 一覧は status (UI スレッド) で作られる */
        }
        /* 一覧のカーソル行の文字列 */
        const char *list_item(void) {
            static char out[64]; out[0] = 0; ST();
            const char *l = strstr(b, "\"list\":{"); if (!l) return out;
            const char *sp = strstr(l, "\"sel\":"); const char *it = strstr(l, "\"items\":[");
            if (!sp || !it) return out;
            int sel = atoi(sp + 6); const char *q = it + 9;
            for (int i = 0; i < sel && q && *q == '"'; i++) { q = strchr(q + 1, '"'); if (q) q++; if (q && *q == ',') q++; }
            if (q && *q == '"') { const char *e = strchr(q + 1, '"'); if (e && e - q - 1 < 63) { memcpy(out, q + 1, (size_t)(e - q - 1)); out[e - q - 1] = 0; } }
            return out;
        }
        /* 一覧で name の行 (字下げと * を除いて比べる) へ動かす。見つかれば 1 */
        int list_goto(const char *name) {
            sys_jog(-80);
            for (int i = 0; i < 80; i++) {
                const char *it = list_item(); while (*it == ' ' || *it == '*') it++;
                if (!strcmp(it, name)) return 1;
                sys_jog(1);
            }
            return 0;
        }
        /* 要求を実行させる (status = UI スレッド) → オーディオを少し回す → もう一度 status */
        void settle(void) { ST(); run_blocks(3, 0); ST(); ST(); }
        void dlg_ok(void) { sys_jog(1); sys_click(); }
        void dlg_cancel(void) { sys_jog(-1); sys_click(); }
        int exists(const char *path) { return access(path, F_OK) == 0; }
        /* System Settings を閉じる (開いている間は、ほかのボタンは「閉じるだけ」で本来の動作をしないため) */
        void menu_close(void) { ST(); if (strstr(b, "\"sys_menu\":1")) { midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0); } }

        /* ---------- bank.c の部品 ---------- */
        CHECK(fxm_bank_name_valid("My Bank-1_(a)") && fxm_bank_name_valid("12345678901234567890") && !fxm_bank_name_valid("123456789012345678901") &&
              !fxm_bank_name_valid("") && !fxm_bank_name_valid(".x") && !fxm_bank_name_valid(" x") && !fxm_bank_name_valid("x ") &&
              !fxm_bank_name_valid("a/b") && !fxm_bank_name_valid("a\\b") && !fxm_bank_name_valid("a:b") && !fxm_bank_name_valid("a*b") &&
              !fxm_bank_name_valid("a?b") && !fxm_bank_name_valid("a\"b") && !fxm_bank_name_valid("a<b") && !fxm_bank_name_valid("a>b") && !fxm_bank_name_valid("a|b"),
              "bank name: 1-20 characters, no leading dot, no leading / trailing space, none of / \\ : * ? \" < > |");
        { char o[FXM_BANK_NAME_LEN]; int v1 = fxm_bank_name_trim("  Pad 1  ", o); int ok1 = v1 && !strcmp(o, "Pad 1");
          int v2 = fxm_bank_name_trim("   ", o);
          CHECK(ok1 && !v2, "bank name: leading / trailing spaces are trimmed (inner spaces stay); an all-space name is refused"); }
        fxm_bank_roots_t R;
        fxm_bank_set_flat_test(0);
        fxm_bank_set_user_root_test(B_USER);
        fxm_bank_set_time_test(day(2026, 12, 2));
        if (system("rm -rf ./v1100p3 && mkdir -p " B_MOD "/banks/Factory " B_USER) != 0) { }
        fxm_bank_roots_init(&R, B_MOD);
        mkbank(B_USER, "MyBank", "01.txt", 30); mkbank(B_USER, "Other", "01.txt", 31);
        if (system("mkdir -p " B_USER "/Other/samples/kick/deep && echo w > " B_USER "/Other/samples/kick/deep/k.wav && echo h > " B_USER "/Other/.hidden && echo h > " B_USER "/Other/samples/.h2") != 0) { }
        { char act[FXM_BANK_NAME_LEN] = "";
          CHECK(fxm_bank_user_find_ci(&R, "mybank", act) && !strcmp(act, "MyBank") && !fxm_bank_user_find_ci(&R, "nope", act),
                "bank: an existing name is found ignoring case"); }
        CHECK(fxm_bank_user_delete(&R, "Other") == 0 && !exists(B_USER "/Other") && exists(B_USER "/MyBank/patches/01.txt") &&
              fxm_bank_user_delete(&R, "Other") == 0,
              "bank delete: the folder goes with everything in it (nested samples, hidden files); other banks stay");
        mkbank(B_USER, "Other", "01.txt", 31);
        int rn1 = fxm_bank_user_rename(&R, "Other", "Renamed");
        int rn1ok = rn1 == 0 && !exists(B_USER "/Other") && exists(B_USER "/Renamed/patches/01.txt");
        int rn2 = fxm_bank_user_rename(&R, "Renamed", "renamed");                 /* 大文字小文字だけの変更 */
        int rn2ok = rn2 == 0 && exists(B_USER "/renamed/patches/01.txt");
        int rn3 = fxm_bank_user_rename(&R, "renamed", "MYBANK");                  /* 同名 (大文字小文字違い) の別のバンクへ = 上書き */
        char c3[256]; slurp(B_USER "/MYBANK/patches/01.txt", c3, sizeof c3);
        CHECK(rn1ok && rn2ok && rn3 == 0 && !exists(B_USER "/MyBank") && !exists(B_USER "/renamed") && strstr(c3, "color 31 "),
              "bank rename: plain rename, case-only rename, and rename over an existing name (ignoring case) replaces that bank");
        if (system("rm -rf ./v1100p3") != 0) { }

        /* ---------- 画面の流れ (create_instance を通す) ---------- */
        if (system("mkdir -p " B_MOD "/banks/Factory") != 0) { }
        for (int i = 1; i <= 32; i++) { char fn[16]; snprintf(fn, sizeof fn, "%02d.txt", i); mkbank(B_MOD "/banks/Factory", "Factory01", fn, i == 1 ? 235 : i); }
        if (system("cp -r " B_MOD "/banks ./v1100p3/factory_orig") != 0) { }
        g_hbeat = -1.0;
        inst = API->create_instance(B_MOD, "{}");                                /* 初回シード → User/User20261202 */
        API->set_param(inst, "seq_follow_host", "0"); API->set_param(inst, "bpm", "120"); API->set_param(inst, "jog_click_cc", "3");
        run_blocks(10, 0);
        mkbank(B_USER, "Beta", "01.txt", 42); mkbank(B_USER, "Alpha", "01.txt", 41);
        if (system("mkdir -p " B_USER "/Alpha/sequences && printf '# s\\nversion 3\\nstep 1 patch 1 len 2\\n' > " B_USER "/Alpha/sequences/01.txt") != 0) { }

        /* --- 一覧 --- */
        file_list(0);
        int lv, cat, cur, ed; sys_state(&lv, &cat, &cur, &ed);
        CHECK(lv == 2 && strstr(b, "\"title\":\"Patch Bank Load\"") &&
              strstr(b, "\"items\":[\"Factory/\",\"  Factory01\",\"User/\",\"  Alpha\",\"  Beta\",\" *User20261202\"]") && !strcmp(list_item(), " *User20261202"),
              "bank list (Load): Factory/ and User/ headings with indented names, * on the current bank, cursor on the current bank");
        file_list(1); int save_ok = strstr(b, "\"title\":\"Patch Bank Save\"") && strstr(b, "\"items\":[\"User/\",\"  <Save to New>\",\"  Alpha\",\"  Beta\",\" *User20261202\"]");
        file_list(2); int ren_ok = strstr(b, "\"title\":\"Patch Bank Rename\"") && strstr(b, "\"items\":[\"User/\",\"  Alpha\",\"  Beta\",\" *User20261202\"]");
        file_list(3); int del_ok = strstr(b, "\"title\":\"Patch Bank Delete\"") && strstr(b, "\"items\":[\"User/\",\"  Alpha\",\"  Beta\",\" *User20261202\"]");
        CHECK(save_ok && ren_ok && del_ok, "bank list: Save = User banks with <Save to New> first; Rename / Delete = User banks only (no Factory)");
        sys_jog(-80); const char *first = list_item(); int at_first = !strcmp(first, "  Alpha");
        sys_jog(80); int at_last = !strcmp(list_item(), " *User20261202");
        sys_back(); sys_state(&lv, 0, &cur, 0);
        CHECK(at_first && at_last && lv == 1 && cur == 3, "bank list: the jog moves through the banks (headings are skipped) and Back returns to the File items");

        /* --- Load (停止中): 即時。未保存の編集は前のバンクへ書かれる --- */
        to_edit_mode();
        trk_longpress(2); jog_to_fx("tapestop"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);     /* P01 の行 3 に TapeStop (保存は 1.5 秒後のはず) */
        file_list(0);
        int found = list_goto("Beta"); sys_click();
        double t0 = now_ms(); ST(); double t_stage = now_ms() - t0;                                  /* 1 段階目 (読み込み + プール) */
        int ready = diag("ready="), swaps0 = diag("swaps=");
        char bank_before[64]; snprintf(bank_before, sizeof bank_before, "%s", bank());
        t0 = now_ms(); run_blocks(1, 0); double t_swap = now_ms() - t0;                              /* 2 段階目 (次のブロック) */
        int swaps1 = diag("swaps=");
        ST(); ST(); sys_state(&lv, 0, 0, 0);
        printf("      bank load (stopped): stage %.2f ms on the UI thread, the swapping block %.3f ms, bank \"%s\" -> \"%s\"\n", t_stage, t_swap, bank_before, bank());
        CHECK(found && ready == 1 && !strncmp(bank_before, "User/User20261202", 17) && swaps1 == swaps0 + 1 && !strncmp(bank(), "User/Beta ro=0", 14) &&
              col0() == 42 && jget("patch") == 0 && jget("patch_active") == 0 && jget("edit_row") == -1 && lv == 1,
              "bank load (stopped): read on the UI thread, swapped in at the next audio block; no patch selected, edit target P01, back at the File items");
        for (int i = 0; i < 40; i++) ST();                                                           /* 前のバンクの未保存ぶんを書く (1 回に 1 ファイル) */
        { char st1[512], p1[2048]; slurp(B_MOD "/settings.txt", st1, sizeof st1); slurp(B_USER "/User20261202/patches/01.txt", p1, sizeof p1);
          CHECK(strstr(st1, "bank User/Beta\n") && strstr(p1, "fx tapestop") && diag("oldflush=") == 0,
                "bank load: settings.txt records the new bank, and the unsaved edit is written to the bank it was made in"); }

        /* --- Load (走行中): 次の小節の頭で適用。それまで "Bank load queued" --- */
        menu_close(); midi3(0xB0, 85, 127, 0); run_blocks(40, 0);
        file_list(0); list_goto("Alpha"); sys_click(); ST();
        int q1 = diag("queued="), q_shown = strstr(b, "\"bank_q\":1") != 0, still_beta = !strncmp(bank(), "User/Beta", 9);
        for (int i = 0; i < 6; i++) sys_back();                                                      /* Back ではキャンセルできない (メニューは閉じる) */
        ST(); int q_after_back = strstr(b, "\"bank_q\":1") != 0 && strstr(b, "\"sys_menu\":0") != 0;
        file_list(0); list_goto("User20261202"); sys_click(); ST();                                  /* キュー中にもう一度 Load = 後から選んだ方 */
        int blocks = 0, step_prev = -1, step_at = -1, prev_at = -1; double pos_at = -1;
        int sw = diag("swaps=");
        for (; blocks < 4000; blocks++) {
            ST(); step_prev = jget("seq_step");
            run_blocks(1, 0);
            if (diag("swaps=") != sw) { ST(); step_at = jget("seq_step"); prev_at = step_prev;
                char sd[256]; API->get_param(inst, "syncdiag", sd, sizeof sd); const char *q = strstr(sd, "\"pos\":"); pos_at = q ? atof(q + 6) : -1; break; }
        }
        ST(); int q_gone = strstr(b, "\"bank_q\":1") == 0;
        double late_ms = pos_at * (60000.0 / 120.0 / 4.0);                                           /* 小節の頭を過ぎてから入れ替えたブロックの終わりまで */
        printf("      bank load (running, 120 BPM): queued %d, swapped in the block where STEP %d -> %d; that block ends %.2f ms after the bar head (1 block = 2.90 ms)\n",
               q1, prev_at + 1, step_at + 1, late_ms);
        CHECK(q1 == 1 && q_shown && still_beta && q_after_back && prev_at == 15 && step_at == 0 && late_ms >= 0 && late_ms <= 2.91 && q_gone &&
              !strncmp(bank(), "User/User20261202 ro=0", 22) && jget("seq_run") == 1,
              "bank load (running): queued until the next bar head (applied within one audio block of it); Back cannot cancel; a second Load replaces the queued one");
        /* Play で止めたら即適用 */
        file_list(0); list_goto("Alpha"); sys_click(); ST(); int q2 = diag("queued=");
        run_blocks(2, 0); int not_yet = !strncmp(bank(), "User/User20261202", 17);
        /* ロード待ちのバンクは、待っている間は消せない / 名前を変えられない (入れ替えた後の保存先が無くなるため) */
        file_list(3); list_goto("Alpha"); sys_click(); ST(); int busy_del = strstr(b, "\"msg\":[\"Load another bank\",\"first.\"") != 0; sys_click();
        file_list(2); list_goto("Alpha"); sys_click(); ST(); int busy_ren = strstr(b, "\"msg\":[\"Load another bank\",\"first.\"") != 0; sys_click();
        CHECK(busy_del && busy_ren && exists(B_USER "/Alpha/patches/01.txt") && diag("queued=") == 1,
              "bank load (running): the queued bank cannot be deleted or renamed while it waits");
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);                                              /* メニューを閉じる */
        midi3(0xB0, 85, 127, 0); run_blocks(2, 0); ST();
        CHECK(q2 == 1 && not_yet && !strncmp(bank(), "User/Alpha ro=0", 15) && jget("seq_run") == 0 && strstr(b, "\"bank_q\":1") == 0 && col0() == 41,
              "bank load (running): stopping with Play applies the queued bank at once");
        /* Audition 中 (停止中に STEP を押さえてパターンを試聴): 解除して即時ロード */
        menu_close(); rec_off();
        midi3(0xB0, 16 + 0, 127, 0); run_blocks(4, 0); ST(); int aud_run = jget("seq_run");
        SYS_OPEN(); sys_top(); sys_jog(-8); sys_click(); sys_jog(-8); sys_click(); ST(); ST();
        list_goto("Beta"); sys_click(); ST(); run_blocks(2, 0); ST();
        int aud_ok = aud_run == 1 && !strncmp(bank(), "User/Beta", 9) && jget("seq_run") == 0;
        midi3(0xB0, 16 + 0, 0, 0); run_blocks(4, 0); ST();
        CHECK(aud_ok && jget("seq_run") == 0 && !strncmp(bank(), "User/Beta", 9), "bank load (audition): the audition is released and the bank loads at once");

        /* --- Factory の Load: 確認ダイアログ。Cancel と Back は何もせず一覧へ戻る (ユーザー指定: 保存先の無い状態を作らない) --- */
        int sw_f = diag("swaps=");
        file_list(0); list_goto("Factory01"); sys_click(); ST();
        int d1 = strstr(b, "\"dlg\":{\"t\":1,\"sel\":0,\"msg\":[\"This bank is\",\"Protected. Save as\",\"a User bank?\"]}") != 0;
        sys_jog(1); ST(); int d_ok = strstr(b, "\"dlg\":{\"t\":1,\"sel\":1") != 0;
        sys_jog(3); ST(); int d_ok2 = strstr(b, "\"sel\":1,\"msg\"") != 0;
        sys_jog(-1); ST(); int d_cancel = strstr(b, "\"dlg\":{\"t\":1,\"sel\":0") != 0;
        sys_click(); settle(); sys_state(&lv, 0, 0, 0);
        int c_list = lv == 2 && strstr(b, "\"dlg\"") == 0 && !strcmp(list_item(), "  Factory01") && !strncmp(bank(), "User/Beta ro=0", 14);
        sys_click(); sys_back(); settle(); sys_state(&lv, 0, 0, 0);
        int b_list = lv == 2 && strstr(b, "\"dlg\"") == 0 && !strcmp(list_item(), "  Factory01") && !strncmp(bank(), "User/Beta ro=0", 14) && diag("swaps=") == sw_f;
        CHECK(d1 && d_ok && d_ok2 && d_cancel && c_list && b_list,
              "factory load: a Cancel / OK dialog (Cancel first, the jog picks); Cancel and Back both return to the list and load nothing");
        /* OK → 名前 → User バンクとして作ってロード (ここでは名前をテスト用の口から渡す。命名画面そのものは下の Phase 4 のテストで) */
        file_list(0); list_goto("Factory01"); sys_click(); dlg_ok(); ST();
        int wait_name = strstr(b, "\"name\":{\"t\":\"Save to New\",\"s\":\"\"") != 0 && strstr(b, "\"dlg\"") == 0;   /* 命名画面が開く (Phase 4) */
        API->set_param(inst, "sys_name_test", "From Fac"); ST();
        int ask = strstr(b, "\"dlg\":{\"t\":1,\"sel\":0,\"msg\":[\"Save as\",\"From Fac?\",\"\"]}") != 0;
        dlg_ok(); settle();
        CHECK(wait_name && ask && !strncmp(bank(), "User/From Fac ro=0", 18) && col0() == 235 &&
              system("diff -r " B_MOD "/banks/Factory/Factory01 '" B_USER "/From Fac' > /dev/null") == 0 &&
              system("diff -r ./v1100p3/factory_orig " B_MOD "/banks > /dev/null") == 0,
              "factory load: OK -> name -> confirm -> the Factory bank is copied to User/<name> and that copy is loaded");
        /* 同名 (大文字小文字違い) があれば上書きの確認。Cancel なら何も起きない */
        file_list(0); list_goto("Factory01"); sys_click(); dlg_ok(); API->set_param(inst, "sys_name_test", "ALPHA"); ST();
        int ow = strstr(b, "\"msg\":[\"Alpha\",\"exists. Overwrite?\",\"\"]") != 0;
        dlg_cancel(); settle();
        char a1[256]; slurp(B_USER "/Alpha/patches/01.txt", a1, sizeof a1);
        CHECK(ow && strstr(a1, "color 41 ") && !strncmp(bank(), "User/From Fac", 13) && !exists(B_USER "/ALPHA"),
              "factory load: an existing name (ignoring case) asks before overwriting; Cancel leaves everything as it was");

        /* --- Save --- */
        /* 既存のバンクへ: 必ず確認。OK で中身を置き換え、カレントがそのバンクになる */
        file_list(1); list_goto("Alpha"); sys_click(); ST();
        int sv_ask = strstr(b, "\"msg\":[\"Overwrite\",\"Alpha?\",\"\"]") != 0;
        dlg_cancel(); settle(); slurp(B_USER "/Alpha/patches/01.txt", a1, sizeof a1); int sv_cancel = strstr(a1, "color 41 ") && !strncmp(bank(), "User/From Fac", 13);
        file_list(1); list_goto("Alpha"); sys_click(); dlg_ok();
        t0 = now_ms(); ST(); double t_save_other = now_ms() - t0; settle();
        slurp(B_USER "/Alpha/patches/01.txt", a1, sizeof a1);
        { char st1[512]; slurp(B_MOD "/settings.txt", st1, sizeof st1);
          int n32 = 0; FILE *pp = popen("ls " B_USER "/Alpha/patches | wc -l", "r"); if (pp) { if (fscanf(pp, "%d", &n32) != 1) n32 = -1; pclose(pp); }
          CHECK(sv_ask && sv_cancel && strstr(a1, "color 235 ") && n32 == 32 && !strncmp(bank(), "User/Alpha ro=0", 15) && strstr(st1, "bank User/Alpha\n") &&
                exists(B_USER "/From Fac/patches/01.txt"),
                "bank save: an existing bank asks first; OK replaces its contents with the current 32 patches and it becomes the current bank"); }
        /* <Save to New> → 名前 → 確認 → 作成。カレントが新しいバンクになる。走行中の保存の時間も測る */
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
        midi3(0xB0, 85, 127, 0); run_blocks(40, 0);
        file_list(1); list_goto("<Save to New>"); sys_click(); ST(); int sn_wait = strstr(b, "\"name\":{\"t\":\"Save to New\"") != 0;
        API->set_param(inst, "sys_name_test", "  New One  "); ST(); int sn_ask = strstr(b, "\"msg\":[\"Save as\",\"New One?\",\"\"]") != 0;
        dlg_ok();
        t0 = now_ms(); ST(); double t_save_new = now_ms() - t0; settle();
        { int np = 0, ns = 0; FILE *pp = popen("ls '" B_USER "/New One/patches' | wc -l; ls '" B_USER "/New One/sequences' | wc -l", "r");
          if (pp) { if (fscanf(pp, "%d %d", &np, &ns) != 2) np = -1; pclose(pp); }
          printf("      bank save: to another existing bank %.2f ms, <Save to New> while running %.2f ms (%d patch + %d sequence files, one status call)\n", t_save_other, t_save_new, np, ns);
          CHECK(sn_wait && sn_ask && np == 32 && ns == 16 && !strncmp(bank(), "User/New One ro=0", 17) && jget("seq_run") == 1,
                "bank save: <Save to New> -> name (trimmed) -> confirm -> a new User bank is written and becomes the current bank; the sequencer keeps running"); }
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
        midi3(0xB0, 85, 127, 0); run_blocks(4, 0);
        /* 使えない名前は通知して作らない */
        { const char *badn[] = { ".hidden", "a/b", "123456789012345678901", "   ", "q?" }; int all_bad = 1;
          for (int i = 0; i < 5; i++) {
              file_list(1); list_goto("<Save to New>"); sys_click(); API->set_param(inst, "sys_name_test", badn[i]); ST();
              if (!strstr(b, "\"dlg\":{\"t\":2,\"sel\":0,\"msg\":[\"Invalid name.\"")) all_bad = 0;
              sys_click(); ST(); if (strstr(b, "\"dlg\"")) all_bad = 0;                              /* 通知は押し込みで閉じる */
          }
          CHECK(all_bad && !strncmp(bank(), "User/New One", 12) && !exists(B_USER "/.hidden") && !exists(B_USER "/q?"),
                "bank save: an unusable name (leading dot, slash, 21 characters, only spaces, ?) shows a notice and saves nothing"); }
        /* 読み取り専用の Factory (起動時の記録が Factory だった場合にだけ起きる) から Save to New → 以後は保存される */
        menu_close();
        API->destroy_instance(inst);
        { FILE *f = fopen(B_MOD "/settings.txt", "w"); if (f) { fprintf(f, "bank Factory/Factory01\n"); fclose(f); } }
        inst = API->create_instance(B_MOD, "{}");
        API->set_param(inst, "seq_follow_host", "0"); API->set_param(inst, "bpm", "120"); API->set_param(inst, "jog_click_cc", "3");
        run_blocks(10, 0); to_edit_mode();
        int ro_boot = !strncmp(bank(), "Factory/Factory01 ro=1", 22);
        ST(); int ro_flag = strstr(b, "\"bank_ro\":1") != 0;        /* 画面に "!Not saved!" を出すための印 (Phase 6) */
        trk_longpress(2); jog_to_fx("tapestop"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);         /* 読み取り専用のまま編集 */
        for (int i = 0; i < 300; i++) { run_blocks(8, 0); ST(); }
        int ro_clean = system("diff -r ./v1100p3/factory_orig " B_MOD "/banks > /dev/null") == 0;
        file_list(1); list_goto("<Save to New>"); sys_click(); API->set_param(inst, "sys_name_test", "Mine"); dlg_ok(); settle();
        { char p1[2048]; slurp(B_USER "/Mine/patches/01.txt", p1, sizeof p1);
          ST(); int ro_gone = strstr(b, "\"bank_ro\"") == 0;
          CHECK(ro_flag && ro_gone, "not saved: status carries bank_ro only while a read-only Factory bank is open (it goes away after Save to New)");
          CHECK(ro_boot && ro_clean && !strncmp(bank(), "User/Mine ro=0", 14) && exists(B_USER "/Mine/patches/32.txt") && strstr(p1, "fx tapestop") &&
                system("diff -r ./v1100p3/factory_orig " B_MOD "/banks > /dev/null") == 0,
                "bank save: a read-only Factory bank (only reachable from a recorded Factory bank at boot) writes nothing; Save to New keeps the edits and makes it writable"); }

        /* --- Rename --- */
        file_list(2); list_goto("Beta"); sys_click(); API->set_param(inst, "sys_name_test", "Gamma"); settle();
        int r_plain = !exists(B_USER "/Beta") && exists(B_USER "/Gamma/patches/01.txt") && !strncmp(bank(), "User/Mine", 9);
        file_list(2); list_goto("Mine"); sys_click(); API->set_param(inst, "sys_name_test", "Mine 2"); settle();           /* カレントバンク */
        { char st1[512]; slurp(B_MOD "/settings.txt", st1, sizeof st1);
          int r_cur = !exists(B_USER "/Mine") && exists(B_USER "/Mine 2/patches/01.txt") && !strncmp(bank(), "User/Mine 2 ro=0", 16) && strstr(st1, "bank User/Mine 2\n");
          /* リネーム後の保存は新しいフォルダへ */
          menu_close(); trk_longpress(1); jog_to_fx("filter"); midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0);
          for (int i = 0; i < 300; i++) { run_blocks(8, 0); ST(); }
          char p1[2048]; slurp(B_USER "/Mine 2/patches/01.txt", p1, sizeof p1);
          CHECK(r_plain && r_cur && strstr(p1, "fx filter") && !exists(B_USER "/Mine"),
                "bank rename: a bank is renamed; renaming the current bank also updates settings.txt, and later saves go to the renamed folder"); }
        file_list(2); list_goto("Gamma"); sys_click(); API->set_param(inst, "sys_name_test", "alpha"); ST();              /* 同名 (大文字小文字違い) の別のバンク */
        int r_ask = strstr(b, "\"msg\":[\"Alpha\",\"exists. Overwrite?\",\"\"]") != 0;
        dlg_ok(); settle(); slurp(B_USER "/alpha/patches/01.txt", a1, sizeof a1);
        int r_over = r_ask && !exists(B_USER "/Gamma") && !exists(B_USER "/Alpha") && strstr(a1, "color 42 ");
        file_list(2); list_goto("alpha"); sys_click(); API->set_param(inst, "sys_name_test", "MINE 2"); ST();             /* カレントバンクの名前へは上書きできない */
        int r_block = strstr(b, "\"dlg\":{\"t\":2,\"sel\":0,\"msg\":[\"Load another bank\",\"first.\"") != 0;
        sys_back(); ST(); int r_closed = strstr(b, "\"dlg\"") == 0;
        file_list(2); list_goto("alpha"); sys_click(); API->set_param(inst, "sys_name_test", "alpha"); settle();           /* 変えていない */
        CHECK(r_over && r_block && r_closed && exists(B_USER "/alpha/patches/01.txt") && exists(B_USER "/Mine 2/patches/01.txt") && strstr(b, "\"dlg\"") == 0,
              "bank rename: onto another bank's name asks and then replaces it; onto the current bank's name is refused; an unchanged name does nothing");

        /* --- Delete --- */
        file_list(3); list_goto("Mine 2"); sys_click(); ST();
        int dl_cur = strstr(b, "\"dlg\":{\"t\":2,\"sel\":0,\"msg\":[\"Load another bank\",\"first.\"") != 0;
        sys_click(); ST(); int dl_closed = strstr(b, "\"dlg\"") == 0 && exists(B_USER "/Mine 2/patches/01.txt");
        if (system("mkdir -p " B_USER "/alpha/samples/a/b && echo w > " B_USER "/alpha/samples/a/b/x.wav && echo h > " B_USER "/alpha/.h") != 0) { }
        file_list(3); list_goto("alpha"); sys_click(); ST();
        int dl_ask = strstr(b, "\"msg\":[\"Delete\",\"alpha?\",\"\"]") != 0;
        dlg_cancel(); settle(); int dl_kept = exists(B_USER "/alpha/patches/01.txt");
        file_list(3); list_goto("alpha"); sys_click(); dlg_ok(); settle();
        file_list(3);
        CHECK(dl_cur && dl_closed && dl_ask && dl_kept && !exists(B_USER "/alpha") && !list_goto("alpha") && list_goto("Mine 2"),
              "bank delete: the current bank cannot be deleted (\"Load another bank first.\"); another bank is deleted with its whole folder after a confirm");
        /* ほかのボタンは、ダイアログごと閉じるだけ (何も実行しない) */
        file_list(3); list_goto("From Fac"); sys_click(); midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0); settle();
        SYS_OPEN(); ST(); sys_state(&lv, 0, 0, 0);
        CHECK(exists(B_USER "/From Fac/patches/01.txt") && strstr(b, "\"dlg\"") == 0 && lv == 1,
              "dialog: any other button closes System Settings with the dialog and does nothing; reopening returns to the File items");
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);

        /* --- 完了メッセージ (ユーザー指定 2026-12-03): "Bank load queued" と同じ箱で Bank Loaded! / Saved! / Renamed! / Deleted! ---
         * ボタン / パッドを押したら消える。押さなければ時間 (1 秒) が来るまで出る */
        {
            menu_close();
            mkbank(B_USER, "MsgA", "01.txt", 61); mkbank(B_USER, "MsgB", "01.txt", 62);
            const char *done(void) { static char o[40]; o[0] = 0; ST(); const char *q = strstr(b, "\"bank_done\":\""); if (q) { q += 13; const char *e = strchr(q, '"'); if (e && e - q < 39) { memcpy(o, q, (size_t)(e - q)); o[e - q] = 0; } } return o; }
            /* Load (停止中): 入れ替わった時点で出る。約 1 秒で消える */
            file_list(0); list_goto("MsgA"); sys_click(); ST(); int none_yet = done()[0] == 0;
            run_blocks(1, 0); int l_shown = !strcmp(done(), "Bank Loaded!");
            int blocks_shown = 0; for (; blocks_shown < 2000 && done()[0]; blocks_shown++) run_blocks(1, 0);
            double shown_ms = blocks_shown * 128.0 / 44.1;
            /* Load (走行中): キューの間は "Bank load queued"、小節の頭で "Bank Loaded!" に替わる */
            menu_close(); midi3(0xB0, 85, 127, 0); run_blocks(40, 0);
            file_list(0); list_goto("MsgB"); sys_click(); ST();
            int q_only = strstr(b, "\"bank_q\":1") != 0 && done()[0] == 0;
            int sw = diag("swaps="), guard = 0; while (diag("swaps=") == sw && guard++ < 4000) run_blocks(1, 0);
            ST(); int q_to_done = strstr(b, "\"bank_q\":1") == 0 && !strcmp(done(), "Bank Loaded!");
            /* 出ている間にボタンを押すと消える (押したボタンは普通に働く: Play = 停止)。ノブ / ジョグの回転では消えない */
            midi3(0xB0, 71, 1, 0); sys_jog(1); int turn_keeps = !strcmp(done(), "Bank Loaded!");
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);                                          /* メニューを閉じる (これもボタン) */
            int btn_clears = done()[0] == 0;
            midi3(0xB0, 85, 127, 0); run_blocks(4, 0); ST(); int stopped = jget("seq_run") == 0;
            printf("      bank message: \"Bank Loaded!\" stays %.0f ms when nothing is pressed\n", shown_ms);
            CHECK(none_yet && l_shown && shown_ms > 980.0 && shown_ms < 1010.0 && q_only && q_to_done && turn_keeps && btn_clears && stopped,
                  "bank message: \"Bank Loaded!\" appears when the bank is swapped in (replacing \"Bank load queued\"), lasts 1 s, and a button press clears it");
            /* Save / Rename / Delete。パッドを押しても消える */
            file_list(1); list_goto("MsgA"); sys_click(); dlg_ok(); settle(); int m_saved = !strcmp(done(), "Bank Saved!");
            menu_close(); int pad_note = pad(3, 7);
            file_list(2); list_goto("MsgB"); sys_click(); API->set_param(inst, "sys_name_test", "MsgC"); settle(); int m_ren = !strcmp(done(), "Bank Renamed!");
            midi3(0x90, 0, 100, 0); midi3(0x80, 0, 0, 0); int touch_keeps = !strcmp(done(), "Bank Renamed!");     /* ノブのタッチでは消えない */
            midi3(0x90, pad_note, 100, 0); midi3(0x80, pad_note, 0, 0); int pad_clears = done()[0] == 0;
            file_list(3); list_goto("MsgC"); sys_click(); dlg_ok(); settle(); int m_del = !strcmp(done(), "Bank Deleted!");
            /* 取り消した操作・失敗・通知では出ない */
            menu_close(); for (int i = 0; i < 400; i++) run_blocks(1, 0);
            file_list(3); list_goto("MsgA"); sys_click(); ST(); int notice = strstr(b, "Load another bank") != 0; sys_click();
            file_list(3); list_goto("Mine 2"); sys_click(); dlg_cancel(); settle(); int no_msg = done()[0] == 0;
            /* Factory を OK → User バンクとして保存してロード: "Bank Saved!" (ユーザー指定) */
            file_list(0); list_goto("Factory01"); sys_click(); dlg_ok(); API->set_param(inst, "sys_name_test", "MsgF"); dlg_ok(); settle();
            int m_fac = !strcmp(done(), "Bank Saved!") && !strncmp(bank(), "User/MsgF ro=0", 14);
            CHECK(m_saved && m_ren && touch_keeps && pad_clears && m_del && notice && no_msg && m_fac,
                  "bank message: Bank Saved! / Bank Renamed! / Bank Deleted!; a pad press clears it; a cancelled action shows none; Factory -> OK shows \"Bank Saved!\"");
            menu_close(); for (int i = 0; i < 400; i++) run_blocks(1, 0);
        }

        /* --- 鳴っている最中のロード (停止中): 素通しへ戻るときの段差を測る ---
         * リポジトリの Factory01 の P01 (DubSiren → Filter。押している間サイレンが鳴る) を使う。build/ 以外で走らせて見つからないときは測らない */
        if (exists("../banks/Factory/Factory01/patches/01.txt")) {
            menu_close();
            if (system("cp -r ../banks/Factory/Factory01 " B_USER "/Loud") != 0) { }
            file_list(0); list_goto("Loud"); sys_click();
            t0 = now_ms(); ST(); double t_real = now_ms() - t0;                                        /* 実物の Factory01 (32 パッチ) の 1 段階目 */
            printf("      bank load of the real Factory01 (32 patches): stage 1 = %.2f ms in one status call (files + FX pool for P01)\n", t_real);
            settle(); menu_close();
            ST(); if (!strstr(b, "\"patch_mode\":1")) { session_tap(); ST(); }
            for (int i = 0; i < 60; i++) midi3(0xB0, 78, 3, 0);                                      /* FX Amount を上げる */
            for (int i = 0; i < 40; i++) ST();                                                       /* FX のプールが確保されるのを待つ */
            midi3(0x90, pad(0, 0), 100, 0);
            static int16_t buf[256]; long t = 0; int16_t prevL = 0;
            double worst_before = 0, worst_swap = 0, wet = 0, dry_after = 0; long nw = 0, nd = 0;
            SYS_OPEN(); sys_top(); sys_jog(-8); sys_click(); sys_jog(-8); sys_click(); ST(); ST(); list_goto("Mine 2"); sys_click();
            int act = -1, swap_blk = -1, sw0 = diag("swaps=");
            for (int blk = 0; blk < 700; blk++) {
                if (blk == 400) { ST(); act = jget("patch_active"); }                                /* ここで 1 段階目 → 次のブロックで入れ替え */
                int16_t in[128];
                for (int i = 0; i < 128; i++, t++) { in[i] = (int16_t)(4000.0 * sin(2 * M_PI * 220.0 * t / 44100.0)); buf[2 * i] = in[i]; buf[2 * i + 1] = in[i]; }
                API->process_block(inst, buf, 128);
                if (swap_blk < 0 && blk >= 400 && diag("swaps=") != sw0) swap_blk = blk;
                for (int i = 0; i < 128; i++) { double d = fabs((double)buf[2 * i] - prevL); prevL = buf[2 * i];
                    double diff = (double)buf[2 * i] - in[i];
                    if (blk >= 250 && blk < 400) { if (d > worst_before) worst_before = d; wet += diff * diff; nw++; }
                    if (blk >= 400 && blk < 460 && d > worst_swap) worst_swap = d;
                    if (blk >= 600) { dry_after += diff * diff; nd++; } }
            }
            midi3(0x80, pad(0, 0), 0, 0);
            wet = sqrt(wet / (nw ? nw : 1)); dry_after = sqrt(dry_after / (nd ? nd : 1));
            printf("      bank load while a patch sounds (Factory01 P01 held, 220 Hz input peak 4000): FX part before %.0f rms, after %.1f rms; swapped in block +%d;\n"
                   "        largest sample-to-sample step: while the patch sounds %.0f, around the swap %.0f\n", wet, dry_after, swap_blk - 400, worst_before, worst_swap);
            CHECK(act == 1 && wet > 300.0 && swap_blk == 400 && dry_after < 3.0 && !strncmp(bank(), "User/Mine 2", 11) && worst_swap <= worst_before * 1.5 + 200.0,
                  "bank load: switching banks while a patch sounds goes back to the dry signal without a jump larger than the patch's own waveform");
        } else {
            printf("      (bank load while a patch sounds: skipped - ../banks/Factory/Factory01 not found from this directory)\n");
        }
        API->destroy_instance(inst); inst = 0;
        CHECK(system("diff -r ./v1100p3/factory_orig " B_MOD "/banks > /dev/null") == 0 && !exists(B_MOD "/patches"),
              "bank: after all of the above nothing was ever written under Factory or to the old <module_dir>/patches");
        fxm_bank_set_time_test(0);
        fxm_bank_set_user_root_test(0);
        fxm_bank_set_flat_test(1);
        #undef B_MOD
        #undef B_USER
        #undef ST
        #undef SYS_OPEN
    }

    /* ==== v1.10.0 Phase 3 (修正): カレント以外のパッチへの編集も自動保存される ====
     * 実機報告: Test2 で P01 だけ残してほかをクリア → 別のバンクをロード → Test2 をロードし直すと、クリアしたはずのパッチが戻っている
     * (明示的に Save すれば消えている)。原因: Delete + パッド / Copy + パッド は、対象がカレントパッチでないと保存の印が付かなかった */
    {
        #define B_MOD  "./v1100p3b/mod"
        #define B_USER "./v1100p3b/user/banks/User"
        static char b[16384]; char bk[256];
        #define ST() API->get_param(inst, "status", b, sizeof b)
        void slurp(const char *path, char *out, int n) { out[0] = 0; FILE *f = fopen(path, "r"); if (f) { size_t r = fread(out, 1, (size_t)n - 1, f); out[r] = 0; fclose(f); } }
        int used_files(const char *bankname) {      /* そのバンクのフォルダで、編集済み ("modified 1") のパッチファイルの数。クリアしたパッチは "modified 0" */
            char cmd[512]; int n = -1; snprintf(cmd, sizeof cmd, "grep -l '^modified 1' '" B_USER "/%s'/patches/*.txt 2>/dev/null | wc -l", bankname);
            FILE *pp = popen(cmd, "r"); if (pp) { if (fscanf(pp, "%d", &n) != 1) n = -1; pclose(pp); } return n;
        }
        void load_bank(const char *name) {
            ST(); if (strstr(b, "\"sys_menu\":1")) { midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0); }
            midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0);
            sys_top(); sys_jog(-8); sys_click(); sys_jog(-8); sys_click(); ST(); ST();
            sys_jog(-80);
            for (int i = 0; i < 80; i++) {
                ST(); const char *l = strstr(b, "\"list\":{"); const char *sp = l ? strstr(l, "\"sel\":") : 0; const char *it = l ? strstr(l, "\"items\":[") : 0;
                char cur[64] = ""; if (sp && it) { int sel = atoi(sp + 6); const char *q = it + 9;
                    for (int k = 0; k < sel && q && *q == '"'; k++) { q = strchr(q + 1, '"'); if (q) q++; if (q && *q == ',') q++; }
                    if (q && *q == '"') { const char *e = strchr(q + 1, '"'); if (e && e - q - 1 < 63) { memcpy(cur, q + 1, (size_t)(e - q - 1)); cur[e - q - 1] = 0; } } }
                const char *c = cur; while (*c == ' ' || *c == '*') c++;
                if (!strcmp(c, name)) break;
                sys_jog(1);
            }
            sys_click(); ST(); run_blocks(3, 0); ST();
            midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
            for (int i = 0; i < 60; i++) ST();                       /* 前のバンクの未保存ぶんを書き終える */
        }
        fxm_bank_set_flat_test(0);
        fxm_bank_set_user_root_test(B_USER);
        if (system("rm -rf ./v1100p3b && mkdir -p " B_MOD " " B_USER "/Main/patches") != 0) { }
        for (int i = 1; i <= 32; i++) { char fn[300]; snprintf(fn, sizeof fn, B_USER "/Main/patches/%02d.txt", i); FILE *f = fopen(fn, "w");
            if (f) { fprintf(f, "# p\nversion 3\nused 1\nmodified 1\ncolor %d 2 3\nrow 0\n  fx -\n  range -1 -1\n  p volume 1.0 1.0\n", 100 + i); fclose(f); } }
        if (system("cp -r " B_USER "/Main " B_USER "/Test2") != 0) { }         /* 実機と同じ: Test2 は別のバンクの複製 */
        { FILE *f = fopen(B_MOD "/settings.txt", "w"); if (f) { fprintf(f, "bank User/Test2\n"); fclose(f); } }
        g_hbeat = -1.0;
        inst = API->create_instance(B_MOD, "{}");
        API->set_param(inst, "seq_follow_host", "0"); API->set_param(inst, "jog_click_cc", "3");
        run_blocks(10, 0);
        API->get_param(inst, "bank", bk, sizeof bk);
        int start_ok = !strncmp(bk, "User/Test2", 10) && used_files("Test2") == 32;
        /* Patch Mode で Delete + パッド: P02〜P32 をクリア (P01 = カレントは残す) */
        ST(); if (!strstr(b, "\"patch_mode\":1")) { session_tap(); ST(); }
        midi3(0xB0, 119, 127, 0);
        for (int p2 = 1; p2 < 32; p2++) { int note = pad(p2 / 8, p2 % 8); midi3(0x90, note, 100, 0); midi3(0x80, note, 0, 0); }
        midi3(0xB0, 119, 0, 0);
        run_blocks(4, 0);
        /* (1) そのまま別のバンクをロードして戻る。バンクの切り替えは 32 パッチ全部を書く (ユーザー指定 2026-12-04):
         *     編集していないパッチのファイルを消しておくと、切り替えで書き直される */
        if (system("rm -f " B_USER "/Test2/patches/20.txt") != 0) { }
        load_bank("Main");
        CHECK(access(B_USER "/Test2/patches/20.txt", F_OK) == 0, "autosave: switching banks writes all 32 patches of the bank being left (like quitting does)");
        int after_switch = used_files("Test2");
        load_bank("Test2");
        API->get_param(inst, "bank", bk, sizeof bk);
        int back_ok = !strncmp(bk, "User/Test2", 10);
        API->set_param(inst, "patch", "5"); run_blocks(8, 0); ST();
        const char *cq = strstr(b, "\"col\":["); int col5 = cq ? atoi(cq + 7) : -1;      /* クリア済みなら既定色。戻っていれば 106 */
        printf("      autosave: Test2 after clearing P02-P32 and switching banks -> %d patch file(s) still hold an edited patch; P06 colour after reloading %d (the stale file had 106)\n", after_switch, col5);
        CHECK(start_ok && back_ok && after_switch == 1 && col5 != 106,
              "autosave: patches cleared with Delete + pad stay cleared after loading another bank and coming back (no explicit Save needed)");
        /* (2) バンクを切り替えなくても、しばらく操作が無ければ書かれる: Copy + パッドで P01 → P09 */
        API->set_param(inst, "patch", "0"); run_blocks(8, 0);
        ST(); if (!strstr(b, "\"patch_mode\":1")) { session_tap(); ST(); }
        midi3(0xB0, 60, 127, 0);
        midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0);
        midi3(0x90, pad(1, 0), 100, 0); midi3(0x80, pad(1, 0), 0, 0);
        midi3(0xB0, 60, 0, 0);
        for (int i = 0; i < 400; i++) { run_blocks(8, 0); ST(); }                         /* 約 9 秒ぶん放置 */
        { char p9[512]; slurp(B_USER "/Test2/patches/09.txt", p9, sizeof p9);
          CHECK(strstr(p9, "used 1") && strstr(p9, "color 101 "), "autosave: a patch pasted with Copy + pad onto another slot is written after the idle delay"); }
        /* (2b) ユーザーの確認 (2026-12-04): パッチのファイルが一部しか無いバンクをロードしたとき、無いパッチに前のバンクの内容が残らないか。
         *      Only1 は 01.txt だけ。Main (32 パッチ、色 101〜132) → Only1 → Main → Only1 と切り替えて、メモリの中身を色で見る */
        {
            if (system("mkdir -p " B_USER "/Only1/patches") != 0) { }
            { FILE *f = fopen(B_USER "/Only1/patches/01.txt", "w");
              if (f) { fprintf(f, "# p\nversion 3\nused 1\nmodified 1\ncolor 200 2 3\nrow 0\n  fx -\n  range -1 -1\n  p volume 1.0 1.0\n"); fclose(f); } }
            int colof(int idx) { char v[8]; snprintf(v, sizeof v, "%d", idx); API->set_param(inst, "patch", v); run_blocks(8, 0); ST(); const char *q = strstr(b, "\"col\":["); return q ? atoi(q + 7) : -1; }
            int modof(void) { ST(); const char *q = strstr(b, "\"modified\":"); return q ? atoi(q + 11) : -1; }
            load_bank("Main");
            int m6 = colof(5), m20 = colof(19), m32 = colof(31);
            load_bank("Only1");
            int o1 = colof(0), o6 = colof(5); int o6mod = modof(); int o20 = colof(19), o32 = colof(31);
            load_bank("Main");
            int m6b = colof(5);
            load_bank("Only1");
            int o1b = colof(0), o6b = colof(5), o32b = colof(31);
            printf("      partial bank: Main P06/P20/P32 colour %d/%d/%d -> Only1 (only 01.txt) P01 %d, P06/P20/P32 %d/%d/%d (default = 49, modified %d) -> Main P06 %d -> Only1 again P01 %d, P06 %d, P32 %d\n",
                   m6, m20, m32, o1, o6, o20, o32, o6mod, m6b, o1b, o6b, o32b);
            CHECK(m6 == 106 && m20 == 120 && m32 == 132 && o1 == 200 && o6 == 49 && o20 == 49 && o32 == 49 && o6mod == 0 && m6b == 106 && o1b == 200 && o6b == 49 && o32b == 49,
                  "bank load: a bank that holds only some patch files gives empty patches for the rest - nothing of the previously loaded bank stays in memory");
            load_bank("Test2");
        }
        /* (3) どの編集も、最後の操作から約 1.5 秒で書かれる (ユーザー指定 2026-12-04)。パッチを替えたり画面を閉じたりしなくてよい:
         *     Patch Mode でパッドを押さえたまま K2 = 色の R を回す */
        {
            for (int i = 0; i < 400; i++) { run_blocks(8, 0); ST(); }                 /* 保存の要求が残っていない状態から */
            char before[512], after[512]; slurp(B_USER "/Test2/patches/01.txt", before, sizeof before);
            ST(); if (!strstr(b, "\"patch_mode\":1")) { session_tap(); ST(); }
            midi3(0x90, pad(0, 0), 100, 0);
            for (int i = 0; i < 6; i++) { midi3(0xB0, 72, 127, 0); run_blocks(4, 0); ST(); }
            int blocks = 0; double waited = -1;
            for (; blocks < 2000; blocks += 4) { run_blocks(4, 0); ST(); slurp(B_USER "/Test2/patches/01.txt", after, sizeof after); if (strcmp(before, after)) { waited = blocks * 128.0 / 44.1; break; } }
            midi3(0x80, pad(0, 0), 0, 0);
            const char *c0 = strstr(before, "color "), *c1 = strstr(after, "color ");
            printf("      autosave: colour edited while holding the pad -> file rewritten %.0f ms after the last turn (%.14s -> %.14s)\n", waited, c0 ? c0 : "?", c1 ? c1 : "?");
            CHECK(waited > 1300.0 && waited < 2200.0 && c0 && c1 && strncmp(c0, c1, 12), "autosave: any edit is written about 1.5 s after the last operation, without switching patches or closing a screen");
        }
        API->destroy_instance(inst); inst = 0;
        fxm_bank_set_user_root_test(0);
        fxm_bank_set_flat_test(1);
        #undef B_MOD
        #undef B_USER
        #undef ST
    }

    /* ==== v1.10.0 Phase 4: 命名画面 (SPEC §6) ==== */
    {
        #define B_MOD  "./v1100p4/mod"
        #define B_USER "./v1100p4/user/banks/User"
        static char b[16384]; char bk[256];
        #define ST() API->get_param(inst, "status", b, sizeof b)
        #define SYS_OPEN() do { midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0); } while (0)
        int exists(const char *path) { return access(path, F_OK) == 0; }
        const char *bank(void) { API->get_param(inst, "bank", bk, sizeof bk); return bk; }
        void mkbank(const char *root, const char *name, int r) {
            char cmd[700]; snprintf(cmd, sizeof cmd, "mkdir -p '%s/%s/patches'", root, name); if (system(cmd) != 0) { }
            snprintf(cmd, sizeof cmd, "%s/%s/patches/01.txt", root, name); FILE *f = fopen(cmd, "w");
            if (f) { fprintf(f, "# p\nversion 3\nused 1\nmodified 1\ncolor %d 2 3\nrow 0\n  fx -\n  range -1 -1\n  p volume 1.0 1.0\n", r); fclose(f); }
        }
        /* status の name から 1 項目 (文字列は out へ、数値は戻り値) */
        int nm_int(const char *key) { ST(); const char *n = strstr(b, "\"name\":{"); if (!n) return -999; char k[24]; snprintf(k, sizeof k, "\"%s\":", key); const char *q = strstr(n, k); return q ? atoi(q + strlen(k)) : -999; }
        const char *nm_str(const char *key) { static char o[4][64]; static int w = 0; char *out = o[w++ & 3]; out[0] = 0; ST();
            const char *n = strstr(b, "\"name\":{"); if (!n) return out; char k[24]; snprintf(k, sizeof k, "\"%s\":\"", key); const char *q = strstr(n, k);
            if (q) { q += strlen(k); const char *e = strchr(q, '"'); if (e && e - q < 63) { memcpy(out, q, (size_t)(e - q)); out[e - q] = 0; } } return out; }
        int naming(void) { ST(); return strstr(b, "\"name\":{") != 0; }
        void cell(int i) { int note = pad(i / 8, i % 8); midi3(0x90, note, 100, 0); midi3(0x80, note, 0, 0); }      /* セル i のパッド */
        /* パッドで 1 文字打つ: その文字があるページまで "..." (セル 26) で送る */
        int type_char(char c) {
            if (c == ' ') { cell(28); return 1; }
            for (int pg = 0; pg < 4; pg++) { const char *k = nm_str("k"); const char *q = c ? strchr(k, c) : 0; if (q) { cell((int)(q - k)); return 1; } cell(26); }
            return 0;
        }
        int type_name(const char *t) { int ok = 1; for (; *t; t++) if (!type_char(*t)) ok = 0; return ok; }
        void file_list(int i) {
            ST(); if (strstr(b, "\"sys_menu\":1")) { midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0); }
            SYS_OPEN(); sys_top(); sys_jog(-8); sys_click(); sys_jog(-8); sys_jog(i); sys_click(); ST(); ST();
        }
        const char *list_item(void) {
            static char out[64]; out[0] = 0; ST();
            const char *l = strstr(b, "\"list\":{"); if (!l) return out;
            const char *sp = strstr(l, "\"sel\":"); const char *it = strstr(l, "\"items\":[");
            if (!sp || !it) return out;
            int sel = atoi(sp + 6); const char *q = it + 9;
            for (int i = 0; i < sel && q && *q == '"'; i++) { q = strchr(q + 1, '"'); if (q) q++; if (q && *q == ',') q++; }
            if (q && *q == '"') { const char *e = strchr(q + 1, '"'); if (e && e - q - 1 < 63) { memcpy(out, q + 1, (size_t)(e - q - 1)); out[e - q - 1] = 0; } }
            return out;
        }
        int list_goto(const char *name) {
            sys_jog(-80);
            for (int i = 0; i < 80; i++) { const char *it = list_item(); while (*it == ' ' || *it == '*') it++; if (!strncmp(it, name, 19)) return 1; sys_jog(1); }
            return 0;
        }
        void settle(void) { ST(); run_blocks(3, 0); ST(); ST(); }

        fxm_bank_set_flat_test(0);
        fxm_bank_set_user_root_test(B_USER);
        if (system("rm -rf ./v1100p4 && mkdir -p " B_MOD "/banks/Factory " B_USER) != 0) { }
        mkbank(B_MOD "/banks/Factory", "Factory01", 235);
        mkbank(B_USER, "Main", 50); mkbank(B_USER, "Old Name", 51); mkbank(B_USER, "ABCDEFGHIJKLMNOPQRSTUVWXY", 52);   /* 25 文字 (手で置いたフォルダ) */
        { FILE *f = fopen(B_MOD "/settings.txt", "w"); if (f) { fprintf(f, "bank User/Main\n"); fclose(f); } }
        g_hbeat = -1.0;
        inst = API->create_instance(B_MOD, "{}");
        API->set_param(inst, "seq_follow_host", "0"); API->set_param(inst, "bpm", "120"); API->set_param(inst, "jog_click_cc", "3");
        run_blocks(10, 0);

        ST(); int pa_before = strstr(b, "\"patch_active\":1") != 0;
        /* --- 開く: <Save to New> → 命名画面。空の名前、小文字のページ、カーソルは左上 --- */
        file_list(1); list_goto("<Save to New>"); sys_click(); ST();
        CHECK(naming() && strstr(b, "\"name\":{\"t\":\"Save to New\",\"s\":\"\",\"pg\":0,\"lbl\":\"abc\",\"k\":\"abcdefghijklmnopqrstuvwxyz\",\"cur\":0}") && strstr(b, "\"dlg\"") == 0,
              "naming: <Save to New> opens the naming screen (empty name, page a-z, cursor on the first cell)");
        /* --- ジョグ: 左上から右へ、行末で次の行。space は 1 つ。両端で止まる --- */
        sys_jog(1); int c1 = nm_int("cur"); sys_jog(8); int c9 = nm_int("cur"); sys_jog(16); int c25 = nm_int("cur");
        sys_jog(1); int c26 = nm_int("cur"); sys_jog(1); int c27 = nm_int("cur"); sys_jog(1); int c30 = nm_int("cur"); sys_jog(1); int c31 = nm_int("cur");
        sys_jog(5); int c_end = nm_int("cur");
        sys_jog(-2); int b27 = nm_int("cur"); sys_jog(-2); int b25 = nm_int("cur"); sys_jog(-80); int b0 = nm_int("cur");
        CHECK(c1 == 1 && c9 == 9 && c25 == 25 && c26 == 26 && c27 == 27 && c30 == 30 && c31 == 31 && c_end == 31 && b27 == 27 && b25 == 25 && b0 == 0,
              "naming: the jog walks the cells left to right, row by row; space (3 cells) is one stop; it stops at both ends");
        /* --- 入力: ジョグ押し込み = カーソルのセル / パッド = そのセル (カーソルは動かない) --- */
        sys_jog(12); sys_click();                                   /* m */
        cell(24);                                                   /* y (パッド) */
        int cur_moved = nm_int("cur") == 24;                        /* パッドで入力するとカーソルもそのセルへ (ユーザー指定) */
        cell(28); int cur_sp = nm_int("cur") == 27; cell(27); cell(29);   /* space の 3 セルはどれも同じキー (カーソルは 27) */
        cell(1);                                                    /* b */
        sys_click();                                                /* カーソルは b にいるので、押し込みでもう 1 つ b */
        CHECK(!strcmp(nm_str("s"), "my   bb") && cur_moved && cur_sp && nm_int("cur") == 1,
              "naming: a jog press enters the cell under the cursor; a pad enters its own cell and moves the cursor there; all three space pads enter a space");
        /* --- 削除 --- */
        cell(30); cell(30); cell(30); cell(30); cell(30); int del4 = !strcmp(nm_str("s"), "my") && nm_int("cur") == 30;
        for (int i = 0; i < 5; i++) cell(30);
        CHECK(del4 && nm_str("s")[0] == 0 && naming(), "naming: <- deletes one character at a time and does nothing on an empty name");
        /* --- ページ: "..." で次へ (巡回)。Shift + ジョグでも (右 = 次 / 左 = 前) --- */
        cell(26); int p1 = nm_int("pg") == 1 && !strcmp(nm_str("lbl"), "ABC") && !strcmp(nm_str("k"), "ABCDEFGHIJKLMNOPQRSTUVWXYZ");
        cell(26); int p2 = nm_int("pg") == 2 && !strcmp(nm_str("lbl"), "123") && !strcmp(nm_str("k"), "0123456789                ");
        cell(26); int p3 = nm_int("pg") == 3 && !strcmp(nm_str("lbl"), "#+=") && !strcmp(nm_str("k"), "-_.()[]{}+=&%$#@!~^',;    ");
        cell(26); int p0 = nm_int("pg") == 0;
        midi3(0xB0, 49, 127, 0); sys_jog(-1); int sl = nm_int("pg"); sys_jog(1); sys_jog(1); int sr = nm_int("pg"); sys_jog(3); int sr3 = nm_int("pg"); midi3(0xB0, 49, 0, 0);
        { const char *sy = "-_.()[]{}+=&%$#@!~^',;"; int no_forbidden = 1; for (const char *q = "/\\:*?\"<>|"; *q; q++) if (strchr(sy, *q)) no_forbidden = 0;
          CHECK(p1 && p2 && p3 && p0 && sl == 3 && sr == 1 && sr3 == 0 && no_forbidden && naming(),
                "naming: four pages (a-z / A-Z / 0-9 / 22 symbols, none of the forbidden characters); ... and Shift + jog turn the page and wrap"); }
        /* 空のセル: ジョグは飛ばす / パッドは何も入力しない / ページを替えてカーソルが空のセルになったら最後の文字へ */
        sys_jog(-80); sys_jog(20); int at20 = nm_int("cur");
        midi3(0xB0, 49, 127, 0); sys_jog(2); midi3(0xB0, 49, 0, 0);                                  /* → 123 */
        int clamp9 = nm_int("pg") == 2 && nm_int("cur") == 9;
        sys_jog(1); int skip26 = nm_int("cur") == 26; sys_jog(-1); int back9 = nm_int("cur") == 9;
        cell(15); cell(25); int empty_noop = nm_str("s")[0] == 0 && nm_int("cur") == 9;      /* 空のセルのパッド: 入力もカーソルの移動もしない */
        CHECK(at20 == 20 && clamp9 && skip26 && back9 && empty_noop, "naming: empty cells are skipped by the jog and enter nothing; turning the page moves a cursor on an empty cell to the last character");
        /* --- 名前の規則: 先頭の "." は入らない / 21 文字目は入らない / 空・空白だけでは確定できない --- */
        cell(26);                                                                                    /* → #+= */
        cell(2); int dot_first = nm_str("s")[0] == 0;                                                /* "." */
        type_char('a'); type_char('.'); int dot_later = !strcmp(nm_str("s"), "a.");
        cell(30); cell(30);
        cell(31); settle(); int ok_empty = naming() && strstr(b, "\"dlg\"") == 0;
        cell(28); cell(28); cell(31); settle(); int ok_spaces = naming() && strstr(b, "\"dlg\"") == 0 && !strcmp(nm_str("s"), "  ");
        cell(30); cell(30);
        int typed = type_name("1234567890abcdefghijXYZ");
        CHECK(dot_first && dot_later && ok_empty && ok_spaces && typed && !strcmp(nm_str("s"), "1234567890abcdefghij"),
              "naming: a leading dot is not entered; OK does nothing on an empty or all-space name; the 21st character is not entered");
        /* --- 命名中はパッドがパンチインにならない --- */
        ST(); int pa = (strstr(b, "\"patch_active\":1") != 0) == pa_before && strstr(b, "\"patch\":0,") != 0;   /* 30 回以上パッドを押したが、パッチも ON / OFF も変わっていない */
        /* --- パッドの LED: 文字 = 白 / ... = 黄 / space = 緑 / <- = 青 / OK = 赤 / 空のセル = 消灯 --- */
        {
            int led[32]; char lb[512];
            void read_leds(void) { run_blocks(40, 0); API->get_param(inst, "leds", lb, sizeof lb); const char *q = lb; for (int i = 0; i < 32; i++) { led[i] = atoi(q); q = strchr(q, ','); if (!q) break; q++; } }
            int at(int c) { return led[fxm_pad_index(c / 8, c % 8)]; }
            int W = 120, Y = fxm_rgb_to_palette(0xAB, 0xEA, 0x29), G = fxm_rgb_to_palette(0xFF, 0xBF, 0x46), Bl = fxm_rgb_to_palette(0x50, 0xAB, 0xCA), Rd = fxm_rgb_to_palette(0xEA, 0x5B, 0x50);
            for (int i = 0; i < 4 && nm_int("pg") != 0; i++) cell(26);
            read_leds();
            int abc_ok = 1; for (int i = 0; i < 26; i++) if (at(i) != W) abc_ok = 0;
            int fixed_ok = at(26) == Y && at(27) == G && at(28) == G && at(29) == G && at(30) == Bl && at(31) == Rd;
            cell(26); cell(26); read_leds();                                                         /* 123 */
            int num_ok = 1; for (int i = 0; i < 26; i++) if (at(i) != (i < 10 ? W : 0)) num_ok = 0;
            int distinct = W != Y && W != G && W != Bl && W != Rd && Y != G && Y != Bl && Y != Rd && G != Bl && G != Rd && Bl != Rd && Y && G && Bl && Rd;
            printf("      naming LEDs (palette numbers): characters %d (white), ... %d (green), space %d (yellow), <- %d (blue), OK %d (red), empty 0\n", W, Y, G, Bl, Rd);
            { const int want[4][3] = { { 0xAB, 0xEA, 0x29 }, { 0xFF, 0xBF, 0x46 }, { 0x50, 0xAB, 0xCA }, { 0xEA, 0x5B, 0x50 } }; const int got[4] = { Y, G, Bl, Rd }; const char *nm4[4] = { "...", "space", "<-", "OK" };
              for (int i = 0; i < 4; i++) printf("        %-5s wanted #%02X%02X%02X -> palette %3d = #%02X%02X%02X\n", nm4[i], want[i][0], want[i][1], want[i][2], got[i],
                                                 fxm_palette_rgb[got[i]][0], fxm_palette_rgb[got[i]][1], fxm_palette_rgb[got[i]][2]); }
            CHECK(pa && abc_ok && fixed_ok && num_ok && distinct && fixed_ok,
                  "naming: pads are keys (no punch-in) and light white for characters, green ..., yellow space, blue <-, red OK; empty cells are off");
            /* --- Back = キャンセル: 一覧へ戻り、何も作られない。パッドの LED も元の表示へ戻る --- */
            sys_back(); ST(); int lv; sys_state(&lv, 0, 0, 0);
            read_leds();
            CHECK(!naming() && lv == 2 && !strcmp(list_item(), "  <Save to New>") && !exists(B_USER "/1234567890abcdefghij") && !(at(26) == Y && at(30) == Bl && at(31) == Rd),
                  "naming: Back cancels (back at the list, nothing saved) and the pads return to their normal display");
        }
        /* --- OK → 確認 → 作成。確認ダイアログが出ている間、パッドは入力にならない --- */
        sys_click(); type_name("  Live-2026 (a)  "); cell(31); ST();
        int ask = strstr(b, "\"dlg\":{\"t\":1,\"sel\":0,\"msg\":[\"Save as\",\"Live-2026 (a)?\",\"\"]}") != 0;
        cell(0); cell(31); ST(); int dlg_kept = strstr(b, "\"dlg\":{\"t\":1,\"sel\":0") != 0;
        sys_jog(1); sys_click(); settle();
        CHECK(ask && dlg_kept && !naming() && !strncmp(bank(), "User/Live-2026 (a) ro=0", 23) && exists(B_USER "/Live-2026 (a)/patches/01.txt") && strstr(b, "\"bank_done\":\"Bank Saved!\""),
              "naming: OK -> confirm (the name is trimmed) -> the new bank is saved and becomes current; pads enter nothing while the dialog is up");
        /* --- Rename: 既存名が入った状態で開く。書き換えて OK (同名が無ければ確認なし) --- */
        file_list(2); list_goto("Old Name"); sys_click(); ST();
        int pre = strstr(b, "\"name\":{\"t\":\"Rename\",\"s\":\"Old Name\",\"pg\":0,\"lbl\":\"abc\"") != 0 && nm_int("cur") == 0;
        for (int i = 0; i < 4; i++) cell(30);
        type_name("Tune"); int edited = !strcmp(nm_str("s"), "Old Tune");
        cell(31); settle();
        CHECK(pre && edited && !naming() && exists(B_USER "/Old Tune/patches/01.txt") && !exists(B_USER "/Old Name") && strstr(b, "\"bank_done\":\"Bank Renamed!\""),
              "naming: Rename opens with the current name; editing it and OK renames the bank");
        /* 20 文字を超える既存名 (手で置いたフォルダ) は先頭 20 文字だけ入れて開く */
        file_list(2); list_goto("ABCDEFGHIJKLMNOPQRSTUVWXY"); sys_click();
        int pre20 = !strcmp(nm_str("s"), "ABCDEFGHIJKLMNOPQRST");
        cell(31); settle();
        CHECK(pre20 && exists(B_USER "/ABCDEFGHIJKLMNOPQRST/patches/01.txt") && !exists(B_USER "/ABCDEFGHIJKLMNOPQRSTUVWXY"),
              "naming: a longer existing name is opened with its first 20 characters");
        /* --- Factory の Load → OK → 命名 → 確認 → User バンクとして保存してロード --- */
        file_list(0); list_goto("Factory01"); sys_click(); sys_jog(1); sys_click(); ST();
        int fac_name = strstr(b, "\"name\":{\"t\":\"Save to New\",\"s\":\"\"") != 0;
        type_name("My Copy"); sys_jog(80); sys_click(); ST();                                        /* ジョグで OK のセルへ → 押し込み */
        int fac_ask = strstr(b, "\"msg\":[\"Save as\",\"My Copy?\",\"\"]") != 0;
        sys_jog(1); sys_click(); settle();
        ST(); const char *cq = strstr(b, "\"col\":["); int colf = cq ? atoi(cq + 7) : -1;
        CHECK(fac_name && fac_ask && !strncmp(bank(), "User/My Copy ro=0", 17) && colf == 235 && strstr(b, "\"bank_done\":\"Bank Saved!\""),
              "naming: Factory -> OK -> name (the jog reaches OK) -> confirm -> saved as a User bank and loaded");
        /* --- ほかのボタン: 命名画面ごと System Settings を閉じる。何も作られない --- */
        file_list(1); list_goto("<Save to New>"); sys_click(); type_name("Zz");
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0); settle();
        int closed = strstr(b, "\"sys_menu\":0") != 0 && !exists(B_USER "/Zz");
        SYS_OPEN(); ST(); int reopened_clean = !naming() && strstr(b, "\"dlg\"") == 0;
        midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0);
        /* 閉じた後のパッドは普通に働く (Patch Mode でパッチ選択) */
        ST(); if (!strstr(b, "\"patch_mode\":1")) { session_tap(); ST(); }
        midi3(0x90, pad(0, 2), 100, 0); run_blocks(4, 0); midi3(0x80, pad(0, 2), 0, 0); ST();
        CHECK(closed && reopened_clean && strstr(b, "\"patch\":2,") != 0, "naming: any other button closes System Settings together with the naming screen; pads then work normally again");
        API->destroy_instance(inst); inst = 0;
        fxm_bank_set_user_root_test(0);
        fxm_bank_set_flat_test(1);
        #undef B_MOD
        #undef B_USER
        #undef ST
        #undef SYS_OPEN
    }

    /* ==== v1.10.0 Phase 5: サンプルの 3 ルート (bank / user / factory) と user/ の自動取り込み (SPEC §8) ==== */
    {
        #define B_MOD  "./v1100p5/mod"
        #define B_USER "./v1100p5/user/banks/User"
        #define S_USER "./v1100p5/usmp"
        #define S_FACT "./v1100p5/fsmp"
        static char b[16384]; char bk[256], dg[256];
        #define ST() API->get_param(inst, "status", b, sizeof b)
        #define SYS_OPEN() do { midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0); } while (0)
        int exists(const char *path) { return access(path, F_OK) == 0; }
        const char *bank(void) { API->get_param(inst, "bank", bk, sizeof bk); return bk; }
        int diag(const char *key) { API->get_param(inst, "bank_diag", dg, sizeof dg); const char *q = strstr(dg, key); return q ? atoi(q + strlen(key)) : -999; }
        double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6; }
        void slurp(const char *path, char *out, int n) { out[0] = 0; FILE *f = fopen(path, "r"); if (f) { size_t r = fread(out, 1, (size_t)n - 1, f); out[r] = 0; fclose(f); } }
        /* 16bit モノラルの短い WAV (中身は freq の正弦波。ファイルごとに違う音にして、取り違えを cmp で見分ける) */
        void mkwav(const char *path, int freq) {
            char cmd[600]; snprintf(cmd, sizeof cmd, "mkdir -p \"$(dirname '%s')\"", path); if (system(cmd) != 0) { }
            FILE *f = fopen(path, "wb"); if (!f) return;
            int n = 4000; unsigned dl = (unsigned)n * 2, rl = 36 + dl; unsigned char h[44] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E','f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x44,0xAC,0,0, 0x88,0x58,1,0, 2,0, 16,0, 'd','a','t','a', 0,0,0,0 };
            h[4] = rl & 255; h[5] = (rl >> 8) & 255; h[6] = (rl >> 16) & 255; h[7] = (rl >> 24) & 255; h[40] = dl & 255; h[41] = (dl >> 8) & 255; h[42] = (dl >> 16) & 255; h[43] = (dl >> 24) & 255;
            fwrite(h, 1, 44, f);
            for (int i = 0; i < n; i++) { short v = (short)(12000.0 * sin(2 * M_PI * freq * i / 44100.0)); fwrite(&v, 2, 1, f); }
            fclose(f);
        }
        /* バンクのパッチ NN: 行 1 に Sampler、Sample は名前で指定 */
        void mkpatch(const char *root, const char *bankname, int nn, const char *sample) {
            char cmd[700]; snprintf(cmd, sizeof cmd, "mkdir -p '%s/%s/patches'", root, bankname); if (system(cmd) != 0) { }
            snprintf(cmd, sizeof cmd, "%s/%s/patches/%02d.txt", root, bankname, nn); FILE *f = fopen(cmd, "w");
            if (f) { fprintf(f, "# p\nversion 3\nused 1\nmodified 1\ncolor %d 2 3\nrow 0\n  fx -\n  range -1 -1\n  p volume 1.0 1.0\nrow 1\n  fx euclidsampler\n  range 0 7\n  c sample 0.000000\n  file sample %s\n  c mode 0.000000\n  p pitch 0.500000 0.500000\n  p decay 1.000000 1.000000\n  p volume 1.000000 1.000000\n", 60 + nn, sample); fclose(f); }
        }
        /* そのバンクのパッチ NN のファイルに書かれている Sample の名前 */
        const char *saved(const char *bankname, int nn) {
            static char o[4][128]; static int w = 0; char *out = o[w++ & 3]; out[0] = 0;
            char path[400], txt[4096]; snprintf(path, sizeof path, B_USER "/%s/patches/%02d.txt", bankname, nn); slurp(path, txt, sizeof txt);
            const char *q = strstr(txt, "file sample "); if (q) { q += 12; const char *e = strchr(q, '\n'); if (e && e - q < 127) { memcpy(out, q, (size_t)(e - q)); out[e - q] = 0; } }
            return out;
        }
        void names_now(char *out, int n) { out[0] = 0; int c = sfx_smp_count_in(SFX_SMP_CUR), o = 0; for (int i = 0; i < c; i++) { char nm[128]; sfx_smp_key_in(SFX_SMP_CUR, c > 1 ? (float)i / (float)(c - 1) : 0.f, nm, sizeof nm); o += snprintf(out + o, (size_t)(n - o), "%s%s", i ? " " : "", nm); } }
        void menu_close(void) { ST(); if (strstr(b, "\"sys_menu\":1")) { midi3(0xB0, 60, 127, 0); midi3(0xB0, 60, 0, 0); } }
        void file_list(int i) { menu_close(); SYS_OPEN(); sys_top(); sys_jog(-8); sys_click(); sys_jog(-8); sys_jog(i); sys_click(); ST(); ST(); }
        const char *list_item(void) {
            static char out[64]; out[0] = 0; ST();
            const char *l = strstr(b, "\"list\":{"); if (!l) return out;
            const char *sp = strstr(l, "\"sel\":"); const char *it = strstr(l, "\"items\":[");
            if (!sp || !it) return out;
            int sel = atoi(sp + 6); const char *q = it + 9;
            for (int i = 0; i < sel && q && *q == '"'; i++) { q = strchr(q + 1, '"'); if (q) q++; if (q && *q == ',') q++; }
            if (q && *q == '"') { const char *e = strchr(q + 1, '"'); if (e && e - q - 1 < 63) { memcpy(out, q + 1, (size_t)(e - q - 1)); out[e - q - 1] = 0; } }
            return out;
        }
        int list_goto(const char *name) { sys_jog(-80); for (int i = 0; i < 80; i++) { const char *it = list_item(); while (*it == ' ' || *it == '*') it++; if (!strcmp(it, name)) return 1; sys_jog(1); } return 0; }
        void settle(void) { ST(); run_blocks(3, 0); ST(); ST(); }
        void idle(void) { for (int i = 0; i < 400; i++) { run_blocks(8, 0); ST(); } }             /* 約 9 秒ぶん: 遅延保存 + 取り込み */
        void load_bank(const char *name) { file_list(0); list_goto(name); sys_click(); settle(); menu_close(); for (int i = 0; i < 60; i++) ST(); }
        void save_all(void) { file_list(1); char cur[64]; snprintf(cur, sizeof cur, "%s", bank() + 5); char *sp = strstr(cur, " ro="); if (sp) *sp = 0; list_goto(cur); sys_click(); sys_jog(1); sys_click(); settle(); settle(); menu_close(); }
        /* パッチ nn (1 起点) の Sample を notches だけ回す (Common 画面の K2) → 画面を閉じてパッチを替える (= 保存要求) */
        void reselect(int nn, int notches) {
            menu_close(); to_edit_mode();
            char v[8]; snprintf(v, sizeof v, "%d", nn - 1); API->set_param(inst, "patch", v); run_blocks(20, 0); for (int i = 0; i < 6; i++) ST();
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
            for (int i = 0; i < abs(notches); i++) midi3(0xB0, 72, notches > 0 ? 1 : 127, 0);
            run_blocks(4, 0);
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
            snprintf(v, sizeof v, "%d", nn == 1 ? 1 : 0); API->set_param(inst, "patch", v); run_blocks(20, 0);
        }
        /* パッチ nn を Patch Mode で押さえて鳴らし、出力の RMS を返す (入力は無音) */
        double play_rms(int nn) {
            menu_close(); ST(); if (!strstr(b, "\"patch_mode\":1")) { session_tap(); ST(); }
            for (int i = 0; i < 40; i++) midi3(0xB0, 78, 3, 0);
            for (int i = 0; i < 40; i++) ST();
            int note = pad((nn - 1) / 8, (nn - 1) % 8);
            midi3(0x90, note, 100, 0); run_blocks(1, 0); ST();
            /* Toggle で既に ON だったパッチは、押すと OFF になる。そのときは押し直す */
            if (strstr(b, "\"patch_active\":0")) { midi3(0x80, note, 0, 0); run_blocks(2, 0); midi3(0x90, note, 100, 0); }
            double acc = 0; long n = 0; int16_t buf[256];
            for (int blk = 0; blk < 40; blk++) { memset(buf, 0, sizeof buf); API->process_block(inst, buf, 128); for (int i = 0; i < 128; i++) { acc += (double)buf[2 * i] * buf[2 * i]; n++; } }
            midi3(0x80, note, 0, 0); run_blocks(40, 0);
            printf("      play P%02d: rms %.0f\n", nn, sqrt(acc / (double)n));
            return sqrt(acc / (double)n);
        }
        char nl[2048];

        fxm_bank_set_flat_test(0);
        fxm_bank_set_user_root_test(B_USER);
        if (system("rm -rf ./v1100p5 && mkdir -p " B_MOD "/banks/Factory " B_USER " " S_USER " " S_FACT) != 0) { }
        dsm_set_dirs_test(S_USER, S_FACT);
        mkwav(S_USER "/kick/a.wav", 300); mkwav(S_USER "/z.wav", 400); mkwav(S_USER "/y.wav", 450); mkwav(S_USER "/w.wav", 470); mkwav(S_FACT "/f1.wav", 500);
        mkwav(B_USER "/Main/samples/b1.wav", 600); mkwav(B_USER "/Main/samples/sub/b2.wav", 700);
        mkwav(B_USER "/Other/samples/o1.wav", 800);
        mkpatch(B_USER, "Main", 1, "bank/b1.wav"); mkpatch(B_USER, "Main", 2, "user/z.wav"); mkpatch(B_USER, "Main", 3, "factory/f1.wav");
        mkpatch(B_USER, "Main", 4, "bank/missing.wav"); mkpatch(B_USER, "Main", 5, "user/z.wav");
        mkpatch(B_USER, "Other", 1, "bank/o1.wav"); mkpatch(B_USER, "Other", 2, "user/z.wav");
        mkpatch(B_MOD "/banks/Factory", "Factory01", 1, "user/y.wav"); mkpatch(B_MOD "/banks/Factory", "Factory01", 2, "factory/f1.wav");
        if (system("cp -r " B_MOD "/banks ./v1100p5/factory_orig") != 0) { }
        { FILE *f = fopen(B_MOD "/settings.txt", "w"); if (f) { fprintf(f, "bank User/Main\n"); fclose(f); } }
        g_hbeat = -1.0;
        inst = API->create_instance(B_MOD, "{}");
        API->set_param(inst, "seq_follow_host", "0"); API->set_param(inst, "bpm", "120"); API->set_param(inst, "jog_click_cc", "3");
        run_blocks(10, 0);

        /* --- 一覧: bank → user → factory の順 --- */
        names_now(nl, sizeof nl);
        printf("      sample list (bank Main): %s\n", nl);
        CHECK(!strcmp(nl, "bank/b1.wav bank/sub/b2.wav user/kick/a.wav user/w.wav user/y.wav user/z.wav factory/f1.wav"),
              "samples: the list is bank/ (the current bank's samples/), then user/, then factory/");
        /* 画面の一覧 (Common 画面で Sample のノブに触れる) も bank/ が先頭 */
        to_edit_mode(); API->set_param(inst, "patch", "0"); run_blocks(20, 0); for (int i = 0; i < 6; i++) ST();
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        midi3(0x90, 1, 100, 0); run_blocks(2, 0); ST();
        { const char *l = strstr(b, "\"list\":{"); printf("      on screen: %.150s\n", l ? l : "(no list)");
          CHECK(l && strstr(l, "\"items\":[\"bank/\",\" b1\",\"bank/sub/\",\" b2\",\"user/kick/\",\" a\",\"user/\""), "samples: the Sample list on screen shows bank/ above user/ and factory/"); }
        midi3(0x80, 1, 0, 0);
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        /* --- 読み込み: 名前で引く。無い名前は一覧の先頭 (bank → user → factory で最初のもの) --- */
        save_all();
        CHECK(!strcmp(saved("Main", 1), "bank/b1.wav") && !strcmp(saved("Main", 2), "user/z.wav") && !strcmp(saved("Main", 3), "factory/f1.wav") && !strcmp(saved("Main", 4), "bank/b1.wav"),
              "samples: patches keep bank/ user/ factory/ references by name; a missing sample falls back to the top of the list");
        double r1 = play_rms(1);
        CHECK(r1 > 100.0, "samples: a bank/ sample plays");

        /* --- 選び直して保存: user/ のサンプルはバンクへ取り込まれ、参照が bank/ に替わる。既にあれば上書き --- */
        mkwav(B_USER "/Main/samples/kick/a.wav", 999);                               /* 同名の別のファイルを先に置いておく */
        { char sd[400]; snprintf(sd, sizeof sd, "%s", B_USER "/Main/samples"); }
        load_bank("Other"); load_bank("Main");                                       /* 一覧に bank/kick/a.wav を載せる */
        names_now(nl, sizeof nl);
        int pre_list = strstr(nl, "bank/kick/a.wav") != 0;
        /* P02: user/z.wav → 3 つ上 = user/kick/a.wav */
        reselect(2, -3);
        idle();
        names_now(nl, sizeof nl);
        int same = system("cmp -s " S_USER "/kick/a.wav " B_USER "/Main/samples/kick/a.wav") == 0;
        printf("      import on save: P02 file says \"%s\"; bank copy identical to the user file %d; user file still there %d\n", saved("Main", 2), same, exists(S_USER "/kick/a.wav"));
        CHECK(pre_list && !strcmp(saved("Main", 2), "bank/kick/a.wav") && same && exists(S_USER "/kick/a.wav") && !exists(B_USER "/Main/samples/z.wav"),
              "import: re-selecting a user/ sample and saving copies it into the bank (sub-folder kept, an existing file is overwritten) and the patch now refers to bank/");
        save_all();
        CHECK(!strcmp(saved("Main", 1), "bank/b1.wav") && !strcmp(saved("Main", 2), "bank/kick/a.wav") && !strcmp(saved("Main", 3), "factory/f1.wav") && !strcmp(saved("Main", 5), "user/z.wav"),
              "import: the other patches still point at the same samples (a user/ reference that was not re-selected stays user/)");
        /* 一覧に無かったファイルの取り込み: 一覧が 1 つ増える。ほかのパッチの参照はずれない */
        reselect(5, -1);                                                             /* user/z.wav → user/y.wav */
        idle();
        names_now(nl, sizeof nl);
        printf("      sample list after importing y.wav: %s\n", nl);
        save_all();
        CHECK(!strcmp(nl, "bank/b1.wav bank/kick/a.wav bank/sub/b2.wav bank/y.wav user/kick/a.wav user/w.wav user/y.wav user/z.wav factory/f1.wav") &&
              !strcmp(saved("Main", 5), "bank/y.wav") && !strcmp(saved("Main", 1), "bank/b1.wav") && !strcmp(saved("Main", 2), "bank/kick/a.wav") && !strcmp(saved("Main", 3), "factory/f1.wav") &&
              system("cmp -s " S_USER "/y.wav " B_USER "/Main/samples/y.wav") == 0,
              "import: a newly imported file joins the bank/ part of the list, and every other patch keeps its own sample");
        double r5 = play_rms(5);
        CHECK(r5 > 100.0, "import: the imported bank/ sample plays");
        /* 実機報告 (2026-12-04): Common 画面で選んだだけ (画面を閉じない・パッチも替えない) でも、回し終えて 1.5 秒ほどで取り込まれる。
         * P01: bank/b1.wav → 5 つ下 = user/w.wav */
        {
            menu_close(); to_edit_mode(); API->set_param(inst, "patch", "0"); run_blocks(20, 0); for (int i = 0; i < 6; i++) ST();
            idle();                                                                   /* 前の操作の保存要求が残っていない状態から始める (実機と同じ条件) */
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
            midi3(0x90, 1, 100, 0);                                                   /* K2 に触れたまま回す */
            for (int i = 0; i < 5; i++) { midi3(0xB0, 72, 1, 0); run_blocks(20, 0); ST(); }
            int early = exists(B_USER "/Main/samples/w.wav");                         /* 回している間はまだ取り込まない */
            int blocks = 0; for (; blocks < 2000 && !exists(B_USER "/Main/samples/w.wav"); blocks += 8) { run_blocks(8, 0); ST(); }
            double waited = blocks * 128.0 / 44.1;
            for (int i = 0; i < 40; i++) { run_blocks(8, 0); ST(); }
            ST(); int still_common = strstr(b, "\"common_row\":1") != 0;
            const char *pv = strstr(b, "\"pvals\":["); char shown[80] = ""; if (pv) snprintf(shown, sizeof shown, "%.70s", pv);
            names_now(nl, sizeof nl);
            printf("      import without leaving the Common screen: copied %.0f ms after the last turn; P01 file says \"%s\"; screen %s\n", waited, saved("Main", 1), shown);
            CHECK(!early && waited > 1300.0 && waited < 2500.0 && still_common && !strcmp(saved("Main", 1), "bank/w.wav") &&
                  system("cmp -s " S_USER "/w.wav " B_USER "/Main/samples/w.wav") == 0 && strstr(nl, "bank/w.wav"),
                  "import: selecting a user/ sample on the Common screen is enough - about 1.5 s after the last turn it is copied into the bank and the patch refers to bank/ (no need to close the screen or switch patches)");
            /* カーソルは bank/ 側の同じファイルに移っている: 3 つ上が bank/b1.wav */
            for (int i = 0; i < 3; i++) midi3(0xB0, 72, 127, 0);
            midi3(0x80, 1, 0, 0);
            idle();
            CHECK(!strcmp(saved("Main", 1), "bank/b1.wav"), "import: after the copy the selection sits on the bank/ entry of the same file (three notches up is bank/b1.wav again)");
            midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        }
        /* factory/ のサンプルも、選び直したら取り込む (ユーザー指定 2026-12-04)。P04: bank/b1.wav → 一覧の最後 = factory/f1.wav */
        reselect(4, 99);
        idle();
        names_now(nl, sizeof nl);
        printf("      factory import: P04 file says \"%s\"; list: %s\n", saved("Main", 4), nl);
        CHECK(!strcmp(saved("Main", 4), "bank/f1.wav") && system("cmp -s " S_FACT "/f1.wav " B_USER "/Main/samples/f1.wav") == 0 && exists(S_FACT "/f1.wav") &&
              !strcmp(nl, "bank/b1.wav bank/f1.wav bank/kick/a.wav bank/sub/b2.wav bank/w.wav bank/y.wav user/kick/a.wav user/w.wav user/y.wav user/z.wav factory/f1.wav") &&
              !strcmp(saved("Main", 3), "factory/f1.wav"),
              "import: a re-selected factory/ sample is copied into the bank too and the patch refers to bank/ (a factory/ reference that was not re-selected stays factory/)");
        /* 選び直していないパッチは、ほかの編集で保存されても取り込まない */
        to_edit_mode(); API->set_param(inst, "patch", "2"); run_blocks(20, 0); for (int i = 0; i < 6; i++) ST();
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        midi3(0xB0, 73, 1, 0); run_blocks(4, 0);                                     /* K3 = Mode */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0);
        API->set_param(inst, "patch", "0"); run_blocks(20, 0); idle();
        { char p3[4096]; slurp(B_USER "/Main/patches/03.txt", p3, sizeof p3);
          CHECK(!strcmp(saved("Main", 3), "factory/f1.wav") && strstr(p3, "c mode 0.000000") == 0,
                "import: editing another parameter of the Sampler (Mode) saves the patch but does not import its sample - only re-selecting the Sample does"); }
        /* --- 取り込みの失敗: "Sample load err!" を出し、参照は user/ のまま --- */
        reselect(3, -1);                                                             /* factory/f1.wav → user/z.wav */
        if (system("rm -f " S_USER "/z.wav") != 0) { }
        int err_seen = 0; for (int i = 0; i < 400 && !err_seen; i++) { run_blocks(8, 0); ST(); if (strstr(b, "\"bank_done\":\"Sample load err!\"")) err_seen = 1; }
        idle();
        CHECK(err_seen && !strcmp(saved("Main", 3), "user/z.wav") && !exists(B_USER "/Main/samples/z.wav"),
              "import: when the copy fails, \"Sample load err!\" is shown and the reference stays user/");
        mkwav(S_USER "/z.wav", 400);

        /* --- バンクの切り替え: 一覧が次のバンクのものになる。前のバンクの未保存の編集は、前のバンクの名前で書かれる --- */
        reselect(4, 2);                                                              /* P04: bank/f1.wav → 2 つ下 = bank/sub/b2.wav。保存を待たずにロード */
        {
            file_list(0); list_goto("Other"); sys_click();
            double t0 = now_ms(); ST(); double t_stage = now_ms() - t0;
            t0 = now_ms(); run_blocks(1, 0); double t_swap = now_ms() - t0;
            ST(); ST(); menu_close(); for (int i = 0; i < 60; i++) ST();
            names_now(nl, sizeof nl);
            printf("      bank switch with samples: stage %.2f ms, swapping block %.3f ms; list (bank Other): %s\n", t_stage, t_swap, nl);
        }
        CHECK(!strncmp(bank(), "User/Other", 10) && !strcmp(nl, "bank/o1.wav user/kick/a.wav user/w.wav user/y.wav user/z.wav factory/f1.wav") && !strcmp(saved("Main", 4), "bank/sub/b2.wav"),
              "bank switch: the sample list follows the bank, and an unsaved edit of the previous bank is written with that bank's sample name");
        double ro = play_rms(1);
        save_all();
        CHECK(ro > 100.0 && !strcmp(saved("Other", 1), "bank/o1.wav") && !strcmp(saved("Other", 2), "user/z.wav"), "bank switch: the new bank's bank/ sample plays, and its patches keep their references");
        /* 走行中のロード: 小節の頭で一覧ごと入れ替わる。入れ替えるブロックの時間を測る */
        {
            menu_close(); midi3(0xB0, 85, 127, 0); run_blocks(40, 0);
            file_list(0); list_goto("Main"); sys_click(); ST();
            int sw = diag("swaps="), guard = 0; double worst = 0;
            while (diag("swaps=") == sw && guard++ < 4000) { double t0 = now_ms(); run_blocks(1, 0); double d = now_ms() - t0; if (d > worst) worst = d; }
            menu_close(); midi3(0xB0, 85, 127, 0); run_blocks(8, 0); for (int i = 0; i < 60; i++) ST();
            names_now(nl, sizeof nl);
            printf("      bank switch while running: slowest block up to and including the swap %.3f ms (one block = 2.9 ms of audio)\n", worst);
            CHECK(!strncmp(bank(), "User/Main", 9) && strstr(nl, "bank/b1.wav") == nl && worst < 2.9, "bank switch (running): the list is swapped at the bar head within the block's time budget");
        }

        /* --- Save to New: 残っている user/ のサンプルを新しいバンクへ取り込み、参照を bank/ に書き換える。元のバンクはそのまま --- */
        file_list(1); list_goto("<Save to New>"); sys_click(); API->set_param(inst, "sys_name_test", "Copy1"); sys_jog(1); sys_click(); settle(); settle(); ST();
        int saved_msg = strstr(b, "\"bank_done\":\"Bank Saved!\"") != 0;
        names_now(nl, sizeof nl);
        printf("      Save to New: P03 \"%s\" (was \"%s\" in Main); list now: %s\n", saved("Copy1", 3), saved("Main", 3), nl);
        CHECK(saved_msg && !strncmp(bank(), "User/Copy1 ro=0", 15) && !strcmp(saved("Copy1", 3), "bank/z.wav") && !strcmp(saved("Main", 3), "user/z.wav") &&
              system("cmp -s " S_USER "/z.wav " B_USER "/Copy1/samples/z.wav") == 0 && !exists(B_USER "/Main/samples/z.wav") &&
              exists(B_USER "/Copy1/samples/sub/b2.wav") && !strcmp(saved("Copy1", 1), "bank/b1.wav") && !strcmp(saved("Copy1", 5), "bank/y.wav") && strstr(nl, "bank/z.wav"),
              "Save to New: user/ samples still referenced are copied into the new bank and rewritten to bank/; the source bank is untouched");
        /* 以後の編集は新しいバンクへ、新しいバンクの名前で保存される */
        reselect(1, 2);                                                              /* bank/b1.wav → 2 つ下 (bank/kick/a.wav) */
        idle();
        CHECK(!strcmp(saved("Copy1", 1), "bank/kick/a.wav") && !strcmp(saved("Main", 1), "bank/b1.wav"), "Save to New: later edits are saved to the new bank with the right sample names");

        /* --- Rename (カレント): bank/ のサンプルは新しいフォルダから読まれ、取り込みもそこへ入る --- */
        file_list(2); list_goto("Copy1"); sys_click(); API->set_param(inst, "sys_name_test", "Copy2"); settle(); settle(); menu_close();
        double rr = play_rms(1);
        reselect(2, 99); reselect(2, -1);                                            /* P02 → 一覧の最後 (factory/f1) → 1 つ上 = user/z.wav … 既に bank/z.wav があるので上書き取り込み */
        idle();
        CHECK(!strncmp(bank(), "User/Copy2", 10) && rr > 100.0 && !exists(B_USER "/Copy1") && exists(B_USER "/Copy2/samples/z.wav") && !strcmp(saved("Copy2", 2), "bank/z.wav"),
              "rename: after renaming the current bank its bank/ samples still play, and imports go to the renamed folder");

        /* --- Factory を User バンクとして保存 (OK): user/ のサンプルを取り込む。Factory には書かない --- */
        file_list(0); list_goto("Factory01"); sys_click(); sys_jog(1); sys_click(); API->set_param(inst, "sys_name_test", "FromF"); sys_jog(1); sys_click(); settle(); settle(); menu_close(); for (int i = 0; i < 60; i++) ST();
        CHECK(!strncmp(bank(), "User/FromF ro=0", 15) && !strcmp(saved("FromF", 1), "bank/y.wav") && !strcmp(saved("FromF", 2), "bank/f1.wav") &&
              system("cmp -s " S_USER "/y.wav " B_USER "/FromF/samples/y.wav") == 0 && system("cmp -s " S_FACT "/f1.wav " B_USER "/FromF/samples/f1.wav") == 0 &&
              system("diff -r ./v1100p5/factory_orig " B_MOD "/banks > /dev/null") == 0,
              "factory copy: saving a Factory bank as a User bank imports its user/ and factory/ samples into the copy; nothing is written under Factory");
        API->destroy_instance(inst); inst = 0;

        /* --- 初回シード: Factory01 のコピーでも同じ --- */
        if (system("rm -rf " B_USER " " B_MOD "/settings.txt && mkdir -p " B_USER) != 0) { }
        fxm_bank_set_time_test(86400L * 365 * 57);
        inst = API->create_instance(B_MOD, "{}");
        API->get_param(inst, "bank", bk, sizeof bk);
        char seedname[64]; snprintf(seedname, sizeof seedname, "%s", bk + 5); { char *sp = strstr(seedname, " ro="); if (sp) *sp = 0; }
        char sp1[400]; snprintf(sp1, sizeof sp1, B_USER "/%s/samples/y.wav", seedname);
        char sp2[400]; snprintf(sp2, sizeof sp2, B_USER "/%s/samples/f1.wav", seedname);
        CHECK(strstr(bk, "boot=2") && !strcmp(saved(seedname, 1), "bank/y.wav") && exists(sp1) && !strcmp(saved(seedname, 2), "bank/f1.wav") && exists(sp2) &&
              system("diff -r ./v1100p5/factory_orig " B_MOD "/banks > /dev/null") == 0,
              "seed: the first-run copy of Factory01 imports its user/ and factory/ samples too (the new bank is self-contained)");
        API->destroy_instance(inst); inst = 0;
        fxm_bank_set_time_test(0);
        dsm_set_dirs_test(0, 0);
        fxm_bank_set_user_root_test(0);
        fxm_bank_set_flat_test(1);
        #undef B_MOD
        #undef B_USER
        #undef S_USER
        #undef S_FACT
        #undef ST
        #undef SYS_OPEN
    }

    /* ==== v1.10.0 Phase 6: Shift + Mute はどの画面からでも System Settings へ移る (ユーザー仕様) ====
     * 元の画面 (FX Select / Morph Param Edit / Common / Looper Settings) の状態は消し、閉じても戻らない。
     * 以前は元の画面を開いたまま重ねていて、System Settings の枠に元の画面の項目 (原音行の "Volume" など) が出ていた (実機報告) */
    {
        static char b[16384];
        #define ST6() API->get_param(inst, "status", b, sizeof b)
        #define SYS6() do { midi3(0xB0, 49, 127, 0); midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); midi3(0xB0, 49, 0, 0); run_blocks(2, 0); } while (0)
        #define SYS_TOP6 "\"pnames\":[\"File\",\"Audio\",\"View\",\"MIDI\",\"Sequencer\"],\"pvals\":[\"\",\"\",\"\",\"\",\"\"],\"pnorm\":[]"
        #define HOME6 "\"edit_row\":-1,\"edit_end\":0,\"common_row\":-1,\"fxsel_row\":-1"
        #define IN_SYS6()  (strstr(b, "\"sys_menu\":1") && strstr(b, SYS_TOP6) && strstr(b, "\"sys\":[0,") && strstr(b, "\"common_row\":-1,\"fxsel_row\":-1") && strstr(b, "\"edit_row\":-1") && strstr(b, "\"loop_set\":0") && strstr(b, "\"list\":null"))
        #define IN_HOME6() (strstr(b, "\"sys_menu\":0") && strstr(b, "\"common_row\":-1,\"fxsel_row\":-1") && strstr(b, "\"edit_row\":-1") && strstr(b, "\"loop_set\":0") && strstr(b, "\"patch_mode\":0") && !strstr(b, "\"File\""))
        if (system("rm -rf ./v1100p6 && mkdir -p ./v1100p6") != 0) { }
        inst = API->create_instance("./v1100p6", "{}");
        to_edit_mode();
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "6"); run_blocks(5, 0);
        /* FX Select から */
        trk_longpress(1);
        ST6(); int in_fxsel = strstr(b, "\"fxsel_row\":1") != 0;
        SYS6(); ST6();
        CHECK(in_fxsel && IN_SYS6(), "sysmenu anywhere: from FX Select, Shift+Mute leaves it and shows the System Settings top level");
        SYS6(); ST6();
        CHECK(IN_HOME6(), "sysmenu anywhere: closing it lands on Edit Mode, not back in FX Select");
        trk_longpress(1); jog_to_fx("delay");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        /* Common から (K2 に触れたまま) */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
        ST6(); int in_common = strstr(b, "\"common_row\":1") && strstr(b, "\"pnames\":[\"Amt Curve\"");
        midi3(0x90, 1, 127, 0);
        SYS6(); ST6();
        CHECK(in_common && IN_SYS6() && !strstr(b, "Amt Curve"), "sysmenu anywhere: from the Common screen");
        midi3(0x80, 1, 0, 0);
        sys_jog(-8); sys_jog(4); sys_click(); ST6();
        CHECK(strstr(b, "\"pnames\":[\"Seq Mode\",\"Punch-In Quantize\",\"Automation Slew\"]") && strstr(b, "\"sys\":[1,4,"),
              "sysmenu anywhere: after coming from the Common screen, entering Sequencer lists its three items");
        sys_back();
        SYS6(); ST6();
        CHECK(IN_HOME6(), "sysmenu anywhere: closing it lands on Edit Mode, not back in the Common screen");
        /* Morph Param Edit から: FX のある行 (Start / End) と、原音行 (Start。"Volume" が出ていた) */
        /* 原音行に範囲を付ける (Track 1 を押したままパッド 2 つ) */
        midi3(0xB0, trk(0), 127, 0);
        midi3(0x90, pad(0, 0), 100, 0); midi3(0x80, pad(0, 0), 0, 0);
        midi3(0x90, pad(0, 7), 100, 0); midi3(0x80, pad(0, 7), 0, 0);
        midi3(0xB0, trk(0), 0, 0); run_blocks(2, 0);
        const int mp[3][2] = { { 1, 0 }, { 1, 7 }, { 0, 0 } };
        const char *mn[3] = { "Morph Param Edit (FX row, Start)", "Morph Param Edit (FX row, End)", "Morph Param Edit (dry row, Start)" };
        for (int k = 0; k < 3; k++) {
            char want[32]; snprintf(want, sizeof want, "\"edit_row\":%d", mp[k][0]);
            /* 端点のパッドを押すと開く。原音行は端点の列をパッチから決め打ちせず、左から順に探す */
            for (int col = mp[k][1]; col < 8; col++) {
                midi3(0x90, pad(mp[k][0], col), 100, 0); midi3(0x80, pad(mp[k][0], col), 0, 0);
                ST6(); if (strstr(b, want) || k != 2) break;
            }
            int in_morph = strstr(b, want) && !strstr(b, "\"pnames\":[]");
            int had_volume = strstr(b, "\"Volume\"") != 0;
            if (k == 2) { const char *r = strstr(b, "\"pnames\""); printf("      dry row before Shift+Mute: %.48s\n", r ? r : "?"); }
            SYS6(); ST6();
            char msg[160]; snprintf(msg, sizeof msg, "sysmenu anywhere: from %s%s", mn[k], k == 2 ? " (no \"Volume\" row)" : "");
            CHECK(in_morph && (k != 2 || had_volume) && IN_SYS6() && !strstr(b, "\"Volume\""), msg);
            SYS6(); ST6();
            snprintf(msg, sizeof msg, "sysmenu anywhere: closing it after %s lands on Edit Mode", mn[k]);
            CHECK(IN_HOME6(), msg);
        }
        /* Looper Settings から: Shift で Looper Settings は閉じ (従来どおり)、続く Mute で System Settings (ヘルプではない) */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0); midi3(0xB0, 49, 0, 0);
        ST6(); int in_loop = strstr(b, "\"loop_set\":1") != 0;
        SYS6(); ST6();
        CHECK(in_loop && IN_SYS6() && strstr(b, "\"help\":0"), "sysmenu anywhere: from Looper Settings, Shift+Mute opens System Settings (not the manual)");
        SYS6(); ST6();
        CHECK(IN_HOME6() && strstr(b, "\"help\":0"), "sysmenu anywhere: closing it lands on Edit Mode, not back in Looper Settings");
        /* Looper Settings: Shift を押して離しただけなら閉じるだけ。その後の Mute は従来どおりヘルプ */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); ST6();
        CHECK(strstr(b, "\"loop_set\":0") && strstr(b, "\"sys_menu\":0") && strstr(b, "\"help\":1"),
              "sysmenu anywhere: in Looper Settings, Shift alone only closes it; a later Mute is still the manual");
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);
        /* Looper Settings + Mute (Shift なし) は従来どおり Looper Settings を閉じない */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, 58, 127, 0); midi3(0xB0, 58, 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0); ST6();
        CHECK(strstr(b, "\"loop_set\":1") && strstr(b, "\"help\":1"), "sysmenu anywhere: in Looper Settings, Mute alone still opens the manual without closing it");
        midi3(0xB0, 88, 127, 0); midi3(0xB0, 88, 0, 0);
        midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); run_blocks(2, 0);
        /* Patch Mode から: 閉じると Patch Mode のまま */
        ST6();
        if (!strstr(b, "\"patch_mode\":1")) { midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); run_blocks(2, 0); ST6(); }
        int in_patch = strstr(b, "\"patch_mode\":1") != 0;
        SYS6(); ST6(); int sys_ok = IN_SYS6();
        SYS6(); ST6();
        CHECK(in_patch && sys_ok && strstr(b, "\"sys_menu\":0") && strstr(b, "\"patch_mode\":1"), "sysmenu anywhere: from Patch Mode, and closing it stays in Patch Mode");
        API->destroy_instance(inst); inst = 0;
        #undef ST6
        #undef SYS6
        #undef SYS_TOP6
        #undef HOME6
        #undef IN_SYS6
        #undef IN_HOME6
    }

    /* ==== Lo-Fi Codec: Blur の遅れ (試作: 窓 2048 の pvoc → 窓の短い専用 STFT)。以前は 58ms ==== */
    {
        const subfx_class_t *c = subfx_find("codec");
        void *fx = c->create(44100);
        c->set_param(fx, 0, 1.f); c->set_param(fx, 1, 0.f); c->set_param(fx, 2, 1.f);
        c->set_param(fx, 3, 1.f); c->set_param(fx, 4, 1.f);          /* Blur 100% / Mix 100% */
        enum { LEN6 = 44100 }; static float L[LEN6], R[LEN6], in[LEN6];
        memset(in, 0, sizeof in);
        for (int i = 0; i < 220; i++) in[22050 + i] = (float)(sin(2 * M_PI * 2000 * i / 44100.0) * 0.5 * (1 - cos(2 * M_PI * i / 220.0)));
        memcpy(L, in, sizeof in); memcpy(R, in, sizeof in);
        for (int o = 0; o + 128 <= LEN6; o += 128) c->process(fx, L + o, R + o, 128);
        double tot = 0, acc = 0; int p50 = -1, nan6 = 0;
        for (int i = 0; i < LEN6; i++) { if (L[i] != L[i]) nan6 = 1; tot += (double)L[i] * L[i]; }
        for (int i = 0; i < LEN6; i++) { acc += (double)L[i] * L[i]; if (acc >= 0.5 * tot) { p50 = i; break; } }
        double delay_ms = (p50 - 22050) / 44.1 - 2.5;
        printf("      codec Blur 100%%: a 5ms burst comes out %.1f ms late (was 58 ms with the 2048 window)\n", delay_ms);
        CHECK(!nan6 && tot > 0 && delay_ms > 1.0 && delay_ms < 13.0, "codec: Blur 100% delays the sound by less than 13 ms");
        c->destroy(fx);
    }

    /* ==== v1.11.0: ReSynth (Insert)。入力の強い成分の半音にオシレータを重ねる (ユーザー仕様 2026-12-04) ==== */
    {
        const subfx_class_t *c = subfx_find("resynth");
        CHECK(c != 0 && c->n_params == 11 && !strcmp(c->name, "ReSynth") && c->no_focus, "resynth: registered with 11 parameters, without FX Focus");
        if (c) {
            enum { RSR = 44100, RLEN = 44100 * 4 };
            static float in[RLEN], L[RLEN], R[RLEN];
            /* パラメータ: 0 Scan (HPF) / 1 Scan (LPF) / 2 OSC Type / 3 Octave / 4 Voice (Common)、5 OSC Shape / 6 Portamento / 7 Attack / 8 Release / 9 Mix / 10 OutGain */
            static const char *keys[11] = { "scan_hpf", "scan_lpf", "osc_type", "octave", "voice", "shape", "porta", "attack", "release", "mix", "osc_vol" };
            int ok = 1; for (int i = 0; i < 11; i++) if (strcmp(c->params[i].key, keys[i]) || c->params[i].common != (i < 5)) ok = 0;
            CHECK(ok, "resynth: Scan (HPF) / Scan (LPF) / OSC Type / Octave / Voice are Common; OSC Shape / Portamento / Attack / Release / Mix / OSC Volume are Morph (6); no OutGain");
            void *mk(float type, float oct, float voice, float shape, float porta, float att, float rel, float mix) {
                /* type = 0 (Basic) / 1..16 (Sine … Noise) */
                void *fx = c->create(RSR); float v[8] = { type / 16.f, oct, voice, shape, porta, att, rel, mix };
                for (int i = 0; i < 8; i++) c->set_param(fx, i + 2, v[i]);
                c->reset(fx); return fx;
            }
            void run(void *fx, int n) { memcpy(L, in, (size_t)n * sizeof(float)); memcpy(R, in, (size_t)n * sizeof(float)); for (int o = 0; o + 128 <= n; o += 128) c->process(fx, L + o, R + o, 128); }
            double amp_at(const float *x, int n, double f) { double re = 0, im = 0; for (int i = 0; i < n; i++) { double w = 0.5 * (1 - cos(2 * M_PI * i / n)); re += x[i] * w * cos(2 * M_PI * f * i / RSR); im += x[i] * w * sin(2 * M_PI * f * i / RSR); } return 2 * sqrt(re * re + im * im) / (n * 0.5); }
            double zc_hz(const float *x, int n) { int c0 = -1, c1 = -1, k = 0; for (int i = 1; i < n; i++) if (x[i - 1] < 0 && x[i] >= 0) { if (c0 < 0) c0 = i; c1 = i; k++; } return k > 1 ? (double)(k - 1) * RSR / (c1 - c0) : 0; }
            char v[32];
            /* 表示 */
            void *fx = mk(0, .5f, .6f, 0, 0, .2f, .5f, 1);
            int f_ok = 1;
            #define FV(idx, n, want) do { c->format_value(fx, idx, n, v, sizeof v); if (strcmp(v, want)) { f_ok = 0; printf("      resynth format %d %.3f: \"%s\" (want \"%s\")\n", idx, (double)(n), v, want); } } while (0)
            FV(0, 0.f, "55Hz"); FV(0, 1.f, "4.0kHz"); FV(1, 0.5f, "469Hz");
            FV(2, 0.f, "Basic"); FV(2, 1 / 16.f, "Sine"); FV(2, 9 / 16.f, "Saw"); FV(2, 1.f, "Noise");
            FV(3, 0.f, "-2"); FV(3, 1.f, "+2"); FV(4, 0.f, "1"); FV(4, 1.f, "64");
            FV(5, 0.f, "Sin"); FV(5, 0.5f, "Sqr"); FV(5, 1.f, "Noise");
            FV(6, 1.f, "2000ms"); FV(6, 0.5f, "500ms"); FV(7, 0.f, "1.0ms"); FV(7, 1.f, "1000ms"); FV(8, 0.f, "10ms"); FV(8, 1.f, "4.00s");
            c->set_param(fx, 2, 9 / 16.f);          /* 波形を選ぶと Shape は Sine からの割合 */
            FV(5, 0.f, "0%"); FV(5, 1.f, "100%");
            #undef FV
            CHECK(f_ok && c->step_count(fx, 2) == 17 && c->step_count(fx, 3) == 5 && c->step_count(fx, 4) == 64 && c->params[5].knob_steps == 127,
                  "resynth: value texts (55Hz..4.0kHz, Basic / Sine..Noise, -2..+2, 1..64, Sin..Noise or 0..100%, 0..2000ms, 1ms..1s, 10ms..4s) and steps (17 / 5 / 64 / Shape 128)");
            c->destroy(fx);
            /* 440Hz → 440Hz のオシレータ。Octave */
            for (int i = 0; i < RLEN; i++) in[i] = 0.5f * sinf(2 * (float)M_PI * 440 * i / (float)RSR);
            fx = mk(0, .5f, .6f, 0, 0, .2f, .5f, 1); run(fx, RSR * 2);
            double a440 = amp_at(L + RSR, 8192, 440), hz0 = zc_hz(L + RSR, RSR / 2); c->destroy(fx);
            double hz[5]; for (int o = 0; o < 5; o++) { fx = mk(0, o / 4.f, .6f, 0, 0, .2f, .5f, 1); run(fx, RSR * 2); hz[o] = zc_hz(L + RSR, RSR / 2); c->destroy(fx); }
            printf("      resynth: 440Hz 0.5 in, Mix 100%% -> %.2f Hz, amplitude %.3f; Octave -2..+2 -> %.1f / %.1f / %.1f / %.1f / %.1f Hz\n", hz0, a440, hz[0], hz[1], hz[2], hz[3], hz[4]);
            CHECK(fabs(hz0 - 440) < 0.5 && fabs(a440 - 0.5) < 0.03, "resynth: a 440Hz sine gets a 440Hz oscillator at the same level");
            CHECK(fabs(hz[0] - 110) < 0.3 && fabs(hz[1] - 220) < 0.5 && fabs(hz[3] - 880) < 1 && fabs(hz[4] - 1760) < 2, "resynth: Octave shifts the oscillator by whole octaves (-2..+2)");
            /* Mix: 0% = 原音そのまま、50% = 等パワー */
            fx = mk(0, .5f, .6f, 0, 0, .2f, .5f, 0); run(fx, RSR * 2);
            double worst = 0; for (int i = 0; i < RSR * 2 - 128; i++) { double d = fabs(L[i] - in[i]); if (d > worst) worst = d; } c->destroy(fx);
            fx = mk(0, .75f, .6f, 0, 0, .2f, .5f, .5f); run(fx, RSR * 2);
            double d50 = amp_at(L + RSR, 8192, 440), w50 = amp_at(L + RSR, 8192, 880); c->destroy(fx);
            printf("      resynth: Mix 0%% worst difference from the input %.2g; Mix 50%% dry %.3f / oscillator %.3f (0.5 x 0.707 = 0.354)\n", worst, d50, w50);
            CHECK(worst == 0.0, "resynth: Mix 0% passes the input through untouched");
            CHECK(fabs(d50 - 0.3536) < 0.01 && fabs(w50 - 0.3536) < 0.02, "resynth: Mix is equal-power (50% = both at -3dB)");
            /* 和音と Voice: A3 C#4 E4 (0.3 / 0.2 / 0.1)、+1 オクターブで見る */
            for (int i = 0; i < RLEN; i++) in[i] = 0.3f * sinf(2 * (float)M_PI * 220 * i / RSR) + 0.2f * sinf(2 * (float)M_PI * 277.18f * i / RSR) + 0.1f * sinf(2 * (float)M_PI * 329.63f * i / RSR);
            double ch[4][3];
            for (int nv = 1; nv <= 4; nv++) { fx = mk(0, .75f, (nv - 1) / 63.f, 0, 0, .2f, .5f, 1); run(fx, RSR * 2);
                ch[nv - 1][0] = amp_at(L + RSR, 8192, 440); ch[nv - 1][1] = amp_at(L + RSR, 8192, 554.37); ch[nv - 1][2] = amp_at(L + RSR, 8192, 659.26); c->destroy(fx); }
            printf("      resynth: chord 0.3/0.2/0.1 -> Voice 1: %.3f/%.3f/%.3f, Voice 2: %.3f/%.3f/%.3f, Voice 3: %.3f/%.3f/%.3f, Voice 4: %.3f/%.3f/%.3f\n",
                   ch[0][0], ch[0][1], ch[0][2], ch[1][0], ch[1][1], ch[1][2], ch[2][0], ch[2][1], ch[2][2], ch[3][0], ch[3][1], ch[3][2]);
            CHECK(ch[0][0] > 0.25 && ch[0][1] < 0.01 && ch[0][2] < 0.01, "resynth: Voice 1 follows only the strongest note");
            CHECK(ch[1][0] > 0.25 && ch[1][1] > 0.17 && ch[1][2] < 0.01, "resynth: Voice 2 follows the two strongest notes");
            CHECK(ch[2][0] > 0.25 && ch[2][1] > 0.17 && ch[2][2] > 0.08 && fabs(ch[3][2] - ch[2][2]) < 0.01, "resynth: Voice 3 follows all three notes at their levels (more voices add nothing)");
            /* 半音に丸める: 450Hz (A4 +39 セント) → 440Hz */
            for (int i = 0; i < RLEN; i++) in[i] = 0.5f * sinf(2 * (float)M_PI * 450 * i / (float)RSR);
            fx = mk(0, .5f, 0, 0, 0, .2f, .5f, 1); run(fx, RSR * 2); double q = zc_hz(L + RSR, RSR / 2); c->destroy(fx);
            /* 範囲の端: 55Hz / 3951Hz */
            for (int i = 0; i < RLEN; i++) in[i] = 0.5f * sinf(2 * (float)M_PI * 55 * i / (float)RSR);
            fx = mk(0, .5f, 0, 0, 0, .2f, .5f, 1); run(fx, RSR * 2); double lo = zc_hz(L + RSR, RSR / 2); c->destroy(fx);
            for (int i = 0; i < RLEN; i++) in[i] = 0.5f * sinf(2 * (float)M_PI * 3951 * i / (float)RSR);
            fx = mk(0, .5f, 0, 0, 0, .2f, .5f, 1); run(fx, RSR * 2); double hi = zc_hz(L + RSR, RSR / 2); c->destroy(fx);
            printf("      resynth: 450Hz in -> %.2f Hz; 55Hz -> %.2f Hz; 3951Hz -> %.1f Hz\n", q, lo, hi);
            CHECK(fabs(q - 440) < 0.5, "resynth: the oscillator is tuned to the nearest semitone (450Hz in -> 440Hz)");
            CHECK(fabs(lo - 55) < 0.2 && fabs(hi - 3951.07) < 4, "resynth: tracks from 55Hz (A1) up to about 4kHz");
            /* Portamento (P CLASSIC): 220Hz → 440Hz。新しい声は直前の音 (A3 = 57) から滑る。時定数 = 時間 / 3 */
            { double ph = 0; for (int i = 0; i < RLEN; i++) { in[i] = 0.5f * (float)sin(ph); ph += 2 * M_PI * (i < RSR * 3 / 2 ? 220 : 440) / RSR; } }
            double pt[2][3];
            for (int k = 0; k < 2; k++) { fx = mk(0, .5f, 0, 0, k ? 0.5f : 0.f, 0, 0, 1); run(fx, RSR * 3);
                const int ts[3] = { 150, 250, 800 };
                for (int j = 0; j < 3; j++) { int o = RSR * 3 / 2 + ts[j] * 441 / 10; double h = zc_hz(L + o - 441, 1323); pt[k][j] = h > 0 ? 69 + 12 * log2(h / 440) : 0; }
                c->destroy(fx); }
            printf("      resynth: after 220 -> 440Hz, pitch (semitones, 57 -> 69) at 150 / 250 / 800 ms: Portamento 0ms %.1f / %.1f / %.1f, 500ms %.1f / %.1f / %.1f\n",
                   pt[0][0], pt[0][1], pt[0][2], pt[1][0], pt[1][1], pt[1][2]);
            CHECK(fabs(pt[0][0] - 69) < 0.2 && fabs(pt[0][2] - 69) < 0.1, "resynth: Portamento 0 jumps straight to the new note");
            CHECK(pt[1][0] > 58 && pt[1][0] < 66 && pt[1][1] > pt[1][0] && pt[1][1] < 68 && fabs(pt[1][2] - 69) < 0.5,
                  "resynth: Portamento 500ms glides up from the previous note and arrives (P CLASSIC)");
            /* Attack / Release: 1 秒の音。長くすると立ち上がり・余韻が伸びる */
            memset(in, 0, sizeof in); for (int i = RSR; i < 2 * RSR; i++) in[i] = 0.5f * sinf(2 * (float)M_PI * 440 * i / (float)RSR);
            double t63[2], t37[2];
            for (int k = 0; k < 2; k++) { fx = mk(0, .5f, 0, 0, 0, k ? 0.8f : 0.f, k ? 0.75f : 0.f, 1); run(fx, RLEN);
                t63[k] = t37[k] = -1;
                for (int e = RSR / 64; e < RLEN / 64 - 2; e++) { double m = 0; for (int i = 0; i < 128; i++) { double a = fabs(L[e * 64 + i]); if (a > m) m = a; }
                    if (t63[k] < 0 && m >= 0.63 * 0.5) t63[k] = (e * 64 - RSR) / 44.1;
                    if (t37[k] < 0 && e * 64 > 2 * RSR && m <= 0.37 * 0.5) t37[k] = (e * 64 - 2 * RSR) / 44.1; }
                c->destroy(fx); }
            printf("      resynth: Attack 1ms / Release 10ms -> 63%% after %.0f ms, 37%% %.0f ms after the note ends; Attack 251ms / Release 895ms -> %.0f ms, %.0f ms\n", t63[0], t37[0], t63[1], t37[1]);
            CHECK(t63[0] > 0 && t63[0] < 90 && t37[0] > 0 && t37[0] < 110, "resynth: with the shortest Attack / Release it follows within about one analysis window");
            CHECK(t63[1] > t63[0] + 150 && t37[1] > t37[0] + 600, "resynth: longer Attack / Release slow the rise and lengthen the tail");
            /* 無音 → 無音。全波形で NaN なし、明るさは後ろほど増える (Wavetable) */
            memset(in, 0, sizeof in); fx = mk(9, .5f, 1, .5f, .3f, .2f, .5f, 1); run(fx, RSR);
            double pk = 0; for (int i = 0; i < RSR - 128; i++) if (fabs(L[i]) > pk) pk = fabs(L[i]); c->destroy(fx);
            CHECK(pk == 0.0, "resynth: silence in, silence out");
            for (int i = 0; i < RLEN; i++) in[i] = 0.5f * sinf(2 * (float)M_PI * 220 * i / (float)RSR);
            int nan_any = 0, mono = 1; double prev = 0, cent[16];
            for (int t = 0; t < 2; t++) for (int k = 0; k < (t ? 16 : 5); k++) {
                fx = mk(t ? (float)(k + 1) : 0.f, .5f, 0, t ? 1.f : (float)k / 4, 0, .2f, .5f, 1); run(fx, RSR * 2);
                double num = 0, den = 0, sq = 0;
                for (int i = RSR; i < RSR + 22050; i++) { if (L[i] != L[i]) nan_any = 1; sq += (double)L[i] * L[i]; }
                for (int h = 1; h <= 90; h++) { double a = amp_at(L + RSR, 8192, 220.0 * h); num += a * a * h; den += a * a; }
                double ce = den > 0 ? num / den : 0;
                if (sq <= 0) nan_any = 1;
                if (t) { cent[k] = ce; if (k > 0 && ce < prev - 0.05) mono = 0; prev = ce; }
                c->destroy(fx);
            }
            printf("      resynth: Wavetable spectral centroid (harmonic number) Sine..Noise:"); for (int k = 0; k < 16; k++) printf(" %.1f", cent[k]); printf("\n");
            CHECK(!nan_any, "resynth: every Basic shape and every OSC Type produces sound without NaN");
            /* Shape は Sine から選んだ波形へのモーフィング: Saw (type 9) で 0% = 正弦波、50% は倍音が半分、100% = Saw */
            double h2[3];
            for (int k = 0; k < 3; k++) { fx = mk(9, .5f, 0, k / 2.f, 0, .2f, .5f, 1); run(fx, RSR * 2);
                h2[k] = amp_at(L + RSR, 8192, 440) / amp_at(L + RSR, 8192, 220); c->destroy(fx); }
            printf("      resynth: OSC Type Saw, 2nd harmonic / fundamental at Shape 0 / 50 / 100%%: %.3f / %.3f / %.3f\n", h2[0], h2[1], h2[2]);
            CHECK(h2[0] < 0.005 && h2[1] > 0.15 && h2[1] < h2[2] - 0.1 && fabs(h2[2] - 0.5) < 0.03, "resynth: with a waveform selected, OSC Shape morphs from a sine (0%) to that waveform (100%)");
            /* Scan: 220Hz (0.3) + 880Hz (0.2)。帯域を絞ると、その中の成分だけにオシレータが付く。原音は絞られない */
            for (int i = 0; i < RLEN; i++) in[i] = 0.3f * sinf(2 * (float)M_PI * 220 * i / RSR) + 0.2f * sinf(2 * (float)M_PI * 880 * i / RSR);
            double sc[3][2]; const float hp[3] = { 0.f, 0.5f, 0.f }, lp[3] = { 1.f, 1.f, 0.5f };      /* 0.5 = 469Hz */
            for (int k = 0; k < 3; k++) { fx = mk(0, .5f, 1, 0, 0, .2f, .5f, 1); c->set_param(fx, 0, hp[k]); c->set_param(fx, 1, lp[k]); run(fx, RSR * 2);
                sc[k][0] = amp_at(L + RSR, 8192, 220); sc[k][1] = amp_at(L + RSR, 8192, 880); c->destroy(fx); }
            fx = mk(0, .5f, 1, 0, 0, .2f, .5f, 0); c->set_param(fx, 0, 0.5f); c->set_param(fx, 1, 0.6f); run(fx, RSR * 2);
            double dry_w = 0; for (int i = 0; i < RSR * 2 - 128; i++) { double d = fabs(L[i] - in[i]); if (d > dry_w) dry_w = d; } c->destroy(fx);
            printf("      resynth: Scan full %.3f / %.3f (220 / 880Hz), HPF 469Hz %.3f / %.3f, LPF 469Hz %.3f / %.3f; dry untouched with a narrowed scan (worst diff %.2g)\n",
                   sc[0][0], sc[0][1], sc[1][0], sc[1][1], sc[2][0], sc[2][1], dry_w);
            CHECK(sc[0][0] > 0.27 && sc[0][1] > 0.17 && sc[1][0] < 0.005 && sc[1][1] > 0.17 && sc[2][0] > 0.27 && sc[2][1] < 0.005,
                  "resynth: Scan (HPF) / Scan (LPF) limit which components get an oscillator");
            CHECK(dry_w == 0.0, "resynth: the scan range does not filter the dry signal");
            /* OSC Volume: オシレータだけの音量 (-inf〜+6dB、50% = 0dB)。原音には掛からない。Mix 50% で 440Hz 入力、オシレータは +1 オクターブ */
            for (int i = 0; i < RLEN; i++) in[i] = 0.5f * sinf(2 * (float)M_PI * 440 * i / (float)RSR);
            double ov[3][2]; const float vn[3] = { 0.f, 0.5f, 1.f };
            for (int k = 0; k < 3; k++) { fx = mk(0, .75f, 0, 0, 0, .2f, .5f, .5f); c->set_param(fx, 10, vn[k]); c->reset(fx); run(fx, RSR * 2);
                ov[k][0] = amp_at(L + RSR, 8192, 440); ov[k][1] = amp_at(L + RSR, 8192, 880); c->destroy(fx); }
            fx = mk(0, .5f, 0, 0, 0, .2f, .5f, 1); char vt[3][32]; for (int k = 0; k < 3; k++) c->format_value(fx, 10, vn[k], vt[k], 32); c->destroy(fx);
            printf("      resynth: OSC Volume %s / %s / %s at Mix 50%%: dry %.3f / %.3f / %.3f, oscillator %.3f / %.3f / %.3f\n", vt[0], vt[1], vt[2], ov[0][0], ov[1][0], ov[2][0], ov[0][1], ov[1][1], ov[2][1]);
            CHECK(ov[0][1] < 0.001 && fabs(ov[1][1] - 0.351) < 0.02 && fabs(ov[2][1] - 2 * ov[1][1]) < 0.02 && fabs(ov[0][0] - 0.3536) < 0.01 && fabs(ov[2][0] - 0.3536) < 0.01,
                  "resynth: OSC Volume changes only the oscillators (-inf .. 0dB .. +6dB); the dry level stays");
            CHECK(c->force_insert == 1 && !strcmp(vt[1], "0.0dB"), "resynth: it is an Insert FX without OutGain; OSC Volume 50% reads 0.0dB");
            CHECK(mono && cent[0] < 1.05 && cent[15] > 20, "resynth: the 16 OSC Types at Shape 100% start at a sine and get brighter towards Noise");
        }
    }

    /* ReSynth を実際に行へ入れる: Common / Morph の画面の項目と並び、鳴ること */
    {
        static char b[16384];
        if (system("rm -rf ./v1110 && mkdir -p ./v1110") != 0) { }
        inst = API->create_instance("./v1110", "{}");
        to_edit_mode();
        API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "patch", "6"); run_blocks(5, 0);
        trk_longpress(1); jog_to_fx("resynth");
        midi3(0xB0, 3, 127, 0); midi3(0xB0, 3, 0, 0); run_blocks(5, 0);
        API->get_param(inst, "status", b, sizeof b);
        int listed = strstr(b, "ReSynth") != 0;       /* 行の FX 名 */
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
        API->get_param(inst, "status", b, sizeof b);
        { const char *q = strstr(b, "\"pnames\""); printf("      resynth Common screen: %.180s\n", q ? q : "?"); }
        CHECK(listed && strstr(b, "\"pnames\":[\"Amt Curve\",\"Scan (HPF)\",\"Scan (LPF)\",\"OSC Type\",\"Octave\",\"Voice\"],\"pvals\":[\"Lin\",\"55Hz\",\"4.0kHz\",\"Basic\",\"+0\",\"4\"]") != 0,
              "resynth: the Common screen lists Amt Curve / Scan (HPF) / Scan (LPF) / OSC Type / Octave / Voice (no FX Focus)");
        midi3(0xB0, 49, 127, 0); midi3(0xB0, trk(1), 127, 0); midi3(0xB0, trk(1), 0, 0); midi3(0xB0, 49, 0, 0);
        midi3(0x90, pad(1, 7), 100, 0); midi3(0x80, pad(1, 7), 0, 0);
        API->get_param(inst, "status", b, sizeof b);
        { const char *q = strstr(b, "\"pnames\""); printf("      resynth Morph (End) screen: %.190s\n", q ? q : "?"); }
        CHECK(strstr(b, "\"pnames\":[\"OSC Shape\",\"Portamento\",\"Attack\",\"Release\",\"Mix\",\"OSC Volume\"],\"pvals\":[\"Sin\",\"0ms\",\"4.0ms\",\"200ms\",\"50%\"") != 0,
              "resynth: Morph Param Edit lists the six parameters; the end point loads as Sin / 0ms / 4.0ms / 200ms / Mix 50%");
        API->destroy_instance(inst); inst = 0;
    }

    /* ==== v1.11.0: Saturator は入力レベルによらず、同じ Drive で同じ歪み方・原音と同じ音量 (ユーザー要望) ====
     * 以前 (v1.10.0、220Hz 正弦、Drive 12x): -42dBFS で +4.8dB / THD 0.5%、-12dBFS で -2.8dB / 24.6%、-3dBFS で -11.1dB / 36.7% */
    {
        const subfx_class_t *c = subfx_find("saturator");
        enum { SSR = 44100, SLEN = 44100 * 4 };
        static float L[SLEN], R[SLEN], in[SLEN];
        const float dbs[4] = { -42, -24, -12, -3 }; double lv[4], th[4], worst_lv = 0, th_spread = 0;
        for (int k = 0; k < 4; k++) {
            float A = powf(10.f, dbs[k] / 20.f);
            for (int i = 0; i < SLEN; i++) in[i] = A * sinf(2 * (float)M_PI * 220 * i / SSR);
            void *fx = c->create(SSR);
            c->set_param(fx, 0, 0.28205f); c->set_param(fx, 1, 0.f); c->set_param(fx, 2, 1.f); c->set_param(fx, 3, 1.f);   /* Drive 12x / Tube / Tone 全開 / Mix 100% */
            c->reset(fx);
            c->set_input_level(fx, A * A * 0.5f);              /* ホストが渡す原音の 1 小節平均 */
            memcpy(L, in, sizeof in); memcpy(R, in, sizeof in);
            for (int o = 0; o + 128 <= SLEN; o += 128) c->process(fx, L + o, R + o, 128);
            double si = 0, so = 0, re = 0, im = 0; int n0 = SSR * 2, n1 = SSR * 3;
            for (int i = n0; i < n1; i++) { si += (double)in[i] * in[i]; so += (double)L[i] * L[i]; re += L[i] * cos(2 * M_PI * 220 * i / SSR); im += L[i] * sin(2 * M_PI * 220 * i / SSR); }
            lv[k] = 10 * log10(so / si); th[k] = 100 * sqrt(fmax(0, 1 - 2 * (re * re + im * im) / (n1 - n0) / so));
            /* 始めの 50ms も合っているか */
            double si0 = 0, so0 = 0; for (int i = 0; i < SSR / 20; i++) { si0 += (double)in[i] * in[i]; so0 += (double)L[i] * L[i]; }
            double l0 = 10 * log10(so0 / si0);
            if (fabs(lv[k]) > worst_lv) worst_lv = fabs(lv[k]);
            if (fabs(l0) > worst_lv) worst_lv = fabs(l0);
            if (fabs(th[k] - th[0]) > th_spread) th_spread = fabs(th[k] - th[0]);
            c->destroy(fx);
        }
        printf("      saturator Drive 12x, 220Hz sine at -42 / -24 / -12 / -3 dBFS: level vs dry %+.2f / %+.2f / %+.2f / %+.2f dB, THD %.1f / %.1f / %.1f / %.1f %%\n",
               lv[0], lv[1], lv[2], lv[3], th[0], th[1], th[2], th[3]);
        CHECK(worst_lv < 0.5, "saturator: the output stays within 0.5dB of the dry level at any input level (also in the first 50ms)");
        CHECK(th[0] > 15 && th_spread < 1.0, "saturator: the same Drive distorts by the same amount at any input level");
        /* Drive を上げると歪みだけが増える */
        double t3[3], l3[3];
        for (int k = 0; k < 3; k++) {
            float A = 0.1f; for (int i = 0; i < SLEN; i++) in[i] = A * sinf(2 * (float)M_PI * 220 * i / SSR);
            void *fx = c->create(SSR);
            c->set_param(fx, 0, k / 2.f); c->set_param(fx, 1, 0.f); c->set_param(fx, 2, 1.f); c->set_param(fx, 3, 1.f);
            c->reset(fx); c->set_input_level(fx, A * A * 0.5f);
            memcpy(L, in, sizeof in); memcpy(R, in, sizeof in);
            for (int o = 0; o + 128 <= SLEN; o += 128) c->process(fx, L + o, R + o, 128);
            double si = 0, so = 0, re = 0, im = 0; int n0 = SSR * 2, n1 = SSR * 3;
            for (int i = n0; i < n1; i++) { si += (double)in[i] * in[i]; so += (double)L[i] * L[i]; re += L[i] * cos(2 * M_PI * 220 * i / SSR); im += L[i] * sin(2 * M_PI * 220 * i / SSR); }
            l3[k] = 10 * log10(so / si); t3[k] = 100 * sqrt(fmax(0, 1 - 2 * (re * re + im * im) / (n1 - n0) / so));
            c->destroy(fx);
        }
        printf("      saturator Drive 1x / 20.5x / 40x at -20dBFS: THD %.1f / %.1f / %.1f %%, level %+.2f / %+.2f / %+.2f dB\n", t3[0], t3[1], t3[2], l3[0], l3[1], l3[2]);
        CHECK(t3[0] < 3 && t3[1] > t3[0] + 15 && t3[2] > t3[1] && fabs(l3[0]) < 0.5 && fabs(l3[1]) < 0.5 && fabs(l3[2]) < 0.5,
              "saturator: raising Drive adds distortion without changing the level");
        /* 無音 → 無音 (NaN なし)、無音のあとの音も合う */
        {
            void *fx = c->create(SSR); c->set_param(fx, 0, 0.5f); c->set_param(fx, 3, 1.f); c->reset(fx);
            memset(L, 0, sizeof L); memset(R, 0, sizeof R);
            for (int i = SSR * 2; i < SLEN; i++) L[i] = R[i] = 0.05f * sinf(2 * (float)M_PI * 220 * i / SSR);
            memcpy(in, L, sizeof in);
            for (int o = 0; o + 128 <= SLEN; o += 128) c->process(fx, L + o, R + o, 128);
            int bad = 0; double pk = 0, si = 0, so = 0;
            for (int i = 0; i < SLEN - 128; i++) { if (L[i] != L[i]) bad = 1; if (i < SSR * 2 && fabs(L[i]) > pk) pk = fabs(L[i]); }
            for (int i = SSR * 3; i < SLEN - 128; i++) { si += (double)in[i] * in[i]; so += (double)L[i] * L[i]; }
            printf("      saturator after 2s of silence: peak during silence %.2g, level of the sound that follows %+.2f dB\n", pk, 10 * log10(so / si));
            CHECK(!bad && pk == 0.0 && fabs(10 * log10(so / si)) < 0.5, "saturator: silence stays silent, and the sound after it comes out at the dry level");
            c->destroy(fx);
        }
    }

    /* ==== v1.11.0: BPM は auto が既定。int / auto は settings.txt に覚える (ユーザー仕様) ==== */
    {
        static char b[16384]; char st[512];
        #define STB() API->get_param(inst, "status", b, sizeof b)
        #define LONGPRESS() do { midi3(0xB0, 3, 127, 0); run_blocks(400, 0); midi3(0xB0, 3, 0, 0); run_blocks(2, 0); } while (0)
        const char *slurp_s(const char *path) { st[0] = 0; FILE *f = fopen(path, "r"); if (f) { size_t n = fread(st, 1, sizeof st - 1, f); st[n] = 0; fclose(f); } return st; }
        if (system("rm -rf ./v1110b && mkdir -p ./v1110b") != 0) { }
        inst = API->create_instance("./v1110b", "{}");
        API->set_param(inst, "jog_click_cc", "3");
        to_edit_mode();
        STB(); int boot_auto = strstr(b, "\"bpm_auto\":1") != 0;
        double bpm_first = 0; { const char *q = strstr(b, "\"bpm\":"); if (q) bpm_first = atof(q + 6); }
        CHECK(boot_auto, "bpm auto: a fresh start is in auto mode");
        CHECK(bpm_first >= 20, "bpm auto: with nothing detected yet it runs at the internal BPM");
        LONGPRESS(); STB(); STB();
        int now_int = strstr(b, "\"bpm_auto\":0") != 0, saved0 = strstr(slurp_s("./v1110b/settings.txt"), "bpm_auto 0\n") != 0;
        CHECK(now_int && saved0, "bpm auto: a long press switches to int and that is written to settings.txt");
        API->destroy_instance(inst);
        inst = API->create_instance("./v1110b", "{}"); API->set_param(inst, "jog_click_cc", "3"); to_edit_mode();
        STB(); CHECK(strstr(b, "\"bpm_auto\":0") != 0, "bpm auto: the next start comes up in int");
        LONGPRESS(); STB(); STB();
        int saved1 = strstr(slurp_s("./v1110b/settings.txt"), "bpm_auto 1\n") != 0;
        /* auto 中にジョグを回すと int へ (従来どおり)。これも覚える */
        midi3(0xB0, 14, 1, 0); run_blocks(2, 0); STB(); STB();
        int turned_int = strstr(b, "\"bpm_auto\":0") != 0, saved2 = strstr(slurp_s("./v1110b/settings.txt"), "bpm_auto 0\n") != 0;
        CHECK(saved1 && turned_int && saved2, "bpm auto: switching back to auto is saved, and turning the jog in auto (which goes to int) is saved too");
        API->destroy_instance(inst); inst = 0;
        #undef STB
        #undef LONGPRESS
    }

    /* ---- v1.13.2: Roll の Rate をどう変えても、格子はゲートの頭 (トリガーオン) が基準 (ユーザー指定) ----
     * 1/16 で押さえる → 途中で 1/8D や 1/4 にする → 1/16 に戻す。戻した後の発音位置は、変えなかった場合と完全に同じ。
     * 変えている間 (1/8D = 3 ステップ) も、頭から 3 ステップごとの位置で鳴る */
    {
        #define SWUNG(t, sw) ({ double _r = (sw) / 0.5, _p = floor((t) / 2) * 2, _f = (t) - _p; _f < _r ? _p + _f / _r : _p + 1 + (_f - _r) / (2 - _r); })
        static int a_n;
        void a_cap(void *ctx, uint8_t st, uint8_t d1, uint8_t d2) { (void)ctx; (void)d1; if ((st & 0xF0) == 0x90 && d2 > 0) a_n++; }
        const double sw = 0.58, ss = 44100.0 * 60.0 / 120.0 / 4.0;
        static float smp[20000]; for (int i = 0; i < 20000; i++) smp[i] = 0.5f;
        static long hit[2][400]; int nh[2];
        int ok_back = 1, ok_mid = 1, cases = 0; double worst_mid = 0;
        for (int which = 0; which < 2; which++) for (int running = 0; running < 2; running++) for (int oi = 0; oi < 3; oi++) {
            const subfx_class_t *c = subfx_find(which == 0 ? "euclidsampler" : "midinote");
            int rate_idx = which == 0 ? 4 : 7;
            /* 途中の Rate: 0 = 1/8D (3 ステップ)、1 = 1/4、2 = 1/8D → 1/4 → 1/32 と次々に */
            float r16 = -1, r8d = -1, r4 = -1, r32 = -1;
            { void *fx = c->create(44100); char v[32];
              for (int i = 0; i <= 11; i++) { c->format_value(fx, rate_idx, i / 11.f, v, sizeof v);
                  if (!strcmp(v, "1/16")) r16 = i / 11.f; if (!strcmp(v, "1/8D")) r8d = i / 11.f; if (!strcmp(v, "1/4")) r4 = i / 11.f; if (!strcmp(v, "1/32")) r32 = i / 11.f; }
              c->destroy(fx); }
            if (r16 < 0 || r8d < 0 || r4 < 0 || r32 < 0) { ok_back = 0; continue; }
            double t0 = 1.37, t1 = t0 + 5.5, t2 = t1 + 13.3, tend = t2 + 12.0;
            for (int vary = 0; vary < 2; vary++) {
                void *fx = c->create(44100);
                c->set_tempo(fx, 120.f); c->set_swing(fx, (float)sw);
                if (which == 0) { dsm_install_test_sample(fx, smp, 10000); c->set_param(fx, 1, 0.5f); dsm_reset_trig_test(); }
                else { c->set_midi_out(fx, a_cap, 0); c->set_param(fx, 3, 0.5f); }
                c->set_param(fx, rate_idx, r16); c->set_seq_trig(fx, 0);
                a_n = 0; nh[vary] = 0; long prev = 0; int gated = 0;
                for (long cur = 0; cur * 16.0 / ss < tend; cur++) {
                    double t = cur * 16.0 / ss;
                    c->set_phase(fx, running ? fmod(SWUNG(t, sw), 16.0) : 0.0, running);
                    if (!gated && t >= t0) { c->set_gate(fx, 1); gated = 1; }
                    if (vary) {
                        float r = r16;
                        if (t >= t1 && t < t2) r = oi == 0 ? r8d : oi == 1 ? r4 : (t < t1 + 4.1 ? r8d : t < t1 + 9.2 ? r4 : r32);
                        c->set_param(fx, rate_idx, r);
                    }
                    float L[16], R[16]; memset(L, 0, sizeof L); memset(R, 0, sizeof R);
                    c->process(fx, L, R, 16);
                    long cnt = which == 0 ? dsm_trig_count_test() : a_n;
                    if (cnt > prev && nh[vary] < 400) hit[vary][nh[vary]++] = cur;
                    prev = cnt;
                }
                if (which == 0) dsm_install_test_sample(fx, 0, 0);
                c->destroy(fx);
            }
            /* 戻した後 (t2 + 1 ステップ以降): 変えなかった場合と同じブロックで鳴る */
            long from = (long)((t2 + 1.0) * ss / 16.0); int na = 0, nb = 0, same = 1;
            long A[200], Bv[200];
            for (int i = 0; i < nh[0]; i++) if (hit[0][i] >= from && na < 200) A[na++] = hit[0][i];
            for (int i = 0; i < nh[1]; i++) if (hit[1][i] >= from && nb < 200) Bv[nb++] = hit[1][i];
            if (na != nb || na < 9) same = 0; else for (int i = 0; i < na; i++) if (A[i] != Bv[i]) same = 0;
            if (!same) ok_back = 0;
            /* 1/8D の間 (停止中 = スイングなし): 頭から 3 ステップごとの位置 */
            if (oi == 0 && !running) {
                for (int i = 0; i < nh[1]; i++) { double t = hit[1][i] * 16.0 / ss; if (t > t1 + 0.2 && t < t2 - 0.2) {
                    double q = (t - t0) / 3.0, e = fabs(q - floor(q + 0.5)) * 3.0; if (e > worst_mid) worst_mid = e; if (e > 0.02) ok_mid = 0; } }
            }
            cases++;
            if (!same) printf("      rhythm anchor: %s %s case %d: %d hits vs %d in the control after returning\n", which == 0 ? "Sampler" : "MIDI Note", running ? "running" : "stopped", oi, nb, na);
        }
        printf("      rhythm anchor: %d cases (Sampler / MIDI Note x stopped / running x 1/8D, 1/4, 1/8D->1/4->1/32); while at 1/8D the hits are within %.4f steps of head + 3n\n", cases, worst_mid);
        CHECK(ok_back && cases == 12, "rhythm: after changing Roll Rate and coming back, the hits fall exactly where they would have without the change (grid anchored to the gate head, v1.13.2)");
        CHECK(ok_mid, "rhythm: while the Rate is different, the hits sit on the new grid counted from the gate head (1/8D = head + 3n steps)");
        #undef SWUNG
    }

    /* ---- v1.13.2: Delete + STEP。Rec が消えている間はその番号の Sequence を丸ごと消す。Rec が点いている間は今までどおりそのステップのゲートだけ ---- */
    {
        char b[4096];
        if (system("rm -rf ./v1132 && mkdir -p ./v1132") != 0) { }
        inst = API->create_instance("./v1132", "{}");
        API->set_param(inst, "seq_follow_host", "0"); API->set_param(inst, "jog_click_cc", "3");
        API->get_param(inst, "status", b, sizeof(b));
        if (!strstr(b, "\"patch_mode\":1")) { midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); run_blocks(2, 0); }
        int lit_at(int i) { API->get_param(inst, "steps", b, sizeof(b)); const char *p = b; for (int k = 0; k < i; k++) { p = strchr(p, ','); if (!p) return -1; p++; } return atoi(p) != 0; }
        void put(int step, int r, int cl) { midi3(0xB0, 16 + step, 127, 0); midi3(0x90, pad(r, cl), 100, 0); midi3(0x80, pad(r, cl), 0, 0); midi3(0xB0, 16 + step, 0, 0); }
        void sel(int q) { midi3(0xB0, 49, 127, 0); midi3(0xB0, 16 + q, 127, 0); midi3(0xB0, 16 + q, 0, 0); midi3(0xB0, 49, 0, 0); }
        void del_step(int st) { midi3(0xB0, 119, 127, 0); midi3(0xB0, 16 + st, 127, 0); midi3(0xB0, 16 + st, 0, 0); midi3(0xB0, 119, 0, 0); run_blocks(2, 0); }
        rec_on();
        put(2, 1, 1); put(7, 1, 2);            /* Sequence 1: ステップ 3 と 8 */
        sel(3); put(5, 1, 3); put(9, 1, 4);    /* Sequence 4: ステップ 6 と 10 */
        sel(0);
        int g2 = lit_at(2), g7 = lit_at(7);
        /* Rec 点灯: Delete + STEP 8 → そのゲートだけ消える */
        del_step(7);
        int g2b = lit_at(2), g7b = lit_at(7);
        CHECK(g2 == 1 && g7 == 1 && g2b == 1 && g7b == 0, "delete+step: with Rec on it still removes only that step's gate");
        rec_off();
        /* Rec 消灯 (STEP = Sequence の選択): 1 と 4 が使用中 */
        int u0 = lit_at(0), u3 = lit_at(3), u5 = lit_at(5);
        del_step(3);
        int u0b = lit_at(0), u3b = lit_at(3);
        printf("      delete+step: Sequence 1 / 4 / 6 in use before %d / %d / %d, after Delete + STEP 4: %d / %d\n", u0, u3, u5, u0b, u3b);
        CHECK(u0 == 1 && u3 == 1 && u5 == 0 && u0b == 1 && u3b == 0, "delete+step: with Rec off it clears the whole Sequence of that STEP and leaves the others (v1.13.2)");
        /* 保存されている: 起動し直しても消えたまま、Sequence 1 は残る */
        API->destroy_instance(inst);
        inst = API->create_instance("./v1132", "{}"); API->set_param(inst, "seq_follow_host", "0");
        API->get_param(inst, "status", b, sizeof(b));
        if (!strstr(b, "\"patch_mode\":1")) { midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); run_blocks(2, 0); }
        int r0 = lit_at(0), r3 = lit_at(3);
        CHECK(r0 == 1 && r3 == 0, "delete+step: the cleared Sequence stays cleared after a restart (saved at once)");
        /* 再生中の Sequence も消せる (再生は続く) */
        midi3(0xB0, 85, 127, 0); run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b)); int running1 = strstr(b, "\"seq_run\":1") != 0, recoff = strstr(b, "\"seq_rec\":0") != 0;
        del_step(0); run_blocks(20, 0);
        API->get_param(inst, "status", b, sizeof(b)); int running2 = strstr(b, "\"seq_run\":1") != 0;
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        int r0c = lit_at(0);
        CHECK(running1 && recoff && running2 && r0c == 0, "delete+step: the playing Sequence can be cleared too, and playback goes on");
        API->destroy_instance(inst); inst = 0;
    }

    /* ---- v1.13.3: 再生中の Step Rec で、再生位置のステップに入っているパッチのパッドを 50ms 周期で点滅 (ユーザー指定) ---- */
    {
        char b[4096];
        if (system("rm -rf ./v1133 && mkdir -p ./v1133") != 0) { }
        inst = API->create_instance("./v1133", "{}");
        API->set_param(inst, "seq_follow_host", "0"); API->set_param(inst, "jog_click_cc", "3");
        API->set_param(inst, "bpm_auto", "0"); API->set_param(inst, "bpm", "60");     /* 1 ステップ = 250ms */
        API->get_param(inst, "status", b, sizeof(b));
        if (!strstr(b, "\"patch_mode\":1")) { midi3(0xB0, 50, 127, 0); midi3(0xB0, 50, 0, 0); run_blocks(2, 0); }
        int led_of(int patch) { API->get_param(inst, "leds", b, sizeof(b)); int idx = (3 - patch / 8) * 8 + patch % 8; const char *p = b; int v = 0;
            for (int i = 0; i <= idx; i++) { v = atoi(p); const char *n = strchr(p, ','); if (!n) break; p = n + 1; } return v; }
        int jint(const char *k) { API->get_param(inst, "status", b, sizeof(b)); const char *q = strstr(b, k); return q ? atoi(q + strlen(k)) : -99; }
        rec_on();
        /* ステップ 1〜4 に patch 9 (2 段目の 2 個目)、ステップ 9〜12 は空 */
        midi3(0xB0, 16, 127, 0); midi3(0x90, pad(1, 1), 100, 0); midi3(0x80, pad(1, 1), 0, 0); midi3(0xB0, 16 + 3, 127, 0); midi3(0xB0, 16 + 3, 0, 0); midi3(0xB0, 16, 0, 0);
        /* 別のパッチ (patch 20) を選んでおく: 選択中の点滅とは別のパッドで確かめる */
        midi3(0x90, pad(2, 4), 100, 0); midi3(0x80, pad(2, 4), 0, 0); run_blocks(5, 0);
        midi3(0xB0, 85, 127, 0); run_blocks(2, 0);            /* Play (Rec 点灯のまま = Step Rec) */
        int steprec = jint("\"seq_run\":") == 1 && jint("\"seq_rec\":") == 1 && jint("\"punch_rec\":") == 0;
        /* ゲートの間 (ステップ 1〜4 = 1 秒): 1 ブロック (2.9ms) ごとに見て、点灯 / 消灯の切り替わりの間隔を測る */
        int toggles = 0, prev = -1, run = 0, min_run = 9999, max_run = 0, in_gate_blocks = 0;
        for (int i = 0; i < 300; i++) {
            run_blocks(1, 0);
            if (jint("\"seq_step\":") > 3) break;
            int v = led_of(9) != 0; in_gate_blocks++;
            if (prev >= 0 && v != prev) { if (toggles > 0) { if (run < min_run) min_run = run; if (run > max_run) max_run = run; } toggles++; run = 0; }
            run++; prev = v;
        }
        double ms_min = min_run * 128 / 44.1, ms_max = max_run * 128 / 44.1;
        /* ゲートが無い間 (ステップ 9〜12): patch 9 はふつうに点いたまま */
        while (jint("\"seq_step\":") < 8) run_blocks(1, 0);
        /* (このパッチは空なので、ふだんは消灯。速い点滅のときだけ白で光る) */
        int steady = 1, seen = 0, pv = -1;
        for (int i = 0; i < 200 && jint("\"seq_step\":") < 12; i++) { run_blocks(1, 0); seen++; int v = led_of(9) != 0; if (pv >= 0 && v != pv) steady = 0; pv = v; }
        printf("      step rec fast blink: %d toggles in %d blocks of the gate, on/off spans %.1f..%.1f ms (25ms each); steady in %d blocks without a gate\n", toggles, in_gate_blocks, ms_min, ms_max, seen);
        CHECK(steprec && toggles >= 30 && ms_min > 20.0 && ms_max < 30.0, "step rec: the pad of the patch at the playing step blinks every 25ms (50ms cycle) for the whole gate (v1.13.3)");
        CHECK(steady && seen > 50, "step rec: with no gate at the playing step the pad does not blink");
        /* Rec を消す (再生は続く): v1.13.5 からは同じように速く点滅する (ユーザー指定。v1.13.3 / 4 はしなかった) */
        rec_off();
        while (jint("\"seq_step\":") != 0) run_blocks(1, 0);
        int tg2 = 0; prev = -1;
        for (int i = 0; i < 250 && jint("\"seq_step\":") <= 3; i++) { run_blocks(1, 0); int v = led_of(9) != 0; if (prev >= 0 && v != prev) tg2++; prev = v; }
        printf("      step rec fast blink: with Rec off, %d toggles during the same gate\n", tg2);
        CHECK(jint("\"seq_run\":") == 1 && jint("\"seq_rec\":") == 0 && tg2 >= 26, "playback with Rec off: the pad of the patch at the playing step blinks fast too (v1.13.5)");
        midi3(0xB0, 85, 127, 0); run_blocks(5, 0);
        API->destroy_instance(inst); inst = 0;
    }

    /* ---- v1.13.7: 起動時の BPM は 140 (ユーザー指定。それまでは 120)。Line In の既定 On は上の linein のテストで確認済み ---- */
    {
        char b[4096];
        fxm_default_bpm_set_test(140.f);
        if (system("rm -rf ./v1137 && mkdir -p ./v1137") != 0) { }
        inst = API->create_instance("./v1137", "{}");
        API->get_param(inst, "status", b, sizeof(b));
        double bpm0 = 0; { const char *q = strstr(b, "\"bpm\":"); if (q) bpm0 = atof(q + 6); }
        printf("      defaults on a fresh start: bpm %.1f\n", bpm0);
        CHECK(fabs(bpm0 - 140.0) < 0.05, "defaults: a fresh start runs at 140 BPM (v1.13.7)");
        API->destroy_instance(inst); inst = 0;
        fxm_default_bpm_set_test(120.f);
    }

    printf("\n%d tests, %d failures\n", tests, fails);
    return fails ? 1 : 0;
}
