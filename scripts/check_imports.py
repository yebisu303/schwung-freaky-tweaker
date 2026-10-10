#!/usr/bin/env python3
"""ui.js が import するシンボルが Schwung 側に実在するかを検証する。

存在しないシンボルを import すると ES モジュールの読み込みが失敗し、
**モジュールが起動しない** (v0.78 で MoveSession という存在しない名前を
使ってしまい、起動しなくなった)。

使い方: python3 scripts/check_imports.py <schwung のソース dir>
        (例: /tmp/schwung/src)
省略時は検証をスキップして成功扱いにする (CI 以外では Schwung が無いため)。
"""
import re, sys, os

def main():
    if len(sys.argv) < 2 or not os.path.isdir(sys.argv[1]):
        print("check_imports: Schwung のソースが無いのでスキップ")
        return 0
    root = sys.argv[1]
    u = open(os.path.join(os.path.dirname(__file__), '..', 'ui.js')).read()
    bad = []
    for m in re.finditer(r"import\s*\{(.*?)\}\s*from\s*'(/data/UserData/schwung/shared/[^']+)'", u, re.S):
        path = m.group(2).replace('/data/UserData/schwung/', root.rstrip('/') + '/')
        if not os.path.exists(path):
            bad.append(f"{path}: ファイルが無い"); continue
        src = open(path).read()
        names = []
        for line in m.group(1).split(','):
            line = re.sub(r'/\*.*?\*/', '', line, flags=re.S).strip()
            if line: names.append(line)
        for n in names:
            if not re.search(r'export\s+(const|function|let|var)\s+%s\b' % re.escape(n), src):
                bad.append(f"{os.path.basename(path)}: {n} が無い")
    if bad:
        print("check_imports: 存在しないシンボルを import している (起動しなくなる):")
        for b in bad: print("  " + b)
        return 1
    print("check_imports: ui.js の import はすべて実在する")
    return 0

sys.exit(main())
