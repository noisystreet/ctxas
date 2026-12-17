#pragma once

#include <vector>

#include "ctxas/check/diagnostic.hpp"
#include "ctxas/ptx/token.hpp"

namespace ctxas {

// 规则 R6：地址空间不匹配。
//
// 只做**语法层能证明**的两条（口径同 KI-3 红线②：证不出来就放行）：
//   1. `cp.async.*` 的两个状态空间必须是 `.shared.global`（目的 shared、源 global）。
//      写反 / 写漏 → 驱动能 load 但拷错方向，是「能跑但算错」那一类。
//   2. 指令名里**明确写了**地址空间（`ld.shared.u32` / `st.global.f32` / `ld.global.nc.f32`），
//      而地址操作数是**模块级段声明里的符号**（`[__shared_A_$_0]`、`[g_cnt]`）时，
//      符号声明的段必须与指令的空间一致（`ld.shared … [g_cnt]` 可证明是错）。
//
// **不做**的：寄存器里的地址来自哪个空间（要数据流分析，证不出来 → 放行）。
std::vector<Diagnostic> check_address_spaces(const std::vector<Token>& tokens);

}  // namespace ctxas
