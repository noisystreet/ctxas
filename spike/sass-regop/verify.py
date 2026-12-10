#!/usr/bin/env python3
"""反汇编验证：把 **ctxas 编出来的字节** 交给 nvdisasm，看它解码成什么。

与 golden 断言的分工：
  golden  = 「我们编的字节 == ptxas 编的字节」（依赖某个 ptxas 版本的具体选择）；
  本脚本  = 「我们编的字节 → nvdisasm 解码 → 预期指令」（只依赖 SASS 语义）。

后者能验证**拿不到 ptxas 样本**的形态 —— 例如寄存器源的 `IADD3`：编译器对 `a + b`
一律用 `IMAD.IADD`，所以我们没有 IADD3 reg-reg 的真实字节可比，只能反过来解码验证。

用法：python3 verify.py          （需要 nvcc + nvdisasm）
"""
from __future__ import annotations

import re
import struct
import subprocess
import tempfile
from pathlib import Path

ARCH = "sm_89"
CTXAS = Path(__file__).resolve().parents[2] / "build" / "ctxas"
CONTAINER_SRC = 'extern "C" __global__ void k(unsigned int* out) { }\n'

# 要验证的指令（每行一条 SASS 文本，交给 ctxas emit-text）
CASES = {
    "shf_l_reg": "SHF.L.U32 R5, R0, R5, RZ",
    # SHF.R.U32.HI 暂不支持：它与 SHF.L **共用 opcode 0x7a19**，靠 word2 区分
    # （实测常量形态 w2=0x00011605 vs 左移的 0x000006ff），且操作数顺序也不同
    # （`SHF.R.U32.HI R5, RZ, shift, R5`）。要做得单独定位，见 spike/sass-s2 的读数。
    "iadd3_reg": "IADD3 R5, R0, R6, RZ",
    "lop3_reg": "LOP3.LUT R5, R0, R6, RZ, 0xc0, !PT",
}


def find_text(cubin: Path) -> tuple[int, int]:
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


def disasm(cubin: Path) -> list[str]:
    out = subprocess.run(["nvdisasm", "-c", str(cubin)], capture_output=True, text=True).stdout
    lines = []
    for line in out.splitlines():
        line = line.strip()
        if line.startswith("/*") and "*/" in line:
            body = line.split("*/", 1)[1].strip().rstrip(";").strip()
            if body:
                lines.append(body)
    return lines


def main() -> int:
    failures = 0
    with tempfile.TemporaryDirectory(prefix="verify.") as tmp:
        work = Path(tmp)

        # 容器只用来给 nvdisasm 一个合法的 ELF；内容会被覆盖
        src = work / "c.cu"
        src.write_text(CONTAINER_SRC, encoding="utf-8")
        container = work / "c.cubin"
        subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(container)],
                       check=True, capture_output=True)
        off, size = find_text(container)
        n_insn = size // 16

        for name, text in CASES.items():
            spec = work / f"{name}.sass"
            spec.write_text(text + "\n" + "NOP\n" * (n_insn - 1), encoding="utf-8")
            text_bin = work / f"{name}.text"
            r = subprocess.run([str(CTXAS), "emit-text", str(spec), "-o", str(text_bin)],
                               capture_output=True, text=True)
            if r.returncode != 0:
                print(f"❌ {name}: emit-text 失败：{r.stderr.strip()}")
                failures += 1
                continue

            patched = bytearray(container.read_bytes())
            patched[off : off + size] = text_bin.read_bytes()
            out_cubin = work / f"{name}.cubin"
            out_cubin.write_bytes(bytes(patched))

            decoded = disasm(out_cubin)
            got = decoded[0] if decoded else "<空>"
            if got == text:
                print(f"✅ {name:12s} {text}")
            else:
                print(f"❌ {name:12s} 期望 {text}")
                print(f"   {'':12s} 实得 {got}")
                failures += 1

    print()
    if failures == 0:
        print("全部 round-trip 通过（ctxas 编 → nvdisasm 解 → 与预期一致）")
        return 0
    print(f"{failures} 条不一致")
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
