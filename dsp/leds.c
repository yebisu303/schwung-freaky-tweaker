#include <string.h>
#include <stdio.h>
#include "leds.h"
#include "seq.h"

/* ゲート伸長部分の輝度倍率 (先頭に対する比) */
#define FXM_GATE_TAIL_DIM 0.15f

static inline float sfx_clamp01_led(float x) { return x < 0.f ? 0.f : (x > 1.f ? 1.f : x); }

/* 青→紫→赤の8段 (shared/constants.mjs の公式定数):
 * RoyalBlue, BlueViolet, Violet, ElectricViolet, HotMagenta, NeonPink, Rose, BrightRed */
/* 開始=PureBlue(125,#0000FF) → 終了=PureRed(127,#FF0000) をご指定どおり厳密に。
 * 中間6段は shared/constants.mjs のパレットから青紫→マゼンタ→赤で繋ぐ。
 *   18 BlueViolet / 19 Violet / 22 Purple / 21 HotMagenta / 26 LightMagenta / 1 BrightRed */
uint8_t fxm_led_palette[8] = { 125, 18, 19, 22, 21, 26, 1, 127 };

/* 中間パッド用の減光パレット。constants.mjs が各色に用意している dim パートナー
 * (Blue-Violet 18→99, Violet 19→101, Purple 22→107, Hot Magenta 21→105,
 *  Light Magenta 26→115, Bright Red 1→65)。
 * パレットは明るさの連続値ではなくインデックスなので、単純に値を半分にはできない。
 * index 0/7 (開始/終了) は減光しないのでダミー値を入れてある。 */
uint8_t fxm_led_palette_dim[8] = { 125, 99, 101, 107, 105, 115, 65, 127 };
uint8_t fxm_led_off = 0;      /* Black */
uint8_t fxm_led_white = 120;      /* White */
uint8_t fxm_led_white_dim = 118;  /* LightGrey */

void fxm_leds_init(fxm_leds_t *l, const host_api_v1_t *host) {
    memset(l, 0, sizeof(*l));
    l->host = host;
    l->blink_pad = -1;
    l->fast_pad = -1;
    memset(l->desired, fxm_led_off, sizeof(l->desired));
}

int fxm_note_to_rowcol(int note, int *row, int *col) {
    if (note < FXM_PAD_BASE || note >= FXM_PAD_BASE + FXM_N_PADS) return 0;
    int idx = note - FXM_PAD_BASE;
    *row = 3 - (idx / 8);
    *col = idx % 8;
    return 1;
}

/* 範囲[sp,ep]内での col のグラデーション位置 (0..7)。範囲外なら -1。 */
int fxm_gradient_index(int sp, int ep, int col) {
    if (sp < 0 || ep <= sp || col < sp || col > ep) return -1;
    if (col == sp) return 0;
    if (col == ep) return 7;
    float t = (float)(col - sp) / (float)(ep - sp);
    int pi = 1 + (int)(t * 5.99f);
    if (pi < 1) pi = 1;
    if (pi > 6) pi = 6;
    return pi;
}

static void set_desired(fxm_leds_t *l, int row, int col, uint8_t color) {
    int idx = fxm_pad_index(row, col);
    if (idx >= 0 && idx < FXM_N_PADS) l->desired[idx] = color;
}

/* カーソル1点の色を求める。weight 0..1 を4段階に量子化し、
 * 対象色のRGBを段階的に暗くしてパレット最近傍へ写す。 */
uint8_t fxm_cursor_color(int sp, int ep, int col, float weight) {
    /* 明るさを 8 段階で表す (v1.4.6。以前は 4 段階だった)。
     * RGB を一律に掛けて最近傍を取る方式だと、暗部のパレットが粗いために
     * 段階が潰れる。fxm_shade_ramp で「実在する色」から拾う。 */
    int lv = (int)(sfx_clamp01_led(weight) * 7.999f);   /* 0..7 */
    if (lv <= 0) return fxm_led_off;

    int pi = fxm_gradient_index(sp, ep, col);
    const uint8_t *rgb;
    if (pi >= 0) rgb = fxm_palette_rgb[fxm_led_palette[pi]];   /* 範囲内: その位置の色 */
    else         rgb = fxm_palette_rgb[fxm_led_white];         /* 範囲外: 白 */

    /* 同じ色の階調は何度も要求されるので覚えておく
     * (1 回 2us 程度だが、カーソルは毎フレーム 2 列ぶん呼ばれる) */
    static uint8_t c_r, c_g, c_b, c_valid;
    static uint8_t ramp[8];
    if (!c_valid || rgb[0] != c_r || rgb[1] != c_g || rgb[2] != c_b) {
        fxm_shade_ramp(rgb[0], rgb[1], rgb[2], 0, ramp, 8);   /* 暗い→その色 */
        c_r = rgb[0]; c_g = rgb[1]; c_b = rgb[2]; c_valid = 1;
    }
    return ramp[lv];
}

void fxm_leds_render(fxm_leds_t *l, const fxm_patch_t *patch,
                     int edit_row, int edit_endpoint,
                     float amount_cursor, float cursor_level) {
    l->blink_pad = -1;
    for (int r = 0; r < FXM_N_ROWS; r++) {
        const fxm_row_t *row = &patch->rows[r];
        int sp = row->start_pos, ep = row->end_pos;
        for (int c = 0; c < 8; c++) {
            uint8_t color = fxm_led_off;
            int pi = fxm_gradient_index(sp, ep, c);
            if (pi == 0 || pi == 7) color = fxm_led_palette[pi];     /* 開始/終了 */
            else if (pi > 0) color = fxm_led_palette_dim[pi];        /* 中間は減光 */
            set_desired(l, r, c, color);
        }
        /* --- FX Amount カーソル ---
         * ノブ位置を列に写し、隣接する2列に明るさを配分することで滑らかに動かす。
         * パレットはindex指定で輝度の連続値を持たないため、目的のRGBを
         * 明るさ倍率でスケールし、最も近いパレット色を選ぶ方式にしている
         * (fxm_rgb_to_palette)。これで白でもグラデーション色でも同じ扱いができる。
         *   範囲内 … その位置のグラデーション色
         *   範囲外 … 白 */
        if (cursor_level > 0.f) {
            float x = sfx_clamp01_led(amount_cursor) * 7.0f;
            int c0 = (int)x;
            if (c0 < 0) c0 = 0;
            if (c0 > 7) c0 = 7;
            int c1 = (c0 < 7) ? c0 + 1 : 7;
            float frac = x - (float)c0;

            /* 2列への配分。cursor_level はノブを離した後のフェードアウト。 */
            float w0 = (1.f - frac) * cursor_level;
            float w1 = frac * cursor_level;
            int cols[2] = { c0, c1 };
            float ws[2] = { w0, w1 };
            for (int k = 0; k < 2; k++) {
                if (k == 1 && c1 == c0) break;
                uint8_t col = fxm_cursor_color(sp, ep, cols[k], ws[k]);
                if (col != fxm_led_off) set_desired(l, r, cols[k], col);
            }
        }

        if (r == edit_row && edit_endpoint >= 0 && sp >= 0 && ep > sp) {
            int c = (edit_endpoint == 0) ? sp : ep;
            l->blink_pad = fxm_pad_index(r, c);
            l->blink_color = (edit_endpoint == 0) ? fxm_led_palette[0] : fxm_led_palette[7];
        }
    }
}

void fxm_leds_render_keys(fxm_leds_t *l, const uint8_t colors[FXM_N_PADS]) {
    l->blink_pad = -1;
    for (int i = 0; i < FXM_N_PADS; i++) l->desired[fxm_pad_index(i / 8, i % 8)] = colors[i];
}

void fxm_leds_render_patchmap(fxm_leds_t *l, const fxm_patch_t *patches,
                              int n_patches, int cur_patch, int active) {
    l->blink_pad = -1;
    for (int i = 0; i < FXM_N_PADS; i++) {
        uint8_t color = fxm_led_off;
        /* パッド配置は画面と同じ「上段左から」順にパッチ0..31を割り当てる */
        int row = i / 8, col = i % 8;
        int idx = fxm_pad_index(row, col);
        if (i < n_patches && patches[i].modified)
            color = fxm_rgb_to_palette(patches[i].col_r, patches[i].col_g, patches[i].col_b);
        l->desired[idx] = color;
        if (i == cur_patch) {
            l->blink_pad = idx;
            /* 未変更パッチでも選択中は見えるように白を使う */
            l->blink_color = patches[i].modified ? color : fxm_led_white;
            /* ON のときは従来どおり「点灯 ⇄ 消灯」の点滅。
             * OFF (選択されているだけ) のときは「100% ⇄ 50%」の揺らぎにして、
             * 走行中でも 2 つの状態を見分けられるようにする (v1.4.5)。 */
            if (active) {
                l->blink_n = 0;        /* ON: 従来どおり 点灯 ⇄ 消灯 */
            } else {
                /* 選択のみ: 「元の色 ⇄ 白」を 8 段階で揺らす。
                 * 暗くする方向はパレットが粗くて段階が潰れるので、
                 * 白へ寄せる方向にしている (v1.4.6)。 */
                uint8_t r8 = patches[i].modified ? patches[i].col_r : 255;
                uint8_t g8 = patches[i].modified ? patches[i].col_g : 255;
                uint8_t b8 = patches[i].modified ? patches[i].col_b : 255;
                if (!patches[i].modified) { r8 = 120; g8 = 120; b8 = 120; }
                fxm_shade_ramp(r8, g8, b8, 1, l->blink_ramp, 8);
                l->blink_n = 8;
            }
        }
    }
}

static void send_pad(fxm_leds_t *l, int idx, uint8_t color) {
    if (!l->host || !l->host->midi_send_internal) return;
    /* USB-MIDI: [0x09, NoteOn, note, color] — shared/input_filter.mjs の
     * setLED() と同一形式 (確認済み) */
    uint8_t pkt[4] = { 0x09, 0x90, (uint8_t)(FXM_PAD_BASE + idx), color };
    l->host->midi_send_internal(pkt, 4);
    l->sent[idx] = color;
    l->sent_valid[idx] = 1;
}

void fxm_leds_tick(fxm_leds_t *l, int frames, int sample_rate) {
    l->frame_count += (uint32_t)frames;
    for (int i = 0; i < FXM_N_PADS; i++) l->out[i] = l->desired[i];
    /* 点滅: 約4Hz */
    if (l->blink_pad >= 0) {
        uint32_t period = (uint32_t)(sample_rate / 4);
        if (period < 2) period = 2;
        if (l->blink_n > 1) {
            /* 揺らぎは点滅の 4 倍の長さでゆっくり動かす (v1.4.8。1 周期 1 秒)。
             * 8 段階あるので、点滅と同じ速さだと 1 段階が短すぎて
             * 階調が見えないまま通り過ぎてしまう。 */
            period *= 4;
            /* 8 段階の揺らぎ。1 周期を「明→暗→明」と往復させる
             * (階段に見えないよう、折り返しで同じ値を繰り返さない)。 */
            uint32_t half = period / 2; if (half < 1) half = 1;
            uint32_t ph = l->frame_count % period;
            int steps = l->blink_n;
            int i = (ph < half)
                  ? (int)(ph * steps / half)
                  : (int)((period - ph) * steps / half);
            if (i < 0) i = 0;
            if (i >= steps) i = steps - 1;
            l->out[l->blink_pad] = l->blink_ramp[i];
        } else {
            int on = ((l->frame_count / (period / 2)) & 1) == 0;
            l->out[l->blink_pad] = on ? l->blink_color : fxm_led_off;
        }
    }
    /* 速い点滅 (v1.13.3): 25ms ごとに点灯 / 消灯 = 1 周 50ms。ふつうの点滅と同じパッドなら、こちらを優先 */
    if (l->fast_pad >= 0 && l->fast_pad < FXM_N_PADS) {
        uint32_t half = (uint32_t)(0.025f * (float)sample_rate);
        if (half < 1) half = 1;
        l->out[l->fast_pad] = (((l->frame_count / half) & 1) == 0) ? l->fast_color : fxm_led_off;
    }
}

void fxm_leds_set_fast(fxm_leds_t *l, const fxm_patch_t *patches, int n_patches, int patch) {
    if (patch < 0 || patch >= n_patches || patch >= FXM_N_PADS) { l->fast_pad = -1; return; }
    l->fast_pad = fxm_pad_index(patch / 8, patch % 8);
    /* 未変更のパッチでも見えるよう白を使う (Audition と同じ) */
    l->fast_color = patches[patch].modified ? fxm_rgb_to_palette(patches[patch].col_r, patches[patch].col_g, patches[patch].col_b) : fxm_led_white;
}

/* Audition 中のパッチマップ。
 * シーケンスに置かれているパッチは 50ms 間隔で速く点滅させ、
 * 「今このシーケンスに何が入っているか」を一目で示す。
 * それ以外のパッチは通常どおりの色で点灯する。 */
void fxm_leds_render_patchmap_audition(fxm_leds_t *l, const fxm_patch_t *patches,
                                       int n_patches, const void *pattern, int sr,
                                       int play_step) {
    const seq_pattern_t *p = (const seq_pattern_t *)pattern;
    l->blink_pad = -1;
    /* 25ms ごとに on/off が入れ替わる (=1周50ms)。
     * ステップが素早く切り替わる場面でも点滅と分かるようにするため、
     * 通常の点滅(約250ms)よりかなり速くしている。 */
    int half = (int)(0.025f * (float)sr);
    if (half < 1) half = 1;
    (void)half;   /* v1.13.3 までは描き直しのときにだけ点灯 / 消灯を決めていたので、実際の周期はステップの進みに左右されていた */

    /* 点滅させるのは「今の走行位置で鳴っているパッチ」だけ。
     * シーケンス全体を点滅させると、どこを再生中か分からない。 */
    int active = p ? seq_patch_at(p, play_step) : -1;
    for (int i = 0; i < FXM_N_PADS; i++) {
        uint8_t color = fxm_led_off;
        int row = i / 8, col = i % 8;
        int idx = fxm_pad_index(row, col);
        if (i < n_patches && patches[i].modified)
            color = fxm_rgb_to_palette(patches[i].col_r, patches[i].col_g, patches[i].col_b);
        if (i < n_patches && i == active) {
            /* 走行位置のパッチ: 速い点滅。未変更でも見えるよう白を使う */
            uint8_t c = patches[i].modified ? color : fxm_led_white;
            color = c;      /* v1.13.4: 点灯 / 消灯は fxm_leds_tick が 25ms ごとに決める (fxm_leds_set_fast)。ここでは色だけ */
        }
        l->desired[idx] = color;
    }
}

/* ステップLEDを組み立てる。
 *   通常時   : 仕込み済み = そのパッチの色 / 伸長部分 = 減光 / 再生位置 = 白
 *   Shift中  : シーケンス選択 (使用中 = 点灯、現在のもの = 明るい白)
 * 色はパッチから毎回引くので、パッチの色を変えるとステップの色も追従する。 */
void fxm_leds_render_steps(fxm_leds_t *l, const fxm_patch_t *patches,
                           const void *pattern, int play_step, int running,
                           int seq_select_mode, const void *store, int cur_seq,
                           int blink_patch) {
    const seq_pattern_t *p = (const seq_pattern_t *)pattern;

    if (seq_select_mode) {
        const seq_store_t *st = (const seq_store_t *)store;
        /* パターン未作成 = 消灯 / 作成済み = 点灯 / 再生中 = 点滅 (約4Hz)。
         * 停止中は「選択中」でも点滅させず、点灯で作成済みを示すだけにする。 */
        int on = ((l->frame_count / 5000) & 1) == 0;
        for (int i = 0; i < FXM_N_STEPS; i++) {
            uint8_t c = fxm_led_off;
            int used = st && seq_pattern_used(&st->pat[i]);
            if (used) c = fxm_led_white_dim;
            if (i == cur_seq) {
                if (running) c = on ? fxm_led_white : fxm_led_off;
                else if (used) c = fxm_led_white;
            }
            l->step_out[i] = c;
        }
        return;
    }

    for (int i = 0; i < FXM_N_STEPS; i++) {
        uint8_t c = fxm_led_off;
        int pt = p ? seq_patch_at(p, i) : -1;
        if (pt >= 0) {
            const fxm_patch_t *pp = &patches[pt];
            uint8_t base = fxm_rgb_to_palette(pp->col_r, pp->col_g, pp->col_b);
            /* ゲートの先頭は明るく、伸長部分は減光して区別する */
            int head = (p->steps[i].patch >= 0);
            if (head) {
                c = base;
            } else {
                /* 伸長部分は先頭とはっきり区別できるところまで落とす。
                 * 0.35 だと先頭と見分けがつきにくかった。 */
                c = fxm_rgb_to_palette((uint8_t)(pp->col_r * FXM_GATE_TAIL_DIM),
                                       (uint8_t)(pp->col_g * FXM_GATE_TAIL_DIM),
                                       (uint8_t)(pp->col_b * FXM_GATE_TAIL_DIM));
            }
        }
        /* 編集対象に選んでいるパッチが置かれたステップは点滅させる
         * (パッド側の点滅と揃えて、どこに配置されているか分かるようにする) */
        if (blink_patch >= 0 && pt == blink_patch) {
            int on = ((l->frame_count / 5000) & 1) == 0;
            if (!on) c = fxm_led_off;
        }
        if (running && i == play_step) c = fxm_led_white;   /* 再生位置を上書き */
        l->step_out[i] = c;
    }
}

int fxm_step_serialize(const fxm_leds_t *l, char *buf, int buflen) {
    int off = 0;
    for (int i = 0; i < FXM_N_STEPS; i++)
        off += snprintf(buf + off, (size_t)(buflen - off), "%s%d",
                        i ? "," : "", (int)l->step_out[i]);
    return off;
}

/* ui.js 向け: 32パッドの色を "c0,c1,...,c31" 形式で書き出す */
int fxm_leds_serialize(const fxm_leds_t *l, char *buf, int buflen) {
    int off = 0;
    for (int i = 0; i < FXM_N_PADS; i++)
        off += snprintf(buf + off, (size_t)(buflen - off), "%s%d",
                        i ? "," : "", (int)l->out[i]);
    return off;
}

void fxm_leds_clear_all(fxm_leds_t *l) {
    memset(l->desired, fxm_led_off, sizeof(l->desired));
    memset(l->out, fxm_led_off, sizeof(l->out));
    l->blink_pad = -1;
    for (int i = 0; i < FXM_N_PADS; i++) send_pad(l, i, fxm_led_off);
}
