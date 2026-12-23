#!/usr/bin/env python3
"""控制字 w3 的字段解码 + 分布（ptxas 当 oracle）。

用法：python3 fields.py <cubin> [--show LDS]

2026-12 实测定位出的布局（Volta+）：
    bit  9..12  stall（发射下一条前等几拍）
    bit 13      yield
    bit 14..16  写屏障（7 = 不用）
    bit 17..19  读屏障（7 = 不用）
    bit 20..25  等待掩码（6 个屏障位）
    bit 26..29  reuse
"""
import collections
import re
import subprocess
import sys


def fields(w):
    return {
        "stall": (w >> 9) & 0xF,
        "yield": (w >> 13) & 1,
        "wbar": (w >> 14) & 7,
        "rbar": (w >> 17) & 7,
        "wait": (w >> 20) & 0x3F,
        "reuse": (w >> 26) & 0xF,
    }


def main() -> int:
    cubin = sys.argv[1]
    show = sys.argv[3] if len(sys.argv) > 3 and sys.argv[2] == "--show" else None
    out = subprocess.run(["nvdisasm", "-c", "-hex", cubin], capture_output=True, text=True).stdout
    lines = out.splitlines()
    rows = []
    for i, line in enumerate(lines):
        m = re.match(r"\s*/\*([0-9a-f]+)\*/\s+(.*?);\s*/\*\s*0x([0-9a-f]{16})\s*\*/", line)
        if not m or i + 1 >= len(lines):
            continue
        m2 = re.search(r"0x([0-9a-f]{16})", lines[i + 1])
        if not m2:
            continue
        w3 = int(m2.group(1), 16) >> 32
        rows.append((m.group(1), m.group(2).strip(), w3))
    print(f"{len(rows)} 条指令")
    keys = ("stall", "yield", "wbar", "rbar", "wait", "reuse")
    for k in keys:
        c = collections.Counter(fields(w3)[k] for _, _, w3 in rows)
        print(f"  {k:>6}: {dict(sorted(c.items()))}")
    if show:
        for i, (addr, text, w3) in enumerate(rows):
            if show in text:
                for a, t, w in rows[i : i + 4]:
                    f = fields(w)
                    print(f"  {a} stall={f['stall']:>2} wbar={f['wbar']} wait={f['wait']:#04x}  {t[:52]}")
                print("  ---")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
