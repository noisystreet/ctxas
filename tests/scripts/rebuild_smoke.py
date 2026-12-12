#!/usr/bin/env python3
"""`rebuild-cubin` 的三种组合回归：自己组装的 cubin 必须能被 driver 接受并跑。

为什么需要这条：`writer` / `symtab` / `note` 这些能力此前全靠手动验证，
没有任何回归保护 —— 改一处布局就可能悄悄弄坏，而单测只覆盖模块内部，
碰不到「driver 到底认不认」。

三种组合各自守一件事：
  默认              —— 段占位模式（4 个可删段写成 SHT_NULL）
  --keep-debug      —— 全段保留
  --keep-debug --self-symtab --sm=89
                    —— 再加上「符号表 + note 都自己生成」
最后一种顺带断言：`--sm=89` 生成的 note 必须与 ptxas 产物逐字节相同。

缺 nvcc / 无卡时返回 77（ctest 的 SKIP_RETURN_CODE）。
"""
from __future__ import annotations

import ctypes
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ARCH = "sm_89"
SKIP = 77


def section(data: bytes, want: str) -> bytes:
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    _, _, _, _, shent, shnum, shstrndx = struct.unpack_from("<IHHHHHH", data, 0x30)
    so = struct.unpack_from("<Q", data, shoff + shstrndx * shent + 0x18)[0]
    for i in range(shnum):
        o = shoff + i * shent
        n = struct.unpack_from("<I", data, o)[0]
        end = data.index(b"\0", so + n)
        if data[so + n : end].decode(errors="replace") == want:
            off, size = struct.unpack_from("<QQ", data, o + 0x18)
            return data[off : off + size]
    return b""


def try_run(path: Path) -> str:
    cu = ctypes.CDLL("libcuda.so.1")
    if cu.cuInit(0) != 0:
        return "SKIP: cuInit 失败"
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
            return f"load 拒绝（CUresult={rc}）"
        fn = ctypes.c_void_p()
        if cu.cuModuleGetFunction(ctypes.byref(fn), mod, b"k") != 0:
            return "GetFunction 失败"
        dptr = ctypes.c_uint64()
        if cu.cuMemAlloc_v2(ctypes.byref(dptr), 4) != 0:
            return "cuMemAlloc 失败"
        cu.cuMemsetD8_v2(dptr, 0, 4)
        out = ctypes.c_uint64(dptr.value)
        params = (ctypes.c_void_p * 1)(ctypes.addressof(out))
        if cu.cuLaunchKernel(fn, 1, 1, 1, 1, 1, 1, 0, None, params, None) != 0:
            return "launch 失败"
        if cu.cuCtxSynchronize() != 0:
            return "sync 失败"
        return "ok"
    finally:
        cu.cuCtxDestroy_v2(ctx)


def main() -> int:
    if len(sys.argv) < 2:
        print("用法: rebuild_smoke.py <ctxas>")
        return 2
    ctxas = sys.argv[1]
    if shutil.which("nvcc") is None:
        print("SKIP: 没有 nvcc，造不出容器")
        return SKIP

    with tempfile.TemporaryDirectory(prefix="rebuild-smoke.") as tmp:
        work = Path(tmp)
        src = work / "c.cu"
        src.write_text('extern "C" __global__ void k(unsigned long long o) { }\n', encoding="utf-8")
        base = work / "base.cubin"
        try:
            subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(base)],
                           check=True, capture_output=True)
        except subprocess.CalledProcessError as exc:
            print(f"SKIP: nvcc 失败\n{exc.stderr.decode()[:200]}")
            return SKIP

        cases = [
            ([], "默认"),
            (["--keep-debug"], "--keep-debug"),
            (["--keep-debug", "--self-symtab", "--sm=89"], "symtab+note 自产"),
            (["--keep-debug", "--params=8"], "nv.info/constant0 自产"),
        ]
        failed = 0
        for flags, label in cases:
            out = work / "r.cubin"
            r = subprocess.run([ctxas, "rebuild-cubin", str(base), "-o", str(out), *flags],
                               capture_output=True, text=True)
            if r.returncode != 0:
                print(f"❌ {label}: rebuild 失败\n{r.stdout}{r.stderr}")
                failed += 1
                continue
            verdict = try_run(out)
            if verdict.startswith("SKIP"):
                print(verdict)
                return SKIP
            if verdict != "ok":
                print(f"❌ {label}: {verdict}")
                failed += 1
                continue
            print(f"✅ {label}: {out.stat().st_size} 字节，load+launch+sync 通过")

        # 最后一条：`--sm=89` 时 note / .nv.info 必须与 ptxas 产物对得上。
        out = work / "r.cubin"
        subprocess.run([ctxas, "rebuild-cubin", str(base), "-o", str(out),
                        "--keep-debug", "--sm=89", "--params=8"], check=True,
                       capture_output=True)
        for name in (".note.nv.cuinfo", ".nv.info.k", ".nv.constant0.k"):
            a = section(base.read_bytes(), name)
            b = section(out.read_bytes(), name)
            if not a or a != b:
                print(f"❌ {name}: 重建结果与 ptxas 产物不同（{len(a)} vs {len(b)} 字节）")
                failed += 1
            else:
                print(f"✅ {name}: {len(a)} 字节逐字节相同")

        # tkinfo 是**唯一**例外：工具名必须署 ctxas（AGENTS 硬约束 3），
        # 所以判据改成「把 ctxas 换回 ptxas 后逐字节相同」——
        # 既锁住署名，也锁住其余字节一个都没漂。
        a = section(base.read_bytes(), ".note.nv.tkinfo")
        b = section(out.read_bytes(), ".note.nv.tkinfo")
        if not a or not b:
            print("❌ .note.nv.tkinfo: 段缺失")
            failed += 1
        elif b"ctxas\x00" not in b:
            print("❌ .note.nv.tkinfo: 没有署 ctxas")
            failed += 1
        elif b"ptxas\x00" in b:
            print("❌ .note.nv.tkinfo: 仍含 ptxas")
            failed += 1
        elif a != b.replace(b"ctxas\x00", b"ptxas\x00", 1):
            print("❌ .note.nv.tkinfo: 除工具名外还有字节差异")
            failed += 1
        else:
            print(f"✅ .note.nv.tkinfo: {len(a)} 字节，除工具名（ptxas→ctxas）外逐字节相同")

        return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
