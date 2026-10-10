export function setLED(note, color, force) { globalThis.__leds = (globalThis.__leds||0)+1; }
export function setButtonLED(cc, color, force) {
  globalThis.__btn = (globalThis.__btn||0)+1;
  /* 最後に送った色 (ノブ LED の検査用、v1.9.42) */
  globalThis.__btncol = globalThis.__btncol || {}; globalThis.__btncol[cc] = color;
  /* Mute(88) が点灯した回数 = ヘルプ表示中の点滅を確認するため */
  if (cc === 88 && color) globalThis.__backled = (globalThis.__backled||0)+1;
}
