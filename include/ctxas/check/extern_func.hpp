#pragma once

#include <vector>

#include "ctxas/check/diagnostic.hpp"
#include "ctxas/ptx/token.hpp"

namespace ctxas {

// 规则 R1（AGENTS.md 验证纪律 ③ 的源头）：`.extern .func` 声明了、**被 call 调用**、
// 但文件里没有同名定义的函数 → 诊断。
//
// 为什么这条排第一：hacc 历史上最贵的一类假绿就是这个形状 —— intrinsic 名字/后缀写错，
// LLVM 不报错、PTX 里静默生成 `.extern .func` + `call.uni`，只有 ptxas 或真机才暴露
// （`vote.*`、`activemask`、`cp.async.commit_group` 都踩过）。
std::vector<Diagnostic> check_extern_funcs(const std::vector<Token>& tokens);

}  // namespace ctxas
