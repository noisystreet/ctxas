#!/usr/bin/env python3
"""S2R 的编码差分：改 word2 的 byte1 让 nvdisasm 判 SR 编号。

用法：python3 gen_s2r.py（需要 nvcc + nvdisasm）
"""
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from cubin_tool import find_text_section, probe_field  # noqa: E402

with tempfile.TemporaryDirectory() as tmp:
    w = Path(tmp)
    src = w / "k.cu"
    src.write_text('extern "C" __global__ void k(unsigned int* out, unsigned int x) {\n'
                   "    out[0] = x + threadIdx.x + blockIdx.x;\n}\n")
    cubin = w / "k.cubin"
    subprocess.run(["nvcc", "-cubin", "-arch=sm_89", str(src), "-o", str(cubin)], check=True)

    # 第 1 条是 S2R；SR 编号在 word2 的 byte1（相对指令起点 +9）
    got = probe_field(cubin, 1, {9: [0x00, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27]}, w)
    for sr in sorted(got):
        print(f"  sr={sr:#04x} -> {got[sr][0]}")
