// kernel 参数的**字节偏移**——单一实现。
//
// 为什么要有它：这个算法以前有两份，**规则还不一样**：
//   * `codegen/lower.cpp` 的 `collect_params`：起 0x160，只在写了 `.align N` 的对齐
//     （默认 `align = 1` = 不对齐）—— 用来算 `ld.param` 的 `c[0x0][0x160+off]`；
//   * `cubin/nv_info.cpp` 的 `param_offsets`：起 0，按**参数自身大小**对齐 ——
//     用来写 `EIATTR_KPARAM_INFO`。
// 于是 `(.u32, .u64)` 这种次序上两边给出不同答案：lower 把 u64 放 0x164，
// 而 ptxas 放 **0x168**（实测，见下）—— 属于**静默错值**那一类。
// 仓里已经有这样的产物：`hacc/build/tests/e2e_byte_perm_funnel.ptx`
// （`.u64, .u64, .u32, .u64, …`）。
//
// 实测规则（ptxas -arch=sm_80，逐条见 spike/param-layout/README.md）：
//   * 起点 0x160（这里只算**相对偏移**，从 0 起）；
//   * 每个参数按**自己的对齐**落位：
//       - 显式 `.align N` 优先：`.param .align 16 .b8 s[12]` 在 u32 之后 → 0x170；
//       - 标量按自身大小：`.u64` 在 `.u32` 之后 → 0x168（**不是** 0x164）；
//       - `.b8[N]` 数组默认只到 **4** 对齐（`.b8[3/5/8/12/16]` 在 u32 之后都是 0x164），
//         除非写了 `.align`。
#pragma once

#include <cstdint>
#include <vector>

namespace ctxas::ptx {

// 一个参数槽位。`align == 0` 表示「调用方没给显式对齐」→ 用默认（= size，见上）。
struct ParamSlot {
    std::uint32_t size = 0;   // 字节数（0 按 4 处理 —— 与 cubin 侧的老口径一致）
    std::uint32_t align = 0;  // 0 = 默认（= size）
};

// 每个参数的**段内**偏移（第一个恒 0）。与 `param_offsets(p)[i] + kParamBase`
// 就是 `c[0x0][...]` 里的那个偏移。
std::vector<std::uint32_t> param_offsets(const std::vector<ParamSlot>& params);

// 参数区总大小（最后一个参数的末尾，不含尾部对齐）。
std::uint32_t param_total_size(const std::vector<ParamSlot>& params);

}  // namespace ctxas::ptx
