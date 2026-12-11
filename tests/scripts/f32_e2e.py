#!/usr/bin/env python3
"""浮点二元运算 e2e：PTX → SASS → text → cubin → 真跑 GPU，校验数值。

这是 ctxas 让**自己产的 SASS** 在显卡上执行的用例（rebuild_smoke 换 text 但跑
的仍是 nvcc 的指令，不算）。

用法：f32_e2e.py <ctxas> <ptx> <期望值>
  例：f32_e2e.py ./build/ctxas tests/cases/min_add_f32.ptx 4.0

## 四个坑（都踩过）

1. **容器不能用空 kernel**。`void k(...){}` 里 ptxas 看不到 f32 参数的用途，
   不会为它们分配常量槽，`c[0x0][0x168]` 读到的是垃圾。
2. **不要传 `--params`**。它重算 `.nv.info` 的参数字节数，对本来正确的容器是
   破坏 —— 表现为「sync 成功但结果仍为 0」，很像编码错误。
3. **ctypes 要传设备指针的值**（`dptr.value`），不是变量的地址（`addressof`）。
   传错表现为 `sync -> 700`。排查时先跑一遍**未替换 text 的原生容器**做对照，
   能立刻分清是脚本问题还是 SASS 问题。
4. **`--text` 要求与容器 `.text` 同尺寸**，SASS 要补 NOP 到容器尺寸。
"""
import ctypes
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

SKIP = 77
ARCH = "sm_89"

# 容器：**必须真的用上三个参数**（见坑 1）。用 `a + b` 即可 —— 它的 .text 尺寸
# 与 `a * b` 相同（都是 8 条真指令），而内容反正会被 --text 整个替换掉。
CONTAINER_SRC = (
    'extern "C" __global__ void k(unsigned long long o, float a, float b) '
    "{ ((float*)o)[0] = a + b; }\n"
)
# 容器的 .text 条数（24 × 16 = 384 字节）。换容器时要跟着改。
TEXT_INSNS = 24

FLOAT_A = 1.5
FLOAT_B = 2.5


def run_cuda(cubin_path: Path, expect: float) -> str:
    """加载 cubin、启动 k(1.5, 2.5)、读回结果。返回 'ok' 或失败描述。"""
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
        if cu.cuMemAlloc_v2(ctypes.byref(dptr), 4) != 0:
            return "cuMemAlloc 失败"
        cu.cuMemsetD8_v2(dptr, 0, 4)

        # 坑 3：传设备指针的**值**。
        p0 = ctypes.c_uint64(dptr.value)
        p1 = ctypes.c_uint32(struct.unpack("<I", struct.pack("<f", FLOAT_A))[0])
        p2 = ctypes.c_uint32(struct.unpack("<I", struct.pack("<f", FLOAT_B))[0])
        params = (ctypes.c_void_p * 3)(
            ctypes.cast(ctypes.byref(p0), ctypes.c_void_p),
            ctypes.cast(ctypes.byref(p1), ctypes.c_void_p),
            ctypes.cast(ctypes.byref(p2), ctypes.c_void_p),
        )
        if cu.cuLaunchKernel(fn, 1, 1, 1, 1, 1, 1, 0, None, params, None) != 0:
            return "launch 失败"
        if cu.cuCtxSynchronize() != 0:
            return "sync 失败（非法地址/越界）"

        out = ctypes.c_uint32()
        cu.cuMemcpyDtoH_v2(ctypes.byref(out), ctypes.c_void_p(dptr.value), 4)
        value = struct.unpack("<f", struct.pack("<I", out.value))[0]
        if abs(value - expect) > 1e-6:
            return f"结果 {value}，期望 {expect}（位模式 {out.value:#010x}）"
        return "ok"
    finally:
        cu.cuCtxDestroy_v2(ctx)


def main() -> int:
    if len(sys.argv) < 4:
        print("用法: f32_e2e.py <ctxas> <ptx> <期望值>")
        return 2
    ctxas, ptx, expect = sys.argv[1], Path(sys.argv[2]), float(sys.argv[3])
    if shutil.which("nvcc") is None:
        print("SKIP: 没有 nvcc")
        return SKIP

    with tempfile.TemporaryDirectory(prefix="f32-e2e.") as tmp:
        work = Path(tmp)
        src = work / "c.cu"
        src.write_text(CONTAINER_SRC, encoding="utf-8")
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
        body = [ln for ln in lines if ln.strip() and not ln.startswith("IMAD.MOV.U32 R1,")]
        if len(body) > TEXT_INSNS:
            print(f"❌ 指令数 {len(body)} 超过容器的 {TEXT_INSNS} 条")
            return 1
        body += ["NOP"] * (TEXT_INSNS - len(body))
        sass.write_text("\n".join(body) + "\n", encoding="utf-8")

        text = work / "a.bin"
        r = subprocess.run([ctxas, "emit-text", str(sass), "-o", str(text)],
                           capture_output=True, text=True)
        if r.returncode != 0:
            print(f"❌ emit-text 失败: {r.stderr[:200]}")
            return 1

        # 坑 2：**不加 --params**。
        out = work / "out.cubin"
        r = subprocess.run([ctxas, "rebuild-cubin", str(base), "-o", str(out), "--text", str(text)],
                           capture_output=True, text=True)
        if r.returncode != 0:
            print(f"❌ rebuild-cubin 失败: {r.stderr[:200]}")
            return 1

        verdict = run_cuda(out, expect)
        if verdict.startswith("SKIP"):
            print(verdict)
            return SKIP
        if verdict != "ok":
            print(f"❌ {verdict}")
            return 1
        print(f"✅ {FLOAT_A} op {FLOAT_B} = {expect}（ctxas 产的 SASS，{TEXT_INSNS} 条指令）")
        return 0


if __name__ == "__main__":
    sys.exit(main())
