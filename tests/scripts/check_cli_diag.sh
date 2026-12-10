#!/bin/sh
# CLI 断言：退出码 + 输出正则。两条都要过（只断退出码会让「报错但报错文案错」漏过去）。
#
# 用法：check_cli_diag.sh <ctxas 可执行> <期望退出码> <期望正则> [传给 ctxas 的参数...]
# 退出码：0 = 通过；1 = 失败。
set -eu

bin=${1:?用法: check_cli_diag.sh <ctxas> <expect_rc> <expect_regex> [args...]}
want_rc=${2:?}
want_re=${3:?}
shift 3

rc=0
out=$("${bin}" "$@" 2>&1) || rc=$?

if [ "${rc}" != "${want_rc}" ]; then
    echo "FAILED: 退出码 ${rc}，期望 ${want_rc}"
    echo "--- 输出 ---"
    printf '%s\n' "${out}"
    exit 1
fi

if ! printf '%s\n' "${out}" | grep -qE "${want_re}"; then
    echo "FAILED: 输出未匹配 /${want_re}/"
    echo "--- 输出 ---"
    printf '%s\n' "${out}"
    exit 1
fi

echo "OK (rc=${rc}, 匹配 /${want_re}/)"
