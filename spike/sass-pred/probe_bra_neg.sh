#!/bin/sh
# 负偏移 BRA（循环回边）到底怎么编码 —— 取一份 ptxas 真字节当 oracle。
#
# 用法：sh probe_bra_neg.sh          （需要 PATH 里有 nvcc + cuobjdump + nvdisasm）
# 输出快照：[`bra-neg-sample.txt`](bra-neg-sample.txt)
#
# 为什么要有它：早先只见过**正**偏移的 `@!P0 BRA`，于是把「跳到自己」那条 BRA 的
# `w2=0x0383ffff` 当成了「死代码异类」丢在一边。实际上它**就是负偏移的符号扩展** ——
# 循环回边（真代码）的 BRA 同样是 0x0383ffff，而正偏移是 0x03800000。
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cat > "$tmp/k.cu" <<'EOF'
extern "C" __global__ void k(unsigned long long o, unsigned n)
{
    unsigned s = 0;
    for (unsigned i = 0; i < n; ++i) { s += i; }
    ((unsigned*)o)[0] = s;
}
EOF
nvcc -cubin -arch=sm_89 "$tmp/k.cu" -o "$tmp/k.cubin"
echo "# 语料：for 循环的 kernel（ptxas 会产回边）"
echo "# 生成：sh probe_bra_neg.sh"
echo
echo "## nvdisasm 的分支（含回边）"
nvdisasm -c "$tmp/k.cubin" | grep -n "BRA"
echo
echo "## 回边那条（目标地址 < 自身）的 16 字节"
python3 - "$tmp/k.cubin" <<'PY'
import re
import subprocess
import sys

out = subprocess.run(["cuobjdump", "-sass", sys.argv[1]], capture_output=True, text=True).stdout
rows = re.findall(r"/\*([0-9a-f]{4})\*/\s+(.*?);\s*/\* (0x[0-9a-f]{16}) \*/\n\s*/\* (0x[0-9a-f]{16}) \*/", out)
for addr, text, w01, w23 in rows:
    if "BRA" not in text:
        continue
    w0 = w01[2:][8:16]   # 打印的顺序是 高32=w1 / 低32=w0
    w1 = w01[2:][0:8]
    w2 = w23[2:][8:16]
    print(f"{addr}  {text.strip():<34}  w1=0x{w1.lower()}  w2=0x{w2.lower()}")
PY
