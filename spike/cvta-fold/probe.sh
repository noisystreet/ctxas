#!/bin/sh
# `cvta.to.global.u64` 在 SASS 里到底变成什么？—— 用 ptxas 当 oracle。
#
# 用法：sh probe.sh [hacc 产物.ptx]
# 默认语料：../../../hacc/build/tests/e2e_tid_kernel.ptx（24 行，含一条 cvta）
# 输出快照：[`tid_kernel.sass.txt`](tid_kernel.sass.txt)
set -eu
ptx=${1:-../../../hacc/build/tests/e2e_tid_kernel.ptx}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 语料：$ptx"
echo "# 生成：sh probe.sh"
echo
echo "## 源 PTX 里与 cvta / 访存有关的那几行"
grep -nE "cvta|ld\.param|st\.global|ld\.global" "$ptx" || true
echo
echo "## ptxas 汇编 + nvdisasm 反汇编（整段）"
ptxas -arch=sm_80 "$ptx" -o "$tmp/k.cubin"
nvdisasm -c "$tmp/k.cubin"
