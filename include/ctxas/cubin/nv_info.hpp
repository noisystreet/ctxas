// `.nv.info.<kernel>` 的生成（M-c 最后一块内容自产）。
//
// 条目格式（第八轮实验解出来的，见 `spike/m-c-minimal/README.md`）：
//   fmt `0x04` -> `{0x04, attr, size:u16}` + `size` 字节数据
//   fmt `0x03` -> `{0x03, attr, value:u16}`，**没有数据**
//
// empty kernel 的 64 字节由 8 条组成，每条都能对上（合计 8+8+12+4+16+4+4+8=64）。
//
// **`0x1c` 是可写的常量**：把它在 0 / 16 / 64 / 912 / 4096 之间随便改，
// load + launch + sync 全通过（实测 2 个样本 × 5 个值）。它大概记的是栈帧大小，
// driver 不校验；这里统一写 16（与 ptxas 给空 kernel 的值一致）。
//
// 反过来，`0x0a` / `0x19`（参数总大小）和 `0x17`（每参数条目）是**语义相关**的，
// 写错会让 driver 读到错的参数布局 —— 那是 715/999 的来源。
#pragma once

#include <cstdint>
#include <vector>

namespace ctxas::cubin {

// 一个 kernel 参数。只需知道大小；offset 由 `build_nv_info` 按声明顺序累加。
struct KernelParam {
    std::uint32_t size = 4;  // 4（u32/f32）或 8（u64/指针）
};

// 生成 `.nv.info.<kernel>` 的全部字节。
//
// 参数按**声明顺序**给；函数内部按各自大小对齐算 offset，然后按 ptxas 的惯例
// **倒序**写 `EIATTR_KPARAM_INFO` 条目（index 大的在前）。
std::vector<std::uint8_t> build_nv_info(const std::vector<KernelParam>& params);

// 参数总大小（按各自大小对齐累加）。`build_constant0` 需要这个值。
std::uint32_t param_total_size(const std::vector<KernelParam>& params);

// **模块级** `.nv.info`（不是 `.nv.info.<k>`）—— 函数级属性，p1 条 12 字节：
//   `04 <attr> <size=8:u16> <sym_idx:u32> <value:u32>`
// 实测（ptxas 13.4 / sm_89，含 callee 的样本）：
//   0x2f EIATTR_REGCOUNT        {sym(k), regcount}
//   0x11 EIATTR_FRAME_SIZE      {sym(callee), 0} × N，再 {sym(k), 0}
//   0x12 EIATTR_MIN_STACK_SIZE  {sym(k), 0}
// `regcount == 0` → 不写 REGCOUNT 那一条（driver 会看 sh_info 里的那份）。
std::vector<std::uint8_t> build_module_nv_info(std::uint32_t kernel_sym,
                                               const std::vector<std::uint32_t>& callee_syms,
                                               std::uint32_t regcount);

}  // namespace ctxas::cubin
