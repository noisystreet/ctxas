#include "ctxas/check/mnemonic.hpp"

#include <array>
#include <string>
#include <string_view>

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

// 谓词前缀 `@%p1` / `@!%p2` 与标签 `$L__BB0_1:` 都不是指令，也不结束语句 ——
// 它们后面跟着的才是指令名。
bool is_prefix_or_label(const std::string& text) {
    return !text.empty() && (text[0] == '@' || text[0] == '$' || text.back() == ':');
}

bool is_pseudo(const std::string& text) {
    return !text.empty() && text[0] == '.';
}

bool is_structural(const std::string& text) {
    return text == "," || text == "(" || text == ")" || text == "[" || text == "]";
}

// `{` / `}` 只有在**块位置**才是语句边界。向量操作数里的花括号不是：
//   `st.shared.v4.f32 [%rd1], {%f1, %f2, %f3, %f4};`
// 把它当边界，后面每个寄存器都会被当成指令名（普查时实测误报 17 个文件）。
// 块位置的判据：前一个 token 是 `)`（签名收尾）/ `{` / `}` / `;`；
// 向量位置正好相反 —— 前面是逗号或寄存器名。
bool is_block_brace(const std::string& text, const Token* prev) {
    if (text != "{" && text != "}") {
        return false;
    }
    if (prev == nullptr) {
        return true;
    }
    const std::string& before = prev->text;
    return before == ")" || before == "{" || before == "}" || before == ";";
}

bool is_statement_boundary(const std::string& text, const Token* prev) {
    return text == ";" || is_block_brace(text, prev);
}

}  // namespace

std::vector<Diagnostic> check_mnemonics(const std::vector<Token>& tokens) {
    std::vector<Diagnostic> out;
    bool at_statement_start = true;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const Token& tok = tokens[i];
        const std::string& text = tok.text;
        const Token* prev = (i == 0) ? nullptr : &tokens[i - 1];
        if (is_statement_boundary(text, prev)) {
            at_statement_start = true;
            continue;
        }
        if (is_prefix_or_label(text)) {
            continue;
        }
        if (!at_statement_start) {
            continue;
        }
        // 伪指令（`.reg` / `.entry` / `.param` …）：到 `;` 为止都是它的操作数，不查表。
        if (is_pseudo(text)) {
            at_statement_start = false;
            continue;
        }
        if (is_structural(text)) {
            continue;
        }
        const std::string base = base_of(text);
        if (!in_table(base)) {
            out.push_back(
                {tok.line, "未知指令 " + base + "（不在 hacc 产物指令表里，拼写错误？）"});
        }
        at_statement_start = false;
    }
    return out;
}

}  // namespace ctxas
