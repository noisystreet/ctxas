#include "ctxas/check/extern_func.hpp"

#include <set>
#include <string>

namespace ctxas {

namespace {

struct CallSite {
    std::string target;
    int line = 0;
};

// 收集 `.func` / `.entry` 的名字：跳过可选的返回参数组。
void collect_definition(const std::vector<Token>& tokens, std::size_t i,
                        std::set<std::string>& defined) {
    const std::size_t n = skip_paren_group(tokens, i + 1);
    if (n < tokens.size() && is_identifier(tokens[n].text)) {
        defined.insert(tokens[n].text);
    }
}

// 收集 `.extern .func` 的名字（`i` 指向 `.extern` 之后的 `.func`）。
void collect_declaration(const std::vector<Token>& tokens, std::size_t i,
                         std::set<std::string>& declared) {
    const std::size_t n = skip_paren_group(tokens, i + 2);
    if (n < tokens.size() && is_identifier(tokens[n].text)) {
        declared.insert(tokens[n].text);
    }
}

// 收集 `call` / `call.uni` 的目标：先跳过 `(retval...)` 组，再跳过逗号。
void collect_call(const std::vector<Token>& tokens, std::size_t i, std::vector<CallSite>& calls) {
    std::size_t n = skip_paren_group(tokens, i + 1);
    if (n < tokens.size() && tokens[n].text == ",") {
        ++n;
    }
    if (n < tokens.size() && is_identifier(tokens[n].text)) {
        calls.push_back({tokens[n].text, tokens[i].line});
    }
}

struct ScanResult {
    std::set<std::string> declared;
    std::set<std::string> defined;
    std::vector<CallSite> calls;
};

// `.extern` 紧跟 `.func` 才是**函数声明**（`.extern .global` 不算）。
bool is_extern_func_decl(const std::vector<Token>& tokens, std::size_t i) {
    return tokens[i].text == ".extern" && i + 1 < tokens.size() && tokens[i + 1].text == ".func";
}

// 扫一遍 token 流收集三件事。刻意**只收集、不判断**：判断放在 check_extern_funcs 里，
// 「一个函数一件事」既是可读性要求，也是这里的 CCN 门禁（≤10）逼出来的。
ScanResult scan(const std::vector<Token>& tokens) {
    ScanResult result;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (is_extern_func_decl(tokens, i)) {
            collect_declaration(tokens, i, result.declared);
            ++i;  // 跳过紧邻的 `.func`，否则下一轮会把它当定义
            continue;
        }
        if (tokens[i].text == ".func" || tokens[i].text == ".entry") {
            collect_definition(tokens, i, result.defined);
            continue;
        }
        if (tokens[i].text == "call" || tokens[i].text == "call.uni") {
            collect_call(tokens, i, result.calls);
        }
    }
    return result;
}

bool is_declared_but_undefined(const ScanResult& scan_result, const std::string& name) {
    return scan_result.declared.count(name) != 0 && scan_result.defined.count(name) == 0;
}

}  // namespace

std::vector<Diagnostic> check_extern_funcs(const std::vector<Token>& tokens) {
    const ScanResult scan_result = scan(tokens);
    std::vector<Diagnostic> out;
    for (const CallSite& site : scan_result.calls) {
        if (!is_declared_but_undefined(scan_result, site.target)) {
            continue;
        }
        out.push_back({site.line, "调用了只有声明、没有定义的函数 " + site.target +
                                      "（PTX 里会退化成未定义外部调用）"});
    }
    return out;
}

}  // namespace ctxas
