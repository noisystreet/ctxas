#!/usr/bin/env python3
"""S2 探针：SASS 编码能不能自己算出来？（差分法）

思路：**同一段 kernel，只改内联 PTX 的一条指令**，然后比较 `.text` 段的字节。
两边只差那一条指令的行为，于是「哪几位变了」就指向该字段。

这里不追求一次建全编码表，只回答三个能把 M-a 推进/否掉的问题：
  1. 指令是定长 16 字节吗？（顺带确认文本与字节能按序对齐）
  2. 立即数、目标寄存器、opcode 分别落在哪些位？
  3. 「同形状换 opcode」（add/sub、and/or）能否只改少数字节 —— 决定 M-a 是查表还是拼接。

用法：python3 s2_diff.py            （需要 nvcc + nvdisasm；生成物跑完即删）
"""
from __future__ import annotations

import re
import struct
import subprocess
import tempfile
from pathlib import Path

ARCH = "sm_89"

# (名字, 内联 PTX)。刻意让所有变体共享同一骨架，只有 asm 里那一条不同。
VARIANTS = [
    ("mov_1", "mov.u32 %0, 1;"),
    ("mov_2", "mov.u32 %0, 2;"),
    ("mov_0x1234", "mov.u32 %0, 0x1234;"),
    ("mov_rr", "mov.u32 %0, %1;"),
    ("add", "add.u32 %0, %1, %2;"),
    ("sub", "sub.u32 %0, %1, %2;"),
    ("and_b32", "and.b32 %0, %1, %2;"),
    ("or_b32", "or.b32 %0, %1, %2;"),
    ("xor_b32", "xor.b32 %0, %1, %2;"),
    ("shl", "shl.b32 %0, %1, %2;"),
    ("shr", "shr.u32 %0, %1, %2;"),
]

# 成对差分：同形状、只换 opcode 的两两比较（比各自对基线更能定位 opcode 域）。
PAIRS = [("and_b32", "or_b32"), ("and_b32", "xor_b32"), ("add", "sub"), ("shl", "shr")]

TEMPLATE = """\
extern "C" __global__ void k(unsigned int* out, unsigned int x, unsigned int y) {{
    unsigned int a;
    asm("{asm}" : "=r"(a) : "r"(x), "r"(y));
    out[0] = a;
}}
"""

INSN_RE = re.compile(r"/\*([0-9a-f]{4})\*/\s+(.*?);")


def read_text_section(cubin: Path) -> bytes:
    data = cubin.read_bytes()
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shentsize = struct.unpack_from("<H", data, 0x3A)[0]
    shnum = struct.unpack_from("<H", data, 0x3C)[0]
    shstrndx = struct.unpack_from("<H", data, 0x3E)[0]
    str_off = struct.unpack_from("<Q", data, shoff + shstrndx * shentsize + 0x18)[0]

    def section_name(offset: int) -> str:
        name_off = struct.unpack_from("<I", data, offset)[0]
        end = data.index(b"\0", str_off + name_off)
        return data[str_off + name_off : end].decode()

    for i in range(shnum):
        off = shoff + i * shentsize
        if section_name(off).startswith(".text."):
            body_off, size = struct.unpack_from("<QQ", data, off + 0x18)
            return data[body_off : body_off + size]
    raise SystemExit("找不到 .text.<kernel> 段")


def disassemble(cubin: Path) -> list[str]:
    out = subprocess.run(["nvdisasm", "-c", str(cubin)], capture_output=True, text=True,
                         check=True).stdout
    return [m.group(2).strip() for m in INSN_RE.finditer(out)]


def build(name: str, asm: str, workdir: Path) -> tuple[list[str], list[bytes]]:
    src = workdir / f"{name}.cu"
    cubin = workdir / f"{name}.cubin"
    src.write_text(TEMPLATE.format(asm=asm), encoding="utf-8")
    subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(cubin)],
                   check=True, capture_output=True)
    text = read_text_section(cubin)
    if len(text) % 16 != 0:
        raise SystemExit(f"{name}: .text 大小 {len(text)} 不是 16 的倍数（指令定长假设被推翻）")
    insns = [text[i : i + 16] for i in range(0, len(text), 16)]
    return disassemble(cubin), insns


def diff_bits(a: bytes, b: bytes) -> list[int]:
    """返回不同的 bit 下标（0 = 最低位），按 bit 号升序。"""
    x = int.from_bytes(a, "little") ^ int.from_bytes(b, "little")
    return [i for i in range(len(a) * 8) if (x >> i) & 1]


def describe(bits: list[int]) -> str:
    if not bits:
        return "（无差异）"
    # 连续位压成区间，方便看字段边界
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
    with tempfile.TemporaryDirectory(prefix="s2diff.") as tmp:
        workdir = Path(tmp)
        built = {}
        for name, asm in VARIANTS:
            built[name] = build(name, asm, workdir)

        base_text, base_insns = built["mov_1"]
        print(f"arch={ARCH}；基线 = mov_1，共 {len(base_insns)} 条指令（16 字节/条）\n")

        # --- 问题 1：指令是否定长、文本与字节能否按序对齐 ---
        print("=== 1) 定长与对齐")
        for name, (text, insns) in built.items():
            status = "OK" if len(text) == len(insns) else f"不齐（文本 {len(text)} vs 字节 {len(insns)}）"
            print(f"  {name:12s} {len(insns):2d} 条  {status}")
        print()

        # --- 问题 2/3：逐变体对基线做差分 ---
        print("=== 2) 与基线 mov_1 的差分（只看文本不同的指令）")
        for name, (text, insns) in built.items():
            if name == "mov_1":
                continue
            print(f"\n-- {name}")
            # 只关心「助记符变了」的指令：那才是 opcode 差分的对象；
            # 仅有操作数变化的（比如用到 %1 导致 c[...] 不同）会淹没真正的信号。
            mnemonic_diffs = []
            other_diffs = []
            for i in range(min(len(insns), len(base_insns))):
                if text[i] == base_text[i]:
                    continue
                same_mnemonic = text[i].split()[0] == base_text[i].split()[0]
                (other_diffs if same_mnemonic else mnemonic_diffs).append(i)
            for label, idxs in (("助记符不同", mnemonic_diffs), ("仅操作数不同", other_diffs)):
                if not idxs:
                    continue
                print(f"   —— {label}（{len(idxs)} 处）")
                for i in idxs[:3]:
                    print(f"   [{i}] 基线: {base_text[i]}")
                    print(f"        {name:8s}: {text[i]}")
                    print(f"        字节基线: {' '.join(f'{x:02x}' for x in base_insns[i])}")
                    print(f"        字节{name:8s}: {' '.join(f'{x:02x}' for x in insns[i])}")
                    print(f"        差异位: {describe(diff_bits(base_insns[i], insns[i]))}")
            if not mnemonic_diffs and not other_diffs:
                print("   （与基线逐条相同）")

        # --- 问题 3：成对差分（同形状换 opcode）---
        print("\n=== 3) 成对差分：同形状、只换 opcode")
        for left, right in PAIRS:
            ltext, lins = built[left]
            rtext, rins = built[right]
            print(f"\n-- {left}  vs  {right}")
            if len(lins) != len(rins):
                print(f"   ⚠ 指令数不同（{len(lins)} vs {len(rins)}），按 index 对齐不可靠 —— 跳过")
                continue
            found = 0
            for i in range(min(len(lins), len(rins))):
                if ltext[i] == rtext[i]:
                    continue
                if ltext[i].split()[0] == rtext[i].split()[0] and found > 0:
                    continue  # 助记符相同的差异不是本节的关注点
                print(f"   [{i}] {left:8s}: {ltext[i]}")
                print(f"        {right:8s}: {rtext[i]}")
                print(f"        字节{left:8s}: {' '.join(f'{x:02x}' for x in lins[i])}")
                print(f"        字节{right:8s}: {' '.join(f'{x:02x}' for x in rins[i])}")
                print(f"        差异位: {describe(diff_bits(lins[i], rins[i]))}")
                found += 1
                if found >= 2:
                    break
            if found == 0:
                print("   （逐条相同）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
