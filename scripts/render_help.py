#!/usr/bin/env python3
"""render_help.py — ヘルプ画像 (img/help_*.png) を原稿 (docs/help_ja, docs/help_en) から作る

使い方:  python3 scripts/render_help.py /path/to/k8x12.ttf
  - フォントは k8x12 (12px ビットマップ。TTF に埋め込まれた 12px のビットマップをそのまま使う)
  - 上端に scripts/help_header.png (128x52 相当、言語切替表示 + ロゴ) を貼り、その下に原稿を 1 行 12px で描く
  - 本文の開始位置: x = 7 (左端から 7 ドット空ける。v1.9.9 で 2 → 7)、y = 52
  - アンチエイリアスなし・白黒 2 値。保存形式は従来どおり RGBA
  - 文字のインクは x=125 まで。x=126 は隙間、x=127 はスクロールバー (v1.9.40) の列なので、
    x=126 以降にかかる行があればエラーで止める (原稿の改行位置を直すこと)。ヘッダ画像も同じ条件で検査する
  - 最後に各画像の高さを表示する。ui.js の HELP_IMG の h: をこの値に合わせること
"""
import os, sys
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER = os.path.join(ROOT, "scripts", "help_header.png")
X0, Y0, LINE_H, W = 7, 52, 12, 128
INK_MAX = 126   # インクの右端 (この x 座標を含まない)。x=126 は隙間、x=127 はスクロールバー
PAGES = [("main", "1_edit_mode"), ("fxsel", "2_fx_select"), ("morph", "3_morph_edit"),
         ("common", "4_common_edit"), ("patch", "5_patch_mode_stop"), ("playing", "6_patch_mode_play"),
         ("system", "7_system_settings")]   # v1.10.0: System Settings (パッチバンク / 命名画面を含む)

def main():
    font = ImageFont.truetype(sys.argv[1], 12)
    hdr = Image.open(HEADER).convert("1")
    bad = 0
    hb = hdr.crop((0, 0, W, Y0)).crop((INK_MAX, 0, W, Y0)).getbbox()
    if hb:
        print("OVERFLOW header: ink at x>=%d" % INK_MAX); bad += 1
    for kind, stem in PAGES:
        for lang in ("en", "ja"):
            src = os.path.join(ROOT, "docs", "help_" + lang, "%s_%s.txt" % (lang, stem))
            lines = open(src, encoding="utf-8").read().rstrip("\n").split("\n")
            im = Image.new("1", (W, Y0 + LINE_H * len(lines)), 0)
            im.paste(hdr.crop((0, 0, W, Y0)), (0, 0))
            d = ImageDraw.Draw(im); d.fontmode = "1"
            for i, ln in enumerate(lines):
                # はみ出し検査: 実際に描いて、インクの右端を測る
                t = Image.new("1", (400, LINE_H + 2), 0); td = ImageDraw.Draw(t); td.fontmode = "1"
                td.text((0, 0), ln, font=font, fill=255)
                bb = t.getbbox()
                if bb and X0 + bb[2] > INK_MAX:
                    print("OVERFLOW +%dpx %s:%d %r" % (X0 + bb[2] - INK_MAX, src, i + 1, ln)); bad += 1
                d.text((X0, Y0 + LINE_H * i), ln, font=font, fill=255)
            out = os.path.join(ROOT, "img", "help_%s_%s.png" % (kind, lang))
            im.convert("RGBA").save(out)
            print("%-24s h: %d" % (os.path.basename(out), im.size[1]))
    if bad:
        sys.exit(1)

if __name__ == "__main__":
    main()
