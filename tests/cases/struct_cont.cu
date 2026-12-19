// struct 参数的 e2e 容器：`k(struct {x,y,z}, unsigned long long o)`。
//
// 与 `tests/cases/min_struct_param.ptx` 的
// `.param .align 4 .b8 k_param_0[12], .param .u64 k_param_1` 对齐。
//
// 用法：`CTXAS_E2E_CONTAINER=<本文件> python3 tests/scripts/u32_e2e.py ...`
// （默认容器是 `k(unsigned long long o, unsigned n)` —— 签名不同，不能混用）。
//
// 注意：struct 参数在 CUDA 里按值传 12 字节（3 个 unsigned），
// 与 PTX 的 `.param .align 4 .b8 [12]` 一致。
// nvcc 不允许匿名 struct 直接做参数 —— 先定义。
struct dim3v {
    unsigned x, y, z;
};

extern "C" __global__ void k(dim3v d, unsigned long long o)
{
    ((unsigned*)o)[0] = d.x + d.y + d.z;
}
