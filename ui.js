/*
 * ui.js — Freaky Tweaker (overtake) のディスプレイUI + MIDIブリッジ
 *
 * 役割分担 (schwung_shim.c の配送仕様に基づく):
 *   - パッド(ノート d1>=10) はshimがDSPのon_midiへ直接届ける → JSは転送しない
 *   - CC類(ノブ/トラック/Shift/ジョグ)とノブタッチ(note<10)はJSにしか
 *     届かないため、ここでバッチして set_param("midi", "s,d1,d2;...") で
 *     DSPへ転送する (1フラッシュ最大~24イベント / 値255byte未満)
 *   - 表示: DSPのstatus JSONをポーリングして128x64に描画
 *
 * 終了はホスト標準の Shift+Volタッチ+ジョグ押込み。
 */
import {
    MovePlay,
    MoveRec,
    MoveMute,
    MoveLoop,
    MoveMenu,        /* CC 50 = Session&Note ボタン。constants.mjs での名前は MoveMenu */
    PureRed,
    MoveMainButton,
    MoveShift,
    MoveRow1,
    WhiteLedOff,
    WhiteLedDim,
    WhiteLedBright,
} from '/data/UserData/schwung/shared/constants.mjs';
import { setLED, setButtonLED } from '/data/UserData/schwung/shared/input_filter.mjs';


const FX_LIST_POLL_MS = 20;   /* status と View のデータを読む間隔。v1.12.0 で 80 → 20ms (ユーザーが実機で 80 / 40 / 20 を比べて決定、2026-12-11) */

/* FX Amount のフルレンジ分割数。値を大きくするほど、端から端まで回すのに
 * 必要な回転量が増える(=解像度が上がる)。回転速度による加速は別途掛かる。
 * 内部値は float なので実質連続。外部MIDI CCは仕様上つねに128段階。 */
const AMOUNT_STEPS = 1016;  /* 127 = v0.7相当 / 254 / 508 / 1016 と半分ずつ遅くなる */
const PARAM_STEPS = 200;    /* 100 = v0.7相当 */

/* Shadow UI は overtake 起動直後に数ティックかけて全LEDをクリアする
 * (shadow_ui.js の candidates に CC40-43 / 49 / パッドが含まれる)。
 * こちらが起動時に送った点灯がそれで消されるため、一定間隔で強制再送する。 */
const LED_REFRESH_MS = 3000;

/* ---- Line In について ----
 * 外部入力は、Move の Sampling 画面でモニターを On にすれば Move 本体の音として最終ミックスに入り、そのまま FX がかかる。
 * モニターを使わない場合は System Settings の Line In (v1.9.31。既定は v1.11.0 から On) が On だと DSP が入力メールボックスを足す
 * (両方 On だと同じ音が 2 回入る。v1.9.28〜30 は合流処理ごと削除していた)。ケーブル検出は下の pollLineIn()。 */
/* ---- MIDI モニタ (ボタンのCC番号を調べる用) ----
 * true にすると、デフォルト画面のフッタに直近に受信したCC/ノートを表示する。
 * constants.mjs に定義が無いボタン(Session & Note切替など)の番号を特定できる。
 * ui.js はコンパイル不要なので、デバイス上で書き換えてすぐ試せる。 */
/* ---- スプラッシュ ----
 * 起動直後に img/splash.png を SPLASH_MS 表示してからデフォルト画面へ移る。
 * 画像はモジュールディレクトリ直下に置く。
 * draw_image が使えない/画像が無い環境では自動的に飛ばす。 */
const SPLASH_MS = 2000;
/* module.json の version と揃えること (JS から module.json は読めないため) */
const MODULE_VERSION = "1.14.0";
const SPLASH_PATH = "/data/UserData/schwung/modules/overtake/freakytweaker/img/splash.png";
let splashUntil = 0;
let splashDead = false;

function drawSplash() {
    /* 白(明るい方)を点灯させる = 文字が光る。threshold=128, invert=0 */
    try {
        if (typeof draw_image !== "function") { splashDead = true; return false; }
        const ok = draw_image(SPLASH_PATH, 0, 0, 128, 0);
        if (!ok) { splashDead = true; return false; }
        /* 画像の上 (左下) にバージョンを重ねる。
         * size 0 は実機で何も描画されなかったので 1 (最小サイズ) を使う。 */
        print(2, 57, "v" + MODULE_VERSION, 1);
        return true;
    } catch (e) {
        splashDead = true;
        return false;
    }
}

const SHOW_MIDI_DEBUG = false;

/* ---- 同期の実測表示 ----
 * true にすると、デフォルト画面のフッタにシーケンサの同期状態を出す。
 *   e   … 自走位置とホスト拍位置の誤差 (16分単位。+ならホストが先行)
 *   mx  … 直近の最大誤差
 *   fps … 1秒あたりの process_block 呼び出し回数 (本来は約344)
 * ノブを動かしたときに mx が増えるなら歩進が負けている。
 * fps が落ちるならオーディオ処理自体が間に合っていない。 */
const SHOW_SYNC_DEBUG = false;
let syncDiag = null;
let syncPrev = 0;
let syncFps = 0;
let lastMidiSeen = "-";

/* ---- シーケンサのトランスポート追従 ----
 * FXモードでは realtime メッセージ(0xF8/0xFA)がDSPへ配送されない
 * (shimは overtake_dsp_gen にしか渡さない)。そのため
 * host->get_beat_position() でホストのトランスポートに追従する。
 * これにより外部MIDI Startでも走行が始まる。
 * false にすると Play ボタン専用の自走モードになる。 */
const SEQ_FOLLOW_HOST = true;

/* ホスト拍位置への引き込みの強さ。0 = 完全自走(BPMのみ使用)。
 * ホスト側の拍位置が操作で揺れる環境では 0 にすると影響を受けなくなる。
 * ただしその場合、長時間走らせるとマスターと少しずつ位相がずれていく。 */
const SEQ_LOCK = 0.02;

/* ---- MIDIクロック送信 (Freaky Tweaker をマスターにする) ----
 * true にすると 24ppqn の MIDI Clock と Start/Stop を外部へ送出する。
 * 外部機器をスレーブにできるので、ホストの拍位置に追従する必要がなくなる。
 * 有効にすると SEQ_FOLLOW_HOST は自動的に無効化される
 * (自分が基準なので、追従すると基準が二重になる)。
 * テンポは内部BPM。ジョグで変更、Shift+ジョグでSwing、ジョグ連打でタップテンポ。 */
const SEQ_CLOCK_OUT = true;

/* ---- Line In のケーブル検出 (v1.9.31) ----
 * 合流させるかどうかは System Settings の Line In (既定 On) が決める。ここはケーブル接続の検出だけで、
 * 未接続時は audio_in が内蔵マイクになるため DSP 側で混ぜない (スピーカーとのフィードバック防止)。 */
const LINE_IN_POLL_MS = 1000;
let lineInLast = -1;
let lineInNextPoll = 0;

function pollLineIn() {
    const now = Date.now();
    if (now < lineInNextPoll) return;
    lineInNextPoll = now + LINE_IN_POLL_MS;
    let ok = 0;
    if (typeof host_line_in_connected === "function") {
        try { ok = host_line_in_connected() ? 1 : 0; } catch (e) { ok = 0; }
    }
    if (ok === lineInLast) return;
    lineInLast = ok;
    try { host_module_set_param("line_in_ok", String(ok)); } catch (e) {}
}

/* ---- トラックボタンLED ----
 * 動作実績のある実装 (madeinspace/move-juno-controller) に合わせ、
 * CC に「白色LEDの明るさ」を書く方式を既定にする:
 *
 *     setButtonLED(40..43, WhiteLedBright | WhiteLedDim | 0)
 *
 * constants.mjs の WhiteLedBright=0x7C(124) / WhiteLedDim=0x10(16) を使う。
 * v0.9〜v0.13で 126 / 120 / 1 や RGB sysex を試して点かなかったのは、
 * これらの専用定数を使っていなかったため。
 *
 * 参考: Move実機は CC(=122) の直後に RGB sysex も送っており、色を付けること自体は
 * 可能(TRACK_LED_MODE=1)。ただし sysex は 80バイトしかない MIDI_OUT を直接消費し、
 * CC/NoteのLEDキューを圧迫するため、既定では送らない。 */
const TRACK_LED_MODE = 0;   /* 0 = CC のみ(推奨) / 1 = CC + RGB sysex / 2 = 無効 */

/* ---- CC LED 切り分けテスト ----
 * true にすると、起動中つねに以下を点灯させる:
 *   ステップボタン CC16-23 → 明 / CC24-31 → 暗
 *   トラックボタン CC40-43 → 明
 * 目的: 「CC LEDが1つでも点くか」を確かめる。
 *   ステップは点くのにトラックだけ点かない → トラックボタン固有の問題
 *   どのCC LEDも点かない                  → このモジュールのCC送出経路の問題
 *   両方点く                              → 通常ロジック側の条件判定の問題
 * 切り分けが済んだら false に戻すこと。 */
const LED_CC_TEST = false;

/* トラックボタンは RGB LED で、CC値は「パレット番号」として扱われる。
 * WhiteLedBright(124) はパレットでは rgb(20,20,20) のほぼ黒で、
 * 点灯しているのに暗く見えていた。パレットで最も明るい白は 120 (255,255,255)。 */
const TRACK_LED_ON  = 120;              /* パレット 120 = 純白 */
const TRACK_LED_OFF = WhiteLedOff;      /* ミュート時は消灯 */

/* TRACK_LED_MODE=1 のときの色 (Move純正のトラックカラー。実機キャプチャより) */
const TRACK_LIT_RGB = [
    [53, 99, 252],    /* row0 (最上段, CC43) 青 */
    [255, 43, 212],   /* row1 (CC42) マゼンタ */
    [201, 59, 0],     /* row2 (CC41) 橙 */
    [250, 220, 58],   /* row3 (最下段, CC40) 黄 */
];
const TRACK_RGB_14BIT = false;   /* 実機は8bit分割 (キャプチャで確定) */

/* true にすると、メイン画面のフッタに送出中のトラックLED色を表示する。
 * 色を変えて試すときの確認用。 */
const SHOW_LED_DEBUG = false;

let status = null;
let statusRaw = "";
let lastPoll = 0;
let needsRedraw = true;
let fxNames = null;
let diag = { ping: "?", rawType: "?", rawLen: -1, err: "" };

/* ---- パッドLED ----
 * overtakeでは host->midi_send_internal がハードウェアLEDに届かない
 * (shimは chain slots へ配送するだけ)。DSPは色を計算して保持し、
 * 実際の点灯は JS の setLED (= move_midi_internal_send) が行う。
 * パッドノートは 68..99 が左下→右上 (constants.mjs MovePad1=68)。 */
const PAD_BASE = 68;
/* ステップボタン (CC16-31)。LEDはパッドと同じパレット指定で光る。 */
const STEP_CC_BASE = 16;
/* テンポ LED = Step6 の下の LED (CC 21 = MoveStep6UI)。
 * Step LED (Note) とは別系統の CC なので衝突しない。 */
const BEAT_LED_CC = 21;
let lastBeatN = -1;
let beatLedOffAt = 0;
const stepLedSent = new Array(16).fill(-1);
const ledSent = new Array(32).fill(-1);
let lastLedRefresh = 0;

/* キャッシュを無効化して次回のポーリングで全LEDを送り直す */
function invalidateLedCache() {
    for (let i = 0; i < 32; i++) ledSent[i] = -1;
    for (let i = 0; i < 16; i++) stepLedSent[i] = -1;
    for (let r = 0; r < 4; r++) trackLedSent[r] = -1;
    for (let i = 0; i < 8; i++) knobLedSent[i] = -1;
    shiftLedState = -1;
    playLedSent = -1;
    recLedState = -1;
}

function pollSync() {
    if (!SHOW_SYNC_DEBUG) return;
    try {
        const raw = host_module_get_param("syncdiag");
        if (!raw) return;
        const d = JSON.parse(raw);
        const now = Date.now();
        const dt = (now - syncPrev) / 1000;
        if (syncPrev && dt > 0) syncFps = d.blocks / dt;
        syncPrev = now;
        syncDiag = d;
        needsRedraw = true;
    } catch (e) { /* 無視 */ }
}

function pollSteps() {
    let raw;
    try { raw = host_module_get_param("steps"); } catch (e) { return; }
    if (!raw) return;
    const parts = raw.split(",");
    if (parts.length < 16) return;
    for (let i = 0; i < 16; i++) {
        const c = parseInt(parts[i], 10);
        if (!(c >= 0)) continue;
        if (stepLedSent[i] === c) continue;
        stepLedSent[i] = c;
        setLED(STEP_CC_BASE + i, c, true);
    }
}

function pollLeds() {
    const now = Date.now();
    if (now - lastLedRefresh > LED_REFRESH_MS) {
        lastLedRefresh = now;
        invalidateLedCache();
    }
    let raw;
    try { raw = host_module_get_param("leds"); } catch (e) { return; }
    if (!raw) return;
    const parts = raw.split(",");
    if (parts.length < 32) return;
    /* パッドはノートLEDなのでシム側のレート制限キューを通るが、
     * 一斉更新で MIDI_OUT を占有するとトラックLEDのsysexを押し出すため、
     * 1ティックあたりの本数を控えめにする。 */
    /* 走行中 & Rec=OFF で入力済みの STEP を押しっぱなしにしている間、
     * そのステップに入っているパッチのパッドを点滅させる (中身の確認用)。
     * step_peek はパッチ番号 (0..31)、-1 = 無し。 */
    const peek = (status && status.step_peek >= 0) ? status.step_peek : -1;
    const peekOn = peek >= 0 && ((Date.now() / 250) & 1) === 0;
    /* 点滅させている間は毎ティック描き直す */
    if (peek >= 0) { ledSent[peek] = -1; needsRedraw = true; }

    let sent = 0;
    for (let i = 0; i < 32 && sent < 8; i++) {
        let c = parseInt(parts[i], 10);
        if (!(c >= 0)) continue;
        if (i === peek && !peekOn) c = 0;      /* 点滅の消灯側 */
        if (ledSent[i] === c) continue;
        ledSent[i] = c;
        setLED(PAD_BASE + i, c, true);
        sent++;
    }
}

/* トラックボタンLED: 通常点灯 / ミュート中は消灯。
 * constants.mjs: MoveRow1=43(最上段) .. MoveRow4=40(最下段) なので
 * 画面表示の row0..3 に対して cc = MoveRow1 - row。 */
const trackLedSent = [-1, -1, -1, -1];
/* Move の RGB LED (パッド / トラックボタン / ノブリング) は、パレット番号の
 * CC/Note ではなく Ableton の LED sysex で色が決まる。schwung のシム内
 * (host/shadow_led_queue.c) が解析しているフォーマットは以下:
 *
 *   F0 00 21 1D 01 01 3B 10 <idx> <r_lo> <r_hi> <g_lo> <g_hi> <b_lo> <b_hi> F7
 *
 * - subcmd 0x10 = RGB指定 (0x00 はパレット/モード指定)
 * - <idx> は対象コントロールの CC番号 (ボタン/ノブ) または ノート番号 (パッド)
 * - 各色は 14bit を 7bit x2 に分割 (lo = 下位7bit, hi = 上位7bit)
 * - 全16バイト = USB-MIDI 6パケット
 *
 * トラックボタンが CC の setButtonLED で光らなかったのはこれが理由。
 * move_midi_internal_send は 4バイト単位のUSB-MIDIパケット列を受け取るので、
 * sysex を CIN 0x04(継続) / 0x05-0x07(終端) に分割して送る。 */
function sendLedSysexBody(body) {
    const pkts = [];
    for (let i = 0; i < body.length; i += 3) {
        const rem = body.length - i;
        if (rem >= 3) {
            const last = (rem === 3);
            pkts.push([last ? 0x07 : 0x04, body[i], body[i + 1], body[i + 2]]);
        } else if (rem === 2) {
            pkts.push([0x06, body[i], body[i + 1], 0]);
        } else {
            pkts.push([0x05, body[i], 0, 0]);
        }
    }
    for (const p of pkts) move_midi_internal_send(p);
}

function sendRgbLedSysex(idx, r, g, b) {
    const to14 = (v) => {
        let x = Math.max(0, Math.min(255, v | 0));
        if (TRACK_RGB_14BIT) x <<= 6;                     /* 0..255 → 0..16320 */
        return [x & 0x7F, (x >> 7) & 0x7F];
    };
    const rr = to14(r), gg = to14(g), bb = to14(b);
    /* 16バイト = 3バイト x 5 + 1バイト → CIN 0x04 x5 + 0x05(1バイト終端) = 6パケット */
    sendLedSysexBody([
        0xF0, 0x00, 0x21, 0x1D, 0x01, 0x01, 0x3B, 0x10,
        idx & 0x7F,
        rr[0], rr[1], gg[0], gg[1], bb[0], bb[1],
        0xF7,
    ]);
}

/* 【重要】sysexは host_queue_led() のレート制限キューを通らず、
 * shadow_inject_ui_midi_out() が 80バイト(20スロット)しかない MIDI_OUT 領域へ
 * 直接書き込む。しかも埋まると break して途中で切り捨てる。
 * RGB LED 1個 = 6パケット = 24バイトなので、4個まとめて送ると 96バイトとなり
 * 確実に溢れる。切れたsysexはハードウェアのパーサを壊すため、
 * 1ティックにつき1コマンドまでに制限する。 */
const SYSEX_CMDS_PER_TICK = 1;
let trackLedQueue = [];

function flushTrackLedQueue() {
    let n = 0;
    while (trackLedQueue.length > 0 && n < SYSEX_CMDS_PER_TICK) {
        const job = trackLedQueue.shift();
        sendRgbLedSysex(job[0], job[1], job[2], job[3]);
        n++;
    }
}

function ccLedSelfTest() {
    for (let cc = 16; cc <= 31; cc++) {
        setButtonLED(cc, cc < 24 ? WhiteLedBright : WhiteLedDim, true);
    }
    for (let cc = 40; cc <= 43; cc++) setButtonLED(cc, WhiteLedBright, true);
}

function updateTrackLeds(mutes) {
    if (LED_CC_TEST) { ccLedSelfTest(); return; }
    if (TRACK_LED_MODE === 2) return;
    for (let r = 0; r < 4; r++) {
        const muted = !!(mutes && mutes[r]);
        const key = muted ? 0 : 1;
        if (trackLedSent[r] === key) continue;
        trackLedSent[r] = key;

        const idx = MoveRow1 - r;
        setButtonLED(idx, muted ? TRACK_LED_OFF : TRACK_LED_ON, true);

        if (TRACK_LED_MODE === 1) {
            const rgb = TRACK_LIT_RGB[r] || [255, 255, 255];
            const c = muted ? [0, 0, 0] : rgb;
            trackLedQueue = trackLedQueue.filter((j) => j[0] !== idx);
            trackLedQueue.push([idx, c[0], c[1], c[2], "rgb"]);
        }
    }
    flushTrackLedQueue();
}

/* ---- エンコーダ(ノブ)LED ----
 * ノブリングは CC 71-78。**RGB の LED で、送る値は Move の 128 色パレットの番号**
 * (Schwung 本体の shared/param_pages/knob_leds.mjs)。v1.9.41 までは白の明るさ (8〜124) のつもりで送っていたので、
 * 値によってパレットの別の色になり「色がランダムに見える」状態だった (ユーザー報告、v1.9.42 で修正)。
 *   パラメータ (Morph / Common Edit) … Schwung 本体と同じ白の 5 段 (暗い灰 → 白)。パラメータの無いノブは消灯
 *   FX Amount のノブ (v1.9.42 ノブアサイン) … 0% 青 → 50% 紫 → 100% 赤 の 7 段 (ユーザー指定)。
 *     今のパッチがアサインしていて、画面の項目とぶつからないノブだけ点灯 (status.amask)。
 *     このパターンにオートメーションの記録があるノブは点滅 (Loop の録音中と同じ速さ、ユーザー指定) */
const KNOB_CC_BASE = 71;
const PARAM_LED_LEVELS = [124, 123, 118, 122, 120];      /* DarkGrey2 #141414 / DarkGrey3 #404040 / LightGrey #595959 / OffWhite #CCCCCC / White #FFFFFF */
const AMT_LED_COLORS = [125, 21, 22, 23, 26, 25, 127];   /* #0000FF / #3937FF / #5722FF / #972BFF (紫) / #FF2BD4 / #FF1032 / #FF0000 */
const AMT_REC_BLINK_MS = 80;                              /* Loop 録音中の点滅と同じ */
const knobLedSent = new Array(8).fill(-1);
function paramLedColor(n) {
    const v = Math.max(0, Math.min(1, Number(n) || 0));
    return PARAM_LED_LEVELS[Math.min(PARAM_LED_LEVELS.length - 1, Math.floor(v * PARAM_LED_LEVELS.length))];
}
function amtLedColor(v) {
    const x = Math.max(0, Math.min(1, Number(v) || 0));
    return AMT_LED_COLORS[Math.round(x * (AMT_LED_COLORS.length - 1))];
}

function updateKnobLeds() {
    const editing = status && (status.edit_row >= 0 || status.common_row >= 0) && !status.patch_mode && !status.shift &&
                    !(status.ka >= 0) && !status.sys_menu;
    const norms = (editing && status.pnorm) ? status.pnorm : [];
    const amask = (status && typeof status.amask === "number") ? status.amask : 8;     /* 旧 DSP: K8 だけ */
    const arec = (status && typeof status.arec === "number") ? status.arec : (status && status.amt_rec ? 8 : 0);
    const blinkOff = ((Date.now() / AMT_REC_BLINK_MS) & 1) !== 0;
    for (let i = 0; i < 8; i++) {
        let v = 0;
        if (i < norms.length) v = paramLedColor(norms[i]);
        if (i >= 4 && ((amask >> (i - 4)) & 1)) {
            v = amtLedColor(amtOf(i + 1));
            if (((arec >> (i - 4)) & 1) && blinkOff) v = 0;
        }
        if (knobLedSent[i] === v) continue;
        knobLedSent[i] = v;
        setButtonLED(KNOB_CC_BASE + i, v, true);
    }
}

/* Play ボタン: シーケンサ走行中は赤点灯。
 * Move の小節の頭を待っている間 (v1.9.12) は赤点滅 */
let playLedSent = -1;
function updatePlayLed(running, armed) {
    let c = running ? PureRed : 0;
    if (armed) c = (((Date.now() / 250) & 1) === 0) ? PureRed : 0;
    if (c === playLedSent) return;
    playLedSent = c;
    setButtonLED(MovePlay, c, true);
}

/* Rec ボタン: 録音待機中は赤点滅 */
let recLedState = -1;
/* Rec LED:
 *   Punch-In Rec … 赤点滅 (録音中であることを強く示す)
 *   Step Rec     … 赤点灯
 *   それ以外     … 消灯 */
function updateRecLed(recording, punch) {
    let on;
    if (punch) on = ((Date.now() / 300) & 1) === 0;
    else on = !!recording;
    const c = on ? PureRed : 0;
    if (c === recLedState) return;
    recLedState = c;
    setButtonLED(MoveRec, c, true);
}

/* パッチモード中は Shift ボタンLEDを点滅させる */
let shiftLedState = -1;
/* PATCH MODE (ラッチ) 中は Session&Note を点滅させて、画面を見ずに状態が分かるようにする。
 * (以前は Shift を点滅させていたが、PATCH MODE への遷移が Session ボタンなので揃えた) */
/* Session&Note ボタンの LED。
 * PATCH MODE (ラッチ) 中に Behaviour が見分けられるようにする:
 *   Toggle    … 点灯
 *   Momentary … 点滅
 * PATCH MODE でないときは消灯。 */
function updateShiftLed(patchMode) {
    let c = WhiteLedOff;
    if (patchMode) {
        const momentary = status && status.behaviour === 1;
        c = momentary
            ? (((Date.now() / 350) & 1) === 0 ? WhiteLedBright : WhiteLedOff)
            : WhiteLedBright;
    }
    if (c === shiftLedState) return;
    shiftLedState = c;
    setButtonLED(MoveMenu, c, true);
}

function clearPadLeds() {
    for (let i = 0; i < 32; i++) { ledSent[i] = -1; setLED(PAD_BASE + i, 0, true); }
    for (let i = 0; i < 16; i++) { stepLedSent[i] = -1; setLED(STEP_CC_BASE + i, 0, true); }
    shiftLedState = -1;
    setButtonLED(MoveMenu, WhiteLedOff, true);
    playLedSent = -1;
    setButtonLED(MovePlay, 0, true);
    recLedState = -1;
    setButtonLED(MoveRec, 0, true);
    /* init時に4個まとめて送るとMIDI_OUTが溢れるので、キュー経由で1個ずつ流す */
    trackLedQueue = [];
    for (let r = 0; r < 4; r++) {
        trackLedSent[r] = -1;
        setButtonLED(MoveRow1 - r, WhiteLedOff, true);
    }
    for (let i = 0; i < 8; i++) {
        knobLedSent[i] = -1;
        setButtonLED(KNOB_CC_BASE + i, WhiteLedOff, true);
    }
}

/* --- DSPへのMIDI転送バッチ --- */
let midiQueue = [];
const MIDI_FLUSH_MAX_CHARS = 240;   /* mailbox値の上限(255B)より小さく */

function queueMidiToDsp(s, d1, d2) {
    midiQueue.push(s + "," + d1 + "," + d2);
    if (midiQueue.length === 1) flushMidiToDsp(); /* 先頭イベントは即時送信 */
}

function flushMidiToDsp() {
    if (midiQueue.length === 0) return;
    let out = "";
    let used = 0;
    while (used < midiQueue.length) {
        const piece = midiQueue[used];
        if (out.length + piece.length + 1 > MIDI_FLUSH_MAX_CHARS) break;
        out += (out ? ";" : "") + piece;
        used++;
    }
    midiQueue = midiQueue.slice(used);
    try { host_module_set_param("midi", out); } catch (e) {}
}

globalThis.init = function () {
    clearPadLeds();
    splashUntil = Date.now() + SPLASH_MS;
    splashDead = false;
    lineInLast = -1;
    lineInNextPoll = 0;
    // ジョグ押込みのCC番号をDSPへ注入 (Cソースにハード定数を持たないため)
    try { host_module_set_param("jog_click_cc", String(MoveMainButton)); } catch (e) {}
    try {
        host_module_set_param("amount_steps", String(AMOUNT_STEPS));
        host_module_set_param("param_steps", String(PARAM_STEPS));
        /* clock_out を先に送る (v1.9.13)。追従は DSP 側で「SEQ_FOLLOW_HOST かつ クロック送出なし」になる。
         * 逆順だと、追従 ON からクロック送出 ON までの数ブロックの間に Move の再生を検知して勝手に走り出していた */
        host_module_set_param("clock_out", SEQ_CLOCK_OUT ? "1" : "0");
        host_module_set_param("seq_follow_host", SEQ_FOLLOW_HOST ? "1" : "0");
        host_module_set_param("seq_lock", String(SEQ_LOCK));
    } catch (e) {}
    // FX名リスト(FX選択画面用)
    try {
        const s = host_module_get_param("fx_list");
        if (s) {
            const raw = JSON.parse(s);
            /* 旧形式 (文字列配列) と新形式 ({n,c} 配列) の両方を受ける */
            fxNames = raw.map(e => (typeof e === "string") ? { n: e, c: 0 } : e);
        }
    } catch (e) { fxNames = null; }
    needsRedraw = true;
};

function poll() {
    const now = Date.now();
    /* 読む間隔は System Settings > View > Refresh Rate (50fps = 20ms が既定。25fps のとき status に poll: 40) */
    if (now - lastPoll < ((status && status.poll) ? (status.poll | 0) : FX_LIST_POLL_MS)) return;
    lastPoll = now;
    try {
        // 診断: DSPが生きているか
        /* 生存確認の読み出しは、status がまだ取れていない間だけ (20ms ごとの読み出しを 1 つ減らす。get_param は実機で 1 回 約 2.8ms) */
        if (status === null) {
            try { diag.ping = String(host_module_get_param("ping")); }
            catch (e) { diag.ping = "throw"; }
        }

        const s = host_module_get_param("status");
        diag.rawType = (s === null) ? "null" : typeof s;
        diag.rawLen = (s && s.length !== undefined) ? s.length : -1;
        if (s && s !== statusRaw) {
            statusRaw = s;
            status = JSON.parse(s);
            needsRedraw = true;
        }
    } catch (e) {
        diag.err = String(e).slice(0, 20);
        needsRedraw = true;
    }
    needsRedraw = needsRedraw || (status === null); // 待機画面は診断を毎回更新
    pollView();
}

/* ---- View > Mode (v1.12.0) ----
 * Patch Mode の Behaviour の行より下 (y=25〜63、128x39 ドット) に、FX を通った後の音の
 * 波形 / オシロスコープ / スペクトラムを出す。データは DSP の get_param("view") を status と同じ間隔 (FX_LIST_POLL_MS) で読む。
 * 1 文字 = 1 値 ('0' + 値)、先頭 1 文字が種類 (W / O / S)。Normal のとき status に view は無い */
const VIEW_TOP = 25, VIEW_H = 39, VIEW_W = 128;
/* Looper の Mix ゲージ (y=57〜63) を出している間は、View を y=25〜55 の 31 行に縮める (y=56 は空き) */
const VIEW_H_LOOP = 31;
let viewRows = VIEW_H;
let viewRaw = "";
function viewShown() {
    return !!(status && (status.view | 0) && (status.patch_mode || status.shift) &&
              !status.help && !status.sys_menu && !status.loop_set && !(status.ka >= 0));
}
/* Loudness だけは 80ms ごと (1 秒に約 12 回) に読む: 数字が 20ms ごとに変わると読めないため (ユーザー指定 2026-12-12)。
 * ほかの Mode と画面のほかの部分は Refresh Rate のまま */
const LOUD_POLL_MS = 80;
let loudLastPoll = 0;
function pollView() {
    if (!viewShown()) { viewRaw = ""; return; }
    if ((status.view | 0) === 4 && viewRaw.charAt(0) === "L") {
        const now = Date.now();
        if (now - loudLastPoll < LOUD_POLL_MS) return;
        loudLastPoll = now;
    }
    try {
        const v = String(host_module_get_param("view") || "");
        if (v !== viewRaw) { viewRaw = v; needsRedraw = true; }
    } catch (e) {}
}
/* clipTop: Behaviour が白黒反転 (Punch-In / Punch-In Rec) のとき、反転の箱 (y=16〜24) と波形の間を 1 ドット空ける。
 * 倍率は変えず、一番上の行 (y=25) だけ描かない (ユーザー指定 2026-12-11) */
/* 白黒反転の描き方 (ユーザー指定 2026-12-12): 白は表示領域いっぱいではなく「絵 + 3 ドット」だけにする。
 * 絵そのもの (列ごとの top〜bot) は黒のまま残し、そこから 3 ドット以内 (dx² + dy² <= 10: 横に 0 / 1 / 2 / 3 列離れた所は
 * 縦に 3 / 3 / 2 / 1 ドット) を白く塗る。隣り合う列の絵は必ずつながっているので、各列の白は「上の縁」と「下の縁」の 2 本で済む。
 *   Oscilloscope: パッチが ON の間、全体を反転 (flags = null)
 *   Waveform    : 押してから離すまでの区間 (flags[x] が 1 の列) だけを反転。それ以外の列はふつうに白で描く。
 *                 縁は反転する列どうしの間でだけ広げる (ふつうの列の絵には掛けない) */
/* 縁の太さ r (1〜3) ごとの形: 横に dx 列離れた絵に対して、縦に何ドットまで白くするか (dx² + dy² <= r² + 1)。-1 = 届かない */
const VIEW_HALO = [null, [1, 1, -1, -1], [2, 2, 1, -1], [3, 3, 2, 1]];
const viewRad = new Array(VIEW_W).fill(0);
/* Waveform の区間反転の、境目の縁の太さ (ユーザー指定 2026-12-12): いきなり 3 ドットにしない。
 *   入り際 … 印の付いた区間の最初の列から 1 → 2 → 3
 *   終わり際 … パッチが OFF になった後の 3 列を 3 → 2 → 1 の縁で描き、その次の列からふつうの描き方に戻る
 * 画面の左端で始まっている区間は、始まりが画面の外に流れた後なので入り際の扱いをしない */
function viewRimRadii(flags) {
    let run = -1;                                  /* 今の区間の中で何列目か (-1 = 区間の外) */
    for (let x = 0; x < VIEW_W; x++) {
        if (flags[x]) {
            if (run < 0) run = (x === 0) ? 2 : 0;
            viewRad[x] = run >= 2 ? 3 : run + 1;
            run++;
        } else { viewRad[x] = 0; run = -1; }
    }
    for (let x = 1; x < VIEW_W; x++) {
        if (flags[x] || !flags[x - 1]) continue;   /* x = 区間が終わった直後の列 */
        for (let k = 0; k < 3 && x + k < VIEW_W && !flags[x + k]; k++) viewRad[x + k] = 3 - k;
    }
}
function drawViewInverted(tops, bots, clipTop, flags) {
    const yMin = clipTop ? 1 : 0, yMax = viewRows - 1;
    if (flags) viewRimRadii(flags);
    for (let x = 0; x < VIEW_W; x++) {
        const rad = flags ? viewRad[x] : 3;
        if (rad === 0) {                           /* ふつうの列 */
            let t = tops[x] < yMin ? yMin : tops[x];
            if (bots[x] >= t) fill_rect(x, VIEW_TOP + t, 1, bots[x] - t + 1, 1);
            continue;
        }
        const halo = VIEW_HALO[rad];
        let lo = 99, hi = -1;
        for (let dx = -3; dx <= 3; dx++) {
            const xx = x + dx;
            if (xx < 0 || xx >= VIEW_W || (flags && viewRad[xx] === 0)) continue;
            const r = halo[dx < 0 ? -dx : dx];
            if (r < 0) continue;
            if (tops[xx] - r < lo) lo = tops[xx] - r;
            if (bots[xx] + r > hi) hi = bots[xx] + r;
        }
        if (lo < yMin) lo = yMin;
        if (hi > yMax) hi = yMax;
        if (tops[x] > lo) fill_rect(x, VIEW_TOP + lo, 1, tops[x] - lo, 1);          /* 上の縁 */
        if (hi > bots[x]) fill_rect(x, VIEW_TOP + bots[x] + 1, 1, hi - bots[x], 1); /* 下の縁 */
    }
}
/* ---- Loudness (View > Mode、v1.12.0) ----
 * 左に Short-term (直近 3 秒。v1.12.0 は 300ms)、右に Integrated (Mode を Loudness にしてからの累計) を LUFS で大きく出し、
 * 最下部にメーターを 1 本 (-36〜0 LUFS。長さ = Short-term。Integrated までは白塗り、それより上は網掛け、Integrated の位置に縦線)。
 * 大きい数字は、5x7 の字形を縦横 2 倍にして fill_rect で描く (Schwung の print は 1 サイズしか無い) */
const BIG_GLYPH = {
    "0": ["01110", "10001", "10011", "10101", "11001", "10001", "01110"],
    "1": ["00100", "01100", "00100", "00100", "00100", "00100", "01110"],
    "2": ["01110", "10001", "00001", "00010", "00100", "01000", "11111"],
    "3": ["11111", "00010", "00100", "00010", "00001", "10001", "01110"],
    "4": ["00010", "00110", "01010", "10010", "11111", "00010", "00010"],
    "5": ["11111", "10000", "11110", "00001", "00001", "10001", "01110"],
    "6": ["00110", "01000", "10000", "11110", "10001", "10001", "01110"],
    "7": ["11111", "00001", "00010", "00100", "01000", "01000", "01000"],
    "8": ["01110", "10001", "10001", "01110", "10001", "10001", "01110"],
    "9": ["01110", "10001", "10001", "01111", "00001", "00010", "01100"],
    "-": ["0000", "0000", "0000", "1111", "0000", "0000", "0000"],
    "+": ["00000", "00100", "00100", "11111", "00100", "00100", "00000"],
    ".": ["0", "0", "0", "0", "0", "0", "1"],
    "i": ["1", "0", "1", "1", "1", "1", "1"],
    "n": ["0000", "0000", "1110", "1001", "1001", "1001", "1001"],
    "f": ["011", "100", "111", "100", "100", "100", "100"],
};
function bigTextWidth(t) {
    let w = 0;
    for (const c of t) { const g = BIG_GLYPH[c]; if (g) w += (g[0].length + 1) * 2; }
    return w > 0 ? w - 2 : 0;
}
function bigText(x, y, t) {
    for (const c of t) {
        const g = BIG_GLYPH[c];
        if (!g) continue;
        for (let r = 0; r < 7; r++) {
            const row = g[r];
            for (let i = 0; i < row.length; i++) {
                if (row.charAt(i) !== "1") continue;
                let j = i;
                while (j + 1 < row.length && row.charAt(j + 1) === "1") j++;      /* 横につながった点は 1 回で塗る */
                fill_rect(x + i * 2, y + r * 2, (j - i + 1) * 2, 2, 1);
                i = j;
            }
        }
        x += (g[0].length + 1) * 2;
    }
}
const LOUD_NONE = -9999, LOUD_MIN = -60, LOUD_METER_MIN = -36;   /* LOUD_MIN = 数字を -inf にする境目、LOUD_METER_MIN = メーターの左端 (v1.12.4) */
function loudText(v10, none) {
    if (v10 <= LOUD_NONE) return none;
    const a = Math.abs(v10);
    return (v10 < 0 ? "-" : "") + Math.floor(a / 10) + "." + (a % 10);
}
function drawLoudness(loopOn) {
    /* fh = 枠の高さ、ly = 名前の y、dy = 数字の y、de = 点線の終わり、my = メーター (縦線) の y、lh = 縦線の高さ、bo / bh = バーの位置 (my から) と高さ。
     * Looper の Mix ゲージを出している間 (v1.13.0、ユーザーが案 3 を選択): 枠は y=26〜55、名前 y=28、数字 y=36〜49、メーターは y=51〜53 の 3 ドット (縦線も同じ高さ) */
    const G = loopOn ? { fh: 30, ly: 28, dy: 36, de: 50, my: 51, lh: 3, bo: 0, bh: 3 } : { fh: 38, ly: 28, dy: 37, de: 52, my: 54, lh: 8, bo: 1, bh: 6 };
    const parts = viewRaw.slice(1).split(",");
    const st = parseInt(parts[0], 10), ig = parseInt(parts[1], 10);
    const tw = (t) => (typeof text_width === "function") ? text_width(t) - 1 : t.length * 6 - 1;
    /* レイアウト (v1.12.2、ユーザー指定): エリア全体を 1 ドットの白枠で囲み、その中に名前・数字・メーターを置く。
     * 枠は y=26〜63 (Behaviour の行が白黒反転のときに箱 (y=16〜24) と接しないよう、y=25 は常に空ける) */
    draw_rect(0, 26, 128, G.fh, 1);
    /* 左 = x 1〜63、右 = x 65〜126。仕切りの点線は x=64 */
    const halves = [[1, 63, "Short-term", loudText(isNaN(st) ? LOUD_NONE : st, "-inf")], [65, 62, "Integrated", loudText(isNaN(ig) ? LOUD_NONE : ig, "---")]];
    for (const [x0, w, label, val] of halves) {
        if (G.ly >= 0) print(x0 + ((w - tw(label)) >> 1), G.ly, label, 1);
        bigText(x0 + ((w - bigTextWidth(val)) >> 1), G.dy, val);
    }
    for (let y = 28; y < G.de; y += 2) fill_rect(64, y, 1, 1, 1);
    if (G.my < 0) return;
    /* メーター (枠なし): x=3〜125 の 123 ドットが -36〜0 LUFS (v1.12.4 で範囲を -60〜0 から狭め、左端を 1 ドット空けた。ユーザー指定)。バーは y=55〜60 (6 ドット。v1.12.3 で 8 → 6)、長さ = Short-term。
     * Integrated までは白で塗り、Integrated より上の部分は白黒が交互の網掛け (Integrated が無い間は全部白)。
     * Integrated の位置には y=54〜61 (8 ドット) の縦線を立て、その左右 1 ドットは黒で抜く (v1.12.3、ユーザー指定) */
    const MX = 3, MW = 123, MY = G.my + G.bo, MH = G.bh, LY = G.my, LH = G.lh;
    const pos = (v10) => { const f = (v10 / 10 - LOUD_METER_MIN) / (0 - LOUD_METER_MIN); return Math.round(MW * Math.max(0, Math.min(1, f))); };
    const bw = (isNaN(st) || st <= LOUD_NONE) ? 0 : pos(st);
    const hasInt = !isNaN(ig) && ig > LOUD_NONE;
    const solid = hasInt ? Math.min(bw, pos(ig)) : bw;
    if (solid > 0) fill_rect(MX, MY, solid, MH, 1);
    for (let x = MX + solid; x < MX + bw; x++)
        for (let y = MY + ((x + MY) & 1); y < MY + MH; y += 2) fill_rect(x, y, 1, 1, 1);
    if (hasInt) {
        const lx = Math.max(MX + 1, Math.min(MX + MW - 2, MX + pos(ig)));   /* 黒い縁が枠 (x=0 / 127) の内側に収まる位置 */
        fill_rect(lx - 1, LY, 3, LH, 0);
        fill_rect(lx, LY, 1, LH, 1);
    }
}
const viewTops = new Array(VIEW_W).fill(0), viewBots = new Array(VIEW_W).fill(0), viewFlags = new Array(VIEW_W).fill(0);
function drawView(clipTop, loopOn) {
    const v = viewRaw, k = v.charAt(0);
    viewRows = loopOn ? VIEW_H_LOOP : VIEW_H;
    if (k === "L") { drawLoudness(loopOn); return; }      /* パッドが ON でも Punch-In でも同じ表示 (ユーザー指定) */
    const at = (i) => v.charCodeAt(i) - 48;
    /* DSP は 39 行ぶんの座標で送ってくる。縮めるときは比例で詰める (位置は 0〜viewRows-1、Spectrum の高さは 0〜viewRows) */
    const sy = (y) => (viewRows === VIEW_H) ? y : Math.round(y * (viewRows - 1) / (VIEW_H - 1));
    const sh = (h) => (viewRows === VIEW_H || h <= 0) ? h : Math.max(1, Math.round(h * viewRows / VIEW_H));
    const inverted = !!(status && status.patch_active);
    const vline = (x, y, h) => {
        if (clipTop && y <= VIEW_TOP) { h -= (VIEW_TOP + 1 - y); y = VIEW_TOP + 1; }
        if (h > 0) fill_rect(x, y, 1, h, 1);
    };
    if (k === "W" && v.length >= 1 + 2 * VIEW_W) {
        /* 流れる波形: 列ごとに上端〜下端の縦線 */
        /* 列ごとの印 (パッチが ON だった区間) が 1 つでもあれば、その列だけ反転して描く */
        let any = false;
        const hasFlags = v.length >= 1 + 3 * VIEW_W;
        for (let x = 0; x < VIEW_W; x++) {
            viewTops[x] = sy(at(1 + 2 * x)); viewBots[x] = sy(at(2 + 2 * x));
            viewFlags[x] = hasFlags ? at(1 + 2 * VIEW_W + x) : 0;
            if (viewFlags[x]) any = true;
        }
        if (any) { drawViewInverted(viewTops, viewBots, clipTop, viewFlags); return; }
        for (let x = 0; x < VIEW_W; x++) vline(x, VIEW_TOP + viewTops[x], viewBots[x] - viewTops[x] + 1);
    } else if (k === "O" && v.length >= 1 + VIEW_W) {
        /* オシロスコープ: 隣の点との間を縦線でつなぐ */
        let py = sy(at(1));
        if (inverted) {
            for (let x = 0; x < VIEW_W; x++) { const y = sy(at(1 + x)); viewTops[x] = Math.min(py, y); viewBots[x] = Math.max(py, y); py = y; }
            drawViewInverted(viewTops, viewBots, clipTop, null);
            return;
        }
        for (let x = 0; x < VIEW_W; x++) {
            const y = sy(at(1 + x));
            const a = Math.min(py, y), b = Math.max(py, y);
            vline(x, VIEW_TOP + a, b - a + 1);
            py = y;
        }
    } else if (k === "S" && v.length >= 1 + 2 * VIEW_W) {
        /* スペクトラム: 下からのバーと、ピークホールドの点 */
        const base = VIEW_TOP + viewRows;
        for (let x = 0; x < VIEW_W; x++) {
            const h = sh(at(1 + x)), pk = sh(at(1 + VIEW_W + x));
            if (h > 0) vline(x, base - h, h);
            if (pk > 0 && pk > h) vline(x, base - pk, 1);
        }
    }
}

/* クロスフェーダー形状のゲージ。
 * 中央に 1 ドットのレールを引き、その上を中空のノブ (幅4 × 高さ h) が動く。
 * 「どちらへ寄っているか」を示すもので、量を塗り潰す普通のゲージとは意味が違う。 */
const XF_KNOB_W = 4;
function crossfader(x, y, w, h, frac) {
    const mid = y + ((h - 1) >> 1);
    /* レール: ノブの可動域だけに引く */
    fill_rect(x, mid, w, 1, 1);
    /* ノブ: 中空の矩形。左端 (frac=0) から右端 (frac=1) まで動く */
    const f = Math.max(0, Math.min(1, frac));
    const kx = x + Math.round((w - XF_KNOB_W) * f);
    fill_rect(kx, y, XF_KNOB_W, 1, 1);              /* 上辺 */
    fill_rect(kx, y + h - 1, XF_KNOB_W, 1, 1);      /* 下辺 */
    fill_rect(kx, y, 1, h, 1);                      /* 左辺 */
    fill_rect(kx + XF_KNOB_W - 1, y, 1, h, 1);      /* 右辺 */
    /* ノブの内側はレールを消して抜く (レールが貫通して見えないように) */
    fill_rect(kx + 1, mid, XF_KNOB_W - 2, 1, 0);
}

function bar(x, y, w, h, frac, div) {
    draw_rect(x, y, w, h, 1);
    const inner = w - 2;
    const fw = Math.max(0, Math.min(inner, Math.round(inner * frac)));
    if (fw > 0) fill_rect(x + 1, y + 1, fw, h - 2, 1);

    /* 8等分の目盛り(点線)。パッド1個ぶん=12.5%の位置に対応する。
     * 塗りつぶし部分では色0で「抜き」、未塗り部分では色1で描くことで
     * どちらの側でも見えるようにする。
     * v1.9.42: 分割数 div を指定できる (ゲージが 2 本なら 4、3 / 4 本なら 2 = 中央に 1 本)。
     * 中央 1 本で内側の幅が奇数なら、ちょうど真ん中の列に置く (左右が同じ幅になる) */
    const n = div || 8;
    for (let k = 1; k < n; k++) {
        const dx = (n === 2 && inner % 2) ? (inner - 1) / 2 : Math.round(inner * k / n);
        const px = x + 1 + dx;
        if (px >= x + 1 + inner) continue;
        const filled = dx < fw;
        const col = filled ? 0 : 1;
        for (let py = y + 1; py < y + h - 1; py += 2) fill_rect(px, py, 1, 1, col);
    }
}

const FX_CAT_NAMES = ["Insert FX", "Send FX", "Sound Generator", "MIDI Tool"];

/* FX選択画面。
 * カテゴリ (Insert / Send / Sound Generator) の見出しを挟み、配下はインデントして並べる。
 * 見出しは選べない飾りで、選択インデックス (status.fxsel_idx = 0:None, 1..:登録順) は
 * 見出しを含まない。表示用の行リストを組み立ててから、選択行が見えるようスクロールする。 */
function drawFxSelect() {
    const list = fxNames || [];
    const sel = status.fxsel_idx;

    /* 表示行を組む: {text, idx(選択番号 or -1=見出し)} */
    const rows = [{ text: "None", idx: 0 }];
    let lastCat = -1;
    for (let i = 0; i < list.length; i++) {
        const cat = list[i].c;
        if (cat !== lastCat) { rows.push({ text: FX_CAT_NAMES[cat] || "?", idx: -1 }); lastCat = cat; }
        rows.push({ text: list[i].n, idx: i + 1 });
    }
    let selRow = 0;
    for (let r = 0; r < rows.length; r++) if (rows[r].idx === sel) selRow = r;

    print(2, 0, "FX Select  Slot " + (status.fxsel_row + 1), 2);
    /* 6行表示 (フッタを消して広げた)。選択行を中央付近に */
    const N = 6;
    let top = Math.max(0, Math.min(selRow - 2, rows.length - N));
    for (let i = 0; i < N && top + i < rows.length; i++) {
        const row = rows[top + i];
        const y = 12 + i * 9;
        if (row.idx < 0) {
            print(2, y, row.text, 1);                       /* 見出し: 左端・通常 */
        } else {
            const isSel = row.idx === sel;
            print(8, y, (isSel ? ">" : " ") + row.text, isSel ? 2 : 1);   /* 配下: インデント */
        }
    }
}

/* EDIT専用画面: 最上段にAMTゲージ、以下にパラメータ名と値を一覧 */
/* ---- FX Amount ゲージ (v1.9.42 ノブアサイン) ----
 * パッチが使っているノブ (K5〜K8) の数だけ、左から K5 → K8 の順に並べる (ユーザー仕様)。
 *   1 本: 従来どおり (x=24、幅 100 / Morph・Common 画面は 102)。目盛り 8 分割
 *   2 本: 幅 50 × 2、間 1 ドット (x=23〜123)。目盛り 4 分割
 *   3 本: 幅 35 × 3、間 1 ドット (x=20〜126)。目盛りは中央に 1 本
 *   4 本: 幅 26 × 4、間 1 ドット (x=20〜126)。目盛りは中央に 1 本
 * "P32" の文字は x=18 まで。x=20 から始めると間は 1 ドット */
const AMT_GAUGE_LAYOUT = { 2: [23, 50, 4], 3: [20, 35, 2], 4: [20, 26, 2] };
function usedAmtKnobs(asg) {
    const a = asg || (status && status.kasg) || [8, 8, 8, 8];
    const out = [];
    for (let k = 5; k <= 8; k++) if (a.indexOf(k) >= 0) out.push(k);
    return out.length ? out : [8];
}
function amtOf(k) {
    const a = status && status.amts;
    if (a && a.length === 4) return Number(a[k - 5]) || 0;
    return (k === 8 && status) ? (status.amount || 0) : 0;
}
function drawAmtGauges(y, w1, asg) {
    const knobs = usedAmtKnobs(asg);
    if (knobs.length === 1) { bar(24, y, w1, 7, amtOf(knobs[0]), 8); return; }
    const [x0, w, div] = AMT_GAUGE_LAYOUT[knobs.length];
    for (let i = 0; i < knobs.length; i++) bar(x0 + i * (w + 1), y, w, 7, amtOf(knobs[i]), div);
}

function drawEdit() {
    /* 最上段: "P**" + AMT ゲージ。Morph / Common どちらの画面でも同じ。 */
    print(2, 0, patchLabel(), 1);
    drawAmtGauges(0, 102);

    /* 2段目: 画面のタイトル。
     * Morph 画面は編集端点 (Start/End) を示す。Common は単一値なので端点なし。
     * "Morph Param Edit (Start)" は 146px で入らないので短い版にする。 */
    const isCommon = status.common_row >= 0;
    const title = isCommon
        ? "Common Param Edit"
        : ("Morph Edit (" + (status.edit_end === 0 ? "Start" : "End") + ")");
    print(2, 8, title, 1);

    /* パラメータ一覧: 1行1パラメータ。
     * Common 化で Morph 画面は最大 6行 (全FXで確認済み) になったので、
     * タイトル行を入れても TOP=16 + 5*8 = 56 (文字下端 62) で収まる。 */
    const names = status.pnames || [];
    const vals = status.pvals || [];
    const n = Math.min(names.length, 7);
    const lineH = 8;
    const TOP = 16;         /* タイトルの上下を1ドットずつ詰めた (9→8, 18→16) */
    const FONT_W = 6;       // 1x フォントの字送り (128px で 21 文字)
    const FONT_H = 7;       // 1x フォントの高さ
    /* 値の左端。既定は 72 (名前は "N:" 込みで 11 文字)。
     * 12 文字の名前があるときだけ右へ 2px ずらして 12 文字入れる (v1.9.7)。
     * "2:Bend(Rise)" が 12 文字で、括弧が切れて "Bend(Rise" に見えていた。
     * 値側は 128-74 = 54px = 9 文字ぶん残るので、最長の値 ("+1200ct" 7 文字) でも収まる。 */
    /* v1.9.32: 値が短い画面では名前を 14 文字まで出す ("4:Release Echo")。
     * 値の最長 × 6px が右端に収まる範囲でだけ広げ、収まらなければ従来の 12 文字 */
    let maxVal = 0;
    for (let i = 0; i < n; i++) maxVal = Math.max(maxVal, String(vals[i] || "").length);
    const NAME_MAX = Math.max(12, Math.min(14, Math.floor((129 - maxVal * FONT_W - 2) / FONT_W)));
    let need = 11;
    for (let i = 0; i < n; i++) {
        const len = String(i + 1).length + 1 + String(names[i]).length;
        if (len > need) need = Math.min(len, NAME_MAX);
    }
    const VALUE_X = Math.max(72, 2 + need * FONT_W);

    for (let i = 0; i < n; i++) {
        const y = TOP + i * lineH;
        const touched = !!(status.touch && status.touch.knob === i + 1);
        let name = (i + 1) + ":" + names[i];
        if (name.length > NAME_MAX) name = name.slice(0, NAME_MAX);
        const val = String(vals[i] || "");
        /* タッチ中の行は白い枠線で囲む (print() が色を受け付けないため反転は不可) */
        /* パラメータ名は 1 ドット字下げ (x=3)。"1:" の行だけさらに 2 ドット右 ("1" の字幅が 2 ドット細いため。v1.9.18、ユーザー指定)。
         * 値の位置はそのまま */
        print(numberedRowX(name), y, name, 1);     /* v1.9.44: 共通の関数に (位置は同じ: 1 行目 5 / 他 3) */
        print(VALUE_X, y, val, 1);
        if (touched) draw_rect(0, y - 2, 128, FONT_H + 4, 1);
    }
}

/* SHIFT押下中 / パッチモード: パッチ選択表示 */
/* BPM表示。外部クロック受信中は SYNC、無ければ内部BPM。 */
/* Down + エンコーダで調整中は、BPMの位置にSwingを出す。
 * どちらもテンポ系の設定なので同じ場所で切り替えたほうが分かりやすい。 */
/* 表示対象のパッチ番号 "P01" 形式。
 * 鳴っているパッチ(status.patch)は走行中にステップ毎に変わるので、
 * 表示対象(view_patch)を優先する。 */
function patchLabel() {
    const shown = (status.view_patch >= 0) ? status.view_patch : status.patch;
    return "P" + (shown + 1).toString().padStart(2, "0");
}

/* 文字列を右端ぴったりに置く x 座標。
 * フォントは 1文字 = 5px + 右側1pxの間隔 (6px送り) なので、
 * 128 - len*6 だと末尾の間隔ぶんが常に1ドット空く。+1 して詰める。 */
function rightX(text) {
    return 128 - text.length * 6 + 1;
}

function tempoLabel() {
    /* status.shift は Session&Note (画面切替用)。Swing を出すのは MoveShift の方。 */
    if (status && status.shift_key) {
        const sw = Math.round((status.swing || 0.5) * 100);
        return "Swing: " + sw + "%";
    }
    return bpmLabel();
}

function bpmLabel() {
    /* 0.1刻みで調整できるので小数第一位まで出す */
    const bpm = (status && typeof status.bpm === "number") ? status.bpm.toFixed(1) : "--";
    if (status && status.clock) return "SYNC " + bpm;
    /* auto = 入力のキックから自動検出したテンポ */
    return (status && status.bpm_auto) ? ("auto " + bpm) : ("int " + bpm);
}

/* ヘルプ画面 (Backボタンを押している間だけ表示)。
 * 常時出していた操作説明をここへ移し、通常画面を広く使えるようにした。 */
/* ヘルプ画面 (Backボタンを押している間だけ表示)。
 * 画面は128x64px。10px間隔だと見出し込みで6行が上限なので、
 * 「1行1操作」を守るため内容を絞り、画面ごとに出し分ける。 */
/* ヘルプの内容。画面ごとに出し分ける。 */
/* ---- 画面ごとのヘルプ ----
 * どの画面で Back を押したかで内容を差し替える。
 * 各表は「その画面でできる操作」+「他の画面への行き方」で締める。
 * 1行は 21文字まで (128px / 6px)。 */

/* Edit Mode / メイン画面 */
const HELP_MAIN = [
    "= Edit Mode =",
    "K8: FX Amount",
    "K8 touch: show pos",
    "Track: mute row",
    "Track+pad x2: range",
    "Copy+pads: copy vals",
    "Copy+Trk,Trk: copy FX",
    "Delete+Track: clear",
    "-- tempo --",
    "enc: BPM",
    "Down+enc: BPM 0.1",
    "enc tap: tap tempo",
    "enc long: int / auto",
    "left/right: nudge",
    "Shift+enc: swing",
    "-- go to --",
    "Track long: FX Select",
    "pad: Morph Edit",
    "Shift+Track: Common",
    "Session: Patch Mode",
    "Back: close help",
];

/* Edit Mode / FX Select */
const HELP_FXSEL = [
    "= FX Select =",
    "enc: pick an FX",
    "Up/Down: pick an FX",
    "MainBtn: confirm",
    "Track: confirm",
    "-- list --",
    "Insert/Send/OSC/MIDI",
    "each sorted A-Z",
    "top entry clears it",
    "-- go to --",
    "Track again: Edit",
    "Back: close help",
];

/* System Settings (v1.10.0)。画像が使えないときの文字版 */
const HELP_SYSTEM = [
    "= System Settings =",
    "enc: pick an item",
    "MainBtn: enter / edit",
    "Back: one level up",
    "Delete+MainBtn: default",
    "-- File --",
    "Patch Bank Load/Save",
    "/Rename/Delete",
    "Factory: read only",
    "edits are autosaved",
    "-- name entry --",
    "pads = keys on screen",
    "...: abc/ABC/123/sym",
    "<-: delete  OK: done",
    "-- others --",
    "Audio / MIDI /",
    "Sequencer settings",
    "Mute: close help",
];

/* Edit Mode / Morph Edit (Start/End) */
const HELP_MORPH = [
    "= Morph Edit =",
    "K1-7: edit the value",
    "K touch+Up/Down:",
    "  one step (hold=rpt)",
    "K8: FX Amount",
    "Delete+K1-7: default",
    "-- endpoints --",
    "left pad: Start",
    "right pad: End",
    "FX Amount morphs",
    "between the two",
    "Copy+pads: copy vals",
    "-- go to --",
    "same pad: back",
    "Shift+Track: Common",
    "Back: close help",
];

/* Edit Mode / Common Param Edit */
const HELP_COMMON = [
    "= Common Param =",
    "single values, no",
    "morphing by Amount",
    "K1-7: edit the value",
    "K touch+Up/Down:",
    "  one step (hold=rpt)",
    "Delete+K1-7: default",
    "-- K1: Amt Curve --",
    "how values follow K8",
    "center: Lin",
    "right: Log (fast 1st)",
    "left: Exp (fast end)",
    "-- K2: FX Focus --",
    "flat: whole band",
    "left: LPF to 250Hz",
    "right: HPF to 8kHz",
    "only the passed band",
    "goes into the FX",
    "-- go to --",
    "Shift+Track: back",
    "any button: close",
    "Back: close help",
];

/* Patch Select / Patch Mode -- シーケンサー停止中 */
const HELP_PATCH_STOP = [
    "= Patch Mode =",
    "pad: select / punch",
    "pad+K2/3/4: color",
    "Mute: behaviour",
    "Copy+pad: duplicate",
    "Delete+pad: clear",
    "-- sequencer --",
    "Play: start",
    "  (Move playing: at",
    "   its next bar)",
    "Rec: step rec on/off",
    "Rec+Play: punch rec",
    "Step: audition",
    "Rec on to edit seq",
    "Step+pad: place FX",
    "pad+Step: place FX",
    "hold Step, 2nd Step:",
    "  extend the gate",
    "Shift+Step: pattern",
    "Shift+Mute: settings",
    "Undo+Step: one shot",
    "Shift+Del: clear seq",
    "-- go to --",
    "Session: Edit Mode",
    "Back: close help",
];

/* Patch Select / Patch Mode -- シーケンサー再生中 */
const HELP_PATCH_RUN = [
    "= Playing =",
    "Rec off: play only",
    "  pad: punch in",
    "  Step hold: peek",
    "  no editing at all",
    "-- Step Rec --",
    "Step+pad: place FX",
    "pad+Step: place FX",
    "tap pad, then Step",
    "hold Step, 2nd Step:",
    "  extend the gate",
    "no punch-in here",
    "-- Punch-In Rec --",
    "pad: punch in & rec",
    "Step+pad: place FX",
    "-- while recording --",
    "Sampling+K5-8: rec",
    "Delete+K5-8: clr rec",
    "Copy+Step,Step: copy",
    "Loop+enc: shift seq",
    "Shift+Del: clear seq",
    "-- go to --",
    "Play: stop",
    "Back: close help",
];

const HELP_TOP = 12;      /* 1行目のy */
const HELP_STEP = 10;     /* 行間 */
const HELP_BOTTOM = 57;   /* 描画できる下端 */

/* 最終行が下端に来る位置がスクロールの下限。
 * それ以上送っても何も無い領域が出るだけなので送らせない。 */
function helpMaxScroll(rows) {
    const last = HELP_TOP + (rows.length - 1) * HELP_STEP;
    return Math.max(0, last - HELP_BOTTOM);
}

let loopLedSent = -1;
let helpMaxSent = -1;
function pushHelpMax(rows) {
    const mx = helpMaxScroll(rows);
    if (mx === helpMaxSent) return;
    helpMaxSent = mx;
    try { host_module_set_param("help_max_scroll", String(mx)); } catch (e) {}
}

/* ---- 画像版ヘルプ ----
 * 画面ごとの PNG があればそれを描く。無ければテキスト版にフォールバック。
 * 画像は 128px 幅で縦長。y をずらしてスクロールする (画面外は draw_image が
 * 自動でクリップする)。高さは画像から取れないので定数で持つ。 */
/* 画面ごとに画像を差し替える。ファイルが無ければテキスト版へ落ちる。
 * 画像を用意する場合は 128px 幅の縦長 PNG を置き、高さを HELP_IMG に書く。 */
const HELP_DIR = "/data/UserData/schwung/modules/overtake/freakytweaker/img/";
/* 画面 × 言語 (0 = English / 1 = 日本語) ごとの画像と、その高さ。
 * 高さは画像から取れないのでここに書く。差し替えたら必ず更新すること。
 * 画像は scripts/render_help.py で原稿 (docs/help_*) から作る (v1.9.9〜)。最後に表示される高さをここへ写す。 */
const HELP_IMG = {
    main:    [ { file: "help_main_en.png",    h: 1636 }, { file: "help_main_ja.png",    h: 1540 } ],
    fxsel:   [ { file: "help_fxsel_en.png",   h: 520 },  { file: "help_fxsel_ja.png",   h: 532 } ],
    morph:   [ { file: "help_morph_en.png",   h: 748 },  { file: "help_morph_ja.png",   h: 712 } ],
    common:  [ { file: "help_common_en.png",  h: 1984 }, { file: "help_common_ja.png",  h: 1840 } ],
    patch:   [ { file: "help_patch_en.png",   h: 1864 }, { file: "help_patch_ja.png",   h: 1852 } ],
    playing: [ { file: "help_playing_en.png", h: 1516 }, { file: "help_playing_ja.png", h: 1528 } ],
    system:  [ { file: "help_system_en.png",  h: 1948 }, { file: "help_system_ja.png",  h: 1924 } ],   /* v1.10.0。v1.11.0 で Line-In Gate と View を追記 */
};
/* いまの表示言語 (status から。既定は日本語) */
function helpLang() { return (status && status.help_lang === 0) ? 0 : 1; }
function helpImgEntry(kind) {
    const e = HELP_IMG[kind];
    return e ? e[helpLang()] : null;
}
const helpImgDeadFor = {};   /* 画面ごとに「画像が無い」を覚える */

function drawHelpImage(kind, sc) {
    const e = helpImgEntry(kind);
    const key = kind + ":" + helpLang();
    if (!e || !e.h || helpImgDeadFor[key] || typeof draw_image !== "function") return false;
    try {
        const ok = draw_image(HELP_DIR + e.file, 0, -sc, 128, 0);
        if (!ok) { helpImgDeadFor[key] = true; return false; }
        return true;
    } catch (err) { helpImgDeadFor[key] = true; return false; }
}

/* いまどの画面のヘルプを出すか。drawHelp の呼び出し元とは独立に status で決める。 */
function helpKind() {
    if (!status) return "main";
    if (status.sys_menu) return "system";   /* v1.10.0: System Settings を開いているときはその説明 */
    if (status.fxsel_row >= 0) return "fxsel";
    if (status.common_row >= 0) return "common";
    if (status.patch_mode || status.shift) return status.seq_run ? "playing" : "patch";
    if (status.edit_row >= 0) return "morph";
    return "main";
}

const HELP_ROWS = {
    main:    HELP_MAIN,
    fxsel:   HELP_FXSEL,
    morph:   HELP_MORPH,
    common:  HELP_COMMON,
    patch:   HELP_PATCH_STOP,
    playing: HELP_PATCH_RUN,
    system:  HELP_SYSTEM,
};

/* ヘルプのスクロールバー (v1.9.40、ユーザー仕様)。画面の右端 x=127 に幅 1・高さ 8 ドット (v1.9.40 は 3) の白いバーだけを描き
 * (レールなし)、いま見ている位置を示す。一番上で y=0〜7、一番下で y=56〜63、その間はスクロール量に比例。
 * ヘルプ画像の本文とヘッダは x=125 までしか描かない (render_help.py で検査) ので、x=126 が 1 ドットの隙間になる。
 * 画像が無いときのテキスト版には出さない (ユーザー指定 3-B)。 */
const HELP_BAR_H = 8;   /* v1.9.41: 3 → 8 (ユーザー指定) */
function helpScrollbarY(sc, mx) {
    if (!(mx > 0)) return 0;
    const t = Math.min(1, Math.max(0, sc / mx));
    return Math.round(t * (64 - HELP_BAR_H));
}
function drawHelpScrollbar(sc, mx) {
    fill_rect(127, helpScrollbarY(sc, mx), 1, HELP_BAR_H, 1);
}

function drawHelp() {
    /* Back + エンコーダで2ドットずつスクロールできる。
     * print() は画面外の座標だと描画されないだけなので、
     * y をそのままずらして安全にスクロールできる。 */
    const sc = (status && status.help_scroll) ? status.help_scroll : 0;
    const kind = helpKind();

    /* 画像版があればそちら。スクロール下限は画像の高さから。 */
    const img = helpImgEntry(kind);
    if (img && img.h && !helpImgDeadFor[kind + ":" + helpLang()]) {
        const mx = Math.max(0, img.h - 64);
        if (mx !== helpMaxSent) {
            helpMaxSent = mx;
            try { host_module_set_param("help_max_scroll", String(mx)); } catch (e) {}
        }
        if (drawHelpImage(kind, sc)) { drawHelpScrollbar(sc, mx); return; }
        helpMaxSent = -1;   /* 画像が使えなかった → テキスト版の下限を入れ直す */
    }

    const rows = HELP_ROWS[kind] || HELP_MAIN;
    pushHelpMax(rows);
    for (let i = 0; i < rows.length; i++) {
        const y = HELP_TOP + i * HELP_STEP - sc;
        if (y < 0 || y > HELP_BOTTOM) continue;
        print(2, y, rows[i], 1);
    }
}
/* Looper Settings (Shift + Loop)。Loop Length / Mode / Fade をここで決める。 */
/* System Menu (Shift + STEP2)。Seq Mode / Punch-In Quantize を決める。 */
/* Sampler のファイル一覧 (全画面)。Common 画面で K1 (Sample) に触れている間だけ出る。
 * 選択中の行は枠線で囲む。1 行 = "NNN name" で 21 文字に収める。 */
function drawSampleList() {
    const l = status.list;
    if (!l || !l.items) return;
    /* バンク一覧 (System Settings > File、v1.10.0 Phase 3) も同じ形で届く。そのときは見出しに動作の名前 (title) を出す */
    print(2, 0, l.title ? String(l.title) : ("Sample " + (l.cur + 1) + "/" + l.n), 1);
    /* 枠は DSP が教える行 (sel) に描く。見出し (フォルダ名) の行が挟まるので、
     * ファイル番号から行を計算してはいけない (v1.9.29 まではずれていた) */
    const sel = (typeof l.sel === "number") ? l.sel : (l.cur - (l.first || 0));
    for (let i = 0; i < l.items.length && i < 7; i++) {
        const y = 9 + i * 8;
        print(2, y, l.items[i], 1);          /* 通し番号は出さず、名前に幅を回す */
        if (i === sel) draw_rect(0, y - 1, 128, 9, 1);
    }
}

/* 設定画面の値の x (右寄せ)。v1.9.43: 触れている行の枠 (x=127) に文字が重なっていたので 2 ドット左へ (ユーザー指定) */
function settingValueX(v) { return rightX(v) - 2; }
/* System Settings の値の x: 文字の実幅で右寄せ (右端 = x 125)。Schwung のフォントは字ごとに幅が違うので、
 * 1 文字 6 ドットで数える settingValueX だと "Oscilloscope" のように細い字 (i / l) の多い値が左へずれた (ユーザー指摘 2026-12-12) */
function sysValueX(v) {
    return (typeof text_width === "function") ? 126 - (text_width(v) - 1) : settingValueX(v);
}

/* System Settings (Shift + Mute)。v1.10.0 Phase 2 で 2 階層 + ジョグ操作になった (SPEC §4)。
 * status.sys = [階層 (0 = 最上段 / 1 = 項目), カテゴリ, その階層のカーソル, 値を編集中か]、pnames / pvals = その階層の行。
 * 見出しは最上段が "System Settings"、その下はカテゴリ名。カーソルの行は Edit Mode と同じ枠 (draw_rect)、
 * 値の編集中は値だけを白黒反転 (文字 + 周囲 1 ドットを白で塗り、黒で描く。広い面積は塗らない: 液晶に線が出る) */
const SYS_CATS = ["File", "Audio", "View", "MIDI", "Sequencer"];   /* v1.12.0: View を Audio の次に */
function drawSystemMenu() {
    const sys = status.sys || [0, 0, 0, 0];
    const lv = sys[0] | 0, cat = sys[1] | 0, cur = sys[2] | 0, edit = sys[3] | 0;
    /* sys[4] = 1: Audio > Line-In Gate のページ (v1.11.0) */
    print(2, 0, lv === 0 ? "System Settings" : ((sys[4] | 0) ? "Line-In Gate" : String(SYS_CATS[cat] || "")), 1);
    const names = status.pnames || [];
    const vals = status.pvals || [];
    const tw = (t) => (typeof text_width === "function") ? text_width(t) : t.length * 6;   /* 末尾の字間 1 ドット込み */
    for (let i = 0; i < names.length && i < 6; i++) {
        const y = 14 + i * 8;
        print(2, y, String(names[i]), 1);
        const v = String(vals[i] !== undefined ? vals[i] : "");
        if (v) {
            const x = sysValueX(v);
            if (i === cur && edit) {
                fill_rect(x - 1, y - 1, tw(v) - 1 + 2, 7 + 2, 1);
                print(x, y, v, 0);
            } else {
                print(x, y, v, 1);
            }
        }
        if (i === cur) draw_rect(0, y - 2, 128, 7 + 4, 1);
    }
}

/* Knob Assign 画面 (Shift + パッド、v1.9.42)。Slot1〜4 の FX Amount をどのノブ (K5〜K8) で動かすか。
 * 最上段は編集中のパッチ番号と、そのパッチのアサインでのゲージ。行は "N:FX 名"、値は "K5"〜"K8" (右寄せ)。
 * K1〜K4 で Slot1〜4 を変える。触れている行に枠 (System Settings と同じ) */
function drawKnobAssign() {
    print(2, 0, "P" + ((status.ka | 0) + 1).toString().padStart(2, "0"), 1);
    drawAmtGauges(0, 102, status.ka_asg);
    print(2, 8, "Knob Assign", 1);
    const names = status.pnames || [];
    const vals = status.pvals || [];
    for (let i = 0; i < names.length && i < 4; i++) {
        const y = 16 + i * 8;
        /* Patch Mode の行と同じ並び (1 ドット字下げ、"1:" の行だけ +2。v1.9.44、ユーザー指定) */
        print(numberedRowX(names[i]), y, String(names[i]), 1);
        const v = String(vals[i] !== undefined ? vals[i] : "");
        print(settingValueX(v), y, v, 1);
        if (status.touch && status.touch.knob === i + 1) draw_rect(0, y - 2, 128, 7 + 4, 1);
    }
    print(2, 56, "any button: close", 1);
}

/* Looper の Mix ゲージ (画面の一番下、y=57〜63) */
function drawLoopMix() {
    /* 左端に "Input"、右端に "Looper"。ゲージとの間隔は 1 ドット。
     * 8等分の点線は Mix には意味がないので出さない。 */
    /* 右のラベルは記録された長さも出す: "Looper(4bar)"。
     * その幅を確保するため、左は "In" に縮める。 */
    const right = "Looper(" + (status.loop_bars || 1) + "bar)";
    const left = "In";
    const lw = left.length * 6;
    const rw = right.length * 6;
    const gx = 2 + lw;                      /* ゲージ左端 */
    const gw = 128 - 2 - rw - 3 - gx;       /* 右ラベルとは 3 ドット空ける */
    print(2, 57, left, 1);
    crossfader(gx, 57, gw, 7, status.loop_mix || 0);
    print(gx + gw + 3, 57, right, 1);
}

function drawLooperSettings() {
    print(2, 0, "Looper Settings", 1);
    const names = status.pnames || [];
    const vals = status.pvals || [];
    for (let i = 0; i < names.length && i < 6; i++) {
        const y = 16 + i * 8;
        print(2, y, "K" + (i + 1) + " " + names[i], 1);
        const v = String(vals[i] !== undefined ? vals[i] : "");
        print(settingValueX(v), y, v, 1);
        if (status.touch && status.touch.knob === i + 1) draw_rect(0, y - 2, 128, 7 + 4, 1);
    }
    const st = status.loop_state || 0;
    const mixPct = Math.round((status.loop_mix || 0) * 100);
    let s;
    if (st === 1) s = "recording...";
    else if (st === 2) s = "rdy m" + mixPct + "% " + (status.loop_len || 0) + "/" + (status.loop_pos || 0);
    else if (status.loop_armed) s = "waiting for bar 1";
    else s = "not recorded";
    print(2, 56, s, 1);
}

function drawPatchSelect() {
    /* 押しっぱなし (PATCH SELECT) もラッチ (PATCH MODE) も表示は "Patch Mode" に統一 (v1.8.8) */
    const title = "Patch Mode";
    print(2, 0, title, 2);
    const clk = tempoLabel();
    print(rightX(clk), 0, clk, 1);

    /* ゲージ左に "P**" (旧 "AMT" の位置)。ゲージの寸法は変えない */
    print(2, 8, patchLabel(), 1);
    drawAmtGauges(8, 100);

    /* Looper の Mix ゲージは画面の一番下に置く (下記 drawRowSummary の後)。 */
    const loopOn = (status.loop_state || 0) !== 0;

    /* 走行中は録音モードを表示する。
     *   Rec OFF … Step Rec / Rec ON … Punch-In Rec
     * 停止中は Toggle / Punch-In。 */
    /* モードの表示:
     *   Punch-In Rec … Rec+Play で入る録音モード
     *   Step Rec     … 走行中 & Rec ON (ステップに置いていく)
     *   Pattern Sel  … 走行中 & Rec OFF (STEPでパターン選択)
     *   Audition     … 停止中 & Rec ON (STEP押しっぱなしで試聴)
     * 停止中でRec OFFなら従来の Toggle / Punch-In。 */
    /*   Punch-In Rec … Rec+Play で入る録音モード
     *   Step Rec     … 走行中 & Rec ON
     *   停止中 & Punch-In … STEP押しっぱなしで試聴できる (Audition)
     * それ以外は Toggle / Punch-In。 */
    let bh;
    if (status.punch_rec) bh = "Punch-In Rec";
    else if (status.seq_run && status.seq_rec) bh = "Step Rec";
    else if (!status.seq_run && status.behaviour === 1) bh = "Punch-In";
    else bh = (status.behaviour === 1) ? "Punch-In" : "Toggle";
    print(2, 17, "Behaviour: ", 1);
    /* Punch-In / Punch-In Rec のときだけ、モード名を白黒反転して Toggle と見分けやすくする (v1.9.15)。
     * 反転の範囲は文字の周囲 1 ドットまで。画面全体の反転 (v1.9.14) は液晶に縦横の線が出たため取りやめた。
     * print(…, 0) で黒い文字が描ける (v1.9.14 に実機で確認)。
     * 【重要】Schwung のフォントは文字ごとに幅を詰めたプロポーショナル。位置と幅は text_width() の実幅で決める
     * (1 文字 6 ドットで数えると、右の余白が 4〜5 ドットになった。v1.9.15 の実機) */
    const tw = (t) => (typeof text_width === "function") ? text_width(t) : t.length * 6;   /* 末尾の字間 1 ドット込み */
    /* "Behaviour: " の直後から、さらに 4 ドット詰める (v1.9.18、ユーザー指定。":" の右の空きが 7 → 3 ドット) */
    const bhX = 2 + tw("Behaviour: ") - 4;
    /* "Punch-In Rec" は "Punch-In" と "Rec" を別々に描き、間を 4 ドットに詰める (v1.9.17)。
     * v1.9.18 でふつうの空白でも収まるようになったが、**この詰め方だと反転の箱の右端 (x=123) が
     * FX Amount ゲージの右端とそろうので、あえてこのままにしている** (ユーザー確認済み。変えないこと) */
    const parts = (bh === "Punch-In Rec") ? ["Punch-In", "Rec"] : [bh];
    const GAP = 4;
    const xs = []; let x = bhX;
    for (const t of parts) { xs.push(x); x += (tw(t) - 1) + GAP; }
    const inkW = x - GAP - bhX;                         /* 文字の実幅 (末尾の字間を除く) */
    const inv = (bh === "Punch-In" || bh === "Punch-In Rec");
    if (inv) fill_rect(bhX - 1, 17 - 1, inkW + 2, 7 + 2, 1);   /* 文字の実幅 + 周囲 1 ドット */
    for (let i = 0; i < parts.length; i++) print(xs[i], 17, parts[i], inv ? 0 : 1);

    /* Behaviour の下に行サマリ。行間を 1 ドット詰めて (9 → 8)、
     * 一番下に Looper の Mix ゲージを置く余地を作る。
     * RGB値と (thru) はパッドを見れば分かるので出さない。 */
    /* View > Mode が Normal 以外: ここから下は波形 / オシロスコープ / スペクトラムだけ
     * (行サマリ、"M: Manual"、"!Not saved!" は出さない。ユーザー指定)。
     * v1.13.0: Looper の Mix ゲージは FX Name のときと同じ条件・同じ位置で出し、View はその分だけ縦を縮める (ユーザー指定) */
    if (status.view | 0) { drawView(inv, loopOn); if (loopOn) drawLoopMix(); return; }
    drawRowSummary(25, 8);

    /* Looper の Mix ゲージ。録音中か録音済みのときだけ、画面の一番下に出す。
     * FX Amount ゲージより細くてよい。 */
    if (loopOn) {
        drawLoopMix();
    } else {
        /* Looper を使っていないときは Edit Mode と同じく左下に導線 (v1.9.43、ユーザー指定)。
         * v1.9.44: 上の行 (4 行目、y=49〜55) と 1 ドット空けるため y=57 (Looper のゲージと同じ高さ) */
        print(2, 57, "M: Manual", 1);
        drawNotSaved(57);
    }
}

/* 各行の FX 名と Mute 状態。Edit Mode と Patch Select/Mode で共用する。
 * 範囲(開始〜終了の列)はパッドを見れば分かるので出さない。
 * Mute は FX 名の長さに左右されないよう右寄せで固定表示する。 */
/* 「N:名前」の行の x (v1.9.44 で共通化、ユーザー指定)。行は 1 ドット字下げ (base = 3)、
 * "1" だけ字幅が 3 ドットと細く ":" 以降が 2 ドット左へずれるので、"1:" で始まる行だけさらに 2 ドット右へ (コロンの位置を揃える)。
 * 今後「N:…」の一覧を出すときもこれを使う (ユーザー指定: 同じような表示には横並びで適用する) */
function numberedRowX(label, base) {
    const b = (base === undefined) ? 3 : base;
    return /^1:/.test(String(label)) ? b + 2 : b;
}

function drawRowSummary(top, step) {
    if (!status.rows) return;
    const h = step || 9;
    for (let r = 0; r < 4; r++) {
        const row = status.rows[r];
        if (!row) continue;
        const y = top + r * h;
        const hl = status.edit_row === r ? 2 : 1;
        /* 行サマリは 1 ドット字下げ (x=3)。"1" だけ字幅が 3 ドットと細く ":" 以降が 2 ドット左へずれるので、
         * 1 行目だけさらに 2 ドット右へ (v1.9.18、ユーザー指定)。Mute の位置はそのまま */
        const label = (r + 1) + ":" + row.fx;
        print(numberedRowX(label), y, label, hl);
        if (status.mutes && status.mutes[r]) print(128 - 4 * 6 - 2, y, "Mute", hl);
    }
}

/* "!Not saved!" (SPEC §7): Factory バンクを読み取り専用で開いている間、最下段に右寄せで出す (y=57。Edit Mode / Patch Mode 共通)。
 * 出すのは Edit Mode (行を編集していない) と Patch Mode (Looper 未使用) だけ */
function drawNotSaved(y) {
    if (!status.bank_ro) return;
    const t = "!Not saved!";
    const w = (typeof text_width === "function") ? text_width(t) : t.length * 6;
    print(128 - w, y, t, 1);
}

function drawMain() {
    // ヘッダ: 旧 "P**" の位置に "Edit Mode"、BPM は右端ギリギリ (余白なし)
    /* 2倍サイズだと BPM と重なる (110px + 54px > 128px) ので等倍にする */
    print(2, 0, "Edit Mode", 1);
    const clk = tempoLabel();
    print(rightX(clk), 0, clk, 1);

    // ゲージ行: 旧 "AMT" の位置にパッチ番号。ゲージ寸法は v0.54.1 のまま
    print(2, 8, patchLabel(), 1);
    drawAmtGauges(8, 100);

    drawRowSummary(18);

    // フッタ
    if (status.edit_row >= 0) {
        const ep = status.edit_end === 0 ? "START" : "END";
        let t = "EDIT " + ep;
        if (status.touch) {
            t += " K" + status.touch.knob + "=" + status.touch.value;
        } else if (status.pnames && status.pnames.length) {
            t += " " + status.pnames.join("/");
        }
        print(2, 57, t.slice(0, 30), 2);
    } else {
        if (SHOW_SYNC_DEBUG && syncDiag) {
            print(2, 57, "e" + syncDiag.err.toFixed(2) +
                        " mx" + syncDiag.errmax.toFixed(2) +
                        " fps" + syncFps.toFixed(0), 2);
            return;
        }
        if (SHOW_MIDI_DEBUG) { print(2, 56, "midi: " + lastMidiSeen, 2); return; }
        /* 操作説明はヘルプ画面へ集約したので、ここは導線だけ置く */
        print(2, 56, SHOW_LED_DEBUG
            ? ("trk=" + TRACK_LED_MODE + " on=" + TRACK_LED_ON)
            : "M: Manual", 1);
        drawNotSaved(57);   /* v1.10.0: Patch Mode と同じ y=57 に揃える (ユーザー仕様) */
    }
}

/* ---- OSC 音量オフセットの表示 (v1.9.38) ----
 * + / − で変えると DSP の osc_vol_seq が増える。変わってから 1 秒だけ、画面中央に
 * 「OSC / Sample」「Volume Adjust: +3dB」を重ねて出す。読みやすいよう黒 → 白 → 黒の 3 重の枠で囲む。 */
const OSC_VOL_SHOW_MS = 1000;
let oscVolSeq = -1;
let oscVolUntil = 0;
function oscVolText(db) { return db === 0 ? "0dB" : (db > 0 ? "+" + db + "dB" : db + "dB"); }
function drawOscVolOverlay() {
    const tw = (t) => (typeof text_width === "function") ? text_width(t) : t.length * 6;
    const l1 = "OSC / Sample";
    const l2 = "Volume Adjust: " + oscVolText(status.osc_vol | 0);
    /* v1.9.39: 枠と「Volume Adjust: 」の位置は値によらず固定。とりうる全ての値 (-16〜+9dB。v1.13.1 で上限を +6 → +9) のうち
     * 最も幅の広い文字列で枠の幅と 2 行目の左端を決め、値はラベルの直後に左詰めで描く */
    let w2max = 0;
    for (let d = -16; d <= 9; d++) w2max = Math.max(w2max, tw("Volume Adjust: " + oscVolText(d)) - 1);
    const w1 = tw(l1) - 1;                                   /* 末尾の字間を除いた実幅 */
    const inner = Math.max(w1, w2max);
    const w = inner + 8, h = 7 * 2 + 3 + 8;                  /* 文字 2 行 (7px + 行間 3px) + 枠 */
    const x0 = Math.floor((128 - w) / 2), y0 = Math.floor((64 - h) / 2);
    fill_rect(x0, y0, w, h, 0);                              /* 外側の黒い枠 (と中の地) */
    draw_rect(x0 + 1, y0 + 1, w - 2, h - 2, 1);              /* 白い枠 */
    /* 白枠の内側は 1px 以上あけて文字 = 内側の黒い枠 */
    print(x0 + Math.floor((w - w1) / 2), y0 + 4, l1, 1);
    print(x0 + Math.floor((w - w2max) / 2), y0 + 4 + 10, l2, 1);
}

/* 画面中央の枠付きの箱 (drawOscVolOverlay と同じ黒 → 白 → 黒の 3 重枠)。lines = 中央寄せの文字の行。
 * buttons があれば最下段に並べ、sel 番目を白黒反転する (文字 + 周囲 1 ドット) */
function drawBoxOverlay(lines, buttons, sel) {
    const tw = (t) => (typeof text_width === "function") ? text_width(t) : t.length * 6;
    const ink = (t) => tw(t) - 1;
    const rows = lines.filter((t) => t !== "");
    const gap = 12;                                          /* ボタンどうしの間 */
    let inner = 0;
    for (const t of rows) inner = Math.max(inner, ink(t));
    let bw = 0;
    if (buttons) { for (const t of buttons) bw += ink(t); bw += gap * (buttons.length - 1); inner = Math.max(inner, bw); }
    const nrow = rows.length + (buttons ? 1 : 0);
    const w = Math.min(128, inner + 8), h = nrow * 7 + (nrow - 1) * 3 + (buttons ? 2 : 0) + 8;
    const x0 = Math.floor((128 - w) / 2), y0 = Math.floor((64 - h) / 2);
    fill_rect(x0, y0, w, h, 0);
    draw_rect(x0 + 1, y0 + 1, w - 2, h - 2, 1);
    let y = y0 + 4;
    for (const t of rows) { print(x0 + Math.floor((w - ink(t)) / 2), y, t, 1); y += 10; }
    if (buttons) {
        y += 2;
        let x = x0 + Math.floor((w - bw) / 2);
        for (let i = 0; i < buttons.length; i++) {
            if (i === sel) { fill_rect(x - 1, y - 1, ink(buttons[i]) + 2, 9, 1); print(x, y, buttons[i], 0); }
            else print(x, y, buttons[i], 1);
            x += ink(buttons[i]) + gap;
        }
    }
}
/* 命名画面 (v1.10.0 Phase 4、SPEC §6)。status.name = { t: 見出し, s: 入力中の名前, lbl: ページの名前, k: 26 セルの文字, cur: カーソルのセル }。
 *   y=0  見出し (左) / ページの名前 (右)
 *   y=9  入力中の名前 + "_"
 *   y=17 区切り線
 *   その下 8 列 × 4 行 (1 セル 16×11、文字は中央)。セル 26 = "..." / 27〜29 = space (3 セル分、実線の枠) / 30 = "<-" / 31 = "OK"
 * カーソルのセルは白黒反転 (セルの大きさだけ塗る) */
const NAME_ROW_Y = [20, 31, 42, 53];
function drawNaming() {
    const n = status.name;
    const tw = (t) => (typeof text_width === "function") ? text_width(t) : t.length * 6;
    const ink = (t) => tw(t) - 1;
    const keys = String(n.k || "");
    const cur = n.cur | 0;
    print(2, 0, String(n.t || ""), 1);
    const lbl = String(n.lbl || "");
    print(128 - ink(lbl) - 2, 0, lbl, 1);
    print(2, 9, String(n.s || "") + "_", 1);
    fill_rect(0, 17, 128, 1, 1);
    /* 1 つのキー: x0 から幅 w のセルの中央に label。sel なら白黒反転 */
    const key = (x0, w, y, label, sel) => {
        const x = x0 + Math.floor((w - ink(label)) / 2);
        if (sel) { fill_rect(x0, y - 2, w, 11, 1); print(x, y, label, 0); }
        else print(x, y, label, 1);
    };
    for (let i = 0; i < 26; i++) {
        const c = keys.charAt(i);
        if (!c || c === " ") continue;                       /* 空のセル */
        key((i % 8) * 16, 16, NAME_ROW_Y[i >> 3], c, i === cur);
    }
    const y4 = NAME_ROW_Y[3];
    key(32, 16, y4, "...", cur === 26);
    if (cur !== 27) draw_rect(48, y4 - 2, 48, 11, 1);        /* space の輪郭 (実線)。カーソルがあるときは全体を反転 */
    key(48, 48, y4, "space", cur === 27);
    key(96, 16, y4, "<-", cur === 30);
    key(112, 16, y4, "OK", cur === 31);
}

/* 確認ダイアログ (Cancel / OK) と通知 (v1.10.0 Phase 3、SPEC §7)。status.dlg = { t: 1 確認 / 2 通知, sel, msg: [3 行] } */
function drawDialog() {
    const d = status.dlg;
    if (!d) return;
    const msg = (d.msg || []).map(String);
    if (d.t === 1) drawBoxOverlay(msg, ["Cancel", "OK"], d.sel ? 1 : 0);
    else drawBoxOverlay(msg, ["OK"], 0);
}

/* ---- スクリーンリーダー (v1.14.0。Schwung のカタログの掲載条件) ----
 * 画面が変わったとき・カーソルが動いたとき・値が変わったときに、その内容を host_send_screenreader() へ送る
 * (Schwung 側で読み上げが有効なときだけ声になる)。shared/screen_reader.mjs の announce() と同じ判定だが、
 * 古い Schwung に無い関数でモジュールの読み込みごと失敗しないよう、import せずここに書いている。
 * 値はノブを回している間ずっと変わるので、SR_SETTLE_MS のあいだ変化が止まってから読む */
const SR_SETTLE_MS = 250;
let srPrev = null;                 /* 前回の状態 (画面ごとの「読む文」) */
let srPending = "", srPendingAt = 0;
function srSay(text) {
    if (!text) return;
    try {
        if (typeof shadow_get_display_mode === "function" && shadow_get_display_mode() !== 1) return;
        if (typeof host_send_screenreader === "function") host_send_screenreader(String(text));
        else if (typeof host_announce_screenreader === "function") host_announce_screenreader(String(text));
    } catch (e) {}
}
function srRows() {
    const rows = status.rows || [];
    const out = [];
    for (let r = 0; r < rows.length && r < 4; r++) {
        const fx = rows[r] && rows[r].fx;
        out.push("Row " + (r + 1) + " " + ((fx && fx !== "-") ? fx : "empty"));
    }
    return out.join(", ");
}
function srBehaviour() {
    if (status.punch_rec) return "Punch-In Rec";
    if (status.seq_run && status.seq_rec) return "Step Rec";
    return (status.behaviour === 1) ? "Punch-In" : "Toggle";
}
/* いまの画面を { screen: 画面が変わったら読む文, item: カーソルが動いたら読む文, value: 止まってから読む文 } にする */
function srDescribe() {
    const names = status.pnames || [], vals = status.pvals || [];
    const pv = (i) => (i >= 0 && i < names.length) ? (String(names[i]) + ((vals[i] !== undefined && String(vals[i]) !== "") ? ": " + String(vals[i]) : "")) : "";
    const tk = status.touch ? ((status.touch.knob | 0) - 1) : -1;
    const patch = "Patch " + (((status.view_patch >= 0) ? status.view_patch : (status.patch | 0)) + 1);
    if (status.help) return { screen: "Manual. The same text is in Schwung Help, under Modules", item: "", value: "" };
    if (status.sys_menu && status.dlg) {
        const d = status.dlg, msg = (d.msg || []).map(String).filter((x) => x).join(" ");
        return { screen: msg, item: (d.t === 1) ? (d.sel ? "OK" : "Cancel") : "OK", value: "" };
    }
    if (status.sys_menu && status.name) return { screen: String(status.name.t || "Name"), item: "", value: String(status.name.s || "") };
    if (status.list && status.list.items) {
        const l = status.list, sel = (typeof l.sel === "number") ? l.sel : (l.cur - (l.first || 0));
        return { screen: l.title ? String(l.title) : "Sample list", item: String(l.items[sel] !== undefined ? l.items[sel] : ""), value: "" };
    }
    if (status.sys_menu) {
        const sys = status.sys || [0, 0, 0, 0], cur = sys[2] | 0;
        const head = (sys[0] | 0) === 0 ? "System Settings" : ((sys[4] | 0) ? "Line-In Gate" : String(SYS_CATS[sys[1] | 0] || "System Settings"));
        return { screen: head, item: String(names[cur] !== undefined ? names[cur] : ""), value: String(vals[cur] !== undefined ? vals[cur] : "") };
    }
    if (status.loop_set) return { screen: "Looper Settings", item: (tk >= 0) ? String(names[tk] || "") : "", value: (tk >= 0) ? String(vals[tk] || "") : "" };
    if (status.ka >= 0) return { screen: "Knob Assign, patch " + ((status.ka | 0) + 1), item: (tk >= 0) ? String(names[tk] || "") : "", value: (tk >= 0) ? String(vals[tk] || "") : "" };
    if (status.fxsel_row >= 0) {
        const i = status.fxsel_idx | 0, list = fxNames || [];
        return { screen: "FX Select, row " + ((status.fxsel_row | 0) + 1), item: (i <= 0) ? "None" : String((list[i - 1] && list[i - 1].n) || ""), value: "" };
    }
    if (status.patch_mode || status.shift) {
        let lp = "";
        if ((status.loop_state | 0) === 1) lp = "Looper recording";
        else if ((status.loop_state | 0) === 2) lp = "Loop of " + (status.loop_bars || 1) + " bars";
        return { screen: (status.patch_mode ? "Patch Mode, " : "Patch select, ") + patch + ", " + srRows(), item: patch,
                 value: [srBehaviour(), status.seq_run ? "playing" : "stopped", lp].filter((x) => x).join(", ") };
    }
    if (status.edit_row >= 0) return { screen: "Morph Edit, row " + ((status.edit_row | 0) + 1) + ", " + (status.edit_end ? "End" : "Start"),
                                       item: (tk >= 0) ? String(names[tk] || "") : "", value: (tk >= 0) ? String(vals[tk] || "") : "" };
    if (status.common_row >= 0) return { screen: "Common Edit, row " + ((status.common_row | 0) + 1),
                                         item: (tk >= 0) ? String(names[tk] || "") : "", value: (tk >= 0) ? String(vals[tk] || "") : "" };
    return { screen: "Edit Mode, " + patch + ", " + srRows(), item: patch, value: status.seq_run ? "playing" : "" };
}
function srUpdate() {
    if (!status) return;
    let d;
    try { d = srDescribe(); } catch (e) { return; }
    const now = Date.now();
    if (!srPrev) { srPrev = d; srSay("Freaky Tweaker. " + d.screen); return; }   /* 起動直後 */
    const kind = (x) => x.screen.split(",")[0];
    if (kind(d) !== kind(srPrev)) {
        /* 画面が変わった: 画面の名前と、いまのカーソル・値をまとめて読む */
        srSay([d.screen, d.item, d.value].filter((x) => x).join(". "));
        srPending = "";
    } else if (d.screen !== srPrev.screen && d.item === srPrev.item) {
        srSay(d.screen); srPending = "";                       /* 同じ画面のまま中身 (行の FX や Start / End) が変わった */
    } else if (d.item !== srPrev.item) {
        srSay([d.item, d.value].filter((x) => x).join(": ")); srPending = "";
    } else if (d.value !== srPrev.value) {
        srPending = d.value; srPendingAt = now;                /* 値は止まってから */
    }
    if (srPending && now - srPendingAt >= SR_SETTLE_MS) { srSay(srPending); srPending = ""; }
    /* バンクの完了メッセージと OSC の音量 */
    const done = status.bank_done ? String(status.bank_done) : "";
    if (done && done !== srPrev.done) srSay(done);
    d.done = done;
    const ov = (typeof status.osc_vol_seq === "number") ? status.osc_vol_seq : -1;
    if (srPrev.ov !== undefined && srPrev.ov >= 0 && ov !== srPrev.ov) srSay("Volume Adjust: " + oscVolText(status.osc_vol | 0));
    d.ov = ov;
    srPrev = d;
}

globalThis.tick = function () {
    pollLineIn();
    flushMidiToDsp();
    poll();

    if (status) {
        /* CC LED (Shift / トラック / ノブリング) を先に送る。
         * シム側のドレインはノートLEDを先に流すため、パッドを大量に送ると
         * CC LEDが後回しにされて届かなくなることがある。 */
        updateShiftLed(!!status.patch_mode);
        updatePlayLed(!!status.seq_run, !!status.play_armed);
        updateRecLed(!!status.seq_rec, !!status.punch_rec);
        /* Loop ボタン: 未録音 = 点灯 / 録音中 = 速い点滅 / 録音済み = 遅い点滅 */
        try {
            const st = status.loop_state || 0;
            let v;
            if (st === 0 && status.loop_armed)
                v = ((Date.now() / 200) & 1) === 0 ? WhiteLedBright : WhiteLedOff;  /* 予約中 */
            else if (st === 0) v = WhiteLedBright;                              /* 未録音 */
            else if (st === 1) v = ((Date.now() / 80) & 1) === 0 ? WhiteLedBright : WhiteLedOff;   /* 録音中 */
            else               v = ((Date.now() / 400) & 1) === 0 ? WhiteLedBright : WhiteLedOff;  /* 録音済み */
            if (v !== loopLedSent) {
                loopLedSent = v;
                setButtonLED(MoveLoop, v, true);
            }
            if (st !== 0 || status.loop_armed) needsRedraw = true;   /* 点滅を続ける */
        } catch (e) {}

        /* テンポ LED (Step6 の下)。DSP が拍を判定し、status の beat_n (点灯回数) が
         * 増えた瞬間に点灯 → 次のティックで消灯する。
         * UI のポーリングは 20ms (v1.12.0。それまでは 80ms) なので厳密な 10ms にはできないが、
         * 「短く光る」感じは出る。 */
        try {
            const n = status.beat_n | 0;
            if (n !== lastBeatN) {
                lastBeatN = n;
                setButtonLED(BEAT_LED_CC, WhiteLedBright, true);
                beatLedOffAt = Date.now() + 10;
            } else if (beatLedOffAt > 0 && Date.now() >= beatLedOffAt) {
                beatLedOffAt = 0;
                setButtonLED(BEAT_LED_CC, WhiteLedOff, true);
            }
            if (beatLedOffAt > 0) needsRedraw = true;   /* 消灯のために次のティックを促す */
        } catch (e) {}

        /* ヘルプ表示中は Mute を点滅させる (ラッチ式なので状態が分かるように) */
        try {
            const on = status.help ? ((Date.now() / 300) & 1) === 0 : false;
            setButtonLED(MoveMute, on ? WhiteLedBright : WhiteLedOff, true);
        } catch (e) {}
        if (status.help) needsRedraw = true;
        if (status.punch_rec) needsRedraw = true;   /* 点滅を回すため */
        updateTrackLeds(status.mutes);
        updateKnobLeds();
        /* パッド(ノート)LEDはその後 */
        pollLeds();
        pollSteps();
        pollSync();
        /* 点滅表示中は常に再描画してLEDと表示を追従させる */
        /* ヘルプ中はスクロールに追従させるため常に再描画する */
        /* Momentary 中は Session が点滅するので描き直しを続ける */
        if (status.patch_mode || status.shift || status.edit_row >= 0 || status.common_row >= 0 || status.help ||
            status.list || status.sys_menu || status.loop_set || status.ka >= 0 || status.bank_q || status.bank_done) needsRedraw = true;
        /* OSC 音量: 値が変わったら 1 秒表示 (起動直後の最初の値は表示しない) */
        if (typeof status.osc_vol_seq === "number") {
            if (oscVolSeq >= 0 && status.osc_vol_seq !== oscVolSeq) oscVolUntil = Date.now() + OSC_VOL_SHOW_MS;
            oscVolSeq = status.osc_vol_seq;
        }
        if (oscVolUntil > 0) needsRedraw = true;      /* 表示中と、消す瞬間の描き直し */
    }

    srUpdate();     /* スクリーンリーダー (描き直しの有無によらず、状態が変わったら読む) */

    if (!needsRedraw) return;
    needsRedraw = false;
    clear_screen();
    if (!status) {
        print(2, 2, "Freaky Tweaker ...", 1);
        // --- 診断表示: DSPロード切り分け用 (v0.2.1-debug) ---
        print(2, 14, "ping:" + diag.ping, 1);
        print(2, 24, "status:" + diag.rawType + " len:" + diag.rawLen, 1);
        if (diag.err) print(2, 34, "err:" + diag.err, 2);
        print(2, 50, "pong = DSP ok", 1);
        print(2, 58, "null = no DSP", 1);
        return;
    }
    /* 起動直後はスプラッシュ。1秒経つか、画像が使えなければ通常画面へ。 */
    if (!splashDead && Date.now() < splashUntil) {
        if (drawSplash()) { needsRedraw = true; return; }
    }
    /* ヘルプはどの画面からでも開ける。内容は helpKind() が画面ごとに選ぶ。 */
    if (status.help) { drawHelp(); return; }
    if (status.sys_menu && status.name) drawNaming();
    else if (status.list) drawSampleList();
    else if (status.sys_menu) drawSystemMenu();
    else if (status.loop_set) drawLooperSettings();
    else if (status.ka >= 0) drawKnobAssign();
    else if (status.fxsel_row >= 0) drawFxSelect();
    else if (status.patch_mode || status.shift) drawPatchSelect();
    else if (status.edit_row >= 0 || status.common_row >= 0) drawEdit();
    else drawMain();
    /* 確認ダイアログ / 通知は System Settings の上に重ねる */
    if (status.sys_menu && status.dlg) drawDialog();
    /* 走行中のバンクのロード待ち: 切り替わる瞬間まで出しっぱなし (SPEC §5)。ダイアログが出ている間はそちらを優先 */
    else if (status.bank_q) drawBoxOverlay(["Bank load queued"], null, -1);
    /* 完了メッセージ "Bank Loaded!" / "Bank Saved!" / "Bank Renamed!" / "Bank Deleted!" (同じ箱。DSP が出している間だけ届く) */
    else if (status.bank_done) drawBoxOverlay([String(status.bank_done)], null, -1);
    if (oscVolUntil > 0) {
        if (Date.now() < oscVolUntil) drawOscVolOverlay();
        else oscVolUntil = 0;
    }
};

globalThis.onMidiMessageInternal = function (data) {
    const type = data[0] & 0xF0;
    const d1 = data[1];
    /* パッド(ノート d1>=10)はshimがDSPへ直接配送済み → 転送しない(二重防止)。
     * CCとノブタッチ(note<10)のみ転送する。 */
    if (SHOW_MIDI_DEBUG) {
        const kind = type === 0xB0 ? "CC" : (type === 0x90 ? "On" : (type === 0x80 ? "Off" : "?"));
        lastMidiSeen = kind + d1 + "=" + data[2];
        needsRedraw = true;
    }
    if (type === 0xB0 || ((type === 0x90 || type === 0x80) && d1 < 10)) {
        queueMidiToDsp(data[0], data[1], data[2]);
    }
    lastPoll = 0; /* 表示追従を即時化 */
};

globalThis.onMidiMessageExternal = function (data) {
    lastPoll = 0;
};

globalThis.onUnload = function () {
    clearPadLeds();
    // DSPのdestroyで自動保存されるためここでは何もしない
};
