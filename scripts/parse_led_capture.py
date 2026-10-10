#!/usr/bin/env python3
"""
parse_led_capture.py — schwung の led_capture.log から
Move実機が送っているLEDコマンドを復元する。

使い方:
    python3 scripts/parse_led_capture.py led_capture.log
    python3 scripts/parse_led_capture.py led_capture.log --cc 40 41 42 43

ログ1行は 1 USB-MIDIパケットの [status, d1, d2] に相当する
(CINバイトは記録されない)。sysexは 0xF0 で始まり 0xF7 で終わるので、
バイト列を連結して復元する。
"""
import re
import sys

LINE = re.compile(
    r"st=0x([0-9A-Fa-f]{2}).*?d1=(\d+)\s+d2=(\d+)"
)


def parse(path):
    """ログを (種別, データ) のリストに変換する"""
    events = []
    sysex = None
    with open(path, "r", errors="replace") as f:
        for line in f:
            m = LINE.search(line)
            if not m:
                continue
            st = int(m.group(1), 16)
            d1 = int(m.group(2))
            d2 = int(m.group(3))
            triple = [st, d1, d2]

            if sysex is not None:
                for b in triple:
                    sysex.append(b)
                    if b == 0xF7:
                        events.append(("sysex", sysex))
                        sysex = None
                        break
                continue

            if st == 0xF0:
                sysex = [0xF0, d1, d2]
                if 0xF7 in (d1, d2):
                    events.append(("sysex", sysex))
                    sysex = None
            elif st & 0xF0 == 0xB0:
                events.append(("cc", [st, d1, d2]))
            elif st & 0xF0 == 0x90:
                events.append(("note", [st, d1, d2]))
    return events


def describe_sysex(b):
    """Ableton LED sysex を人間可読に"""
    if len(b) >= 9 and b[1:7] == [0x00, 0x21, 0x1D, 0x01, 0x01, 0x3B]:
        subcmd = b[7]
        idx = b[8]
        payload = b[9:-1]
        return "AbletonLED subcmd=0x%02X idx=%d(0x%02X) payload=%s" % (
            subcmd, idx, idx, " ".join("%02X" % x for x in payload)
        )
    return None


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    path = sys.argv[1]
    want = None
    if "--cc" in sys.argv:
        i = sys.argv.index("--cc")
        want = set(int(x) for x in sys.argv[i + 1:])

    events = parse(path)
    print("total events: %d" % len(events))
    seen = {}

    for kind, data in events:
        if kind == "sysex":
            desc = describe_sysex(data)
            idx = data[8] if len(data) > 8 else None
            if want is not None and idx not in want:
                continue
            key = ("sysex", tuple(data))
            if key in seen:
                seen[key] += 1
                continue
            seen[key] = 1
            print("\nSYSEX (%d bytes)" % len(data))
            if desc:
                print("  " + desc)
            print("  bytes: " + " ".join("0x%02X" % x for x in data))
            print("  ui.js: [" + ", ".join("0x%02X" % x for x in data) + "]")
        else:
            if want is not None and data[1] not in want:
                continue
            key = (kind, tuple(data))
            if key in seen:
                seen[key] += 1
                continue
            seen[key] = 1
            print("%-4s status=0x%02X d1=%d d2=%d" % (kind, data[0], data[1], data[2]))

    print("\n--- unique commands: %d ---" % len(seen))


if __name__ == "__main__":
    sys.exit(main() or 0)
