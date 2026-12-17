#!/bin/sh
# `add.s64` 在 SASS 里长什么样？—— ptxas 当 oracle，为「64 位加法」的实现留证据。
#
# 用法：sh probe.sh        （需要 PATH 里有 ptxas + nvdisasm + cuobjdump）
# 输出快照：[`add64.sass.txt`](add64.sass.txt)
#
# 为什么要绕一层：两源都来自 param 时 ptxas 会走 **uniform** 通路（UIADD3 / UIADD3.X，
# 目标 URn），那不是我们要发的形态（我们用 R 寄存器）。要让两源落成普通寄存器，
# 得让它们来自计算（这里用 %tid.x + cvt）。
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cat > "$tmp/a.ptx" <<'EOF'
.version 7.0
.target sm_80
.address_size 64

.visible .entry k(.param .u64 p, .param .u64 q)
{
	.reg .b64 %rd<8>;
	.reg .b32 %r<4>;
	ld.param.u64 %rd1, [p];
	ld.param.u64 %rd2, [q];
	mov.u32 %r1, %tid.x;
	cvt.u64.u32 %rd3, %r1;
	add.s64 %rd4, %rd1, %rd3;
	add.s64 %rd5, %rd4, %rd2;
	st.global.u64 [%rd1], %rd5;
	ret;
}
EOF

echo "# 生成：sh probe.sh"
echo
echo "## nvdisasm"
ptxas -arch=sm_80 "$tmp/a.ptx" -o "$tmp/a.cubin"
nvdisasm -c "$tmp/a.cubin"
echo
echo "## 带进位的两条 —— cuobjdump 的 4 个 word"
cuobjdump -sass "$tmp/a.cubin" | grep -A2 -E "IADD3" | grep -v "^--"
