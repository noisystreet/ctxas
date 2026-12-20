#!/bin/sh
# `shr.u64` 的 SASS 形态（64 位右移的低半是 **funnel 型** SHF）。
#
# 用法：sh probe.sh [artifact.ptx]   （PATH 里要有 ptxas + nvdisasm）
# 输出快照：shr64.sass.txt（用 `sh probe.sh ../../../hacc/build/tests/e2e_ptr_diff.ptx` 生成）
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
for f in probe.ptx ${1:+"$1"}; do
    echo "## $f"
    ptxas -arch=sm_80 "$f" -o "$tmp/a.cubin"
    nvdisasm -c -hex "$tmp/a.cubin" | grep -E 'SHF' -A1
done
