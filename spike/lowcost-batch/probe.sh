#!/bin/sh
# 低成本批次（2026-12）的真字节：`ld/st.shared` 的宽度档、`ld.global.nc`、
# generic `ld`、`mov.f32`、`membar`、`trap`、`sqrt.rn.f32`。
#
# 用法：sh probe.sh        （需要 PATH 里有 ptxas + nvdisasm）
# 输出快照：lowcost-sass.txt
#
# 语料是 **hacc 的真实产物**（不是手写样例）—— 见 AGENTS 验证纪律 ③：
#   ../../../hacc/build/tests/e2e_ldg.ptx            → ld.global.nc.*   → LDG.E.CONSTANT
#   ../../../hacc/build/tests/e2e_recursion.ptx      → ld.s32（generic）→ LD.E
#   ../../../hacc/build/tests/e2e_gemm_f16.ptx       → st.shared.u16/b16 → STS.U16
#   ../../../hacc/build/tests/e2e_cp_async.ptx       → ld.shared.v4.f32 → LDS.128（ptxas）
#   ../../../hacc/build/tests/e2e_threadfence.ptx    → membar.*         → MEMBAR.SC.*
#   ../../../hacc/build/tests/e2e_assert_fail.ptx    → trap             → BPT.TRAP
#   ../../../hacc/build/tests/undefined_device_fn.ptx → sqrt.rn.f32     → 慢路径（不实现）
#   ../../../hacc/build/tests/e2e_sgemm_o2.ptx       → mov.f32 / ld.shared.v2.f32
set -eu
cd "$(dirname "$0")"
HACC=../../../hacc/build
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh（ptxas + nvdisasm 当 oracle；语料 = hacc 的真实产物）"
for f in tests/e2e_ldg tests/e2e_recursion tests/e2e_gemm_f16 tests/e2e_cp_async \
         tests/e2e_threadfence tests/e2e_assert_fail tests/undefined_device_fn \
         tests/e2e_sgemm_o2; do
	echo
	echo "## $f.ptx"
	ptxas -arch=sm_80 "$HACC/$f.ptx" -o "$tmp/x.cubin" 2>/dev/null
	nvdisasm -c -hex "$tmp/x.cubin" |
		grep -E 'LDG|LD\.E|STS|LDS|MEMBAR|BPT|MUFU|MOV R|IMAD\.MOV|EXIT' -A1
done

echo
echo "## mov.f32 立即数 / 寄存器拷贝（-O0，防 ptxas 折叠）"
ptxas -arch=sm_80 --opt-level=0 movf32.ptx -o "$tmp/m.cubin"
nvdisasm -c -hex "$tmp/m.cubin" | grep -E 'MOV R' -A1
