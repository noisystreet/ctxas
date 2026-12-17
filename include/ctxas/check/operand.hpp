#pragma once

#include <vector>

#include "ctxas/check/diagnostic.hpp"
#include "ctxas/ptx/token.hpp"

namespace ctxas {

// 规则 R4：操作数的**个数**与**位宽**。
//
// 两张表都来自 [`../../spike/operand-arity/`](../../spike/operand-arity/) —— hacc 全部真实产物
// 的普查（快照 `arity.txt`），**不凭记忆写**。计划里原写的「`bar.red` 三操作数」就被普查打掉：
// hacc 既产 `bar.red.popc.u32 %r1, 0, %p;`（**3** 个）也产 `bar.red.popc.u32 %r1, %p;`
// （**2** 个，`ia.ptx`），按固定个数写就会误杀自己的产物。
//
// 口径是「**可证明才报错**」：
//   * 个数表按**基础助记符**收「允许的个数集合」（`atom` 3 或 4、`wmma` 2 或 4…）；
//     表外助记符一律放行（普查里没见过 → 不猜）。
//   * 位宽只看能用 `.reg` 声明**证明**的寄存器：未声明 / 同名键声明冲突 / `.pred` → 放行。
//     目的寄存器要求**等于**后缀位宽；源操作数只拦「比后缀窄」——
//     `st.local.u8 [%rd3], %rs1;` 用 `.b16` 寄存器存 u8 是 hacc 的真实形态，等宽硬卡会误杀。
std::vector<Diagnostic> check_operands(const std::vector<Token>& tokens);

}  // namespace ctxas
