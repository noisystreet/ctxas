#!/usr/bin/env python3
"""定位「寄存器源」的编码：`IADD3 Rd, Ra, Rb, RZ` 里 Rb 落在哪几位？

已有能力只覆盖常量源（`IADD3 Rd, Ra, c[0x0][off], RZ`，word1 = 偏移<<6）。
算术要能用，必须支持寄存器-寄存器形态，而 Rb 的位置是未知的 —— 用同一套差分法测。

关键手法：**保证操作数真的在寄存器里**。直接 `out[0] = x + y` 会被 ptxas 编成
「读常量 bank 相加」；必须先各自算一步，让 a、b 落到 R 上。

用法：python3 gen_regop.py
"""
from __future__ import annotations

import struct
import subprocess
import tempfile
from pathlib import Path

ARCH = "sm_89"

# 所有变体共享同一前奏：把两个参数各算一步，强制它们的值落到寄存器。
# 必须让 threadIdx 参与：只用参数算的话，各线程值相同，ptxas 会把它放进
# uniform register（URn）走 uniform datapath，我们就测不到普通寄存器形态。
PRELUDE = """
    unsigned int a = x * 3u + threadIdx.x;
    unsigned int b = y ^ (threadIdx.x + 0x55u);
"""

# 用 inline asm 强制出「寄存器-寄存器」形态：C 写法会被 ptxas 折成立即数/融合。
def asm_rr(ptx: str) -> str:
    return f'unsigned int r; asm("{ptx}" : "=r"(r) : "r"(a), "r"(b)); out[0] = r;'


VARIANTS = {
    "iadd3_rr": asm_rr("add.u32 %0, %1, %2;"),
    "iadd3_rr_sub": asm_rr("sub.u32 %0, %1, %2;"),
    "lop3_and_rr": asm_rr("and.b32 %0, %1, %2;"),
    "lop3_or_rr": asm_rr("or.b32 %0, %1, %2;"),
    "lop3_xor_rr": asm_rr("xor.b32 %0, %1, %2;"),
    "shf_l_rr": asm_rr("shl.b32 %0, %1, %2;"),
    "shf_r_rr": asm_rr("shr.u32 %0, %1, %2;"),
    "imad_rr": asm_rr("mul.lo.u32 %0, %1, %2;"),
}

TEMPLATE = """\
extern "C" __global__ void k(unsigned int* out, unsigned int x, unsigned int y) {{
{prelude}{body}
}}
"""

# 想抓的助记符前缀（多个候选：不同 op 用不同指令）
WANT = ("IADD3", "LOP3", "SHF", "IMAD")


def find_text(cubin: Path) -> bytes:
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
            return data[off : off + size]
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


def build(name: str, body: str, work: Path) -> tuple[list[str], list[bytes]]:
    src = work / f"{name}.cu"
    src.write_text(TEMPLATE.format(prelude=PRELUDE, body=body), encoding="utf-8")
    cubin = work / f"{name}.cubin"
    subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(cubin)],
                   check=True, capture_output=True)
    text = find_text(cubin)
    insns = [text[i : i + 16] for i in range(0, len(text), 16)]
    return disasm(cubin), insns


def words(b: bytes) -> list[int]:
    return [int.from_bytes(b[i * 4 : i * 4 + 4], "little") for i in range(4)]


def diff_bits(a: bytes, b: bytes) -> list[int]:
    x = int.from_bytes(a, "little") ^ int.from_bytes(b, "little")
    return [i for i in range(len(a) * 8) if (x >> i) & 1]


def describe(bits: list[int]) -> str:
    if not bits:
        return "（无差异）"
    ranges: list[tuple[int, int]] = []
    start = prev = bits[0]
    for bit in bits[1:]:
        if bit == prev + 1:
            prev = bit
            continue
        ranges.append((start, prev))
        start = prev = bit
    ranges.append((start, prev))
    return ", ".join(f"bit {s}" if s == e else f"bit {s}..{e}" for s, e in ranges)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="regop.") as tmp:
        work = Path(tmp)
        built = {name: build(name, body, work) for name, body in VARIANTS.items()}

        print("=== 各变体里的算术指令（只看带两个寄存器源的）")
        for name, (texts, insns) in built.items():
            for i, text in enumerate(texts):
                if not text.split()[0].startswith(WANT):
                    continue
                # 只看「不像常量引用」的那条：含 c[0x0] 的跳过
                if "c[0x0]" in text:
                    continue
                w = words(insns[i])
                print(f"  {name:14s} [{i:2d}] {text:46s}")
                print(f"       w0=0x{w[0]:08x} w1=0x{w[1]:08x} w2=0x{w[2]:08x} w3=0x{w[3]:08x}")
            print()

        # 差分：同一条指令，只改「第二源寄存器」
        # 比较 iadd3_rr 与 iadd3_rr_sub：两者形状相同，只有取反位不同，说明寄存器字段一致。
        print("=== 差分：不同变体里同助记符的指令（定位源寄存器字段）")
        picked: dict[str, tuple[str, bytes]] = {}
        for name, (texts, insns) in built.items():
            for i, text in enumerate(texts):
                head = text.split()[0]
                if not head.startswith(WANT) or "c[0x0]" in text:
                    continue
                picked[name] = (text, insns[i])
                break
        names = list(picked)
        base_name = names[0] if names else None
        if base_name:
            for name in names[1:]:
                a_text, a_bytes = picked[base_name]
                b_text, b_bytes = picked[name]
                print(f"  {base_name}  vs  {name}")
                print(f"    A: {a_text}")
                print(f"    B: {b_text}")
                print(f"    差异位（前 12 字节）: {describe(diff_bits(a_bytes[:12], b_bytes[:12]))}")
                print()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
