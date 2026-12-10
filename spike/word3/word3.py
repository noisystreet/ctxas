#!/usr/bin/env python3
"""word3 探针：调度控制字填错会怎样？

S2 第一轮把字段定位到 word3（bit 96..127）是调度/屏障/等掩码，却没逐位解。
本探针不解它，只回答 M-a 真正关心的那个问题：

  **把 word3 填成一个固定值（而不是 ptxas 算出来的值），kernel 还能跑对吗？**

第一版「全都填 0」的结果是 **hang**。所以本轮细化成**分组**：
只有控制流（`EXIT`/`BRA`/`NOP`）敏感，还是计算/访存指令也敏感？
这个区分决定 M-a 的成本：
  - 只有控制流敏感 → 每类指令固定一个 word3 模板即可，**不必实现全序调度**；
  - 全都敏感     → 必须做 stall 计算，成本显著上升。

做法：只改 `.text` 里**指定指令**的 4 字节 word3，其余字节一律不动，
于是差异只能归因于 word3。每个变体在**独立子进程**里跑（带 timeout），
一次 hang 不会污染整轮。

用法：python3 word3.py                      （需要 nvcc + 一台有卡的机器）
      python3 word3.py --one X.cubin 42     （内部用：单个 cubin 跑一次）
"""
from __future__ import annotations

import ctypes
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ARCH = "sm_89"

KERNELS = {
    "simple": """
extern "C" __global__ void k(unsigned int* out) {
    out[0] = 42u;
}
""",
    "chain": """
extern "C" __global__ void k(unsigned int* out) {
    unsigned int a = 42u;
    a = a * 3u + 1u;
    a = a ^ 0x55u;
    a = a + (a >> 2);
    out[0] = a;
}
""",
    # 上界带 threadIdx 才不会被常量折叠（否则 ptxas 直接把 100 次迭代算成常量）
    "loop": """
extern "C" __global__ void k(unsigned int* out) {
    unsigned int a = 0u;
    for (unsigned int i = 0u; i < 100u + threadIdx.x; ++i) a = a * 3u + i;
    out[0] = a;
}
""",
}


def _chain_expected() -> int:
    v = 42 * 3 + 1
    v ^= 0x55
    return v + (v >> 2)


def _loop_expected() -> int:
    a = 0
    for i in range(100):
        a = (a * 3 + i) & 0xFFFFFFFF
    return a


EXPECTED = {"simple": 42, "chain": _chain_expected(), "loop": _loop_expected()}

# 分组：名字 → 该组包含哪些助记符（按 disasm 的首个 token 前缀匹配）；None = 全部
GROUPS = [
    ("all", None),
    ("code", ("IMAD", "MOV", "ULDC", "STG", "LDG", "IADD3", "LOP3", "SHF")),
    ("ctrl", ("EXIT", "BRA", "BSSY", "BSYNC", "NOP")),
    ("exit_only", ("EXIT",)),
    ("nop_only", ("NOP",)),
    ("nop+bra", ("NOP", "BRA")),
]

# 填充值：0 = 「什么都不填」；0x000fc000 是 NOP/BRA 的原值，用作「无害值」对照
FILLS = [("0x00000000", 0x00000000), ("0x000fc000", 0x000FC000)]

TIMEOUT_SECS = 15


def find_text(path: Path) -> tuple[int, int]:
    data = path.read_bytes()
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shent = struct.unpack_from("<H", data, 0x3A)[0]
    shnum = struct.unpack_from("<H", data, 0x3C)[0]
    shstr = struct.unpack_from("<H", data, 0x3E)[0]
    str_off = struct.unpack_from("<Q", data, shoff + shstr * shent + 0x18)[0]
    for i in range(shnum):
        o = shoff + i * shent
        name_off = struct.unpack_from("<I", data, o)[0]
        end = data.index(b"\0", str_off + name_off)
        if data[str_off + name_off : end].decode().startswith(".text."):
            off, size = struct.unpack_from("<QQ", data, o + 0x18)
            return off, size
    raise SystemExit("找不到 .text.<k> 段")


def disasm(path: Path) -> list[str]:
    out = subprocess.run(["nvdisasm", "-c", str(path)], capture_output=True, text=True).stdout
    lines = []
    for line in out.splitlines():
        line = line.strip()
        if line.startswith("/*") and "*/" in line:
            body = line.split("*/", 1)[1].strip().rstrip(";").strip()
            if body:
                lines.append(body)
    return lines


def run_one(path: Path, expected: int) -> int:
    """load → launch（传 out 指针）→ sync → 回读。本身可能 hang，故由父进程限时。"""
    cu = ctypes.CDLL("libcuda.so.1")
    if cu.cuInit(0) != 0:
        print("SKIP: cuInit 失败（无设备/驱动）")
        return 0
    dev = ctypes.c_int()
    if cu.cuDeviceGet(ctypes.byref(dev), 0) != 0:
        print("SKIP: cuDeviceGet 失败")
        return 0
    ctx = ctypes.c_void_p()
    if cu.cuCtxCreate_v2(ctypes.byref(ctx), 0, dev) != 0:
        print("SKIP: cuCtxCreate 失败")
        return 0
    try:
        blob = path.read_bytes()
        buf = ctypes.create_string_buffer(blob, len(blob))
        mod = ctypes.c_void_p()
        rc = cu.cuModuleLoadData(ctypes.byref(mod), ctypes.byref(buf))
        if rc != 0:
            print(f"load 拒绝（CUresult={rc}）")
            return 0
        fn = ctypes.c_void_p()
        rc = cu.cuModuleGetFunction(ctypes.byref(fn), mod, b"k")
        if rc != 0:
            print(f"GetFunction 失败（CUresult={rc}）")
            return 0
        dptr = ctypes.c_uint64()
        if cu.cuMemAlloc_v2(ctypes.byref(dptr), 4) != 0:
            print("cuMemAlloc 失败")
            return 0
        cu.cuMemsetD8_v2(dptr, 0, 4)
        arg = ctypes.c_uint64(dptr.value)
        params = (ctypes.c_void_p * 1)(ctypes.cast(ctypes.byref(arg), ctypes.c_void_p))
        rc = cu.cuLaunchKernel(fn, 1, 1, 1, 1, 1, 1, 0, None, params, None)
        if rc != 0:
            print(f"launch 失败（CUresult={rc}）")
            return 0
        rc = cu.cuCtxSynchronize()
        if rc != 0:
            print(f"sync 失败（CUresult={rc}）")
            return 0
        got = ctypes.c_uint32()
        cu.cuMemcpyDtoH_v2(ctypes.byref(got), dptr, 4)
        if got.value == expected:
            print(f"OK {got.value}")
        else:
            print(f"BAD 期望 {expected} 实得 {got.value}")
    finally:
        cu.cuCtxDestroy_v2(ctx)
    return 0


def call_child(cubin: Path, expected: int) -> str:
    """在独立子进程里跑，超时即判 hang。"""
    t0 = time.perf_counter()
    try:
        out = subprocess.run(
            [sys.executable, "-u", __file__, "--one", str(cubin), str(expected)],
            capture_output=True, text=True, timeout=TIMEOUT_SECS,
        )
    except subprocess.TimeoutExpired:
        return f"💀 HANG(>{TIMEOUT_SECS}s)"
    ms = (time.perf_counter() - t0) * 1000
    text = (out.stdout + out.stderr).strip().replace("\n", " ")[:160]
    if text.startswith("OK"):
        return f"✅ {text.split()[1]} [{ms:.0f}ms]"
    if text.startswith("SKIP"):
        return f"SKIP（{text[:60]}）"
    return f"❌ {text}"


def main() -> int:
    if len(sys.argv) >= 4 and sys.argv[1] == "--one":
        return run_one(Path(sys.argv[2]), int(sys.argv[3]))

    only = [a for a in sys.argv[1:] if a in KERNELS]
    with tempfile.TemporaryDirectory(prefix="word3.") as tmp:
        work = Path(tmp)
        for kname, source in KERNELS.items():
            if only and kname not in only:
                continue
            src = work / f"{kname}.cu"
            src.write_text(source, encoding="utf-8")
            cubin = work / f"{kname}.cubin"
            subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(cubin)],
                           check=True, capture_output=True)
            off, size = find_text(cubin)
            n = size // 16
            raw = cubin.read_bytes()
            texts = disasm(cubin)
            print(f"\n{'=' * 78}\n[{kname}] {n} 条指令，期望值 {EXPECTED[kname]}")
            for i, text in enumerate(texts[:20]):
                w3 = int.from_bytes(raw[off + i * 16 + 12 : off + i * 16 + 16], "little")
                print(f"  [{i:2d}] {text:48s} word3=0x{w3:08x}")

            print(f"\n  {'分组':10s} {'填充值':12s} 结果")
            base = work / f"{kname}.orig.cubin"
            base.write_bytes(raw)
            print(f"  {'（不改）':10s} {'-':12s} {call_child(base, EXPECTED[kname])}")

            for gname, prefixes in GROUPS:
                idx = [i for i, t in enumerate(texts)
                       if prefixes is None or t.split()[0].startswith(prefixes)]
                if not idx:
                    continue
                for flabel, fval in FILLS:
                    b = bytearray(raw)
                    for i in idx:
                        b[off + i * 16 + 12 : off + i * 16 + 16] = fval.to_bytes(4, "little")
                    p = work / f"{kname}.{gname}.{flabel}.cubin"
                    p.write_bytes(bytes(b))
                    shown = ",".join(str(i) for i in idx[:6]) + ("…" if len(idx) > 6 else "")
                    verdict = call_child(p, EXPECTED[kname])
                    print(f"  {gname:10s} {flabel:12s} {verdict:26s} ← {len(idx)} 条({shown})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
