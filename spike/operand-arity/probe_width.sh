#!/bin/sh
# 位宽口径的 oracle 探针：ptxas 到底接不接受「寄存器位宽 != 指令后缀位宽」？
#
# 用法：sh probe_width.sh            （需要 PATH 里有 ptxas；本机为 /usr/local/cuda/bin）
#
# 为什么要有它：hacc 的真实产物里既有 `ld.local.u32 %rd11, [%rd7];`（**宽**寄存器装 32 位读）
# 也有 `ld.local.u8 %rs2, ...`（`.b16` 装 u8），所以「等宽硬卡」会把 6 个产物误杀。
# 但「宽也一律放行」对算术指令又太松 —— 于是拿 ptxas 当 oracle 逐条问清方向。
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

probe() {
	name=$1
	insn=$2
	cat > "$tmp/$name.ptx" <<EOF
.version 7.0
.target sm_80
.address_size 64

.visible .entry k(.param .u64 p)
{
	.reg .b32 %r<3>;
	.reg .b64 %rd<3>;
	ld.param.u64 %rd0, [p];
	$insn
	ret;
}
EOF
	out=$(ptxas -arch=sm_80 "$tmp/$name.ptx" -o /dev/null 2>&1 || true)
	if [ -z "$out" ]; then
		printf '%-10s %-34s => 接受\n' "$name" "$insn"
	else
		printf '%-10s %-34s => 拒绝：%s\n' "$name" "$insn" \
			"$(printf '%s' "$out" | head -1 | sed 's/^.*error *: *//')"
	fi
}

probe w_load 'ld.global.u32 %rd1, [%rd0];'
probe w_store 'st.global.u8 [%rd0], %rd1;'
probe n_load 'ld.global.u64 %r1, [%rd0];'
probe n_store 'st.global.u64 [%rd0], %r1;'
probe n_arith 'add.u64 %r1, %rd0, 1;'
probe w_arith 'add.u32 %rd1, %rd0, 1;'
