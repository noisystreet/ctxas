#!/bin/sh
# `cvt.u64.u32` / `cvt.s64.s32`（32 → 64 位，ptxas 当 oracle）。
#
# 用法：sh probe.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：cvt64-sass.txt
#
# ⚠️ ptxas 把高半放进 **UR（uniform 寄存器）**：`USHF.R.S32.HI UR4, URZ, 0x1f, UR4`
#    + `HFMA2.MMA R3, -RZ, RZ, 0, 0`（造 0）。ctxas 没有 uniform 数据通路 —— 用普通
#    寄存器对（低半 IMAD.MOV.U32 + 高半 0 / SHF.R.S32.HI 0x1f），语义一样。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
ptxas -arch=sm_80 probe.ptx -o "$tmp/probe.cubin"
nvdisasm -c -hex "$tmp/probe.cubin" | sed -n '/\.text\.k/,/EXIT/p'
