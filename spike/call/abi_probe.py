#!/usr/bin/env python3
"""device call ABI 的**字节级**测量：CALL / RET 的四个 word + cubin 形状。

**为什么要有它**：`probe.sh` 只给了 nvdisasm 的**文本**（能看到 `CALL.REL.NOINC ($k$add2)`），
但要做真 ABI 得知道**编码**：相对还是绝对、目标/返回地址放哪个 word、cubin 里 callee 放哪、
要不要符号 / 重定位。这个脚本把这些一条条打出来。

用法：python3 abi_probe.py        （需要 ptxas；PATH 里有就行）
输出快照见 README 的「2026-12-22」那节（结论抄进 README）。
"""
from __future__ import annotations

import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def sections(b: bytes) -> list[dict]:
    shoff, = struct.unpack_from("<Q", b, 0x28)
    entsize, num, strndx = struct.unpack_from("<HHH", b, 0x3A)
    out = []
    for i in range(num):
        f = struct.unpack_from("<IIQQQQIIQQ", b, shoff + i * entsize)
        out.append(dict(i=i, name_off=f[0], type=f[1], flags=f[2], off=f[4], size=f[5],
                        link=f[6], info=f[7], align=f[8], entsize=f[9]))
    strs = b[out[strndx]["off"]:out[strndx]["off"] + out[strndx]["size"]]
    for s in out:
        end = strs.find(b"\0", s["name_off"])
        s["name"] = strs[s["name_off"]:end].decode()
    return out


def main() -> int:
    src = HERE / "probe.ptx"
    with tempfile.TemporaryDirectory() as tmp:
        cubin = Path(tmp) / "probe.cubin"
        r = subprocess.run(["ptxas", "-arch=sm_80", str(src), "-o", str(cubin)])
        if r.returncode != 0:
            print("ptxas 失败", file=sys.stderr)
            return 1
        b = cubin.read_bytes()
        secs = sections(b)
        text = next(s for s in secs if s["name"] == ".text.k")
        print(f"== 段：{text['name']} 大小 {text['size']}（callee 在**同一个** .text.k 里）")
        print("== 关键位置的 4 个 word：")
        for pc, why in ((0x10, "MOV R2, 0x40（返回地址）"), (0x30, "CALL.REL.NOINC"),
                        (0xC0, "RET.REL.NODEC R2")):
            w = struct.unpack("<IIII", b[text["off"] + pc:text["off"] + pc + 16])
            print(f"  {pc:#06x} {why:26s} w0={w[0]:#010x} w1={w[1]:#010x} "
                  f"w2={w[2]:#010x} w3={w[3]:#010x}")
        print("== 符号表（callee 是 FUNC GLOBAL、shndx=`.text.k`、value=段内偏移）：")
        sym = next(s for s in secs if s["name"] == ".symtab")
        strs = b[secs[sym["link"]]["off"]:secs[sym["link"]]["off"] + secs[sym["link"]]["size"]]
        for k in range(sym["size"] // 24):
            nm, info, other, shndx, val, size = struct.unpack_from("<IBBHQQ", b, sym["off"] + k * 24)
            name = strs[nm:strs.find(b"\0", nm)].decode() or "(空)"
            if (info & 0xF) == 2:  # STT_FUNC
                print(f"  [{k:2d}] {name:22s} value={val:#x} size={size:#x} shndx={shndx}")
        print("== 有没有 `.rel.text.*`（call 目标是否走重定位）：",
              any(s["name"].startswith(".rel.text") for s in secs))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
