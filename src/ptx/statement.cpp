#include "ctxas/ptx/statement.hpp"

#include <string>

namespace ctxas {
namespace {

// 谓词前缀 `@%p1` / `@!%p2` 与标签 `$L__BB0_1:` 都不是指令，也不结束语句。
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
// 把它当边界，后面每个寄存器都会被当成指令名（R3 的普查里实测误报 17 个文件）。
// 块位置的判据：前一个 token 是 `)`（签名收尾）/ `{` / `}` / `;`。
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

std::vector<std::size_t> instruction_positions(const std::vector<Token>& tokens) {
    std::vector<std::size_t> out;
    bool at_statement_start = true;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const std::string& text = tokens[i].text;
        const Token* prev = (i == 0) ? nullptr : &tokens[i - 1];
        if (is_statement_boundary(text, prev)) {
            at_statement_start = true;
            continue;
        }
        if (is_prefix_or_label(text) || !at_statement_start) {
            continue;
        }
        // 伪指令（`.reg` / `.entry` / `.param` …）：到 `;` 为止都是它的操作数。
        if (is_pseudo(text)) {
            at_statement_start = false;
            continue;
        }
        if (is_structural(text)) {
            continue;
        }
        out.push_back(i);
        at_statement_start = false;
    }
    return out;
}

}  // namespace ctxas
