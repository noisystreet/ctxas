// SASS 编码实现。
//
// 四个 32-bit word 的分工（sm_89，来自 `spike/sass-s2/` 与 `spike/sass-mem/`）：
//   寄存器型：word0 = opcode | dst<<16 | src<<24；word1 = 立即数 或 常量偏移<<6
//   访存：    word0 = opcode | (STG: 0 | LDG: dst)<<16 | addr<<24
//             word1 = STG: 数据寄存器(bit0..7) | 偏移<<8
//                     LDG: 0x04(bit0..7)     | 偏移<<8
//   word2: 各 op 自己的修饰域（LOP3 的 LUT 在 bit 72..79 即 word2 的 byte1）
//   word3: 控制字。**默认** kControlWord（stall 0 = 等到一切都就绪）；
//          两个 pass 会改它（都在 emit-text 里、encode 之前跑）：
//            apply_wait_model   —— 相邻的谓词写→读 → 抬 stall
//            apply_scoreboards  —— 访存读挂 wbar、消费者在 wait 掩码里等（spike/wait-model/）
#include <algorithm>
#include <cstdint>
#include <map>

#include "ctxas/sass/encode.hpp"

#include <cstdio>

#include "ctxas/sass/instruction.hpp"

namespace ctxas::sass {
namespace {

// 常量 bank 偏移在 word1 里是「字节偏移 << 6」（实测 0x28 → 0x0a00），
// 等价说法：低 6 位隐含为 0。
// CALL.REL.NOINC / RET.REL.NODEC 的 word2 底（实测 0x03c00000；BRA 是 0x03800000）。
constexpr std::uint32_t kCallWord2 = 0x03c00000;
constexpr std::uint32_t kConstShift = 6;
constexpr std::uint32_t kConstOffsetMax = 1u << 26;  // 26 位可表示
// w1 的 **bit 22..25** 是常量 bank 的编号（就是 bank 原值，不折）：
//   `c[0x0]` → 0；`c[0x4]` → `4 << 22` = 0x01000000（spike/cubin-global/ §6：
//   `MOV R2, c[0x4][0x0]` 与 `MOV R4, c[0x0][0x160]` 同 opcode 0x7a02，只差这个字段）；
//   `c[0x3]` → `3 << 22` = 0x00c00000（2026-12-22 实测：ptxas 的
//   `FMUL R5, R0, c[0x3][0x0]` w1=0x00c00000 —— 两处**同一个字段**，早先写的
//   「w1 bit24..31」只是它的可见半截）。
// 别的 bank 没测过 —— `validate_operand` 直接拒。
constexpr std::uint32_t kConstBankShift = 22;
std::uint32_t const_bank_field(std::uint8_t bank) {
    return static_cast<std::uint32_t>(bank) << kConstBankShift;
}
constexpr std::uint32_t kNegateBit = 0x80000000u;  // word1 的 bit31（整条指令的 bit 63）
// opcode 的 bit 9：置位表示 word1 是**常量 bank 偏移**（`offset << 6`）。
// 立即数形态要清掉它：常量 `IADD3 Rd, Ra, c[0x0][0x16c], RZ` = 0x7a10，
// 而立即数 `IADD3 Rd, Ra, 0x55, RZ` = 0x7810（差 0x200）。
constexpr std::uint32_t kConstBankBit = 0x0200;

// opcode 的 bit 11：置位表示 word1 是**常量 bank / 立即数**。
// 寄存器源的形态是把它**清掉**：常量 `SHF.L.U32 Rd, Ra, c[...], RZ` 是 0x7a19（bit11=1），
// 而 `SHF.L.U32 R5, R0, R5, RZ` 是 0x7219（bit11=0）。
// 注意方向：一开始我按「置位=寄存器」写，编出来的字节解码后仍是常量形态 —— 因为没先
// 确认基线（常量形态）那一位本来就是 1。
constexpr std::uint32_t kConstOrImmSrc2Bit = 0x0800;

// 访存偏移占 word1 的 bit 8..31，共 24 位，**存原值不 <<6**（实测 0x10 → 0x10）。
constexpr std::uint32_t kMemOffsetShift = 8;
constexpr std::uint32_t kMemOffsetMax = 1u << 24;

// LDG 的 word1 低字节观测恒为 0x04。**含义未解**（可能是地址/目的宽度掩码），
// 这里如实按常量处理；等哪天有反例再改，不编故事。
constexpr std::uint32_t kLdgWord1Low = 0x04;

bool valid_reg(int reg) {
    return reg >= 0 && reg <= 255;
}

EncodeError validate_regs(const Insn& insn) {
    if (has_no_operands(insn.op)) {
        return EncodeError::None;
    }
    if (!valid_reg(insn.dst) || !valid_reg(insn.src_tail) || !valid_reg(insn.addr_reg)) {
        return EncodeError::BadRegister;
    }
    if (insn.src2_reg >= 0 && !valid_reg(insn.src2_reg)) {
        return EncodeError::BadRegister;
    }
    if (insn.op == Op::AtomgCas && !valid_reg(insn.atom_new)) {
        return EncodeError::BadRegister;
    }
    return EncodeError::None;
}

EncodeError validate_operand(const Insn& insn) {
    if (has_no_operands(insn.op)) {
        return EncodeError::None;
    }
    if (has_mem_offset(insn.op)) {
        return insn.imm < kMemOffsetMax ? EncodeError::None : EncodeError::BadMemOffset;
    }
    if (!insn.imm_is_const) {
        return EncodeError::None;
    }
    // 常量偏移必须 4 字节对齐：编码里低 6 位被丢掉，不对齐的值会被静默截断成别的地址。
    if ((insn.imm & 0x3u) != 0 || insn.imm >= kConstOffsetMax) {
        return EncodeError::BadConstOffset;
    }
    // 只做过 `c[0x0]` / `c[0x3]` / `c[0x4]` 三个 bank 的实测 —— 别的一律拒（宁可编不过）。
    if (insn.const_bank != 0 && insn.const_bank != 3 && insn.const_bank != 4) {
        return EncodeError::BadConstOffset;
    }
    return EncodeError::None;
}

// 参数校验。拆出来是为了让 `encode` 本体只做「拼字」，CCN 压在门槛内。
EncodeError validate(const Insn& insn) {
    const EncodeError reg_error = validate_regs(insn);
    if (reg_error != EncodeError::None) {
        return reg_error;
    }
    // `iadd3_neg_a`（第一源取负）只在**普通** IADD3 上量过字节；加上进位形态
    // （`.X` 的 `carry_in` / 带 `carry_out` 的低半）时 `iadd3_word2` 会把它丢掉
    // —— 那是静默错值，直接拒（两个位各自量过 ≠ 组合量过）。
    if (insn.iadd3_neg_a && (insn.carry_in >= 0 || insn.carry_out != 7)) {
        return EncodeError::BadOperandCombo;
    }
    return validate_operand(insn);
}

// 按「第二源是什么」调整 opcode 的 bit9 / bit11。
// 只有三源算术类（IADD3/LOP3/SHF）有这几位；IMAD.MOV / MOV 用独立 opcode 表示形态，
// 一律清位会把它们改坏（0x7424 & ~0x200 = 0x7224）。
std::uint32_t apply_src_type_bits(std::uint32_t opcode, const Insn& insn) {
    const bool typed_src = insn.op == Op::Iadd3 || insn.op == Op::Lop3 || insn.op == Op::ShfL ||
                           insn.op == Op::ImadWide || insn.op == Op::Imnmx;
    if (!typed_src) {
        return opcode;
    }
    if (insn.src2_reg >= 0) {
        return opcode & ~kConstOrImmSrc2Bit;  // 寄存器源：清 bit 11
    }
    if (!insn.imm_is_const) {
        return opcode & ~kConstBankBit;  // 立即数：清 bit 9（保留 bit 11）
    }
    return opcode;
}

// 「单源」类（I2F / SHF.R）的 word0：dst 在 byte2，byte3 有各自的固定值。
// 抽出来压 `word0_special` 的 CCN（加 I2F 后它已经到 10 的上限）。
// 「单源」类的 w0：dst 在 byte2，byte3 有各自的固定值。
// **表驱动**：加一条这类指令 = 加一行（不加 if 分支 —— word0_special 的 CCN 已是 10）。
std::uint32_t w0_dst_only(const Insn& insn) {  // I2F：byte3 恒 0（源在 w1，spike/i2f/）
    return static_cast<std::uint32_t>(insn.op) | (static_cast<std::uint32_t>(insn.dst) << 16);
}

std::uint32_t w0_shfr(const Insn& insn) {
    // `shr.*`（SHF.R…HI）byte3 恒 RZ；但 SHF 的 **`.W`（环绕）档 byte3 是低数据字**，
    // **`SHF.R.U64`（funnel）档 byte3 也是 Ra**（低数据字）—— 一律写 RZ 会把那半抹成 0。
    const std::uint32_t tail = (insn.shf_wrap || insn.shf_u64)
                                   ? static_cast<std::uint32_t>(insn.src_tail)
                                   : static_cast<std::uint32_t>(kRz);
    return static_cast<std::uint32_t>(insn.op) | (static_cast<std::uint32_t>(insn.dst) << 16) |
           (tail << 24);
}

// word0 的「特殊 op」分支（Uldc64 / S2R / BarSync / ISETP / 访存）。
// 抽出来压 word0_for 的 CCN（加 BarSync 后它到了 12，上限 10）。
// 返回 true = 已处理（`out` 是结果）；false = 交给寄存器型的通用路径。
// word0 的「特殊 op」——**表驱动**（加一条 = 加一行）。
// 单源类（I2F / SHF.R）与 Uldc64 / S2R 共用 w0_dst_only（byte3 恒 0）。
// CALL 的 w0 = opcode（目标在 w1）；RET 的 w0 = opcode | (返回地址寄存器 << 24)。
// 实测（spike/call/）：`RET.REL.NODEC R2` → 0x02007950。
std::uint32_t w0_call(const Insn& insn) {
    return static_cast<std::uint32_t>(insn.op);
}

std::uint32_t w0_ret(const Insn& insn) {
    return static_cast<std::uint32_t>(insn.op) | (static_cast<std::uint32_t>(insn.src_tail) << 24);
}

std::uint32_t w0_barsync(const Insn& insn) {
    // w0 就是 opcode（0x00007b1d）—— barrier 编号在 w1（见 word1_for）。
    return static_cast<std::uint32_t>(insn.op);
}

std::uint32_t w0_isetp(const Insn& insn) {
    // 第一源在 byte3；byte2 恒为 0 —— 目标谓词不在 word0 里（在 word2 的 bit 17..19）。
    // **不走** apply_src_type_bits：寄存器源/立即数源是两个不同的 opcode，已经区分过了。
    return static_cast<std::uint32_t>(insn.op) | (static_cast<std::uint32_t>(insn.src_tail) << 24);
}

std::uint32_t w0_mem(const Insn& insn) {
    // STG/STS 的 word0 byte2 观测恒为 0；LDG/LDS/LDL 放目的寄存器。
    // LDGSTS 的 byte2 是**共享内存地址**寄存器（不是数据寄存器）—— 同一个位置。
    const bool dst_in_w0 = insn.op == Op::LdgE || insn.op == Op::LdsE || insn.op == Op::LdlE ||
                           insn.op == Op::LdE || insn.op == Op::Ldgsts;
    const std::uint32_t mid = dst_in_w0 ? static_cast<std::uint32_t>(insn.dst) : 0u;
    return static_cast<std::uint32_t>(insn.op) | (mid << 16) |
           (static_cast<std::uint32_t>(insn.addr_reg) << 24);
}

// ATOMG / ATOMG.E.CAS 的 word0：`opcode | dst<<16 | addr<<24`（dst = 返回的**旧值**）。
// 实测（spike/atom/）：`ATOMG.E.ADD.STRONG.GPU PT, R15, [R4.64], R15` → w0 = 0x040f79a8；
// `ATOMG.E.CAS … PT, R19, [R16], R14, R15` → w0 = 0x101373a9。
std::uint32_t w0_atom(const Insn& insn) {
    return static_cast<std::uint32_t>(insn.op) | (static_cast<std::uint32_t>(insn.dst) << 16) |
           (static_cast<std::uint32_t>(insn.addr_reg) << 24);
}

// HMMA.16816.F32 的 word0：`opcode | dst<<16 | Ra<<24`（dst/Ra 是 4 连号组的起点）。
std::uint32_t w0_hmma(const Insn& insn) {
    return static_cast<std::uint32_t>(insn.op) | (static_cast<std::uint32_t>(insn.dst) << 16) |
           (static_cast<std::uint32_t>(insn.src_tail) << 24);
}

bool word0_special(const Insn& insn, std::uint32_t& out) {
    using Fn = std::uint32_t (*)(const Insn&);
    struct Entry {
        Op op;
        Fn fn;
    };
    static constexpr Entry kTable[] = {
        {Op::CallRel, w0_call},   {Op::RetRel, w0_ret},     {Op::Uldc64, w0_dst_only},
        {Op::S2R, w0_dst_only},   {Op::I2F, w0_dst_only},   {Op::Iabs, w0_dst_only},
        {Op::ShfRImm, w0_shfr},   {Op::ShfRReg, w0_shfr},   {Op::BarSync, w0_barsync},
        {Op::IsetpReg, w0_isetp}, {Op::IsetpImm, w0_isetp}, {Op::FsetpReg, w0_isetp},
        {Op::FsetpImm, w0_isetp}, {Op::StE, w0_mem},        {Op::StgE, w0_mem},
        {Op::LdgE, w0_mem},       {Op::StsE, w0_mem},       {Op::LdsE, w0_mem},
        {Op::StlE, w0_mem},       {Op::LdlE, w0_mem},       {Op::LdE, w0_mem},
        {Op::Atomg, w0_atom},     {Op::AtomgCas, w0_atom},  {Op::Popc, w0_dst_only},
        {Op::Brev, w0_dst_only},  {Op::Flo, w0_dst_only},   {Op::Hmma, w0_hmma},
        {Op::Warpsync, w0_call},  {Op::Ldgsts, w0_mem},     {Op::Ldgdbar, w0_call},
        {Op::Depbar, w0_call},
    };
    for (const Entry& e : kTable) {
        if (e.op == insn.op) {
            out = e.fn(insn);
            return true;
        }
    }
    return false;
}

std::uint32_t word0_for(const Insn& insn) {
    const std::uint32_t opcode = static_cast<std::uint32_t>(insn.op);
    if (has_no_operands(insn.op)) {
        return opcode;
    }
    if (is_branch(insn.op)) {
        // 谓词拼在 opcode 高 4 位：bit12..14 = 谓词号（7 = 无条件），bit15 = 取反。
        // **不能**走 apply_src_type_bits —— 它会清 bit11（0x800），那是 BRA 基础 opcode 的一部分。
        const std::uint32_t pred_bits =
            (static_cast<std::uint32_t>(insn.pred) << 12) | (insn.pred_not ? 0x8000u : 0u);
        return opcode | pred_bits;
    }
    std::uint32_t special = 0;
    if (word0_special(insn, special)) {
        return special;
    }
    const std::uint32_t w0 = apply_src_type_bits(opcode, insn);
    return w0 | (static_cast<std::uint32_t>(insn.dst) << 16) |
           (static_cast<std::uint32_t>(insn.src_tail) << 24);
}

// 访存的 word1：数据寄存器（STG/STS/STL 在 low8；LDG/LDS/LDL 恒 kLdgWord1Low）+ 偏移。
// 抽出来是为了压 word1_for 的 CCN（加 STS/LDS 后它到了 11，上限 10）。
// local（STL/LDL）与 STG/LDG **同构**（2026-12-19 复核实测：
//   `STL [R1+0x18], R8` → w0=0x01007387 w1=0x00001808 → 数据在 w1.low8、偏移在 w1.hi24
//   `LDL R6, [R1+0xc]`  → w0=0x01067983 w1=0x00000c00 → 目的在 w0.byte2
// 早先我把 64 位 hex 误读成 w0，得出了「数据在 w0.byte1」的错误结论 —— 已订正）。
std::uint32_t mem_word1(const Insn& insn) {
    const bool src_in_w1 =
        insn.op == Op::StE || insn.op == Op::StgE || insn.op == Op::StsE || insn.op == Op::StlE;
    // LDG 的 w1.low8 恒 0x04（含义未解），但 **LDL 的恒 0x00**（实测：`LDL R4, [R1]`
    // → w1=0x00000000，`LDL R6, [R1+0xc]` → 0x00000c00）。差这一位会让 nvdisasm 认错。
    const std::uint32_t low = src_in_w1 ? static_cast<std::uint32_t>(insn.dst)
                                        : (insn.op == Op::LdlE ? 0u : kLdgWord1Low);
    return low | (insn.imm << kMemOffsetShift);
}

// 寄存器型指令的 w1（第二源）。抽出来压 `word1_for` 的 CCN（加 ImadMovReg 后它到 11）。
// `IMAD.MOV.U32 Rd, RZ, RZ, Rs`（0x7224）的**源在 Rc（w2 低字节）**、w1 是 RZ ——
// 实测 ptxas：`IMAD.MOV.U32 R0, RZ, RZ, R20` → w0=0xff007224 w1=0x000000ff w2=0x078e0014。
// 而通用 `IMAD Rd, Ra, Rb, Rc`（同 opcode）的 w1 就是 **Rb**（src2_reg）。
std::uint32_t reg_word1(const Insn& insn) {
    std::uint32_t word = static_cast<std::uint32_t>(insn.src2_reg >= 0 ? insn.src2_reg : kRz);
    // ⚠️ 修饰位（`-Rb` / `~Rb`）**寄存器源也要带** —— 以前只在立即数那条路加，
    // 于是 `sub.s32 d, a, b`（寄存器）编出来是 `IADD3 d, a, b, RZ` = **加法**（静默错值）。
    if (insn.op == Op::Iadd3 && (insn.negate || insn.not_b)) {
        word |= kNegateBit;
    }
    return word;
}

// w1 是不是「寄存器源」那一档：src2_reg 有值，或 `IMAD.MOV.U32`（Rb = RZ 也要进这条）。
bool word1_is_reg(const Insn& insn) {
    return insn.src2_reg >= 0 || insn.op == Op::ImadMovReg;
}

// w1 的「特殊 op」：各自的固定规则（**加一条 = 加一行**）。
std::uint32_t w1_zero(const Insn&) {
    return 0;  // S2R：w1 恒 0（spike/sass-s2r/）
}

std::uint32_t w1_barsync(const Insn& insn) {
    // barrier 编号在 w1 bit 22（spike/sass-bar/ 实测：0→0、1→0x400000、2→0x800000）。
    return static_cast<std::uint32_t>(insn.imm) << kBarSyncShift;
}

std::uint32_t w1_imm_raw(const Insn& insn) {
    // BRA：相对「下一条指令」的有符号字节偏移（目标 = 自身 + imm + 16）。
    return insn.imm;
}

// ATOMG / ATOMG.E.CAS 的 w1：值寄存器（低 8 位）+ **地址偏移（高 24 位，原值）** ——
// 与 STG 的 `mem_word1` 同一个字段（spike/atom/ §7：翻 w1 的 bit8 位 → `[R4.64+0x1]`）。
// `HADD2.F32 Rd, -RZ, Ra.H0_H0` 的 w1：0x20000000（`.H0_H0`）| 源寄存器。
std::uint32_t w1_hadd2(const Insn& insn) {
    return 0x20000000u | static_cast<std::uint32_t>(insn.src2_reg);
}

// `LDGSTS` 的 w1：**共享内存偏移**在 bit 12 起（实测 `LDGSTS.E [R21+0x300], [R12.64]`
// → w1 = 0x00300000，spike/cp.async/ 的 e2e_cp_async 产物）。
std::uint32_t w1_ldgsts(const Insn& insn) {
    return insn.imm << 12;
}

// `DEPBAR.LE SB0, N` 的 w1：0x8000 | N<<6（实测 N=0/1/2 → 0x8000 / 0x8040 / 0x8080）。
std::uint32_t w1_depbar(const Insn& insn) {
    return 0x00008000u | (static_cast<std::uint32_t>(insn.imm) << 6);
}

// `WARPSYNC 0xffffffff` 的 w1 就是一个全 1（`.sync.aligned` 的掩码）。
std::uint32_t w1_ones(const Insn&) {
    return 0xffffffffu;
}

std::uint32_t w1_atom(const Insn& insn) {
    return static_cast<std::uint32_t>(insn.src2_reg) | (insn.imm << kMemOffsetShift);
}

std::uint32_t word1_for(const Insn& insn) {
    if (has_no_operands(insn.op)) {
        return 0;  // EXIT / NOP
    }
    using Fn = std::uint32_t (*)(const Insn&);
    struct Entry {
        Op op;
        Fn fn;
    };
    static constexpr Entry kTable[] = {
        {Op::S2R, w1_zero},        {Op::BarSync, w1_barsync}, {Op::Bra, w1_imm_raw},
        {Op::CallRel, w1_imm_raw}, {Op::RetRel, w1_imm_raw},  {Op::StE, mem_word1},
        {Op::StgE, mem_word1},     {Op::LdgE, mem_word1},     {Op::StsE, mem_word1},
        {Op::LdsE, mem_word1},     {Op::StlE, mem_word1},     {Op::LdlE, mem_word1},
        {Op::LdE, mem_word1},      {Op::Atomg, w1_atom},      {Op::AtomgCas, w1_atom},
        {Op::Warpsync, w1_ones},   {Op::Ldgsts, w1_ldgsts},   {Op::Depbar, w1_depbar},
        {Op::Ldgdbar, w1_zero},    {Op::Hadd2, w1_hadd2},
    };
    for (const Entry& e : kTable) {
        if (e.op == insn.op) {
            return e.fn(insn);
        }
    }
    // `IMAD.MOV.U32 Rd, RZ, RZ, Rs`（0x7224）：源在 **Rc（w2 的低字节）**，w1 是 RZ。
    // 实测 ptxas：`IMAD.MOV.U32 R0, RZ, RZ, R20` → w0=0xff007224 **w1=0x000000ff** w2=0x078e0014
    // （先把 w1 也写成源是**错的** —— 语义碰巧等价（0*Rs+Rs=Rs）但字节和 ptxas 不一致）。
    if (word1_is_reg(insn)) {
        return reg_word1(insn);
    }
    std::uint32_t word = insn.imm_is_const
                             ? ((insn.imm << kConstShift) | const_bank_field(insn.const_bank))
                             : insn.imm;
    // `sub` 不换 opcode，而是把第三源取反（实测 bit 63）。
    // `~Rb`（64 位减法高半的 `IADD3.X`）**同一位**：见 spike/sub64/ 的两行 ptxas 样本
    // （`-Rb` → w1=0x80006000、`~Rb` → w1=0x8000000b，都只置 bit31）。
    if (insn.op == Op::Iadd3 && (insn.negate || insn.not_b)) {
        word |= kNegateBit;
    }
    return word;
}

// IMAD 家族（IMAD.MOV / IMAD.WIDE）共用 0x078e00ff 骨架。
// **IMAD.WIDE 的有符号档多一个 bit 9**（实测 0x078e02ff vs 0x078e00ff）。
std::uint32_t imad_word2(const Insn& insn) {
    // IMAD.WIDE 的第三源（Rc，64 位加数）在 w2 的低字节（实测 0x078e0002，Rc=R2）。
    if (insn.op == Op::ImadWide) {
        const std::uint32_t rc =
            (insn.rc_reg >= 0) ? static_cast<std::uint32_t>(insn.rc_reg) : 0xffu;
        return (kImadLop3Word2 & ~0xffu) | rc | (insn.wide_unsigned ? 0u : 0x200u);
    }
    return kImadLop3Word2;
}

// IADD3 的两个「带进位」形态（64 位加法的两半，实测见 spike/add64/）：
//   低半 IADD3   Rd, Pn, Ra, Rb, RZ      w2 = 0x07f1e0ff | (pred << 17)
//   高半 IADD3.X Rd, Ra, Rb, RZ, Pn, !PT w2 = 0x007fe4ff | (pred << 23)
// 谓词号 = 7（PT，即"不写进位"）时低半正好是 0x07ffe0ff —— 与既有 golden 一致。
// 两个位域都逐值验过：低半 P0/P1/P2 → 0x07f1e0ff/0x07f3e0ff/0x07f5e0ff；
// 高半用「改字节让 nvdisasm 判定」扫过 0..7（P0..P6 + PT）。
std::uint32_t iadd3_word2(const Insn& insn) {
    if (insn.carry_in >= 0) {
        // ⚠️ 这个分支**不看** `iadd3_neg_a`：`.X` 的骨架（0x007fe4ff）里那个位没量过。
        // 组合形态被 `validate` 挡在门外（`BadOperandCombo`），不会走到这里带 neg_a。
        return 0x007fe4ffu | (static_cast<std::uint32_t>(insn.carry_in) << 23);
    }
    // 第一源（Ra）取负 = bit8（0x100）：`IADD3 Rd, -Rd, 0x1f, RZ` → 0x07ffe1ff（ptxas 实测）。
    const std::uint32_t neg_a = insn.iadd3_neg_a ? 0x100u : 0u;
    return 0x07f1e0ffu | neg_a | (static_cast<std::uint32_t>(insn.carry_out) << 17);
}

// 寄存器型的 word2 修饰字，逐 op 实测所得：
//   IMAD.MOV 与 LOP3 共用 0x078e00ff 的骨架（LOP3 把 LUT 填进 byte1）
//   MOV 只要 0x00000f00；SHF 是 0x000006ff；EXIT 是 0x03800000
// IMAD 家族的 word2：`kImadLop3Word2` 骨架 + **有符号位 0x200** + **Rc（低字节）**。
// （早先是为了压 `word2_of_reg` 的 CCN 才抽出来的；现在 w2 是单张表，抽出来仍好读。）
std::uint32_t imad_rc_word2(const Insn& insn) {
    return (kImadLop3Word2 & ~0xffu) | (insn.imad_signed ? 0x200u : 0u) |
           static_cast<std::uint32_t>(insn.rc_reg);
}

// 寄存器型的 w2（**表驱动**：加一条 = 加一行）。
std::uint32_t w2_mov_const(const Insn&) {
    return 0x00000f00u;
}
std::uint32_t w2_lop3(const Insn& insn) {
    return kImadLop3Word2 | (static_cast<std::uint32_t>(insn.lut) << 8);
}
// `SHF.L.U32 Rd, Ra, imm, RZ` 的 w2 = 0x000006ff（Rc 槽 = RZ）；
// `SHF.L.U64.HI Rd, Ra, imm, Rc`（`shl.b64` 的高半，2026-12-25 实测）w2 = 0x00010200 | Rc
// （`SHF.L.U64.HI R7, R4, 0x2, R5` → w2 = 0x00010205）。
std::uint32_t w2_shfl(const Insn& insn) {
    if (insn.op == Op::ShfL && insn.shf_u64) {
        return 0x00010200u | static_cast<std::uint32_t>(insn.rc_reg);
    }
    return 0x000006ffu;
}
std::uint32_t w2_uldc64(const Insn&) {
    return 0x00000a00u;
}

// 访存的 word2。表驱动：加一类访存 = 加一行（原先是一串 if，加 shared 宽度后到 13）。
// 宽度标志在 byte1（bit 72..79）。实测 u32 = 0x19、u8 = 0x11，差 bit 75。
//
// 宽度码（shared / local 共用一套，spike/lowcost-batch/ 实测）：
//   u16 = 0x400、u32 = 0x800、.64 = 0xa00、u8 = 0x000（local 的 `STL.U8` 实测）。
std::uint32_t mem_width_code(MemWidth w) {
    static const std::pair<MemWidth, std::uint32_t> kTable[] = {
        {MemWidth::U16, 0x0400u},
        {MemWidth::U32, 0x0800u},
        {MemWidth::U64, 0x0a00u},
    };
    for (const auto& [width, code] : kTable) {
        if (width == w) {
            return code;
        }
    }
    return 0x0000u;
}

// local（`STL` / `LDL`）：0x00100800（u32）/ 0x00100a00（.64）/ 0x00100000（u8）。
std::uint32_t w2_mem_local(const Insn& insn) {
    return 0x00100000u | mem_width_code(insn.width);
}

// shared（`STS` / `LDS`）：**宽度码本身**，不带 0x4000（那是 `.X4` 缩放档）。
//
// ⚠️ 2026-12-25 订正：`spike/sass-shared/` 当年量到的是 ptxas 的 `[Ra.X4]` 形态
// （寄存器里放的是**字索引**，字节 = R×4）；而 ctxas 的 lowering 一直往寄存器里放
// **字节偏移**（`mov.u64 %rd, <shared符号>` 给的是字节、`add.s64` 也是字节）→
// 两者一配就 4 倍化 → 真机 700。ptxas 对字节寻址的形态是 w2 = 宽度码
// （实测 `STS [0x8], R0` → w2 = 0x800、`STS.64` → 0xa00、`LDS R16, [R9]` → 0x800）。
std::uint32_t w2_mem_shared(const Insn& insn) {
    return mem_width_code(insn.width);
}

// LDG.E（`ld.global.*`）：只读档（`ld.global.nc`）与普通档同 opcode，只差 bit15（0x8000）。
std::uint32_t w2_mem_ldg(const Insn& insn) {
    return kLdgWord2U32 | (insn.ldg_constant ? 0x8000u : 0u);
}

// generic `LD.E`：w2 与 LDG.E 差 byte2（0x10 vs 0x1e）。
// 宽度：`LD.E.64` 实测 0x0c101b00（u32 的 0x0c101900 加 0x200，spike/wmma/ ld_c）。
std::uint32_t w2_mem_generic_ld(const Insn& insn) {
    return insn.width == MemWidth::U64 ? 0x0c101b00u : 0x0c101900u;
}

// STG.E / ST.E：u8 一档、u32 一档（宽度标志在 byte1，实测 u32 = 0x19、u8 = 0x11）。
std::uint32_t w2_mem_stg(const Insn& insn) {
    if (insn.width == MemWidth::U64) {
        return kStgWord2U32 | 0x200u;  // `ST.E.64` = 0x0c101b04（spike/wmma/ st_d）
    }
    return insn.width == MemWidth::U8 ? kStgWord2U8 : kStgWord2U32;
}

// 控制字。ISETP 实测是 0x000fe400，与其余指令共用的 kControlWord 不同 ——
// 这一点在 spike/sass-pred 的样本里直接可见，不需要额外推测。
std::uint32_t word3_for(const Insn& insn) {
    std::uint32_t base = (is_isetp(insn.op) || is_fsetp(insn.op)) ? kIsetpWord3 : kControlWord;
    // 屏障两个字段（基准里 wbar/rbar = 7「不用」、wait = 0）。只在模型填过时才动。
    if (insn.wbar != 7 || insn.wait_mask != 0) {
        base = (base & ~(7u << 14) & ~(0x3fu << 20)) |
               (static_cast<std::uint32_t>(insn.wbar) << 14) |
               (static_cast<std::uint32_t>(insn.wait_mask) << 20);
    }
    if (insn.stall_extra == 0) {
        return base;
    }
    // stall 字段（bit 9..12）= 基准值 + 等待模型算的额外拍数，封顶 15。
    const std::uint32_t base_stall = (base >> kStallShift) & 0xfu;
    std::uint32_t stall = base_stall + insn.stall_extra;
    if (stall > 15u) {
        stall = 15u;
    }
    return (base & ~(0xfu << kStallShift)) | (stall << kStallShift);
}

namespace {

bool is_load_op(Op op) {
    return op == Op::LdgE || op == Op::LdE || op == Op::LdsE || op == Op::LdlE;
}

// 「可能被读」的寄存器号（**保守超集**：多算只会多等，少算就会读到旧值）。
void scoreboard_uses(const Insn& insn, std::vector<int>& out) {
    const int cand[] = {insn.src_tail, insn.addr_reg, insn.src2_reg, insn.rc_reg, insn.dst};
    for (int r : cand) {
        if (r >= 0 && r < kRz) {
            out.push_back(r);
        }
    }
}

// 这条指令**写**了哪些寄存器（只有访存读；64 位宽是成对的两个号）。
void scoreboard_defs(const Insn& insn, std::vector<int>& out) {
    if (!is_load_op(insn.op)) {
        return;
    }
    out.push_back(insn.dst);
    if (insn.width == MemWidth::U64) {
        out.push_back(insn.dst + 1);
    }
}

// ③ 这条指令读了某个屏障盖着的寄存器 → 把那位放进它的 wait_mask。
void scoreboard_mark(Insn& in, const bool* busy, const std::vector<int>* covered) {
    std::vector<int> uses;
    scoreboard_uses(in, uses);
    for (int k = 0; k < 6; ++k) {
        if (!busy[k]) {
            continue;
        }
        const bool hit = std::any_of(uses.begin(), uses.end(), [&](int r) {
            return std::find(covered[k].begin(), covered[k].end(), r) != covered[k].end();
        });
        if (hit) {
            in.wait_mask = static_cast<std::uint8_t>(in.wait_mask | (1u << k));
        }
    }
}

// ② 给访存读占一个屏障号；6 个都在飞就先等全部、再从 0 号复用（保守但简单）。
void scoreboard_assign(Insn& in, bool* busy, std::vector<int>* covered) {
    std::vector<int> defs;
    scoreboard_defs(in, defs);
    if (defs.empty()) {
        return;
    }
    int k = -1;
    for (int j = 0; j < 6; ++j) {
        if (!busy[j]) {
            k = j;
            break;
        }
    }
    if (k < 0) {
        in.wait_mask = static_cast<std::uint8_t>(in.wait_mask | 0x3fu);
        for (int j = 0; j < 6; ++j) {
            busy[j] = false;
            covered[j].clear();
        }
        k = 0;
    }
    busy[k] = true;
    covered[k] = defs;
    in.wbar = static_cast<std::uint8_t>(k);
}

// ④ 屏障盖着的寄存器都过了「最后一次被读」→ 释放这个号。
void scoreboard_release(std::size_t i, const std::map<int, std::size_t>& last_use, bool* busy,
                        std::vector<int>* covered) {
    for (int k = 0; k < 6; ++k) {
        if (!busy[k]) {
            continue;
        }
        const bool done = std::all_of(covered[k].begin(), covered[k].end(), [&](int r) {
            const auto it = last_use.find(r);
            return it == last_use.end() || it->second <= i;
        });
        if (done) {
            busy[k] = false;
            covered[k].clear();
        }
    }
}

// 有回边（负偏移的 BRA）就**不释放**屏障号：线性扫出来的「最后一次被读」看不见循环
// —— 循环里「先用、再装」的寄存器会被提前释放，下一圈的读就没有 wait 了。
bool has_backward_branch(const std::vector<Insn>& insns) {
    for (const Insn& in : insns) {
        if (is_branch(in.op) && static_cast<std::int32_t>(in.imm) < 0) {
            return true;
        }
    }
    return false;
}

}  // namespace

// ── 寄存器 RAW（相邻）需要多少拍（sm_89 实测，spike/wait-model/ §8）──────────────
// 只给**量过**的族抬：整数管线 5 拍、FMUL 4 拍。**没量过的一律 0 = 不动**
// （默认 `kControlWord` 的 stall 0 = 等到一切都就绪，安全只是慢）。
// ⚠️ `I2F` 不在表里 —— 实测它**任何 stall（≤15）都盖不住**（§8 第 3 条），不能抬。
std::uint8_t register_latency(Op op) {
    static const std::pair<Op, std::uint8_t> kTable[] = {
        {Op::Iadd3, 5},      {Op::Lop3, 5},         {Op::ShfL, 5},     {Op::ShfRImm, 5},
        {Op::ShfRReg, 5},    {Op::Imnmx, 5},        {Op::SelReg, 5},   {Op::SelImm, 5},
        {Op::PrmtReg, 5},    {Op::PrmtImm, 5},      {Op::ImadImm, 5},  {Op::ImadMovReg, 5},
        {Op::ImadMovImm, 5}, {Op::ImadMovConst, 5}, {Op::ImadWide, 5}, {Op::Iabs, 5},
        {Op::FmulConst, 4},  {Op::FmulReg, 4},
    };
    for (const auto& [o, lat] : kTable) {
        if (o == op) {
            return lat;
        }
    }
    return 0;
}

// 这条指令**写** GPR 吗（谓词 / UR / 无操作数 / 分支 / 访存[读走 scoreboard] 都不算）。
bool writes_gpr(const Insn& insn) {
    if (is_mem(insn.op)) {
        return is_load_op(insn.op);
    }
    if (is_isetp(insn.op) || is_fsetp(insn.op) || has_no_operands(insn.op) || is_branch(insn.op) ||
        insn.op == Op::CallRel || insn.op == Op::RetRel || insn.op == Op::BarSync ||
        insn.op == Op::Uldc64) {
        return false;
    }
    return true;
}

// 谓词 RAW（相邻）的目标 stall（总拍数）：实测 3 拍不够、4 拍起稳定通过
// （min_shared64.ptx：ISETP 基准 2 → 抬到 4）。见 spike/wait-model/ 的扫描表。
inline constexpr std::uint8_t kPredReadStall = 4;

// ── 等待模型（spike/wait-model/）──────────────────────────────────────────────
// `kIsetpWord3` 自带 stall=2，但**谓词写完要 3 拍才读得到**：紧挨着的那条去读它
// 刚写的谓词会拿到旧值（`setp.eq.s64` 的 EQ 快路就是这么错的 —— 比较恒假）。
// 把**前一条**的 stall 抬到 3（即长 1 拍）就对；再读到别的指令上不行（实测过）。
// 只处理「相邻」这一种：距离 ≥2 时 2 拍已经够（同一条 e2e 判据验过）。
bool is_sel_op(Op op) {
    return op == Op::SelReg || op == Op::SelImm || op == Op::FselReg || op == Op::FselImm;
}

// 这条指令**定义**了哪个谓词（0..7；7 = PT = 丢弃）。-1 = 不产谓词。
int pred_def_of(const Insn& insn) {
    if (!is_isetp(insn.op) && !is_fsetp(insn.op)) {
        return -1;
    }
    return insn.dst;  // ISETP / FSETP 的 dst 就是目标谓词号
}

// 这条指令**读**了哪些谓词（位掩码）：ISETP 的合并谓词 / .EX 的额外谓词、
// SEL/FSEL 与 BRA 的那个谓词。
std::uint8_t pred_uses_of(const Insn& insn) {
    std::uint8_t mask = 0;
    if (is_isetp(insn.op) || is_fsetp(insn.op)) {
        if (insn.isetp_combine != 7) {
            mask |= static_cast<std::uint8_t>(1u << insn.isetp_combine);
        }
        if (insn.isetp_ex && insn.isetp_ex_pred != 7) {
            mask |= static_cast<std::uint8_t>(1u << insn.isetp_ex_pred);
        }
    }
    if (is_sel_op(insn.op) || is_branch(insn.op)) {
        if (insn.pred != 7) {
            mask |= static_cast<std::uint8_t>(1u << insn.pred);
        }
    }
    return mask;
}

// 「单源 / 比较选择」类的 w2（I2F / SHF.R / IMNMX / F2I / FRND / SEL / PRMT / FFMA …）：
// 每个 op 的 w2 都是「固定骨架 + 有符号位 + 自己的小字段」，逐 op 一个 3~6 行的函数。
std::uint32_t w2_i2f(const Insn& insn) {
    // 0x00201000（无符号）/ 0x00201400（有符号，bit 10 = 0x400）；舍入位在 bit 14..15
    // （rn=0/rm=1/rp=2/rz=3 四种都实测）—— ctxas 只发 `.rn`，别的在 lower 层就报错。
    return insn.src_unsigned ? 0x00201000u : 0x00201400u;
}

std::uint32_t w2_shfr(const Insn& insn) {
    // 骨架 0x400 | 低字节 = 被移位的源（rc_reg）；bit9（0x200）= 无符号；
    // bit16（0x10000）= `.HI`、bit12（0x1000）= 右移（`.R`）、bit11（0x800）= `.W`（环绕）：
    //   SHF.R.S32.HI   → 0x00011400        SHF.R.U32.HI   → 0x00011600
    //   SHF.R.W.U32    → 0x00001e00        SHF.L.W.U32.HI → 0x00010e00
    // `.HI` 在 `.W` 档里**只跟左移走**（实测逐条见 spike/shfwrap/）。
    // `SHF.R.U64`（64 位右移的低半，funnel 型）：w2 = 0x1200 | rc —— **没有** `.HI` 档的
    // 0x10000，也**没有** 0x400 那个底（实测 `SHF.R.U64 R13, R13, 0x2, R0` → 0x00001200）。
    if (insn.shf_u64) {
        return 0x1000u | 0x200u | static_cast<std::uint32_t>(insn.rc_reg);
    }
    std::uint32_t w = 0x400u | static_cast<std::uint32_t>(insn.rc_reg);
    if (insn.src_unsigned) {
        w |= 0x200u;
    }
    if (!insn.shf_wrap) {
        return w | 0x11000u;
    }
    return w | 0x800u | (insn.shf_left ? 0x10000u : 0x1000u);
}

// ISETP 的 BoolOp 两个位（查表，别写成 if 链）。
//   AND=0 / OR=0x400 / XOR=0x800（ptxas：`ISETP.GT.OR …` → 0x04704670、`.XOR` → 0x04724a70）。
std::uint32_t boolop_bits(std::uint8_t boolop) {
    static constexpr std::uint32_t kBits[] = {0x0u, 0x400u, 0x800u};
    return kBits[boolop % 3];
}

std::uint32_t w2_fsetp(const Insn& insn) {
    // 与 ISETP 同一个位域（骨架 0x03f00000、目标谓词 << 17、合并谓词 << 23），
    // 但比较码是 **4 位**（bit12..15）且**没有** ISETP 那个 0x70 的 U32/S32 尾。
    return (0x03f00000u & ~(7u << 23)) | (static_cast<std::uint32_t>(insn.isetp_combine) << 23) |
           (static_cast<std::uint32_t>(insn.cmp) << 12) |
           (static_cast<std::uint32_t>(insn.dst) << 17);
}

std::uint32_t w2_frnd(const Insn& insn) {
    // 0x00201000 骨架 | 舍入 << 14（rn=0 / rm=1 / rp=2 / rz=3）。
    // 实测：rni 0x00201000 / rmi 0x00205000 / rpi 0x00209000 / rzi 0x0020d000（spike/frnd/）。
    return 0x00201000u | (static_cast<std::uint32_t>(insn.f2i_round) << 14);
}

std::uint32_t w2_f2i(const Insn& insn) {
    // 0x00203000 骨架 | 0x100（有符号）| 舍入 << 14（rn=0 / rm=1 / rp=2 / rz=3）。
    // 实测：rni 0x00203100 / rmi 0x00207100 / rpi 0x0020b100 / rzi 0x0020f100，
    //       U32 各少 0x100（spike/f2i/）。
    return 0x00203000u | (insn.src_unsigned ? 0u : 0x100u) |
           (static_cast<std::uint32_t>(insn.f2i_round) << 14);
}

std::uint32_t w2_prmt(const Insn& insn) {
    // PRMT 的 w2 就是**第二个数据字 b（低字节）**；没有别的位（spike/prmt/ 三种形态都是 0）。
    return static_cast<std::uint32_t>(insn.rc_reg);
}

std::uint32_t w2_sel(const Insn& insn) {
    // 谓词在 w2 的 bit23..25、取反在 bit26 —— 与 ISETP 的**合并谓词**同一个位域
    // （spike/selp/ 实测：P0 → 0；!P1 → 0x04800000；!P2 → 0x05000000）。
    return (static_cast<std::uint32_t>(insn.pred) << 23) | (insn.pred_not ? 0x04000000u : 0u);
}

std::uint32_t w2_ffma(const Insn& insn) {
    // FFMA 的 w2 就是 **Rc（低字节）** —— 与 IMAD 的 `rc_reg` 同一个位置。
    // 实测 0x00000007（没有 FADD/FMUL 的 0x00400000 位）。
    return static_cast<std::uint32_t>(insn.rc_reg);
}

std::uint32_t w2_imnmx(const Insn& insn) {
    // 0x03800000（min）| 0x04000000（max）| 0x200（有符号）—— 四种组合都实测（spike/imnmx/）。
    return 0x03800000u | (insn.imnmx_max ? 0x04000000u : 0u) | (insn.src_unsigned ? 0u : 0x200u);
}

// ATOMG 的 w2（2026-12-24 实测，spike/atom/）：
//   算术/逻辑族：`0x081ee1c4 | (op << 23) | (type << 9)`（基值里已含 bit27 与目的谓词 PT）
//   CAS（另一个 opcode）：`0x001ee100 | (type << 9) | new_reg`（新值在**低字节**）
// type 与 `src_unsigned` 同一套 3 位：0=u32·b32 / 1=s32 / 2=64 位 / 3=f32 / 5=s64 / 6=f64。
std::uint32_t w2_atomg(const Insn& insn) {
    const std::uint32_t type_bits = static_cast<std::uint32_t>(insn.atom_type) << 9;
    if (insn.op == Op::AtomgCas) {
        return 0x001ee100u | type_bits | static_cast<std::uint32_t>(insn.atom_new);
    }
    return 0x081ee1c4u | type_bits | (static_cast<std::uint32_t>(insn.atom_op) << 23);
}

// ── w2 的**单张**分派表 ────────────────────────────────────────────────────
// 2026-12：`word2_of_reg` / `word2_unary` / `word2_special` / `word2_of_mem` 四张表
// 合成这一张。原先加一条指令要先判断「它该进哪张表」（还带顺序依赖：
// word2_special 先跑、再 word2_of_reg、访存单独一路），现在**一条指令一行**。
// 顺序无关：按 `Op` 精确匹配。
//
// 原来写在 `word2_for` if 链里的特例（无操作数 / 分支 / CALL·RET / isetp 公式 / 浮点）
// 各自是一个 2~5 行的小函数，也在这张表里 —— 别再把它们写回 if 链（那正是 CCN 的来源）。

std::uint32_t w2_s2r(const Insn& insn) {  // SR 编号在 byte1（spike/sass-s2r/）
    return static_cast<std::uint32_t>(insn.sr) << 8;
}

std::uint32_t w2_barsync(const Insn&) {  // 恒 0x00010000（spike/sass-bar/）
    return kBarSyncWord2;
}

std::uint32_t w2_zero(const Insn&) {  // NOP 与 IABS 的 w2 实测恒 0
    return 0x00000000u;
}

// FLO.U32 的 w2 = 0x000e0000（ptxas 实测：`FLO.U32 R6, R1` → 0x000fc000 000e0000）。
std::uint32_t w2_flo(const Insn&) {
    return 0x000e0000u;
}

// HMMA.16816.F32 的 w2：`0x1800 | Rc`（0x1800 = `.16816.F32` 的形态位；Rc 在低字节）。
std::uint32_t w2_hmma(const Insn& insn) {
    return 0x00001800u | static_cast<std::uint32_t>(insn.rc_reg);
}

// `LDGSTS` 的 w2：0x0b921844 + 宽度码（4→0、8→0x200、16→0x400）− (cg ? 0x20000 : 0)。
// 实测：`.E` 0x0b921844 / `.E.64` 0x0b921a44 / `.E.128` 0x0b921c44 / `.E.BYPASS.128` 0x0b901c44。
std::uint32_t w2_ldgsts(const Insn& insn) {
    const std::uint32_t code = insn.cp_bytes == 16 ? 0x400u : insn.cp_bytes == 8 ? 0x200u : 0u;
    return 0x0b921844u + code - (insn.cp_bypass ? 0x20000u : 0u);
}

// `F2FP.F16.F32.PACK_AB` 的 w2 = Rc（低字节；我们恒填 RZ = 0xff）。
std::uint32_t w2_f2fp(const Insn& insn) {
    return static_cast<std::uint32_t>(insn.rc_reg);
}

// `HADD2.F32` 的 w2 恒 0x00004100（实测）。
std::uint32_t w2_hadd2(const Insn&) {
    return 0x00004100u;
}

std::uint32_t w2_exit(const Insn&) {  // EXIT 与 BRA 同值
    return kExitBraWord2;
}

std::uint32_t w2_bra(const Insn& insn) {
    // 0x03800000（与 EXIT 同值）**加上负偏移的符号扩展**。
    // 回边（负偏移）实测 ptxas：`@P0 BRA 0x320`（-0x70）→ w1=0xffffff90、w2=0x0383ffff。
    // 偏移的高位在 w2 的低 18 位里：正偏移是 0，负偏移要补成全 1（0x3ffff）。
    // 早先注释把 0x0383ffff 当成「跳到自己那条死代码的异类」→ 负偏移编成
    // `BRA 0x100000060`（见 spike/sass-pred/README.md 的订正）。
    const bool negative = static_cast<std::int32_t>(insn.imm) < 0;
    return kExitBraWord2 | (negative ? 0x3ffffu : 0u);
}

std::uint32_t w2_call_ret(const Insn& insn) {
    // CALL / RET 的 word2 底是 0x03c00000（不是 BRA/EXIT 的 0x03800000）+ 负偏移补 0x3ffff。
    const bool neg = static_cast<std::int32_t>(insn.imm) < 0;
    return kCallWord2 | (neg ? 0x3ffffu : 0u);
}

// ISETP 的 w2：骨架 0x03f00070 + 比较码(bit12..14) + 目标谓词(bit17..19) +
// 合并谓词(bit23..25，7 = PT) + 额外谓词(bit4..6) + 有符号(bit9) / .EX(bit8) / BoolOp。
// 实测（spike/isetp64/、spike/movpred/）：signed GT P1 → 0x03f24270；
// EX P0(GT) → 0x03f04300、EX P1(GE) → 0x03f26310。
std::uint32_t w2_isetp(const Insn& insn) {
    std::uint32_t out = (kIsetpWord2 & ~(7u << 23) & ~(7u << 4)) |
                        (static_cast<std::uint32_t>(insn.isetp_combine) << 23) |
                        (static_cast<std::uint32_t>(insn.cmp) << 12) |
                        (static_cast<std::uint32_t>(insn.dst) << 17) |
                        (static_cast<std::uint32_t>(insn.isetp_ex_pred) << 4);
    if (insn.isetp_signed) {
        out |= 0x200u;
    }
    if (insn.isetp_ex) {
        out |= 0x100u;
    }
    return out | boolop_bits(insn.isetp_boolop);  // AND=0 / OR=0x400 / XOR=0x800
}

std::uint32_t w2_fp_arith(const Insn& insn) {
    // FADD 是 0；FMUL 多一个 0x00400000（spike/sass-fadd 实测）。
    return is_fmul(insn.op) ? 0x00400000u : 0x00000000u;
}

std::uint32_t word2_for(const Insn& insn) {
    using Fn = std::uint32_t (*)(const Insn&);
    struct Entry {
        Op op;
        Fn fn;
    };
    static constexpr Entry kTable[] = {
        // ── IMAD 家族（共用 0x078e00ff 骨架 + 有符号位 + Rc）
        {Op::ImadMovImm, imad_rc_word2},
        {Op::ImadMovConst, imad_rc_word2},
        {Op::ImadMovReg, imad_rc_word2},
        {Op::ImadImm, imad_rc_word2},
        {Op::ImadWide, imad_word2},
        {Op::MovConst, w2_mov_const},
        // ── 整数算术
        {Op::Iadd3, iadd3_word2},
        {Op::Lop3, w2_lop3},
        {Op::ShfL, w2_shfl},
        {Op::ShfRImm, w2_shfr},
        {Op::ShfRReg, w2_shfr},
        {Op::Imnmx, w2_imnmx},
        {Op::I2F, w2_i2f},
        {Op::F2I, w2_f2i},
        {Op::FRND, w2_frnd},
        {Op::Iabs, w2_zero},
        // ── 选择 / 乘加 / 置换
        {Op::FfmaReg, w2_ffma},
        {Op::FfmaImm, w2_ffma},
        {Op::SelReg, w2_sel},
        {Op::SelImm, w2_sel},
        {Op::FselReg, w2_sel},
        {Op::FselImm, w2_sel},
        {Op::PrmtReg, w2_prmt},
        {Op::PrmtImm, w2_prmt},
        // ── 浮点
        {Op::FaddConst, w2_fp_arith},
        {Op::FaddImm, w2_fp_arith},
        {Op::FaddReg, w2_fp_arith},
        {Op::FmulConst, w2_fp_arith},
        {Op::FmulReg, w2_fp_arith},
        // ── 比较
        {Op::FsetpReg, w2_fsetp},
        {Op::FsetpImm, w2_fsetp},
        {Op::IsetpReg, w2_isetp},
        {Op::IsetpImm, w2_isetp},
        // ── 控制流 / 无操作数
        {Op::Exit, w2_exit},
        {Op::Nop, w2_zero},
        {Op::Bra, w2_bra},
        {Op::CallRel, w2_call_ret},
        {Op::RetRel, w2_call_ret},
        // ── 特殊寄存器 / barrier / uniform
        {Op::S2R, w2_s2r},
        {Op::BarSync, w2_barsync},
        {Op::Uldc64, w2_uldc64},
        // ── 访存（global / generic / local / shared）
        {Op::StE, w2_mem_stg},
        {Op::StgE, w2_mem_stg},
        {Op::LdgE, w2_mem_ldg},
        {Op::LdE, w2_mem_generic_ld},
        {Op::StlE, w2_mem_local},
        {Op::LdlE, w2_mem_local},
        {Op::StsE, w2_mem_shared},
        {Op::LdsE, w2_mem_shared},
        // ── 原子（`atom.global.*` → ATOMG / ATOMG.E.CAS）
        {Op::Atomg, w2_atomg},
        {Op::AtomgCas, w2_atomg},
        // ── 位操作：popc / brev 的 w2 恒 0；FLO（clz 的第一条）是 0x000e0000
        {Op::Popc, w2_zero},
        {Op::Brev, w2_zero},
        {Op::Flo, w2_flo},
        {Op::Hmma, w2_hmma},
        {Op::Warpsync, w2_exit},
        {Op::Ldgsts, w2_ldgsts},
        {Op::Ldgdbar, w2_zero},
        {Op::Depbar, w2_zero},
        {Op::F2fp, w2_f2fp},
        {Op::Hadd2, w2_hadd2},
    };
    for (const Entry& e : kTable) {
        if (e.op == insn.op) {
            return e.fn(insn);
        }
    }
    return 0;
}

std::string reg_name(int reg) {
    if (reg == kRz) {
        return "RZ";
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "R%d", reg);
    return buf;
}

std::string src_of(const Insn& insn) {
    if (insn.src2_reg >= 0) {
        return reg_name(insn.src2_reg);
    }
    char buf[32];
    if (insn.imm_is_const) {
        std::snprintf(buf, sizeof(buf), "c[0x%x][0x%x]", static_cast<unsigned>(insn.const_bank),
                      insn.imm);
    } else {
        std::snprintf(buf, sizeof(buf), "0x%x", insn.imm);
    }
    return buf;
}

// uniform register 的写法是 `URn`（与 `Rn` 是不同的寄存器堆）。
std::string ur_name(int ur) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "UR%d", ur);
    return buf;
}

std::string lut_of(std::uint8_t lut) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "0x%02x", lut);
    return buf;
}

// 地址操作数：`[R2.64]` 或 `[R2.64+0x10]`。
std::string addr_of(const Insn& insn) {
    // local（STL/LDL）的地址是 32 位，nvdisasm 不打印 `.64`（`STL [R1], R0`）。
    const char* suf = (insn.op == Op::StlE || insn.op == Op::LdlE) ? "" : ".64";
    std::string text = "[" + reg_name(insn.addr_reg) + suf;
    if (insn.imm != 0) {
        char buf[24];
        std::snprintf(buf, sizeof(buf), "+0x%x", insn.imm);
        text += buf;
    }
    return text + "]";
}

// `FFMA Rd, Ra, Rb, Rc` —— 与 IMAD 同构的四操作数（第三源在 w2 低字节）。
std::string format_ffma(const Insn& insn) {
    return "FFMA " + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " + src_of(insn) +
           ", " + reg_name(insn.rc_reg);
}

// `IABS Rd, Rs` —— 与 I2F 同形（源在 w1）。
// `FRND[.{TRUNC|FLOOR|CEIL}] Rd, Rs` —— 与 nvdisasm 同形（rni 不写舍入名）。
std::string format_frnd(const Insn& insn) {
    static const char* const kSuffix[] = {"", ".TRUNC", ".FLOOR", ".CEIL"};
    // 顺序对齐 f2i_round：0=rni(无后缀) / 1=rmi(FLOOR) / 2=rpi(CEIL) / 3=rzi(TRUNC)
    const std::uint32_t r =
        insn.f2i_round == 0 ? 0 : (insn.f2i_round == 1 ? 2 : (insn.f2i_round == 2 ? 3 : 1));
    return "FRND" + std::string(kSuffix[r]) + " " + reg_name(insn.dst) + ", " +
           reg_name(insn.src2_reg);
}

// `F2I[.U32][.{TRUNC|FLOOR|CEIL}].NTZ Rd, Rs` —— 与 nvdisasm 同形（rni 不写舍入名）。
std::string format_f2i(const Insn& insn) {
    static const char* const kRound[] = {"", ".TRUNC", ".FLOOR", ".CEIL"};
    // 上表的顺序对齐 f2i_round 的取值：0=rni(无后缀) / 1=rmi(FLOOR) / 2=rpi(CEIL) / 3=rzi(TRUNC)
    const std::uint32_t r = insn.f2i_round;
    const char* suffix = kRound[r == 0 ? 0 : (r == 1 ? 2 : (r == 2 ? 3 : 1))];
    std::string out = "F2I";
    if (insn.src_unsigned) {
        out += ".U32";
    }
    out += suffix;
    out += ".NTZ " + reg_name(insn.dst) + ", " + reg_name(insn.src2_reg);
    return out;
}

// `PRMT Rd, Ra, <选择子>, Rb` —— 与 nvdisasm 的打印顺序一致（选择子是第 3 个操作数）。
std::string format_prmt(const Insn& insn) {
    return "PRMT " + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " + src_of(insn) +
           ", " + reg_name(insn.rc_reg);
}

// `SEL Rd, Ra, Rb, Pn` / `FSEL …` —— 谓词打印成 `P0` / `!P1`（与 nvdisasm 同形）。
std::string format_sel(const Insn& insn) {
    const bool fsel = insn.op == Op::FselReg || insn.op == Op::FselImm;
    std::string out = std::string(fsel ? "FSEL " : "SEL ") + reg_name(insn.dst) + ", " +
                      reg_name(insn.src_tail) + ", " + src_of(insn) + ", ";
    if (insn.pred_not) {
        out += "!";
    }
    return out + "P" + std::to_string(static_cast<int>(insn.pred));
}

std::string format_iabs(const Insn& insn) {
    return "IABS " + reg_name(insn.dst) + ", " + reg_name(insn.src2_reg);
}

std::string format_fp_arith(const Insn& insn) {
    // 浮点第二源只有常量 bank 或立即数，没有第三源（不像 IADD3 要补 RZ）。
    // 立即数原样输出十六进制位模式 —— 0x3f800000 渲染成十进制浮点会失真。
    const char* mnemonic = is_fmul(insn.op) ? "FMUL " : "FADD ";
    return std::string(mnemonic) + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " +
           src_of(insn);
}

// IMAD 家族两种写法：MOV 是 `Rd, RZ, RZ, src`，WIDE 是 `Rd, Rs, src, RZ`（目的成对）。
std::string format_imad(const Insn& insn) {
    if (insn.op == Op::ImadWide) {
        return std::string("IMAD.WIDE") + (insn.wide_unsigned ? ".U32" : "") + " " +
               reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " + src_of(insn) + ", " +
               reg_name(insn.rc_reg);
    }
    // 通用 `IMAD Rd, Ra, Rb, Rc`：ImadImm（Rb 立即数）或 Ra/Rb 不是 RZ 的 ImadMovReg。
    if (insn.op == Op::ImadImm || insn.src_tail != kRz || insn.src2_reg >= 0) {
        return "IMAD " + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " + src_of(insn) +
               ", " + reg_name(insn.rc_reg);
    }
    // `IMAD.MOV.U32 Rd, RZ, RZ, Rs` 别名（Ra = Rb = RZ、源在 Rc）。
    const std::string src = insn.op == Op::ImadMovReg ? reg_name(insn.rc_reg) : src_of(insn);
    return "IMAD.MOV.U32 " + reg_name(insn.dst) + ", RZ, RZ, " + src;
}

// IADD3 三种写法：普通 / 带进位输出（低半）/ `.X` 带进位输入（高半）。
std::string format_iadd3(const Insn& insn) {
    // 第三源的修饰：`-Rb`（减法）/ `~Rb`（64 位减法高半的按位非）。
    const char* const mod = insn.negate ? "-" : (insn.not_b ? "~" : "");
    // 第一源（Ra）取负：`clz.b32` 的第二条 `IADD3 Rd, -Rd, 0x1f, RZ`（w2 的 bit8）。
    std::string ra = reg_name(insn.src_tail);
    if (insn.iadd3_neg_a) {
        ra = "-" + ra;
    }
    if (insn.carry_in >= 0) {
        return "IADD3.X " + reg_name(insn.dst) + ", " + ra + ", " + mod + src_of(insn) + ", RZ, P" +
               std::to_string(insn.carry_in) + ", !PT";
    }
    if (insn.carry_out != 7) {
        return "IADD3 " + reg_name(insn.dst) + ", P" + std::to_string(insn.carry_out) + ", " + ra +
               ", " + mod + src_of(insn) + ", RZ";
    }
    return "IADD3 " + reg_name(insn.dst) + ", " + ra + ", " + mod + src_of(insn) + ", RZ";
}

// `HMMA.16816.F32 Rd, Ra, Rb, Rc` —— 四个操作数都是**寄存器组的起点**
// （dst/Ra/Rc 各 4 连号、Rb 2 连号）。`WARPSYNC 0xffffffff` 是 `.sync.aligned` 的产物。
std::string format_hmma(const Insn& insn) {
    return "HMMA.16816.F32 " + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " +
           reg_name(insn.src2_reg) + ", " + reg_name(insn.rc_reg);
}

// 十六进制小工具（LDGSTS 的共享偏移 / DEPBAR 的 N）。
std::string hex_u32(std::uint32_t value) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%x", value);
    return buf;
}

// `LDGSTS.E[.BYPASS][.64|.128] [Rd], [Rs.64]` —— 第一个方括号是**共享**地址（+ 共享偏移）、
// 第二个是 global 地址。`DEPBAR.LE SB0, N` / `LDGDEPBAR` 是 `cp.async` 的等待/提交组。
std::string format_ldgsts(const Insn& insn) {
    std::string head = "LDGSTS.E";
    if (insn.cp_bypass) {
        head += ".BYPASS";
    }
    if (insn.cp_bytes == 16) {
        head += ".128";
    } else if (insn.cp_bytes == 8) {
        head += ".64";
    }
    const std::string off = insn.imm == 0 ? "" : "+0x" + hex_u32(insn.imm);
    return head + " [" + reg_name(insn.dst) + off + "], [" + reg_name(insn.addr_reg) + ".64]";
}

// `cvt.rn.f16.f32` / `cvt.f32.f16` 的 SASS 形态（都带固定操作数：Ra = RZ）。
std::string format_f2fp(const Insn& insn) {
    return "F2FP.F16.F32.PACK_AB " + reg_name(insn.dst) + ", RZ, " + reg_name(insn.src2_reg);
}

std::string format_hadd2(const Insn& insn) {
    return "HADD2.F32 " + reg_name(insn.dst) + ", -RZ, " + reg_name(insn.src2_reg) + ".H0_H0";
}

std::string format_depbar(const Insn& insn) {
    return "DEPBAR.LE SB0, 0x" + hex_u32(insn.imm);
}

std::string format_ldgdbar(const Insn&) {
    return "LDGDEPBAR";
}

std::string format_warpsync(const Insn&) {
    return "WARPSYNC 0xffffffff";
}

// `POPC Rd, Rs` / `BREV Rd, Rs` / `FLO.U32 Rd, Rs` —— 源在 w1（`src2_reg`）、dst 在 w0.byte2。
// 三个共用（`clz.b32` 的第一条就是 FLO.U32，见 spike/misc-batch/）。
std::string format_bitop(const Insn& insn) {
    const char* name = insn.op == Op::Popc ? "POPC " : (insn.op == Op::Brev ? "BREV " : "FLO.U32 ");
    return std::string(name) + reg_name(insn.dst) + ", " + reg_name(insn.src2_reg);
}

std::string format_mov_const(const Insn& insn) {
    return "MOV " + reg_name(insn.dst) + ", " + src_of(insn);
}

std::string format_lop3(const Insn& insn) {
    return "LOP3.LUT " + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " + src_of(insn) +
           ", RZ, " + lut_of(insn.lut) + ", !PT";
}

std::string format_shfl(const Insn& insn) {
    if (insn.shf_u64) {  // `shl.b64` 的高半：funnel 的另一个源字在 Rc
        return "SHF.L.U64.HI " + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " +
               src_of(insn) + ", " + reg_name(insn.rc_reg);
    }
    return "SHF.L.U32 " + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " +
           src_of(insn) + ", RZ";
}

// 寄存器型的文本（**表驱动**；不认识的 op 打 `<unknown>`）。
std::string format_reg_insn(const Insn& insn) {
    using Fn = std::string (*)(const Insn&);
    struct Entry {
        Op op;
        Fn fn;
    };
    static constexpr Entry kTable[] = {
        {Op::ImadMovImm, format_imad}, {Op::ImadMovConst, format_imad},
        {Op::ImadMovReg, format_imad}, {Op::ImadImm, format_imad},
        {Op::ImadWide, format_imad},   {Op::MovConst, format_mov_const},
        {Op::Iadd3, format_iadd3},     {Op::Lop3, format_lop3},
        {Op::ShfL, format_shfl},
    };
    for (const Entry& e : kTable) {
        if (e.op == insn.op) {
            return e.fn(insn);
        }
    }
    return "<unknown>";
}

// 访存宽度后缀（`.U8` / `.U16` / `.64`；u32 档为空）。查表，别写成一串 ?:。
std::string mem_width_suffix(MemWidth w) {
    static const std::pair<MemWidth, const char*> kTable[] = {
        {MemWidth::U8, ".U8"},
        {MemWidth::U16, ".U16"},
        {MemWidth::U64, ".64"},
    };
    for (const auto& [width, text] : kTable) {
        if (width == w) {
            return text;
        }
    }
    return "";
}

std::string format_mem_insn(const Insn& insn) {
    struct Entry {
        Op op;
        const char* name;
        bool store;
    };
    static constexpr Entry kTable[] = {
        {Op::StE, "ST.E", true},    {Op::LdE, "LD.E", false}, {Op::StgE, "STG.E", true},
        {Op::LdgE, "LDG.E", false}, {Op::StsE, "STS", true},  {Op::LdsE, "LDS", false},
        {Op::StlE, "STL", true},    {Op::LdlE, "LDL", false},
    };
    for (const Entry& e : kTable) {
        if (e.op != insn.op) {
            continue;
        }
        std::string head = std::string(e.name) + mem_width_suffix(insn.width);
        if (insn.op == Op::LdgE && insn.ldg_constant) {
            head += ".CONSTANT";  // nvdisasm 的顺序：LDG.E[.宽度].CONSTANT
        }
        const std::string ops = e.store ? addr_of(insn) + ", " + reg_name(insn.dst)
                                        : reg_name(insn.dst) + ", " + addr_of(insn);
        return head + " " + ops;
    }
    return "<unknown>";
}

}  // namespace

// 相邻两条：**这一条之后要等几拍**（0 = 不动）。两个判据：谓词 RAW / 寄存器 RAW。
std::uint8_t needed_stall(const Insn& a, const Insn& b) {
    std::uint8_t need = 0;
    const int pd = pred_def_of(a);
    if (pd >= 0 && pd <= 6 && (pred_uses_of(b) & (1u << pd)) != 0) {
        need = kPredReadStall;
    }
    const std::uint8_t lat = writes_gpr(a) ? register_latency(a.op) : 0;
    if (lat != 0) {
        std::vector<int> uses;
        scoreboard_uses(b, uses);
        if (std::find(uses.begin(), uses.end(), a.dst) != uses.end()) {
            need = std::max(need, lat);
        }
    }
    return need;
}

void apply_wait_model(std::vector<Insn>& insns) {
    for (std::size_t i = 0; i + 1 < insns.size(); ++i) {
        const std::uint8_t need = needed_stall(insns[i], insns[i + 1]);
        if (need == 0) {
            continue;
        }
        // 基准 stall（ISETP/FSETP 自带 2，其余 0）→ 换算成 stall_extra
        const std::uint32_t base = (is_isetp(insns[i].op) || is_fsetp(insns[i].op))
                                       ? ((kIsetpWord3 >> kStallShift) & 0xfu)
                                       : 0u;
        const std::uint8_t extra = need > base ? static_cast<std::uint8_t>(need - base) : 0u;
        if (insns[i].stall_extra < extra) {
            insns[i].stall_extra = extra;
        }
    }
}

// ── scoreboard（屏障）模型（spike/wait-model/ §2）──────────────────────────────
// ptxas 给「变长延迟」的读（LDG / LD.E / LDS / LDL）挂**写屏障**、消费者用**等待掩码**等它
// （固定延迟的 ALU 靠 stall；见 apply_wait_model）。ctxas 之前完全没有这一层 ——
// 全绿是因为 `kControlWord` 的 stall=0 语义是「等到一切都就绪」，把洞盖住了。
//
// 做法（保守即可，多等只是慢）：
//   ① 每个寄存器在本段里的**最后一次被读**（用保守的 uses 集合算）；
//   ② 走到访存读 → 占一个空闲屏障号，记下它写的寄存器；
//   ③ 走到任何指令 → 若它读的寄存器被某个屏障盖着，就把那一位放进它的 wait_mask；
//   ④ 屏障盖着的寄存器全过了「最后一次被读」→ 释放屏障号给后面的用。

void apply_scoreboards(std::vector<Insn>& insns) {
    const bool may_loop = has_backward_branch(insns);
    std::map<int, std::size_t> last_use;  // ① 每个寄存器最后一次被读的下标
    for (std::size_t i = 0; i < insns.size(); ++i) {
        std::vector<int> uses;
        scoreboard_uses(insns[i], uses);
        for (int r : uses) {
            last_use[r] = i;
        }
    }
    bool busy[6] = {false, false, false, false, false, false};
    std::vector<int> covered[6];
    for (std::size_t i = 0; i < insns.size(); ++i) {
        scoreboard_mark(insns[i], busy, covered);
        scoreboard_assign(insns[i], busy, covered);
        if (!may_loop) {
            scoreboard_release(i, last_use, busy, covered);
        }
    }
}

EncodeResult encode(const Insn& insn) {
    EncodeResult result;
    result.error = validate(insn);
    if (!result.ok()) {
        return result;
    }

    const std::uint32_t words[4] = {word0_for(insn), word1_for(insn), word2_for(insn),
                                    word3_for(insn)};
    for (std::size_t i = 0; i < 4; ++i) {
        for (std::size_t b = 0; b < 4; ++b) {
            result.bytes[i * 4 + b] = static_cast<std::uint8_t>((words[i] >> (b * 8)) & 0xff);
        }
    }
    return result;
}

const char* to_string(EncodeError error) {
    switch (error) {
        case EncodeError::None:
            return "none";
        case EncodeError::BadRegister:
            return "register out of range (0..255)";
        case EncodeError::BadConstOffset:
            return "constant offset must be 4-byte aligned and fit in 26 bits";
        case EncodeError::BadMemOffset:
            return "memory offset must fit in 24 bits";
        case EncodeError::BadOperandCombo:
            return "unsupported field combination (e.g. IADD3 -Ra with carry forms)";
    }
    return "unknown";
}

// BRA 的目标是字节偏移（负数表示往回跳）。渲染成 `BRA -32` / `@!P0 BRA -32`，
// emit-text 的 parse_text 认得数字形式，标签形式由它自己两遍回填。
std::string format_bra(const Insn& insn) {
    std::string out;
    if (insn.pred != 7) {
        out += "@";
        if (insn.pred_not) {
            out += "!";
        }
        out += "P" + std::to_string(static_cast<int>(insn.pred)) + " ";
    }
    out += "BRA ";
    out += std::to_string(static_cast<std::int32_t>(insn.imm));
    return out;
}

const char* cmp_name(CmpCode cmp) {
    switch (cmp) {
        case CmpCode::F:
            return "F";
        case CmpCode::LT:
            return "LT";
        case CmpCode::EQ:
            return "EQ";
        case CmpCode::LE:
            return "LE";
        case CmpCode::GT:
            return "GT";
        case CmpCode::NE:
            return "NE";
        case CmpCode::GE:
            return "GE";
        case CmpCode::NEU:
            return "NEU";
        case CmpCode::T:
            return "T";
    }
    return "?";
}

// 谓词号 → 文本（7 = PT，其余 Pn）。ISETP 的三个谓词槽都用它。
std::string pred_name(std::uint8_t pred) {
    if (pred == 7) {
        return "PT";
    }
    return "P" + std::to_string(static_cast<int>(pred));
}

// `ISETP.GT.U32.AND P0, PT, Ra, Rb, PT`（无符号）/
// `ISETP.GT.AND P1, PT, Ra, Rb, PT`（**有符号**，没有 `.U32`）/
// `ISETP.GT.AND.EX P0, PT, Ra, Rb, PT, P0`（`.EX`：末尾多一个「额外谓词」）。
std::string format_isetp(const Insn& insn) {
    std::string out = "ISETP.";
    out += cmp_name(insn.cmp);
    if (!insn.isetp_signed) {
        out += ".U32";
    }
    static const char* const kBoolOp[] = {".AND", ".OR", ".XOR"};
    out += kBoolOp[insn.isetp_boolop % 3];
    out += insn.isetp_ex ? ".EX P" : " P";
    out += std::to_string(static_cast<int>(insn.dst));
    out += ", PT, ";
    out += reg_name(insn.src_tail);
    out += ", ";
    out += src_of(insn);
    out += ", ";
    out += pred_name(insn.isetp_combine);
    if (insn.isetp_ex) {
        out += ", " + pred_name(insn.isetp_ex_pred);
    }
    return out;
}

// `FSETP.<rel>.AND P0, PT, R0, R3, PT` —— 与 ISETP 的差别：没有 `.U32`（浮点没有
// 有符号/无符号那一档），比较码可以是 4 位码（NEU 等）。
std::string format_fsetp(const Insn& insn) {
    std::string out = "FSETP.";
    out += cmp_name(insn.cmp);
    out += ".AND P";
    out += std::to_string(static_cast<int>(insn.dst));
    out += ", PT, ";
    out += reg_name(insn.src_tail);
    out += ", ";
    out += src_of(insn);
    out += ", ";
    if (insn.isetp_combine == 7) {
        out += "PT";
    } else {
        out += "P" + std::to_string(static_cast<int>(insn.isetp_combine));
    }
    return out;
}

const char* sr_name(std::uint8_t sr) {
    switch (sr) {
        case 0x00:
            return "SR_LANEID";
        case 0x21:
            return "SR_TID.X";
        case 0x22:
            return "SR_TID.Y";
        case 0x23:
            return "SR_TID.Z";
        case 0x25:
            return "SR_CTAID.X";
        case 0x26:
            return "SR_CTAID.Y";
        case 0x27:
            return "SR_CTAID.Z";
        default:
            return nullptr;
    }
}

std::string format_s2r(const Insn& insn) {
    std::string out = "S2R " + reg_name(insn.dst) + ", ";
    const char* n = sr_name(insn.sr);
    if (n != nullptr) {
        out += n;
    } else {
        out += "SR" + std::to_string(static_cast<int>(insn.sr));
    }
    return out;
}

std::string format_i2f(const Insn& insn) {
    // `I2F Rd, Rs` / `I2F.U32 Rd, Rs`（源是 w1 的寄存器号，不是 w0.byte3）。
    return std::string("I2F") + (insn.src_unsigned ? ".U32" : "") + " " + reg_name(insn.dst) +
           ", " + reg_name(insn.src2_reg);
}

// `SHF.R.S32.HI Rd, RZ, 0x2, Rs` / `SHF.R.U32.HI Rd, RZ, R5, Rs`：
// byte3 恒 RZ、位移量在 w1（立即数打 `0x..`）、被移位的源在 w2 低字节（最后一个操作数）。
std::string format_shfr(const Insn& insn) {
    const std::string dst = reg_name(insn.dst);
    if (insn.shf_u64) {
        // `SHF.R.U64 Rd, Ra, <imm|reg>, Rc` —— 与 `.HI` 档不同：**byte3 是 Ra**（不是 RZ）。
        return "SHF.R.U64 " + dst + ", " + reg_name(insn.src_tail) + ", " + src_of(insn) + ", " +
               reg_name(insn.rc_reg);
    }
    if (insn.shf_wrap) {
        // `.W` 档：三源（a、位移量、b）都有，`.HI` 只跟左移走。
        return std::string(insn.shf_left ? "SHF.L.W.U32.HI " : "SHF.R.W.U32 ") + dst + ", " +
               reg_name(insn.src_tail) + ", " + src_of(insn) + ", " + reg_name(insn.rc_reg);
    }
    std::string out = std::string("SHF.R.") + (insn.src_unsigned ? "U32" : "S32");
    out += ".HI " + dst + ", RZ, ";
    out += src_of(insn);
    out += ", " + reg_name(insn.rc_reg);
    return out;
}

// `IMNMX Rd, Ra, Rb, !PT`（max）/ `… , PT`（min）；无符号那档写成 `IMNMX.U32`。
std::string format_imnmx(const Insn& insn) {
    std::string out = std::string("IMNMX") + (insn.src_unsigned ? ".U32" : "");
    out += " " + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " + src_of(insn) + ", ";
    out += insn.imnmx_max ? "!PT" : "PT";
    return out;
}

// `ATOMG.E.ADD.STRONG.GPU PT, R15, [R4.64], R15` / `ATOMG.E.CAS.64.STRONG.GPU PT, R4, [R10], R4,
// R6` —— 文本与 nvdisasm 同形（类型后缀的印法也照抄：u32 不写、`.S32`、`.64`、`.F32.FTZ.RN`、
// `.S64`、`.F64.RN`）。CAS 的地址**不带** `.64`、末尾多一个「新值」寄存器（实测见 spike/atom/）。
std::string format_atomg(const Insn& insn) {
    static const char* const kOp[] = {"ADD", "MIN", "MAX", "INC", "DEC",
                                      "AND", "OR",  "XOR", "EXCH"};
    static const std::pair<std::uint8_t, const char*> kType[] = {
        {1, ".S32"}, {2, ".64"}, {3, ".F32.FTZ.RN"}, {5, ".S64"}, {6, ".F64.RN"},
    };
    const bool cas = insn.op == Op::AtomgCas;
    std::string out = "ATOMG.E.";
    out += cas ? "CAS" : kOp[insn.atom_op % 9];
    for (const auto& [code, text] : kType) {
        if (code == insn.atom_type) {
            out += text;
        }
    }
    out += ".STRONG.GPU PT, " + reg_name(insn.dst) + ", [" + reg_name(insn.addr_reg);
    out += cas ? "" : ".64";
    if (insn.imm != 0) {
        char buf[24];
        std::snprintf(buf, sizeof(buf), "+0x%x", insn.imm);
        out += buf;
    }
    out += "], ";
    out += reg_name(insn.src2_reg);
    if (cas) {
        out += ", " + reg_name(insn.atom_new);
    }
    return out;
}

// to_string 的「特殊 op」分支（BarSync / S2R / ISETP / Bra / ULDC / I2F / 浮点）。
// 抽出来压 `to_string` 的 CCN（加 I2F 后它就要越 10 的上限了）。
// `CALL.REL.NOINC <imm>` / `RET.REL.NODEC R<n>, <imm>` —— 偏移都是「相对 pc+16」的有符号数
// （CALL 指 callee、RET 指函数头），所以直接印数字，不印 ptxas 那种 `($k$add2)` 符号。
std::string format_call(const Insn& insn) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "CALL.REL.NOINC %d", static_cast<std::int32_t>(insn.imm));
    return buf;
}

std::string format_ret(const Insn& insn) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "RET.REL.NODEC R%d, %d", insn.src_tail,
                  static_cast<std::int32_t>(insn.imm));
    return buf;
}

std::string format_barsync(const Insn& insn) {
    return "BAR.SYNC.DEFER_BLOCKING 0x" + std::to_string(insn.imm);
}

std::string format_uldc(const Insn& insn) {
    return "ULDC.64 " + ur_name(insn.dst) + ", " + src_of(insn);
}

// to_string 的「特殊 op」分支 —— **表驱动**（加一条 = 加一行）。
// 返回 false = 交给 mem / 寄存器型那两条路径。
bool to_string_special(const Insn& insn, std::string& out) {
    using Fn = std::string (*)(const Insn&);
    struct Entry {
        Op op;
        Fn fn;
    };
    static constexpr Entry kTable[] = {
        {Op::BarSync, format_barsync},
        {Op::S2R, format_s2r},
        {Op::IsetpReg, format_isetp},
        {Op::IsetpImm, format_isetp},
        {Op::FsetpReg, format_fsetp},
        {Op::FsetpImm, format_fsetp},
        {Op::Bra, format_bra},
        {Op::CallRel, format_call},
        {Op::RetRel, format_ret},
        {Op::Uldc64, format_uldc},
        {Op::F2I, format_f2i},
        {Op::FRND, format_frnd},
        {Op::PrmtReg, format_prmt},
        {Op::PrmtImm, format_prmt},
        {Op::SelReg, format_sel},
        {Op::SelImm, format_sel},
        {Op::FselReg, format_sel},
        {Op::FselImm, format_sel},
        {Op::I2F, format_i2f},
        {Op::Iabs, format_iabs},
        {Op::ShfRImm, format_shfr},
        {Op::ShfRReg, format_shfr},
        {Op::Imnmx, format_imnmx},
        {Op::FfmaReg, format_ffma},
        {Op::FfmaImm, format_ffma},
        {Op::FaddConst, format_fp_arith},
        {Op::FaddImm, format_fp_arith},
        {Op::FaddReg, format_fp_arith},
        {Op::FmulConst, format_fp_arith},
        {Op::FmulReg, format_fp_arith},
        {Op::Atomg, format_atomg},
        {Op::AtomgCas, format_atomg},
        {Op::Popc, format_bitop},
        {Op::Brev, format_bitop},
        {Op::Flo, format_bitop},
        {Op::Hmma, format_hmma},
        {Op::Warpsync, format_warpsync},
        {Op::Ldgsts, format_ldgsts},
        {Op::Depbar, format_depbar},
        {Op::Ldgdbar, format_ldgdbar},
        {Op::F2fp, format_f2fp},
        {Op::Hadd2, format_hadd2},
    };
    for (const Entry& e : kTable) {
        if (e.op == insn.op) {
            out = e.fn(insn);
            return true;
        }
    }
    return false;
}

std::string to_string(const Insn& insn) {
    if (has_no_operands(insn.op)) {
        return insn.op == Op::Nop ? "NOP" : "EXIT";
    }
    std::string special;
    if (to_string_special(insn, special)) {
        return special;
    }
    return is_mem(insn.op) ? format_mem_insn(insn) : format_reg_insn(insn);
}

}  // namespace ctxas::sass
