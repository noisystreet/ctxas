#pragma once

#include <vector>

#include "ctxas/check/diagnostic.hpp"
#include "ctxas/ptx/token.hpp"

namespace ctxas {

// 规则 R3：语句位置的**基础助记符**必须在「hacc 产出指令表」里，否则报未知指令。
//
// 表不是凭记忆列的，而是 `spike/instruction-set/collect_mnemonics.py` 对 hacc 的
// 98 个真实 PTX 产物统计出来的（快照在 `spike/instruction-set/mnemonics.txt`）。
// 这与「不承诺通用 PTX」一致：第三方 PTX 用了别的指令，这里就是**该**报错。
//
// **只管基础名**（`ld.global.nc.f32` 的基础名是 `ld`）：修饰符链的组合是开放的，
// 没有可核对的表，硬做只会误杀。所以拼错修饰符（`ld.globle`）这条规则抓不到 ——
// 那种错在 hacc 侧几乎都是「内建名写错」，会退化成 `.extern .func`，由 R1 接住。
//
// hacc 新增能力产出新助记符时：把样本加进 `tests/cases/`、重跑统计脚本、扩表。
std::vector<Diagnostic> check_mnemonics(const std::vector<Token>& tokens);

}  // namespace ctxas
