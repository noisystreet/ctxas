#!/bin/sh
# 断言：**多条诊断时的输出顺序与计数**（M0 的最后一条口径，见 docs/rules.md）。
#
# 为什么不能只断退出码或单条文案：那只能证明「某条规则会报」。规则顺序被调换、
# 或汇总行挪到诊断前面，都只有把**整个序列**钉住才抓得到。
# 三条判据同时满足：
#   1. 退出码 1（有诊断）；
#   2. 每条诊断的行号序列**逐项等于**期望序列 —— 顺序与条数一起钉住
#      （期望序列带一段「倒挂」：R6 那条的行号比 R4 的小，所以「按行号排序」的实现会红）；
#   3. 最后一行是 `ctxas: <N> 个问题`，且 N 等于实际打出来的诊断条数。
#
# 用法：check_diag_order.sh <ctxas> <case.ptx> "<期望行号序列>" [传给 ctxas 的额外参数...]
set -eu

bin=${1:?用法: check_diag_order.sh <ctxas> <case.ptx> "<行号序列>" [args...]}
file=${2:?}
want=${3:?}
shift 3

rc=0
out=$("${bin}" check "${file}" "$@" 2>&1) || rc=$?

if [ "${rc}" != "1" ]; then
    echo "FAILED: 退出码 ${rc}，期望 1"
    printf '%s\n' "${out}"
    exit 1
fi

# 诊断行长这样：`ctxas: <路径>:<行号>: <文案>`（路径不含空格）。
lines=$(printf '%s\n' "${out}" | sed -n 's/^ctxas: [^ ]*\.ptx:\([0-9][0-9]*\): .*/\1/p')
got=$(printf '%s' "${lines}" | tr '\n' ' ' | sed 's/ $//')
n=$(printf '%s' "${lines}" | grep -c . || true)

if [ "${got}" != "${want}" ]; then
    echo "FAILED: 诊断的行号序列不对"
    echo "  期望: ${want}"
    echo "  实际: ${got}"
    printf '%s\n' "${out}"
    exit 1
fi

last=$(printf '%s\n' "${out}" | tail -n 1)
want_last="ctxas: ${n} 个问题"
if [ "${last}" != "${want_last}" ]; then
    echo "FAILED: 末行应为「${want_last}」，实际是「${last}」"
    printf '%s\n' "${out}"
    exit 1
fi

echo "OK (rc=1，${n} 条诊断的顺序与期望一致；末行「${want_last}」)"
