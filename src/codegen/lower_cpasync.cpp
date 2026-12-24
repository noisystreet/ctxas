// `cp.async.*` 的 lowering（2026-12-25，spike/cp.async/）。
//
// 实测（ptxas，`e2e_cp_async.ptx` + 探针）：
//   `cp.async.ca.shared.global [d], [s], 16` → **`LDGSTS.E.128 [Rd], [Rs.64]`**
//     · w0 = opcode | Rd<<16 | Rs<<24（byte2 = **共享**地址、byte3 = global 地址）
//     · w1 = 共享偏移 << 12（实测 `LDGSTS.E [R21+0x300], …` → 0x00300000）
//     · w2 = 0x0b921844 + 宽度码（4→0、8→0x200、16→0x400）−（`.cg` → 0x20000，`BYPASS`）
//   `cp.async.commit_group` → **`LDGDEPBAR`**（w1/w2 = 0）
//   `cp.async.wait_group N` → **`DEPBAR.LE SB0, N`**（w1 = 0x8000 | N<<6）
//
// 它是**异步**的：写共享内存、不写寄存器 → 不进 scoreboard（等候靠 PTX 里那两条显式指令）。
#include <string>
#include <vector>

#include "ctxas/sass/instruction.hpp"

#include "lower_internal.hpp"

namespace ctxas::codegen {
namespace lower_detail {

namespace {

// 语句里的两个 `[ … ]` 操作数 + 宽度（最后一个非括号 token）。
bool cp_async_operands(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::vector<std::string>& addrs, std::uint32_t& bytes, std::string& why) {
    std::string size_tok;
    for (std::size_t i = begin + 1; i < end; ++i) {
        if (t[i].text == "[" && i + 2 < end && t[i + 2].text == "]") {
            addrs.push_back(t[i + 1].text);
            i += 2;
            continue;
        }
        if (t[i].text != ",") {
            size_tok = t[i].text;
        }
    }
    if (addrs.size() != 2 || !parse_u32(size_tok, bytes)) {
        why = "cp.async 的操作数形态不认识";
        return false;
    }
    return true;
}

}  // namespace

bool Emitter::cp_async_ldgsts(const std::vector<std::string>& addrs, std::uint32_t bytes,
                              bool bypass, std::string& why) {
    std::string shared;
    std::uint32_t shared_off = 0;
    std::string global;
    std::uint32_t global_off = 0;
    if (!parse_addr_tok(addrs[0], shared, shared_off) ||
        !parse_addr_tok(addrs[1], global, global_off)) {
        why = "cp.async 的地址形态不认识";
        return false;
    }
    if (global_off != 0) {
        why = "cp.async 的 global 地址不支持偏移（LDGSTS 没这个立即数槽）";
        return false;
    }
    Insn insn;
    insn.op = Op::Ldgsts;
    insn.dst = reg_of(shared, why);       // byte2 = 共享地址
    insn.addr_reg = reg_of(global, why);  // byte3 = global 地址
    if (insn.dst < 0 || insn.addr_reg < 0) {
        return false;
    }
    insn.imm = shared_off;
    insn.cp_bytes = static_cast<std::uint8_t>(bytes);
    insn.cp_bypass = bypass;
    insns.push_back(insn);
    return true;
}

bool Emitter::cp_async_copy(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            const std::string& head, std::string& why) {
    const bool bypass = head == "cp.async.cg.shared.global";
    if (!bypass && head != "cp.async.ca.shared.global") {
        why = "不支持的 cp.async 形态：" + head;
        return false;
    }
    std::vector<std::string> addrs;
    std::uint32_t bytes = 0;
    if (!cp_async_operands(t, begin, end, addrs, bytes, why)) {
        return false;
    }
    if (bytes != 4 && bytes != 8 && bytes != 16) {
        why = "cp.async 的宽度只认 4 / 8 / 16：" + std::to_string(bytes);
        return false;
    }
    return cp_async_ldgsts(addrs, bytes, bypass, why);
}

bool Emitter::emit_cp_async(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    const std::string& head = t[begin].text;
    if (head == "cp.async.commit_group") {
        Insn insn;
        insn.op = Op::Ldgdbar;
        insns.push_back(insn);
        return true;
    }
    if (head == "cp.async.wait_group") {
        std::uint32_t n = 0;
        if (end < begin + 2 || !parse_u32(t[begin + 1].text, n)) {
            why = "cp.async.wait_group 的形态不认识";
            return false;
        }
        Insn insn;
        insn.op = Op::Depbar;
        insn.imm = n;
        insns.push_back(insn);
        return true;
    }
    return cp_async_copy(t, begin, end, head, why);
}

}  // namespace lower_detail
}  // namespace ctxas::codegen
