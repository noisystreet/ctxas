// 设备调用的**内联**（PTX 级预处理）：把 `call.uni` 的 callee 体抄进调用点。
//
// 为什么内联而不是真 ABI：见 spike/call/ —— `st.param` 没有自己的指令，`call.uni` 是
// `CALL.REL.NOINC` + param bank + `RET.REL.NODEC`，那是整套 device call ABI。
// 语料里被 `st.param` 堵住的 4 个产物只有 `e2e_device_call` 的 callee 是**直线算术**
// （add2 / scale3 / forward_use）—— 内联能救它（+1）；递归（e2e_recursion / shapes）
// 与外部调用（vprintf）内联救不了，明确报错。
//
// 改写的是 **token 流**（lower 的两遍扫描都读它）：callseq 块 `{ … }` 整块换成
//   callee 的 `.reg`（寄存器加前缀 `d<k>` 防撞）+ 语句（`ld.param` → `mov`、
//   `st.param [func_retval0]` → `mov` 到调用方的 retval 目的地、`ret` 丢掉）。

#include <map>
#include <string>
#include <vector>

#include "ctxas/codegen/lower.hpp"
#include "ctxas/ptx/token.hpp"

namespace ctxas::codegen {
namespace {

using Tok = ctxas::Token;

// 一个 `.func` 定义（签名 + 体）。
struct FuncDef {
    std::string name;
    std::vector<std::string> params;  // 形参名（按声明顺序）
    std::size_t body_begin = 0;       // `{` 之后
    std::size_t body_end = 0;         // 配对的 `}`
};

const char* const kPrefix = "d";  // 内联寄存器的前缀：`%r1` → `%d<k>r1`

// `[param0+0]` 里的名字：`+` 两边没空格时 lexer 会把 `param0+0` 并成一个 token →
// 取 `+` 之前那截（偏移只支持 0）。
std::string base_name(const std::string& tok) {
    const std::size_t plus = tok.find('+');
    return plus == std::string::npos ? tok : tok.substr(0, plus);
}

// `(` … `)` 里的参数名（`.param <type> <name>`）。
std::vector<std::string> param_names(const std::vector<Tok>& t, std::size_t open,
                                     std::size_t close) {
    std::vector<std::string> out;
    for (std::size_t i = open + 1; i + 2 < close; ++i) {
        if (t[i].text == ".param") {
            out.push_back(t[i + 2].text);
            i += 2;
        }
    }
    return out;
}

std::size_t match_brace(const std::vector<Tok>& t, std::size_t open) {
    int depth = 0;
    for (std::size_t i = open; i < t.size(); ++i) {
        if (t[i].text == "{") {
            ++depth;
        } else if (t[i].text == "}" && --depth == 0) {
            return i;
        }
    }
    return t.size();
}

// `.func [ ( 返回参数 ) ] name ( 参数 ) { body }` —— 只有声明（`;`）时返回 false（外部函数）。
bool parse_func_def(const std::vector<Tok>& t, std::size_t i, FuncDef& def) {
    std::size_t j = i + 1;
    if (j < t.size() && t[j].text == "(") {
        j = skip_paren_group(t, j);
    }
    if (j + 1 >= t.size() || t[j + 1].text != "(") {
        return false;
    }
    def.name = t[j].text;
    def.params = param_names(t, j + 1, skip_paren_group(t, j + 1));
    const std::size_t after = skip_paren_group(t, j + 1);
    if (after >= t.size() || t[after].text != "{") {
        return false;
    }
    const std::size_t close = match_brace(t, after);
    if (close >= t.size()) {
        return false;
    }
    def.body_begin = after + 1;
    def.body_end = close;
    return true;
}

std::map<std::string, FuncDef> collect_funcs(const std::vector<Tok>& t) {
    std::map<std::string, FuncDef> out;
    for (std::size_t i = 0; i + 1 < t.size(); ++i) {
        if (t[i].text != ".func") {
            continue;
        }
        FuncDef def;
        if (parse_func_def(t, i, def)) {
            out[def.name] = def;
        }
    }
    return out;
}

// `%r1` → `%d3r1`（key 前插前缀）。谓词 `%p2` / `%rd1` 一视同仁；
// `%tid.x` 这种（不以数字结尾）原样。
std::string rename_reg(const std::string& tok, const std::string& prefix) {
    if (tok.size() < 2 || tok[0] != '%') {
        return tok;
    }
    std::size_t pos = tok.size();
    while (pos > 1 && tok[pos - 1] >= '0' && tok[pos - 1] <= '9') {
        --pos;
    }
    if (pos == tok.size()) {
        return tok;
    }
    return "%" + prefix + tok.substr(1);
}

// `.reg` 里的声明名：`%r<4>` → `%d3r<4>`。
std::string rename_decl(const std::string& tok, const std::string& prefix) {
    if (tok.size() < 2 || tok[0] != '%') {
        return tok;
    }
    return "%" + prefix + tok.substr(1);
}

// callseq 块里的一条 `call.uni` 的上下文。
struct CallSite {
    std::string retval;      // 块里的返回参数名（`retval0`）
    std::string retval_dst;  // 调用方接返回值的寄存器（`ld.param` 的目的）
    std::string callee;
    std::vector<std::string> args;
    std::map<std::string, std::string> values;  // 参数名 → 实参 token 文本
    bool ok = false;
};

// `st.param.b32 [ name ] , <value>` —— 记 param 名 → 实参 token。
void note_st_param(const std::vector<Tok>& t, std::size_t i, std::size_t close, CallSite& cs) {
    if (i + 5 < close && t[i + 1].text == "[") {
        cs.values[base_name(t[i + 2].text)] = t[i + 5].text;
    }
}

// `call.uni` 之后：跳过**可选**的返回组 `( retval0 ) ,`，返回 callee 名的下标。
// 返回组是可选的 —— void 调用写作 `call.uni callee , ( args… )`（hacc 的 `setv(...)` 就
// 是这个形，2026-12-22 实测；早先这里把 `,` 当成了 callee 名 → 报「不支持的调用：`,`」）。
std::size_t call_name_at(const std::vector<Tok>& t, std::size_t i, std::size_t close,
                         CallSite& cs) {
    std::size_t name_at = i + 1;
    if (name_at >= close || t[name_at].text != "(") {
        return name_at;
    }
    cs.retval = t[i + 2].text;
    name_at = skip_paren_group(t, name_at) + 1;
    return (name_at < close && t[name_at].text == ",") ? name_at + 1 : name_at;
}

// `call.uni (retval) , callee , ( args… )` —— 名字后面还有个逗号（LLVM 的排版）。
void note_call(const std::vector<Tok>& t, std::size_t i, std::size_t close, CallSite& cs) {
    const std::size_t name_at = call_name_at(t, i, close, cs);
    if (name_at >= close) {
        return;
    }
    cs.callee = t[name_at].text;
    std::size_t p = name_at + 1;
    while (p < close && t[p].text == ",") {
        ++p;
    }
    if (p >= close || t[p].text != "(") {
        return;
    }
    const std::size_t pend = skip_paren_group(t, p);
    for (std::size_t k = p + 1; k + 1 < pend; ++k) {
        if (t[k].text != ",") {
            cs.args.push_back(t[k].text);
        }
    }
}

// `ld.param.<t> %dst , [ retval0 ]` —— 记返回值的落地寄存器。
void note_retval_load(const std::vector<Tok>& t, std::size_t i, std::size_t close, CallSite& cs) {
    if (i + 4 < close && t[i + 3].text == "[") {
        cs.retval_dst = t[i + 1].text;
    }
}

CallSite parse_callseq(const std::vector<Tok>& t, std::size_t open, std::size_t close) {
    CallSite cs;
    for (std::size_t i = open + 1; i + 2 < close; ++i) {
        const std::string& w = t[i].text;
        if (w == "st.param.b32" || w == "st.param.b64") {  // b64：hacc 的 `setv(int*, …)` 用
            note_st_param(t, i, close, cs);
        } else if (w == "call.uni") {
            note_call(t, i, close, cs);
        } else if (w.rfind("ld.param.", 0) == 0) {
            note_retval_load(t, i, close, cs);
        }
    }
    cs.ok = !cs.callee.empty();
    return cs;
}

// 一条语句的 token 区间（`;` 收尾）。
std::size_t stmt_end(const std::vector<Tok>& t, std::size_t i, std::size_t end) {
    for (std::size_t k = i; k < end; ++k) {
        if (t[k].text == ";") {
            return k + 1;
        }
    }
    return end;
}

// 形参 → 实参：按 `call.uni` 的 args 顺序对上 callee 的 `.param` 名。
bool bind_args(const FuncDef& def, const CallSite& cs, std::map<std::string, std::string>& arg_of,
               std::string& error) {
    for (std::size_t i = 0; i < def.params.size() && i < cs.args.size(); ++i) {
        const auto it = cs.values.find(cs.args[i]);
        if (it == cs.values.end()) {
            error = "内联：实参 `" + cs.args[i] + "` 没有 `st.param` 赋值";
            return false;
        }
        arg_of[def.params[i]] = it->second;
    }
    return true;
}

// callee 里 `ld.param.<t> %dst , [ 形参 ]` → 调用方的 `mov.b32 %dst' , <实参>`。
bool expand_ld_param(const std::vector<Tok>& t, std::size_t i, std::size_t end,
                     const std::map<std::string, std::string>& arg_of, const std::string& prefix,
                     std::vector<Tok>& out, std::string& error) {
    if (i + 4 >= end || t[i + 3].text != "[") {
        error = "内联：callee 的 ld.param 形态不认识：" + t[i].text;
        return false;
    }
    const auto it = arg_of.find(base_name(t[i + 4].text));
    if (it == arg_of.end()) {
        error = "内联：callee 读了不认识的形参 `" + t[i + 4].text + "`";
        return false;
    }
    const int line = t[i].line;
    // 64 位形参（`ld.param.u64`）发 `mov.b64`：lower 拆成两条 32 位搬运。一律 `mov.b32` 会丢高半
    // → 指针/64 位值错（hacc 的 `setv(int*, …)` 真机 700 就是这么来的）。
    const bool wide = t[i].text.find("64") != std::string::npos;
    out.push_back({wide ? "mov.b64" : "mov.b32", line});
    out.push_back({rename_reg(t[i + 1].text, prefix), line});
    out.push_back({",", line});
    out.push_back({it->second, line});
    out.push_back({";", line});
    return true;
}

// callee 里 `st.param.b32 [ func_retval0 ] , %src` → 调用方的 `mov.b32 <回值目的地> , %src'`。
bool expand_st_param(const std::vector<Tok>& t, std::size_t i, std::size_t end, const CallSite& cs,
                     const std::string& prefix, std::vector<Tok>& out, std::string& error) {
    if (i + 5 >= end) {
        error = "内联：callee 的 st.param 形态不认识";
        return false;
    }
    if (cs.retval_dst.empty()) {
        error = "内联：callee 写了返回值但调用方没有接";
        return false;
    }
    const int line = t[i].line;
    // 64 位形参（`ld.param.u64`）发 `mov.b64`：lower 拆成两条 32 位搬运。一律 `mov.b32` 会丢高半
    // → 指针/64 位值错（hacc 的 `setv(int*, …)` 真机 700 就是这么来的）。
    const bool wide = t[i].text.find("64") != std::string::npos;
    out.push_back({wide ? "mov.b64" : "mov.b32", line});
    out.push_back({cs.retval_dst, line});
    out.push_back({",", line});
    out.push_back({rename_reg(t[i + 5].text, prefix), line});
    out.push_back({";", line});
    return true;
}

// callee 体里「不是直线」的东西：嵌套调用 / 分支 / 标签。
bool is_non_linear_stmt(const std::string& head) {
    return head == "call.uni" || head == "bra" || head.rfind("$L", 0) == 0;
}

// 一条 callee 语句的内联（`out` 追加）。false = 不支持（error 已写）。
bool expand_stmt(const std::vector<Tok>& t, std::size_t i, std::size_t end, const CallSite& cs,
                 const std::map<std::string, std::string>& arg_of, const std::string& prefix,
                 std::vector<Tok>& out, std::string& error) {
    const std::string& head = t[i].text;
    if (head == "ret") {
        return true;  // callee 直落回调用点
    }
    if (head == ".reg") {
        for (std::size_t k = i; k < end; ++k) {
            const bool is_name = k == i + 2;
            out.push_back({is_name ? rename_decl(t[k].text, prefix) : t[k].text, t[k].line});
        }
        return true;
    }
    if (head.rfind("ld.param.", 0) == 0) {
        return expand_ld_param(t, i, end, arg_of, prefix, out, error);
    }
    if (head == "st.param.b32") {
        return expand_st_param(t, i, end, cs, prefix, out, error);
    }
    if (is_non_linear_stmt(head)) {
        error = "内联只支持直线 callee（里面有 " + head + "）";
        return false;
    }
    for (std::size_t k = i; k < end; ++k) {  // 其余语句原样抄，只改寄存器名
        out.push_back({rename_reg(t[k].text, prefix), t[k].line});
    }
    return true;
}

std::vector<Tok> expand_body(const FuncDef& def, const std::vector<Tok>& t,
                             const std::string& prefix, const CallSite& cs, std::string& error) {
    std::vector<Tok> out;
    std::map<std::string, std::string> arg_of;
    if (!bind_args(def, cs, arg_of, error)) {
        return {};
    }
    for (std::size_t i = def.body_begin; i < def.body_end;) {
        const std::size_t end = stmt_end(t, i, def.body_end);
        if (!expand_stmt(t, i, end, cs, arg_of, prefix, out, error)) {
            return {};
        }
        i = end;
    }
    return out;
}

// `.entry name ( … ) { … }` 的 body 区间。没有 entry → false（交给后面的诊断）。
bool find_entry_body(const std::vector<Tok>& t, std::size_t& open, std::size_t& close) {
    for (std::size_t i = 0; i + 1 < t.size(); ++i) {
        if (t[i].text != ".entry") {
            continue;
        }
        std::size_t j =
            skip_paren_group(t, i + 2 < t.size() && t[i + 2].text == "(" ? i + 2 : i + 1);
        while (j < t.size() && t[j].text != "{") {
            ++j;
        }
        if (j >= t.size()) {
            return false;
        }
        open = j;
        close = match_brace(t, j);
        return close < t.size();
    }
    return false;
}

// `call.uni` **所在的那个块**（callseq 的 `{` … `}`）：往前数括号深度找 `{`。
void callseq_block(const std::vector<Tok>& t, std::size_t i, std::size_t entry_open,
                   std::size_t entry_close, std::size_t& open, std::size_t& close) {
    open = i;
    int depth = 0;
    for (std::size_t back = i; back > entry_open; --back) {
        if (t[back].text == "}") {
            ++depth;
        } else if (t[back].text == "{" && depth == 0) {
            open = back;
            break;
        } else if (t[back].text == "{") {
            --depth;
        }
    }
    close = match_brace(t, open);
    if (close > entry_close) {
        close = entry_close;
    }
}

// 一个 callseq 块：查出 callee、展开、把 `[cursor, open)` + 内联 token 写进 result。
bool rewrite_one_call(const std::vector<Tok>& t, std::size_t i, std::size_t entry_open,
                      std::size_t entry_close, const std::map<std::string, FuncDef>& funcs, int& k,
                      std::size_t& cursor, std::vector<Tok>& result, std::string& error,
                      std::size_t& next_i) {
    std::size_t open = 0;
    std::size_t close = 0;
    callseq_block(t, i, entry_open, entry_close, open, close);
    const CallSite cs = parse_callseq(t, open, close);
    const auto fit = funcs.find(cs.callee);
    if (!cs.ok || fit == funcs.end()) {
        error = "不支持的调用：`" + cs.callee +
                "`（内联需要 callee 的 .func 定义；外部函数 / 递归内联不了）";
        return false;
    }
    const std::vector<Tok> inlined =
        expand_body(fit->second, t, std::string(kPrefix) + std::to_string(k++), cs, error);
    if (!error.empty()) {
        return false;
    }
    result.insert(result.end(), t.begin() + cursor, t.begin() + open);
    result.insert(result.end(), inlined.begin(), inlined.end());
    cursor = close + 1;
    next_i = close;
    return true;
}

}  // namespace

std::vector<Tok> inline_device_calls(const std::vector<Tok>& t, std::string& error) {
    std::size_t entry_open = 0;
    std::size_t entry_close = 0;
    if (!find_entry_body(t, entry_open, entry_close)) {
        return t;  // 没有 entry：原样，交给 lower 报「找不到 .entry」
    }
    const std::map<std::string, FuncDef> funcs = collect_funcs(t);
    std::vector<Tok> result;
    std::size_t cursor = 0;
    int k = 0;
    bool any = false;
    for (std::size_t i = entry_open; i < entry_close; ++i) {
        if (t[i].text != "call.uni") {
            continue;
        }
        if (!rewrite_one_call(t, i, entry_open, entry_close, funcs, k, cursor, result, error, i)) {
            return {};
        }
        any = true;
    }
    if (!any) {
        return t;  // 没有设备调用：原样（绝大多数产物走这条）
    }
    result.insert(result.end(), t.begin() + cursor, t.end());
    return result;
}

}  // namespace ctxas::codegen
