// local 空间的 e2e 容器：`k(unsigned long long o, unsigned n)` —— 与默认容器
// **同签名**，但 kernel 里有 local 用法（`volatile` + 动态索引逼 nvcc 走 local），
// 所以 cubin 的 `.nv.info` 会带 local size（16 字节）与栈指针（c[0x0][0x28]）。
//
// 与 `tests/cases/min_local.ptx` 的
//   `.local .align 4 .b8 __local_depot0[16]` + `mov.u64 %SPL, __local_depot0`
// 对齐：ptxas 给 16 字节的 local 段发 `IADD3 R1, R1, -0x10, RZ`（栈帧分配）。
//
// 用法：`CTXAS_E2E_CONTAINER=<本文件> python3 tests/scripts/u32_e2e.py ...`
// （实参与默认容器相同：`o` + `n`）。
extern "C" __global__ void k(unsigned long long o, unsigned n)
{
    volatile unsigned buf[4];
    buf[n & 3] = n;
    ((unsigned*)o)[0] = buf[n & 3];
}
