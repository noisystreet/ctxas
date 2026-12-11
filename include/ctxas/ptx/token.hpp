#pragma once

#include <string>
#include <vector>

#include "ctxas/ptx/source.hpp"

namespace ctxas {

// 一个 PTX token + 它所在的行（1-based）。
//
// **为什么要有 token 流**：PTX 的关键信息经常跨行 —— 真实产物里
//   `.visible .func  (.param .b32 func_retval0) forward_use`  ← 名字在行尾，参数组在下一行
//   `\tcall.uni (retval0), `                                   ← 目标名在下一行
// 按行做正则会在这些形态上直接失效（本项目 hacc 侧的教训：形态断言要按 token 而非行文本）。
struct Token {
    std::string text;
    int line = 0;
};

// 去 `//` 行注释后切 token：
//   * 空白分隔；`,` `(` `)` `;` `{` `}` `[` `]` 各自成 token；
//   * `"..."` 字符串字面量整体成一个 token（PTX 里用于 `.file`/`.section` 名字）。
std::vector<Token> tokenize(const std::vector<SourceLine>& lines);

// 若 tokens[i] 是 `(`，跳到配对的 `)` **之后**；否则原样返回 i。
// 用途：跳过 `.func (.param ...) name` 的返回参数组、`call.uni (retval) tgt` 的返回值组。
std::size_t skip_paren_group(const std::vector<Token>& tokens, std::size_t i);

// 是不是一个可用作符号名的 token（字母/_/$ 开头）。
bool is_identifier(const std::string& text);

}  // namespace ctxas
