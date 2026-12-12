#pragma once

#include <cstddef>
#include <vector>

#include "ctxas/ptx/token.hpp"

namespace ctxas {

// token 流里**指令名所在的位置**（不含伪指令、标签、操作数）。
//
// 为什么需要它：PTX 里「长得像指令」的 token 很多 ——
//   * 伪指令与声明：`.reg .b32 %r<4>;` 里的 `%r<4>`
//   * 标签：`$L__BB0_1:`
//   * 跨行实参：`call.uni (retval0),` 折行后的 `forward_use,` / `param0`
//   * 向量操作数：`{%f1, %f2}` 里的寄存器
//   * 同一行的第二条指令：`trap; exit;`
// 按行正则或「行首取第一个 token」在这些形态上都会错（R3 的第一版就错了三次）。
//
// 状态机判据：语句边界是 `;` 与**块位置**的花括号（向量操作数里的花括号不是）；
// 谓词前缀与标签不结束语句，剥掉后继续看。
std::vector<std::size_t> instruction_positions(const std::vector<Token>& tokens);

}  // namespace ctxas
