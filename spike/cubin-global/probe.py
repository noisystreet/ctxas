#!/usr/bin/env python3
"""cubin 全局变量区（`c[0x4]`）探查：段表 / 符号表 / `.nv.info` / 重定位 的差集。

**为什么要有它**：`lower` 里「全局符号做地址」（`mov.u64 %rd, g_cnt`、`ld.global.u32 %r, [g_cnt]`）
卡在**容器层** —— ctxas 的 cubin 生成器只建 `.nv.constant0.<k>`，没有 c[0x4] 那套东西
（TODO ⑥）。这个脚本用 ptxas 造几个只差一项的样本，把「要有哪些段、符号表怎么记、
`.nv.info` 哪几条会变」量出来。

用法：
    python3 probe.py            # 跑全部变体，输出到 stdout（快照见 probe-output.txt）
    python3 probe.py --cubin X  # 只 dump 一个已有 cubin（例如 hacc 的真实产物）

⚠️ 需要 `ptxas` / `nvdisasm`（只在探针里用，ctxas 本体不依赖）。
"""
from __future__ import annotations

import argparse
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ARCH = "sm_80"

# ---------------------------------------------------------------- PTX 变体
# 每个变体只改一处，方便「差一个字节就是它」的归因。

HEAD = """.version 7.0
.target sm_80
.address_size 64

"""

KERNEL_BODY = """	.reg .b32 	%r<3>;
	.reg .b64 	%rd<4>;

	ld.param.u64 	%rd2, [k_param_0];
	cvta.to.global.u64 	%rd1, %rd2;
	mov.u64 	%rd3, {sym};
	ld.global.u32 	%r1, [%rd3];
	st.global.u32 	[%rd3], %r1;
	st.global.u32 	[%rd1], %r1;
	ret;
}
"""

ENTRY = """.visible .entry k(
	.param .u64 k_param_0
)
{
"""

VARIANTS: dict[str, str] = {
    # 基线：没有全局变量（对照）。
    "noglobal": HEAD + ENTRY
    + """	.reg .b32 	%r<3>;
	.reg .b64 	%rd<4>;

	ld.param.u64 	%rd2, [k_param_0];
	cvta.to.global.u64 	%rd1, %rd2;
	mov.u32 	%r1, 0;
	st.global.u32 	[%rd1], %r1;
	ret;
}
""",
    # 一个 u32 全局（带初值 100）。
    "g1_u32": HEAD + ".visible .global .align 4 .u32 g_counter = 100;\n\n" + ENTRY
    + KERNEL_BODY.replace("{sym}", "g_counter"),
    # 两个全局（u32 + u64）—— 看 .nv.constant4 是不是每个符号 8 字节。
    "g2_u32_u64": HEAD
    + ".visible .global .align 4 .u32 g_a = 7;\n.visible .global .align 8 .u64 g_b = 9;\n\n"
    + ENTRY
    + KERNEL_BODY.replace("{sym}", "g_a")
    + "\n",
    # 不带初值 → 看是不是换成 `.nv.global`（NOBITS）。
    "g_uninit": HEAD + ".visible .global .align 8 .u64 g_buf;\n\n" + ENTRY
    + KERNEL_BODY.replace("{sym}", "g_buf"),
    # `.const`（只读常量 bank）—— `ld.const.f32 [c_scale]` 那一类。
    "const_f32": HEAD + ".visible .const .align 4 .f32 c_scale;\n\n" + ENTRY
    + """	.reg .b32 	%r<3>;
	.reg .b64 	%rd<4>;
	.reg .f32 	%f<3>;

	ld.param.u64 	%rd1, [k_param_0];
	ld.const.f32 	%f1, [c_scale];
	ld.global.f32 	%f2, [%rd1];
	add.f32 	%f1, %f1, %f2;
	st.global.f32 	[%rd1], %f1;
	ret;
}
""",
}

# ---------------------------------------------------------------- ELF 读
SHT = {0: "NULL", 1: "PROGBITS", 2: "SYMTAB", 3: "STRTAB", 7: "NOTE", 9: "REL"}
STT = {0: "NOTYPE", 1: "OBJECT", 2: "FUNC", 3: "SECTION", 4: "FILE"}
STB = {0: "LOCAL", 1: "GLOBAL", 2: "WEAK"}


def sht(t: int) -> str:
    return SHT.get(t, hex(t))


def sections(b: bytes) -> list[dict]:
    e_shoff, = struct.unpack_from("<Q", b, 0x28)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", b, 0x3A)
    out = []
    for i in range(e_shnum):
        o = e_shoff + i * e_shentsize
        f = struct.unpack_from("<IIQQQQIIQQ", b, o)
        out.append(dict(i=i, name_off=f[0], type=f[1], flags=f[2], addr=f[3], off=f[4],
                        size=f[5], link=f[6], info=f[7], align=f[8], entsize=f[9]))
    shs = b[out[e_shstrndx]["off"]:out[e_shstrndx]["off"] + out[e_shstrndx]["size"]]
    for s in out:
        end = shs.find(b"\0", s["name_off"])
        s["name"] = shs[s["name_off"]:end].decode()
    return out


def dump(tag: str, path: Path) -> None:
    b = path.read_bytes()
    ss = sections(b)
    by_name = {s["name"]: s for s in ss}
    print(f"===== {tag}（{len(b)} 字节，{len(ss)} 段）")
    print("-- 段表")
    for s in ss:
        print(f"  [{s['i']:2d}] {s['name']:20s} {sht(s['type']):9s} flags=0x{s['flags']:x}"
              f" off=0x{s['off']:x} size={s['size']:5d} link={s['link']} info={s['info']}"
              f" align={s['align']} entsize={s['entsize']}")
    print("-- 符号表（st_info 拆成 type/bind）")
    sym = by_name.get(".symtab")
    if sym:
        strs = b[by_name[".strtab"]["off"]:by_name[".strtab"]["off"] + by_name[".strtab"]["size"]]
        print(f"  sh_info={sym['info']}（第一个非 LOCAL 的下标）  {sym['size'] // 24} 项")
        for k in range(sym["size"] // 24):
            nm, info, other, shndx, value, size = struct.unpack_from("<IBBHQQ", b, sym["off"] + k * 24)
            name = strs[nm:strs.find(b"\0", nm)].decode() or "(空)"
            print(f"  [{k:2d}] {name:20s} {STT.get(info & 0xf, '?'):7s} {STB.get(info >> 4, '?'):6s}"
                  f" shndx={shndx:3d} value=0x{value:x} size={size}")
    print("-- .nv.info / .nv.info.<k>（逐属性）")
    for name in sorted(by_name):
        if name != ".nv.info" and not name.startswith(".nv.info."):
            continue
        s = by_name[name]
        d = b[s["off"]:s["off"] + s["size"]]
        print(f"  {name}（{s['size']} 字节）: {d.hex(' ')}")
        for off, attr, fmt, payload in parse_attrs(d):
            print(f"    +{off:3d} fmt=0x{fmt:02x} attr=0x{attr:02x} payload={payload.hex(' ')}")
    print("-- 全局/常量相关段的内容")
    for name in (".nv.constant4", ".rel.nv.constant4", ".nv.global.init", ".nv.global",
                 ".nv.constant3", ".rel.nv.constant3", ".rel.nv.constant0.k"):
        s = by_name.get(name)
        if s and s["size"]:
            d = b[s["off"]:s["off"] + s["size"]]
            print(f"  {name}（{s['size']}）: {d.hex(' ')}")
            if name.startswith(".rel."):
                for e in rel_entries(d, s["entsize"] or 16):
                    print(f"     rel: offset=0x{e[0]:x} sym={e[1]} type={e[2]}")
    print()


def parse_attrs(d: bytes) -> list[tuple[int, int, int, bytes]]:
    """`.nv.info` 的属性条目：`{fmt, attr, ...}`，fmt=0x03 内联 u16，fmt=0x04 带 size 的 blob。

    只有这两种格式在本探针里出现（fmt 0x01/0x02 等别的形态按 0 长度放行并标注）。
    """
    out = []
    i = 0
    while i + 4 <= len(d):
        fmt, attr = d[i], d[i + 1]
        size = struct.unpack_from("<H", d, i + 2)[0]
        if fmt == 0x03:
            out.append((i, attr, fmt, d[i + 2:i + 4]))
            i += 4
        elif fmt == 0x04:
            out.append((i, attr, fmt, d[i + 4:i + 4 + size]))
            i += 4 + size
        else:
            out.append((i, attr, fmt, d[i + 2:i + 2 + size]))
            i += 2 + size
            if size == 0 and fmt in (0x01, 0x02):
                i = min(i + 2, len(d))
    return out


def rel_entries(d: bytes, entsize: int) -> list[tuple[int, int, int]]:
    out = []
    step = 16 if entsize in (0, 16) else entsize
    for k in range(0, len(d) - step + 1, step):
        off, = struct.unpack_from("<Q", d, k)
        info, = struct.unpack_from("<Q", d, k + 8)
        out.append((off, info >> 32, info & 0xFFFFFFFF))
    return out


def run(ptx: str, out: Path) -> Path:
    src = out.with_suffix(".ptx")
    src.write_text(ptx)
    r = subprocess.run(["ptxas", f"-arch={ARCH}", str(src), "-o", str(out)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        print(f"ptxas 失败：{src.name}\n{r.stderr}", file=sys.stderr)
        raise SystemExit(1)
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--cubin", default=None, help="只 dump 这个 cubin，不跑变体")
    ap.add_argument("--outdir", default=None,
                    help="把每个变体的 .ptx / .cubin 留在这个目录（默认用临时目录，跑完即删）")
    args = ap.parse_args()
    if args.cubin:
        dump(Path(args.cubin).name, Path(args.cubin))
        return 0
    if args.outdir:
        outdir = Path(args.outdir)
        outdir.mkdir(parents=True, exist_ok=True)
        for tag, ptx in VARIANTS.items():
            dump(tag, run(ptx, outdir / f"{tag}.cubin"))
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        for tag, ptx in VARIANTS.items():
            dump(tag, run(ptx, Path(tmp) / f"{tag}.cubin"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
