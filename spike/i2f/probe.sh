#!/bin/sh
# I2F（`cvt.rn.f32.s32/u32` → `I2F[.U32] Rd, Rs`）的真字节与字段（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （需要 PATH 里有 ptxas + nvdisasm）
# 输出快照：i2f-sass.txt
#
# 为什么直接喂 PTX：要让 ptxas 产出**单独**的 I2F，而不是被它的常量折叠吃掉。
#   probe_const.ptx —— 源是 ld.param（ptxas 折成常量 bank：opcode 0x7b06）
#                      + 四种舍入模式（rn / rz / rm / rp）
#   probe_reg.ptx   —— 源是算出来的**普通寄存器**（opcode 0x7306），且源寄存器 ≠ R0
#                      （源 = R0 时分不清它在 w0.byte3 还是 w1）
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "# 生成：sh probe.sh"
for f in probe_const probe_reg; do
	echo
	echo "## $f.ptx"
	ptxas -arch=sm_80 "$f.ptx" -o "$tmp/$f.cubin"
	nvdisasm -c -hex "$tmp/$f.cubin" | grep -E 'I2F|FADD|IADD3|LOP3|S2R|S2UR' -A1
done
