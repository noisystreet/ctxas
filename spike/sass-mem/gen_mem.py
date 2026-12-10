#!/usr/bin/env python3
"""定位访存指令（LDG/STG）的字段：寄存器、偏移、地址宽度各占哪几位。

S2 那轮只覆盖了寄存器型指令（IMAD/MOV/IADD3/LOP3/SHF）。访存不一样：
已知 `STG.E [R2.64], R5` 的源寄存器 R5 落在 **word1**，而不是 word0 的 byte3 ——
所以不能照搬「dst 在 bit16..23、src 在 bit24..31」那套。

做法同 S2：**同一个 kernel 只动一个维度**，比较 .text 字节。
维度：偏移量 / 数据寄存器 / 地址寄存器 / (.32 vs .64)。

用法：python3 gen_mem.py
"""
from __future__ import annotations

import struct
import subprocess
import tempfile
from pathlib import Path

ARCH = "sm_89"

# 每个变体：名字 → kernel 源码。刻意用运行期参数，避免 ptxas 折掉。
VARIANTS = {
    # --- STG：只改偏移 ---
    "stg_off0": """
extern "C" __global__ void k(unsigned int* p, unsigned int v) { p[0] = v; }
""",
    "stg_off4": """
extern "C" __global__ void k(unsigned int* p, unsigned int v) { p[4] = v; }
""",
    "stg_off100": """
extern "C" __global__ void k(unsigned int* p, unsigned int v) { p[100] = v; }
""",
    # --- STG：只改数据寄存器（用第二个值，逼 ptxas 用别的寄存器）---
    "stg_two_vals": """
extern "C" __global__ void k(unsigned int* p, unsigned int v, unsigned int w) {
    p[0] = v;
    p[1] = w;
}
""",
    # --- LDG：只改偏移 ---
    "ldg_off0": """
extern "C" __global__ void k(unsigned int* p, unsigned int* out) { out[0] = p[0]; }
""",
    "ldg_off4": """
extern "C" __global__ void k(unsigned int* p, unsigned int* out) { out[0] = p[4]; }
""",
    # --- 字节宽度：.u8 存 vs .u32 存（看是否只改 opcode 后缀位）---
    "stg_u8": """
extern "C" __global__ void k(unsigned char* p, unsigned int v) { p[0] = (unsigned char)v; }
""",
}

# 想抓的助记符前缀
WANT = ("STG", "LDG")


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


def build(name: str, source: str, work: Path) -> tuple[list[str], list[bytes]]:
    src = work / f"{name}.cu"
    src.write_text(source, encoding="utf-8")
    cubin = work / f"{name}.cubin"
    subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(cubin)],
                   check=True, capture_output=True)
    text = find_text(cubin)
    insns = [text[i : i + 16] for i in range(0, len(text), 16)]
    return disasm(cubin), insns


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


def show(label: str, a_text: str, a_bytes: bytes, b_text: str, b_bytes: bytes) -> None:
    print(f"  {label}")
    print(f"    A: {a_text}")
    print(f"       {' '.join(f'{x:02x}' for x in a_bytes)}")
    print(f"    B: {b_text}")
    print(f"       {' '.join(f'{x:02x}' for x in b_bytes)}")
    # word3（control）不参与比较：我们固定填 kControlWord，ptxas 按调度算
    print(f"    差异位（含 word3，仅供参考）: {describe(diff_bits(a_bytes, b_bytes))}")
    print(f"    差异位（仅前 12 字节）      : {describe(diff_bits(a_bytes[:12], b_bytes[:12]))}")
    print()


OUT_DIR = Path(__file__).resolve().parents[2] / "tests" / "golden" / "sass"

# 导出到 golden 表的变体名（其余只用于差分观察）
GOLDEN = {
    "stg_off0": "stg_e_u32_off0",
    "stg_off4": "stg_e_u32_off16",
    "stg_off100": "stg_e_u32_off400",
    "stg_u8": "stg_e_u8_off0",
    "ldg_off0": "ldg_e_u32_off0",
    "ldg_off4": "ldg_e_u32_off16",
}


def export_golden(name: str, out_name: str, texts: list[str], insns: list[bytes]) -> None:
    rows = [(t, insns[i].hex()) for i, t in enumerate(texts) if t.split()[0].startswith(WANT)]
    if not rows:
        raise SystemExit(f"{name}: 没有访存指令可导出")
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    (OUT_DIR / f"{out_name}.txt").write_text(
        "# 由 spike/sass-mem/gen_mem.py 生成；格式：<SASS 文本>\t<16 字节 hex>\n"
        + "".join(f"{t}\t{h}\n" for t, h in rows),
        encoding="utf-8",
    )
    print(f"golden: {out_name}.txt ← {rows[0][0]}")


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="mem.") as tmp:
        work = Path(tmp)
        built: dict[str, tuple[list[str], list[bytes]]] = {}
        for name, source in VARIANTS.items():
            built[name] = build(name, source, work)

        print("=== 导出 golden")
        for variant, out_name in GOLDEN.items():
            texts_g, insns_g = built[variant]
            export_golden(variant, out_name, texts_g, insns_g)
        print()

        print("=== 各变体里的访存指令")
        for name, (texts, insns) in built.items():
            for i, text in enumerate(texts):
                if text.split()[0].startswith(WANT):
                    print(f"  {name:14s} [{i:2d}] {text:44s} {' '.join(f'{x:02x}' for x in insns[i])}")
        print()

        def first_mem(name: str) -> tuple[str, bytes] | None:
            texts, insns = built[name]
            for i, text in enumerate(texts):
                if text.split()[0].startswith(WANT):
                    return text, insns[i]
            return None

        print("=== 差分：只改偏移量（定位偏移字段）")
        base = first_mem("stg_off0")
        for other in ("stg_off4", "stg_off100"):
            got = first_mem(other)
            if base and got:
                show(f"stg_off0  vs  {other}", base[0], base[1], got[0], got[1])

        print("=== 差分：只改数据寄存器")
        texts, insns = built["stg_two_vals"]
        mem = [(t, b) for t, b in zip(texts, insns) if t.split()[0].startswith("STG")]
        if len(mem) >= 2:
            show("stg_two_vals 的两条 STG", mem[0][0], mem[0][1], mem[1][0], mem[1][1])

        print("=== 差分：LDG 的偏移")
        lbase = first_mem("ldg_off0")
        lgot = first_mem("ldg_off4")
        if lbase and lgot:
            show("ldg_off0  vs  ldg_off4", lbase[0], lbase[1], lgot[0], lgot[1])

        print("=== 差分：u8 存 vs u32 存")
        u8 = first_mem("stg_u8")
        if base and u8:
            show("stg_off0(.u32)  vs  stg_u8(.u8)", base[0], base[1], u8[0], u8[1])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
