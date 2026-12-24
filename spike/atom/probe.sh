#!/bin/sh
# `atom.*`（PTX 原子）→ ATOMG 的真字节与字段（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （需要 ptxas + nvdisasm；PATH 里没有时会去 /usr/local/cuda/bin）
# 输出快照：atom-sass.txt
#
# ⚠️ 必须 `--opt-level=0`：ptxas 默认（-O3）会把普通的 `atom.global.add.u32` 折成
# **warp 聚合**（VOTE.ANY / POPC / SHFL 一长串 + 条件重试），看不到单条 ATOMG 的编码。
# -O0 才是「一条 PTX atom = 一条 SASS」的形态。
#
# 三份探针：
#   probe_ops32.ptx   —— 32 位族（add / inc / dec / exch / and / or / xor / min / max /
#                        cas / add.f32）；**每个结果都 st.global 回去**（结果没人用时
#                        ptxas 折成 RED —— 见 probe_generic）
#   probe_ops64.ptx   —— 64 位族（add.u64 / exch.b64 / and|or|xor.b64 / min|max .s64/.u64 /
#                        cas.b64 / add.f64）
#   probe_generic.ptx —— generic 空间（没有 .global）+ 结果没人用的形态
set -eu
cd "$(dirname "$0")"
if ! command -v ptxas >/dev/null 2>&1; then
	PATH=/usr/local/cuda/bin:$PATH
	export PATH
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh（ptxas --opt-level=0 -arch=sm_80 + nvdisasm -c -hex 当 oracle）"
for f in probe_ops32 probe_ops64 probe_generic; do
	echo
	echo "## $f.ptx"
	ptxas --opt-level=0 -arch=sm_80 "$f.ptx" -o "$tmp/$f.cubin"
	nvdisasm -c -hex "$tmp/$f.cubin" >"$tmp/$f.sass"
	python3 - "$tmp/$f.sass" <<'PY'
import re
import sys

ins = re.compile(r"/\*([0-9a-f]{4})\*/\s+(.*?)\s*;")
hexw = re.compile(r"/\*\s*0x([0-9a-f]{16})\s*\*/")
lines = open(sys.argv[1]).read().splitlines()
for i, line in enumerate(lines):
    m = ins.search(line)
    if not m or not ("ATOM" in m.group(2) or m.group(2).startswith("RED")):
        continue
    h1, h2 = hexw.search(line), hexw.search(lines[i + 1])
    lo, hi = int(h1.group(1), 16), int(h2.group(1), 16)
    w0, w1, w2, w3 = lo & 0xFFFFFFFF, lo >> 32, hi & 0xFFFFFFFF, hi >> 32
    print(f"{m.group(1)}  {m.group(2)}")
    print(f"    w0={w0:#010x} w1={w1:#010x} w2={w2:#010x} w3={w3:#010x}")
    print(
        f"    dst=w0.b2={((w0 >> 16) & 0xff):#04x} addr=w0.b3={((w0 >> 24) & 0xff):#04x}"
        f" src=w1.low8={(w1 & 0xff):#04x}"
        f" type=w2[9..11]={((w2 >> 9) & 0x7)} op=w2[23..26]={((w2 >> 23) & 0xf)}"
        f" pred=w2[17..19]={((w2 >> 17) & 0x7)} new=w2.low8={(w2 & 0xff):#04x}"
    )
PY
done
