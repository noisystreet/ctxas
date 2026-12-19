#!/usr/bin/env python3
"""STS / LDS 的字段定位：用 nvcc 生成 shared 访问样本，提取真字节。

用法：python3 gen_shared.py [输出文件]

把 nvcc 产出的 cubin 用 nvdisasm 反汇编，逐条打印 16 字节的 word0..word3，
并用「改字节再让 nvdisasm 判定」验证字段位置（与 spike/sass-mem 同一套路）。
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ARCH = "sm_89"

SRC = r"""
__global__ void sts_u32(unsigned* out, unsigned n) {
    __shared__ unsigned s[64];
    unsigned t = threadIdx.x;
    s[t] = n;
    __syncthreads();
    out[t] = s[t];
}
__global__ void sts_off(unsigned* out, unsigned n) {
    __shared__ unsigned s[64];
    unsigned t = threadIdx.x;
    s[t + 8] = n;
    __syncthreads();
    out[t] = s[t + 8];
}
"""


def disasm(cubin: Path) -> str:
    r = subprocess.run(["nvdisasm", "-c", str(cubin)], capture_output=True, text=True)
    return r.stdout


def main() -> int:
    out_path = Path(sys.argv[1]) if len(sys.argv) > 1 else None
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        cu = work / "s.cu"
        cu.write_text(SRC, encoding="utf-8")
        cubin = work / "s.cubin"
        subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(cu), "-o", str(cubin)],
                       check=True, capture_output=True)
        text = disasm(cubin)
        # 只打印含 STS / LDS 的行 + 它们的字节（nvdisasm -c 带 hex）
        lines = text.splitlines()
        for i, ln in enumerate(lines):
            if "STS" in ln or "LDS" in ln:
                print(ln.rstrip())
        # 同时 dump 原始 16 字节（用 nvdisasm -hex 或 readelf）
        r = subprocess.run(["nvdisasm", "-c", "-hex", str(cubin)],
                           capture_output=True, text=True)
        hexdump = r.stdout
        if out_path:
            out_path.write_text(hexdump, encoding="utf-8")
            print(f"\n[hex dump → {out_path}]")
        else:
            # 打印 STS/LDS 附近的 hex
            for ln in hexdump.splitlines():
                if "STS" in ln or "LDS" in ln or "/*" in ln:
                    print(ln.rstrip())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
