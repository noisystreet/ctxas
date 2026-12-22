// 最小 codegen：PTX → SASS 指令序列（M2 闭环的前端）。
//
// **支持的子集刻意收得很窄**，只够验证「PTX 进 → cubin 出 → 数值对」这条链：
//   * 单个 `.entry`（多 kernel 留给 M-d）；
//   * 参数为标量（`.u32` / `.u64`），从 `c[0x0][0x160]` 起按大小排布；
//   * 语句只有 4 种：`ld.param.*` / `mov.u32 <imm>` / `st.global.u32` / `ret`。
//
// 不支持的输入**必须明确报错**（带行号），不能静默产出坏代码 —— 汇编器最怕的是
// 「编出来了、但语义不一样」。
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "ctxas/ptx/token.hpp"
#include "ctxas/sass/instruction.hpp"

namespace ctxas::codegen {

struct Lowered {
    std::vector<sass::Insn> insns;
    // 标签 → 指令下标（`%pc = index * 16`）。给 `--labels`（CLI）用：container 里要多符号
    // （`--funcs=`）时得知道 callee 落在 `.text` 的哪个偏移 —— 见 device_call_abi 的
    // `$Lf_<名字>` 标签。
    std::vector<std::pair<std::string, std::size_t>> labels;
    bool ok = false;
    std::string error;  // 含行号
};

// kernel 参数在常量 bank 里的起始偏移。实测（`spike/word3/`、`spike/sass-mem/`）：
// 第 0 个参数在 0x160 —— 0x0..0x15f 是 driver 自己的东西（grid dim / 指针等）。
inline constexpr std::uint32_t kParamBase = 0x160;

// 把 PTX token 流降级成 SASS 序列。失败时 `ok = false` 且 `error` 指出行号与原因。
// 设备调用内联（PTX 级预处理，`src/codegen/inline_calls.cpp`）：把 `call.uni` 的 callee 体
// 抄进调用点（callseq 块整块换掉）。`error` 非空 = 内联不了（外部函数 / 递归 / 有分支的 callee）。
std::vector<Token> inline_device_calls(const std::vector<Token>& tokens, std::string& error);
// device call 的**真 ABI**（内联不了时走这条）：改写成 `%pinK` + `call.abi`/`ret.abi` 合成语句。
std::vector<Token> resolve_device_calls(const std::vector<Token>& tokens, std::string& error);

Lowered lower_entry(const std::vector<Token>& tokens);

}  // namespace ctxas::codegen
