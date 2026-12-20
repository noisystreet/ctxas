#!/bin/sh
# FFMA（`fma.rn.f32`）的真字节与字段（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （需要 PATH 里有 ptxas + nvdisasm）
# 输出快照：ffma-sass.txt
#
# 一条探针两种形态：
#   fma.rn.f32 %f4, %f1, %f2, %f3;          → FFMA R5, R0, R5, R7        （寄存器三源）
#   fma.rn.f32 %f5, %f1, 0f40000000, %f3;   → FFMA R7, R0, 2, R7         （浮点立即数 = 位模式）
# **每条各写一个 st.global**：合起来 ptxas 会折成别的指令（imnmx 那边踩过）。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
ptxas -arch=sm_80 probe.ptx -o "$tmp/probe.cubin"
nvdisasm -c -hex "$tmp/probe.cubin" | grep -E 'FFMA' -A1
