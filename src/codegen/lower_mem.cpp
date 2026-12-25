// ctxas lower —— 访存族（`ld.*` / `st.*` / `ld.param` / `bar.sync` / `emit_load` / `emit_store`）
//
// 定义在 `ctxas::codegen::lower_detail`（声明见 `lower_internal.hpp`；原 lower.cpp
// 搬来，逻辑未改）。
#include "codegen/lower_internal.hpp"

#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ctxas::codegen::lower_detail {

// 解析访存地址 token：`%rd1` 或 `%rd1+4`（PTX 的 `[%rd1+4]` 形态）。
// 返回 false = 不是这两种形态（不猜）。
// 为什么需要：hacc 产物里有 `st.global.u32 [%rd1+4], %r9` 这种带偏移的地址
// （`%rd1+4` 被 tokenize 成一个 token —— `+` 不是结构字符）。
// 也用于 `ld.param.u32 %r, [dim3_kernel_param_0+8]`（struct 字段）。
bool parse_addr_tok(const std::string& tok, std::string& reg_tok, std::uint32_t& offset) {
    offset = 0;
    const std::size_t plus = tok.find('+');
    if (plus == std::string::npos) {
        reg_tok = tok;
        return true;
    }
    reg_tok = tok.substr(0, plus);
    const std::string off = tok.substr(plus + 1);
    if (off.empty()) {
        return false;
    }
    offset = static_cast<std::uint32_t>(std::strtoul(off.c_str(), nullptr, 0));
    return true;
}

// 向量加载的 lane 数（`ld.param.v4.f32` → 4、`v2.u32` → 2）。0 = 不认识。
int vec_lanes(const std::string& type) {
    if (type == "ld.param.v4.f32") {
        return 4;
    }
    if (type == "ld.param.v2.u32") {
        return 2;
    }
    return 0;
}

// 从 `{` 到 `}` 之间收集寄存器名（跳过 `,` / `{`）。返回 false = 没找到 `}`。
bool collect_vec_regs(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                      std::vector<std::string>& dsts, std::size_t& close) {
    close = 0;
    for (std::size_t i = begin; i < end; ++i) {
        if (t[i].text == "}") {
            close = i;
            break;
        }
    }
    if (close == 0) {
        return false;
    }
    for (std::size_t i = begin + 1; i < close; ++i) {
        if (t[i].text != "," && t[i].text != "{") {
            dsts.push_back(t[i].text);
        }
    }
    return true;
}

// 向量加载：`ld.param.v4.f32 {%f1,%f2,%f3,%f4}, [name]` → 4 条 MOV（ptxas 实测：
// 展开成 `MOV Rd, c[0x0][off+k*4]`，**不需要新指令**）。
// token 形态：`ld.param.v4.f32` `{` `%f1` `,` `%f2` `,` `%f3` `,` `%f4` `}` `,` `[` `name` `]`
// 返回 false = 形态不认识。
bool Emitter::emit_ld_param_vec(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                                std::string& why) {
    const std::string& type = t[begin].text;
    const int lanes = vec_lanes(type);
    if (lanes == 0) {
        why = "不支持的向量 ld.param：" + type;
        return false;
    }
    std::vector<std::string> dsts;
    std::size_t close = 0;
    if (!collect_vec_regs(t, begin, end, dsts, close)) {
        why = "ld.param 向量形态不认识：" + type;
        return false;
    }
    if (close + 3 >= end || t[close + 2].text != "[") {
        why = "ld.param 向量形态不认识：" + type;
        return false;
    }
    // `[` 后面是参数名（可能带 +off）
    std::string name;
    std::uint32_t field_off = 0;
    if (!parse_addr_tok(t[close + 3].text, name, field_off)) {
        why = "ld.param 向量的地址形态不认识：" + t[close + 3].text;
        return false;
    }
    const Param* p = find_param(params_, name);
    if (p == nullptr) {
        why = "未知参数：" + name;
        return false;
    }
    if (static_cast<int>(dsts.size()) != lanes) {
        why = "ld.param 向量的寄存器个数不对：" + type;
        return false;
    }
    const std::uint32_t base_off = p->offset + field_off;
    for (int k = 0; k < lanes; ++k) {
        const int reg = reg_of(dsts[static_cast<std::size_t>(k)], why, true);
        if (reg < 0) {
            return false;
        }
        Insn insn;
        insn.op = Op::MovConst;
        insn.dst = reg;
        insn.imm = base_off + static_cast<std::uint32_t>(k * 4);
        insn.imm_is_const = true;
        insns.push_back(insn);
    }
    return true;
}

// `ld.param.u64 %rd1, [k_param_0]` → 两条 MOV（低/高 32 位）。
// 参数名可以带偏移（struct 字段）：`[dim3_kernel_param_0+8]` ——
// 偏移进 `p->offset` 之上（`parse_addr_tok` 拆 `name+off`）。
bool Emitter::emit_ld_param(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    if (end < begin + 5) {
        why = "ld.param 形态不认识";
        return false;
    }
    const std::string& dst = t[begin + 1].text;
    // `[name]` 或 `[name+off]`（struct 字段）
    std::string name;
    std::uint32_t field_off = 0;
    if (!parse_addr_tok(t[begin + 4].text, name, field_off)) {
        why = "ld.param 的地址形态不认识：" + t[begin + 4].text;
        return false;
    }
    const Param* p = find_param(params_, name);
    if (p == nullptr) {
        why = "未知参数：" + name;
        return false;
    }
    const int reg = reg_of(dst, why, true);
    if (reg < 0) {
        return false;
    }
    const std::uint32_t base_off = p->offset + field_off;
    const std::string& type = t[begin].text;
    if (type == "ld.param.u64") {
        if (p->bytes != 8) {
            why = "参数 " + name + " 不是 64 位";
            return false;
        }
        // 64 位参数占两个连续的 32 位寄存器（`[R2.64]` 是 R2:R3）。
        for (int half = 0; half < 2; ++half) {
            Insn insn;
            insn.op = Op::MovConst;
            insn.dst = reg + half;
            insn.imm = base_off + static_cast<std::uint32_t>(half * 4);
            insn.imm_is_const = true;
            insns.push_back(insn);
        }
        return true;
    }
    // `ld.param.f32` 与 `.u32` 走同一条：实测 ptxas 就是发 MOV Rd, c[0x0][off]，
    // MOV 不区分浮点/整型。
    if (type == "ld.param.u32" || type == "ld.param.f32") {
        Insn insn;
        insn.op = Op::ImadMovConst;
        insn.dst = reg;
        insn.imm = base_off;
        insn.imm_is_const = true;
        insns.push_back(insn);
        return true;
    }
    why = "不支持的 ld 类型：" + type;
    return false;
}

// `st.global.u32 [%rd1], %r1` → STG.E [Rn.64], Rm
// 地址可以是 `[%rd1]` 或 `[%rd1+4]`（偏移进 `insn.imm`，编码器存原值不 <<6）。
bool Emitter::emit_st_global(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                             std::string& why) {
    if (has_64bit_type(t[begin].text)) {
        why = "不支持的 64 位存储：" + t[begin].text + "（STG.E 只发 32 位宽，先不编）";
        return false;
    }
    if (end < begin + 6) {
        why = "st.global 形态不认识";
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 2].text, addr_tok, offset)) {
        why = "st.global 的地址形态不认识：" + t[begin + 2].text;
        return false;
    }
    const int addr_reg = reg_of(addr_tok, why);
    if (addr_reg < 0) {
        return false;
    }
    const int value_reg = reg_of(t[begin + 5].text, why);
    if (value_reg < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::StgE;
    insn.dst = value_reg;
    insn.addr_reg = addr_reg;
    insn.imm = offset;
    insn.width = t[begin].text == "st.global.u8" ? MemWidth::U8 : MemWidth::U32;
    insns.push_back(insn);
    return true;
}

// `st.u32 [%rd3], %r2`（**generic** store，没有 `.global`/`.shared` 状态空间）→ `ST.E [Rn.64],
// Rm`。 真机/字节实测（spike/st-generic/，2026-12-22）：`ST.E` 与 `STG.E` **只差 opcode 1**
// （0x7985 vs 0x7986），word1/word2 完全一样（w2 都是 0x0c101904）。
// hacc 的 `setv(int*, idx, v)` 里 `p[idx] = v` 就是这个形态（指针直接来自 `ld.param.u64`，
// 没有 cvta）→ 早先报「不支持的存储：st.u32」。
// 只认 `st.u32` / `st.b32` 一档（hacc 产物里的实际形态）；别的 `st.*` 仍走各自的前缀。
bool Emitter::emit_st_generic(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                              std::string& why) {
    if (t[begin].text != "st.u32" && t[begin].text != "st.b32") {
        why = "不支持的存储：" + t[begin].text;
        return false;
    }
    if (end < begin + 6) {
        why = "st 形态不认识";
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 2].text, addr_tok, offset)) {
        why = "st 的地址形态不认识：" + t[begin + 2].text;
        return false;
    }
    const int addr_reg = reg_of(addr_tok, why);
    if (addr_reg < 0) {
        return false;
    }
    const int value_reg = reg_of(t[begin + 5].text, why);
    if (value_reg < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::StE;
    insn.dst = value_reg;
    insn.addr_reg = addr_reg;
    insn.imm = offset;
    insn.width = MemWidth::U32;
    insns.push_back(insn);
    return true;
}

// shared 地址 token → (addr_reg, offset)：**符号名**直接给偏移（addr_reg = RZ，
// `STS [0x8], R0`，spike/shared-symbol/），寄存器名走 reg_of。三处共用（st.shared /
// ld.shared / ld.shared.v*）—— 抽出来后 emit_ld_shared_vec 的 CCN 才回到门限内。
bool Emitter::shared_addr(const std::string& tok, int& addr_reg, std::uint32_t& offset,
                          std::string& why) {
    addr_reg = sass::kRz;
    const auto sym = shared_offsets_.find(tok);
    if (sym != shared_offsets_.end()) {
        offset += sym->second;
        return true;
    }
    addr_reg = reg_of(tok, why);
    return addr_reg >= 0;
}

// shared 访存的宽度档（`st.shared.<类型>` / `ld.shared.<类型>`）。
// 只认语料里真出现过的（spike/lowcost-batch/）：
//   u32/f32/b32/s32 → U32（不产宽度位）、b16/u16 → U16、u64/b64 → U64。
// 别的宽度明确报错，不猜。
// 目的 vreg 是不是 64 位（`%rd<N>`）？—— 32 位 load 落进 64 位寄存器才要补高半；
// 落进 32 位寄存器（`%rN`）时补高半会写到**邻居**上。
bool Emitter::dst_is_64(const std::string& tok) const {
    std::string key;
    int index = 0;
    if (!split_vreg(tok, key, index)) {
        return false;
    }
    const auto it = regs_.find(key);
    return it != regs_.end() && it->second.bits == 64;
}

// local（`st.local` / `ld.local`）的宽度表：`.u8/.s8` → U8、`.b16/.u16/.s16` → U16、
// 32 位档 → U32（`.b16` 那档是 2026-12-25 加的：`%rs<N>` 16 位寄存器）。
bool local_width_of(const std::string& head, MemWidth& out) {
    static const std::pair<const char*, MemWidth> kTable[] = {
        {".u8", MemWidth::U8},   {".s8", MemWidth::U8},   {".b16", MemWidth::U16},
        {".u16", MemWidth::U16}, {".s16", MemWidth::U16}, {".u32", MemWidth::U32},
        {".f32", MemWidth::U32}, {".b32", MemWidth::U32}, {".s32", MemWidth::U32},
    };
    const std::size_t dot = head.rfind('.');
    if (dot == std::string::npos) {
        return false;
    }
    const std::string tail = head.substr(dot);
    for (const auto& [name, w] : kTable) {
        if (tail == name) {
            out = w;
            return true;
        }
    }
    return false;
}

bool shared_width_of(const std::string& head, MemWidth& out) {
    static const std::pair<const char*, MemWidth> kTable[] = {
        {".u32", MemWidth::U32}, {".f32", MemWidth::U32}, {".b32", MemWidth::U32},
        {".s32", MemWidth::U32}, {".b16", MemWidth::U16}, {".u16", MemWidth::U16},
        {".u64", MemWidth::U64}, {".b64", MemWidth::U64},
    };
    const std::size_t dot = head.rfind('.');
    if (dot == std::string::npos) {
        return false;
    }
    const std::string tail = head.substr(dot);
    for (const auto& [name, w] : kTable) {
        if (tail == name) {
            out = w;
            return true;
        }
    }
    return false;
}

// `st.shared.u32 [%rd5], %r1` → `STS [Rn.64], Rm`
// 字段布局与 STG 同构（spike/sass-shared/）：数据寄存器在 w1.low8、地址 w0.byte3、
// 偏移 w1.hi24（存原值）。w2 是 0x00004800（不是 STG 的 0x0c101904）。
// 地址可以是寄存器（`[%rd5]`）或 **shared 符号名**（`[__shared_A_$_0]`）——
// 后者直接给偏移（`addr_reg = RZ`，`imm = 偏移`）：ptxas 编成 `STS [0x8], R0`。
// 宽度档（u32/f32、b16/u16、u64）都在 `shared_width_of` 里；别的宽度明确报错，不猜。
bool Emitter::emit_st_shared(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                             std::string& why) {
    MemWidth width = MemWidth::U32;
    if (!shared_width_of(t[begin].text, width)) {
        why = "不支持的 st.shared 类型：" + t[begin].text;
        return false;
    }
    if (end < begin + 6) {
        why = "st.shared 形态不认识";
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 2].text, addr_tok, offset)) {
        why = "st.shared 的地址形态不认识：" + t[begin + 2].text;
        return false;
    }
    int addr_reg = sass::kRz;
    if (!shared_addr(addr_tok, addr_reg, offset, why)) {
        return false;
    }
    const int value_reg = reg_of(t[begin + 5].text, why);
    if (value_reg < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::StsE;
    insn.dst = value_reg;
    insn.addr_reg = addr_reg;
    insn.imm = offset;
    insn.width = width;
    insns.push_back(insn);
    return true;
}

// `st.local.u32 [%rd2], %r2` → `STL [Rn], Rm`（2026-12-19）。
// 与 st.shared 同构（都是 mem 家族）：数据在 w1.low8、偏移在 w1.hi24、地址在 w0.byte3。
// 宽度只认 u32/f32/b32/s32（→ U32）与 u8（→ U8）；别的明确报错。
bool Emitter::emit_st_local(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    const std::string& head = t[begin].text;
    if (end < begin + 6) {
        why = "st.local 形态不认识";
        return false;
    }
    MemWidth width = MemWidth::U32;
    if (!local_width_of(head, width)) {
        why = "不支持的 st.local 类型：" + head;
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 2].text, addr_tok, offset)) {
        why = "st.local 的地址形态不认识：" + t[begin + 2].text;
        return false;
    }
    const int addr_reg = reg_of(addr_tok, why);
    if (addr_reg < 0) {
        return false;
    }
    const int value_reg = reg_of(t[begin + 5].text, why);
    if (value_reg < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::StlE;
    insn.dst = value_reg;
    insn.addr_reg = addr_reg;
    insn.imm = offset;
    insn.width = width;
    insns.push_back(insn);
    return true;
}

// `ld.local.u32 %r3, [%rd2]` → `LDL Rd, [Rn]`（目的在 w0.byte2，与 LDG/LDS 同构）。
bool Emitter::emit_ld_local(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    const std::string& head = t[begin].text;
    if (end < begin + 6) {
        why = "ld.local 形态不认识";
        return false;
    }
    MemWidth width = MemWidth::U32;
    if (!local_width_of(head, width)) {
        why = "不支持的 ld.local 类型：" + head;
        return false;
    }
    const int dst_reg = reg_of(t[begin + 1].text, why, true);
    if (dst_reg < 0) {
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 4].text, addr_tok, offset)) {
        why = "ld.local 的地址形态不认识：" + t[begin + 4].text;
        return false;
    }
    const int addr_reg = reg_of(addr_tok, why);
    if (addr_reg < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::LdlE;
    insn.dst = dst_reg;
    insn.addr_reg = addr_reg;
    insn.imm = offset;
    insn.width = width;
    insns.push_back(insn);
    if (head == "ld.local.s32" && dst_is_64(t[begin + 1].text)) {
        // `ld.local.s32 %rdN, [..]`（LLVM 把 int 落进 64 位寄存器）→ 高半 = 符号扩展。
        // 与 `ld.s32`（generic）同一条 SHF.R.S32.HI；不补的话高半是垃圾 → `setp.gt.s64` 乱跳。
        // ⚠️ 只有 dst 是 **64 位 vreg** 才补：`ld.local.s32 %rN` 是 32 位，写 r+1 会踩邻居。
        Insn hi;
        hi.op = Op::ShfRImm;
        hi.dst = dst_reg + 1;
        hi.src_tail = sass::kRz;  // `.HI` 形态：byte3 恒 RZ
        hi.imm = 31;
        hi.rc_reg = dst_reg;
        insns.push_back(hi);
    }
    return true;
}

// `st.*` / `bar.*` 的分派：global（STG.E）/ shared（STS）/ local（STL）/ barrier（BAR.SYNC）。
// 抽出来压 emit_stmt 的 CCN。
bool Emitter::emit_store(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                         std::size_t end, std::string& why) {
    // 前缀 → 处理函数（**加一条 = 加一行**）。
    using Fn = bool (Emitter::*)(const std::vector<Token>&, std::size_t, std::size_t, std::string&);
    static const std::pair<const char*, Fn> kTable[] = {
        {"st.global", &Emitter::emit_st_global},
        {"st.shared", &Emitter::emit_st_shared},
        {"st.local", &Emitter::emit_st_local},
        {"st.", &Emitter::emit_st_generic},  // generic（`st.u32`）—— 放在三个具体前缀之后
        {"bar.", &Emitter::emit_bar_sync},
    };
    for (const auto& [prefix, fn] : kTable) {
        if (head.rfind(prefix, 0) == 0) {
            return (this->*fn)(t, begin, end, why);
        }
    }
    why = "不支持的存储：" + head;
    return false;
}

// `ld.shared.u32 %r4, [%rd8]` → `LDS Rd, [Rn.64]`
// 与 LDG 同构：目的寄存器在 w0.byte2（不是 w1.low8）、偏移 w1.hi24。
// 只认 u32 一档；别的宽度明确报错。
// 向量头 → lane 数（`ld.shared.v2.f32` → 2、`v4.f32` → 4；别的 0）。
int shared_vec_lanes(const std::string& head) {
    static const std::pair<const char*, int> kTable[] = {
        {"ld.shared.v2.f32", 2},
        {"ld.shared.v4.f32", 4},
    };
    for (const auto& [name, lanes] : kTable) {
        if (head == name) {
            return lanes;
        }
    }
    return 0;
}

// 向量 ld.shared 的尾部：`{ %f1, %f2 }` `,` `[` addr `]`。
bool parse_shared_vec(const std::vector<Token>& t, std::size_t begin, std::size_t end, int lanes,
                      std::vector<std::string>& dsts, std::string& addr_tok) {
    std::size_t close = 0;
    if (!collect_vec_regs(t, begin, end, dsts, close)) {
        return false;
    }
    if (close + 3 >= end || t[close + 2].text != "[" || static_cast<int>(dsts.size()) != lanes) {
        return false;
    }
    addr_tok = t[close + 3].text;
    return true;
}

// `ld.shared.v2.f32 {%f9, %f10}, [%rd30]` / `v4` → **展开成 N 条 `LDS`**（偏移 +0/+4/…）。
// 不打包成 `LDS.64` / `LDS.128`：那要求目的寄存器**连续且对齐**（.128 要 4 个一组），
// 而 ctxas 的分配器只保证 64 位成对 —— 与 `ld.param.v4.f32` 展开成 4 条 MOV 同一个路子。
bool Emitter::emit_ld_shared_vec(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                                 std::string& why) {
    const std::string& head = t[begin].text;
    const int lanes = shared_vec_lanes(head);
    if (lanes == 0) {
        why = "不支持的 ld.shared 向量形态：" + head;
        return false;
    }
    std::vector<std::string> dsts;
    std::string addr_tok;
    if (!parse_shared_vec(t, begin, end, lanes, dsts, addr_tok)) {
        why = "ld.shared 向量形态不认识：" + head;
        return false;
    }
    std::uint32_t offset = 0;
    std::string reg_tok;
    // ⚠️ 入参与出参**不能是同一个 string**：parse_addr_tok 会先把 reg_tok 写成前半段，
    // 之后再用 tok.substr(plus+1) 取偏移 —— 同一个对象就变成「在 5 字符串上 substr(6)」→
    // std::out_of_range（sweep 到 `ld.shared.v4.f32 … [%rd58+-8]` 时炸过）。
    if (!parse_addr_tok(addr_tok, reg_tok, offset)) {
        why = "ld.shared 向量的地址形态不认识：" + addr_tok;
        return false;
    }
    int addr_reg = sass::kRz;
    if (!shared_addr(reg_tok, addr_reg, offset, why)) {
        return false;
    }
    for (int k = 0; k < lanes; ++k) {
        Insn insn;
        insn.op = Op::LdsE;
        insn.dst = reg_of(dsts[static_cast<std::size_t>(k)], why, true);
        if (insn.dst < 0) {
            return false;
        }
        insn.addr_reg = addr_reg;
        insn.imm = offset + static_cast<std::uint32_t>(k * 4);
        insn.width = MemWidth::U32;
        insns.push_back(insn);
    }
    return true;
}

bool Emitter::emit_ld_shared(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                             std::string& why) {
    const std::string& head = t[begin].text;
    if (head.rfind("ld.shared.v", 0) == 0) {
        return emit_ld_shared_vec(t, begin, end, why);
    }
    MemWidth width = MemWidth::U32;
    if (!shared_width_of(head, width)) {
        why = "不支持的 ld.shared 类型：" + head;
        return false;
    }
    if (end < begin + 6) {
        why = "ld.shared 形态不认识";
        return false;
    }
    const int dst_reg = reg_of(t[begin + 1].text, why, true);
    if (dst_reg < 0) {
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 4].text, addr_tok, offset)) {
        why = "ld.shared 的地址形态不认识：" + t[begin + 4].text;
        return false;
    }
    int addr_reg = sass::kRz;
    if (!shared_addr(addr_tok, addr_reg, offset, why)) {
        return false;
    }
    Insn insn;
    insn.op = Op::LdsE;
    insn.dst = dst_reg;
    insn.addr_reg = addr_reg;
    insn.imm = offset;
    insn.width = width;
    insns.push_back(insn);
    return true;
}

// `bar.sync 0;` → `BAR.SYNC.DEFER_BLOCKING 0x0`
// 编码依据 spike/sass-bar/：opcode 0x7b1d、barrier 编号在 w1 bit22、w2 = 0x00010000。
// 只认 `bar.sync N`（单操作数）；`bar.sync N, M` / `bar.red` 等变体明确报错。
bool Emitter::emit_bar_sync(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    if (t[begin].text != "bar.sync") {
        why = "不支持的 bar 形态：" + t[begin].text + "（只做了 bar.sync N）";
        return false;
    }
    // token 形态：`bar.sync` `0` `;` → begin+1 是编号
    if (end < begin + 2) {
        why = "bar.sync 形态不认识";
        return false;
    }
    std::uint32_t barrier = 0;
    if (!parse_u32(t[begin + 1].text, barrier)) {
        why = "bar.sync 的编号不是数字：" + t[begin + 1].text;
        return false;
    }
    Insn insn;
    insn.op = Op::BarSync;
    insn.imm = barrier;
    insns.push_back(insn);
    return true;
}

bool Emitter::emit_load(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                        std::size_t end, std::string& why) {
    if (head.rfind("cvta.", 0) == 0) {
        // 认四族（to.global / shared / local / to.local）—— SASS 里**都没有指令**
        // （ptxas 折掉，spike/cvta/）→ 记别名。别的形态明确报错，不猜。
        // 留在这里而不是进表：报错文案不同（覆盖率按第一条错误归类，改文案会改统计）。
        if (head == "cvta.shared.u64") {
            return emit_cvta_shared(t, begin, end, why);  // shared 偏移 → generic（要加基址）
        }
        if (!is_cvta_alias(head)) {
            why = "不支持的 cvta 形态：" + head;
            return false;
        }
        return emit_cvta_alias(t, begin, end, why);
    }
    if (is_mov_head(head)) {
        return emit_mov(t, begin, end, why);
    }
    // 前缀 → 处理函数（**加一条 = 加一行**；`ld.param.v*` 必须排在兜底的 `emit_ld_param` 前）。
    using Fn = bool (Emitter::*)(const std::vector<Token>&, std::size_t, std::size_t, std::string&);
    static const std::pair<const char*, Fn> kTable[] = {
        {"ld.const.", &Emitter::emit_ld_const},
        {"ld.global.", &Emitter::emit_ld_global},
        {"ld.shared.", &Emitter::emit_ld_shared},
        {"ld.local.", &Emitter::emit_ld_local},
        {"ld.param.v", &Emitter::emit_ld_param_vec},
        // generic load（`ld.u32` / `ld.f32` / `ld.s32`，没有状态空间）—— 排在具体前缀之后。
        {"ld.u32", &Emitter::emit_ld_generic},
        {"ld.f32", &Emitter::emit_ld_generic},
        {"ld.s32", &Emitter::emit_ld_generic},
    };
    for (const auto& [prefix, fn] : kTable) {
        if (head.rfind(prefix, 0) == 0) {
            return (this->*fn)(t, begin, end, why);
        }
    }
    return emit_ld_param(t, begin, end, why);
}

// 认的 `ld.global` 形态（查表）：u32 / f32 与只读档 `.nc.u32` / `.nc.f32`。
// `.nc` → `LDG.E.CONSTANT`（同 opcode，w2 多 bit15；spike/lowcost-batch/）。
bool is_ldg_head(const std::string& head) {
    static const char* const kTable[] = {"ld.global.u32", "ld.global.f32", "ld.global.nc.u32",
                                         "ld.global.nc.f32"};
    for (const char* name : kTable) {
        if (head == name) {
            return true;
        }
    }
    return false;
}

// `ld.global.u32 %r1, [%rd2]` → `LDG.E R1, [R2.64]`（f32 同形，位模式而已）。
// u32/f32 两档 —— 这是 hacc 产物里的实际形态（56 + 33 次）。
// 地址可以是 `[%rd2]` 或 `[%rd2+4]`（偏移进 `insn.imm`）。
// 编码依据：`tests/golden/sass/ldg_e_u32_off0.txt`（ptxas 实测）。
bool Emitter::emit_ld_global(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                             std::string& why) {
    const std::string& head = t[begin].text;
    if (!is_ldg_head(head)) {
        why = "不支持的 ld.global 类型：" + head;
        return false;
    }
    // token 形态：name, dst, ',', '[', addr, ']'
    if (end - begin != 6 || t[begin + 3].text != "[" || t[begin + 5].text != "]") {
        why = "ld.global 形态不认识：" + head;
        return false;
    }
    Insn insn;
    insn.op = Op::LdgE;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 4].text, addr_tok, offset)) {
        why = "ld.global 的地址形态不认识：" + t[begin + 4].text;
        return false;
    }
    insn.addr_reg = reg_of(addr_tok, why);
    if (insn.addr_reg < 0) {
        return false;
    }
    insn.imm = offset;
    insn.ldg_constant = head.rfind("ld.global.nc.", 0) == 0;
    insns.push_back(insn);
    return true;
}

// `ld.u32 %r1, [%rd1]` / `ld.f32 %f2, [%rd14]` / `ld.s32 %rd9, [%rd1]` —— **generic load**
// （没写状态空间的任务）：`LD.E Rd, [Ra.64]`（opcode 0x7980、w2
// 0x0c101900，spike/lowcost-batch/）。 `ld.s32` 的**目的是 64 位**（`%rd9`）→
// 低半装值、高半符号扩展 （`SHF.R.S32.HI Rd+1, RZ, 0x1f, Rd`，与 `cvt.s64.s32` 同一条）。
bool Emitter::emit_ld_generic(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                              std::string& why) {
    const std::string& head = t[begin].text;
    if (end - begin != 6 || t[begin + 3].text != "[" || t[begin + 5].text != "]") {
        why = "ld 形态不认识：" + head;
        return false;
    }
    const int dst = reg_of(t[begin + 1].text, why, true);
    if (dst < 0) {
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 4].text, addr_tok, offset)) {
        why = "ld 的地址形态不认识：" + t[begin + 4].text;
        return false;
    }
    const int addr = reg_of(addr_tok, why);
    if (addr < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::LdE;
    insn.dst = dst;
    insn.addr_reg = addr;
    insn.imm = offset;
    insns.push_back(insn);
    if (head == "ld.s32") {
        Insn hi;
        hi.op = Op::ShfRImm;
        hi.dst = dst + 1;
        hi.src_tail = sass::kRz;  // `.HI` 形态：byte3 恒 RZ
        hi.imm = 31;
        hi.rc_reg = dst;  // 被移位的源 = 刚读进低半的那个号
        insns.push_back(hi);
    }
    return true;
}

// `.const` 变量名 → `.nv.constant3` 里的字节偏移（按声明顺序、按 align 对齐）。
// 形态：`.visible .const .align 4 .f32 c_scale;`（hacc 的 `e2e_const_mem`）。
std::map<std::string, std::uint32_t> collect_const_offsets(const std::vector<Token>& tokens) {
    std::map<std::string, std::uint32_t> out;
    std::uint32_t offset = 0;
    for (std::size_t i = 0; i + 3 < tokens.size(); ++i) {
        if (tokens[i].text != ".const") {
            continue;
        }
        std::size_t j = i + 1;
        int align = 1;
        j = skip_align(tokens, j, tokens.size(), align);
        const std::string& name = tokens[j + 1].text;  // 类型之后的标识符
        if (name.empty() || name[0] == '.' || !is_identifier(name)) {
            continue;
        }
        if (align > 1 && (offset % static_cast<std::uint32_t>(align)) != 0) {
            offset +=
                static_cast<std::uint32_t>(align) - (offset % static_cast<std::uint32_t>(align));
        }
        out[name] = offset;
        offset += 4;  // hacc 的 `.const` 都是 4 字节标量
    }
    return out;
}

// `ld.const.f32 %f2, [c_scale]` → `MOV Rd, c[0x3][offset]`。
// 依据 `spike/cubin-global/` §1：`.const` 落在 `.nv.constant3`（无重定位）；bank 字段
// 就是 3<<22（`encode.cpp: const_bank_field`）—— 实测 ptxas 的 `FMUL R5, R0, c[0x3][0x0]`
// 的 w1 = 0x00c00000。ptxas 会把 `ld.const` 折进算术语（我们不折，先装寄存器）。
bool Emitter::emit_ld_const(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    const std::string& head = t[begin].text;
    if (end - begin < 6 || t[begin + 3].text != "[" || t[begin + 5].text != "]") {
        why = "ld.const 形态不认识：" + head;
        return false;
    }
    const auto it = const_offsets_.find(t[begin + 4].text);
    if (it == const_offsets_.end()) {
        why = "ld.const 的符号不认识：" + t[begin + 4].text;
        return false;
    }
    Insn insn;
    insn.op = Op::MovConst;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.imm = it->second;
    insn.imm_is_const = true;
    insn.const_bank = 3;
    insns.push_back(insn);
    return true;
}

// ---------------------------------------------------------------- 符号直接做地址
// `ld.global.u32 %r, [g_cnt]` / `st.global.u32 [g_cnt], %r`（全局符号直接写在 `[…]` 里）：
// SASS 的 `LDG.E Rd, [Ra.64]` 必须有**寄存器对**装地址 → 先造一条地址。
// 做法是 **token 级改写**成两条语句（与 `inline_device_calls` 同一个套路）：
//     mov.u64 %gq1, g_cnt;      ← 走已有的 c[0x4] 路径（`emit_mov_global`）
//     ld.global.u32 %r, [%gq1];
// 并在 entry 体的 `{` 后补一条 `.reg .b64 %gq1;` 声明 —— 这条声明是**中间产物**（PTX 里
// 没有），只是为了让寄存器分配「看见」这个 vreg；多条语句共用同一个 `%gq1`（生命期由
// 分配器自己算）。

// entry 体的 `{` 在哪（找不到返回 size —— 后面 `lower_entry` 会自己报错）。
std::size_t entry_brace(const std::vector<Token>& t) {
    bool seen = false;
    for (std::size_t i = 0; i < t.size(); ++i) {
        seen = seen || t[i].text == ".entry";
        if (seen && t[i].text == "{") {
            return i;
        }
    }
    return t.size();
}

// 这条语句是不是「全局符号直接做地址」；命中返回地址 token 的下标（0 = 不是）。
std::size_t global_addr_token(const std::vector<Token>& t, std::size_t i,
                              const std::map<std::string, std::uint32_t>& slots) {
    const std::string& head = t[i].text;
    std::size_t at = 0;
    if (head.rfind("ld.global", 0) == 0 && i + 5 < t.size() && t[i + 3].text == "[") {
        at = i + 4;
    } else if (head.rfind("st.global", 0) == 0 && i + 3 < t.size() && t[i + 1].text == "[") {
        at = i + 2;
    }
    if (at == 0) {
        return 0;
    }
    std::string sym;
    std::uint32_t off = 0;
    if (!parse_addr_tok(t[at].text, sym, off)) {
        return 0;
    }
    return slots.count(sym) != 0 ? at : 0;
}

// 把 `in[i..;]` 抄进 `out`，但第 `at` 个 token 换成 `%gq1`（带偏移就 `%gq1+off`）。
// 返回语句尾 `;` 的下标（调用方接着往下扫）。
std::size_t copy_stmt_with_addr(const std::vector<Token>& in, std::size_t i, std::size_t at,
                                const std::string& tmp, std::uint32_t off,
                                std::vector<Token>& out) {
    for (std::size_t k = i; k < in.size(); ++k) {
        if (k == at) {
            out.push_back(Token{off == 0 ? tmp : tmp + "+" + std::to_string(off), in[i].line});
        } else {
            out.push_back(in[k]);
        }
        if (in[k].text == ";") {
            return k;
        }
    }
    return in.size();
}

std::vector<Token> resolve_global_addrs(const std::vector<Token>& in) {
    const auto slots = collect_global_slots(in);
    if (slots.empty()) {
        return in;
    }
    const std::string kTmp = "%gq1";
    std::vector<Token> out;
    out.reserve(in.size() + 8);
    for (std::size_t i = 0; i < in.size(); ++i) {
        const int line = in[i].line;
        if (i == entry_brace(in)) {
            out.push_back(in[i]);
            for (const char* s : {".reg", ".b64", kTmp.c_str(), ";"}) {
                out.push_back(Token{s, line});
            }
            continue;
        }
        const std::size_t at = global_addr_token(in, i, slots);
        if (at == 0) {
            out.push_back(in[i]);
            continue;
        }
        std::string sym;
        std::uint32_t off = 0;
        parse_addr_tok(in[at].text, sym, off);
        for (const char* s : {"mov.u64", kTmp.c_str(), ","}) {
            out.push_back(Token{s, line});
        }
        out.push_back(Token{sym, line});
        out.push_back(Token{";", line});
        i = copy_stmt_with_addr(in, i, at, kTmp, off, out);  // 语句到此为止
    }
    return out;
}

// ── `atom.global.*` → ATOMG / ATOMG.E.CAS（2026-12-24，结论见 spike/atom/）──────────
// 只做 `.global` 空间。generic（PTX 没写空间）在 ptxas 里是**重试循环**（`ATOM.E` + BSSY/BRA），
// 不是一条指令；`.shared` / `.local` 的原子没验过 → 三者都明确报错（不猜）。
// ATOMG **没有立即数槽** → 立即数要先 `MOV` 进一个合成临时寄存器（ptxas -O0 也是这么干的）。
namespace {

// 原子操作名 → (是否 CAS, 4 位 op 码)。op 码来自实测（spike/atom/ 的 op 表）。
bool atom_op_of(const std::string& name, bool& cas, std::uint8_t& code) {
    static const std::pair<const char*, std::uint8_t> kTable[] = {
        {"add", 0}, {"min", 1}, {"max", 2}, {"inc", 3},  {"dec", 4},
        {"and", 5}, {"or", 6},  {"xor", 7}, {"exch", 8},
    };
    cas = name == "cas";
    if (cas) {
        code = 0;
        return true;
    }
    for (const auto& [n, c] : kTable) {
        if (name == n) {
            code = c;
            return true;
        }
    }
    return false;
}

// PTX 类型 token → w2 的 3 位类型码（0=u32·b32、1=s32、2=64 位、3=f32、5=s64、6=f64）。
bool atom_type_of(const std::string& type, std::uint8_t& code) {
    static const std::pair<const char*, std::uint8_t> kTable[] = {
        {"u32", 0}, {"b32", 0}, {"s32", 1}, {"u64", 2},
        {"b64", 2}, {"f32", 3}, {"s64", 5}, {"f64", 6},
    };
    for (const auto& [t, c] : kTable) {
        if (type == t) {
            code = c;
            return true;
        }
    }
    return false;
}

// 原子的立即数：`0f<8 hex>`（f32 位模式）/ `0d<16 hex>`（f64）/ 十进制或 0x 的整数（可负）。
bool parse_atom_imm(const std::string& tok, std::uint64_t& out) {
    if (tok.size() == 10 && tok[0] == '0' && tok[1] == 'f') {
        out = std::strtoull(tok.c_str() + 2, nullptr, 16);
        return true;
    }
    if (tok.size() == 18 && tok[0] == '0' && tok[1] == 'd') {
        out = std::strtoull(tok.c_str() + 2, nullptr, 16);
        return true;
    }
    char* end_ptr = nullptr;
    const unsigned long long v = std::strtoull(tok.c_str(), &end_ptr, 0);
    if (end_ptr == nullptr || *end_ptr != '\0' || tok.empty()) {
        return false;
    }
    out = v;
    return true;
}

// `atom.global.<op>.<type>` → (cas, op 码, type 码)。只认 `.global` 空间 + 验过的那些
// 操作/类型；别的（generic 没写空间 / `.shared` / `.sem`·`.scope` 修饰 / 没测过的类型）
// 一律报错。抽出来是为了压 `emit_atom` 的 CCN（它到 17 了）。
bool atom_head(const std::string& head, bool& cas, std::uint8_t& op, std::uint8_t& type,
               std::string& why) {
    const std::string kPrefix = "atom.global.";
    if (head.rfind(kPrefix, 0) != 0) {
        why = "不支持的原子（只做 atom.global.*）：" + head;
        return false;
    }
    const std::string rest = head.substr(kPrefix.size());
    const std::size_t dot = rest.find('.');
    if (dot == std::string::npos || !atom_op_of(rest.substr(0, dot), cas, op) ||
        !atom_type_of(rest.substr(dot + 1), type)) {
        why = "不支持的原子形态：" + head;
        return false;
    }
    return true;
}

// 64 位的三种类型（2 = u64·b64、5 = s64、6 = f64）—— 寄存器是**成对**的。
int atom_bits(std::uint8_t type) {
    return (type == 2 || type == 5 || type == 6) ? 64 : 32;
}

}  // namespace
// 合成临时寄存器（`atom.*` 的立即数用）：key 固定 `tt`，下标就是槽号（1 / 2）——
// 走同一张 `ranges_` 表参与分配（所以不会撞别的 vreg；语句内 def/use 同号）。
int Emitter::synth_reg(int slot, int bits, std::string& why) {
    const std::string rk = range_key("tt", slot);
    if (ranges_ != nullptr) {
        record_live_range(rk, "tt", slot, bits);
        cfg_.defs[static_cast<std::size_t>(stmt_pos_)].insert(rk);
    }
    if (dry_run_) {
        return 0;
    }
    if (assigned_ == nullptr) {
        why = "内部错误：合成寄存器没有分配表";
        return -1;
    }
    const auto it = assigned_->find(rk);
    if (it == assigned_->end()) {
        why = "内部错误：未分配合成寄存器 " + rk;
        return -1;
    }
    return it->second.reg;
}

// atom 的一个操作数：寄存器直接用；立即数先 MOV 进合成临时寄存器（`bits` = 32 或 64）。
bool Emitter::atom_operand(const std::string& tok, int slot, int bits, int& reg, std::string& why) {
    std::string ignored;
    const int r = reg_of(tok, ignored);
    if (r >= 0) {
        reg = r;
        return true;
    }
    std::uint64_t imm = 0;
    if (!parse_atom_imm(tok, imm)) {
        why = "atom 的操作数既不是寄存器也不是立即数：" + tok;
        return false;
    }
    reg = synth_reg(slot, bits, why);
    if (reg < 0) {
        return false;
    }
    Insn lo;
    lo.op = Op::ImadMovImm;
    lo.dst = reg;
    lo.imm = static_cast<std::uint32_t>(imm & 0xffffffffu);
    lo.imm_is_const = false;
    insns.push_back(lo);
    if (bits == 64) {
        Insn hi = lo;
        hi.dst = reg + 1;
        hi.imm = static_cast<std::uint32_t>(imm >> 32);
        insns.push_back(hi);
    }
    return true;
}

// 操作数 → Insn 的字段：`%d` / `[%a(+off)]` / 值（CAS 再加 `compare` 与 `new`）。
bool Emitter::atom_fields(const std::vector<Token>& t, std::size_t begin, bool cas, int bits,
                          Insn& insn, std::string& why) {
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 4].text, addr_tok, offset)) {
        why = "atom 的地址形态不认识：" + t[begin + 4].text;
        return false;
    }
    insn.addr_reg = reg_of(addr_tok, why);
    if (insn.addr_reg < 0) {
        return false;
    }
    insn.imm = offset;
    if (!atom_operand(t[begin + 7].text, 1, bits, insn.src2_reg, why)) {
        return false;
    }
    if (cas && !atom_operand(t[begin + 9].text, 2, bits, insn.atom_new, why)) {
        return false;
    }
    return true;
}

// `atom.global.<op>.<type> %d, [%a(+off)], v;` → ATOMG
// `atom.global.cas.<type> %d, [%a], cmp, new;`   → ATOMG.E.CAS
// token 形态（与 `st.global.*` 同款）：head / `%d` / `,` / `[` / `%a` / `]` / `,` / v
// （cas 多一组 `,` / new）。
// 偏移走 **w1 的高 24 位**（与 STG 同一套 `kMemOffsetShift`）—— 实测 nvdisasm 认这个字段
// （spike/atom/ §7），真机路径由 `u32_atom_off_e2e` 断言。
bool Emitter::emit_atom(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why) {
    bool cas = false;
    std::uint8_t op_code = 0;
    std::uint8_t type_code = 0;
    if (!atom_head(t[begin].text, cas, op_code, type_code, why)) {
        return false;
    }
    if (end < begin + (cas ? 10u : 8u)) {
        why = "atom 的操作数个数不认识：" + t[begin].text;
        return false;
    }
    Insn insn;
    insn.op = cas ? Op::AtomgCas : Op::Atomg;
    insn.atom_op = op_code;
    insn.atom_type = type_code;
    if (!atom_fields(t, begin, cas, atom_bits(type_code), insn, why)) {
        return false;
    }
    insns.push_back(insn);
    return true;
}

}  // namespace ctxas::codegen::lower_detail
