#!/bin/sh
# SHF.R（`shr.s32/u32` → `SHF.R.{S32,U32}.HI`）的真字节与字段（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （需要 PATH 里有 ptxas + nvdisasm）
# 输出快照：shr-sass.txt
#
# 为什么必须"每条都单独存"：第一版把六条 shr 的结果相加输出 —— ptxas 把它们
# 融成 `LEA.HI`（`LEA.HI R2, R0, R5, RZ, 0x1e` 之类），**SHF.R 根本不出现在产物里**。
# 每条单独 st.global 才能拿齐 4 种（imm/reg × s32/u32）的干净样本。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
ptxas -arch=sm_80 probe.ptx -o "$tmp/probe.cubin"
nvdisasm -c -hex "$tmp/probe.cubin" | grep -E 'SHF' -A1
