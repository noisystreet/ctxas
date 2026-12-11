#include "ctxas/ptx/token.hpp"

namespace ctxas {

namespace {

bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\v' || c == '\f';
}

bool is_struct(char c) {
    switch (c) {
        case ',':
        case '(':
        case ')':
        case ';':
        case '{':
        case '}':
        case '[':
        case ']':
            return true;
        default:
            return false;
    }
}

// 从 i 起吞一个 `"..."`（跨不出行，行内未闭合就吞到行尾）。
void take_string(const std::string& text, std::size_t& i, std::vector<Token>& out, int line) {
    const std::size_t start = i;
    ++i;  // 跳过开引号
    while (i < text.size() && text[i] != '"') {
        ++i;
    }
    if (i < text.size()) {
        ++i;  // 跳过闭引号
    }
    out.push_back({text.substr(start, i - start), line});
}

// 跳过空白与行注释；返回下一个待处理位置（行注释时返回 text.size()，表示本行结束）。
std::size_t skip_blanks_and_comment(const std::string& text, std::size_t i) {
    while (i < text.size()) {
        if (is_space(text[i])) {
            ++i;
            continue;
        }
        if (text[i] == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            return text.size();
        }
        break;
    }
    return i;
}

// 从一个普通字符起吞一个 token（到空白 / 结构字符 / 引号为止），返回新位置。
std::size_t take_word(const std::string& text, std::size_t i, std::vector<Token>& out, int line) {
    const std::size_t start = i;
    while (i < text.size() && !is_space(text[i]) && !is_struct(text[i]) && text[i] != '"') {
        ++i;
    }
    out.push_back({text.substr(start, i - start), line});
    return i;
}

}  // namespace

std::vector<Token> tokenize(const std::vector<SourceLine>& lines) {
    std::vector<Token> out;
    for (const SourceLine& src : lines) {
        std::size_t i = 0;
        while (true) {
            i = skip_blanks_and_comment(src.text, i);
            if (i >= src.text.size()) {
                break;
            }
            if (src.text[i] == '"') {
                take_string(src.text, i, out, src.number);
                continue;
            }
            if (is_struct(src.text[i])) {
                out.push_back({std::string(1, src.text[i]), src.number});
                ++i;
                continue;
            }
            i = take_word(src.text, i, out, src.number);
        }
    }
    return out;
}

std::size_t skip_paren_group(const std::vector<Token>& tokens, std::size_t i) {
    if (i >= tokens.size() || tokens[i].text != "(") {
        return i;
    }
    int depth = 0;
    for (; i < tokens.size(); ++i) {
        if (tokens[i].text == "(") {
            ++depth;
        } else if (tokens[i].text == ")") {
            --depth;
            if (depth == 0) {
                return i + 1;
            }
        }
    }
    return i;
}

bool is_identifier(const std::string& text) {
    if (text.empty()) {
        return false;
    }
    const char c = text[0];
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
}

}  // namespace ctxas
