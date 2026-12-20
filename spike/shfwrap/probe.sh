#!/bin/sh
# SHF 的 `.W`（环绕）档：`shf.l.wrap.b32` / `shf.r.wrap.b32`（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：shfwrap-sass.txt
#
# 探针里 4 条：两条位移量是参数（常量 bank）、两条是立即数 7。
# 注意：位移量取 4 这种「能被 ptxas 折掉」的值时，ptxas 会改用 LEA.HI（不是 SHF）——
#   那样既看不到 SHF 字节，也当不了对照。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
ptxas -arch=sm_80 probe.ptx -o "$tmp/probe.cubin"
nvdisasm -c -hex "$tmp/probe.cubin" | grep -E 'SHF\.' -A1
