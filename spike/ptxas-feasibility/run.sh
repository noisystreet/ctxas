#!/bin/sh
# ptxas 可行性探针：一次性跑完 docs/plan.md §2 引用的全部事实核查。
#
# 用法：sh run.sh            （在当前目录生成 k.ptx / k.cubin，不写其他位置）
# 前置：llc-19、nvcc/nvdisasm/cuobjdump（CUDA toolkit）、readelf。
#
# 为什么要留这个脚本：plan.md 里三条结论（LLVM 不能产 object、没有 PTX assembler、
# cubin 里是 SASS + 版本化元数据）都是**可以被别人重跑核对**的事实，不是推断。
# 按项目惯例：结论要能复现，否则下次得重新猜。
set -eu

here=$(cd "$(dirname "$0")" && pwd)
cd "$here"

echo '=== 1) PTX → SASS：nvcc -cubin 产出的 cubin 里是什么'
nvcc -cubin -arch=sm_89 k.cu -o k.cubin
ls -l k.cubin | awk '{print "cubin 大小:", $5, "字节"}'
echo '--- 段（注意 .text.<kernel> 是 SASS 二进制，不是 PTX 文本）'
readelf -S k.cubin 2>/dev/null | grep -E '\.text|\.nv\.|note\.nv' | awk '{print $2, $3, $6}'
echo '--- 开头 8 条 SASS'
nvdisasm -c k.cubin | grep -E '/\*[0-9a-f]+\*/' | head -8

echo ''
echo '=== 2) 指令数对比（PTX 到 SASS 的膨胀比）'
nvcc -ptx -arch=sm_89 k.cu -o k.ptx
ptx=$(grep -cE '^[[:space:]]+(ld|st|mul|add|fma|setp|bra|mov|ret)' k.ptx || true)
sass=$(nvdisasm -c k.cubin | grep -cE '^[[:space:]]+/\*[0-9a-f]+\*/' || true)
echo "PTX 指令行: $ptx   SASS 指令行: $sass"

echo ''
echo '=== 3) LLVM 能不能替我们产 object / 汇编 PTX'
cat > k.ll <<'LL'
target triple = "nvptx64-nvidia-cuda"
target datalayout = "e-i64:64-i128:128-v16:16-v32:32-n16:32:64"
define void @k(ptr addrspace(1) %p) {
  %o = atomicrmw add ptr addrspace(1) %p, i64 0 monotonic
  ret void
}
LL
echo '--- llc -filetype=obj（期望：失败）'
llc-19 -march=nvptx64 -mcpu=sm_89 -filetype=obj k.ll -o k.o 2>&1 | head -3 || true
echo '--- llvm-mc -triple=nvptx64（期望：失败）'
printf '.version 7.0\n' | llvm-mc-19 -triple=nvptx64-nvidia-cuda -show-encoding 2>&1 | head -3 || true

echo ''
echo '=== 4) 产物类型自检'
file k.cubin k.ptx 2>/dev/null
