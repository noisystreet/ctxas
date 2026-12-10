#!/usr/bin/env python3
"""定位 `ISETP`（比较→谓词）的编码：opcode、比较码、谓词寄存器各在哪几位。

这是控制流的第一块前置。做法同前几轮：**只改一个维度**再比较字节。
维度：比较关系（lt/gt/eq/ne）、谓词编号（P0/P1）、源类型（寄存器/立即数）。

用 inline asm 生成干净样本 —— C 写法会被 ptxas 融合成 SEL/SELP 或直接折掉。

用法：python3 gen_pred.py
"""
from __future__ import annotations

import struct
import subprocess
import tempfile
from pathlib import Path

ARCH = "sm_89"

PRELUDE = """
    unsigned int a = x * 3u + threadIdx.x;
    unsigned int b = y ^ (threadIdx.x + 0x55u);
"""


def cmp_variant(rel: str, pred: str = "p", src2: str = "%2") -> str:
    """生成 `setp.<rel> p, %1, src2` 并把它用掉（否则会被删掉）。"""
    return (f'unsigned int r; bool t; '
            f'asm("{{ .reg .pred {pred}; setp.{rel}.u32 {pred}, %1, {src2}; selp.u32 %0, 1, 0, {pred}; }}"'
            f' : "=r"(r) : "r"(a), "r"(b)); out[0] = r;')


def two_pred_variant() -> str:
    """两个**不同**谓词同时活着，用来区分 P0 与 P1 的编码位。

    第一版把两个 selp 都写进同一个输出，第二个把第一个覆盖了 —— ptxas 只留下了
    一条 ISETP，白测一轮。这里让两条结果都进最终的 out[0]。"""
    return ('unsigned int t1 = (a < b) ? 1u : 2u; '
            'unsigned int t2 = (a > b) ? 3u : 4u; '
            'out[0] = t1 + t2;')


VARIANTS = {
    "isetp_lt": cmp_variant("lt"),
    "isetp_gt": cmp_variant("gt"),
    "isetp_eq": cmp_variant("eq"),
    "isetp_ne": cmp_variant("ne"),
    "isetp_lt_p1": cmp_variant("lt", pred="q"),
    "isetp_lt_imm": cmp_variant("lt", src2="0x1234"),
    "two_preds": two_pred_variant(),
}

TEMPLATE = """\
extern "C" __global__ void k(unsigned int* out, unsigned int x, unsigned int y) {{
{prelude}{body}
}}
"""

WANT = ("ISETP",)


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
    return disasm(cubin), [text[i : i + 16] for i in range(0, len(text), 16)]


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
    with tempfile.TemporaryDirectory(prefix="pred.") as tmp:
        work = Path(tmp)
        built = {name: build(name, body, work) for name, body in VARIANTS.items()}

        print("=== 各变体里的 ISETP")
        first: dict[str, tuple[str, bytes]] = {}
        for name, (texts, insns) in built.items():
            for i, text in enumerate(texts):
                if not text.split()[0].startswith(WANT):
                    continue
                w = words(insns[i])
                print(f"  {name:14s} [{i:2d}] {text:52s}")
                print(f"       w0=0x{w[0]:08x} w1=0x{w[1]:08x} w2=0x{w[2]:08x} w3=0x{w[3]:08x}")
                if name not in first:
                    first[name] = (text, insns[i])
                if name != "two_preds":
                    break
            else:
                print(f"  {name:14s} —— 没有 ISETP（可能被优化掉了）")
        print()

        print("=== 差分：只改比较关系（定位比较码字段）")
        base = first.get("isetp_lt")
        for other in ("isetp_gt", "isetp_eq", "isetp_ne"):
            got = first.get(other)
            if base and got:
                print(f"  lt vs {other[6:]:4s}  {describe(diff_bits(base[1][:12], got[1][:12]))}")
        print()

        print("=== 差分：只改谓词编号（定位谓词字段）")
        p1 = first.get("isetp_lt_p1")
        if base and p1:
            print(f"  lt(P0) vs lt(P1)  {describe(diff_bits(base[1][:12], p1[1][:12]))}")
        print()

        print("=== 差分：只改第二源类型（定位源类型位）")
        imm = first.get("isetp_lt_imm")
        if base and imm:
            print(f"  lt(reg) vs lt(imm)  {describe(diff_bits(base[1][:12], imm[1][:12]))}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
