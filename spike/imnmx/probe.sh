#!/bin/sh
# IMNMX（`max/min.s32/u32`）的真字节与字段（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （需要 PATH 里有 ptxas + nvdisasm）
# 输出快照：imnmx-sass.txt
#
# 两份探针：
#   probe_mixed.ptx —— max.s32 的立即数源（`IMNMX R11, R0, 0x7, !PT`）+ 寄存器源 + min.s32
#   probe_signs.ptx —— max.u32 / min.u32 / min.s32 / max.s32 四组合（定 w2 的两位）
# 同样**每条单独 st.global**：相加会被 ptxas 折成别的指令（shr 那边踩过）。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
for f in probe_mixed probe_signs; do
	echo
	echo "## $f.ptx"
	ptxas -arch=sm_80 "$f.ptx" -o "$tmp/$f.cubin"
	nvdisasm -c -hex "$tmp/$f.cubin" | grep -E 'IMNMX' -A1
done
