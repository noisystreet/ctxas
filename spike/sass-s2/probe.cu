// 探针：用内联 PTX 精确指定指令，方便做「只改一个操作数」的差分。
extern "C" __global__ void k(unsigned int* out) {
    unsigned int a;
    asm("mov.u32 %0, 1;" : "=r"(a));
    out[0] = a;
}
