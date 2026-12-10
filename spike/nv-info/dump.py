#!/usr/bin/env python3
"""解析 `.nv.info` 的条目格式：把「参数大小」和「REG 计数」找出来。

为什么先做这个：e2e 一直借 ptxas 的容器，踩过的三个坑里有两个就记在 `.nv.info` 里 ——
参数区太小/太大（`KPARAM` 系列）、REG 计数不足（`MAXREG`）。不读懂它，M-c 就只能"照抄模板"。

`.nv.info` 的条目是「4 字节头 + 数据」的序列：
    u16 format   —— 数据宽度（0x01=1B? 0x02=2B, 0x03=4B, 0x04=8B …）
    u16 attribute —— EIATTR_* 枚举
    data[format]

用法：python3 dump.py
"""
from __future__ import annotations

import struct
import subprocess
import tempfile
from pathlib import Path

ARCH = "sm_89"

# 常见的几种 kernel：空壳 / 用满寄存器 / 两个参数
CASES = {
    "empty": 'extern "C" __global__ void k(unsigned int* o) { }\n',
    "params3": 'extern "C" __global__ void k(unsigned int* o, unsigned int a, unsigned int b) { o[0] = a + b; }\n',
    "heavy": '''extern "C" __global__ void k(unsigned int* o, unsigned int a, unsigned int b) {
    unsigned t0=a+b, t1=a^b, t2=t0*t1, t3=t2+a, t4=t3^b, t5=t4*t0, t6=t5^t1, t7=t6+t2;
    o[0]=t7;
}
''',
}

# format 字段的实际含义（社区已知的 nv 规范）：值是「数据宽度 - 1」，
# 0x01 → 1 字节…但实测里常见 0x02/0x03/0x04，先按「0x03 = 4 字节」验证。
FORMAT_SIZES = {0x01: 1, 0x02: 2, 0x03: 4, 0x04: 8}

# 已交叉验证的属性编号（见 README）。语义来自本地文档
# /home/gzz/deepbooks/deep_dive_into_cuda/source/chapter_01_compilation/03_fatbinary.rst，
# 字节位置靠 `-maxrregcount` 之类的「只差一项」样本 diff 出来。
ATTR_NAMES = {
    0x0A: "EIATTR_PARAM_CBANK",
    0x17: "EIATTR_KPARAM_INFO",
    0x1B: "EIATTR_MAXREG_COUNT",
    0x1C: "EIATTR_CBANK_PARAM_SIZE",
}


def find_sections(cubin: Path) -> dict[str, bytes]:
    data = cubin.read_bytes()
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shent = struct.unpack_from("<H", data, 0x3A)[0]
    shnum = struct.unpack_from("<H", data, 0x3C)[0]
    shstr = struct.unpack_from("<H", data, 0x3E)[0]
    str_off = struct.unpack_from("<Q", data, shoff + shstr * shent + 0x18)[0]

    def name(offset: int) -> str:
        n = struct.unpack_from("<I", data, offset)[0]
        end = data.index(b"\0", str_off + n)
        return data[str_off + n : end].decode()

    out: dict[str, bytes] = {}
    for i in range(shnum):
        o = shoff + i * shent
        off, size = struct.unpack_from("<QQ", data, o + 0x18)
        out[name(o)] = data[off : off + size]
    return out


def parse_entries(blob: bytes) -> list[tuple[int, int, bytes]]:
    """按「u16 format + u16 attr + data」切条目。切不动就报错 —— 别猜。"""
    entries = []
    pos = 0
    while pos + 4 <= len(blob):
        fmt, attr = struct.unpack_from("<HH", blob, pos)
        size = FORMAT_SIZES.get(fmt)
        if size is None:
            entries.append((fmt, attr, b"<?>"))  # 未知宽度
            break
        start = pos + 4
        if start + size > len(blob):
            entries.append((fmt, attr, blob[start:]))
            break
        entries.append((fmt, attr, blob[start : start + size]))
        pos = start + size
    return entries


def res_usage(cubin: Path) -> str:
    out = subprocess.run(["cuobjdump", "-res-usage", str(cubin)], capture_output=True, text=True)
    for line in out.stdout.splitlines():
        if "REG:" in line:
            return line.strip()
    return "(n/a)"


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="nvinfo.") as tmp:
        work = Path(tmp)
        for name, src in CASES.items():
            cu = work / f"{name}.cu"
            cu.write_text(src, encoding="utf-8")
            cubin = work / f"{name}.cubin"
            subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(cu), "-o", str(cubin)],
                           check=True, capture_output=True)
            secs = find_sections(cubin)

            print(f"\n{'=' * 74}\n[{name}]  {res_usage(cubin)}")
            for sec_name, blob in secs.items():
                if not sec_name.startswith(".nv.info"):
                    continue
                print(f"  {sec_name}: {len(blob)} 字节")
                for fmt, attr, data in parse_entries(blob):
                    hexdata = " ".join(f"{b:02x}" for b in data)
                    name = ATTR_NAMES.get(attr, "?")
                    print(f"    fmt=0x{fmt:02x} attr=0x{attr:04x} {name:24s} data=[{hexdata}]")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
