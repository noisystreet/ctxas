#!/bin/sh
# cvta.shared / cvta.local / cvta.to.local：SASS 里到底有没有指令（ptxas 当 oracle）。
#
# 用法：sh probe_shared.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：shared_local.sass.txt
#
# 结论：**也没有指令** —— 四族 cvta 全被 ptxas 折掉（shared 窗口基址走 c[0x0][0x18]，
# local 走算出来的栈基址），所以 ctxas 只要记别名（d = s）。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe_shared.sh"
for p in probe_shared_local probe_to_local; do
    echo "## $p"
    ptxas -arch=sm_80 "$p.ptx" -o "$tmp/$p.cubin"
    nvdisasm -c -hex "$tmp/$p.cubin" | grep -E '^\s*/\*[0-9a-f]{4}\*/' |
        sed -e 's#/\* 0x[0-9a-f]* \*/##' -e 's/[[:space:]]*$//'
done
