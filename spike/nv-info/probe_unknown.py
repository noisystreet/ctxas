# 未解出的 `.nv.info` 属性（`0x66` / `0x37` / `0x5f` / `0x19`）的定位实验。
#
# 方法沿用 `spike/nv-info/README.md` 里验证过的那套：
#   **造「只差一个维度」的样本 → diff 字节 → 看哪一条跟着变**。
# 每个变体只改一件事（shared 内存 / local 数组 / fp64 / barrier / 参数个数 / 指令量），
# 这样变化的那条属性才有唯一解释。
#
# 用法：python3 probe_unknown.py        （需要 nvcc，不需要卡）
from __future__ import annotations

import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ARCH = "sm_89"

# 每个变体：(名字, 源码)。全部 `extern "C"`，段名固定是 `.nv.info.k`，省得处理 mangling。
VARIANTS = {
    "base": 'extern "C" __global__ void k(unsigned long long o) { }',
    "shared": (
        'extern "C" __global__ void k(unsigned long long o) {'
        " __shared__ int s[64]; s[threadIdx.x] = threadIdx.x;"
        " __syncthreads(); if (threadIdx.x == 0) *(int*)o = s[1]; }"
    ),
    "local": (
        'extern "C" __global__ void k(unsigned long long o) {'
        " int a[16]; for (int i = 0; i < 16; ++i) a[i] = i * o;"
        " *(int*)o = a[o ? 7 : 3]; }"
    ),
    "fp64": 'extern "C" __global__ void k(unsigned long long o) { *(double*)o = (double)threadIdx.x * 1.5; }',
    "barrier_only": (
        'extern "C" __global__ void k(unsigned long long o) {'
        " __syncthreads(); if (threadIdx.x == 0) *(int*)o = 1; }"
    ),
    "manyp": (
        'extern "C" __global__ void k(unsigned long long o, unsigned int a,'
        " unsigned int b, unsigned long long c) { *(int*)o = (int)(a + b + c); }"
    ),
    "bigtext": (
        'extern "C" __global__ void k(unsigned long long o) {'
        " int v = threadIdx.x;"
        " for (int i = 0; i < 64; ++i) { v = v * 3 + i; v ^= (v >> 3); }"
        " *(int*)o = v; }"
    ),
    "manyregs": (
        'extern "C" __global__ void k(unsigned long long o) {'
        " int a0=1,a1=2,a2=3,a3=4,a4=5,a5=6,a6=7,a7=8,a8=9,a9=10;"
        " *(int*)o = a0+a1+a2+a3+a4+a5+a6+a7+a8+a9+threadIdx.x; }"
    ),
}


def nv_info_bytes(cubin: Path) -> bytes:
    """取 `.nv.info.k` 段的原始字节。"""
    data = cubin.read_bytes()
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shent = struct.unpack_from("<H", data, 0x3A)[0]
    shnum = struct.unpack_from("<H", data, 0x3C)[0]
    shstr = struct.unpack_from("<H", data, 0x3E)[0]
    str_off = struct.unpack_from("<Q", data, shoff + shstr * shent + 0x18)[0]
    for i in range(shnum):
        o = shoff + i * shent
        name_off = struct.unpack_from("<I", data, o)[0]
        end = data.index(b"\0", str_off + name_off)
        if data[str_off + name_off : end].decode() == ".nv.info.k":
            off, size = struct.unpack_from("<QQ", data, o + 0x18)
            return data[off : off + size]
    raise SystemExit("找不到 .nv.info.k")


def hexline(b: bytes) -> str:
    return " ".join(f"{x:02x}" for x in b)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="nvprobe.") as tmp:
        work = Path(tmp)
        blobs: dict[str, bytes] = {}
        for name, code in VARIANTS.items():
            src = work / f"{name}.cu"
            src.write_text(code + "\n", encoding="utf-8")
            cubin = work / f"{name}.cubin"
            try:
                subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(cubin)],
                               check=True, capture_output=True)
            except subprocess.CalledProcessError as exc:
                print(f"{name}: 编译失败\n{exc.stderr.decode()[:400]}", file=sys.stderr)
                continue
            blobs[name] = nv_info_bytes(cubin)

    base = blobs["base"]
    print(f"base: {len(base)} 字节\n  {hexline(base)}\n")

    # 逐变体：打印 + 标出与 base 不同的字节位置
    for name, blob in blobs.items():
        if name == "base":
            continue
        if len(blob) != len(base):
            print(f"--- {name}: 长度 {len(blob)}（与 base 不同，按位置 diff 无意义，整段如下）")
            print(f"  {hexline(blob)}\n")
            continue
        diffs = [i for i in range(len(base)) if base[i] != blob[i]]
        print(f"--- {name}: 变化字节 {diffs}")
        print(f"  {hexline(blob)}")
        if diffs:
            for i in diffs:
                print(f"    [{i:2d}] 0x{base[i]:02x} -> 0x{blob[i]:02x}")
        print()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
