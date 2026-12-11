#!/usr/bin/env python3
"""spike 脚本的公共工具：读 cubin 的 .text、调 nvdisasm、改字节再判定。

这些函数在 `spike/` 下被复制了 8 次（`read_text` 4 份、`disasm` 8 份）。
新的 spike 请直接 import 这里，别再抄一遍：

    import sys, pathlib
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "lib"))
    from cubin_tool import load_text, disasm, patch_bytes

老 spike 里的副本**保持原样**——那些脚本是「当时怎么做的」的记录，
改了就说不清当时的做法了。

用法（命令行自测）：
    python3 cubin_tool.py <file.cubin>      # 打印 .text 的 16 字节切分 + 反汇编
"""
from __future__ import annotations

import struct
import subprocess
import sys
from pathlib import Path

ARCH = "sm_89"


# ---------------------------------------------------------------- ELF 解析

def _shdr_offsets(data: bytes) -> tuple[int, int, int, int]:
    """返回 (shoff, shentsize, shnum, shstrndx)。ELF64 小端。"""
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shent = struct.unpack_from("<H", data, 0x3A)[0]
    shnum = struct.unpack_from("<H", data, 0x3C)[0]
    shstr = struct.unpack_from("<H", data, 0x3E)[0]
    return shoff, shent, shnum, shstr


def find_text_section(cubin: Path | bytes) -> tuple[int, int]:
    """返回 `.text.*` 段的 (文件偏移, 长度)。

    找不到就抛 SystemExit —— 是脚本写错了，不是运行期错误。
    """
    data = cubin if isinstance(cubin, (bytes, bytearray)) else Path(cubin).read_bytes()
    shoff, shent, shnum, shstr = _shdr_offsets(data)
    str_off = struct.unpack_from("<Q", data, shoff + shstr * shent + 0x18)[0]
    for i in range(shnum):
        o = shoff + i * shent
        name_off = struct.unpack_from("<I", data, o)[0]
        end = data.index(b"\0", str_off + name_off)
        if data[str_off + name_off : end].decode().startswith(".text."):
            off, size = struct.unpack_from("<QQ", data, o + 0x18)
            return off, size
    raise SystemExit("找不到 .text.<k> 段")


def load_text(cubin: Path | bytes) -> bytes:
    """取 `.text.<k>` 的原始字节。"""
    if not isinstance(cubin, (bytes, bytearray)):
        cubin = Path(cubin).read_bytes()
    off, size = find_text_section(cubin)
    return bytes(cubin[off : off + size])


def split_insns(text: bytes) -> list[bytes]:
    """切成 16 字节一条。长度不是 16 的倍数说明不是 SASS，直接报错。"""
    if len(text) % 16 != 0:
        raise SystemExit(f".text 长度 {len(text)} 不是 16 的倍数")
    return [text[i : i + 16] for i in range(0, len(text), 16)]


# ---------------------------------------------------------------- nvdisasm

def disasm(path: Path | str) -> list[str]:
    """反汇编成「不带地址和分号」的文本行，与 split_insns 一一对应。"""
    out = subprocess.run(["nvdisasm", "-c", str(path)], capture_output=True, text=True)
    if out.returncode != 0:
        raise SystemExit(f"nvdisasm 失败：{out.stderr.strip()[:200]}")
    rows = []
    for line in out.stdout.splitlines():
        line = line.strip()
        if line.startswith("/*") and "*/" in line:
            body = line.split("*/", 1)[1].strip().rstrip(";").strip()
            if body:
                rows.append(body)
    return rows


def disasm_bytes(blob: bytes, workdir: Path) -> list[str]:
    """把整份 cubin 字节先落盘再反汇编 —— 改过字节的样本用这个。"""
    tmp = Path(workdir) / "_probe.cubin"
    tmp.write_bytes(blob)
    return disasm(tmp)


# ---------------------------------------------------------------- 改字节

def patch_bytes(blob: bytes, file_off: int, values: dict[int, int]) -> bytes:
    """在指定文件偏移处改字节。`values` = {相对偏移: 新值}。

    返回新 bytes，不改原对象 —— 方便一次生成多个变体。
    """
    d = bytearray(blob)
    for rel, v in values.items():
        d[file_off + rel] = v
    return bytes(d)


def probe_field(cubin: Path, insn_index: int, offsets: dict[int, list[int]],
                workdir: Path) -> dict[int, list[str]]:
    """在一条指令的若干字节位置上试探不同取值，返回 {取值: [反汇编行...]}。

    `offsets` = {相对该指令的字节偏移: [要试的取值列表]}。典型用法：

        probe_field(cubin, 1, {1: [0x21, 0x22, 0x25]}, workdir)

    对 S2R 就是把 word0 的 byte1 依次换成 0x21/0x22/0x25，看反汇编成
    SR_TID.X / SR_TID.Y / SR_CTAID.X —— 一次问完所有候选取值。
    """
    blob = Path(cubin).read_bytes()
    off, _ = find_text_section(blob)
    base = off + insn_index * 16
    baseline = disasm_bytes(blob, workdir)

    result: dict[int, list[str]] = {}
    for rel, candidates in offsets.items():
        for v in candidates:
            patched = patch_bytes(blob, base, {rel: v})
            rows = disasm_bytes(patched, workdir)
            result.setdefault(v, []).append(
                rows[insn_index] if insn_index < len(rows) else f"<越界，共 {len(rows)} 条>"
            )
    assert baseline, "baseline 反汇编为空"
    return result


# ---------------------------------------------------------------- 命令行自测

def _main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(__doc__)
        return 2
    cubin = Path(argv[1])
    text = load_text(cubin)
    insns = split_insns(text)
    rows = disasm(cubin)
    if len(insns) != len(rows):
        print(f"⚠️ 文本 {len(rows)} 条 vs 字节 {len(insns)} 条，不齐", file=sys.stderr)
    for i, (raw, txt) in enumerate(zip(insns, rows)):
        w = [int.from_bytes(raw[k * 4 : k * 4 + 4], "little") for k in range(4)]
        print(f"{i:3d}  {txt:40s} " + " ".join(f"{x:#010x}" for x in w))
    return 0


if __name__ == "__main__":
    raise SystemExit(_main(sys.argv))
