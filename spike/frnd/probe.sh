#!/bin/sh
# FRND（`cvt.r*i.f32.f32`）：真字节与字段（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：frnd-sass.txt
#
# 源必须是**算出来的**（`add.f32` 的结果）—— 直接读参数 ptxas 会折成常量 bank。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
ptxas -arch=sm_80 probe.ptx -o "$tmp/probe.cubin"
nvdisasm -c -hex "$tmp/probe.cubin" | grep -E 'FRND' -A1
