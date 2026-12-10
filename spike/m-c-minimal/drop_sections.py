# M-c 第一步：**减法实验** —— 从 ptxas 产的 cubin 出发，逐类把段清零成 SHT_NULL，
# 看 `cuModuleLoadData` + launch 还认不认。目的不是删干净，而是拿到
# **「自产容器的最小必需段集」** —— 那直接决定生成器要写多少东西。
#
# 为什么先减法：直接写生成器等于一次赌十几个未知（段类型、flags、sh_link、
# .note.nv.* 内容…），失败了不知道错在哪个。减法每次只少一样，driver 报的第一个错
# 就是答案。
#
# 做法上**不改文件布局**：把要删的段的 type/size/offset 清零（SHT_NULL），
# 内容原样留着。这样所有段的索引不变 —— `sh_link` 不用重算，实验只有一个变量。
#
# 用法：python3 drop_sections.py [--cubin PATH]   （需要一张有卡的机器）
from __future__ import annotations

import argparse
import ctypes
import struct
import sys
import tempfile
from pathlib import Path

ARCH = "sm_89"

# 逐级累加的删除计划：每行是「在上一行基础上再删这些段」。
# 顺序按「最可能是可有可无」到「最可能是必需的」排 —— 一旦某行失败，
# 就说明它删掉的那批里至少有一个是必需的。
STEPS: list[tuple[str, set[str]]] = [
    ("基线（不删）", set()),
    ("+ 调试信息", {".debug_frame", ".rel.debug_frame"}),
    ("+ callgraph", {".nv.callgraph"}),
    ("+ rel.action", {".nv.rel.action"}),
    ("+ cuinfo", {".note.nv.cuinfo"}),
    ("+ tkinfo", {".note.nv.tkinfo"}),
    ("+ 全局 .nv.info", {".nv.info"}),
    ("+ symtab/strtab", {".symtab", ".strtab"}),
]


def parse(d: bytes):
    shoff = struct.unpack_from("<Q", d, 0x28)[0]
    _, _, _, _, shent, shnum, shstrndx = struct.unpack_from("<IHHHHHH", d, 0x30)
    so = struct.unpack_from("<Q", d, shoff + shstrndx * shent + 0x18)[0]
    secs = []
    for i in range(shnum):
        o = shoff + i * shent
        fields = list(struct.unpack_from("<IIQQQQIIQQ", d, o))
        end = d.index(b"\0", so + fields[0])
        secs.append((d[so + fields[0] : end].decode(), o, fields))
    return shoff, shent, shstrndx, secs


def drop(d: bytes, names: set[str]) -> bytes:
    """把指定段清零成 SHT_NULL。段表项保留（索引不变），内容不清。"""
    buf = bytearray(d)
    shoff, shent, _, secs = parse(d)
    for name, o, fields in secs:
        if name not in names:
            continue
        # sh_type=0, sh_flags=0, sh_offset=0, sh_size=0, sh_link=0, sh_info=0
        struct.pack_into("<I", buf, o + 4, 0)        # sh_type = SHT_NULL
        struct.pack_into("<Q", buf, o + 8, 0)        # sh_flags
        struct.pack_into("<Q", buf, o + 0x18, 0)     # sh_offset
        struct.pack_into("<Q", buf, o + 0x20, 0)     # sh_size
        struct.pack_into("<I", buf, o + 0x28, 0)     # sh_link
        struct.pack_into("<I", buf, o + 0x2C, 0)     # sh_info
    return bytes(buf)


def try_load(path: Path) -> str:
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
        out = ctypes.c_uint64(dptr.value)
        params = (ctypes.c_void_p * 1)(ctypes.addressof(out))
        rc = cu.cuLaunchKernel(fn, 1, 1, 1, 1, 1, 1, 0, None, params, None)
        if rc != 0:
            return f"❌ launch 失败（CUresult={rc}）"
        rc = cu.cuCtxSynchronize()
        if rc != 0:
            return f"❌ sync 失败（CUresult={rc}）"
        return "✅ load + launch + sync 全通过"
    finally:
        cu.cuCtxDestroy_v2(ctx)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--cubin", default="/tmp/e.cubin")
    args = ap.parse_args()
    src = Path(args.cubin)
    if not src.exists():
        raise SystemExit(f"找不到 {src}（先用 nvcc -cubin 产一个）")

    dropped: set[str] = set()
    with tempfile.TemporaryDirectory(prefix="m-c.") as tmp:
        for label, extra in STEPS:
            dropped |= extra
            name = "+".join(sorted(dropped)) or "(none)"
            out = Path(tmp) / "t.cubin"
            out.write_bytes(drop(src.read_bytes(), dropped))
            verdict = try_load(out)
            print(f"{label:<20} 已删: {len(dropped)} 段   {verdict}")
            if verdict.startswith("SKIP"):
                return 0
    print()
    print("最后一行失败的「+ 那一批」里，至少有一个段是 driver 必需的。")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
