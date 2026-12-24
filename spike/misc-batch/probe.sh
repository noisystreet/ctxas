#!/bin/sh
# 第 1 步小件批（`neg.s32` / `not.b32` / `popc.b32` / `clz.b32` / `brev.b32` / `mul.lo.s64`）
# 的 ptxas 真实字节与字段。
#
# 用法：sh probe.sh        （需要 ptxas + nvdisasm；PATH 里没有时会去 /usr/local/cuda/bin）
# 输出快照：misc-sass.txt
#
# 为什么用 `--opt-level=0`：-O3 会把参数放进 uniform register（UIMAD / ULDC），
# 看不到「一条普通寄存器指令」的形态；-O0 才是 unoptimized 的直白形态。
set -eu
cd "$(dirname "$0")"
if ! command -v ptxas >/dev/null 2>&1; then
	PATH=/usr/local/cuda/bin:$PATH
	export PATH
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh（ptxas --opt-level=0 -arch=sm_80 + nvdisasm -c -hex 当 oracle）"
tmpc="$tmp/probe.cubin"
ptxas --opt-level=0 -arch=sm_80 probe.ptx -o "$tmpc"
nvdisasm -c -hex "$tmpc" >"$tmp/probe.sass"

python3 - "$tmp/probe.sass" <<'PY'
import re
import sys

ins = re.compile(r"/\*([0-9a-f]{4})\*/\s+(.*?)\s*;")
hexw = re.compile(r"/\*\s*0x([0-9a-f]{16})\s*\*/")
want = ("POPC", "BREV", "FLO", "LOP3", "IADD3", "IMAD")
lines = open(sys.argv[1]).read().splitlines()
for i, line in enumerate(lines):
    m = ins.search(line)
    if not m or not m.group(2).startswith(want):
        continue
    h1, h2 = hexw.search(line), hexw.search(lines[i + 1])
    lo, hi = int(h1.group(1), 16), int(h2.group(1), 16)
    print(f"{m.group(1)}  {m.group(2)}")
    print(f"    w0={lo & 0xFFFFFFFF:#010x} w1={lo >> 32:#010x} "
          f"w2={hi & 0xFFFFFFFF:#010x} w3={hi >> 32:#010x}")
PY
