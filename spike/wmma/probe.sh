#!/bin/sh
# `wmma.*` 在 ptxas 里到底落成什么 —— 三问：
#   ① `wmma.mma` → 几条 HMMA？字段在哪？
#   ② `wmma.load` / `wmma.store` → 是不是一条指令（LDSM）？
#   ③ `.sync.aligned` 带不带 WARPSYNC？
#
# 用法：sh probe.sh        （需要 ptxas + nvdisasm；PATH 里没有时会去 /usr/local/cuda/bin）
# 输出快照：wmma-sass.txt
set -eu
cd "$(dirname "$0")"
if ! command -v ptxas >/dev/null 2>&1; then
	PATH=/usr/local/cuda/bin:$PATH
	export PATH
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
HACC=${HACC:-../../../hacc/build/tests}

echo "# 生成：sh probe.sh（ptxas + nvdisasm 当 oracle）"

echo
echo "## ① 只有 wmma.mma 的探针（p_mma3.ptx，--opt-level=0 -arch=sm_80）"
ptxas --opt-level=0 -arch=sm_80 p_mma3.ptx -o "$tmp/a.cubin"
nvdisasm -c -hex "$tmp/a.cubin" | grep -E 'HMMA' -A1

echo
echo "## ② ② ③ hacc 真产物 e2e_wmma.ptx（默认 -O3 -arch=sm_89）"
ptxas -arch=sm_89 "$HACC/e2e_wmma.ptx" -o "$tmp/b.cubin"
nvdisasm -c -hex "$tmp/b.cubin" |
	grep -E 'HMMA|LDSM|STSM|LD\.E|ST\.E|WARPSYNC|S2R|SHF|LOP3|IMAD\.WIDE|LEA' -A1

echo
echo "## 同上一份，--opt-level=0（看有没有 LDSM / 形态差多少）"
ptxas --opt-level=0 -arch=sm_89 "$HACC/e2e_wmma.ptx" -o "$tmp/c.cubin"
nvdisasm -c "$tmp/c.cubin" | grep -oE '/\*[0-9a-f]{4}\*/ +[@!A-Z][A-Za-z0-9@!._]*' |
	awk '{print $2}' | sort | uniq -c | sort -rn
