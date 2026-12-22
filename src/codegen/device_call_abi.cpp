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
// 多份 `.func` 定义 / 前向声明 / 嵌套调用（`user → forward_use`）都做；形参：`.b32`、
// ≤8 个，位置 **R(2k)**（k=0 → R0、k=1 → R2、k=2 → R4 …；**跳过 R1（SPL）与 R3（返回地址）**）。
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

// 一个 `.func`：名字、形参名（按声明序）、体 span（`{` … `}`）。
// `is_decl` = 前向声明（`.func … ;`，没有体 —— hacc 会给先声明后定义的函数发一份）。
// `nested` = 体里还有 `call.uni`（`user → forward_use` 那种，要保存自己的返回地址）。
struct FuncDef {
    std::string name;
    std::vector<std::string> params;
    std::vector<std::string> ptypes;  // 形参类型（`.b32` / `.b64` …）
    std::size_t open = 0;
    std::size_t close = 0;
    std::size_t end = 0;  // 这坨 `.func` 的最后一个 token（`;` 或 `}`）
    bool is_decl = false;
    bool nested = false;
    std::string prefix;  // 这个 callee 的 vreg 前缀（`f1_`、`f2_` …）：**每个 callee 各一份**，
                         // 不然两个 callee 的 `%r1` 都变成 `%f_r1` → 撞成同一个 vreg
    int ret_slot = 0;    // nested 才有：自己的返回地址存进 `%f_q<ret_slot>`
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
            out.ptypes.push_back(t[k + 1].text);
            k += 2;
        }
    }
}

// 若 `j` 正指着 `(` 组就跳过它（返回 true）—— `.func` 头里各组是**可选**的。
bool skip_paren_at(const std::vector<Tok>& t, std::size_t& j) {
    if (j >= t.size() || t[j].text != "(") {
        return false;
    }
    j = close_paren(t, j) + 1;
    return true;
}

// `.func` 头之后：找 `{`…`}`（定义）或 `;`（前向声明）。
bool parse_body(const std::vector<Tok>& t, std::size_t j, FuncDef& out) {
    while (j < t.size() && t[j].text != "{" && t[j].text != ";") {
        ++j;
    }
    if (j < t.size() && t[j].text == ";") {
        out.is_decl = true;  // 前向声明：只有原型，没有体
        out.end = j;
        return true;
    }
    if (!open_brace(t, j, out)) {
        return false;
    }
    out.end = out.close;
    return true;
}

// `.func` 之后：可选 `(retval…)` 组 → 函数名 → 可选形参组 → 体。
bool parse_func(const std::vector<Tok>& t, std::size_t i, FuncDef& out) {
    std::size_t j = i + 1;
    skip_paren_at(t, j);  // 可选的返回值组
    if (j >= t.size() || !is_identifier(t[j].text)) {
        return false;
    }
    out.name = t[j].text;
    ++j;
    if (j < t.size() && t[j].text == "(") {  // 形参组
        collect_params(t, j, out);
        j = close_paren(t, j) + 1;
    }
    return parse_body(t, j, out);
}

// 形参表能不能做：只做 `.b32`、个数 ≤8（ABI 侧形参位置 = R(2k)，见 pin_for_param）。
bool params_ok(const FuncDef& f) {
    if (f.params.size() > 8) {
        return false;
    }
    for (const std::string& ty : f.ptypes) {
        if (ty != ".b32" && ty != ".b64") {
            return false;
        }
    }
    return true;
}

// 体里有 `st.param.b64 [func_retval0]` —— 64 位返回值：**还没做**（返回值约定是 R0 一个号）。
bool body_has_retval64(const std::vector<Tok>& t, const FuncDef& f) {
    for (std::size_t k = f.open + 1; k < f.close; ++k) {
        if (t[k].text == "st.param.b64") {
            return true;
        }
    }
    return false;
}

// 体里还有 `call.uni`（嵌套调用）。
bool body_has_call(const std::vector<Tok>& t, const FuncDef& f) {
    for (std::size_t k = f.open + 1; k < f.close; ++k) {
        if (t[k].text == "call.uni" || t[k].text == "call") {
            return true;
        }
    }
    return false;
}

// 嵌套 callee 存自己返回地址的槽（`%<prefix>q<k>`）。
std::string ret_slot_name(const FuncDef& f) {
    return "%" + f.prefix + "q" + std::to_string(f.ret_slot);
}

// `%r7` + 前缀 `f1_` → `%f1_r7`（callee 的寄存器加前缀，别和 caller、也别和别的 callee 撞）；
// `@%p1` 是**一个** token，@ 留着。prefix 为空 = 不改名。
std::string rename_reg(const std::string& s, const std::string& prefix) {
    if (s.empty() || prefix.empty()) {
        return s;
    }
    if (s[0] == '@') {
        return "@" + rename_reg(s.substr(1), prefix);
    }
    return s[0] == '%' ? "%" + prefix + s.substr(1) : s;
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
        const bool wide = t[i].text.find("64") != std::string::npos;
        emit(out, t[i].line,
             {wide ? "mov.b64" : "mov.b32", rename_reg(t[i + 1].text, f.prefix), ",",
              pin_for_param(k), ";"});
        i += 6;
        return true;
    }
    return false;
}

// `st.param.b32 [ func_retval0 ] , %src` → `mov.b32 %pin1 , %src'`（吃 7 个 token）。
bool callee_st_retval(const std::vector<Tok>& t, std::size_t& i, const FuncDef& f,
                      std::vector<Tok>& out) {
    if (t[i].text.rfind("st.param.", 0) != 0 || i + 6 >= t.size() || t[i + 1].text != "[" ||
        bracket_name(t[i + 2].text) != "func_retval0") {
        return false;
    }
    emit(out, t[i].line, {"mov.b32", "%pin1", ",", rename_reg(t[i + 5].text, f.prefix), ";"});
    i += 6;
    return true;
}

// `ret ;` → `mov.b32 %pin3, %pin4;` + `mov.b32 %pin4, 0;` + `ret.abi $Lf_entry;`。
//
// **R3 必须先清零**：真机实测（2026-12-22，4060/sm_89）—— 只做 `mov %pin3, %pin4` 就 RET
// 会 trap（compute-sanitizer：Invalid PC at RET）；补上 `mov.b32 %pin4, 0`（= ptxas -O0 的
// `MOV R3, 0x0`）之后跑通。顺序不能反：先把 R3 抄进 R2，再清 R3。
bool callee_ret(const std::vector<Tok>& t, std::size_t& i, const FuncDef& f,
                std::vector<Tok>& out) {
    if (t[i].text != "ret") {
        return false;
    }
    // 嵌套 callee：自己的返回地址在 `%f_q<k>`（进体时从 R3 抄的）；普通 callee 直接读 R3。
    emit(out, t[i].line,
         {"mov.b32", "%pin3", ",", f.nested ? ret_slot_name(f) : std::string("%pin4"), ";"});
    emit(out, t[i].line, {"mov.b32", "%pin4", ",", "0", ";"});
    emit(out, t[i].line, {"ret.abi", kEntryLabel, ";"});
    return true;
}

// 前置声明：nested callee 的体里也要改 callseq（定义在下面 caller 侧）。
bool rewrite_stmt(const std::vector<Tok>& in, std::size_t& i, const std::vector<FuncDef>& funcs,
                  std::vector<Tok>& out, std::string& error, const std::string& prefix = "");

// 把 callee 的体抄出来（改写成 ABI 形态），前面挂 `$Lf_<名字>:` 标签。
// `nested` 的 callee（体里还有 `call.uni`）：先把**自己的返回地址**（R3）抄进自己的槽
// `%f_q<k>` —— 内层 call 会把 R3 改成它自己的返回地址（ptxas -O0 也是这个套路：内层用
// 另一个寄存器，返回前再搬进 R2）。体里的 callseq 用同一套 caller 改写。
void emit_callee(const std::vector<Tok>& t, const FuncDef& f, const std::vector<FuncDef>& funcs,
                 std::vector<Tok>& out, int line) {
    emit(out, line, {std::string("$Lf_") + f.name + ":"});
    if (f.nested) {
        emit(out, line, {".reg", ".b32", ret_slot_name(f), ";"});
        emit(out, line, {"mov.b32", ret_slot_name(f), ",", "%pin4", ";"});
    }
    for (std::size_t i = f.open + 1; i < f.close; ++i) {
        if (callee_ld_param(t, i, f, out) || callee_st_retval(t, i, f, out) ||
            callee_ret(t, i, f, out)) {
            continue;
        }
        std::string ignored;
        if (f.nested && rewrite_stmt(t, i, funcs, out, ignored, f.prefix)) {
            continue;
        }
        out.push_back(Tok{rename_reg(t[i].text, f.prefix), t[i].line});
    }
}

// ---- caller 侧 ----

// `st.param.b32 [ paramK+0 ] , X ;` → `mov.b32 %pin(2K+1) , X ;`（吃 7 个 token）。
bool caller_st_param(const std::vector<Tok>& in, std::size_t& i, std::vector<Tok>& out,
                     std::string& error, const std::string& prefix) {
    if (in[i].text.rfind("st.param.", 0) != 0 || i + 6 >= in.size() || in[i + 1].text != "[") {
        return false;
    }
    const int idx = param_index(bracket_name(in[i + 2].text));
    if (idx < 0) {
        error = "device call ABI：不支持的 st.param 目标 " + in[i + 2].text;
        return false;
    }
    // 嵌套调用时这几个 token 来自 **callee 的体**：vreg 要按那个 callee 的前缀改名
    // （不然会撞 entry 的同名 vreg —— 例如 entry 的 `%r1` = tid 被当成 user 的形参）。
    const std::string value = rename_reg(in[i + 5].text, prefix);
    // `.b64` 形参占 **两个**号：R(2k)、R(2k+1) —— 发 `mov.b64`（lower 拆两条并钉住高半）。
    const bool wide = in[i].text.find("64") != std::string::npos;
    emit(out, in[i].line,
         {wide ? "mov.b64" : "mov.b32", "%pin" + std::to_string(2 * idx + 1), ",", value, ";"});
    i += 6;
    return true;
}

// `call.uni` 之后 callee 名的下标：返回组 `( retval0 ) ,` 是**可选**的
// （void 调用写作 `call.uni callee, (…)` —— hacc 的 `setv(...)` 就是）。
std::size_t call_name_at(const std::vector<Tok>& in, std::size_t i) {
    std::size_t k = i + 1;
    if (k < in.size() && in[k].text == "(") {
        k = close_paren(in, k) + 1;
        if (k < in.size() && in[k].text == ",") {
            ++k;
        }
    }
    return k;
}

// `call.uni (retval0) , <callee> , (…) ;` → `retaddr.abi %pin4 ;` + `call.abi $Lf_<callee> ;`。
bool caller_call(const std::vector<Tok>& in, std::size_t& i, const std::vector<FuncDef>& funcs,
                 std::vector<Tok>& out, std::string& error) {
    const std::string& head = in[i].text;
    if (head != "call.uni" && head != "call") {
        return false;
    }
    const std::size_t name_at = call_name_at(in, i);
    if (name_at >= in.size()) {
        error = "device call ABI：call.uni 后面没有 callee 名";
        return false;
    }
    const std::string& callee = in[name_at].text;
    bool known = false;
    for (const FuncDef& g : funcs) {
        known = known || g.name == callee;
    }
    if (!known) {
        error = "device call ABI：callee `" + callee + "` 没有 .func 定义";
        return false;
    }
    emit(out, in[i].line, {"retaddr.abi", "%pin4", ";"});
    emit(out, in[i].line, {"call.abi", std::string("$Lf_") + callee, ";"});
    std::size_t j = name_at;
    while (j < in.size() && in[j].text != ";") {
        ++j;  // 实参组整块丢掉
    }
    i = j;
    return true;
}

// `ld.param.<t> %d , [ retval0 ]` → `mov.b32 %d , %pin1 ;`（吃 7 个 token）。
bool caller_ld_retval(const std::vector<Tok>& in, std::size_t& i, std::vector<Tok>& out,
                      const std::string& prefix) {
    if (in[i].text.rfind("ld.param.", 0) != 0 || i + 6 >= in.size() ||
        bracket_name(in[i + 4].text) != "retval0") {
        return false;
    }
    const std::string dst = rename_reg(in[i + 1].text, prefix);
    emit(out, in[i].line, {"mov.b32", dst, ",", "%pin1", ";"});
    i += 6;
    return true;
}

// entry 里的一条语句：三种改写之一，命中返回 true。
bool rewrite_stmt(const std::vector<Tok>& in, std::size_t& i, const std::vector<FuncDef>& funcs,
                  std::vector<Tok>& out, std::string& error, const std::string& prefix) {
    return caller_st_param(in, i, out, error, prefix) || caller_call(in, i, funcs, out, error) ||
           caller_ld_retval(in, i, out, prefix);
}

// `{` / `}`：entry 头那个 `{` 之后补 `$Lf_entry:` 标签 + `%pin<5>` 声明；entry 尾那个
// `}` **之前**把 callee 的体发出去（lower 只扫 entry 的体）。
bool handle_brace(const Tok& tk, int& depth, const std::vector<FuncDef>& funcs,
                  const std::vector<Tok>& in, std::vector<Tok>& out) {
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
        for (const FuncDef& f : funcs) {
            emit_callee(in, f, funcs, out, tk.line);
        }
    }
    return false;
}

// 收集 `.func` **定义**（前向声明跳过）：可以多份（hacc 一份 PTX 里常有 4~5 个）；
// 每个定义仍只支持 ≤2 个形参；体里有 `call.uni` 的标 `nested` 并给一个返回地址槽号。
bool collect_funcs(const std::vector<Tok>& in, std::vector<FuncDef>& funcs, std::string& error) {
    int slots = 0;
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i].text != ".func") {
            continue;
        }
        FuncDef f;
        if (!parse_func(in, i, f)) {
            error = "device call ABI：.func 解析不了";
            return false;
        }
        i = f.end;
        if (f.is_decl) {
            continue;
        }
        if (!params_ok(f)) {
            error = "device call ABI：形参只做了 .b32、≤8 个（" + f.name + "）";
            return false;
        }
        f.prefix = "f" + std::to_string(funcs.size() + 1) + "_";
        if (body_has_retval64(in, f)) {
            error = "device call ABI：64 位返回值还没做（" + f.name + "）";
            return false;
        }
        f.nested = body_has_call(in, f);
        f.ret_slot = f.nested ? ++slots : 0;
        funcs.push_back(f);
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
    std::vector<Tok> out;
    out.reserve(in.size() + 64);
    int depth = 0;
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i].text == ".func") {  // 定义/声明整块跳过（体在 entry 尾重发）
            FuncDef one;
            if (parse_func(in, i, one)) {
                i = one.end;
            }
            continue;
        }
        if (handle_brace(in[i], depth, funcs, in, out) || rewrite_stmt(in, i, funcs, out, error)) {
            continue;
        }
        out.push_back(in[i]);
    }
    return error.empty() ? out : in;
}

}  // namespace ctxas::codegen
