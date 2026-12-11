#pragma once

#include <string>
#include <vector>

#include "ctxas/check/diagnostic.hpp"
#include "ctxas/ptx/token.hpp"

namespace ctxas {

// 规则 R2：`.target` 与调用方期望的架构必须一致。
//
// 为什么在意：`-arch` 与产物 `.target` 不一致时，PTX 在更新/更旧的卡上「照样能跑」，
// 只是用不到目标级优化（hacc B1 就因此长期在不知情地用 sm_80 编，全绿且无人发现）。
// `want` 为空表示调用方没指定，只要求**存在** `.target`。
std::vector<Diagnostic> check_arch(const std::vector<Token>& tokens, const std::string& want);

}  // namespace ctxas
