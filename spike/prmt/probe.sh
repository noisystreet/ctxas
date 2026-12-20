#!/bin/sh
# PRMT（`prmt.b32`）的真字节与字段（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：prmt-sass.txt
#
#   probe.ptx       —— 寄存器源（选择子 / 两个数据字都是寄存器）
#   probe_const.ptx —— 选择子是立即数（0x5410）/ 两个数据字来自参数（常量 bank）
#
# 注意：三条 prmt 的**选择子要不同**，否则会被 ptxas CSE 折成一条。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
for f in probe probe_const; do
	echo
	echo "## $f.ptx"
	ptxas -arch=sm_80 "$f.ptx" -o "$tmp/$f.cubin"
	nvdisasm -c -hex "$tmp/$f.cubin" | grep -E 'PRMT' -A1
done
