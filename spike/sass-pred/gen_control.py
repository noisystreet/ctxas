#!/usr/bin/env python3
"""生成控制流的 golden 字节表：ISETP 各比较码 + 条件 BRA。

两个来源：
  1. ptxas 真实产物 —— 但只有 GE/GT/NE（它做 De Morgan，见 README 第二轮）
  2. **改字节 + nvdisasm 判定** —— 补出 LT/LE/EQ

第 2 种虽然字节是我们自己动过的，但「这 16 字节解码成哪条指令」由 nvdisasm 说了算，
而 golden 要冻结的正是这个映射，所以它和 ptxas 产物是同一个口径。

用法：python3 gen_control.py（需要 nvcc + nvdisasm），产物写到 ../../tests/golden/sass/
"""
from __future__ import annotations

import struct
import subprocess
import tempfile
from pathlib import Path

ARCH = "sm_89"
OUT_DIR = Path(__file__).resolve().parents[2] / "tests" / "golden" / "sass"

TEMPLATE = """\
extern "C" __global__ void k(unsigned int* out, unsigned int x, unsigned int y) {{
    unsigned int a = x * 3u + threadIdx.x;
    unsigned int b = y ^ (threadIdx.x + 0x55u);
    unsigned int r = 0;
    asm("{{ .reg .pred p; setp.{rel}.u32 p, %1, %2; @p bra D%=; add.u32 %0, %0, 7; D%=: }}"
        : "+r"(r) : "r"(a), "r"(b));
    out[0] = r;
}}
"""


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


def write_table(name: str, rows: list[tuple[str, bytes]], note: str) -> None:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    path = OUT_DIR / f"{name}.txt"
    with path.open("w", encoding="utf-8") as f:
        f.write(f"# {note}\n")
        f.write("# 格式：<SASS 文本>\\t<16 字节 hex>\n")
        for text, raw in rows:
            f.write(f"{text}\\t{raw.hex()}\n")
    print(f"{path.name}: {len(rows)} 行")


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="ctrl.") as tmp:
        work = Path(tmp)
        # 1) ptxas 产物：拿 ISETP.GE 与条件 BRA 的真实字节
        src = work / "k.cu"
        src.write_text(TEMPLATE.format(rel="lt"), encoding="utf-8")
        cubin = work / "k.cubin"
        subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(cubin)],
                       check=True, capture_output=True)
        text = read_text(cubin)
        insns = [text[i : i + 16] for i in range(0, len(text), 16)]
        texts = disasm(cubin)
        assert len(insns) == len(texts), f"文本 {len(texts)} vs 字节 {len(insns)}"

        isetp_idx = next(i for i, t in enumerate(texts) if t.startswith("ISETP"))
        bra_idx = next(i for i, t in enumerate(texts) if "BRA" in t)

        # ISETP.GE 是 ptxas 给的（setp.lt 被取反成 GE）
        ge_text, ge_raw = texts[isetp_idx], bytearray(insns[isetp_idx])
        write_table("isetp_ge", [(ge_text, bytes(ge_raw))],
                    "由 spike/sass-pred/gen_control.py 生成（ptxas 真实产物）")

        # 条件 BRA
        write_table("bra_cond", [(texts[bra_idx], insns[bra_idx])],
                    "由 spike/sass-pred/gen_control.py 生成（ptxas 真实产物）")

        # 2) 改字节造 LT / LE / EQ，让 nvdisasm 判定
        for code, tag in [(0x10, "lt"), (0x20, "eq"), (0x30, "le"), (0x40, "gt"), (0x50, "ne")]:
            patched = bytearray(text)
            patched[isetp_idx * 16 + 9] = code  # w2 的 byte1，比较码在 bit4..6
            out_cubin = work / f"p_{tag}.cubin"
            # 把改过的 .text 写回去：直接按 ELF 偏移覆盖
            data = bytearray(cubin.read_bytes())
            shoff = struct.unpack_from("<Q", data, 0x28)[0]
            shent = struct.unpack_from("<H", data, 0x3A)[0]
            shnum = struct.unpack_from("<H", data, 0x3C)[0]
            shstr = struct.unpack_from("<H", data, 0x3E)[0]
            str_off = struct.unpack_from("<Q", data, shoff + shstr * shent + 0x18)[0]
            off = None
            for i in range(shnum):
                o = shoff + i * shent
                name_off = struct.unpack_from("<I", data, o)[0]
                end = data.index(b"\0", str_off + name_off)
                if data[str_off + name_off : end].decode().startswith(".text."):
                    off = struct.unpack_from("<Q", data, o + 0x18)[0]
                    break
            assert off is not None
            data[off : off + len(patched)] = patched
            out_cubin.write_bytes(data)

            new_texts = disasm(out_cubin)
            row = new_texts[isetp_idx]
            assert row.startswith(f"ISETP.{tag.upper()}"), f"改 {code:#x} 后是 {row}"
            write_table(f"isetp_{tag}", [(row, insns[isetp_idx][:8] + patched[isetp_idx * 16 + 8 : isetp_idx * 16 + 16])],
                        "由 spike/sass-pred/gen_control.py 生成（改字节后 nvdisasm 判定）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
