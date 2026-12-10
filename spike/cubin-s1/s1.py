#!/usr/bin/env python3
"""S1 探针：我们自己打包 cubin，驱动认不认？

计划里 S1 的判据是「手拼 ELF（.text + .nv.info + .nv.constant0）装 ret 的 kernel，
cuModuleLoadData 是否接受」。本脚本把这件事做成**段子集矩阵**，因为一次跑完能同时回答：

  A 全 14 段（只改布局）      → 我们能自己打包容器吗（布局/对齐/程序头）
  B 最小段集（8 段）          → M-c 到底要产哪些段
  C 最小段集但不要 PHDR 段    → 程序头是否必需
  D 最小段集但不要 symtab     → 符号表是否必需
  E 在 B 上把 kernel 改名 k→k2 → 我们是否理解「名字从哪来」

用法：python3 s1.py [empty.cubin]
前置：libcuda（驱动）+ 一台有卡的机器（无卡时脚本会报告 SKIP 而不是失败）。
"""
import ctypes
import struct
import sys

# ---------------------------------------------------------------- ELF 读写

EHDR_SIZE = 64
SHDR_SIZE = 64
PHDR_SIZE = 56
EM_CUDA = 190

SHT_NULL, SHT_PROGBITS, SHT_SYMTAB, SHT_STRTAB, SHT_NOTE = 0, 1, 2, 3, 7
SHF_ALLOC, SHF_EXECINSTR = 0x2, 0x4


class Section:
    """一个段：只保留重建 cubin 需要的字段。"""

    def __init__(self, name, sh_type, flags, data, link=0, info=0, align=1, entsize=0):
        self.name = name
        self.sh_type = sh_type
        self.flags = flags
        self.data = data
        self.link = link
        self.info = info
        self.align = align
        self.entsize = entsize


def parse_cubin(path):
    raw = open(path, "rb").read()
    e_phoff, e_shoff = struct.unpack_from("<QQ", raw, 0x20)
    e_flags = struct.unpack_from("<I", raw, 0x30)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", raw, 0x36)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", raw, 0x3A)

    def shdr(i):
        o = e_shoff + i * e_shentsize
        name, sh_type = struct.unpack_from("<II", raw, o)
        flags, _addr, off, size = struct.unpack_from("<QQQQ", raw, o + 8)
        link, info = struct.unpack_from("<II", raw, o + 0x28)
        align, entsize = struct.unpack_from("<QQ", raw, o + 0x30)
        return dict(name_off=name, type=sh_type, flags=flags, off=off, size=size,
                    link=link, info=info, align=align, entsize=entsize)

    hdrs = [shdr(i) for i in range(e_shnum)]
    str_off = hdrs[e_shstrndx]["off"]

    def sname(name_off):
        end = raw.index(b"\0", str_off + name_off)
        return raw[str_off + name_off:end].decode()

    secs = []
    for h in hdrs:
        secs.append(Section(
            name=sname(h["name_off"]) if h["type"] != SHT_NULL else "",
            sh_type=h["type"], flags=h["flags"],
            data=raw[h["off"]:h["off"] + h["size"]] if h["type"] != 8 else b"",
            link=h["link"], info=h["info"], align=h["align"] or 1, entsize=h["entsize"]))

    phdrs = []
    for i in range(e_phnum):
        o = e_phoff + i * e_phentsize
        p_type, p_flags = struct.unpack_from("<II", raw, o)
        p_off, _va, _pa, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", raw, o + 8)
        phdrs.append(dict(type=p_type, flags=p_flags, off=p_off, filesz=p_filesz,
                          memsz=p_memsz, align=p_align))
    return dict(raw=raw, e_flags=e_flags, secs=secs, phdrs=phdrs)


def align_up(v, a):
    return (v + a - 1) // a * a


def build_cubin(secs, e_flags, with_phdr_seg=True):
    """从段列表重新打包成 cubin。

    布局（照 nvcc 的产物）：数据区 → 段表 → 程序头。
    `.shstrtab` 按段名重建，因此段可以任意增删/改名；调用方负责修好
    link/info 等**段索引交叉引用**（本函数不做语义修正）。
    """
    # 1) 重建 .shstrtab，给每个段算 name_off
    names = b"\0"
    name_off = {}
    for s in secs:
        if not s.name:
            name_off[s.name] = 0
            continue
        name_off[s.name] = len(names)
        names += s.name.encode() + b"\0"
    for s in secs:
        if s.name == ".shstrtab":
            s.data = names

    # 2) 布局：先放 SHF_ALLOC 的段（保证 LOAD 段连续），再放其余
    offset = EHDR_SIZE
    for s in secs:
        if s is secs[0]:
            continue
        if s.flags & SHF_ALLOC:
            offset = align_up(offset, s.align)
            s.off = offset
            offset += len(s.data)
    load_start, load_end = None, None
    for s in secs:
        if s.flags & SHF_ALLOC:
            if load_start is None:
                load_start = s.off
            load_end = s.off + len(s.data)
    for s in secs:
        if s is secs[0] or (s.flags & SHF_ALLOC):
            continue
        offset = align_up(offset, s.align)
        s.off = offset
        offset += len(s.data)

    # 3) 段表
    shoff = align_up(offset, 8)
    offset = shoff + SHDR_SIZE * len(secs)

    # 4) 程序头（PHDR 描述自己 + LOAD 描述 alloc 区）
    phdrs = []
    if with_phdr_seg:
        phdrs.append(dict(type=6, flags=5, off=offset, filesz=PHDR_SIZE * 2, memsz=PHDR_SIZE * 2,
                          align=8))
        phdrs.append(dict(type=1, flags=5, off=load_start, filesz=load_end - load_start,
                          memsz=load_end - load_start, align=8))
    else:
        phdrs.append(dict(type=1, flags=5, off=load_start, filesz=load_end - load_start,
                          memsz=load_end - load_start, align=8))
    phoff = offset
    e_phnum = len(phdrs)
    total = phoff + PHDR_SIZE * e_phnum

    # 5) 写
    out = bytearray(total)
    ident = b"\x7fELF" + bytes([2, 1, 1, 0x41, 8]) + b"\0" * 7
    struct.pack_into("<16sHHIQQQIHHHHHH", out, 0, ident, 2, EM_CUDA, 1, 0, phoff, shoff,
                     e_flags, EHDR_SIZE, PHDR_SIZE, e_phnum, SHDR_SIZE, len(secs),
                     [i for i, s in enumerate(secs) if s.name == ".shstrtab"][0])
    for s in secs[1:]:
        out[s.off:s.off + len(s.data)] = s.data
    for i, s in enumerate(secs):
        o = shoff + i * SHDR_SIZE
        struct.pack_into("<IIQQQQIIQQ", out, o, name_off.get(s.name, 0), s.sh_type, s.flags, 0,
                         s.off if s.name else 0, len(s.data), s.link, s.info, s.align,
                         s.entsize)
    for i, p in enumerate(phdrs):
        o = phoff + i * PHDR_SIZE
        struct.pack_into("<IIQQQQQQ", out, o, p["type"], p["flags"], p["off"], 0, 0,
                         p["filesz"], p["memsz"], p["align"])
    return bytes(out)


# ---------------------------------------------------------------- 驱动侧

def driver_probe(path, fn_name):
    """加载 cubin → 取函数 → 启动一次。返回 (ok, 说明)。"""
    cu = ctypes.CDLL("libcuda.so.1")

    def chk(rc, what):
        if rc != 0:
            raise RuntimeError(f"{what} → CUresult={rc}（{ctypes.string_at(
                (ctypes.c_char * 256)(), 0)!r}）")

    if cu.cuInit(0) != 0:
        return None, "SKIP: cuInit 失败（无可用设备/驱动）"
    dev = ctypes.c_int()
    if cu.cuDeviceGet(ctypes.byref(dev), 0) != 0:
        return None, "SKIP: cuDeviceGet 失败"
    ctx = ctypes.c_void_p()
    if cu.cuCtxCreate_v2(ctypes.byref(ctx), 0, dev) != 0:
        return None, "SKIP: cuCtxCreate 失败"
    try:
        blob = open(path, "rb").read()
        buf = ctypes.create_string_buffer(blob, len(blob))
        mod = ctypes.c_void_p()
        rc = cu.cuModuleLoadData(ctypes.byref(mod), ctypes.byref(buf))
        if rc != 0:
            return False, f"cuModuleLoadData 拒绝（CUresult={rc}）"
        fn = ctypes.c_void_p()
        rc = cu.cuModuleGetFunction(ctypes.byref(fn), mod, fn_name.encode())
        if rc != 0:
            return False, f"cuModuleGetFunction('{fn_name}') 失败（CUresult={rc}）"
        rc = cu.cuLaunchKernel(fn, 1, 1, 1, 1, 1, 1, 0, None, None, None)
        if rc != 0:
            return False, f"cuLaunchKernel 失败（CUresult={rc}）"
        rc = cu.cuCtxSynchronize()
        if rc != 0:
            return False, f"cuCtxSynchronize 失败（CUresult={rc}）"
        return True, "loaded + launched + synced"
    finally:
        cu.cuCtxDestroy_v2(ctx)


# ---------------------------------------------------------------- 变体构造

def renumber(secs, order):
    """按 order（段名列表）挑段并按新顺序重编号，修好段索引交叉引用。

    交叉引用只有三类（本机 cubin 观测）：
      * sh_link → .symtab 或 .strtab 的**段索引**
      * sh_info → 目标段索引（.nv.info.<k> / .nv.constant0.<k> / .rel.*）
      * symtab 里 SECTION 符号的 st_shndx → 段索引
    """
    old_index = {s.name: i for i, s in enumerate(secs)}
    new = [secs[old_index[n]] for n in order]
    idx_of = {s.name: i for i, s in enumerate(new)}
    old2new = {old_index[s.name]: idx_of[s.name] for s in new}

    SYMTAB_LINKERS = {".nv.info", ".nv.callgraph"}
    for s in new:
        if s.name in SYMTAB_LINKERS:
            s.link = idx_of[".symtab"]
        elif s.name.startswith(".nv.info."):
            s.link = idx_of[".symtab"]
            s.info = idx_of[".text" + s.name[len(".nv.info"):]]
        elif s.name.startswith(".nv.constant0."):
            s.info = idx_of[".text" + s.name[len(".nv.constant0"):]]
        elif s.name.startswith(".rel."):
            s.link = idx_of[".symtab"]
            s.info = idx_of[s.name[len(".rel"):]]

    # 重建 symtab（保留符号顺序与名字，只重映射 st_shndx）
    sym = next(s for s in new if s.name == ".symtab")
    ents = [sym.data[i:i + 24] for i in range(0, len(sym.data), 24)]
    out = bytearray()
    first_global = 0
    for i, e in enumerate(ents):
        name, info, other, shndx, value, size = struct.unpack("<IBBHQQ", e)
        if shndx in old2new:
            shndx = old2new[shndx]
        if (info >> 4) != 0 and first_global == 0:  # STB_GLOBAL 起点
            first_global = i
        out += struct.pack("<IBBHQQ", name, info, other, shndx, value, size)
    sym.data = bytes(out)
    sym.link = idx_of[".strtab"]
    sym.info = first_global
    return new


def rename_kernel(secs, old, new):
    """把 kernel 名从 old 改成 new：改段名、改 .strtab 里的符号名。"""
    def swap(name):
        return name.replace(old, new) if name.endswith("." + old) else name

    for s in secs:
        s.name = swap(s.name)
    strtab = next(s for s in secs if s.name == ".strtab")
    if old.encode() + b"\0" in strtab.data:
        strtab.data = strtab.data.replace(old.encode() + b"\0", new.encode() + b"\0")
    return secs


MINIMAL = [".text.k", ".nv.info", ".nv.info.k", ".nv.constant0.k"]

# 「看起来和加载无关」的段：调试信息、note、调用图、reloc 动作。
# 实验目的：把它们的内容清零（**保留段表项**）后驱动还认不认 —— 这决定 M-c 的产物清单。
DISPOSABLE = [".debug_frame", ".rel.debug_frame", ".note.nv.tkinfo", ".note.nv.cuinfo",
              ".nv.callgraph", ".nv.rel.action"]


def clone(secs):
    return [Section(s.name, s.sh_type, s.flags, s.data, s.link, s.info, s.align, s.entsize)
            for s in secs]


def zero_out(secs, names):
    """把指定段的内容清空（段表项保留，sh_size 变 0）。"""
    for s in secs:
        if s.name in names:
            s.data = b""
    return secs


def patch_bytes(secs, name, old, new):
    """在指定段里做**等长**字节替换（用于试探驱动是否校验这些字符串）。"""
    assert len(old) == len(new), "只能等长替换"
    for s in secs:
        if s.name == name:
            s.data = s.data.replace(old, new)
    return secs

def main():
    src = sys.argv[1] if len(sys.argv) > 1 else "empty.cubin"
    cub = parse_cubin(src)
    secs = cub["secs"]
    e_flags = cub["e_flags"]

    def all_names(xs):
        return [s.name for s in xs]

    cases = []

    # A：全部段，只换布局 —— 判据是「我们自己打的包驱动收不收」
    cases.append(("A 全 14 段（仅重排版）", lambda x: x, True, "k"))

    # F1：内容上只留「kernel 必需」的四段，其余段表项保留但内容置空
    cases.append(("F1 置空 debug/note/callgraph/rel 六段",
                  lambda x: zero_out(x, DISPOSABLE), True, "k"))

    # F2：F1 再把 .nv.constant0.k 也清空（kernel 无参数，理论不需要它）
    cases.append(("F2 F1 + 置空 .nv.constant0",
                  lambda x: zero_out(x, DISPOSABLE + [".nv.constant0.k"]), True, "k"))

    # H：反例 —— 清空 .nv.info.k（kernel 属性：寄存器数、参数、shared 大小）
    cases.append(("H 反例：置空 .nv.info.k",
                  lambda x: zero_out(x, [".nv.info.k"]), True, "k"))

    # E：改名 k → k2（全段），验证「名字从哪来」
    cases.append(("E 全段 + 改名 k2",
                  lambda x: rename_kernel(x, "k", "k2"), True, "k2"))

    # B：反例 —— 真的把段从段表里删掉（保留 7 段）
    drop = [".debug_frame", ".rel.debug_frame", ".note.nv.tkinfo", ".note.nv.cuinfo",
            ".nv.callgraph", ".nv.rel.action"]
    cases.append(("B 反例：真删 6 段（重编号）",
                  lambda x: [s for s in x if s.name not in drop], True, "k"))

    # 二分：F1 失败而 H 成功，说明这六段里有必需的。逐个置空定位。
    for one in DISPOSABLE:
        cases.append((f"G 只置空 {one}", lambda x, n=one: zero_out(x, [n]), True, "k"))

    # 收敛：把「已证明可空」的四段一起置空，得到最小必需内容集
    hollow = [".debug_frame", ".rel.debug_frame", ".nv.callgraph", ".nv.info.k"]
    cases.append(("F1' 只留必需段（置空可空四段）",
                  lambda x: zero_out(x, hollow), True, "k"))
    cases.append(("F3 F1' + 置空 .nv.constant0",
                  lambda x: zero_out(x, hollow + [".nv.constant0.k"]), True, "k"))
    cases.append(("F4 F1' + 置空 .nv.info（全局）",
                  lambda x: zero_out(x, hollow + [".nv.info"]), True, "k"))
    cases.append(("F5 F1' + 置空 .symtab 内容",
                  lambda x: zero_out(x, hollow + [".symtab"]), True, "k"))

    # I：把 tkinfo 里的工具名 ptxas 改成 ctxas（等长），看驱动是否校验它
    cases.append(("I tkinfo 工具名 ptxas→ctxas",
                  lambda x: patch_bytes(x, ".note.nv.tkinfo", b"ptxas", b"ctxas"), True, "k"))

    print(f"源：{src}（{len(secs)} 段，{len(cub['raw'])} 字节）")
    print(f"{'变体':40s} {'大小':>7s}  驱动结果")
    print("-" * 104)
    for title, mutate, with_phdr, fn in cases:
        work = mutate(clone(secs))
        try:
            order = all_names(work)
            built = renumber(work, order)
            blob = build_cubin(built, e_flags, with_phdr_seg=with_phdr)
        except Exception as exc:  # noqa: BLE001 - 探针脚本，异常本身就是结果
            print(f"{title:40s} {'-':>7s}  构造失败: {exc}")
            continue
        out = f"s1_{title[0].lower()}.cubin"
        open(out, "wb").write(blob)
        ok, msg = driver_probe(out, fn)
        verdict = "✅ " + msg if ok else ("⏭  " + msg if ok is None else "❌ " + msg)
        print(f"{title:40s} {len(blob):>7d}  {verdict}")

if __name__ == "__main__":
    main()
