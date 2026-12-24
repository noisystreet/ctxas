#!/usr/bin/env python3
"""改字节让 nvdisasm 判定：ATOMG 的 w2 低位字节 / w1 高位是干什么的。

做法：ptxas -O0 汇编 `probe_ops32.ptx` → 找第一条 ATOMG（w0 = 0x040f79a8）→
逐个翻转 w2 的低位字节 / w1 的每一位 → 看 nvdisasm 念出的文本怎么变。

用法：python3 probe_flip.py        （需要 ptxas + nvdisasm）
输出快照：flip.txt
"""
from __future__ import annotations

import pathlib
import struct
import subprocess
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
W0 = 0x040F79A8  # probe_ops32 的第一条 ATOMG：ATOMG.E.ADD… PT, R15, [R4.64], R15


def cubin(work: pathlib.Path) -> bytearray:
    work_in, work_out = HERE / "probe_ops32.ptx", work / "x.cubin"
    subprocess.run(
        ["ptxas", "--opt-level=0", "-arch=sm_80", str(work_in), "-o", str(work_out)],
        check=True,
    )
    return bytearray(work_out.read_bytes())


def disasm_atom(blob: bytearray, work: pathlib.Path) -> str:
    tmp = work / "flip.cubin"
    tmp.write_bytes(blob)
    # 翻转可能造出非法编码 → nvdisasm 非零退出，这本身就是结论，不当成脚本错误
    r = subprocess.run(["nvdisasm", "-c", "-hex", str(tmp)], capture_output=True, text=True)
    if r.returncode != 0:
        return "(nvdisasm 拒绝：非法编码)"
    for line in r.stdout.splitlines():
        if "ATOM" in line:
            return line.split("*/")[1].split(";")[0].strip()
    return "(这条指令不再是 ATOM)"


def main() -> None:
    with tempfile.TemporaryDirectory() as d:
        work = pathlib.Path(d)
        data = cubin(work)
        off = data.find(struct.pack("<I", W0))
        if off < 0:
            raise SystemExit("找不到那条 ATOMG（probe_ops32.ptx 变了？）")
        w1_off, w2_off = off + 4, off + 8
        w1, w2 = struct.unpack_from("<I", data, w1_off)[0], struct.unpack_from("<I", data, w2_off)[0]
        print("# 生成：python3 probe_flip.py（改字节 + nvdisasm 判定）")
        print(f"\n## 基线：w0={W0:#010x} w1={w1:#010x} w2={w2:#010x}")
        print(f"   {disasm_atom(data, work)}")

        print(f"\n## w2 低位字节 = {w2 & 0xff:#04x}：逐位翻转")
        for bit in range(8):
            blob = bytearray(data)
            blob[w2_off] = (w2 & 0xFF) ^ (1 << bit)
            print(f"   bit{bit} → {disasm_atom(blob, work)}")

        print(f"\n## w1 = {w1:#010x}：翻转 bit8..31（低 8 位是值寄存器，不动）")
        for bit in range(8, 32):
            blob = bytearray(data)
            struct.pack_into("<I", blob, w1_off, w1 ^ (1 << bit))
            print(f"   bit{bit} → {disasm_atom(blob, work)}")


if __name__ == "__main__":
    main()
