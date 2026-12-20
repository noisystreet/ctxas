#!/bin/sh
# F2I（`cvt.r*i.{s32,u32}.f32`）的真字节与字段（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：f2i-sass.txt
#
#   probe_round.ptx —— 四种舍入（rzi/rmi/rpi/rni）→ 定 w2 的 bit14..15
#   probe_reg.ptx   —— 源是寄存器（不是参数）→ 定「源在 w1」+ s32/u32 的 bit8
#
# 注意：源直接从参数读时 ptxas 会折成常量 bank（w0 变 0x7b05）—— 要看寄存器源得先算一步。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
for f in probe_round probe_reg; do
	echo
	echo "## $f.ptx"
	ptxas -arch=sm_80 "$f.ptx" -o "$tmp/$f.cubin"
	nvdisasm -c -hex "$tmp/$f.cubin" | grep -E 'F2I' -A1
done
