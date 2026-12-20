#!/bin/sh
# `mul.lo.s32`（→ IMAD Rd, Ra, Rb|imm, RZ）的真字节（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （需要 PATH 里有 ptxas + nvdisasm）
# 输出快照：mullo-sass.txt
#
# 探针注意：三条乘法要**取不同操作数** —— 全写 `%r1 * 5` 会被 ptxas CSE 折成一条
# （第一版就这么白拍了）。这里留了两条形态：立即数源、整数参数（落常量 bank）。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
ptxas -arch=sm_80 probe.ptx -o "$tmp/probe.cubin"
nvdisasm -c -hex "$tmp/probe.cubin" | grep -E 'IMAD' -A1
