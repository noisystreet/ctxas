#include "ctxas/check/addr_space.hpp"

#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include "ctxas/ptx/statement.hpp"
#include "ctxas/ptx/token.hpp"

namespace ctxas {
namespace {

// 状态空间词（ptxas 的说法是 state space）。hacc 的产物里只出现 shared / global / local。
// **两种写法都认**：段声明里是 `.shared`（带点），指令名里是 `ld.shared.u32` 的
// `shared`（不带点）。 只比裸词就会「声明扫得到、指令名扫不到」（第一版就栽在这：mini
// 用例全绿，规则其实是死的）。
std::string space_of(const std::string& text) {
    const std::size_t start = (!text.empty() && text[0] == '.') ? 1 : 0;
    const std::string word = text.substr(start);
    if (word == "shared" || word == "global" || word == "local" || word == "const") {
        return word;
    }
    return {};
}

bool is_space_word(const std::string& text) {
    return !space_of(text).empty();
}

// `ld.shared.u32` → ["shared", "u32"]：指令名里 `.` 之后的各段。
std::vector<std::string> segments_of(const std::string& name) {
    std::vector<std::string> out;
    std::size_t pos = name.find('.');
    while (pos != std::string::npos) {
        const std::size_t next = name.find('.', pos + 1);
        out.push_back(
            name.substr(pos + 1, next == std::string::npos ? std::string::npos : next - pos - 1));
        pos = next;
    }
    return out;
}

// 指令名里**第一个**状态空间修饰（`ld.shared.u32` → shared；`st.u32` → 空 = generic）。
std::string instruction_space(const std::string& name) {
    for (const std::string& seg : segments_of(name)) {
        if (is_space_word(seg)) {
            return seg;
        }
    }
    return {};
}

// `cp.async.ca.shared.global` → [shared, global]。
std::vector<std::string> space_chain(const std::string& name) {
    std::vector<std::string> out;
    for (const std::string& seg : segments_of(name)) {
        if (is_space_word(seg)) {
            out.push_back(seg);
        }
    }
    return out;
}

// 段声明里取符号名：跳过句点开头的修饰 / 类型，取 `[` 或 `=` 之前的最后一个标识符
// （`.shared .align 4 .b8 __shared_A_$_0[64];` → `__shared_A_$_0`）。
std::string declared_symbol(const std::vector<Token>& tokens, std::size_t begin, std::size_t end) {
    std::string name;
    for (std::size_t j = begin; j < end; ++j) {
        const std::string& text = tokens[j].text;
        if (text == "[" || text == "=") {
            break;
        }
        if (text.empty() || text[0] == '.' || !is_identifier(text)) {
            continue;
        }
        name = text;
    }
    return name;
}

// 模块级段声明：符号名 → 段名。只认**以句点开头**的语句（那才是声明 / 伪指令）——
// `.param` 不在内：它不是一个可寻址的段符号，访问它走 `ld.param … [name+off]`。
void collect_symbol_spaces(const std::vector<Token>& tokens,
                           std::map<std::string, std::string>& out) {
    std::size_t begin = 0;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].text != ";") {
            continue;
        }
        const std::string& head = tokens[begin].text;
        if (head.empty() || head[0] != '.') {
            begin = i + 1;
            continue;  // 内联汇编块里的语句：不是声明
        }
        for (std::size_t j = begin; j < i; ++j) {
            if (!is_space_word(tokens[j].text)) {
                continue;
            }
            const std::string symbol = declared_symbol(tokens, j + 1, i);
            if (!symbol.empty()) {
                out[symbol] = space_of(tokens[j].text);
            }
            break;
        }
        begin = i + 1;
    }
}

// 地址操作数是**裸符号**时返回它：`[g_cnt]` → `g_cnt`；`[%rd7+28]` 里是寄存器 → 空。
std::string bracket_symbol(const std::vector<Token>& tokens,
                           std::pair<std::size_t, std::size_t> op) {
    if (op.second - op.first < 2 || tokens[op.first].text != "[") {
        return {};
    }
    const std::string& first = tokens[op.first + 1].text;
    if (first.empty() || first[0] == '%' || !is_identifier(first)) {
        return {};
    }
    return first;
}

// 规则 1：`cp.async.*` 的两个状态空间必须是 `.shared.global`（目的 shared、源 global）。
void check_cp_async(const std::string& name, int line, std::vector<Diagnostic>& out) {
    if (name.rfind("cp.async.", 0) != 0) {
        return;
    }
    const std::vector<std::string> chain = space_chain(name);
    if (chain.empty()) {
        return;  // `cp.async.commit_group` / `wait_group`：没有地址空间修饰
    }
    if (chain.size() == 2 && chain[0] == "shared" && chain[1] == "global") {
        return;
    }
    std::string got;
    for (const std::string& s : chain) {
        got += "." + s;
    }
    out.push_back({line,
                   "cp.async 的地址空间必须是 .shared.global（目的 shared、源 global），"
                   "而这里写的是 " +
                       got});
}

// 规则 2：`ld/st` 明确写了地址空间，而地址操作数是段符号 → 两者必须一致。
void check_symbol_space(const std::vector<Token>& tokens, std::size_t pos,
                        const std::map<std::string, std::string>& symbols,
                        std::vector<Diagnostic>& out) {
    const std::string& name = tokens[pos].text;
    const std::string base = name.substr(0, name.find('.'));
    if (base != "ld" && base != "st") {
        return;
    }
    const std::string space = instruction_space(name);
    if (space.empty()) {
        return;  // generic 访问段符号是合法的
    }
    for (const auto& op : instruction_operands(tokens, pos)) {
        const std::string symbol = bracket_symbol(tokens, op);
        if (symbol.empty()) {
            continue;
        }
        const auto it = symbols.find(symbol);
        if (it == symbols.end() || it->second == space) {
            continue;  // 不是段符号（`.param` 名字）或两者一致
        }
        out.push_back({tokens[pos].line, name + " 用的是 ." + space + " 地址空间，而 " + symbol +
                                             " 声明在 ." + it->second + " 段"});
    }
}

}  // namespace

std::vector<Diagnostic> check_address_spaces(const std::vector<Token>& tokens) {
    std::map<std::string, std::string> symbols;
    collect_symbol_spaces(tokens, symbols);

    std::vector<Diagnostic> out;
    for (const std::size_t pos : instruction_positions(tokens)) {
        check_cp_async(tokens[pos].text, tokens[pos].line, out);
        check_symbol_space(tokens, pos, symbols, out);
    }
    return out;
}

}  // namespace ctxas
