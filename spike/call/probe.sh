#!/bin/sh
# `st.param` / `call.uni` / `ret`（device call ABI）：ptxas 到底发什么。
#
# 用法：sh probe.sh        （PATH 里要有 ptxas + nvdisasm）
# 输出快照：call-sass.txt
#
# 结论：**不是一条指令的事** —— device call 是一整套 ABI：
#   CALL.REL.NOINC + 参数放 param bank（callee 直接读 c[0x0][...]）+ RET.REL.NODEC。
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

ptxas -arch=sm_80 probe.ptx -o "$tmp/probe.cubin"
nvdisasm -c -hex "$tmp/probe.cubin" | grep -E '^\s*/\*[0-9a-f]{4}\*/' |
    sed -e 's#/\* 0x[0-9a-f]* \*/##' -e 's/[[:space:]]*$//'
