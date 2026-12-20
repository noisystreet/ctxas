#!/bin/sh
# `sub.s64`：两半的形态（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：sub64.sass.txt
#
# 结论：低半 `IADD3   Rd, Pn, Ra, -Rb, RZ`（取反 = 借位）
#       高半 `IADD3.X Rd, Ra, ~Rb, RZ, Pn, !PT`（**按位非**）
#       `-` 与 `~` 是**同一个 w1 bit31**（文本不同而已）。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
echo "## probe_uniform（参数都在 uniform 数据通路 → UIADD3，形态一样）"
ptxas -arch=sm_80 probe_uniform.ptx -o "$tmp/u.cubin"
nvdisasm -c -hex "$tmp/u.cubin" | grep -E 'UIADD3' -A1
if [ -n "${1:-}" ]; then
    echo "## $1（真 artifact：e2e_ptr_diff.ptx）"
    ptxas -arch=sm_80 "$1" -o "$tmp/a.cubin"
    nvdisasm -c -hex "$tmp/a.cubin" | grep -E 'IADD3' -A1
fi
