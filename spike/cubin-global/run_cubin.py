#!/usr/bin/env python3
"""把 cubin 丢给驱动 load + launch，看 g_counter 的值（`k(o)` 写 `*o = g_counter`）。

**为什么要有它**：`spike/cubin-global` 的段表/符号表已经量出来了，但还有几个
「驱动到底看不看」的问题只能靠真机回答 —— 例如 `.nv.info.k` 的 `0x0a` bank 字段
在「有全局变量」的产物里是 **6**（没有时是 4），而 ctxas 现在硬写 4：

    $ python3 run_cubin.py /tmp/global.cubin            # 原样跑
    $ python3 run_cubin.py /tmp/global.cubin --patch bank=4   # 改了 bank 再跑

用法：
    run_cubin.py <cubin> [--patch NAME=VAL]... [--keep OUT]

`--patch` 支持：
    bank=<n>      把 `.nv.info.k` attr 0x0a 的第一个 u32（bank 字段）改成 n
    attr1c=<n>    把 attr 0x1c 的值改成 n
    norel         把 `.rel.nv.constant4` 的 size 置 0（不重排段 —— 只把 entsize/size 改小）
    initzero      把 `.nv.global.init` 的字节清零
退出码 0 = 算出 100（原值）；1 = 值不对；2 = 用法/找不到驱动。
"""
from __future__ import annotations

import argparse
import ctypes
import struct
import sys
from pathlib import Path


# ------------------------------------------------------------------ ELF 小工具
def shdrs(b: bytes) -> tuple[int, int, int, int]:
    shoff, = struct.unpack_from("<Q", b, 0x28)
    entsize, num, strndx = struct.unpack_from("<HHH", b, 0x3A)
    return shoff, entsize, num, strndx


def find_section(b: bytes, name: str) -> tuple[int, int, int]:
    """返回 (shdr 偏移, 内容偏移, 内容长度)；找不到 → (-1, 0, 0)。"""
    shoff, entsize, num, strndx = shdrs(b)
    strtab_off = struct.unpack_from("<IIQQQQIIQQ", b, shoff + strndx * entsize)[4]
    for i in range(num):
        o = shoff + i * entsize
        n_off, = struct.unpack_from("<I", b, o)
        s = strtab_off + n_off
        nm = b[s:b.index(b"\0", s)].decode()
        if nm == name:
            _, _, _, _, off, size, *_ = struct.unpack_from("<IIQQQQIIQQ", b, o)
            return o, off, size
    return -1, 0, 0


def patch_bytes(b: bytearray, spec: str) -> None:
    key, _, val = spec.partition("=")
    if key == "norel":
        o, _, _ = find_section(b, ".rel.nv.constant4")
        struct.pack_into("<Q", b, o + 32, 0)  # sh_size = 0
        return
    if key == "initzero":
        _, off, size = find_section(b, ".nv.global.init")
        b[off:off + size] = b"\0" * size
        return
    # 两个 attr 都在 .nv.info.k 里：`{04, attr, size:u16}` + payload
    _, off, size = find_section(b, ".nv.info.k")
    want = {"bank": 0x0A, "attr1c": 0x1C}[key]
    i = 0
    while i + 4 <= size:
        fmt, attr = b[off + i], b[off + i + 1]
        sz, = struct.unpack_from("<H", b, off + i + 2)
        if fmt == 0x04 and attr == want:
            struct.pack_into("<I", b, off + i + 4, int(val))
            return
        i += 4 + (sz if fmt == 0x04 else 0) if fmt == 0x04 else 4
    raise SystemExit(f"没找到 attr 0x{want:02x}")


# ------------------------------------------------------------------ 驱动
def run(cubin: bytes) -> tuple[bool, str, int]:
    cu = ctypes.CDLL("libcuda.so.1")
    if cu.cuInit(0) != 0:
        return False, "cuInit 失败", 0
    dev = ctypes.c_int()
    cu.cuDeviceGet(ctypes.byref(dev), 0)
    ctx = ctypes.c_void_p()
    if cu.cuCtxCreate_v2(ctypes.byref(ctx), 0, dev) != 0:
        return False, "cuCtxCreate 失败", 0
    mod = ctypes.c_void_p()
    rc = cu.cuModuleLoadData(ctypes.byref(mod), ctypes.c_char_p(cubin))
    if rc != 0:
        return False, f"cuModuleLoadData rc={rc}", 0
    fn = ctypes.c_void_p()
    rc = cu.cuModuleGetFunction(ctypes.byref(fn), mod, b"k")
    if rc != 0:
        return False, f"cuModuleGetFunction rc={rc}", 0
    dptr = ctypes.c_uint64()
    cu.cuMemAlloc_v2(ctypes.byref(dptr), 8)
    cu.cuMemsetD8_v2(dptr, 0, 8)
    arg = ctypes.c_uint64(dptr.value)
    params = (ctypes.c_void_p * 1)(ctypes.cast(ctypes.byref(arg), ctypes.c_void_p))
    rc = cu.cuLaunchKernel(fn, 1, 1, 1, 1, 1, 1, 0, None, params, None)
    if rc != 0:
        return False, f"cuLaunchKernel rc={rc}", 0
    rc = cu.cuCtxSynchronize()
    if rc != 0:
        return False, f"cuCtxSynchronize rc={rc}", 0
    out = ctypes.c_uint32()
    cu.cuMemcpyDtoH_v2(ctypes.byref(out), dptr, 4)
    cu.cuMemFree_v2(dptr)
    cu.cuCtxDestroy_v2(ctx)
    return True, "ok", out.value


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("cubin")
    ap.add_argument("--patch", action="append", default=[])
    ap.add_argument("--keep", default=None, help="打了补丁的 cubin 写到哪")
    args = ap.parse_args()
    raw = bytearray(Path(args.cubin).read_bytes())
    for spec in args.patch:
        patch_bytes(raw, spec)
    if args.keep:
        Path(args.keep).write_bytes(bytes(raw))
    ok, why, val = run(bytes(raw))
    print(f"{Path(args.cubin).name} patch={args.patch}: {why} 结果={val}")
    return 0 if (ok and val == 100) else (1 if ok else 2)


if __name__ == "__main__":
    raise SystemExit(main())
