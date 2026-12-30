#!/usr/bin/env python3
"""make_help_json.py — Schwung のヘルプ画面 (Global Settings > System > Help) 用の help.json を、英語のヘルプ原稿 (docs/help_en/*.txt) から作る。

使い方:  python3 scripts/make_help_json.py        (リポジトリのルートで。help.json を書き出す)

Schwung の決まり (docs/MODULES.md "Help Content (help.json)"):
  - 最上位に children が必須 (無いと黙って捨てられる)。枝 = {title, children}、葉 = {title, lines}
  - 1 行は折り返されず、x=127 を超えた分は黙って消える。描き始めは x=4。幅は文字数ではなくピクセルで測る
    (フォントは字ごとに幅を詰めたプロポーショナル)。文字は ASCII だけ
このスクリプトは原稿を段落に戻してから、Schwung のフォントの字幅で 124 ドットに収まるよう折り返す。
"""
import json, os, re, sys

# Schwung のフォント (scripts/generate_font.py の FONT、5x7) の字ごとの幅。chr(32)〜chr(126)。字間は 1 ドット
_W = "51355552335525255355555555224545555555555355555555555555555353553554555553443555555555555553135"
WIDTH = {chr(32 + i): int(c) for i, c in enumerate(_W)}
ORIGIN_X, RIGHT = 4, 127

def right_edge(line):
    x, last = ORIGIN_X, ORIGIN_X - 1
    for ch in line:
        w = WIDTH[ch]
        last = x + w - 1
        x += w + 1
    return last

REPL = {"\u2192": "->", "\u2190": "<-", "\u2212": "-", "\u301c": "-", "\uff5e": "-", "\u2026": "...", "\u00d7": "x", "\u2252": "~",
        "\u30fb": "-", "\u2013": "-", "\u2014": "-", "\u2018": "'", "\u2019": "'", "\u201c": '"', "\u201d": '"', "\u00b1": "+-", " (\u2261)": "", "\u2261": ""}
def ascii_only(s, where):
    for k, v in REPL.items(): s = s.replace(k, v)
    bad = [c for c in s if c not in WIDTH]
    if bad: sys.exit("non-ASCII character %r in %s: %s" % (bad[0], where, s))
    return s

def wrap(text, first, rest):
    """text を幅に収まる行へ。1 行目は first、2 行目以降は rest で始める"""
    out, cur = [], first
    for word in text.split():
        trial = (cur + " " + word) if cur.strip() else (cur + word)
        if right_edge(trial) <= RIGHT: cur = trial
        else:
            if cur.strip(): out.append(cur)
            cur = rest + word
            if right_edge(cur) > RIGHT: sys.exit("a single word does not fit: " + word)
    if cur.strip(): out.append(cur)
    return out

def reflow(raw):
    """原稿の 1 節 (行のリスト) → help.json の lines。
    字下げの無い行 = 見出し (":" で終わる) か段落の文。字下げのある行 = 直前の見出しの説明 (つなげて折り返し、1 文字下げる)"""
    lines, para, body = [], [], []
    def flush_para():
        nonlocal para
        if para: lines.extend(wrap(" ".join(para), "", "")); para = []
    def flush_body():
        nonlocal body
        if body: lines.extend(wrap(" ".join(body), " ", " ")); body = []
    for ln in raw:
        if not ln.strip():
            flush_para(); flush_body()
            if lines and lines[-1] != "": lines.append("")
            continue
        if ln.startswith(" "):
            flush_para(); body.append(ln.strip())
        else:
            flush_body()
            if para and para[-1].rstrip().endswith(":"): flush_para()
            para.append(ln.strip())
    flush_para(); flush_body()
    while lines and lines[-1] == "": lines.pop()
    return lines

SCREENS = [("en_1_edit_mode.txt", "Edit Mode"), ("en_2_fx_select.txt", "FX Select"), ("en_3_morph_edit.txt", "Morph Edit"),
           ("en_4_common_edit.txt", "Common Edit"), ("en_5_patch_mode_stop.txt", "Patch Mode (stopped)"),
           ("en_6_patch_mode_play.txt", "Patch Mode (playing)"), ("en_7_system_settings.txt", "System Settings")]

def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    children = [{"title": "Overview", "lines": reflow([
        "Freaky Tweaker is a multi-effect for live jams. Up to 4 FX rows change together with one knob (FX Amount).",
        "",
        "It also has a patch sequencer, sound generators, a sampler and a tempo-synced looper.",
        "",
        "Inside the module, press Mute on any screen for the manual of that screen. The topics below carry the same text."])}]
    widest = 0
    for fn, title in SCREENS:
        src = open(os.path.join(root, "docs", "help_en", fn), encoding="utf-8").read().split("\n")
        src = [ascii_only(l.rstrip().replace("\u25a0", "\x00"), fn) if "\u25a0" not in l else "\x00" + ascii_only(l.replace("\u25a0", "").strip(), fn) for l in src]
        sections, cur_title, cur = [], "Basics", []
        for l in src[1:]:                      # 1 行目は画面の題名 ("Edit Mode Manual")
            if l.startswith("\x00"):
                if any(x.strip() for x in cur): sections.append((cur_title, cur))
                cur_title, cur = l[1:], []
            else: cur.append(l)
        if any(x.strip() for x in cur): sections.append((cur_title, cur))
        kids = []
        for t, raw in sections:
            ls = reflow(raw)
            for x in ls: widest = max(widest, right_edge(x))
            kids.append({"title": t, "lines": ls})
        children.append({"title": title, "children": kids})
    for c in children:
        for x in c.get("lines", []): widest = max(widest, right_edge(x))
    assert widest <= RIGHT, widest
    out = {"title": "Freaky Tweaker", "children": children}
    with open(os.path.join(root, "help.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(out, f, indent=1, ensure_ascii=True); f.write("\n")
    n = sum(len(k["lines"]) for c in children for k in c.get("children", [c]))
    print("help.json: %d topics, %d lines, widest line ends at x=%d (limit %d)" % (sum(len(c.get("children", [c])) for c in children), n, widest, RIGHT))

if __name__ == "__main__": main()
