#!/bin/sh
# ISETP 的**有符号**档（bit9）与 **`.EX`** 档（64 位比较的高半）—— ptxas 当 oracle。
#
# 用法：sh probe.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：isetp64.sass.txt
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
for f in probe_signed probe_64 probe_boolop; do
    echo "## $f"
    ptxas -arch=sm_80 "$f.ptx" -o "$tmp/$f.cubin"
    nvdisasm -c -hex "$tmp/$f.cubin" | grep -E 'ISETP' -A1 |
        sed -e 's#/\* 0x[0-9a-f]* \*/##' -e 's/[[:space:]]*$//' | grep -v '^$'
done
