// ptxas 可行性探针用 kernel（与 docs/plan.md §2.3 的对照数据对应）。
//
// 选它的理由：一个「真实能跑」的最小 kernel —— 线程索引、边界判断、两次向量化外的
// 标量 load、一次 mad。它能暴露 ptxas 真正在做的事：S2R / IMAD.WIDE 地址计算 /
// ISETP + @P EXIT 谓词 / LDG.E / FFMA / STG，以及常量 bank（c[0x0][0x160] 这种参数偏移）。
extern "C" __global__ void k(float* a, float* b, float* c, int n) {
    int i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < n) {
        c[i] = a[i] * b[i] + a[i];
    }
}
