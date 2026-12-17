#!/bin/sh
# `mul.wide.s32/u32` → IMAD.WIDE[.U32] 的真字节（ptxas 当 oracle）。
#
# 用法：sh probe.sh        （需要 PATH 里有 ptxas + nvdisasm + cuobjdump）
# 输出快照：[`mul-wide.sass.txt`](mul-wide.sass.txt)
#
# 为什么用 ptxas 直接汇编 PTX：要让 ptxas 产出**单独的** IMAD.WIDE（第三源 RZ）。
# 走 nvcc 的 C 源会被它把 mul.wide 与后续 add.s64 融成 `IMAD.WIDE …, acc`（也是实测形态，
# 但不是我们要发的那条）。直接喂 PTX 才能把四种形态各拿一份样本。
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# a) 立即数源（s32 / u32）+ 常量 bank 源 —— 两源都来自 param 会被折叠成 const bank
cat > "$tmp/a.ptx" <<'EOF'
.version 7.0
.target sm_80
.address_size 64

.visible .entry k(.param .u64 p, .param .u32 n, .param .u32 m)
{
	.reg .b64 %rd<8>;
	.reg .b32 %r<6>;
	ld.param.u64 %rd1, [p];
	ld.param.u32 %r1, [n];
	ld.param.u32 %r2, [m];
	mul.wide.s32 %rd2, %r1, 4;
	mul.wide.u32 %rd3, %r1, 12;
	mul.wide.s32 %rd4, %r1, %r2;
	mul.wide.u32 %rd5, %r1, %r2;
	st.global.u64 [%rd1], %rd2;
	st.global.u64 [%rd1+8], %rd3;
	st.global.u64 [%rd1+16], %rd4;
	st.global.u64 [%rd1+24], %rd5;
	ret;
}
EOF

# b) 寄存器源（两源都来自计算，ptxas 就没法折成常量 bank）
cat > "$tmp/b.ptx" <<'EOF'
.version 7.0
.target sm_80
.address_size 64

.visible .entry k(.param .u64 p, .param .u32 n)
{
	.reg .b64 %rd<6>;
	.reg .b32 %r<8>;
	ld.param.u64 %rd1, [p];
	ld.param.u32 %r1, [n];
	add.u32 %r2, %r1, 7;
	add.u32 %r3, %r1, 9;
	mul.wide.s32 %rd2, %r2, %r3;
	mul.wide.u32 %rd3, %r3, %r2;
	st.global.u64 [%rd1], %rd2;
	st.global.u64 [%rd1+8], %rd3;
	ret;
}
EOF

echo "# 生成：sh probe.sh"
for f in a b; do
	echo
	echo "## $f.ptx —— nvdisasm"
	ptxas -arch=sm_80 "$tmp/$f.ptx" -o "$tmp/$f.cubin"
	nvdisasm -c "$tmp/$f.cubin" | grep -E "IMAD\.WIDE"
	echo "## $f.ptx —— cuobjdump 的 4 个 word"
	cuobjdump -sass "$tmp/$f.cubin" | grep -A2 "IMAD.WIDE" | grep -v "^--"
done
