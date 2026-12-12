#pragma once

#include <vector>

#include "ctxas/check/diagnostic.hpp"
#include "ctxas/ptx/token.hpp"

namespace ctxas {

// 规则 R5：指令的架构门槛。某条指令要求的最低 `.target sm_NN` 高于文件声明的 `.target`
// 时报错 —— 与 `ptxas` 的判定一致（`Feature 'X' requires .target sm_YY or higher`）。
//
// 表来自 [`../spike/feature-gates/`](../spike/feature-gates/)，ptxas 13.4 当 oracle 实测，
// 快照 `gates.txt`。**这是 ptxas 的汇编门槛，不是硬件语义门槛**：
// `bar.red.*` 与 `atom.global.inc.u32` 在 ptxas 层没有门槛（sm_20 就接受），
// 但低 arch 上它们会被展开成 CAS 重试循环 —— 本规则不管性能，只管「能不能汇编」。
std::vector<Diagnostic> check_arch_gates(const std::vector<Token>& tokens);

}  // namespace ctxas
