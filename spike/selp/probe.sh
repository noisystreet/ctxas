#!/bin/sh
# SEL / FSEL（`selp.b32|u32` → SEL、`selp.f32` → FSEL）的真字节与字段（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：selp-sass.txt
#
#   probe.ptx       —— 寄存器源 + P0 / !P1 / !P2 三个谓词（定 w2 的位域）
#   probe_const.ptx —— 常量 bank 源（c[0x0][…]）
#   probe_fsel.ptx  —— selp.f32 → FSEL（另一个 opcode，0x…08）
#
# 注意：`selp` 的源和谓词**必须互不相关**，否则 ptxas 会把整个 selp 折成 IMNMX
# （第一版写 `setp.gt %p, %r1, %r2; selp %r3, %r1, %r2, %p` 就被折成 max 了）。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
for f in probe probe_const probe_fsel; do
	echo
	echo "## $f.ptx"
	ptxas -arch=sm_80 "$f.ptx" -o "$tmp/$f.cubin"
	nvdisasm -c -hex "$tmp/$f.cubin" | grep -E 'SEL |FSEL ' -A1
done
