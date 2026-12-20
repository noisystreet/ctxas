#!/bin/sh
# FSETP（`setp.{eq,ne,lt,le,gt,ge}.f32`）：真字节、位域、比较码表（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：fsetp-sass.txt
#
# 两个源都要**算出来**（add.f32 / mul.f32 的结果）—— 直接读参数 ptxas 会折成常量 bank。
# 谓词必须**用掉**（selp），否则 ptxas 会把整条 setp 删掉（第一次探针就是这么空的）。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
for p in probe_reg probe_imm; do
    echo "## $p"
    ptxas -arch=sm_80 "$p.ptx" -o "$tmp/$p.cubin"
    nvdisasm -c -hex "$tmp/$p.cubin" | grep -E 'FSETP' -A1
done
