#!/usr/bin/env python3
"""e2e：把 **ctxas 自己编出来的 .text** 塞进真实 cubin 容器，跑驱动看数值对不对。

这是 M-a 的验收线，比 golden 字节比对强一档：
golden 只证明「字节与 ptxas 一致」，这里证明「这些字节真的能跑」。

做法与边界（都要讲清楚）：
  * 容器（ELF 头 / 段表 / `.nv.info` / `.note.nv.*` / `.symtab` …）**借用 ptxas** 产的 —— 那是 M-c 的活；
  * `.text` 的每个字节由 `ctxas emit-text` 生成（含我们固定的 word3 = 0x000fc000）；
  * 我们编的序列**必须与容器 .text 同尺寸**（用 NOP 补齐），这样只需覆盖、不必重排版 ——
    这一限制是刻意的：先把「指令编码对不对」验清楚，再去做「容器布局」，别把两件事混在一起。

用法：python3 run_e2e.py [--ctxas PATH]   （需要 nvcc + 一张有卡的机器）
"""
from __future__ import annotations

import argparse
import ctypes
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ARCH = "sm_89"
EXPECTED = 42

# 容器：一个「有 out 指针参数」的空 kernel —— 参数槽位与我们要生成的代码对齐
# （`out` 在 c[0x0][0x160]，这是 driver 的 kernel 参数 ABI，S1/word3 的样本里已出现）。
CONTAINER_SRC = """
extern "C" __global__ void k(unsigned int* out) { }
"""

# 我们自己的 SASS 序列。前 4 条的形态与 ptxas 一致（golden 已钉死），
# 后面用 NOP 补到容器 .text 的大小。
SPEC_LINES = [
    "IMAD.MOV.U32 R1, RZ, RZ, c[0x0][0x28]",
    "IMAD.MOV.U32 R5, RZ, RZ, 0x2a",  # 0x2a = 42
    "MOV R2, c[0x0][0x160]",          # kernel 参数 out
    "ULDC.64 UR4, c[0x0][0x118]",     # global memory descriptor（缺了会 700 illegal address）
    "MOV R3, c[0x0][0x164]",          # 地址高 32 位：`[R2.64]` 是 R2:R3 拼成的 64 位
    "STG.E [R2.64], R5",
    "EXIT",
]


def find_text_section(cubin: Path) -> tuple[int, int]:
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
        if data[str_off + name_off : end].decode().startswith(".text."):
            off, size = struct.unpack_from("<QQ", data, o + 0x18)
            return off, size
    raise SystemExit("找不到 .text.<k> 段")


def run_cubin(path: Path) -> str:
    cu = ctypes.CDLL("libcuda.so.1")
    if cu.cuInit(0) != 0:
        return "SKIP: cuInit 失败（无设备/驱动）"
    dev = ctypes.c_int()
    if cu.cuDeviceGet(ctypes.byref(dev), 0) != 0:
        return "SKIP: cuDeviceGet 失败"
    ctx = ctypes.c_void_p()
    if cu.cuCtxCreate_v2(ctypes.byref(ctx), 0, dev) != 0:
        return "SKIP: cuCtxCreate 失败"
    try:
        blob = path.read_bytes()
        buf = ctypes.create_string_buffer(blob, len(blob))
        mod = ctypes.c_void_p()
        rc = cu.cuModuleLoadData(ctypes.byref(mod), ctypes.byref(buf))
        if rc != 0:
            return f"❌ load 拒绝（CUresult={rc}）"
        fn = ctypes.c_void_p()
        rc = cu.cuModuleGetFunction(ctypes.byref(fn), mod, b"k")
        if rc != 0:
            return f"❌ GetFunction 失败（CUresult={rc}）"
        dptr = ctypes.c_uint64()
        if cu.cuMemAlloc_v2(ctypes.byref(dptr), 4) != 0:
            return "❌ cuMemAlloc 失败"
        cu.cuMemsetD8_v2(dptr, 0, 4)
        arg = ctypes.c_uint64(dptr.value)
        params = (ctypes.c_void_p * 1)(ctypes.cast(ctypes.byref(arg), ctypes.c_void_p))
        rc = cu.cuLaunchKernel(fn, 1, 1, 1, 1, 1, 1, 0, None, params, None)
        if rc != 0:
            return f"❌ launch 失败（CUresult={rc}）"
        rc = cu.cuCtxSynchronize()
        if rc != 0:
            return f"❌ sync 失败（CUresult={rc}）"
        got = ctypes.c_uint32()
        cu.cuMemcpyDtoH_v2(ctypes.byref(got), dptr, 4)
        if got.value == EXPECTED:
            return f"✅ 数值正确（{got.value}）"
        return f"❌ 数值错：期望 {EXPECTED}，实得 {got.value}"
    finally:
        cu.cuCtxDestroy_v2(ctx)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--ctxas", default=str(Path(__file__).resolve().parents[2] / "build" / "ctxas"))
    ap.add_argument("--ptx", help="走 PTX 前端：ctxas lower 出 SASS，再 emit-text（M2 完整闭环）")
    args = ap.parse_args()

    with tempfile.TemporaryDirectory(prefix="e2e.") as tmp:
        work = Path(tmp)

        # 1) 产容器
        src = work / "container.cu"
        src.write_text(CONTAINER_SRC, encoding="utf-8")
        cubin = work / "container.cubin"
        subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(cubin)],
                       check=True, capture_output=True)
        off, size = find_text_section(cubin)
        n_insn = size // 16
        print(f"容器 .text: {size} 字节 = {n_insn} 条指令")

        # 2) 得到 SASS 序列：要么走 PTX 前端，要么用脚本里手写的那份
        if args.ptx:
            sass_out = work / "from_ptx.sass"
            r = subprocess.run([args.ctxas, "lower", args.ptx, "-o", str(sass_out)],
                               capture_output=True, text=True)
            print("ctxas lower:", (r.stdout + r.stderr).strip())
            if r.returncode != 0:
                return 1
            body = [ln for ln in sass_out.read_text(encoding="utf-8").splitlines() if ln.strip()]
            print(f"（来自 PTX 前端，{len(body)} 条）")
        else:
            body = list(SPEC_LINES)

        if len(body) > n_insn:
            print(f"❌ 我们的序列 {len(body)} 条 > 容器 {n_insn} 条，需换更大的容器")
            return 1
        spec = work / "ours.sass"
        lines = body + ["NOP"] * (n_insn - len(body))
        spec.write_text("# 由 run_e2e.py 生成\n" + "\n".join(lines) + "\n", encoding="utf-8")

        # 3) 用 ctxas 编成 .text
        text_bin = work / "ours.text"
        r = subprocess.run([args.ctxas, "emit-text", str(spec), "-o", str(text_bin)],
                           capture_output=True, text=True)
        print("ctxas emit-text:", (r.stdout + r.stderr).strip())
        if r.returncode != 0:
            return 1
        ours = text_bin.read_bytes()
        if len(ours) != size:
            print(f"❌ 尺寸不符：ours {len(ours)} vs 容器 {size}")
            return 1

        # 4) 覆盖容器 .text
        patched = bytearray(cubin.read_bytes())
        patched[off : off + size] = ours
        out_cubin = work / "ours.cubin"
        out_cubin.write_bytes(bytes(patched))
        print(f"已把 {len(ours)} 字节写入 .text（偏移 0x{off:x}）")

        # 5) 跑
        verdict = run_cubin(out_cubin)
        print("驱动:", verdict)
        return 0 if verdict.startswith("✅") or verdict.startswith("SKIP") else 1


if __name__ == "__main__":
    raise SystemExit(main())
