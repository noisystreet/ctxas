// device call **ABI**（PTX 级预处理）—— 与 `inline_calls.cpp` 二选一：内联不了才走这条。
//
// 规格（`spike/call/README.md` 的 -O0 实测）：形参 **R0 / R2**（步长 2）、返回值 **R0**、
// 返回地址 **R3**；`CALL.REL.NOINC` 的相对目标指 callee、`RET.REL.NODEC` 的相对偏移指
// **函数头**（= entry 头）。这里把真实 PTX 的 callseq 改写成 lower 认得的一组语句：
//
//   caller：st.param.b32 [paramK+0], X  →  mov.b32 %pin(2K+1), X       （R0 / R2 / …）
//           call.uni (retval0), f, (…)  →  retaddr.abi %pin4（返回地址=call 的下一条）
//                                          + call.abi $Lf_f
//           ld.param.b32 %d, [retval0]   →  mov.b32 %d, %pin1          （返回值 = R0）
//   callee（体抄进 entry 的 `}` 之前，挂 `$Lf_<名字>:` 标签；寄存器加 `f_` 前缀防撞）：
//           ld.param.u32 %r, [<形参>]    →  mov.b32 %fr, %pin(2k+1)
//           st.param.b32 [func_retval0]  →  mov.b32 %pin1, %fr
//           ret                          →  mov.b32 %pin3, %pin4 + ret.abi $Lf_entry
//                                           （R3 的返回地址搬进 R2，再 RET R2 —— 同 ptxas -O0）
//
// 只做**一份 `.func` 定义**、`.b32` 形参、≤2 个形参（hacc 的 device call 就这形状）。
// 别的形态**明确报错**，不猜。
#include <cstddef>
#include <initializer_list>
#include <string>
#include <vector>

#include "ctxas/codegen/lower.hpp"
#include "ctxas/ptx/token.hpp"

namespace ctxas::codegen {
namespace {

using Tok = ctxas::Token;

const char* kEntryLabel = "$Lf_entry";

// 一串字符串 → 一串 token（同一行号）。
void emit(std::vector<Tok>& out, int line, std::initializer_list<std::string> parts) {
    for (const std::string& s : parts) {
        out.push_back(Tok{s, line});
    }
}

// 一个 `.func` 定义：名字、形参名（按声明序）、体 span（`{` … `}`）。
struct FuncDef {
    std::string name;
    std::vector<std::string> params;
    std::size_t open = 0;
    std::size_t close = 0;
};

// 找 `.func` 的体：`{` 的下标 → `out.open`；配对 `}` → `out.close`。
bool open_brace(const std::vector<Tok>& t, std::size_t at, FuncDef& out) {
    if (at >= t.size()) {
        return false;
    }
    out.open = at;
    int depth = 0;
    for (std::size_t k = at; k < t.size(); ++k) {
        depth += t[k].text == "{" ? 1 : (t[k].text == "}" ? -1 : 0);
        if (depth == 0) {
            out.close = k;
            return true;
        }
    }
    return false;
}

// 跳过 `(` … `)` 组，返回 `)` 的下标（找不到 → t.size()）。
std::size_t close_paren(const std::vector<Tok>& t, std::size_t open) {
    int depth = 0;
    for (std::size_t k = open; k < t.size(); ++k) {
        depth += t[k].text == "(" ? 1 : (t[k].text == ")" ? -1 : 0);
        if (depth == 0) {
            return k;
        }
    }
    return t.size();
}

// 形参组里的 `( .param <类型> <名字> , … )` → 名字按声明序收进 `out.params`。
void collect_params(const std::vector<Tok>& t, std::size_t j, FuncDef& out) {
    const std::size_t end = close_paren(t, j);
    for (std::size_t k = j + 1; k + 2 < end; ++k) {
        if (t[k].text == ".param") {
            out.params.push_back(t[k + 2].text);
            k += 2;
        }
    }
}

// `.func` 之后：可选 `(retval…)` 组 → 函数名 → 形参组 → `{`…`}`。
bool parse_func(const std::vector<Tok>& t, std::size_t i, FuncDef& out) {
    std::size_t j = i + 1;
    if (j < t.size() && t[j].text == "(") {
        j = close_paren(t, j) + 1;  // 跳过返回值组
    }
    if (j >= t.size() || !is_identifier(t[j].text)) {
        return false;
    }
    out.name = t[j].text;
    ++j;
    if (j < t.size() && t[j].text == "(") {  // 形参组
        collect_params(t, j, out);
        j = close_paren(t, j) + 1;
    }
    while (j < t.size() && t[j].text != "{") {
        ++j;
    }
    return open_brace(t, j, out);
}

// `%r7` → `%f_r7`（callee 的寄存器加前缀，别和 caller 撞）；`@%p1` 是**一个** token，@ 留着。
std::string rename_reg(const std::string& s) {
    if (s.empty()) {
        return s;
    }
    if (s[0] == '@') {
        return "@" + rename_reg(s.substr(1));
    }
    return s[0] == '%' ? "%f_" + s.substr(1) : s;
}

// `[` … `]` 里的名字（`+` 两边没空格时 lexer 会把 `param0+0` 并成一个 token）。
std::string bracket_name(const std::string& tok) {
    const std::size_t plus = tok.find('+');
    return plus == std::string::npos ? tok : tok.substr(0, plus);
}

// `param3` → 3；不是这形态 → -1。
int param_index(const std::string& name) {
    const std::string prefix = "param";
    if (name.rfind(prefix, 0) != 0 || name.size() == prefix.size()) {
        return -1;
    }
    int v = 0;
    for (std::size_t i = prefix.size(); i < name.size(); ++i) {
        if (name[i] < '0' || name[i] > '9') {
            return -1;
        }
        v = v * 10 + (name[i] - '0');
    }
    return v;
}

// 形参序号 → 钉死号 `%pin(2k+1)`（k=0 → %pin1 = R0、k=1 → %pin3 = R2）。
std::string pin_for_param(std::size_t idx) {
    return "%pin" + std::to_string(2 * idx + 1);
}

// ---- callee 侧（体的逐条改写；命中返回 true 并吃掉这条语句的 token）----

// `ld.param.<t> %d , [ <形参> ]` → `mov.b32 %d' , %pin(2k+1)`（吃 7 个 token）。
bool callee_ld_param(const std::vector<Tok>& t, std::size_t& i, const FuncDef& f,
                     std::vector<Tok>& out) {
    if (t[i].text.rfind("ld.param.", 0) != 0 || i + 6 >= t.size() || t[i + 3].text != "[") {
        return false;
    }
    const std::string pname = bracket_name(t[i + 4].text);
    for (std::size_t k = 0; k < f.params.size(); ++k) {
        if (f.params[k] != pname) {
            continue;
        }
        emit(out, t[i].line, {"mov.b32", rename_reg(t[i + 1].text), ",", pin_for_param(k), ";"});
        i += 6;
        return true;
    }
    return false;
}

// `st.param.b32 [ func_retval0 ] , %src` → `mov.b32 %pin1 , %src'`（吃 7 个 token）。
bool callee_st_retval(const std::vector<Tok>& t, std::size_t& i, std::vector<Tok>& out) {
    if (t[i].text.rfind("st.param.", 0) != 0 || i + 6 >= t.size() || t[i + 1].text != "[" ||
        bracket_name(t[i + 2].text) != "func_retval0") {
        return false;
    }
    emit(out, t[i].line, {"mov.b32", "%pin1", ",", rename_reg(t[i + 5].text), ";"});
    i += 6;
    return true;
}

// `ret ;` → `mov.b32 %pin3, %pin4;` + `mov.b32 %pin4, 0;` + `ret.abi $Lf_entry;`。
//
// **R3 必须先清零**：真机实测（2026-12-22，4060/sm_89）—— 只做 `mov %pin3, %pin4` 就 RET
// 会 trap（compute-sanitizer：Invalid PC at RET）；补上 `mov.b32 %pin4, 0`（= ptxas -O0 的
// `MOV R3, 0x0`）之后跑通。顺序不能反：先把 R3 抄进 R2，再清 R3。
bool callee_ret(const std::vector<Tok>& t, std::size_t& i, std::vector<Tok>& out) {
    if (t[i].text != "ret") {
        return false;
    }
    emit(out, t[i].line, {"mov.b32", "%pin3", ",", "%pin4", ";"});
    emit(out, t[i].line, {"mov.b32", "%pin4", ",", "0", ";"});
    emit(out, t[i].line, {"ret.abi", kEntryLabel, ";"});
    return true;
}

// 把 callee 的体抄出来（改写成 ABI 形态），前面挂 `$Lf_<名字>:` 标签。
void emit_callee(const std::vector<Tok>& t, const FuncDef& f, std::vector<Tok>& out, int line) {
    emit(out, line, {std::string("$Lf_") + f.name + ":"});
    for (std::size_t i = f.open + 1; i < f.close; ++i) {
        if (callee_ld_param(t, i, f, out) || callee_st_retval(t, i, out) || callee_ret(t, i, out)) {
            continue;
        }
        out.push_back(Tok{rename_reg(t[i].text), t[i].line});
    }
}

// ---- caller 侧 ----

// `st.param.b32 [ paramK+0 ] , X ;` → `mov.b32 %pin(2K+1) , X ;`（吃 7 个 token）。
bool caller_st_param(const std::vector<Tok>& in, std::size_t& i, std::vector<Tok>& out,
                     std::string& error) {
    if (in[i].text.rfind("st.param.", 0) != 0 || i + 6 >= in.size() || in[i + 1].text != "[") {
        return false;
    }
    const int idx = param_index(bracket_name(in[i + 2].text));
    if (idx < 0) {
        error = "device call ABI：不支持的 st.param 目标 " + in[i + 2].text;
        return false;
    }
    emit(out, in[i].line,
         {"mov.b32", "%pin" + std::to_string(2 * idx + 1), ",", in[i + 5].text, ";"});
    i += 6;
    return true;
}

// `call.uni (retval0) , <callee> , (…) ;` → `mov.u32 %pin4 , 0 ;` + `call.abi $Lf_<callee> ;`。
bool caller_call(const std::vector<Tok>& in, std::size_t& i, const FuncDef& f,
                 std::vector<Tok>& out, std::string& error) {
    const std::string& head = in[i].text;
    if (head != "call.uni" && head != "call") {
        return false;
    }
    const std::size_t name_at = close_paren(in, i + 1) + 2;  // 跳过返回组 + 逗号
    if (name_at >= in.size() || in[name_at].text != f.name) {
        error = "device call ABI：只做了 " + f.name + " 的调用点";
        return false;
    }
    emit(out, in[i].line, {"retaddr.abi", "%pin4", ";"});
    emit(out, in[i].line, {"call.abi", std::string("$Lf_") + f.name, ";"});
    std::size_t j = name_at;
    while (j < in.size() && in[j].text != ";") {
        ++j;  // 实参组整块丢掉
    }
    i = j;
    return true;
}

// `ld.param.<t> %d , [ retval0 ]` → `mov.b32 %d , %pin1 ;`（吃 7 个 token）。
bool caller_ld_retval(const std::vector<Tok>& in, std::size_t& i, std::vector<Tok>& out) {
    if (in[i].text.rfind("ld.param.", 0) != 0 || i + 6 >= in.size() ||
        bracket_name(in[i + 4].text) != "retval0") {
        return false;
    }
    emit(out, in[i].line, {"mov.b32", in[i + 1].text, ",", "%pin1", ";"});
    i += 6;
    return true;
}

// entry 里的一条语句：三种改写之一，命中返回 true。
bool rewrite_stmt(const std::vector<Tok>& in, std::size_t& i, const FuncDef& f,
                  std::vector<Tok>& out, std::string& error) {
    return caller_st_param(in, i, out, error) || caller_call(in, i, f, out, error) ||
           caller_ld_retval(in, i, out);
}

// `{` / `}`：entry 头那个 `{` 之后补 `$Lf_entry:` 标签 + `%pin<5>` 声明；entry 尾那个
// `}` **之前**把 callee 的体发出去（lower 只扫 entry 的体）。
bool handle_brace(const Tok& tk, int& depth, const FuncDef& f, const std::vector<Tok>& in,
                  std::vector<Tok>& out) {
    if (tk.text == "{") {
        if (depth++ != 0) {
            return false;
        }
        out.push_back(tk);
        emit(out, tk.line, {std::string(kEntryLabel) + ":"});
        emit(out, tk.line, {".reg", ".b32", "%pin<5>", ";"});
        return true;
    }
    if (tk.text != "}") {
        return false;
    }
    if (--depth == 0) {
        emit_callee(in, f, out, tk.line);
    }
    return false;
}

// 收集 `.func` 定义：只支持一份、≤2 个形参。
bool collect_funcs(const std::vector<Tok>& in, std::vector<FuncDef>& funcs, std::string& error) {
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i].text != ".func") {
            continue;
        }
        FuncDef f;
        if (!parse_func(in, i, f)) {
            error = "device call ABI：.func 解析不了";
            return false;
        }
        if (f.params.size() > 2) {
            error = "device call ABI：只做了 ≤2 个形参（" + f.name + "）";
            return false;
        }
        funcs.push_back(f);
    }
    if (funcs.size() > 1) {
        error = "device call ABI：只做了一份 .func 定义（见 " + funcs[0].name + "）";
        return false;
    }
    return true;
}

}  // namespace

// 入口：把 `call.uni` 的 callseq 改写成 ABI 形态，并把 `.func` 的体接到 entry 尾部。
// 返回改好的 token 流；`error` 非空 = 有明确不支持的形态（原样返回入参）。
std::vector<Tok> resolve_device_calls(const std::vector<Tok>& in, std::string& error) {
    std::vector<FuncDef> funcs;
    if (!collect_funcs(in, funcs, error) || funcs.empty()) {
        return in;  // 没有 `.func` → 不是 device call
    }
    const FuncDef& f = funcs[0];
    std::vector<Tok> out;
    out.reserve(in.size() + 32);
    int depth = 0;
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i].text == ".func") {
            i = f.close;  // 定义整块跳过（体在 entry 尾重发）
            continue;
        }
        if (handle_brace(in[i], depth, f, in, out) || rewrite_stmt(in, i, f, out, error)) {
            continue;
        }
        out.push_back(in[i]);
    }
    return error.empty() ? out : in;
}

}  // namespace ctxas::codegen
