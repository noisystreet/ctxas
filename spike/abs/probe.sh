#!/bin/sh
# IABS（`abs.s32`）的真字节与字段（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：abs-sass.txt
#
#   probe.ptx     —— `abs.s32` 的参数源（ptxas 折成常量 bank）+ 一条寄存器源
#   probe_reg.ptx —— 两条**寄存器源**（R0 / R2）—— 用来定「源在 w1 还是 byte3」
#                    （只拍 R0 的话两个字段都是 0，看不出源在哪）
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
for f in probe probe_reg; do
	echo
	echo "## $f.ptx"
	ptxas -arch=sm_80 "$f.ptx" -o "$tmp/$f.cubin"
	nvdisasm -c -hex "$tmp/$f.cubin" | grep -E 'IABS' -A1
done
