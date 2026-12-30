/* harness.mjs — ui.js をスタブ環境で実行し、各画面状態で例外が出ないか検証する。
 *
 * ui.js の関数定義漏れや undefined 参照は、実機では「起動直後に落ちる」という
 * 形でしか現れず原因が分かりにくい (v0.18で実際に発生: bpmLabel の定義を
 * 置換ミスで消していた)。ここで全画面パターンを描画して事前に捕まえる。
 *
 *   node test/ui/harness.mjs <ui.jsのコピー>
 */
globalThis.clear_screen = () => {};
/* 画面は128x64px、1文字6px。はみ出しはその場で失敗させる。
 * 実機だと文字が切れるだけで気づきにくいため。 */
globalThis.__overflow = [];
/* スプラッシュ画像は「使えない」ことにして、即座に通常画面へ進める。
 * 1 を返すと 1 秒間スプラッシュに留まり、各画面の描画が走らないまま
 * 「ok」になってしまう (v1.7 で drawSampleList の定義漏れを見逃した原因)。 */
globalThis.draw_image = () => 0;
globalThis.print = (x, y, t, s, col) => {
  if (typeof t !== "string") throw new Error("print got " + typeof t);
  globalThis.__prints.push([x, y, t, s]);
  /* 実機の文字幅 (プロポーショナル) で右端を測る。最後の文字の後ろの字間 1 ドットは切れても見えない (v1.9.17) */
  const w = x + globalThis.text_width(t) - 1;
  if (w > 128) globalThis.__overflow.push(`x=${x} w=${w} "${t}"`);
  if (y > 57 && !globalThis.__allow_bottom) globalThis.__overflow.push(`y=${y} (下端超過) "${t}"`);
};
globalThis.__rects = [];
globalThis.draw_rect = (x, y, w, h, v) => { globalThis.__rects.push([x, y, w, h, v]); };
/* Schwung の画面フォント (scripts/generate_font.py の 5x7) を実幅に詰めたときの各文字の幅。字間は 1 ドット。
 * 実機の font.png はこれを詰めて使う (プロポーショナル)。v1.9.16 で実機の余白と一致を確認 */
const GLYPH_W = {" ": 5, "!": 1, "\"": 3, "#": 5, "$": 5, "%": 5, "&": 5, "'": 2, "(": 3, ")": 3, "*": 5, "+": 5, ",": 2, "-": 5, ".": 2, "/": 5, "0": 5, "1": 3, "2": 5, "3": 5, "4": 5, "5": 5, "6": 5, "7": 5, "8": 5, "9": 5, ":": 2, ";": 2, "<": 4, "=": 5, ">": 4, "?": 5, "@": 5, "A": 5, "B": 5, "C": 5, "D": 5, "E": 5, "F": 5, "G": 5, "H": 5, "I": 3, "J": 5, "K": 5, "L": 5, "M": 5, "N": 5, "O": 5, "P": 5, "Q": 5, "R": 5, "S": 5, "T": 5, "U": 5, "V": 5, "W": 5, "X": 5, "Y": 5, "Z": 5, "[": 3, "\\": 5, "]": 3, "^": 5, "_": 5, "`": 3, "a": 5, "b": 5, "c": 4, "d": 5, "e": 5, "f": 5, "g": 5, "h": 5, "i": 3, "j": 4, "k": 4, "l": 3, "m": 5, "n": 5, "o": 5, "p": 5, "q": 5, "r": 5, "s": 5, "t": 5, "u": 5, "v": 5, "w": 5, "x": 5, "y": 5, "z": 5, "{": 3, "|": 1, "}": 3, "~": 5};
globalThis.text_width = (t) => { let w = 0; for (const c of t) w += (GLYPH_W[c] !== undefined ? GLYPH_W[c] : 5) + 1; return w; };
globalThis.__tw_ink = (t) => globalThis.text_width(t) - 1;   /* 末尾の字間を除いた実幅 */

/* 白黒反転の検査用: 白い塗りつぶしと、print の色を記録する (v1.9.15) */
globalThis.__fills = []; globalThis.__prints = [];
globalThis.fill_rect = (x, y, w, h, v) => { if (v) globalThis.__fills.push([x, y, w, h]); };
globalThis.move_midi_internal_send = () => {};
globalThis.host_line_in_connected = () => true;

let store = {};
globalThis.host_module_set_param = (k,v) => { store[k]=v; };

const STATUS = {
  patch: 0, amount: 0.42, bpm: 128.0, clock: 0,
  edit_row: -1, edit_end: -1, fxsel_row: -1, fxsel_idx: 0,
  touch: null, pnames: [], pvals: [], pnorm: [],
  patch_mode: 0, shift: 0, shift_key: 0, modified: 0, col: [49,173,255],
  patch_active: 1, behaviour: 0, line_in: 1, clock_out: 0, view_patch: 0,
  seq_run: 0, seq: 0, seq_step: 0, swing: 0.5, oneshot: -1, oneshot_pending: -1, sel_patch: 0,
  seq_rec: 0, punch_rec: 0, help: 0, nudge: 0, bpm_auto: 0, show_swing: 0, help_scroll: 0,
  mutes: [0,0,0,0],
  rows: [
    {fx:"DRY", mode:"send", start:-1, end:-1},
    {fx:"Filter", mode:"send", start:0, end:7},
    {fx:"-", mode:"send", start:-1, end:-1},
    {fx:"TapeStop", mode:"send", start:2, end:6},
  ],
};
let variant = STATUS;
globalThis.host_module_get_param = (k) => {
  if (k === "ping") return "pong";
  if (k === "status") return JSON.stringify(variant);
  if (k === "leds") return new Array(32).fill(0).join(",");
  if (k === "steps") return new Array(16).fill(0).join(",");
  if (k === "syncdiag") return JSON.stringify({err:0,errmax:0,pos:0,beat:0,blocks:10,frames:1280,bpm:120});
  if (k === "view") return globalThis.__view || "";
  if (k === "fx_list") return JSON.stringify(["Filter","BitCrush","Saturat"]);
  return null;
};

await import(process.argv[2]);

globalThis.init();
let failures = 0;
/* v1.9.40: ヘルプのスクロールバー。画像版のヘルプでは右端 x=127 に 1x8 ドット (v1.9.41 で 3 → 8) の白いバーだけを描き、
 * 一番上で y=0、一番下 (help_max_scroll = 画像の高さ - 64) で y=56、その間は比例。テキスト版には出さない。
 * ヘルプ画像は「使えない」と一度判定されると覚えられるので、他の場面より先に検査する */
{
  const fs = await import("fs");
  const src = fs.readFileSync(process.argv[2], "utf8");
  const H = {};
  for (const m of src.matchAll(/"help_([a-z]+)_(en|ja)\.png",\s*h:\s*(\d+)/g)) H[m[1] + ":" + m[2]] = +m[3];
  const KINDS = { main: {}, fxsel: { fxsel_row: 1, fxsel_idx: 3 }, morph: { edit_row: 1, edit_end: 0 }, common: { common_row: 1 },
                  patch: { patch_mode: 1, seq_run: 0 }, playing: { patch_mode: 1, seq_run: 1 },
                  /* v1.10.0: System Settings を開いているときはその説明 (下に Common 画面が残っていても) */
                  system: { sys_menu: 1, sys: [0, 0, 0, 0], common_row: 1, pnames: ["File", "Audio", "View", "MIDI", "Sequencer"], pvals: ["", "", "", "", ""] } };
  const saveImg = globalThis.draw_image;
  let imgCalls = [];
  globalThis.draw_image = (path, x, y, w, v) => { imgCalls.push([path, x, y]); return path.indexOf("splash") < 0 ? 1 : 0; };
  let bad = [], n = 0, extra = [];
  for (const [kind, over] of Object.entries(KINDS)) {
    for (const [lang, li] of [["en", 0], ["ja", 1]]) {
      const h = H[kind + ":" + lang], mx = h - 64;
      for (const [sc, wantY] of [[0, 0], [mx, 56], [Math.round(mx / 2), Math.round(0.5 * 56)], [8, Math.round(8 / mx * 56)], [mx - 8, Math.round((mx - 8) / mx * 56)]]) {
        variant = Object.assign({}, STATUS, over, { help: 1, help_lang: li, help_scroll: sc });
        for (let i = 0; i < 2; i++) { globalThis.tick(); await new Promise(r => setTimeout(r, 90)); }
        globalThis.__fills = []; imgCalls = []; globalThis.tick();
        const bars = globalThis.__fills.filter(f => f[0] >= 126);
        const img = imgCalls.find(c => c[0].indexOf("help_" + kind + "_" + lang) >= 0);
        n++;
        const ok = img && img[2] === -sc && bars.length === 1 && bars[0][0] === 127 && bars[0][1] === wantY && bars[0][2] === 1 && bars[0][3] === 8 &&
                   +store.help_max_scroll === mx;
        if (!ok) bad.push(`${kind}/${lang} sc=${sc}: bars=${JSON.stringify(bars)} want y=${wantY} img=${JSON.stringify(img)} max=${store.help_max_scroll}/${mx}`);
        if (sc === 8) extra.push(`${kind}/${lang} h=${h}: 8dot->y${bars[0] ? bars[0][1] : "?"}`);
      }
    }
  }
  console.log((bad.length === 0 ? "ok   " : "FAIL ") + `help_scrollbar: 14 images x 5 positions (${n} cases) -> x=127, 1x8, top y=0 / bottom y=56 / middle y=28` +
              (bad.length ? "\n     " + bad.slice(0, 5).join("\n     ") : ""));
  if (bad.length) failures++;
  /* スクロール量が下限を一瞬超えても、バーは画面内 (y=61) に留まる */
  {
    const mx = H["common:en"] - 64;
    variant = Object.assign({}, STATUS, KINDS.common, { help: 1, help_lang: 0, help_scroll: mx + 40 });
    for (let i = 0; i < 2; i++) { globalThis.tick(); await new Promise(r => setTimeout(r, 90)); }
    globalThis.__fills = []; globalThis.tick();
    const bars = globalThis.__fills.filter(f => f[0] >= 126);
    const ok = bars.length === 1 && bars[0][1] === 56;
    console.log((ok ? "ok   " : "FAIL ") + `help_scrollbar: scroll past the end stays at y=${bars[0] ? bars[0][1] : "?"}`);
    if (!ok) failures++;
  }
  /* ヘルプ以外の画面には出さない */
  {
    variant = Object.assign({}, STATUS);
    for (let i = 0; i < 2; i++) { globalThis.tick(); await new Promise(r => setTimeout(r, 90)); }
    globalThis.__fills = []; globalThis.tick();
    const ok = !globalThis.__fills.some(f => f[0] === 127 && f[2] === 1 && f[3] === 8);
    console.log((ok ? "ok   " : "FAIL ") + "help_scrollbar: not drawn outside the manual");
    if (!ok) failures++;
  }
  /* 画像が使えないとき (テキスト版) は出さない (3-B) */
  {
    globalThis.draw_image = () => 0;
    variant = Object.assign({}, STATUS, KINDS.morph, { help: 1, help_lang: 1, help_scroll: 40 });
    for (let i = 0; i < 2; i++) { globalThis.tick(); await new Promise(r => setTimeout(r, 90)); }
    globalThis.__fills = []; globalThis.__prints = []; globalThis.tick();
    const text = globalThis.__prints.length > 0;
    const ok = text && !globalThis.__fills.some(f => f[0] >= 126);
    console.log((ok ? "ok   " : "FAIL ") + `help_scrollbar: text fallback (${globalThis.__prints.length} lines) has no bar`);
    if (!ok) failures++;
  }
  console.log("      help_scrollbar 8-dot (1 jog notch) moves: " + extra.join(", "));
  globalThis.draw_image = saveImg;
}
const scenarios = {
  "default":      {},
  "edit":         { edit_row: 1, edit_end: 0,
                    pnames:["InGain","Cutoff","Reso","Type","Drive","OutGain"],
                    pvals:["0.0dB","14.0kHz","15%","LP","1.0x","0.0dB"],
                    pnorm:[1,0.85,0.15,0,0,0.5] },
  "edit7_touch":  { edit_row: 1, edit_end: 0, __allow_bottom: 1,
                    pnames: ["Mode","RepeatRate","Sync","Intensity","Bal","Mix","OutGain"],
                    pvals: ["H123","300ms","OFF","40%","Echo","0%","0.0dB"],
                    touch: { knob: 7, value: "0.0dB" } },
  "edit+touch":   { edit_row: 1, edit_end: 1, touch:{knob:2,value:"14.0kHz"},
                    pnames:["InGain","Cutoff"], pvals:["0.0dB","14.0kHz"], pnorm:[1,0.85] },
  "shift":        { shift: 1 },
  "patch_mode":   { patch_mode: 1, modified: 1 },
  "fxsel":        { fxsel_row: 2, fxsel_idx: 1 },
  "int_bpm":      { clock: 0, bpm: 20 },
  "sync":         { clock: 1, bpm: 174 },
  "mutes":        { mutes: [1,0,1,0] },
  "no_line_in":   { line_in: 0 },
  "seq_running":  { seq_run: 1, seq: 3, seq_step: 7, swing: 0.62 },
  "clock_master": { seq_run: 1, clock_out: 1, behaviour: 1 },
  "seq_rec":      { seq_run: 1, seq_rec: 1, behaviour: 1, patch_mode: 1 },
  "seq_steprec":  { seq_run: 1, seq_rec: 1, patch_mode: 1 },
  "seq_audition": { seq_run: 0, behaviour: 1, patch_mode: 1 },
  "seq_punchrec": { seq_run: 1, punch_rec: 1, patch_mode: 1 },
  "patch_edit_tgt": { patch_mode: 1, seq_run: 1, behaviour: 1, view_patch: 11, patch: 3 },
  "help":         { patch_mode: 1, help: 1 },
  "help_main":    { help: 1, help_lang: 1 },
  "help_main_en": { help: 1, help_lang: 0 },
  "help_fxsel":   { help: 1, fxsel_row: 1, fxsel_idx: 3 },
  "help_morph":   { help: 1, edit_row: 1, edit_end: 0 },
  "help_common":  { help: 1, common_row: 1 },
  "help_patch":   { help: 1, patch_mode: 1, seq_run: 0 },
  "help_playing": { help: 1, patch_mode: 1, seq_run: 1 },
  "common_edit":  { common_row: 1, edit_row: -1, edit_end: -1, pnames: ["Mode"], pvals: ["RE-201"], pnorm: [0.5] },
  /* PitchShifter の Common。"2:Bend(Rise)" は "N:" 込みで 12 文字あり、
   * 値の列 (既定 x=72 = 11 文字) をはみ出す。v1.9.7 で 12 文字のときだけ右へ寄せた */
  "common_longname":{ common_row: 1, edit_row: -1, edit_end: -1,
                      pnames: ["FX Focus", "Bend(Rise)", "Bend(Fall)"],
                      pvals: ["Flat", "1000ms", "1000ms"], pnorm: [0.5, 1, 1] },
  /* Filter の Common (v1.9.35)。6 行、"5:Env Release" は 13 文字 */
  "common_filter_env":{ common_row: 1, edit_row: -1, edit_end: -1,
                      pnames: ["Amt Curve", "FX Focus", "Env Amt", "Env Attack", "Env Release", "Env Smooth"],
                      pvals: ["Exp 100", "LP20.0k", "-100%", "100ms", "3000ms", "100%"], pnorm: [0, 1, 0, 1, 1, 1] },
  /* TapeStop の Common (v1.9.32)。"4:Release Echo" は 14 文字。値が 7 文字以下なので名前の列を広げて全部出す */
  "common_relecho":{ common_row: 1, edit_row: -1, edit_end: -1,
                      pnames: ["Amt Curve", "FX Focus", "Sync", "Release Echo"],
                      pvals: ["Exp 100", "LP20.0k", "ON", "Off"], pnorm: [0, 1, 1, 0] },
  "steppeek":     { seq_run: 1, seq_rec: 0, punch_rec: 0, step_peek: 17 },
  "loop_rec":       { patch_mode: 1, loop_state: 1, loop_mix: 0.5 },
  "loop_ready":     { patch_mode: 1, loop_state: 2, loop_mix: 0.8, loop_bars: 4 },
  "sys_menu":       { sys_menu: 1, sys: [0, 0, 0, 0], pnames: ["File", "Audio", "View", "MIDI", "Sequencer"], pvals: ["", "", "", "", ""] },
  "sample_list":    { common_row: 1, list: { cur: 4, n: 20, first: 1, items: ["kick_01","kick_02","snare_a","snare_b","hat_closed","hat_open","clap"] } },
  "sample_list_dir":{ common_row: 1, list: { cur: 2, n: 15, first: 0, items: ["kick_01","kicks/"," bd_808"," bd_909","hats/"," hh_closed_lon.._test","clap"] } },
  "sys_bank_list":  { sys_menu: 1, sys: [2, 0, 3, 0], list: { cur: 3, n: 4, sel: 5, title: "Patch Bank Load", items: ["Factory/", "  Factory01", "User/", "  Alpha", "  Beta", " *User20261202"] } },
  "sys_dlg_confirm":{ sys_menu: 1, sys: [2, 0, 0, 0], list: { cur: 0, n: 1, sel: 1, title: "Patch Bank Load", items: ["Factory/", "  Factory01"] },
                      dlg: { t: 1, sel: 1, msg: ["This bank is", "Protected. Save as", "a User bank?"] } },
  "sys_dlg_notice": { sys_menu: 1, sys: [2, 0, 0, 0], list: { cur: 0, n: 1, sel: 1, title: "Patch Bank Delete", items: ["User/", " *MyBank"] },
                      dlg: { t: 2, sel: 0, msg: ["Load another bank", "first.", ""] } },
  "sys_naming":     { sys_menu: 1, sys: [2, 0, 0, 0], name: { t: "Save to New", s: "MyBank", pg: 0, lbl: "abc", k: "abcdefghijklmnopqrstuvwxyz", cur: 12 } },
  "bank_queued":    { patch_mode: 1, seq_run: 1, bank_q: 1 },
  "sys_menu_items": { sys_menu: 1, sys: [1, 4, 1, 1], pnames: ["Seq Mode", "Punch-In Quantize", "Automation Slew"], pvals: ["Standard", "Off", "0%"] },
  "loop_settings":  { loop_set: 1, loop_state: 2,
                      pnames: ["Loop Len", "Mode", "Fade"],
                      pvals: ["1bar", "Repitch", "10%"] },
  "patch_toggle":   { patch_mode: 1, behaviour: 0 },
  "patch_momentary":{ patch_mode: 1, behaviour: 1 },
  "patch_rows":   { patch_mode: 1, mutes: [1,0,1,0],
                    rows: [{fx:"DRY",mode:"send",start:-1,end:-1},
                           {fx:"Tape Echo (Insert)",mode:"ins",start:0,end:7},
                           {fx:"Euclid Sampler",mode:"osc",start:2,end:5},
                           {fx:"-",mode:"send",start:-1,end:-1}] },
  "help_main":    { help: 1, help_lang: 1 },
  "help_main_en": { help: 1, help_lang: 0 },
  "nudge_up":     { nudge: 8, seq_run: 1 },
  "bpm_auto":     { bpm_auto: 1, bpm: 128.4 },
  "swing_show":   { shift_key: 1, swing: 0.75 },
  "help_bottom":  { help: 1, patch_mode: 1, help_scroll: 95 },
  "help_scroll":  { help: 1, patch_mode: 1, help_scroll: 60 },
  "help_scroll2": { help: 1, help_scroll: 45 },
  "nudge_down":   { nudge: -8, seq_run: 1 },
  "help_shift":   { shift: 1, help: 1 },
  "seq_behaviour":{ seq_run: 1, patch_mode: 1, behaviour: 2, sel_patch: 5, patch: 2 },
  "patch_thru":   { patch_mode: 1, patch_active: 0, behaviour: 0 },
  "momentary":    { patch_mode: 1, patch_active: 0, behaviour: 1 },
  "longfxnames":  { rows: [
                      {fx:"Reverb (Insert)", mode:"send", start:-1, end:-1},
                      {fx:"Delay (Send)", mode:"send", start:0, end:7},
                      {fx:"BeatRepeat", mode:"send", start:-1, end:-1},
                      {fx:"Saturator", mode:"send", start:2, end:6}],
                    mutes: [0,1,0,1] },
};
/* failures は先頭 (ヘルプのスクロールバー検査の前) で宣言 */
for (const [name, over] of Object.entries(scenarios)) {
  variant = Object.assign({}, STATUS, over);
  globalThis.__allow_bottom = !!over.__allow_bottom;
  try {
    globalThis.__overflow = [];
    /* poll は 80ms おきにしか status を読まないので、それより長く待つ。
     * 1ms だと status が更新されず、前の場面のまま「ok」になっていた。 */
    for (let i = 0; i < 3; i++) { globalThis.tick(); await new Promise(r=>setTimeout(r,90)); }
    if (globalThis.__overflow.length) {
      console.log("FAIL " + name + ": 画面からはみ出し");
      for (const o of globalThis.__overflow.slice(0, 3)) console.log("     " + o);
      failures++;
    } else {
      console.log("ok   " + name);
    }
  } catch (e) {
    /* 【重要】例外も失敗として数える。数えないと終了コードが 0 のまま通ってしまい、
     * 「未定義の関数を呼んでいる」ような致命的な穴を見逃す
     * (v1.7 で drawSampleList の定義漏れがすり抜け、実機でモジュールが落ちた)。 */
    console.log("FAIL " + name + ": " + e.message + "\n     " + (e.stack||"").split("\n")[1]);
    failures++;
  }
}
/* v1.9.38: OSC 音量オフセットの表示。値が変わったら中央に 2 行 + 3 重の枠。はみ出さない
 * v1.9.39: -16〜+9dB (v1.13.1 で上限を +6 → +9) の全ての値で、枠と 2 行目 (「Volume Adjust: 」) の位置が動かない */
{
  const seen = [];
  let allOk = true, detail = "";
  for (let db = -16; db <= 9; db++) {
    const want = "Volume Adjust: " + (db === 0 ? "0dB" : (db > 0 ? "+" + db + "dB" : db + "dB"));
    variant = Object.assign({}, STATUS, { osc_vol: 0, osc_vol_seq: 100 });
    for (let i = 0; i < 2; i++) { globalThis.tick(); await new Promise(r=>setTimeout(r,90)); }
    variant = Object.assign({}, STATUS, { osc_vol: db, osc_vol_seq: 200 + db });
    globalThis.__overflow = [];
    for (let i = 0; i < 2; i++) { globalThis.tick(); await new Promise(r=>setTimeout(r,90)); }
    globalThis.__prints = []; globalThis.__rects = []; globalThis.tick();
    const l1 = globalThis.__prints.find(p => p[2] === "OSC / Sample");
    const l2 = globalThis.__prints.find(p => p[2] === want);
    const fr = globalThis.__rects.filter(r => r[4] === 1).pop();          /* 白い枠 */
    if (!l1 || !l2 || !fr) { allOk = false; detail = `missing at ${db}dB`; break; }
    const inside = l2[0] > fr[0] + 1 && l2[0] + globalThis.__tw_ink(l2[2]) < fr[0] + fr[2] - 1;
    if (!inside || l2[1] <= l1[1] || globalThis.__overflow.length) { allOk = false; detail = `layout at ${db}dB`; }
    seen.push({ db, frame: fr.slice(0, 4).join(","), l1x: l1[0], l2x: l2[0], y: l1[1] + "/" + l2[1] });
  }
  const frames = new Set(seen.map(v => v.frame)), l2xs = new Set(seen.map(v => v.l2x)), l1xs = new Set(seen.map(v => v.l1x));
  const f = seen.length ? seen[0].frame.split(",").map(Number) : [0, 0, 0, 0];
  const centre = f[0] + f[2] / 2;
  const ok = allOk && seen.length === 26 && frames.size === 1 && l2xs.size === 1 && l1xs.size === 1 && Math.abs(centre - 64) <= 1;
  console.log((ok ? "ok   " : "FAIL ") + `osc_vol_overlay fixed layout over -16..+9dB (${seen.length} values: white frame ${[...frames].join(" | ")} (centre x=${centre}), ` +
              `"Volume Adjust:" x=${[...l2xs].join("/")}, "OSC / Sample" x=${[...l1xs].join("/")}, lines y=${seen.length ? seen[0].y : "?"}) ${detail}`);
  if (!ok) failures++;
}
/* v1.9.42: ノブアサインのゲージ。使っているノブの数で 1〜4 本 (K5 → K8 の順)。寸法はユーザー承認のモックどおり */
{
  const cases = [
    ["1 (K8)",        [8, 8, 8, 8], [[24, 100]], [[24, 102]], 8],
    ["1 (K5 only)",   [5, 5, 5, 5], [[24, 100]], [[24, 102]], 8],
    ["2 (K7/K8)",     [7, 8, 8, 7], [[23, 50], [74, 50]], null, 4],
    ["3 (K5/K6/K8)",  [5, 6, 8, 8], [[20, 35], [56, 35], [92, 35]], null, 2],
    ["4 (K5..K8)",    [8, 7, 6, 5], [[20, 26], [47, 26], [74, 26], [101, 26]], null, 2],
  ];
  const amts = [0.1, 0.5, 0.75, 0.3];
  for (const [label, asg, wantMain, wantEdit, div] of cases) {
    const used = [5, 6, 7, 8].filter(k => asg.includes(k));
    for (const [scr, over, y, want] of [["main", {}, 8, wantMain], ["patch", { patch_mode: 1 }, 8, wantMain],
                                         ["morph", { edit_row: 0, edit_end: 0, pnames: ["Cutoff"], pvals: ["1k"], pnorm: [0.5] }, 0, wantEdit || wantMain]]) {
      variant = Object.assign({}, STATUS, over, { amts, kasg: asg, amask: 0, arec: 0, nudge: Math.random() });
      /* Edit Mode のメイン画面は status が変わったときだけ描き直すので、描いた最後のフレームを使う */
      let snapR = [], snapF = [], ovf = [];
      for (let i = 0; i < 6; i++) {
        globalThis.__rects = []; globalThis.__fills = []; globalThis.__overflow = [];
        globalThis.tick();
        if (globalThis.__rects.length) { snapR = globalThis.__rects; snapF = globalThis.__fills; ovf = globalThis.__overflow; }
        await new Promise(r => setTimeout(r, 100));
      }
      globalThis.__rects = snapR; globalThis.__fills = snapF; globalThis.__overflow = ovf;
      const frames = globalThis.__rects.filter(r => r[1] === y && r[3] === 7 && r[4] === 1).map(r => [r[0], r[2]]);
      const ok = JSON.stringify(frames) === JSON.stringify(want) && frames.every(([x, w]) => x >= 20 && x + w <= 127) && globalThis.__overflow.length === 0;
      /* 目盛り: 未塗り側の点 (色 1) だけ __fills に残る。各ゲージで、塗りの外にある目盛りの x が期待どおりか */
      let divOk = true, marks = [];
      frames.forEach(([x, w], i) => {
        const inner = w - 2, fw = Math.round(inner * amts[used[i] - 5]);
        for (let k = 1; k < div; k++) {
          const dx = (div === 2 && inner % 2) ? (inner - 1) / 2 : Math.round(inner * k / div);
          if (dx < fw) continue;
          const hit = globalThis.__fills.some(f => f[0] === x + 1 + dx && f[1] === y + 1 && f[2] === 1 && f[3] === 1);
          marks.push(x + 1 + dx); if (!hit) divOk = false;
        }
      });
      console.log(((ok && divOk) ? "ok   " : "FAIL ") + `amt_gauges ${label} on ${scr}: frames ${JSON.stringify(frames)}, marks (div ${div}) at x=${marks.join(",")}`);
      if (!(ok && divOk)) failures++;
    }
  }
}
/* v1.9.43: System Settings 6 項目 (y=14〜54、フッタなし)、値は 2 ドット左 (触れている行の枠 x=127 に重ならない)。
 * Knob Assign / Looper Settings の値も同じ。Patch Mode は Looper を使っていないとき左下に "M: Manual" */
{
  const lastFrame = async (over) => {
    variant = Object.assign({}, STATUS, over, { nudge: Math.random() });
    let P = [], R = [], O = [], F = [];
    for (let i = 0; i < 6; i++) {
      globalThis.__prints = []; globalThis.__rects = []; globalThis.__overflow = []; globalThis.__fills = [];
      globalThis.tick();
      if (globalThis.__prints.length) { P = globalThis.__prints; R = globalThis.__rects; O = globalThis.__overflow; F = globalThis.__fills; }
      await new Promise(r => setTimeout(r, 100));
    }
    return { P, R, O, F };
  };
  /* v1.10.0 Phase 2: System Settings は 2 階層。行は y=14 から 8 ドットおき、カーソルの行に枠 (0, y-2, 128, 11)、
   * 値の編集中は値だけ白黒反転 (文字 + 周囲 1 ドット)。ノブに触れても枠は出ない (ノブでの操作は廃止) */
  const cats = ["File", "Audio", "View", "MIDI", "Sequencer"];
  const levels = [
    { title: "System Settings", cat: 0, lv: 0, names: cats, vals: ["", "", "", "", ""] },
    { title: "File", cat: 0, lv: 1, names: ["Patch Bank Load", "Patch Bank Save", "Patch Bank Rename", "Patch Bank Delete"], vals: ["", "", "", ""] },
    { title: "Audio", cat: 1, lv: 1, names: ["Line In", "Line-In Gate"], vals: ["On", "Off"] },
    { title: "Line-In Gate", cat: 1, lv: 1, sub: 1, names: ["Threshold", "Attack", "Hold", "Release"], vals: ["-60.0dB", "100.0ms", "500ms", "1000ms"] },   /* Audio > Noise Gate (v1.11.0) */
    { title: "View", cat: 2, lv: 1, names: ["Mode", "Refresh Rate", "Level Offset"], vals: ["Oscilloscope", "50fps", "+24dB"] },   /* v1.11.0 */
    { title: "MIDI", cat: 3, lv: 1, names: ["MIDI Clock Out", "MIDI Clock Delay"], vals: ["On", "+100ms"] },
    { title: "Sequencer", cat: 4, lv: 1, names: ["Seq Mode", "Punch-In Quantize", "Automation Slew"], vals: ["DirectJump", "1/16", "400%"] },
  ];
  let worst = 99, bad = [], shots = 0;
  for (const L of levels) for (let cur = 0; cur < L.names.length; cur++) for (const edit of (L.lv === 1 && L.vals[cur] ? [0, 1] : [0])) {
    const { P, R, O, F } = await lastFrame({ sys_menu: 1, sys: [L.lv, L.cat, cur, edit, L.sub | 0], pnames: L.names, pvals: L.vals, touch: { knob: 2, value: "" } });
    shots++;
    const tag = `${L.title}[${cur}]${edit ? " edit" : ""}`;
    if (!P.some(p => p[0] === 2 && p[1] === 0 && p[2] === L.title)) bad.push(`${tag}: title`);
    for (let i = 0; i < L.names.length; i++) {
      const n = P.find(p => p[2] === L.names[i] && p[1] === 14 + i * 8 && p[0] === 2);
      if (!n) { bad.push(`${tag}: row ${i} missing`); continue; }
      if (!L.vals[i]) continue;
      const v = P.find(p => p[2] === L.vals[i] && p[1] === n[1]);
      if (!v) { bad.push(`${tag}: value ${i} missing`); continue; }
      const gap = v[0] - (n[0] + globalThis.__tw_ink(n[2]));
      const vEnd = v[0] + globalThis.__tw_ink(v[2]) - 1;
      worst = Math.min(worst, gap);
      if (gap < 4 || vEnd > 125) bad.push(`${tag}: row ${i} gap=${gap} valueEnd=${vEnd}`);
      /* 反転するのは、編集中のカーソル行の値だけ */
      const inv = !!(i === cur && edit);
      const box = F.find(f => f[0] === v[0] - 1 && f[1] === v[1] - 1 && f[2] === globalThis.__tw_ink(v[2]) + 2 && f[3] === 9);
      if (inv !== (v[3] === 0) || inv !== !!box) bad.push(`${tag}: row ${i} invert=${v[3] === 0}/${!!box} want ${inv}`);
      if (box && box[0] + box[2] > 127) bad.push(`${tag}: inverted box reaches x=${box[0] + box[2] - 1}`);
    }
    const boxes = R.filter(r => r[0] === 0 && r[2] === 128 && r[3] === 11);
    if (boxes.length !== 1 || boxes[0][1] !== 14 + cur * 8 - 2 || boxes[0][1] + boxes[0][3] > 64) bad.push(`${tag}: cursor box ${JSON.stringify(boxes)}`);
    /* 反転の箱の上限。v1.11.0 で 60 → 72 ドット幅に (View > Mode の "Oscilloscope" の箱が 68 ドット。それまでの最大は DirectJump の 58) */
    if (F.some(f => f[2] * f[3] > 72 * 9)) bad.push(`${tag}: a large white area`);
    if (O.length) bad.push(`${tag}: overflow ` + O.join("|"));
  }
  console.log((bad.length ? "FAIL " : "ok   ") + `sysmenu_layout: ${shots} screens (top + 4 categories, every cursor row, value editing) - rows from y=14, one cursor box per screen, only the edited value is inverted, name-to-value gap >= ${worst}px, values end by x=125` + (bad.length ? " " + bad.slice(0, 5).join("; ") : ""));
  if (bad.length) failures++;
  /* v1.10.0 Phase 3: バンク一覧 / 確認ダイアログ / 通知 / "Bank load queued" */
  {
    const bad2 = [];
    const list = { cur: 3, n: 4, sel: 5, title: "Patch Bank Load", items: ["Factory/", "  Factory01", "User/", "  Alpha", "  Beta", " *User20261202"] };
    let r = await lastFrame({ sys_menu: 1, sys: [2, 0, 3, 0], list });
    if (!r.P.some(p => p[0] === 2 && p[1] === 0 && p[2] === "Patch Bank Load")) bad2.push("list title");
    list.items.forEach((t, i) => { if (!r.P.some(p => p[2] === t && p[1] === 9 + i * 8)) bad2.push("list row " + i); });
    const lb = r.R.filter(q => q[0] === 0 && q[2] === 128 && q[3] === 9);
    if (lb.length !== 1 || lb[0][1] !== 9 + 5 * 8 - 1) bad2.push("list cursor " + JSON.stringify(lb));
    if (r.O.length) bad2.push("list overflow " + r.O.join("|"));
    /* いちばん長い行 (字下げ 2 + 20 文字の名前。W は最も幅の広い文字) も画面に収まる */
    r = await lastFrame({ sys_menu: 1, sys: [2, 0, 0, 0], list: { cur: 0, n: 1, sel: 1, title: "Patch Bank Rename", items: ["User/", " *WWWWWWWWWWWWWWWWWWW"] } });
    if (r.O.length) bad2.push("long name overflow " + r.O.join("|"));
    /* 確認ダイアログ: 3 行 + Cancel / OK。選んでいる方だけ反転。箱は画面の中、白い面は小さい */
    const boxOf = (R) => R.filter(q => q[4] === 1 && q[2] < 128 && q[3] > 15).pop();
    for (const sel of [0, 1]) {
      r = await lastFrame({ sys_menu: 1, sys: [2, 0, 0, 0], list, dlg: { t: 1, sel, msg: ["This bank is", "Protected. Save as", "a User bank?"] } });
      const box = boxOf(r.R);
      const c = r.P.filter(p => p[2] === "Cancel").pop(), o = r.P.filter(p => p[2] === "OK").pop();
      if (!box || box[0] < 0 || box[1] < 0 || box[0] + box[2] > 128 || box[1] + box[3] > 64) bad2.push(`confirm box ${JSON.stringify(box)}`);
      if (!c || !o || (c[3] === 0) !== (sel === 0) || (o[3] === 0) !== (sel === 1)) bad2.push(`confirm sel=${sel}: Cancel ${c && c[3]} OK ${o && o[3]}`);
      for (const t of ["This bank is", "Protected. Save as", "a User bank?"]) {
        const m = r.P.filter(p => p[2] === t).pop();
        if (!m || !box || m[0] < box[0] + 3 || m[0] + globalThis.__tw_ink(t) > box[0] + box[2] - 3 || m[1] < box[1] + 3) bad2.push(`confirm line "${t}" ${JSON.stringify(m)}`);
      }
      if (o && box && o[1] + 7 > box[1] + box[3] - 3) bad2.push("confirm buttons below the box");
      if (r.F.some(f => f[2] * f[3] > 60 * 9)) bad2.push("confirm: a large white area");
      if (r.O.length) bad2.push("confirm overflow " + r.O.join("|"));
    }
    /* 通知: OK だけ。名前 19 文字 + "?" の最長の行でも箱が画面に収まる */
    r = await lastFrame({ sys_menu: 1, sys: [2, 0, 0, 0], list, dlg: { t: 2, sel: 0, msg: ["Load another bank", "first.", ""] } });
    if (r.P.some(p => p[2] === "Cancel") || !r.P.some(p => p[2] === "OK" && p[3] === 0) || !boxOf(r.R)) bad2.push("notice");
    r = await lastFrame({ sys_menu: 1, sys: [2, 0, 0, 0], list, dlg: { t: 1, sel: 0, msg: ["Overwrite", "WWWWWWWWWWWWWWWWWWW?", ""] } });
    { const box = boxOf(r.R); if (!box || box[0] < 0 || box[0] + box[2] > 128 || r.O.length) bad2.push(`long name dialog ${JSON.stringify(box)} ${r.O.join("|")}`); }
    /* "Bank load queued": System Settings を閉じていても中央に出る。待ちが消えたら出ない */
    r = await lastFrame({ patch_mode: 1, seq_run: 1, bank_q: 1, sys_menu: 0 });
    { const box = r.R.filter(q => q[4] === 1 && q[2] < 128 && q[3] === 13).pop(), m = r.P.filter(p => p[2] === "Bank load queued").pop();
      if (!m || !box || Math.abs((box[0] + box[2] / 2) - 64) > 1 || Math.abs((box[1] + box[3] / 2) - 32) > 1) bad2.push(`queued ${JSON.stringify(box)} ${JSON.stringify(m)}`); }
    r = await lastFrame({ patch_mode: 1, seq_run: 1, bank_q: 0, sys_menu: 0 });
    if (r.P.some(p => p[2] === "Bank load queued")) bad2.push("queued still shown");
    /* 完了メッセージ: 同じ箱 (高さ 13、中央)。4 種類とも。System Settings の上にも出る */
    for (const t of ["Bank Loaded!", "Bank Saved!", "Bank Renamed!", "Bank Deleted!"]) for (const over of [{ patch_mode: 1, sys_menu: 0 }, { sys_menu: 1, sys: [1, 0, 0, 0], pnames: ["Patch Bank Load"], pvals: [""] }]) {
      r = await lastFrame(Object.assign({ bank_done: t }, over));
      const box = r.R.filter(q => q[4] === 1 && q[2] < 128 && q[3] === 13).pop(), m = r.P.filter(p => p[2] === t).pop();
      if (!m || !box || Math.abs((box[0] + box[2] / 2) - 64) > 1 || Math.abs((box[1] + box[3] / 2) - 32) > 1 || m[0] < box[0] + 3 || r.O.length) bad2.push(`done "${t}" ${JSON.stringify(box)}`);
    }
    console.log((bad2.length ? "FAIL " : "ok   ") + "bank_screens: bank list (title, headings, cursor, 20-character name), confirm dialog (3 lines, Cancel / OK, only the chosen one inverted, inside the screen), notice, \"Bank load queued\" and the four \"Bank ...!\" messages centred" + (bad2.length ? " " + bad2.slice(0, 5).join("; ") : ""));
    if (bad2.length) failures++;
  }
  /* v1.10.0 Phase 4: 命名画面。見出し / ページ名 / 名前 + "_" / 8×4 のグリッド (1 セル 16×11)。カーソルのセルだけ白黒反転、space は実線の枠 */
  {
    const bad3 = [];
    const pages = [["abc", "abcdefghijklmnopqrstuvwxyz"], ["ABC", "ABCDEFGHIJKLMNOPQRSTUVWXYZ"], ["123", "0123456789                "], ["#+=", "-_.()[]{}+=&%$#@!~^',;    "]];
    const rowY = [20, 31, 42, 53];
    let shots = 0;
    for (const [lbl, k] of pages) for (const cur of [0, 9, 25, 26, 27, 30, 31]) {
      const name = "WWWWWWWWWWWWWWWWWWWW";                         /* 20 文字、最も幅の広い文字 */
      const r = await lastFrame({ sys_menu: 1, sys: [2, 0, 0, 0], name: { t: "Save to New", s: name, pg: 0, lbl, k, cur } });
      shots++;
      const tag = `${lbl}/cur${cur}`;
      if (!r.P.some(p => p[0] === 2 && p[1] === 0 && p[2] === "Save to New")) bad3.push(`${tag}: title`);
      const pl = r.P.find(p => p[2] === lbl && p[1] === 0);
      if (!pl || pl[0] + globalThis.__tw_ink(lbl) > 127) bad3.push(`${tag}: page label ${JSON.stringify(pl)}`);
      if (!r.P.some(p => p[0] === 2 && p[1] === 9 && p[2] === name + "_")) bad3.push(`${tag}: name line`);
      /* 文字のセル: 中央寄せ、空のセルは描かない */
      for (let i = 0; i < 26; i++) {
        const c = k.charAt(i), x0 = (i % 8) * 16, y = rowY[i >> 3];
        const hit = r.P.filter(p => p[1] === y && p[0] >= x0 && p[0] < x0 + 16 && p[2].length === 1);
        if (c === " ") { if (hit.length) bad3.push(`${tag}: empty cell ${i} drawn`); continue; }
        const pp = hit.find(p => p[2] === c);
        if (!pp) { bad3.push(`${tag}: cell ${i} "${c}" missing`); continue; }
        const ink = globalThis.__tw_ink(c);
        if (pp[0] !== x0 + Math.floor((16 - ink) / 2)) bad3.push(`${tag}: cell ${i} not centred x=${pp[0]}`);
        const inv = (i === cur && c !== " ");
        if ((pp[3] === 0) !== inv) bad3.push(`${tag}: cell ${i} colour ${pp[3]}`);
        if (inv && !r.F.some(f => f[0] === x0 && f[1] === y - 2 && f[2] === 16 && f[3] === 11)) bad3.push(`${tag}: cell ${i} box`);
      }
      /* 最下段の固定セル */
      const fixed = [[26, "...", 32, 16], [27, "space", 48, 48], [30, "<-", 96, 16], [31, "OK", 112, 16]];
      for (const [ci, label, x0, w] of fixed) {
        const pp = r.P.find(p => p[2] === label && p[1] === 53);
        if (!pp || pp[0] !== x0 + Math.floor((w - globalThis.__tw_ink(label)) / 2)) { bad3.push(`${tag}: "${label}" ${JSON.stringify(pp)}`); continue; }
        if ((pp[3] === 0) !== (ci === cur)) bad3.push(`${tag}: "${label}" colour`);
        if (ci === cur && !r.F.some(f => f[0] === x0 && f[1] === 51 && f[2] === w && f[3] === 11)) bad3.push(`${tag}: "${label}" box`);
      }
      const outline = r.R.some(q => q[0] === 48 && q[1] === 51 && q[2] === 48 && q[3] === 11 && q[4] === 1);
      if (outline !== (cur !== 27)) bad3.push(`${tag}: space outline ${outline}`);
      const inverted = r.P.filter(p => p[3] === 0).length;
      const expectInv = (cur < 26 && k.charAt(cur) === " ") ? 0 : 1;
      if (inverted !== expectInv) bad3.push(`${tag}: ${inverted} inverted cells`);
      if (r.F.some(f => f[1] + f[3] > 64 || f[0] + f[2] > 128 || f[2] * f[3] > 48 * 11)) bad3.push(`${tag}: a fill outside the screen or too large`);
      if (r.O.length) bad3.push(`${tag}: overflow ` + r.O.join("|"));
    }
    console.log((bad3.length ? "FAIL " : "ok   ") + `naming_screen: ${shots} screens (4 pages x 7 cursor cells) - title, page label, 20-character name, centred characters, empty cells blank, only the cursor cell inverted, solid space outline, nothing off-screen` + (bad3.length ? " " + bad3.slice(0, 6).join("; ") : ""));
    if (bad3.length) failures++;
  }
  /* v1.10.0 Phase 6: "!Not saved!" (SPEC §7)。Factory バンクを読み取り専用で開いている間、最下段に右寄せ ("M: Manual" と同じ行)。
   * 出す: Edit Mode (行を編集していない) / Patch Mode (Looper 未使用)。出さない: 行を編集中 / Looper 使用中 / 読み取り専用でないとき */
  {
    const bad4 = [], T = "!Not saved!";
    const cases = [
      ["edit mode", { bank_ro: 1 }, 1],
      ["patch mode", { bank_ro: 1, patch_mode: 1, loop_state: 0 }, 1],
      ["editing a row", { bank_ro: 1, edit_row: 1, edit_end: 0, pnames: ["Cutoff"], pvals: ["1k"], pnorm: [0.5] }, 0],
      ["looper in use", { bank_ro: 1, patch_mode: 1, loop_state: 2, loop_mix: 0.5, loop_bars: 4 }, 0],
      ["writable bank (edit)", { bank_ro: 0 }, 0],
      ["writable bank (patch)", { patch_mode: 1, loop_state: 0 }, 0],
    ];
    for (const [name, over, want] of cases) {
      const r = await lastFrame(Object.assign({ sys_menu: 0, edit_row: -1, loop_state: 0, patch_mode: 0, bank_ro: 0 }, over));
      const ns = r.P.filter(p => p[2] === T), mm = r.P.find(p => p[2] === "M: Manual");
      if (ns.length !== want) { bad4.push(`${name}: drawn ${ns.length} time(s)`); continue; }
      if (!want) continue;
      const end = ns[0][0] + globalThis.__tw_ink(T);
      if (!mm || ns[0][1] !== 57 || end !== 127 || ns[0][0] <= mm[0] + globalThis.__tw_ink("M: Manual") + 4) bad4.push(`${name}: at ${JSON.stringify(ns[0])}, M: Manual ${JSON.stringify(mm)}`);
      if (r.O.length) bad4.push(`${name}: overflow ` + r.O.join("|"));
    }
    console.log((bad4.length ? "FAIL " : "ok   ") + "not_saved: \"!Not saved!\" right-aligned at y=57 in Edit Mode and Patch Mode; not while editing a row, with the Looper in use, or on a writable bank" + (bad4.length ? " " + bad4.join("; ") : ""));
    if (bad4.length) failures++;
  }
  /* Knob Assign / Looper Settings の値の右端 */
  {
    const { P } = await lastFrame({ patch_mode: 1, ka: 0, ka_asg: [5, 6, 7, 8], amts: [0, 0, 0, 0], kasg: [8, 8, 8, 8],
                                    pnames: ["1:Filter", "2:-", "3:-", "4:-"], pvals: ["K5", "K6", "K7", "K8"], touch: null });
    const ends = ["K5", "K6", "K7", "K8"].map(t => { const v = P.find(p => p[2] === t); return v ? v[0] + globalThis.__tw_ink(t) - 1 : 999; });
    const { P: P2 } = await lastFrame({ loop_set: 1, loop_state: 2, pnames: ["Loop Len", "Mode", "Fade"], pvals: ["8bar", "Stretch", "100%"], touch: null });
    const ends2 = ["8bar", "Stretch", "100%"].map(t => { const v = P2.find(p => p[2] === t); return v ? v[0] + globalThis.__tw_ink(t) - 1 : 999; });
    const ok = ends.every(e => e <= 125) && ends2.every(e => e <= 125);
    console.log((ok ? "ok   " : "FAIL ") + `setting values 2px left: Knob Assign K5..K8 end at x=${ends.join("/")}, Looper Settings end at x=${ends2.join("/")} (frame at 127)`);
    if (!ok) failures++;
  }
  /* Patch Mode の "M: Manual" */
  {
    const r0 = await lastFrame({ patch_mode: 1, loop_state: 0, sys_menu: 0, loop_set: 0, ka: -1, touch: null });
    const r2 = await lastFrame({ patch_mode: 1, loop_state: 2, loop_mix: 0.5, loop_bars: 4 });
    const m0 = r0.P.find(p => p[2] === "M: Manual"), m2 = r2.P.find(p => p[2] === "M: Manual");
    /* v1.9.44: 上の行 (4 行目) の下端から 1 ドット空ける */
    const rows = r0.P.filter(p => /^[1-4]:/.test(p[2]));
    const lastRowBottom = rows.length ? Math.max(...rows.map(p => p[1])) + 6 : -1;
    const ok = m0 && m0[0] === 2 && m0[1] === 57 && m0[1] - lastRowBottom === 2 && !m2 && r0.O.length === 0 && !r0.O.length;
    console.log((ok ? "ok   " : "FAIL ") + `patch_manual: "M: Manual" at (${m0 ? m0[0] + "," + m0[1] : "-"}) without a loop (row 4 ends at y=${lastRowBottom}, 1 dot gap), hidden while the Looper gauge is shown`);
    if (!ok) failures++;
  }
  /* v1.11.0: View > Mode。Normal 以外では Behaviour の行より下 (y=25〜63) が波形 / オシロスコープ / スペクトラムだけになる
   * (行サマリ、"M: Manual"、"!Not saved!" は出さない)。128 列すべてに描き、y=25〜63 からはみ出さない。
   * v1.13.0: Looper の Mix ゲージ (y=57〜63) を出している間は y=25〜55 の 31 行に縮める */
  {
    const ch = (v) => String.fromCharCode(48 + v);
    const idx = Array.from({ length: 128 }, (_, i) => i);
    const data = {
      1: "W" + idx.map(i => ch(i % 20) + ch(38 - (i % 20))).join(""),
      2: "O" + idx.map(i => ch((i * 7) % 39)).join(""),
      3: "S" + idx.map(i => ch(1 + (i % 39))).join("") + idx.map(i => ch(Math.min(39, 4 + (i % 39)))).join(""),
    };
    const bad = [];
    for (const mode of [1, 2, 3]) {
      globalThis.__view = data[mode];
      const r = await lastFrame({ patch_mode: 1, view: mode, patch_active: 0, loop_state: 0, bank_ro: 1, sys_menu: 0, loop_set: 0, ka: -1, touch: null });
      const low = r.P.filter(p => p[1] >= 25).map(p => p[2]);
      /* Looper 使用中: 絵 (幅 1 の縦線) は y=25〜55 だけ、128 列すべて。その下に FX Name のときと同じゲージ ("In" / ノブ / "Looper(4bar)" が y=57〜63) */
      const rl = await lastFrame({ patch_mode: 1, view: mode, patch_active: 0, loop_state: 2, loop_mix: 0.5, loop_bars: 4, bank_ro: 1, sys_menu: 0, loop_set: 0, ka: -1, touch: null });
      const rn = await lastFrame({ patch_mode: 1, view: 0, patch_active: 0, loop_state: 2, loop_mix: 0.5, loop_bars: 4, bank_ro: 1, sys_menu: 0, loop_set: 0, ka: -1, touch: null });
      const pic = rl.F.filter(f => f[1] >= 25 && f[1] < 57), colsL = new Set(pic.map(f => f[0]));
      const picOk = pic.every(f => f[2] === 1 && f[1] + f[3] <= 56) && colsL.size === 128;
      const gauge = (q) => JSON.stringify([q.P.filter(p => p[1] >= 57), q.F.filter(f => f[1] >= 57)]);
      const lowL = rl.P.filter(p => p[1] >= 25).map(p => p[2] + "@" + p[1]).join(",");
      if (!picOk || gauge(rl) !== gauge(rn) || lowL !== "In@57,Looper(4bar)@57" || rl.O.length)
        bad.push(`mode ${mode} with the Looper: picture inside y=25..55 on 128 columns ${picOk} (${colsL.size}), gauge same as FX Name ${gauge(rl) === gauge(rn)}, text [${lowL}]`);
      const beh = r.P.some(p => p[2] === "Behaviour: ");
      const fs = r.F.filter(f => f[1] >= 25);
      const cols = new Set(); let inside = true;
      for (const f of fs) { for (let x = f[0]; x < f[0] + f[2]; x++) cols.add(x); if (f[0] < 0 || f[0] + f[2] > 128 || f[1] < 25 || f[1] + f[3] > 64 || f[3] < 1) inside = false; }
      if (low.length || !beh || cols.size !== 128 || !inside || r.O.length) bad.push(`mode ${mode}: text below y=25 ${JSON.stringify(low)}, Behaviour ${beh}, columns ${cols.size}, inside ${inside}`);
    }
    /* v1.13.0: Looper 使用中の縮め方。上端〜下端いっぱい (0〜38 / 高さ 39) → y=25〜55、中央 (19) → y=40、Spectrum の高さ 1 は 1 のまま */
    {
      const LP = { patch_mode: 1, patch_active: 0, behaviour: 0, loop_state: 2, loop_mix: 0.5, loop_bars: 4, sys_menu: 0, loop_set: 0, ka: -1, touch: null };
      const span = (F, x) => { const ys = []; for (const f of F) if (f[0] === x && f[2] === 1 && f[1] >= 25 && f[1] < 57) for (let y = f[1]; y < f[1] + f[3]; y++) ys.push(y); ys.sort((a, b) => a - b); return ys.length ? ys[0] + "-" + ys[ys.length - 1] : "-"; };
      globalThis.__view = "W" + idx.map(i => i < 64 ? ch(0) + ch(38) : ch(19) + ch(19)).join("");
      const w = await lastFrame(Object.assign({ view: 1 }, LP));
      globalThis.__view = "O" + idx.map(i => i < 64 ? ch(38) : ch(19)).join("");
      const o = await lastFrame(Object.assign({ view: 2 }, LP));
      globalThis.__view = "S" + idx.map(i => i < 64 ? ch(39) : ch(1)).join("") + idx.map(() => ch(0)).join("");
      const sp = await lastFrame(Object.assign({ view: 3 }, LP));
      const got = [span(w.F, 5), span(w.F, 100), span(o.F, 5), span(o.F, 100), span(sp.F, 5), span(sp.F, 100)].join(" ");
      if (got !== "25-55 40-40 55-55 40-40 25-55 55-55") bad.push("scaling with the Looper: " + got);
      /* Punch-In (y=25 を空ける) と Looper の両方 */
      globalThis.__view = "W" + idx.map(() => ch(0) + ch(38)).join("");
      const wp = await lastFrame(Object.assign({ view: 1 }, LP, { behaviour: 1 }));
      if (span(wp.F, 5) !== "26-55") bad.push("Punch-In with the Looper: " + span(wp.F, 5));
      /* Oscilloscope の反転 (パッチ ON): 縁は y=55 まで */
      globalThis.__view = "O" + idx.map(() => ch(38)).join("");
      const oi = await lastFrame(Object.assign({ view: 2 }, LP, { patch_active: 1 }));
      if (span(oi.F, 5) !== "52-54") bad.push("inverted scope with the Looper: " + span(oi.F, 5));
      /* Loudness: 枠 (0,26,128,30)、名前 y=28、数字 y=36〜49、メーター y=51〜53、下にゲージ */
      globalThis.__view = "L-94,-126";
      const l = await lastFrame(Object.assign({ view: 4 }, LP));
      const fr = l.R.filter(q => q[1] >= 25).map(q => q.slice(0, 4).join(",")).join(" ");
      const labs = l.P.filter(p => p[1] >= 25).map(p => p[2] + "@" + p[1]).join(",");
      const big = l.F.filter(f => f[1] >= 36 && f[1] + f[3] <= 50 && f[0] !== 64), bigTop = Math.min(...big.map(f => f[1])), bigBot = Math.max(...big.map(f => f[1] + f[3] - 1));
      const met = l.F.filter(f => f[1] >= 50 && f[1] < 57), metOk = met.length > 0 && met.every(f => f[1] >= 51 && f[1] + f[3] <= 54 && f[0] >= 3 && f[0] + f[2] <= 126);
      const ig = 3 + Math.round(123 * (36 - 12.6) / 36), line = met.filter(f => f[0] === ig && f[2] === 1 && f[3] === 3).map(f => f[1] + "+" + f[3]).join(",");
      if (fr !== "0,26,128,30" || labs !== "Short-term@28,Integrated@28,In@57,Looper(4bar)@57" || bigTop !== 36 || bigBot !== 49 || !metOk || line !== "51+3" || l.O.length)
        bad.push(`loudness with the Looper: frame [${fr}], text [${labs}], digits y=${bigTop}..${bigBot}, meter ${metOk}, Integrated line [${line}]`);
    }
    /* Behaviour が白黒反転 (Punch-In) のとき: 反転の箱 (y=16〜24) と波形の間を 1 ドット空ける = y=25 の行には描かない (ユーザー指定) */
    for (const mode of [1, 2, 3]) {
      globalThis.__view = mode === 1 ? "W" + idx.map(() => ch(0) + ch(38)).join("") : mode === 2 ? "O" + idx.map(i => ch(i % 2 ? 0 : 38)).join("") : "S" + idx.map(() => ch(39)).join("") + idx.map(() => ch(39)).join("");
      const rt = await lastFrame({ patch_mode: 1, view: mode, patch_active: 0, behaviour: 0, sys_menu: 0, loop_set: 0, ka: -1, touch: null });
      const rp = await lastFrame({ patch_mode: 1, view: mode, patch_active: 0, behaviour: 1, sys_menu: 0, loop_set: 0, ka: -1, touch: null });
      const topT = rt.F.filter(f => f[1] === 25 && f[2] === 1).length, topP = rp.F.filter(f => f[1] <= 25 && f[1] + f[3] > 25 && f[2] === 1).length;
      const startP = rp.F.filter(f => f[1] === 26 && f[2] === 1).length;
      if (topT < 64 || topP !== 0 || startP < 64) bad.push(`mode ${mode}: columns touching y=25 Toggle ${topT} / Punch-In ${topP}, starting at y=26 with Punch-In ${startP}`);
    }
    /* 白黒反転 (絵は黒、絵から 3 ドットの縁だけ白。ユーザー指定)。
     *   Oscilloscope: パッチが ON (patch_active) の間、全体を反転
     *   Waveform    : 列ごとの印が 1 の区間 (押してから離すまで) だけを反転。patch_active では変わらない
     * 平らな線 (y=19) なら、反転した列は線の行が黒のまま、その上下 3 行ずつ (16〜18 / 20〜22) だけが白 */
    {
      const rowsAt = (F, x) => { const set = new Set(); for (const f of F) if (f[0] === x && f[1] >= 25 && f[2] === 1) for (let y = f[1]; y < f[1] + f[3]; y++) set.add(y - 25); return [...set].sort((a, b) => a - b).join(","); };
      const S0 = { patch_mode: 1, behaviour: 0, sys_menu: 0, loop_set: 0, ka: -1, touch: null };
      const RIM = "16,17,18,20,21,22";
      /* Oscilloscope */
      globalThis.__view = "O" + idx.map(() => ch(19)).join("");
      const o0 = await lastFrame(Object.assign({ view: 2, patch_active: 0 }, S0)), o1 = await lastFrame(Object.assign({ view: 2, patch_active: 1 }, S0));
      if (rowsAt(o0.F, 5) !== "19" || rowsAt(o1.F, 5) !== RIM || rowsAt(o1.F, 127) !== RIM) bad.push(`scope pad on: off [${rowsAt(o0.F, 5)}] on [${rowsAt(o1.F, 5)}]`);
      /* Waveform: x=40..79 だけ印あり。印の無い列はふつうの白い線、印のある列だけ縁。patch_active を変えても同じ */
      const flat = idx.map(() => ch(19) + ch(19)).join("");
      globalThis.__view = "W" + flat + idx.map(i => (i >= 40 && i < 80) ? "1" : "0").join("");
      const w0 = await lastFrame(Object.assign({ view: 1, patch_active: 0 }, S0)), w1 = await lastFrame(Object.assign({ view: 1, patch_active: 1 }, S0));
      for (const [nm, r] of [["patch off", w0], ["patch on", w1]]) {
        /* 境目は徐々に: 入り際 (x=40,41,42) は縁 1 → 2 → 3、終わり際は OFF の後の 3 列 (x=80,81,82) が 3 → 2 → 1、x=83 からふつう */
        const R1 = "18,20", R2 = "17,18,20,21";
        const xs = [10, 39, 40, 41, 42, 60, 79, 80, 81, 82, 83, 120];
        const got = xs.map(x => rowsAt(r.F, x)).join(" | ");
        if (got !== ["19", "19", R1, R2, RIM, RIM, RIM, RIM, R2, R1, "19", "19"].join(" | ")) bad.push(`waveform flags (${nm}): rows at x=${xs.join(",")} = ${got}`);
      }
      /* 印が無ければ、パッチが ON でもふつうに描く */
      globalThis.__view = "W" + flat + idx.map(() => "0").join("");
      const wn = await lastFrame(Object.assign({ view: 1, patch_active: 1 }, S0));
      if (rowsAt(wn.F, 60) !== "19") bad.push(`waveform without flags but patch on: rows [${rowsAt(wn.F, 60)}]`);
      /* 縁の形: 印のある区間の中で 1 列だけ飛び出した絵 (x=64 が 5〜33)。3 列先まで届き、離れるほど低い (3 / 3 / 2 / 1 ドット) */
      globalThis.__view = "W" + idx.map(i => i === 64 ? ch(5) + ch(33) : ch(19) + ch(19)).join("") + idx.map(() => "1").join("");
      const sp = await lastFrame(Object.assign({ view: 1, patch_active: 0 }, S0));
      const topAt = (x) => Math.min(...sp.F.filter(f => f[0] === x && f[1] >= 25 && f[2] === 1).map(f => f[1] - 25));
      const got = [64, 65, 66, 67, 68].map(topAt).join(",");
      if (got !== "2,2,3,4,16") bad.push(`halo shape: top row at x=64..68 is ${got}, want 2,2,3,4,16`);
      /* 印のある列が 1 列だけ (x=64、平らな線) のとき */
      globalThis.__view = "W" + flat + idx.map(i => i === 64 ? "1" : "0").join("");
      const ed = await lastFrame(Object.assign({ view: 1, patch_active: 0 }, S0));
      /* 印が x=64 の 1 列だけ: その列は入り際の縁 1、手前 (x=63) はふつう、OFF の後の x=65,66,67 は 3 → 2 → 1 の縁、x=68 からふつう */
      const e = [63, 64, 65, 66, 67, 68].map(x => rowsAt(ed.F, x)).join(" | ");
      if (e !== ["19", "18,20", "16,17,18,20,21,22", "17,18,20,21", "18,20", "19"].join(" | ")) bad.push(`single flagged column: rows at x=63..68 = ${e}`);
      /* 画面の左端で始まっている区間 (始まりは画面の外): 入り際の扱いをせず、最初から縁 3 */
      globalThis.__view = "W" + flat + idx.map(i => i < 20 ? "1" : "0").join("");
      const le = await lastFrame(Object.assign({ view: 1, patch_active: 0 }, S0));
      if (rowsAt(le.F, 0) !== RIM || rowsAt(le.F, 1) !== RIM) bad.push(`run cut by the left edge: rows at x=0 [${rowsAt(le.F, 0)}]`);
      /* Punch-In (Behaviour が反転): 縁も y=25 の行には描かない */
      const at25 = (F) => F.filter(f => f[1] === 25 && f[2] === 1).length;
      globalThis.__view = "W" + idx.map(() => ch(2) + ch(30)).join("") + idx.map(() => "1").join("");
      const wp = await lastFrame(Object.assign({}, S0, { view: 1, behaviour: 1 })), wt = await lastFrame(Object.assign({ view: 1 }, S0));
      globalThis.__view = "O" + idx.map(() => ch(2)).join("");
      const op = await lastFrame(Object.assign({}, S0, { view: 2, patch_active: 1, behaviour: 1 })), ot = await lastFrame(Object.assign({ view: 2, patch_active: 1 }, S0));
      if (at25(wp.F) !== 0 || at25(wt.F) !== 128 || at25(op.F) !== 0 || at25(ot.F) !== 128) bad.push(`inverted + Punch-In: columns starting at y=25 W ${at25(wp.F)}/${at25(wt.F)} O ${at25(op.F)}/${at25(ot.F)} (want 0/128)`);
    }
    {
      globalThis.__view = "S" + idx.map(() => ch(10)).join("") + idx.map(() => ch(20)).join("");
      const a0 = await lastFrame({ patch_mode: 1, view: 3, patch_active: 0, sys_menu: 0, loop_set: 0, ka: -1, touch: null });
      const a1 = await lastFrame({ patch_mode: 1, view: 3, patch_active: 1, sys_menu: 0, loop_set: 0, ka: -1, touch: null });
      const key = (F) => F.filter(f => f[1] >= 25 && f[2] === 1).map(f => f.join("/")).sort().join(" ");
      if (key(a0.F) !== key(a1.F)) bad.push("Spectrum changes with the pad on");
    }
    /* Loudness のレイアウト (v1.12.2〜3): エリア全体を 1 ドットの白枠 (0,26)-(127,63) で囲み、その中に名前 (y=28)、大きい数字 (y=37〜50)、
     * 枠なしのメーター (x=3〜125 が -36〜0 LUFS。v1.12.4)。バーは y=55〜60 で、Integrated までが白塗り、それより上 (Short-term まで) は白黒交互の網掛け。
     * Integrated の位置に y=54〜61 の縦線、その左右 1 ドットは黒。仕切りの点線は x=64。パッドが ON でも Punch-In でも同じ */
    {
      const S0 = { patch_mode: 1, view: 4, sys_menu: 0, loop_set: 0, ka: -1, touch: null };
      const sig = (r) => JSON.stringify([r.P.filter(p => p[1] >= 25), r.F.filter(f => f[1] >= 25), r.R.filter(q => q[1] >= 25)]);
      /* 描いた順に白 / 黒を重ねた結果 (y=54〜61 の 8 行)。黒の fill_rect も数えるため、この間だけ fill_rect を差し替える */
      const meterOf = async (over) => {
        const orig = globalThis.fill_rect; let ops = [];
        globalThis.fill_rect = (x, y, w, h, v) => { ops.push([x, y, w, h, v ? 1 : 0]); orig(x, y, w, h, v); };
        globalThis.clear_screen = ((c) => () => { ops = []; c(); })(globalThis.__origClear || (globalThis.__origClear = globalThis.clear_screen));
        const r = await lastFrame(over);
        globalThis.fill_rect = orig; globalThis.clear_screen = globalThis.__origClear;
        const g = Array.from({ length: 8 }, () => new Array(128).fill(0));
        for (const [x, y, w, h, v] of ops) for (let yy = y; yy < y + h; yy++) for (let xx = x; xx < x + w; xx++) if (yy >= 54 && yy <= 61 && xx >= 0 && xx < 128) g[yy - 54][xx] = v;
        return { r, g };
      };
      const P = (v) => Math.round(123 * Math.max(0, Math.min(1, (36 + v) / 36)));
      const check = (g, st, ig) => {
        const xs = st === null ? 3 : 3 + P(st), xi = ig === null ? -9 : Math.max(4, Math.min(124, 3 + P(ig)));
        for (let y = 0; y < 8; y++) for (let x = 1; x < 127; x++) {
          let want;
          if (x === xi) want = 1;                                       /* Integrated の縦線 (8 行) */
          else if (x === xi - 1 || x === xi + 1) want = 0;              /* その左右は黒 */
          else if (y === 0 || y === 7) want = 0;                        /* バーは 6 行 (y=55〜60) */
          else if (x >= 3 && x < Math.min(xs, xi < 0 ? xs : xi)) want = 1;
          else if (x >= 3 && x < xs) want = ((x + y + 54) & 1) ? 0 : 1; /* 網掛け: (x + 画面の y) が偶数のドットが白 */
          else want = 0;
          if (g[y][x] !== want) return `(${x},${y + 54}) is ${g[y][x]}, want ${want}`;
        }
        return "";
      };
      globalThis.__view = "L-94,-126";
      const A = await meterOf(Object.assign({ patch_active: 0, behaviour: 0 }, S0)), a = A.r;
      const b2 = await lastFrame(Object.assign({ patch_active: 1, behaviour: 1 }, S0));
      const labs = a.P.filter(p => p[1] >= 25).map(p => p[2] + "@" + p[1]).join(",");
      const big = a.F.filter(f => f[1] >= 37 && f[1] + f[3] <= 51);
      const bigL = big.filter(f => f[0] + f[2] <= 63), bigR = big.filter(f => f[0] >= 65);
      const frame = a.R.filter(q => q[1] >= 25); const frameOk = frame.length === 1 && frame[0][0] === 0 && frame[0][1] === 26 && frame[0][2] === 128 && frame[0][3] === 38;
      const div = a.F.filter(f => f[0] === 64 && f[2] === 1 && f[3] === 1 && f[1] >= 28 && f[1] < 52).length;
      const e1 = check(A.g, -9.4, -12.6);
      const out = a.F.filter(f => f[1] >= 25).some(f => f[0] < 1 || f[0] + f[2] > 127 || f[1] < 27 || f[1] + f[3] > 63);
      if (labs !== "Short-term@28,Integrated@28" || !bigL.length || !bigR.length || !frameOk || div !== 12 || e1 || out || a.O.length)
        bad.push(`loudness: labels [${labs}], big digits ${bigL.length}/${bigR.length}, frame ${frameOk}, divider dots at x=64 ${div}, meter ${e1 || "ok"}, touching the frame ${out}`);
      if (sig(a) !== sig(b2)) bad.push("loudness: the screen changes with the pad on / Punch-In");
      /* Short-term が Integrated より小さい: 白いバーは Short-term まで、Integrated の縦線はその右に単独で立つ */
      globalThis.__view = "L-200,-126";
      const e2 = check((await meterOf(Object.assign({ patch_active: 0, behaviour: 0 }, S0))).g, -20, -12.6);
      if (e2) bad.push("loudness (Short-term below Integrated): " + e2);
      /* -36 LUFS より小さい Short-term: バーは空。Integrated が -36 より小さいとき、縦線は左端 (x=4。x=3 が黒い縁、x=2 は空き) */
      globalThis.__view = "L-450,-400";
      const G4 = (await meterOf(Object.assign({ patch_active: 0, behaviour: 0 }, S0))).g;
      const e4 = check(G4, -45, -40);
      if (e4 || G4.some(r => r[1] || r[2])) bad.push("loudness (below the meter range): " + (e4 || "something at x=1/2"));
      /* 値が無い: メーターは空 */
      globalThis.__view = "L-9999,-9999";
      const e3 = check((await meterOf(Object.assign({ patch_active: 0, behaviour: 0 }, S0))).g, null, null);
      if (e3) bad.push("loudness (no values): " + e3);
    }
    /* Loudness のデータは 80ms ごとにしか読まない (ほかの Mode は tick ごと = Refresh Rate)。10ms おきに tick を 30 回 */
    {
      const count = async (mode, data) => {
        globalThis.__view = data; variant = Object.assign({}, STATUS, { patch_mode: 1, view: mode, sys_menu: 0, loop_set: 0, ka: -1, touch: null, poll: 0 });
        for (let i = 0; i < 4; i++) { globalThis.tick(); await new Promise(r => setTimeout(r, 30)); }
        const orig = globalThis.host_module_get_param; let n = 0;
        globalThis.host_module_get_param = (k) => { if (k === "view") n++; return orig(k); };
        const t0 = Date.now();
        while (Date.now() - t0 < 600) { globalThis.tick(); await new Promise(r => setTimeout(r, 5)); }
        globalThis.host_module_get_param = orig;
        return n;
      };
      const nL = await count(4, "L-94,-126"), nW = await count(1, "W" + idx.map(() => ch(19) + ch(19)).join(""));
      if (nL < 5 || nL > 9 || nW < 2 * nL) bad.push(`loudness poll: ${nL} reads in 600ms (want about 7), waveform ${nW}`);
    }
    globalThis.__view = "";
    const rn = await lastFrame({ patch_mode: 1, loop_state: 0, sys_menu: 0, loop_set: 0, ka: -1, touch: null });
    const normal = rn.P.some(p => p[2] === "M: Manual") && rn.P.filter(p => /^[1-4]:/.test(p[2])).length === 4;
    if (!normal) bad.push("Normal: rows / M: Manual missing");
    console.log((bad.length ? "FAIL " : "ok   ") + "view_modes: Waveform / Oscilloscope / Spectrum draw all 128 columns inside y=25..63 with no text below Behaviour (no rows, M: Manual or !Not saved!); with the Looper in use they shrink to y=25..55 above the Mix gauge; with Punch-In the top row y=25 is left empty; inverted drawing has a 3-dot rim (Oscilloscope while the patch is on, Waveform only on the columns recorded while it was on); Loudness shows Short-term / Integrated with one meter at the bottom; FX Name is unchanged" + (bad.length ? " " + bad.join("; ") : ""));
    if (bad.length) failures++;
  }
}
/* v1.9.44: 「N:…」の行はコロンの位置が揃う (Patch Mode の行・Knob Assign の行)。"1" だけ字幅が細いので 1 行目は +2 */
{
  const colonX = (p) => p[0] + globalThis.text_width(p[2].split(":")[0]);   /* ":" の左端 */
  const check = async (over, label) => {
    variant = Object.assign({}, STATUS, over, { nudge: Math.random() });
    let P = [];
    for (let i = 0; i < 6; i++) { globalThis.__prints = []; globalThis.tick(); if (globalThis.__prints.length) P = globalThis.__prints; await new Promise(r => setTimeout(r, 100)); }
    const rows = P.filter(p => /^[1-4]:/.test(p[2])).sort((a, b) => a[1] - b[1]);
    const xs = rows.map(p => p[0]), cs = rows.map(colonX);
    const ok = rows.length === 4 && new Set(cs).size === 1 && xs[0] === 5 && xs[1] === 3 && xs[2] === 3 && xs[3] === 3;
    console.log((ok ? "ok   " : "FAIL ") + `numbered_rows ${label}: x ${xs.join("/")}, colon at x=${cs.join("/")}`);
    if (!ok) failures++;
  };
  await check({ patch_mode: 1 }, "Patch Mode");
  await check({ patch_mode: 1, ka: 0, ka_asg: [5, 6, 7, 8], amts: [0, 0, 0, 0], kasg: [8, 8, 8, 8],
                pnames: ["1:Filter", "2:TapeEcho(Insert)", "3:BeatRepeat", "4:-"], pvals: ["K5", "K6", "K7", "K8"], touch: null }, "Knob Assign");
}
/* v1.9.42: Knob Assign 画面 */
{
  variant = Object.assign({}, STATUS, { patch_mode: 1, ka: 4, ka_asg: [5, 6, 8, 8], amts: [0.2, 0.4, 0, 0.9], kasg: [8, 8, 8, 8],
                                        pnames: ["1:Filter", "2:TapeEcho(Insert)", "3:BeatRepeat", "4:-"], pvals: ["K5", "K6", "K8", "K8"],
                                        touch: { knob: 2, value: "" } });
  for (let i = 0; i < 2; i++) { globalThis.tick(); await new Promise(r => setTimeout(r, 90)); }
  globalThis.__prints = []; globalThis.__rects = []; globalThis.__overflow = []; globalThis.tick();
  const P = globalThis.__prints;
  const title = P.find(p => p[2] === "Knob Assign"), pno = P.find(p => p[2] === "P05");
  const r2 = P.find(p => p[2] === "2:TapeEcho(Insert)"), v2 = P.find(p => p[2] === "K6");
  const frames = globalThis.__rects.filter(r => r[1] === 0 && r[3] === 7).map(r => [r[0], r[2]]);
  const touchRect = globalThis.__rects.some(r => r[0] === 0 && r[1] === 22 && r[2] === 128);
  const gap = (r2 && v2) ? v2[0] - (r2[0] + globalThis.__tw_ink(r2[2])) : -1;
  const ok = title && pno && r2 && v2 && gap >= 2 && JSON.stringify(frames) === JSON.stringify([[20, 35], [56, 35], [92, 35]]) && touchRect && globalThis.__overflow.length === 0;
  console.log((ok ? "ok   " : "FAIL ") + `knob_assign screen: "P05" + gauges of the edited patch ${JSON.stringify(frames)}, longest FX name to "K6" gap ${gap}px, touch box on row 2`);
  if (!ok) failures++;
}
/* v1.9.42: ノブの LED。パラメータは白 5 段 (Schwung と同じパレット番号)、FX Amount は 0% 青 → 50% 紫 → 100% 赤、記録ありは点滅 */
{
  const col = () => globalThis.__btncol || {};
  const run = async (over) => { variant = Object.assign({}, STATUS, over); for (let i = 0; i < 4; i++) { globalThis.tick(); await new Promise(r => setTimeout(r, 100)); } };
  await run({ edit_row: 0, edit_end: 0, pnames: ["A", "B", "C", "D", "E"], pvals: ["", "", "", "", ""], pnorm: [0, 0.3, 0.5, 0.85, 1],
              amts: [0, 0.5, 1, 0.25], kasg: [5, 6, 7, 8], amask: 2 | 4 | 8, arec: 0 });
  const c1 = col();
  const param = [c1[71], c1[72], c1[73], c1[74], c1[75]], amt = [c1[76], c1[77], c1[78]];
  const okP = JSON.stringify(param) === JSON.stringify([124, 123, 118, 120, 120]);
  const okA = JSON.stringify(amt) === JSON.stringify([23, 127, 22]);
  console.log((okP ? "ok   " : "FAIL ") + `knob_leds params (0 / 0.3 / 0.5 / 0.85 / 1) -> palette ${JSON.stringify(param)} (white ramp 124/123/118/122/120)`);
  console.log((okA ? "ok   " : "FAIL ") + `knob_leds FX Amount K6 50% / K7 100% / K8 25% -> palette ${JSON.stringify(amt)} (23 purple / 127 red / 22 = 2nd of 7 from blue); K5 has a parameter -> ${c1[75]}`);
  if (!okP) failures++; if (!okA) failures++;
  /* 0% = 青 (125)、アサインの無いノブ・ぶつかるノブは消灯 */
  await run({ amts: [0, 0, 0, 0], kasg: [8, 8, 8, 8], amask: 8, arec: 0 });
  const c2 = col();
  const ok0 = c2[78] === 125 && c2[75] === 0 && c2[76] === 0 && c2[77] === 0;
  console.log((ok0 ? "ok   " : "FAIL ") + `knob_leds 0% -> ${c2[78]} (125 blue); unassigned K5..K7 -> ${c2[75]}/${c2[76]}/${c2[77]} (off)`);
  if (!ok0) failures++;
  /* 記録ありは点滅 (80ms): 1 秒のあいだに点灯と消灯の両方が出る */
  variant = Object.assign({}, STATUS, { amts: [0, 0, 0, 1], kasg: [8, 8, 8, 8], amask: 8, arec: 8 });
  const seen = new Set(); const t0 = Date.now();
  while (Date.now() - t0 < 600) { globalThis.tick(); seen.add(col()[78]); await new Promise(r => setTimeout(r, 17)); }
  const okB = seen.has(127) && seen.has(0);
  console.log((okB ? "ok   " : "FAIL ") + `knob_leds automation recorded -> blinks between ${[...seen].join(" / ")}`);
  if (!okB) failures++;
}
/* 1 秒で消える */
{
  await new Promise(r=>setTimeout(r,1100));
  globalThis.__prints = []; globalThis.tick(); await new Promise(r=>setTimeout(r,90)); globalThis.__prints = []; globalThis.tick();
  const gone = !globalThis.__prints.some(p => p[2] === "OSC / Sample");
  console.log((gone ? "ok   " : "FAIL ") + "osc_vol_overlay disappears after 1 second");
  if (!gone) failures++;
}
/* v1.9.32: "4:Release Echo" が切れずに描かれ、値と重ならない */
{
  variant = Object.assign({}, STATUS, { common_row: 1, edit_row: -1, edit_end: -1,
    pnames: ["Amt Curve", "FX Focus", "Sync", "Release Echo"], pvals: ["Exp 100", "LP20.0k", "ON", "Off"], pnorm: [0, 1, 1, 0] });
  for (let i = 0; i < 3; i++) { globalThis.tick(); await new Promise(r=>setTimeout(r,90)); }
  globalThis.__prints = []; globalThis.tick();
  const nm = globalThis.__prints.find(p => p[2] === "4:Release Echo");
  const val = globalThis.__prints.find(p => p[2] === "LP20.0k");
  const ok = nm && val && nm[0] + globalThis.__tw_ink(nm[2]) < val[0] && val[0] + globalThis.__tw_ink(val[2]) <= 128;
  console.log((ok ? "ok   " : "FAIL ") + "common_relecho_name (\"4:Release Echo\" untruncated, value column x=" + (val ? val[0] : "?") + ")");
  if (!ok) failures++;
}
/* モード名の白黒反転 (v1.9.15): Patch Mode の Behaviour が Punch-In / PunchInRec のときだけ、
 * モード名の文字 + 周囲 1 ドットを白で塗り、文字を黒で描く。画面全体の反転 (v1.9.14) はしない */
const invCases = [
  ["patch_punchin",  { patch_mode: 1, behaviour: 1 }, "Punch-In"],
  ["patch_punchrec", { patch_mode: 1, seq_run: 1, punch_rec: 1 }, "Punch-In Rec"],
  ["patch_toggle",   { patch_mode: 1, behaviour: 0 }, null],
  ["patch_steprec",  { patch_mode: 1, seq_run: 1, seq_rec: 1, behaviour: 1 }, null],
  ["help_punchin",   { patch_mode: 1, behaviour: 1, help: 1 }, null],
  ["edit_punchin",   { behaviour: 1, edit_row: 1, edit_end: 0, pnames:["Cutoff"], pvals:["1k"], pnorm:[0.5] }, null],
];
for (const [name, over, word] of invCases) {
  variant = Object.assign({}, STATUS, over);
  for (let i = 0; i < 3; i++) { globalThis.tick(); await new Promise(r=>setTimeout(r,90)); }
  globalThis.__fills = []; globalThis.__prints = [];
  globalThis.tick();
  const black = globalThis.__prints.filter(p => p[3] === 0);
  const full = globalThis.__fills.some(f => f[0] === 0 && f[1] === 0 && f[2] === 128 && f[3] === 64);
  let ok;
  if (word) {
    /* 黒い文字 = モード名 (Punch-In Rec は "Punch-In" と "Rec" の 2 回)。位置は "Behaviour: " の実幅の直後 (v1.9.17) */
    const parts = word === "Punch-In Rec" ? ["Punch-In", "Rec"] : [word];
    const x0 = 2 + globalThis.text_width("Behaviour: ") - 4;
    const last = black[black.length - 1];
    const inkRight = last ? last[0] + globalThis.__tw_ink(last[2]) : 0;
    const box = [x0 - 1, 16, inkRight - x0 + 2, 9];
    ok = !full && black.length === parts.length && black.every((p, i) => p[2] === parts[i] && p[1] === 17) &&
         black[0][0] === x0 && inkRight + 1 <= 128 &&
         globalThis.__fills.some(f => f[0] === box[0] && f[1] === box[1] && f[2] === box[2] && f[3] === box[3]);
  } else {
    ok = !full && black.length === 0;
  }
  if (ok) console.log("ok   invert/" + name + (word ? ` ("${word}" black on a white box, 1px margin)` : " (no inverted text)"));
  else { console.log("FAIL invert/" + name + ": fills=" + JSON.stringify(globalThis.__fills.slice(0,4)) + " black=" + JSON.stringify(black)); failures++; }
}

/* ---- v1.14.0: スクリーンリーダー。画面・カーソル・値が変わったときだけ host_send_screenreader() を呼ぶ ---- */
{
  const said = [];
  globalThis.host_send_screenreader = (t) => { said.push(String(t)); };
  const run = async (over, ticks) => { variant = Object.assign({}, STATUS, over); for (let i = 0; i < (ticks || 6); i++) { globalThis.tick(); await new Promise(r => setTimeout(r, 60)); } };
  const bad = [];
  const E = { patch_mode: 0, edit_row: -1, common_row: -1, fxsel_row: -1, sys_menu: 0, loop_set: 0, ka: -1, help: 0, shift: 0, touch: null, list: null, loop_state: 0, seq_run: 0, seq_rec: 0, punch_rec: 0, patch_active: 0, behaviour: 0 };
  await run(E); said.length = 0;
  /* 画面が変わる: Patch Mode へ。画面名、パッチ番号、行の FX を読む。同じ状態が続く間は何も読まない */
  await run(Object.assign({}, E, { patch_mode: 1 }));
  const s1 = said.slice(); said.length = 0;
  await run(Object.assign({}, E, { patch_mode: 1 }), 8);
  const quiet = said.length;
  if (s1.length !== 1 || !/^Patch Mode, Patch 1, Row 1 /.test(s1[0]) || !/Toggle, stopped/.test(s1[0]) || quiet !== 0) bad.push(`Patch Mode: said ${JSON.stringify(s1)}, then ${quiet} more while nothing changed`);
  /* Behaviour が変わる (値): 止まってから 1 回 */
  said.length = 0; await run(Object.assign({}, E, { patch_mode: 1, behaviour: 1 }), 8);
  if (said.length !== 1 || said[0] !== "Punch-In, stopped") bad.push("Behaviour: " + JSON.stringify(said));
  /* Morph Edit: 画面名 → ノブに触れると「名前: 値」→ 値が変わると、止まってから値だけ */
  const M = Object.assign({}, E, { edit_row: 1, edit_end: 0, pnames: ["Cutoff", "Resonance", "Type"], pvals: ["200Hz", "30%", "LP"] });
  said.length = 0; await run(M);
  const m1 = said.slice(); said.length = 0;
  await run(Object.assign({}, M, { touch: { knob: 2, value: "30%" } }));
  const m2 = said.slice(); said.length = 0;
  for (const v of ["31%", "33%", "36%"]) await run(Object.assign({}, M, { pvals: ["200Hz", v, "LP"], touch: { knob: 2, value: v } }), 1);
  const during = said.length;
  await run(Object.assign({}, M, { pvals: ["200Hz", "36%", "LP"], touch: { knob: 2, value: "36%" } }), 8);
  if (m1.join("|") !== "Morph Edit, row 2, Start" || m2.join("|") !== "Resonance: 30%" || during !== 0 || said.join("|") !== "36%")
    bad.push(`Morph Edit: ${JSON.stringify(m1)} / touch ${JSON.stringify(m2)} / ${during} while turning / after ${JSON.stringify(said)}`);
  /* System Settings: カテゴリ名、カーソルの項目と値。カーソルが動くと次の項目 */
  const SY = Object.assign({}, E, { sys_menu: 1, sys: [1, 1, 0, 0, 0], pnames: ["Line In", "Line-In Gate"], pvals: ["On", ""] });
  said.length = 0; await run(SY);
  const y1 = said.slice(); said.length = 0;
  await run(Object.assign({}, SY, { sys: [1, 1, 1, 0, 0] }));
  if (y1.join("|") !== "Audio. Line In. On" || said.join("|") !== "Line-In Gate") bad.push(`System Settings: ${JSON.stringify(y1)} / ${JSON.stringify(said)}`);
  /* FX Select: 行の番号と、選んでいる FX の名前 */
  said.length = 0; await run(Object.assign({}, E, { fxsel_row: 2, fxsel_idx: 0 }));
  if (said.join("|") !== "FX Select, row 3. None") bad.push("FX Select: " + JSON.stringify(said));
  /* 読み上げの関数が無い Schwung でも落ちない */
  delete globalThis.host_send_screenreader;
  let threw = "";
  try { await run(Object.assign({}, E, { patch_mode: 1 })); await run(E); } catch (e) { threw = String(e); }
  if (threw) bad.push("without host_send_screenreader: " + threw);
  if (bad.length) { console.log("FAIL screen_reader: " + bad.join("; ")); failures++; }
  else console.log('ok   screen_reader: screen / item / value changes are announced once (values after they settle), nothing while idle, and no error without the host function');
}

globalThis.onMidiMessageInternal && globalThis.onMidiMessageInternal([0x0b,0xB0,49,127]);
globalThis.onUnload && globalThis.onUnload();
console.log("btnLED calls:", globalThis.__btn, " padLED calls:", globalThis.__leds,
            " backLED(help) lit:", globalThis.__backled);
if (failures) { console.log(failures + " screen(s) failed"); process.exit(1); }
