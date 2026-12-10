#!/usr/bin/env python3
"""生成 M-a 的 golden 字节表：每条 SASS 指令的「文本 ↔ 16 字节」实测对。

为什么要这一步：ctxas 的构建**不许依赖 CUDA toolkit**（见顶层 CMakeLists 的边界），
所以单测不能现场调 nvcc。做法是把 ptxas 真实产出的字节冻结成表入库
（`tests/golden/sass/*.txt`），单测只读表 —— 与 hacc 的 golden 同路子。

用法：python3 gen_golden.py            （需要 nvcc + nvdisasm，只在更新 golden 时跑）
      产物写到 ../../tests/golden/sass/
"""
from __future__ import annotations

import struct
import subprocess
import tempfile
from pathlib import Path

ARCH = "sm_89"
OUT_DIR = Path(__file__).resolve().parents[2] / "tests" / "golden" / "sass"

# 每个变体：(名字, 内联 PTX 序列)。刻意让操作数都是**运行期值或不同常量**，
# 避免 ptxas 把整条指令优化没（S2/S3 踩过三次：常量折叠会让被测指令消失）。
VARIANTS = {
    # IMAD.MOV.U32 —— 「把立即数/常量搬到寄存器」的实际形态
    "imad_mov_imm": ["mov.u32 %0, 0x1234;"],
    "imad_mov_imm_small": ["mov.u32 %0, 7;"],
    "imad_mov_const": [],  # 由模板本身的参数加载产生（见下 expected_mnemonic）
    # MOV —— 另一种「搬常量」形态，ptxas 在上下文不同时会选它
    "mov_const": [],  # 同上
    "uldc64": [],  # 同上：抓 ULDC.64 UR4, c[0x0][0x118]
    # IADD3 —— 加法（减法靠 negate 位，不单独占 opcode）
    "iadd3_reg": ["add.u32 %0, %1, %2;"],
    # LOP3.LUT —— and/or/xor 共用一条编码，只差 LUT
    "lop3_and": ["and.b32 %0, %1, %2;"],
    "lop3_or": ["or.b32 %0, %1, %2;"],
    "lop3_xor": ["xor.b32 %0, %1, %2;"],
    # SHF —— 移位走 funnel shift
    "shf_l": ["shl.b32 %0, %1, %2;"],
}

# 从「参数加载」路径里捞的那两条，靠助记符定位
# 显式指定要从哪个助记符取样。**不要靠「跳过前几条参数装载」这类启发式**
# —— 第一版就是这么写的，结果 iadd3/lop3/shf 全抓到了 `IMAD.MOV.U32 ... c[...]`（参数装载），
# 生成了一张「6 个变体都是同一条指令」的假 golden 表。
EXPECT = {
    "imad_mov_const": "IMAD.MOV.U32",
    "mov_const": "MOV",
    "uldc64": "ULDC",
    "iadd3_reg": "IADD3",
    "lop3_and": "LOP3",
    "lop3_or": "LOP3",
    "lop3_xor": "LOP3",
    "shf_l": "SHF",
}

TEMPLATE = """\
extern "C" __global__ void k(unsigned int* out, unsigned int x, unsigned int y) {{
    unsigned int a;
    {body}
    out[0] = a;
}}
"""


def build(asm_lines: list[str], work: Path, name: str) -> Path:
    if asm_lines:
        body = 'asm("' + " ".join(asm_lines) + '" : "=r"(a) : "r"(x), "r"(y));'
    else:
        # 不做内联 PTX，让编译器自己生成「从参数搬进寄存器」的指令
        body = "a = x + y;"
    src = work / f"{name}.cu"
    src.write_text(TEMPLATE.format(body=body), encoding="utf-8")
    cubin = work / f"{name}.cubin"
    subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(cubin)],
                   check=True, capture_output=True)
    return cubin


def read_text(cubin: Path) -> bytes:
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


def main() -> int:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    total = 0
    with tempfile.TemporaryDirectory(prefix="golden.") as tmp:
        work = Path(tmp)
        for name, asm in VARIANTS.items():
            cubin = build(asm, work, name)
            text = read_text(cubin)
            insns = [text[i : i + 16] for i in range(0, len(text), 16)]
            texts = disasm(cubin)
            if len(insns) != len(texts):
                raise SystemExit(f"{name}: 文本 {len(texts)} 条 vs 字节 {len(insns)} 条，不齐")

            want = EXPECT.get(name)
            if want:
                picks = [i for i, t in enumerate(texts) if t.split()[0].startswith(want)]
                if not picks:
                    raise SystemExit(f"{name}: 找不到助记符 {want}")
                idx = picks[0]
            else:
                # 内联 PTX 路径：取「不是参数装载/收尾」的那条，即第 1 条非 mov 类
                idx = next((i for i, t in enumerate(texts)
                            if not t.startswith(("IMAD.MOV.U32 R1", "MOV R2", "MOV R3", "ULDC"))
                            and i > 0), None)
                if idx is None:
                    raise SystemExit(f"{name}: 找不到目标指令\n" + "\n".join(texts))

            rows = [(texts[idx], insns[idx].hex())]
            # 再带上一条同 mnemonic 的邻居（若有），让断言不止一个样本
            for j in picks[1:2] if want else []:
                rows.append((texts[j], insns[j].hex()))

            path = OUT_DIR / f"{name}.txt"
            path.write_text(
                "# 由 spike/sass-golden/gen_golden.py 生成；格式：<SASS 文本>\\t<16 字节 hex>\n"
                + "".join(f"{t}\t{h}\n" for t, h in rows),
                encoding="utf-8",
            )
            total += len(rows)
            for t, h in rows:
                print(f"{name:20s} {t:46s} {h}")
    print(f"\n共 {total} 条 → {OUT_DIR}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
