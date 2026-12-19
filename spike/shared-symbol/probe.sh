#!/bin/sh
# `mov.u64 %rd, <shared 符号>` 的 SASS 形态：shared 变量地址在 SASS 里是什么？
#
# 用法：sh probe.sh [ptxas 路径]
#
# 结论见 README.md。本脚本把 4 个样本喂 ptxas，打印 nvdisasm 的 `.text` 片段。
# 依赖 ptxas / nvdisasm（CUDA toolkit）—— 只在探针里用，ctxas 本体不依赖。
set -eu

PTXAS="${1:-ptxas}"
ARCH=sm_80
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

run_one() {
    name="$1"
    src="$TMP/$name.ptx"
    cat > "$src"
    echo "=== $name ==="
    ptxas -arch=$ARCH "$src" -o "$TMP/$name.cubin" 2>&1 | head -3 || true
    nvdisasm -c "$TMP/$name.cubin" 2>/dev/null | sed -n '/^\.text/,/^\.L_x/p' | head -20
    echo
}

# 样本 1：单个 shared 变量（偏移应为 0）
run_one single <<'EOF'
.version 7.0
.target sm_80
.address_size 64
.visible .entry k(.param .u64 p)
{
  .reg .b64 %rd<4>;
  .reg .b32 %r<4>;
  .shared .align 4 .b8 sdata[16];
  ld.param.u64 %rd1, [p];
  mov.u64 %rd2, sdata;
  st.shared.u32 [%rd2], %r1;
  ret;
}
EOF

# 样本 2：两个 shared 变量（第二个偏移 = 第一个的大小？）
run_one two <<'EOF'
.version 7.0
.target sm_80
.address_size 64
.visible .entry k(.param .u64 p)
{
  .reg .b64 %rd<6>;
  .reg .b32 %r<4>;
  .shared .align 16 .b8 a[512];
  .shared .align 16 .b8 b[256];
  ld.param.u64 %rd1, [p];
  mov.u64 %rd2, a;
  mov.u64 %rd3, b;
  st.shared.u32 [%rd2], %r1;
  st.shared.u32 [%rd3], %r2;
  ret;
}
EOF

# 样本 3：三个变量 + 不同对齐（对齐是否影响偏移）
run_one three <<'EOF'
.version 7.0
.target sm_80
.address_size 64
.visible .entry k(.param .u64 p)
{
  .reg .b64 %rd<8>;
  .reg .b32 %r<4>;
  .shared .align 16 .b8 s16[512];
  .shared .align 16 .b8 s8[256];
  .shared .align 16 .b8 s4[128];
  ld.param.u64 %rd1, [p];
  mov.u64 %rd2, s16;
  mov.u64 %rd3, s8;
  mov.u64 %rd4, s4;
  st.shared.u32 [%rd2], %r1;
  st.shared.u32 [%rd3], %r2;
  st.shared.u32 [%rd4], %r3;
  ret;
}
EOF

# 样本 4：地址被算术使用（add.s64 之后 st.shared）—— ptxas 折得掉吗？
run_one arith <<'EOF'
.version 7.0
.target sm_80
.address_size 64
.visible .entry k(.param .u64 p)
{
  .reg .b64 %rd<6>;
  .reg .b32 %r<4>;
  .shared .align 4 .b8 sdata[128];
  ld.param.u64 %rd1, [p];
  mov.u64 %rd2, sdata;
  add.s64 %rd3, %rd2, 8;
  st.shared.u32 [%rd3], %r1;
  ret;
}
EOF

# 样本 5：动态 shared（.extern .shared）
run_one dynamic <<'EOF'
.version 7.0
.target sm_80
.address_size 64
.extern .shared .align 4 .b8 s_dyn[];
.visible .entry k(.param .u64 p)
{
  .reg .b64 %rd<6>;
  .reg .b32 %r<4>;
  ld.param.u64 %rd1, [p];
  mov.u64 %rd2, s_dyn;
  add.s64 %rd3, %rd2, %rd1;
  st.shared.u32 [%rd3], %r1;
  ret;
}
EOF
