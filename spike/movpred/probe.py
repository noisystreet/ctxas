#!/usr/bin/env python3
"""ISETP 的**合并谓词**字段在哪 —— 改字节让 nvdisasm 判定（2026-12-20）。

背景：`mov.pred %pX, %pY`（谓词复制）在 SASS 里没有专门指令，计划用
`ISETP.T.AND Px, PT, RZ, RZ, Py`（cmp=T 恒真、与合并谓词 AND ⇒ 结果 = Py）。
要这么做，得先知道「文本里最后一个操作数（那个 `, PT`）」在哪个位。

做法：ptxas 汇编一个只含 1 条 ISETP 的 kernel → 逐个翻转该指令 **w2** 的每一位 →
看 nvdisasm 念出来的文本怎么变。谁把最后那个 `PT` 变成 `P6/P5/P3` / `!PT`，就是它。

用法：python3 probe.py        （需要 PATH 里有 ptxas + nvdisasm）
输出快照：movpred-probe.txt
"""
from __future__ import annotations

import pathlib
import struct
import subprocess
import tempfile

HERE = pathlib.Path(__file__).resolve().parent


def text_section(data: bytes) -> tuple[int, int]:
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shent, shnum, shstr = struct.unpack_from("<HHH", data, 0x3A)

    def sec(i):
        return struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shent)

    strtab = sec(shstr)[4]
    for i in range(shnum):
        s = sec(i)
        start = strtab + s[0]
        if data[start : data.index(b"\0", start)].decode() == ".text.k":
            return s[4], s[5]
    raise SystemExit("找不到 .text.k")


def disasm_isetp(blob: bytes, work: pathlib.Path) -> str:
    p = work / "x.cubin"
    p.write_bytes(blob)
    out = subprocess.run(["nvdisasm", "-c", str(p)], capture_output=True, text=True).stdout
    for line in out.splitlines():
        if "ISETP" in line:
            return line.split("*/", 1)[1].strip()
    return "(没解出 ISETP)"


def main() -> int:
    with tempfile.TemporaryDirectory() as tmp:
        work = pathlib.Path(tmp)
        cubin = work / "p.cubin"
        subprocess.run(["ptxas", "-arch=sm_80", str(HERE / "probe.ptx"), "-o", str(cubin)],
                       check=True)
        data = bytearray(cubin.read_bytes())
        off, _size = text_section(bytes(data))
        # ISETP 在 0x0010 → 第 1 条；w2 在 +8
        w2_off = off + 16 + 8
        w2 = struct.unpack_from("<I", data, w2_off)[0]
        base = disasm_isetp(bytes(data), work)
        print("## 基准（ptxas 产物）")
        print(f"w2 = 0x{w2:08x}  →  {base}")
        print()
        print("## 逐位翻转 w2（只列 nvdisasm 读法变了的位）")
        for bit in range(32):
            b = bytearray(data)
            struct.pack_into("<I", b, w2_off, w2 ^ (1 << bit))
            t = disasm_isetp(bytes(b), work)
            if t != base:
                print(f"bit {bit:2d} → {t}")
        print()
        print("## round-trip：我们要发的三条（w0=0xff00720c w1=0xff w3=0x000fe400）")
        for tag, cw2 in (
            ("常量假 ISETP.NE", 0x03F00070 | (5 << 12)),
            ("常量真 ISETP.EQ", 0x03F00070 | (2 << 12)),
            ("复制   ISETP.T ", (0x03F00070 & ~(7 << 23)) | (1 << 23) | (7 << 12)),
        ):
            b = bytearray(data)
            for k, w in enumerate((0xFF00720C, 0x000000FF, cw2, 0x000FE400)):
                struct.pack_into("<I", b, off + 16 + k * 4, w)
            print(f"{tag}: w2=0x{cw2:08x} → {disasm_isetp(bytes(b), work)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
