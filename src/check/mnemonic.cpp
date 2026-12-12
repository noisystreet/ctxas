#include "ctxas/check/mnemonic.hpp"

#include <array>
#include <string>
#include <string_view>

#include "ctxas/ptx/statement.hpp"

namespace ctxas {
namespace {

// 40 个基础助记符，来自 `spike/instruction-set/mnemonics.txt`（hacc 98 个真实产物统计）。
// **不要凭记忆往里加**：加之前先有真实产物，否则就是在替 hacc 想象它会产出什么。
constexpr std::array<std::string_view, 40> kMnemonics = {
    "abs",  "activemask", "add",  "and",  "atom", "bar",  "bra",  "brev", "call",   "clz",
    "cp",   "cvt",        "cvta", "exit", "fma",  "ld",   "mad",  "max",  "membar", "mov",
    "mul",  "neg",        "not",  "or",   "popc", "prmt", "ret",  "selp", "setp",   "shf",
    "shfl", "shl",        "shr",  "sqrt", "st",   "sub",  "trap", "vote", "wmma",   "xor",
};

bool in_table(std::string_view base) {
    for (std::string_view known : kMnemonics) {
        if (known == base) {
            return true;
        }
    }
    return false;
}

// `ld.global.nc.f32` -> `ld`。只比基础名，理由见头文件。
std::string base_of(const std::string& text) {
    return text.substr(0, text.find('.'));
}

}  // namespace

std::vector<Diagnostic> check_mnemonics(const std::vector<Token>& tokens) {
    std::vector<Diagnostic> out;
    for (const std::size_t i : instruction_positions(tokens)) {
        const std::string base = base_of(tokens[i].text);
        if (!in_table(base)) {
            out.push_back(
                {tokens[i].line, "未知指令 " + base + "（不在 hacc 产物指令表里，拼写错误？）"});
        }
    }
    return out;
}

}  // namespace ctxas
