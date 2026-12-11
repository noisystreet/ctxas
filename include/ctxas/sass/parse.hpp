// SASS 文本 ↔ `Insn`。
//
// 存在的理由有两层：
//   1. 单测用它把 golden 表的「文本」还原成 `Insn`，再和「字节」对账（双档断言的一半）；
//   2. `ctxas emit-text` 用它把一段 SASS 文本编成 `.text` 字节，供 e2e 用 ——
//      在没有 PTX 前端之前，这是唯一能验证「我们的字节真的能跑」的办法。
//
// 只认 nvdisasm 的输出形态（`STG.E [R2.64+0x10], R5` 这种），不追求通用 SASS 语法。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ctxas/sass/instruction.hpp"

namespace ctxas::sass {

struct ParseResult {
    Insn insn;
    bool ok = false;
    // 非空表示「这是一条 BRA，目标是这个标签」—— 偏移要等所有指令位置定下来
    // 才能算，所以 parse_insn 只记名字，由 parse_text 两遍回填。
    std::string branch_target;
};

// 解析一行 SASS 文本。失败时 `ok = false`（不抛异常 —— 输入来自外部文件）。
ParseResult parse_insn(const std::string& text);

// 把整个文件内容按行解析；空行与 `#` 开头的注释跳过。
// 失败时返回 false，并在 `error` 里写「第几行、原文」。
bool parse_text(const std::string& text, std::vector<Insn>& out, std::string& error);

}  // namespace ctxas::sass
