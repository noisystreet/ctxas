#!/usr/bin/env python3
"""u32 循环 e2e：PTX → SASS → text → cubin → 真跑 GPU，校验数值。

与 `f32_e2e.py` 同一套路（同一批坑），只换容器与实参类型：这个容器是
`k(unsigned long long o, unsigned n)`，与 `tests/cases/min_loop.ptx` 的
`.param .u64 k_param_0, .param .u32 k_param_1` 对齐（0x160 / 0x168）。

用法：u32_e2e.py <ctxas> <ptx> <n> <期望值> [o_offset]
  例：u32_e2e.py ./build/ctxas tests/cases/min_loop.ptx 10 45
      u32_e2e.py ./build/ctxas tests/cases/min_add64.ptx 4294967292 42 4
`o_offset` 是可选的：第 1 个参数（`o`）传出去的是「缓冲区首址 + o_offset」。
64 位加法那条用它（`o = buf+4`，加 -4 落回 `buf`）—— 见 min_add64.ptx。

**为什么要有它**：`min_loop.ptx` 是寄存器分配那条「循环回边回收仍活着的 vreg」的复现用例 ——
只做形态断言（寄存器号不相撞）不够，得让它在显卡上**算出 45**（修之前是 0）。
"""
import ctypes
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

SKIP = 77
ARCH = "sm_89"

CONTAINER_SRC = (
    'extern "C" __global__ void k(unsigned long long o, unsigned n) '
    "{ ((unsigned*)o)[0] = n; }\n"
)

# 自定义容器（2026-12-19）：`CTXAS_E2E_CONTAINER=<file.cu>` 时用那个文件当容器。
# 为什么需要：struct 参数（`.param .align 4 .b8 name[12]`）的签名与默认容器不同
# （默认是 `k(unsigned long long o, unsigned n)`）。容器变了，**实参也得变** ——
# 所以自定义容器时只跑「launch + sync」，数值断言交给用例自己（或跳过）。
def container_src() -> tuple[str, bool]:
    """返回 (源码, 是否自定义)。"""
    import os
    path = os.environ.get("CTXAS_E2E_CONTAINER", "")
    if path:
        return Path(path).read_text(encoding="utf-8"), True
    return CONTAINER_SRC, False


def text_insns(cubin: bytes) -> int:
    """容器 `.text.k` 的条数（16 字节一条）。**不写死**：换容器时不用记着改数字。"""
    shoff = struct.unpack_from("<Q", cubin, 0x28)[0]
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", cubin, 0x3A)

    def section(i: int):
        return struct.unpack_from("<IIQQQQIIQQ", cubin, shoff + i * shentsize)

    strtab_off = section(shstrndx)[4]
    for i in range(shnum):
        sec = section(i)
        start = strtab_off + sec[0]
        name = cubin[start : cubin.index(b"\0", start)].decode()
        if name == ".text.k":
            return sec[5] // 16
    return 0


def run_cuda(cubin_path: Path, n: int, expect: int, o_offset: int = 0,
             block_x: int = 1, block_y: int = 1) -> str:
    """加载 cubin、启动 k(devptr + o_offset, n)、读回 buf[0]。返回 'ok' 或失败描述。"""
    cu = ctypes.CDLL("libcuda.so.1")
    cu.cuInit(0)
    dev = ctypes.c_int()
    if cu.cuDeviceGet(ctypes.byref(dev), 0) != 0:
        return "SKIP: 没有可用 GPU"
    ctx = ctypes.c_void_p()
    if cu.cuCtxCreate_v2(ctypes.byref(ctx), 0, dev) != 0:
        return "SKIP: 建不出 context"
    try:
        mod = ctypes.c_void_p()
        if cu.cuModuleLoadData(ctypes.byref(mod), cubin_path.read_bytes()) != 0:
            return "load 拒绝"
        fn = ctypes.c_void_p()
        if cu.cuModuleGetFunction(ctypes.byref(fn), mod, b"k") != 0:
            return "GetFunction 失败"

        dptr = ctypes.c_uint64()
        # 16 字节：`o_offset` 会让 `o` 指到缓冲区中间（min_add64 用 buf+4）。
        if cu.cuMemAlloc_v2(ctypes.byref(dptr), 16) != 0:
            return "cuMemAlloc 失败"
        cu.cuMemsetD8_v2(dptr, 0, 16)

        # 坑：传设备指针的**值**（不是 addressof）。
        p0 = ctypes.c_uint64(dptr.value + o_offset)
        p1 = ctypes.c_uint32(n)
        # struct 参数模式（2026-12-19）：`CTXAS_E2E_STRUCT=1` 时实参换成
        # `(dim3v{1,2,3}, o)` —— 与 `tests/cases/struct_cont.cu` 的
        # `k(dim3v d, unsigned long long o)` 对齐。
        # 为什么：struct 参数的容器签名与默认容器不同，实参布局也得跟着换。
        # ⚠️ struct 参数**打包成 12 字节连续内存**（驱动 API 的 kernelParams
        #    是「每个参数一个指针」—— struct 是 1 个参数，不是 3 个）。
        struct_mode = os.environ.get("CTXAS_E2E_STRUCT", "") == "1"
        if struct_mode:
            sd = (ctypes.c_uint32 * 3)(1, 2, 3)  # dim3v{1,2,3} —— 12 字节连续
            so = ctypes.c_uint64(dptr.value + o_offset)
            params = (ctypes.c_void_p * 2)(
                ctypes.cast(ctypes.byref(sd), ctypes.c_void_p),
                ctypes.cast(ctypes.byref(so), ctypes.c_void_p),
            )
        else:
            params = (ctypes.c_void_p * 2)(
                ctypes.cast(ctypes.byref(p0), ctypes.c_void_p),
                ctypes.cast(ctypes.byref(p1), ctypes.c_void_p),
            )
        if cu.cuLaunchKernel(fn, 1, 1, 1, block_x, block_y, 1, 0, None, params, None) != 0:
            return "launch 失败"
        if cu.cuCtxSynchronize() != 0:
            return "sync 失败（非法地址/越界）"

        out = ctypes.c_uint32()
        cu.cuMemcpyDtoH_v2(ctypes.byref(out), ctypes.c_void_p(dptr.value), 4)
        if out.value != expect:
            return f"结果 {out.value}，期望 {expect}"
        return "ok"
    finally:
        cu.cuCtxDestroy_v2(ctx)


def main() -> int:
    if len(sys.argv) < 5:
        print("用法: u32_e2e.py <ctxas> <ptx> <n> <期望值> [o_offset] [block_x] [block_y]")
        return 2
    ctxas, ptx, n, expect = sys.argv[1], Path(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
    o_offset = int(sys.argv[5]) if len(sys.argv) > 5 else 0
    # 第 6/7 个可选参数：blockDim.x / blockDim.y（默认 1）。读 `%ntid.*` 的用例要用它们 ——
    # 1×1 启动下 `%ntid.x` 恒等于 1，分不出「读对了」还是「读了个 1」。
    # （实测补充：`%ntid.y` 的偏移写错 0x8→0x4 时**真机仍读对** —— c[0x0][0x4] 与
    #  c[0x0][0x8] 都随 block_y 变，所以那个错 e2e 抓不到，只能靠形态断言。）
    block_x = int(sys.argv[6]) if len(sys.argv) > 6 else 1
    block_y = int(sys.argv[7]) if len(sys.argv) > 7 else 1
    if shutil.which("nvcc") is None:
        print("SKIP: 没有 nvcc")
        return SKIP

    with tempfile.TemporaryDirectory(prefix="u32-e2e.") as tmp:
        work = Path(tmp)
        src = work / "c.cu"
        csrc, custom = container_src()
        src.write_text(csrc, encoding="utf-8")
        base = work / "base.cubin"
        try:
            subprocess.run(["nvcc", "-cubin", f"-arch={ARCH}", str(src), "-o", str(base)],
                           check=True, capture_output=True)
        except subprocess.CalledProcessError as exc:
            print(f"SKIP: nvcc 失败\n{exc.stderr.decode()[:200]}")
            return SKIP

        sass = work / "a.sass"
        r = subprocess.run([ctxas, "lower", str(ptx), "-o", str(sass)],
                           capture_output=True, text=True)
        if r.returncode != 0:
            print(f"❌ lower 失败: {r.stderr[:200]}")
            return 1

        lines = sass.read_text(encoding="utf-8").splitlines()
        # 去掉 stack pointer 那条：容器里用不到它，留着会挤掉尺寸。
        # ⚠️ 例外：**用 local 的用例**（`%SPL`/`st.local`）**必须留着** —— 那条正是
        # `R1 = c[0x0][0x28]`（stack pointer），删了 `IADD3 R1, R1, -size` 就打到野地址
        # （实测：删掉后报「sync 失败（非法地址/越界）」）。
        keep_prologue = os.environ.get("CTXAS_E2E_KEEP_PROLOGUE", "") == "1"
        body = [
            ln
            for ln in lines
            if ln.strip()
            and (keep_prologue or not ln.startswith("IMAD.MOV.U32 R1,"))
        ]
        room = text_insns(base.read_bytes())
        if len(body) > room:
            print(f"❌ 指令数 {len(body)} 超过容器的 {room} 条")
            return 1
        body += ["NOP"] * (room - len(body))
        sass.write_text("\n".join(body) + "\n", encoding="utf-8")

        text = work / "a.bin"
        r = subprocess.run([ctxas, "emit-text", str(sass), "-o", str(text)],
                           capture_output=True, text=True)
        if r.returncode != 0:
            print(f"❌ emit-text 失败: {r.stderr[:200]}")
            return 1

        # 坑：**不加 --params**（它会重算 .nv.info，把本来正确的容器改坏）。
        out = work / "out.cubin"
        # `CTXAS_E2E_GLOBALS=g_counter:4:4:100` → 给 cubin 建全局变量区（`c[0x4]`）。
        # 为什么走环境变量：位置参数已经排满了（o_offset/block_x/block_y），
        # 与 `CTXAS_E2E_CONTAINER` 同一套约定。
        extra = []
        globals_spec = os.environ.get("CTXAS_E2E_GLOBALS", "")
        if globals_spec:
            extra.append(f"--globals={globals_spec}")
        consts_spec = os.environ.get("CTXAS_E2E_CONSTS", "")
        if consts_spec:
            extra.append(f"--consts={consts_spec}")
        r = subprocess.run([ctxas, "rebuild-cubin", str(base), "-o", str(out), "--text", str(text),
                            *extra],
                           capture_output=True, text=True)
        if r.returncode != 0:
            print(f"❌ rebuild-cubin 失败: {r.stderr[:200]}")
            return 1

        verdict = run_cuda(out, n, expect, o_offset, block_x, block_y)
        if verdict.startswith("SKIP"):
            print(verdict)
            return SKIP
        if verdict != "ok":
            print(f"❌ {verdict}")
            return 1
        print(f"✅ 循环 n={n} → {expect}（ctxas 产的 SASS，{room} 条指令的容器）")
        return 0


if __name__ == "__main__":
    sys.exit(main())
