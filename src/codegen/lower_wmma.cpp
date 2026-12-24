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
#include <algorithm>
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

// `big` 是否覆盖 `small`（small 的每个 key 都在 big 里）。
bool group_covers(const std::vector<std::string>& big, const std::vector<std::string>& small) {
    for (const std::string& k : small) {
        if (std::find(big.begin(), big.end(), k) == big.end()) {
            return false;
        }
    }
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
            group.push_back(
                names[static_cast<std::size_t>(kFrag[s])][static_cast<std::size_t>(kStart[s] + k)]);
        }
        if (!note_group(group, why)) {
            return false;
        }
    }
    return true;
}

// 记一个「连号组」（给分配器）。**合并**：
//   新组已被某个旧组覆盖 → 跳过；新组覆盖旧组（f32 的 2 连号 pair 后来被 HMMA 的 4 连号组
//   吞掉）→ 去掉旧的。不合并的话两个组各自占号、互相踩，HMMA 的组就不是连号了。
bool Emitter::note_group(const std::vector<std::string>& names, std::string& why) {
    std::vector<std::string> group;
    for (const std::string& name : names) {
        std::string key;
        int index = 0;
        if (!vreg_key(name, key, index)) {
            why = "wmma 的 fragment 里有不认识的寄存器：" + name;
            return false;
        }
        group.push_back(range_key(key, index));
    }
    for (const std::vector<std::string>& old : groups_) {
        if (group_covers(old, group)) {
            return true;
        }
    }
    std::vector<std::vector<std::string>> kept;
    for (const std::vector<std::string>& old : groups_) {
        if (!group_covers(group, old)) {
            kept.push_back(old);
        }
    }
    kept.push_back(group);
    groups_ = std::move(kept);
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

// ---------------------------------------------------------------- wmma.load / store
//
// 三种展开（ptxas -O3 实测，`spike/wmma/ld_*.ptx` / `st_d.ptx`）：
//   地址 = `base + ((lane>>2)*8 + (lane&3)) * stride`（f16 stride = 4、f32 stride = 8）
//     `S2R SR_LANEID` → `&3` / `>>2` → `IMAD`（×8 + 另一支）→ `IMAD.WIDE.U32`（×stride + base）
//     —— ptxas 用的是 `LEA`/`LEA.HI.X`，我们换成已有的 `IMAD.WIDE`（**语义等价**，
//     那个 64 位加数就是 base；实测 `IMAD.WIDE.U32 R2, R5, 0x8, R2` 的 Rc 落在 w2 低字节）。
//   `a.row f16`：4 条 `LD.E`，偏移 0 / 0x100 / 0x10 / 0x110；**后 4 个寄存器 = 前 4 个的重复**
//   `b.col f16`：4 条 `LD.E`，偏移 0 / 0x10 / 0x100 / 0x110（同样重复）
//   `c.row f32`：4 条 `LD.E.64`（成对），偏移 0 / 0x200 / 0x20 / 0x220
//   `d.row f32`：4 条 `ST.E.64`（成对），偏移同 c
//
// f32 的成对寄存器（c0,c1）之类要**连号** → 记 2 连号组；被 HMMA 的 4 连号组吞掉时按
// `note_group` 的合并规则去重（否则两个组会各自占号、互相踩）。
namespace {

struct WmmaMemForm {
    const char* head;
    std::uint32_t stride;  // 每个 lane 的字节步长（f16 = ×4、f32 = ×8）
    bool paired;           // f32：LD.E.64 / ST.E.64（目的/源是一对连号寄存器）
    bool store;
    std::uint32_t offsets[4];
};

const WmmaMemForm* wmma_mem_form(const std::string& head) {
    static const WmmaMemForm kForms[] = {
        {"wmma.load.a.sync.aligned.row.m16n16k16.f16", 4, false, false, {0x0, 0x100, 0x10, 0x110}},
        {"wmma.load.b.sync.aligned.col.m16n16k16.f16", 4, false, false, {0x0, 0x10, 0x100, 0x110}},
        {"wmma.load.c.sync.aligned.row.m16n16k16.f32", 8, true, false, {0x0, 0x200, 0x20, 0x220}},
        {"wmma.store.d.sync.aligned.row.m16n16k16.f32", 8, true, true, {0x0, 0x200, 0x20, 0x220}},
    };
    for (const WmmaMemForm& f : kForms) {
        if (head == f.head) {
            return &f;
        }
    }
    return nullptr;
}

// 在 [from, end) 里找 `[` 与 `{` 的下标（找不到给 kNpos）。
void wmma_mem_tokens(const std::vector<Token>& t, std::size_t from, std::size_t end,
                     std::size_t& lb, std::size_t& ob) {
    lb = kNpos;
    ob = kNpos;
    for (std::size_t i = from; i < end; ++i) {
        if (t[i].text == "[" && lb == kNpos) {
            lb = i;
        }
        if (t[i].text == "{" && ob == kNpos) {
            ob = i;
        }
    }
}

}  // namespace

// 地址：`%rd` 那个 vreg 的低号（pair = reg, reg+1）。
bool Emitter::wmma_mem_addr(const std::vector<Token>& t, std::size_t lb, std::size_t end, int& base,
                            std::string& why) {
    if (lb == kNpos || lb + 2 >= end || t[lb + 2].text != "]") {
        why = "wmma 访存的地址形态不认识";
        return false;
    }
    std::string tok;
    std::uint32_t off = 0;
    if (!parse_addr_tok(t[lb + 1].text, tok, off) || off != 0) {
        why = "wmma 访存的地址形态不认识：" + t[lb + 1].text;
        return false;
    }
    base = reg_of(tok, why);
    return base >= 0;
}

// fragment 的 8 个寄存器名 → 物理号（load 是写、store 是读）。
bool Emitter::wmma_mem_frag(const std::vector<Token>& t, std::size_t ob, std::size_t end,
                            bool store, std::vector<std::string>& names, std::vector<int>& frag,
                            std::string& why) {
    std::size_t close = 0;
    if (ob == kNpos || !collect_vec_regs(t, ob, end, names, close) || names.size() != 8) {
        why = "wmma 访存的 fragment 不是 8 个寄存器";
        return false;
    }
    frag.assign(8, -1);
    for (std::size_t k = 0; k < 8; ++k) {
        frag[k] = reg_of(names[k], why, !store);
        if (frag[k] < 0) {
            return false;
        }
    }
    return true;
}

// lane 地址：`addr = base + ((lane>>2)*8 + (lane&3)) * stride`（5
// 条：S2R/LOP3/SHF/IMAD/IMAD.WIDE）。
bool Emitter::wmma_lane_addr(int base, std::uint32_t stride, int& addr, std::string& why) {
    const int lane = synth_reg(1, 32, why);
    const int low = synth_reg(2, 32, why);
    const int hi = synth_reg(3, 32, why);
    const int off = synth_reg(4, 32, why);
    addr = synth_reg(5, 64, why);
    if (lane < 0 || low < 0 || hi < 0 || off < 0 || addr < 0) {
        return false;
    }
    Insn s2r;  // S2R Rd, SR_LANEID
    s2r.op = Op::S2R;
    s2r.dst = lane;
    s2r.sr = 0x00;
    insns.push_back(s2r);
    Insn and3;  // LOP3.LUT low, lane, 0x3, RZ, 0xc0
    and3.op = Op::Lop3;
    and3.dst = low;
    and3.src_tail = lane;
    and3.imm = 3;
    and3.lut = 0xc0;
    insns.push_back(and3);
    Insn shr;  // SHF.R.U32.HI hi, RZ, 0x2, lane
    shr.op = Op::ShfRImm;
    shr.dst = hi;
    shr.src_tail = sass::kRz;
    shr.imm = 2;
    shr.rc_reg = lane;
    shr.src_unsigned = true;
    insns.push_back(shr);
    Insn imad;  // IMAD off, hi, 0x8, low
    imad.op = Op::ImadImm;
    imad.dst = off;
    imad.src_tail = hi;
    imad.imm = 8;
    imad.rc_reg = low;
    imad.imad_signed = true;
    insns.push_back(imad);
    Insn wide;  // IMAD.WIDE.U32 addr, off, stride, base
    wide.op = Op::ImadWide;
    wide.dst = addr;
    wide.src_tail = off;
    wide.imm = stride;
    wide.rc_reg = base;
    wide.wide_unsigned = true;
    insns.push_back(wide);
    return true;
}

// f16 的 8 个寄存器里后 4 个是前 4 个的**重复**（ptxas 实测：同一条 LD.E 的结果两个槽都用）。
void Emitter::wmma_dup(std::vector<int>& frag) {
    for (int k = 0; k < 4; ++k) {
        Insn mv;
        mv.op = Op::ImadMovReg;
        mv.dst = frag[static_cast<std::size_t>(4 + k)];
        mv.rc_reg = frag[static_cast<std::size_t>(k)];
        insns.push_back(mv);
    }
}

// 一个子块的访存（成对时 dst 是那一对的低号、width = .64）。
Insn wmma_slot_insn(bool paired, bool store, int dst, int addr, std::uint32_t off) {
    Insn insn;
    insn.op = store ? Op::StE : Op::LdE;
    insn.dst = dst;
    insn.addr_reg = addr;
    insn.imm = off;
    insn.width = paired ? MemWidth::U64 : MemWidth::U32;
    return insn;
}

// 4 个子块的访存（成对时 dst 是那一对的低号、width = .64）。
void Emitter::wmma_slots(const std::vector<int>& frag, int addr, bool paired, bool store,
                         const std::uint32_t* offsets) {
    for (int k = 0; k < 4; ++k) {
        const std::size_t slot =
            paired ? static_cast<std::size_t>(2 * k) : static_cast<std::size_t>(k);
        insns.push_back(wmma_slot_insn(paired, store, frag[slot], addr, offsets[k]));
    }
}

// f32 的成对寄存器要**连号** → 记 2 连号组（`note_group` 与 HMMA 的 4 连号组合并）。
bool Emitter::wmma_note_pairs(const std::vector<std::string>& names, std::string& why) {
    for (int k = 0; k < 4; ++k) {
        std::vector<std::string> pair = {names[static_cast<std::size_t>(2 * k)],
                                         names[static_cast<std::size_t>(2 * k + 1)]};
        if (!note_group(pair, why)) {
            return false;
        }
    }
    return true;
}

bool Emitter::emit_wmma_mem(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    const WmmaMemForm* form = wmma_mem_form(t[begin].text);
    if (form == nullptr) {
        why = "不支持的 wmma 访存形态：" + t[begin].text;
        return false;
    }
    std::size_t lb = kNpos;
    std::size_t ob = kNpos;
    wmma_mem_tokens(t, begin + 1, end, lb, ob);
    int base = -1;
    if (!wmma_mem_addr(t, lb, end, base, why)) {
        return false;
    }
    std::vector<std::string> names;
    std::vector<int> frag;
    if (!wmma_mem_frag(t, ob, end, form->store, names, frag, why)) {
        return false;
    }
    int addr = -1;
    if (!wmma_lane_addr(base, form->stride, addr, why)) {
        return false;
    }
    wmma_slots(frag, addr, form->paired, form->store, form->offsets);
    if (!form->store && !form->paired) {
        wmma_dup(frag);
    }
    if (!form->paired || ranges_ == nullptr) {
        return true;  // 只有 f32 的「成对」需要组；发射遍不再记
    }
    return wmma_note_pairs(names, why);
    return true;
}

}  // namespace lower_detail
}  // namespace ctxas::codegen
