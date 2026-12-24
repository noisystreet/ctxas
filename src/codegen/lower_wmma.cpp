// `wmma.mma.sync.aligned.row.col.m16n16k16.f32.f32` 的 lowering（2026-12-25，spike/wmma/）。
//
// 实测（ptxas --opt-level=0，语义对照见 `spike/wmma/cmp_sem.py`：我们与 ptxas 的 cubin
// 在真机上 32 线程 × 8 字**逐字相同**）它**不是一条指令**：
//     `WARPSYNC 0xffffffff`  +  **2 条 `HMMA.16816.F32`**
//     HMMA  d0, a0, b0, c0
//     HMMA  d4, a0, b2, c4
//
// 片段 8 个寄存器一组（d/a/b/c 各 8 个），但 HMMA 只认**寄存器的前一半**：
//   · A 只用 a0..a3（a4..a7 是重复值，ptxas 自己把它们 DCE 掉）
//   · B 每条用 2 个：b0,b1 / b2,b3
//   · C/D 每条用 4 个：c0..c3 → d0..d3、c4..c7 → d4..d7
// 而且 HMMA 的每个操作数是一段**连号且对齐**的寄存器组（4 连号 / 2 连号）→
// 交给分配器 `groups_`（`allocate_registers` 里先整段占号）。
#include <string>
#include <vector>

#include "ctxas/sass/instruction.hpp"

#include "lower_internal.hpp"

namespace ctxas::codegen {
namespace lower_detail {

namespace {

// 一个 `{ … }` 里的寄存器名（8 个）→ 名字表。返回 false = 形态不认识。
bool wmma_frag(const std::vector<Token>& t, std::size_t& i, std::size_t end,
               std::vector<std::string>& regs, std::string& why) {
    while (i < end && t[i].text == ",") {
        ++i;  // fragment 之间的分隔逗号
    }
    if (i >= end || t[i].text != "{") {
        why = "wmma.mma 的 fragment 形态不认识：缺左花括号";
        return false;
    }
    std::size_t close = 0;
    if (!collect_vec_regs(t, i, end, regs, close) || regs.size() != 8) {
        why = "wmma.mma 的 fragment 不是 8 个寄存器";
        return false;
    }
    i = close + 1;
    return true;
}

}  // namespace

// 把 4 个 fragment（d / a / b / c）的名字表收集出来。
bool Emitter::wmma_fragments(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                             std::vector<std::vector<std::string>>& names, std::string& why) {
    std::size_t i = begin + 1;
    while (i < end && names.size() < 4) {
        std::vector<std::string> regs;
        if (!wmma_frag(t, i, end, regs, why)) {
            return false;
        }
        names.push_back(regs);
    }
    if (names.size() != 4) {
        why = "wmma.mma 只认 4 个 fragment（d/a/b/c）";
        return false;
    }
    return true;
}

// 4 组名字 → 4 组物理号（d 是写、a/b/c 是读；8 个都记，a4..a7 虽然不用也占着号）。
bool Emitter::wmma_regs(const std::vector<std::vector<std::string>>& names,
                        std::vector<std::vector<int>>& regs, std::string& why) {
    regs.assign(4, std::vector<int>(8, -1));
    for (std::size_t g = 0; g < 4; ++g) {
        for (std::size_t k = 0; k < 8; ++k) {
            const int r = reg_of(names[g][k], why, g == 0);
            if (r < 0) {
                return false;
            }
            regs[g][k] = r;
        }
    }
    return true;
}

// 记 fragment 组（收集遍）：d0..3 / d4..7 / a0..3 / b0,b1 / b2,b3 / c0..3 / c4..7。
bool Emitter::wmma_groups(const std::vector<std::vector<std::string>>& names, std::string& why) {
    static const int kFrag[7] = {0, 0, 1, 2, 2, 3, 3};   // 用第几个 fragment
    static const int kStart[7] = {0, 4, 0, 0, 2, 0, 4};  // 组在片段里的起点
    static const int kLens[7] = {4, 4, 4, 2, 2, 4, 4};
    for (int s = 0; s < 7; ++s) {
        std::vector<std::string> group;
        for (int k = 0; k < kLens[s]; ++k) {
            std::string key;
            int index = 0;
            if (!vreg_key(names[static_cast<std::size_t>(kFrag[s])]
                               [static_cast<std::size_t>(kStart[s] + k)],
                          key, index)) {
                why = "wmma.mma 的 fragment 里有不认识的寄存器";
                return false;
            }
            group.push_back(range_key(key, index));
        }
        groups_.push_back(group);
    }
    return true;
}

bool Emitter::emit_wmma_mma(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    const std::string& head = t[begin].text;
    if (head != "wmma.mma.sync.aligned.row.col.m16n16k16.f32.f32") {
        why = "不支持的 wmma.mma 形态：" + head;
        return false;
    }
    std::vector<std::vector<std::string>> names;
    if (!wmma_fragments(t, begin, end, names, why)) {
        return false;
    }
    std::vector<std::vector<int>> regs;
    if (!wmma_regs(names, regs, why)) {
        return false;
    }
    Insn sync;
    sync.op = Op::Warpsync;
    insns.push_back(sync);
    Insn h1;
    h1.op = Op::Hmma;
    h1.dst = regs[0][0];
    h1.src_tail = regs[1][0];
    h1.src2_reg = regs[2][0];
    h1.rc_reg = regs[3][0];
    insns.push_back(h1);
    Insn h2 = h1;
    h2.dst = regs[0][4];
    h2.src2_reg = regs[2][2];
    h2.rc_reg = regs[3][4];
    insns.push_back(h2);
    if (ranges_ == nullptr) {
        return true;  // 发射遍：组已经在收集遍记过了
    }
    return wmma_groups(names, why);
}

}  // namespace lower_detail
}  // namespace ctxas::codegen
