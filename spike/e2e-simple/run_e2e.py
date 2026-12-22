#!/usr/bin/env python3
"""e2e：把 **ctxas 自己编出来的 .text** 塞进真实 cubin 容器，跑驱动看数值对不对。

这是 M-a 的验收线，比 golden 字节比对强一档：
golden 只证明「字节与 ptxas 一致」，这里证明「这些字节真的能跑」。

做法与边界（都要讲清楚）：
  * 容器（ELF 头 / 段表 / `.nv.info` / `.note.nv.*` / `.symtab` …）**借用 ptxas** 产的 —— 那是 M-c 的活；
  * `.text` 的每个字节由 `ctxas emit-text` 生成（含我们固定的 word3 = 0x000fc000）；
  * 我们编的序列**必须与容器 .text 同尺寸**（用 NOP 补齐），这样只需覆盖、不必重排版 ——
    这一限制是刻意的：先把「指令编码对不对」验清楚，再去做「容器布局」，别把两件事混在一起。

用法：python3 run_e2e.py [--ctxas PATH]   （需要 nvcc + 一张有卡的机器）
"""
from __future__ import annotations

import argparse
import os
import re
import ctypes
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ARCH = "sm_89"
EXPECTED = 42  # 默认（min_store42）；--expect 可覆盖

# 容器：一个「有 out 指针参数」的空 kernel —— 参数槽位与我们要生成的代码对齐
# （`out` 在 c[0x0][0x160]，这是 driver 的 kernel 参数 ABI，S1/word3 的样本里已出现）。
# 容器的**参数列表必须与目标 kernel 完全一致**，两个方向都会出事：
#   * 参数区太小 → `.nv.info` 只声明那么多，driver 只拷那么多字节进 c[0x0][0x160..]，
#     我们读 x/y（0x168/0x16c）拿到 0，**不报错、只是数值错**；
#   * 参数区太大 → `cuLaunchKernel` 传的参数个数对不上，直接 CUresult=1。
# 所以按 PTX 里 `.param` 的个数生成容器源码（第 0 个视为 out 指针，其余 u32）。
def container_src(extra_params: int) -> str:
    parts = ["unsigned int* out"] + [f"unsigned int a{i + 1}" for i in range(extra_params)]
    return 'extern "C" __global__ void k(' + ", ".join(parts) + ') { }' + chr(10)


# PTX 参数类型 → C 类型。**尺寸必须精确**：容器参数区的大小由这里决定，
# 差一个字节就是「driver 少拷几个字节、内核读到 0、不报错只算错」。
PTX_TO_C = {
    ".u64": "unsigned long long",
    ".s64": "long long",
    ".f64": "double",
    ".b64": "unsigned long long",
    ".u32": "unsigned int",
    ".s32": "int",
    ".f32": "float",
    ".b32": "unsigned int",
    ".u16": "unsigned short",
    ".s16": "short",
    ".b16": "unsigned short",
    ".u8": "unsigned char",
    ".s8": "signed char",
    ".b8": "unsigned char",
}


def ptx_params(path: str) -> list[tuple[str, str]]:
    """按声明顺序取出 PTX 的 `.param <type> <name>`。

    只认「`.param` + 类型 + 名字」这一种形态。遇到没见过的类型直接抛错 ——
    宁可停下，也不要猜一个尺寸把参数区排错。
    """
    text = Path(path).read_text(encoding="utf-8")
    # **只看 `.entry` 的参数组**：device call 的 PTX 里还有 `.func` 的形参和 callseq 的
    # `.param .b32 param0` / `retval0` —— 全算进来参数区就多出一截，`cuLaunchKernel` 直接
    # CUresult=1（参数个数对不上）。
    e = text.find(".entry")
    if e >= 0:
        paren = re.search(r"[(]", text[e:])
        if paren:
            start = e + paren.end()
            depth, end = 1, start
            while end < len(text) and depth:
                depth += 1 if text[end] == "(" else (-1 if text[end] == ")" else 0)
                end += 1
            text = text[start:end]
    out = []
    for m in re.finditer(r"(?<![\w.])[.]param\s+([.]\w+)\s+([%\w][\w$]*)", text):
        ty, name = m.group(1), m.group(2)
        if ty not in PTX_TO_C:
            raise SystemExit(f"未支持的 PTX 参数类型 {ty}（{name}）—— 请先补映射，别猜尺寸")
        out.append((ty, name))
    return out


def ptx_param_size(params: list[tuple[str, str]]) -> int:
    """按 SB 序累加参数总大小，每个参数按自身尺寸对齐（与实测 0x160/0x168/0x16c 一致）。"""
    total = 0
    for ty, _ in params:
        size = 8 if ty.endswith("64") else (2 if ty.endswith("16") else (1 if ty.endswith("8") else 4))
        total = (total + size - 1) // size * size
        total += size
    return total


def container_src_from_ptx(params: list[tuple[str, str]]) -> str:
    """按 PTX 的参数类型生成容器源码，让两边尺寸天然一致。"""
    parts = [f"{PTX_TO_C[ty]} p{i}" for i, (ty, _) in enumerate(params)]
    return 'extern "C" __global__ void k(' + ", ".join(parts) + ') { }' + chr(10)


def count_ptx_params(path: str) -> int:
    """数 PTX 里 `.param` 声明的个数（用来定容器签名）。

    两个坑：
      * `ld.param.u64` 里也含 `.param` 三个字 —— 不能用子串匹配；
      * 一行里可以有多个声明：`.entry k(.param .u64 p0, .param .u32 p1)` ——
        不能用「以 .param 开头的行数」。
    所以用「前面不是标识符字符、也不是点」的正则去数。
    """
    text = Path(path).read_text(encoding="utf-8")
    return len(re.findall(r"(?<![\w.])[.]param\b", text))


def find_text_section(cubin: Path) -> tuple[int, int]:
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
            return off, size
    raise SystemExit("找不到 .text.<k> 段")


def build_container(work: Path, min_insn: int) -> tuple[Path, int, int]:
    """产模板容器；`min_insn > 0` 时用一条**运行时**算术链把它撑到 ≥ `min_insn` 条指令。

    为什么用链而不是常量：链的起点是参数 `o`，nvcc 折不掉（常量就被折成一条了）。
    每次加倍 K 重试，直到足够大 —— 步数是对数级的。
    """
    k = 0
    while True:
        body = ""
        if k:
            # 链必须**不可折叠**：`x = x*3+1` 反复写会被 LLVM 合成一次乘加（实测 k 再大也
            # 只有 24 条）→ 加一步 `x ^= x >> 5` 破坏仿射结构。
            chain = "".join("  x = (x * 3u + 1u) ^ (x >> 5);" + chr(10) for _ in range(k))
            body = ("  unsigned int x = (unsigned int)o;" + chr(10) + chain +
                    "  if (x == 0xdeadbeefu) *(unsigned int*)o = x;" + chr(10))
        src = work / "container.cu"
        src.write_text('extern "C" __global__ void k(unsigned long long o) {' + chr(10) + body + "}" + chr(10),
                       encoding="utf-8")
        cubin = work / "container.cubin"
        subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(cubin)],
                       check=True, capture_output=True)
        off, size = find_text_section(cubin)
        if size // 16 >= min_insn or k > 4096:
            return cubin, off, size
        k = max(k * 2, 8)


def callee_labels(lines: list[str]) -> list[tuple[int, str]]:
    """`--labels` 的 `# label $Lf_<名> @0x<off>` → [(off, 名字)]（`$Lf_entry` 不算 —— 那是 kernel）。

    名字去掉 `$Lf_` 前缀，`--funcs=` 时再加 `$k$`（ptxas 的 callee 符号长这样）。
    """
    out = []
    for ln in lines:
        m = re.match(r"# label (\S+) @0x([0-9a-fA-F]+)$", ln.strip())
        if m and m.group(1).startswith("$Lf_") and m.group(1) != "$Lf_entry":
            out.append((int(m.group(2), 16), m.group(1)[len("$Lf_") :]))
    return out


def max_reg(sass_lines: list[str]) -> int:
    """SASS 文本里用到的最大寄存器号（R<n>）—— `--regcount` 要 ≥ 它 + 1。

    容器（nvcc 的空 kernel）只声明 8 个；我们的 `.text` 用到 R19 时 driver 按声明分配 →
    `CUDA_ERROR_ILLEGAL_INSTRUCTION`（715，真机实测 `hacc_call_forward` 必炸）。所以
    `rebuild-cubin` 要给 `--regcount`，别让声明小于实际；而且**要向上取整到 8 的倍数**
    （硬件的分配粒度：实测 20 → 715、24 → 通）。
    """
    seen = [int(m.group(1)) for ln in sass_lines for m in re.finditer(r"\bR(\d+)\b", ln)]
    return max(seen) if seen else 0


def run_cubin(path: Path, extra_args=None, expected: int = EXPECTED,
              grid=(1, 1, 1), block=(1, 1, 1)) -> str:
    cu = ctypes.CDLL("libcuda.so.1")
    if cu.cuInit(0) != 0:
        return "SKIP: cuInit 失败（无设备/驱动）"
    dev = ctypes.c_int()
    if cu.cuDeviceGet(ctypes.byref(dev), 0) != 0:
        return "SKIP: cuDeviceGet 失败"
    ctx = ctypes.c_void_p()
    if cu.cuCtxCreate_v2(ctypes.byref(ctx), 0, dev) != 0:
        return "SKIP: cuCtxCreate 失败"
    try:
        blob = path.read_bytes()
        buf = ctypes.create_string_buffer(blob, len(blob))
        mod = ctypes.c_void_p()
        rc = cu.cuModuleLoadData(ctypes.byref(mod), ctypes.byref(buf))
        if rc != 0:
            return f"❌ load 拒绝（CUresult={rc}）"
        fn = ctypes.c_void_p()
        rc = cu.cuModuleGetFunction(ctypes.byref(fn), mod, b"k")
        if rc != 0:
            return f"❌ GetFunction 失败（CUresult={rc}）"
        dptr = ctypes.c_uint64()
        if cu.cuMemAlloc_v2(ctypes.byref(dptr), 4) != 0:
            return "❌ cuMemAlloc 失败"
        cu.cuMemsetD8_v2(dptr, 0, 4)
        # kernel 参数按 ABI 顺序摆；第 0 个是 out 指针（u64），其余是 --args 给的 u32。
        #
        # 用 addressof 而不是 cast(byref(...))：后者拿的是临时对象的地址，
        # 对象一回收就成悬垂指针 —— 实测表现为「参数全是 0」，且不报错。
        keep = [ctypes.c_uint64(dptr.value)]
        keep += [ctypes.c_uint32(v) for v in (extra_args or [])]
        addrs = [ctypes.addressof(obj) for obj in keep]
        params = (ctypes.c_void_p * len(addrs))(*addrs)
        if os.environ.get("E2E_DEBUG"):
            print(f"  [dbg] keep={[o.value for o in keep]} addrs={[hex(a) for a in addrs]}",
                  file=sys.stderr)
        rc = cu.cuLaunchKernel(fn, grid[0], grid[1], grid[2], block[0], block[1], block[2],
                               0, None, params, None)
        if rc != 0:
            return f"❌ launch 失败（CUresult={rc}）"
        rc = cu.cuCtxSynchronize()
        if rc != 0:
            return f"❌ sync 失败（CUresult={rc}）"
        got = ctypes.c_uint32()
        cu.cuMemcpyDtoH_v2(ctypes.byref(got), dptr, 4)
        if got.value == expected:
            return f"✅ 数值正确（{got.value}）"
        return f"❌ 数值错：期望 {expected}，实得 {got.value}"
    finally:
        cu.cuCtxDestroy_v2(ctx)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--ctxas", default=str(Path(__file__).resolve().parents[2] / "build" / "ctxas"))
    ap.add_argument("--ptx", help="走 PTX 前端：ctxas lower 出 SASS，再 emit-text（M2 完整闭环）")
    ap.add_argument("--args", nargs="*", type=int, default=[],
                    help="kernel 参数里 out 之后的 u32（按 ABI 顺序）")
    ap.add_argument("--expect", type=int, default=EXPECTED, help="期望写回 out[0] 的值")
    ap.add_argument("--min-insn", type=int, default=0,
                    help="容器 .text 至少要有多少条指令（不够就用算术链撑大；device call 的 callee 要地方）")
    ap.add_argument("--grid", nargs=3, type=int, default=[1, 1, 1], help="grid 维度")
    ap.add_argument("--block", nargs=3, type=int, default=[1, 1, 1], help="block 维度")
    args = ap.parse_args()

    with tempfile.TemporaryDirectory(prefix="e2e.") as tmp:
        work = Path(tmp)

        # 1) 产容器：**固定模板**（一个 u64 参数的空 kernel）。
        #
        # 参数区不再靠「按 PTX 类型生成 .cu 源码」去凑 —— 那样有两个问题：
        #   * 尺寸对不上时 driver 静默少拷（数值错、不报错）；
        #   * 得维护一张 PTX 类型 → C 类型的映射表。
        # 现在改成「模板随便、参数区由 ctxas 自己重建」：
        # `.nv.info` / `.nv.constant0` 都用 `build_nv_info` / `build_constant0` 生成
        # （这两个生成器已与 ptxas 逐字节对齐）。
        params = ptx_params(args.ptx) if args.ptx else [(".u64", "p0")]
        param_sizes = [8 if ty.endswith("64") else (2 if ty.endswith("16") else
                       (1 if ty.endswith("8") else 4)) for ty, _ in params]
        expect_size = ptx_param_size(params)
        if os.environ.get("E2E_DEBUG"):
            print(f"  [dbg] params={params} param_sizes={param_sizes} expect_size={expect_size}",
                  file=sys.stderr)
        cubin, off, size = build_container(work, args.min_insn)
        n_insn = size // 16
        print(f"模板 .text: {size} 字节 = {n_insn} 条指令")

        # 2) 得到 SASS 序列：要么走 PTX 前端，要么用脚本里手写的那份
        if args.ptx:
            sass_out = work / "from_ptx.sass"
            r = subprocess.run([args.ctxas, "lower", args.ptx, "--labels", "-o", str(sass_out)],
                               capture_output=True, text=True)
            print("ctxas lower:", (r.stdout + r.stderr).strip())
            if r.returncode != 0:
                return 1
            raw = sass_out.read_text(encoding="utf-8").splitlines()
            body = [ln for ln in raw if ln.strip() and not ln.lstrip().startswith("#")]
            # `# label $Lf_<callee> @0x<off>` → 容器里的 FUNC 符号（`--funcs=`，名字 `$k$<callee>`）
            callees = sorted(callee_labels(raw))
            print(f"（来自 PTX 前端，{len(body)} 条；callee 标签 {len(callees)} 个）")
        else:
            print("❌ 只支持 --ptx 模式（早期手写 SASS 的路径已废弃：现在 PTX 前端能直接产出）")
            return 1

        if len(body) > n_insn:
            print(f"❌ 我们的序列 {len(body)} 条 > 容器 {n_insn} 条，需换更大的容器")
            return 1
        spec = work / "ours.sass"
        lines = body + ["NOP"] * (n_insn - len(body))
        spec.write_text("# 由 run_e2e.py 生成\n" + "\n".join(lines) + "\n", encoding="utf-8")

        # 3) 用 ctxas 编成 .text
        text_bin = work / "ours.text"
        r = subprocess.run([args.ctxas, "emit-text", str(spec), "-o", str(text_bin)],
                           capture_output=True, text=True)
        print("ctxas emit-text:", (r.stdout + r.stderr).strip())
        if r.returncode != 0:
            return 1
        ours = text_bin.read_bytes()
        if len(ours) != size:
            print(f"❌ 尺寸不符：ours {len(ours)} vs 容器 {size}")
            return 1

        # 4) 用 ctxas 自己组装：替换 `.text` + 重建参数区（一步完成）。
        #
        # 不再「手工覆盖字节」——那样参数区仍是模板的 8 字节。
        # `--params` 会把 `.nv.info` / `.nv.constant0` 一起按目标参数表重写，
        # 两者由同一套对齐规则生成（`param_total_size`），不会各算一遍。
        out_cubin = work / "ours.cubin"
        param_arg = ",".join(str(v) for v in param_sizes)
        # `--regcount`：声明的寄存器数要 ≥ 实际用的（见 max_reg 的注释）—— 不然真机 715。
        # **8 的倍数、且严格大于 max+1**：实测（max=15 → rc=16 → 715、rc=24 → 通；
        # max=19 → rc=20 → 715、rc=24 → 通）—— 等于 max+1 也不行，得再抬一个 8 的块。
        regcount = ((max_reg(body) + 1) // 8 + 1) * 8
        cmd = [args.ctxas, "rebuild-cubin", str(cubin), "-o", str(out_cubin),
               "--text", str(text_bin), f"--params={param_arg}", f"--regcount={regcount}"]
        if callees:
            # callee 的 FUNC 符号（`--funcs=` 要先 `--self-symtab`：符号表要重建才写得上）
            specs = []
            for k, (off, name) in enumerate(callees):
                nxt = callees[k + 1][0] if k + 1 < len(callees) else 0
                size = (nxt - off) if nxt else 0  # 最后一个 → 到段尾
                specs.append(f"$k${name}:0x{off:x}:0x{size:x}")
            cmd += ["--self-symtab", "--funcs=" + ",".join(specs)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            print("❌ rebuild-cubin 失败：", (r.stdout + r.stderr).strip())
            return 1
        print(f"已用 ctxas 组装：{len(ours)} 字节 .text + 参数区 [{param_arg}]")

        # 4b) 探针回读：组装后的参数区必须等于 PTX 算出来的大小。
        #     这一步是旁路的 —— `--params` 是「我们说它该多大」，探针是「文件里真是多大」。
        probe = subprocess.run([args.ctxas, "patch-cubin", str(out_cubin)],
                               capture_output=True, text=True)
        found = re.search(r"size=(\d+)", probe.stdout)
        if probe.returncode != 0 or not found:
            print("❌ patch-cubin 探针失败：", (probe.stdout + probe.stderr).strip())
            return 1
        got_size = int(found.group(1))
        if got_size != expect_size:
            print(f"❌ 参数区不一致：组装后 {got_size} 字节，PTX 需要 {expect_size}")
            return 1
        print(f"参数区回读: {got_size} == PTX {expect_size} 字节 ✓")

        # 5) 跑
        verdict = run_cubin(out_cubin, args.args, args.expect,
                            grid=tuple(args.grid), block=tuple(args.block))
        print("驱动:", verdict)
        return 0 if verdict.startswith("✅") or verdict.startswith("SKIP") else 1


if __name__ == "__main__":
    raise SystemExit(main())
