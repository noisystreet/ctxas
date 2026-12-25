#include "ctxas/sass/parse.hpp"

#include <cstdio>
#include <cstdlib>
#include <unordered_map>

namespace ctxas::sass {
namespace {

std::vector<std::string> split_operands(const std::string& after_mnemonic) {
    std::vector<std::string> parts;
    std::string cur;
    for (char c : after_mnemonic) {
        if (c == ',') {
            parts.push_back(cur);
            cur.clear();
            continue;
        }
        cur.push_back(c);
    }
    parts.push_back(cur);
    for (std::string& p : parts) {
        while (!p.empty() && p.front() == ' ') {
            p.erase(p.begin());
        }
        while (!p.empty() && p.back() == ' ') {
            p.pop_back();
        }
    }
    return parts;
}

// `R12` / `RZ` → 寄存器号；不是寄存器返回 -1。
int parse_reg(const std::string& tok) {
    if (tok == "RZ") {
        return kRz;
    }
    if (tok.size() < 2 || tok[0] != 'R') {
        return -1;
    }
    int value = 0;
    for (std::size_t i = 1; i < tok.size(); ++i) {
        if (tok[i] < '0' || tok[i] > '9') {
            return -1;
        }
        value = value * 10 + (tok[i] - '0');
    }
    return value;
}

// `c[0x0][0x160]` → 偏移；bank 编号也一起回（`c[0x4]` → 1，见 spike/cubin-global/：
// `MOV Rd, c[0x4][0x0]` 与 `MOV Rd, c[0x0][0x160]` 是同一个 opcode，只差 w1 的高字节）。
bool parse_const(const std::string& tok, std::uint32_t& out, std::uint8_t& bank) {
    if (tok.rfind("c[0x", 0) != 0 || tok.back() != ']') {
        return false;
    }
    const std::size_t close = tok.find("][");
    if (close == std::string::npos) {
        return false;
    }
    unsigned b = 0;
    std::uint32_t value = 0;
    if (std::sscanf(tok.substr(4, close - 4).c_str(), "%x", &b) != 1) {
        return false;
    }
    const std::string inner = tok.substr(close + 2, tok.size() - close - 3);
    if (std::sscanf(inner.c_str(), "%x", &value) != 1) {
        return false;
    }
    bank = static_cast<std::uint8_t>(b);
    out = value;
    return true;
}

// `UR4` → uniform register 号；不是 UR 返回 -1。
int parse_ur(const std::string& tok) {
    if (tok.size() < 3 || tok[0] != 'U' || tok[1] != 'R') {
        return -1;
    }
    int value = 0;
    for (std::size_t i = 2; i < tok.size(); ++i) {
        if (tok[i] < '0' || tok[i] > '9') {
            return -1;
        }
        value = value * 10 + (tok[i] - '0');
    }
    return value;
}

bool parse_hex(const std::string& tok, std::uint32_t& out) {
    return tok.rfind("0x", 0) == 0 && std::sscanf(tok.c_str(), "%x", &out) == 1;
}

// `[R2.64]` / `[R4.64+0x10]` → 地址寄存器 + 字节偏移。
bool parse_addr(const std::string& tok, int& reg, std::uint32_t& offset) {
    if (tok.size() < 3 || tok.front() != '[' || tok.back() != ']') {
        return false;
    }
    std::string inner = tok.substr(1, tok.size() - 2);
    offset = 0;
    const std::size_t plus = inner.find('+');
    if (plus != std::string::npos) {
        if (!parse_hex(inner.substr(plus + 1), offset)) {
            return false;
        }
        inner = inner.substr(0, plus);
    }
    const std::size_t dot = inner.find('.');  // 去掉 `.64`
    if (dot != std::string::npos) {
        inner = inner.substr(0, dot);
    }
    reg = parse_reg(inner);
    return reg >= 0;
}

bool op_from_mnemonic(const std::string& mnemonic, Op& out) {
    // 助记符 → Op。**加一条指令 = 加一行**（不加 if 分支 —— 这串 if 的 CCN 早就顶到 10）。
    // 顺序即优先级：`IMAD.MOV` / `IMAD.WIDE` 必须排在裸 `IMAD` 之前。
    struct Entry {
        const char* prefix;
        bool exact;  // true = 整体相等（`IMAD` / `MOV` 这种裸助记符）
        Op op;
    };
    static constexpr Entry kTable[] = {
        {"IMAD.MOV", false, Op::ImadMovImm},  // Const 形态由源类型再改
        {"IMAD.WIDE", false, Op::ImadWide},
        {"IMAD", true, Op::ImadImm},  // 通用 4 操作数；Rb 是寄存器时改成 ImadMovReg
        {"MOV", true, Op::MovConst},
        {"IADD3", false, Op::Iadd3},
        {"LOP3", false, Op::Lop3},
        {"SHF.L", false, Op::ShfL},
        // 浮点只定到「大类」，Const/Imm/Reg 三形态由 find_source 按第二源类型再改
        // （与 encode 侧的 refine_fp_op 对称）。
        {"FADD", false, Op::FaddConst},
        {"FMUL", false, Op::FmulConst},
    };
    for (const Entry& e : kTable) {
        const bool hit = e.exact ? mnemonic == e.prefix : mnemonic.rfind(e.prefix, 0) == 0;
        if (hit) {
            out = e.op;
            return true;
        }
    }
    return false;
}

// 浮点源的类型定了之后才能确定是 Const/Reg/Imm 哪一个变体。
// 抽出来是为了压 find_source 的 CCN（它已经贴着上限）。
void refine_fp_from_source(Insn& insn, bool from_reg) {
    if (!is_fp_arith(insn.op)) {
        return;
    }
    if (from_reg) {
        insn.op = is_fmul(insn.op) ? Op::FmulReg : Op::FaddReg;
    } else if (insn.op == Op::FaddConst) {
        // FMUL 的立即数源没实测过，保持 Const —— 编码时会被 validate 拦下，
        // 总好过静默编出一个错的 FMUL。
        insn.op = Op::FaddImm;
    }
}

// `IMAD.MOV.U32 Rd, RZ, RZ, Rs`（**寄存器源的 mov**，2026-12-19）—— 源在 ops[3]
// （ops[2] 是占位 RZ）。命中就转成 `ImadMovReg`（opcode 0x7224）。
// 抽出来压 `find_source` 的 CCN（加这条分支后它到了 11，上限 10）。
bool find_mov_reg_source(const std::vector<std::string>& ops, Insn& insn) {
    if (insn.op != Op::ImadMovImm || ops.size() < 4) {
        return false;
    }
    const int reg = parse_reg(ops[3]);
    if (reg < 0) {
        return false;
    }
    insn.op = Op::ImadMovReg;
    insn.rc_reg = reg;  // 源在 **Rc**（w2 低字节）；src2_reg 留 -1 → w1 = RZ
    return true;
}

// 通用 `IMAD Rd, Ra, Rb, Rc`（`mad.lo.s32`，2026-12-19）：4 个操作数，
//   ops[0]=Rd（w0.byte2）、ops[1]=Ra（w0.byte3）、ops[2]=Rb（w1）、ops[3]=Rc（w2 低字节）。
// Rb 是寄存器 → `ImadMovReg`（opcode 0x7224，与 IMAD.MOV 同一档）；Rb 是立即数 → `ImadImm`
// （0x7824 —— **不能**用 0x7424：那个 opcode 不接受非 RZ 的 Ra/Rc）。
bool parse_imad_operands(const std::vector<std::string>& ops, Insn& insn) {
    if (ops.size() < 4) {
        return false;
    }
    const int ra = parse_reg(ops[1]);
    const int rc = parse_reg(ops[3]);
    if (ra < 0 || rc < 0) {
        return false;
    }
    insn.src_tail = ra;
    insn.rc_reg = rc;
    insn.imad_signed = true;  // `mad.lo.s32` 的文本是 `IMAD …`（有 0x200 位）
    const int rb = parse_reg(ops[2]);
    if (rb >= 0) {
        insn.op = Op::ImadMovReg;
        insn.src2_reg = rb;
        return true;
    }
    std::uint32_t imm = 0;
    if (!parse_hex(ops[2], imm)) {
        return false;
    }
    insn.op = Op::ImadImm;
    insn.imm = imm;
    insn.imm_is_const = false;
    return true;
}

// 源操作数：`c[0x0][off]` 优先，其次寄存器（reg-reg 形态），最后纯立即数。
// `-Rb` / `~Rb` 的前缀：剥掉并记进 insn（位域是 w1 的 bit31，见 spike/sub64/）。
// `-` = 取反（减法低半）；`~` = 按位非（64 位减法高半）。
std::string strip_source_modifier(const std::string& tok, Insn& insn) {
    if (!tok.empty() && (tok[0] == '-' || tok[0] == '~')) {
        insn.negate = tok[0] == '-';
        insn.not_b = tok[0] == '~';
        return tok.substr(1);
    }
    return tok;
}

bool find_source(const std::vector<std::string>& ops, Insn& insn) {
    for (const std::string& tok : ops) {
        std::uint32_t value = 0;
        std::uint8_t bank = 0;
        if (parse_const(tok, value, bank)) {
            insn.imm = value;
            insn.const_bank = bank;
            insn.imm_is_const = true;
            return true;
        }
    }
    // 第二源是寄存器。**必须按 op 限定**：`IMAD.MOV.U32 Rd, RZ, RZ, src` 也有 4 个操作数，
    // 但它的 src 在 ops[3]，ops[2] 是个占位 RZ —— 不限定就会把占位符当成源（第一版就这么错了）。
    // 浮点也走这里：`FADD Rd, Rs, Rt` 的第二源同样在 ops[2]。
    const bool three_src = has_second_reg_src(insn.op);
    if (three_src && ops.size() > 2) {
        const int reg = parse_reg(strip_source_modifier(ops[2], insn));
        if (reg >= 0) {
            insn.src2_reg = reg;
            refine_fp_from_source(insn, true);
            return true;
        }
    }
    if (find_mov_reg_source(ops, insn)) {
        return true;
    }
    for (const std::string& tok : ops) {
        std::uint32_t value = 0;
        if (parse_hex(tok, value)) {
            insn.imm = value;
            insn.imm_is_const = false;
            refine_fp_from_source(insn, false);
            return true;
        }
    }
    return false;
}

// LOP3 的 LUT 是最后一个 `0xNN`（`!PT` 之前那个）。
void find_lut(const std::vector<std::string>& ops, Insn& insn) {
    for (auto it = ops.rbegin(); it != ops.rend(); ++it) {
        std::uint32_t value = 0;
        if (parse_hex(*it, value) && value <= 0xff) {
            insn.lut = static_cast<std::uint8_t>(value);
            return;
        }
    }
}

// 目标寄存器与 word0 的 byte3。第二个操作数是寄存器时它就是 byte3；
// 否则（`MOV Rd, c[...]`）byte3 为 0。
void parse_dst_and_tail(const std::vector<std::string>& ops, Insn& insn) {
    insn.dst = parse_reg(ops[0]);
    // `IADD3 Rd, -Ra, …`：第一源（Ra）可以是负的（`clz.b32` 的第二条，w2 的 bit8）。
    std::string tail = ops.size() > 1 ? ops[1] : std::string();
    if (!tail.empty() && tail[0] == '-') {
        insn.iadd3_neg_a = true;
        tail = tail.substr(1);
    }
    const int reg = tail.empty() ? -1 : parse_reg(tail);
    insn.src_tail = reg >= 0 ? reg : 0;
}

// `ULDC.64 UR4, c[0x0][0x118]`：目标是 uniform register，源一定是常量 bank。
ParseResult parse_uldc_insn(const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() < 2) {
        return result;
    }
    Insn insn;
    insn.op = Op::Uldc64;
    insn.dst = parse_ur(ops[0]);
    if (insn.dst < 0) {
        return result;
    }
    std::uint32_t offset = 0;
    std::uint8_t bank = 0;
    if (!parse_const(ops[1], offset, bank) || bank != 0) {
        return result;  // ULDC 只认 c[0x0]（global descriptor 那条路）
    }
    insn.imm = offset;
    insn.imm_is_const = true;
    result.insn = insn;
    result.ok = true;
    return result;
}

// `P0`..`P7` → 0..7，`PT` → 7（"不写谓词"那一档）；别的返回 -1。
int parse_pred_num(const std::string& tok) {
    if (tok == "PT") {
        return 7;
    }
    if (tok.size() == 2 && tok[0] == 'P' && tok[1] >= '0' && tok[1] <= '7') {
        return tok[1] - '0';
    }
    return -1;
}

// 第二源（`Rb`）的三种写法：寄存器 / 常量 bank / 立即数。填好 src2_reg 或 imm。
bool parse_second_source(const std::string& tok, Insn& insn) {
    // 修饰前缀要剥掉之后才交给 parse_reg / parse_const（`-c[0x0][0x180]` 也算第二源）。
    const std::string bare = strip_source_modifier(tok, insn);
    const int reg = parse_reg(bare);
    if (reg >= 0) {
        insn.src2_reg = reg;
        return true;
    }
    std::uint32_t value = 0;
    std::uint8_t bank = 0;
    if (parse_const(bare, value, bank)) {
        insn.imm = value;
        insn.const_bank = bank;
        insn.imm_is_const = true;
        return true;
    }
    if (parse_hex(bare, value)) {
        insn.imm = value;
        insn.imm_is_const = false;
        return true;
    }
    return false;
}

// IADD3 的两个「带进位」形态（64 位加法的两半，见 spike/add64/）。认出就整条填好：
//   低半 `IADD3   Rd, Pn, Ra, Rb, RZ`      → carry_out = Pn
//   高半 `IADD3.X Rd, Ra, Rb, RZ, Pn, !PT` → carry_in  = Pn
// 注意低半的 `Pn` 插在 dst 之后，所以 src_tail 在 ops[2]（不是 ops[1]）——
// find_source 那套「第二源在 ops[2]」的约定在这里不适用，故单独一条路径。
// 带进位形态的 dst / 第一源 / 第二源（两种形态的操作数位置差一位）。
bool parse_carry_operands(bool dot_x, const std::vector<std::string>& ops, Insn& insn) {
    insn.dst = parse_reg(ops[0]);
    insn.src_tail = parse_reg(ops[dot_x ? 1 : 2]);
    if (insn.dst < 0 || insn.src_tail < 0) {
        return false;
    }
    return parse_second_source(ops[dot_x ? 2 : 3], insn);
}

// IADD3 的两个「带进位」形态（64 位加法的两半，见 spike/add64/）。认出就整条填好：
//   低半 `IADD3   Rd, Pn, Ra, Rb, RZ`      → carry_out = Pn（谓词在 ops[1]，src_tail 在 ops[2]）
//   高半 `IADD3.X Rd, Ra, Rb, RZ, Pn, !PT` → carry_in  = Pn（谓词在 ops[4]）
// 低半那个「谓词插在 dst 之后」的布局让 find_source 的 ops[2] 约定失效，故单独一条路径。
bool parse_carry_forms(const std::string& mnemonic, const std::vector<std::string>& ops,
                       Insn& insn) {
    const bool dot_x = mnemonic.rfind("IADD3.X", 0) == 0;
    if (!dot_x && mnemonic != "IADD3") {
        return false;
    }
    if (ops.size() != (dot_x ? 6u : 5u)) {
        return false;
    }
    const int pred = parse_pred_num(ops[dot_x ? 4 : 1]);
    if (pred < 0 || !parse_carry_operands(dot_x, ops, insn)) {
        return false;
    }
    if (dot_x) {
        insn.carry_in = pred;
    } else {
        insn.carry_out = static_cast<std::uint8_t>(pred);
    }
    return true;
}

// 专属操作数布局（命中就不走 find_source）：
//   IADD3 的带进位形态（parse_carry_forms）/ 通用 `IMAD Rd, Ra, Rb, Rc`（parse_imad_operands）。
// 抽出来压 parse_reg_insn 的 CCN（加 IMAD 后它到了 11）。
// `IMAD.WIDE[.U32] Rd, Ra, Rb|imm, Rc` —— 第三源 Rc 是 **64 位加数**（在 w2 低字节），
// 实测：`IMAD.WIDE.U32 R2, R5, 0x8, R2` → w2 = 0x078e0002（spike/wmma/ ld_a）。
bool parse_wide_operands(const std::vector<std::string>& ops, Insn& insn) {
    if (ops.size() < 4) {
        return false;
    }
    const int ra = parse_reg(ops[1]);
    const int rc = parse_reg(ops[3]);
    if (ra < 0 || rc < 0) {
        return false;
    }
    insn.src_tail = ra;
    insn.rc_reg = rc;
    const int rb = parse_reg(ops[2]);
    if (rb >= 0) {
        insn.src2_reg = rb;
        return true;
    }
    std::uint32_t imm = 0;
    if (!parse_hex(ops[2], imm)) {
        return false;
    }
    insn.imm = imm;
    insn.imm_is_const = false;
    return true;
}

bool parse_special_forms(const std::string& mnemonic, const std::vector<std::string>& ops,
                         Insn& insn) {
    if (insn.op == Op::Iadd3) {
        return parse_carry_forms(mnemonic, ops, insn);
    }
    if (insn.op == Op::ImadImm) {
        return parse_imad_operands(ops, insn);
    }
    if (insn.op == Op::ImadWide) {
        return parse_wide_operands(ops, insn);
    }
    return false;
}

// `I2F Rd, Rs` / `I2F.U32 Rd, Rs` —— `cvt.rn.f32.s32/u32` 的 SASS 形态（2026-12-19）。
// dst 在 w0.byte2；**源在 w1**（填 src2_reg），w0.byte3 恒 0（所以 src_tail 显式 0）。
// `.U32` 只差 w2 的 bit 10 —— 编码器按 src_unsigned 决定。
// 放 parse_reg_insn 之外：op_from_mnemonic 的 CCN 已经贴着 10 的上限。
ParseResult parse_i2f(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 2) {
        return result;
    }
    Insn insn;
    insn.op = Op::I2F;
    insn.dst = parse_reg(ops[0]);
    insn.src2_reg = parse_reg(ops[1]);
    insn.src_tail = 0;
    if (insn.dst < 0 || insn.src2_reg < 0) {
        return result;
    }
    insn.src_unsigned = mnemonic.find(".U32") != std::string::npos;
    result.insn = insn;
    result.ok = true;
    return result;
}

// `SHF.R.S32.HI Rd, RZ, 0x2, Rs` / `SHF.R.U32.HI Rd, RZ, R5, Rs`（`shr.s32/u32`，2026-12-20）：
// dst = w0.byte2、**byte3 恒 RZ**（`.HI` 形态）、位移量在 w1（`0x..` 立即数或寄存器）、
// **被移位的源在 w2 低字节**（最后一个操作数 → rc_reg）。与 SHF.L 的布局不同。
ParseResult parse_shfr(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 4) {
        return result;
    }
    Insn insn;
    insn.op = Op::ShfRImm;  // 位移量是立即数 / 寄存器 → 两个实测 opcode（见 instruction.hpp）
    insn.dst = parse_reg(ops[0]);
    insn.src_tail = parse_reg(ops[1]);  // 非 `.W` 档恒 RZ；`.W` 档是第一个数据字 a
    insn.rc_reg = parse_reg(ops[3]);    // 被移位的源（w2 低字节）
    if (insn.dst < 0 || insn.src_tail < 0 || insn.rc_reg < 0) {
        return result;
    }
    const int shift_reg = parse_reg(ops[2]);
    if (shift_reg >= 0) {
        insn.op = Op::ShfRReg;
        insn.src2_reg = shift_reg;
    } else {
        std::uint32_t imm = 0;
        if (!parse_hex(ops[2], imm)) {
            return result;
        }
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insn.src_unsigned = mnemonic.find(".U") != std::string::npos;  // `.U32` / **`.U64`**
    insn.shf_u64 = mnemonic.find(".U64") != std::string::npos;     // funnel 型（64 位右移）
    insn.shf_wrap = mnemonic.find(".W") != std::string::npos;      // `.W` = 环绕档
    insn.shf_left = mnemonic.find(".L.") != std::string::npos;
    result.insn = insn;
    result.ok = true;
    return result;
}

// `IMNMX Rd, Ra, Rb|0x.., !PT|PT`（`max.s32/u32` / `min.s32/u32`，2026-12-20）：
// dst = w0.byte2、Ra = w0.byte3、Rb = w1（立即数 / 寄存器）；`!PT` = max、`PT` = min。
// `.U32` 那档是无符号（w2 少一个 0x200）。
ParseResult parse_imnmx(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 4 || (ops[3] != "!PT" && ops[3] != "PT")) {
        return result;
    }
    Insn insn;
    insn.op = Op::Imnmx;
    insn.dst = parse_reg(ops[0]);
    insn.src_tail = parse_reg(ops[1]);
    if (insn.dst < 0 || insn.src_tail < 0) {
        return result;
    }
    insn.imnmx_max = ops[3] == "!PT";
    insn.src_unsigned = mnemonic.find(".U32") != std::string::npos;
    const int rb = parse_reg(ops[2]);
    if (rb >= 0) {
        insn.src2_reg = rb;
    } else {
        std::uint32_t imm = 0;
        if (!parse_hex(ops[2], imm)) {
            return result;
        }
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

ParseResult parse_reg_insn(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    Op op = Op::Exit;
    if (!op_from_mnemonic(mnemonic, op)) {
        return result;
    }
    Insn insn;
    insn.op = op;
    const std::vector<std::string> ops = split_operands(operands);
    parse_dst_and_tail(ops, insn);

    // 专属操作数布局（IADD3 带进位形态 / 通用 IMAD）—— 命中就不走 find_source。
    const bool special_form = parse_special_forms(mnemonic, ops, insn);
    const bool have_source = special_form || find_source(ops, insn);
    if (insn.op == Op::ImadMovImm && insn.imm_is_const) {
        insn.op = Op::ImadMovConst;
    }
    if (insn.op == Op::ImadWide && mnemonic.find(".U32") != std::string::npos) {
        insn.wide_unsigned = true;
    }
    if (insn.op == Op::Lop3) {
        find_lut(ops, insn);
    }
    result.insn = insn;
    result.ok = have_source || insn.op == Op::MovConst;
    return result;
}

// 访存助记符 → Op。六类：STG/LDG（global）、STS/LDS（shared）、STL/LDL（local）。
bool mem_op_from_mnemonic(const std::string& m, Op& out) {
    if (m.rfind("STS", 0) == 0) {
        out = Op::StsE;
        return true;
    }
    if (m.rfind("LDS", 0) == 0) {
        out = Op::LdsE;
        return true;
    }
    if (m.rfind("STL", 0) == 0) {
        out = Op::StlE;
        return true;
    }
    if (m.rfind("LDL", 0) == 0) {
        out = Op::LdlE;
        return true;
    }
    if (m.rfind("STG", 0) == 0) {
        out = Op::StgE;
        return true;
    }
    if (m.rfind("ST.", 0) == 0) {  // generic store（`ST.E [R2.64], R0`）
        out = Op::StE;
        return true;
    }
    if (m.rfind("LDG", 0) == 0) {
        out = Op::LdgE;
        return true;
    }
    if (m.rfind("LD.", 0) == 0) {  // generic load（`LD.E R16, [R16.64]`）
        out = Op::LdE;
        return true;
    }
    return false;
}

// 宽度后缀：`.U8` → U8、`.U16` → U16（shared 的 `.b16/.u16`）、
// `.64` → U64（local / shared）、否则 U32。
MemWidth mem_width_from_mnemonic(const std::string& m) {
    if (m.find(".U16") != std::string::npos) {
        return MemWidth::U16;
    }
    if (m.find(".U8") != std::string::npos) {
        return MemWidth::U8;
    }
    if (m.find(".64") != std::string::npos) {
        return MemWidth::U64;
    }
    return MemWidth::U32;
}

// 访存助记符 → Insn 的公共部分（op、宽度、is_store）。返回 false = 不认识的助记符。
bool fill_mem_head(const std::string& mnemonic, Insn& insn, bool& is_st) {
    if (!mem_op_from_mnemonic(mnemonic, insn.op)) {
        return false;
    }
    insn.width = mem_width_from_mnemonic(mnemonic);
    // store 的语法是 `[addr], data`，load 的是 `data, [addr]`（地址在带方括号的那侧）。
    is_st = insn.op == Op::StE || insn.op == Op::StgE || insn.op == Op::StsE || insn.op == Op::StlE;
    return true;
}

// `STG.E [R2.64+0x10], R5` / `LDG.E R3, [R2.64]` / `STG.E.U8 [R2.64], R5`
//
// 单独一条路径：访存的字段位置与寄存器型不同（见 instruction.hpp 注释），
// 硬塞进寄存器型那条只会让两边都难读。
ParseResult parse_mem_insn(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() < 2) {
        return result;
    }
    Insn insn;
    // 六类访存：STG/LDG（global）+ STS/LDS（shared）+ STL/LDL（local，2026-12-19）。
    // 字段布局同构（spike/sass-shared/ + spike/sass-local/），只是 opcode 与 word2
    // 按 op 分派（见 encode）。
    bool is_st = false;
    if (!fill_mem_head(mnemonic, insn, is_st)) {
        return result;
    }
    // `ld.global.nc.*` → SASS 的 `LDG.E.CONSTANT`（与 LDG.E 同 opcode，w2 差 bit15）。
    insn.ldg_constant = mnemonic.find(".CONSTANT") != std::string::npos;

    // STG/STS/STL 的语法是 `[addr], data`，LDG/LDS/LDL 是 `data, [addr]` ——
    // 地址总在带方括号的那侧。
    const std::string& addr_tok = is_st ? ops[0] : ops[1];
    const std::string& data_tok = is_st ? ops[1] : ops[0];
    std::uint32_t offset = 0;
    if (!parse_addr(addr_tok, insn.addr_reg, offset)) {
        return result;
    }
    insn.imm = offset;
    insn.dst = parse_reg(data_tok);
    result.insn = insn;
    result.ok = true;
    return result;
}

// `@P0` / `@!P1` -> pred / pred_not。认不出来就返回 false（不猜）。
bool parse_pred(const std::string& tok, std::uint8_t& pred, bool& pred_not) {
    if (tok.size() < 2 || tok[0] != '@') {
        return false;
    }
    std::size_t at = 1;
    pred_not = false;
    if (tok[at] == '!') {
        pred_not = true;
        ++at;
    }
    if (at + 1 >= tok.size() || tok[at] != 'P') {
        return false;
    }
    if (tok[at + 1] < '0' || tok[at + 1] > '9') {
        return false;
    }
    pred = static_cast<std::uint8_t>(tok[at + 1] - '0');
    return at + 2 == tok.size();
}

// `LT` / `GE` … -> CmpCode。八个值都能认（含 F/T，它们编码上存在但 ptxas 不用）。
bool rel_to_cmp(const std::string& rel, CmpCode& out) {
    static const std::pair<const char*, CmpCode> kMap[] = {
        {"F", CmpCode::F},   {"LT", CmpCode::LT}, {"EQ", CmpCode::EQ},
        {"LE", CmpCode::LE}, {"GT", CmpCode::GT}, {"NE", CmpCode::NE},
        {"GE", CmpCode::GE}, {"T", CmpCode::T},   {"NEU", CmpCode::NEU},
    };
    for (const auto& [name, code] : kMap) {
        if (rel == name) {
            out = code;
            return true;
        }
    }
    return false;
}

// `SR_TID.X` -> 0x21 … 只认实测过的（spike/sass-s2r/）。
bool sr_from_name(const std::string& name, std::uint8_t& out) {
    static const std::pair<const char*, std::uint8_t> kMap[] = {
        {"SR_LANEID", 0x00},  {"SR_TID.X", 0x21},   {"SR_TID.Y", 0x22},   {"SR_TID.Z", 0x23},
        {"SR_CTAID.X", 0x25}, {"SR_CTAID.Y", 0x26}, {"SR_CTAID.Z", 0x27},
    };
    for (const auto& [n, v] : kMap) {
        if (name == n) {
            out = v;
            return true;
        }
    }
    return false;
}

// `S2R R5, SR_TID.X`
ParseResult parse_s2r_ops(const std::vector<std::string>& ops) {
    ParseResult result;
    if (ops.size() != 2) {
        return result;
    }
    Insn insn;
    insn.op = Op::S2R;
    insn.dst = parse_reg(ops[0]);
    if (insn.dst < 0 || !sr_from_name(ops[1], insn.sr)) {
        return result;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// 合并谓词（ISETP 的第 5 个操作数）：`PT` → 7，`Pn`（n = 0..6）→ n。
// 抽出来压 parse_isetp_ops 的 CCN（加它之后到 13，上限 10）。
bool parse_combine_pred(const std::string& tok, std::uint8_t& out) {
    if (tok == "PT") {
        out = 7;
        return true;
    }
    if (tok.size() != 2 || tok[0] != 'P' || tok[1] < '0' || tok[1] > '6') {
        return false;
    }
    out = static_cast<std::uint8_t>(tok[1] - '0');
    return true;
}

// `ISETP.<rel>.U32.AND P0, PT, R0, R3, PT`
// 中间那个 PT（第二个谓词源）固定忽略 —— 目前只支持 PT。
// `P0, PT, R0, R3, PT` -> 填进 insn。失败返回 false。
bool parse_isetp_ops(const std::vector<std::string>& ops, Insn& insn) {
    if (ops.size() != 5 || ops[0].size() < 2 || ops[0][0] != 'P' || ops[1] != "PT") {
        return false;
    }
    // 第 5 个操作数是**合并谓词**：`PT` 或 `Pn` —— 位域见 spike/movpred/。
    if (!parse_combine_pred(ops[4], insn.isetp_combine)) {
        return false;
    }
    insn.dst = std::atoi(ops[0].c_str() + 1);  // 目标谓词号
    insn.src_tail = parse_reg(ops[2]);         // 第一源
    if (insn.src_tail < 0) {
        return false;
    }
    const int src2 = parse_reg(ops[3]);
    if (src2 >= 0) {
        insn.op = Op::IsetpReg;
        insn.src2_reg = src2;
        return true;
    }
    std::uint32_t imm = 0;
    if (!parse_hex(ops[3], imm)) {
        return false;
    }
    insn.op = Op::IsetpImm;
    insn.imm = imm;
    return true;
}

// 助记符分类。抽成函数是为了让 parse_insn_body 的 CCN 只算一次分支。
bool is_mem_mnemonic(const std::string& m) {
    if (m.rfind("LDGSTS", 0) == 0) {
        return false;  // cp.async 的 LDGSTS 走 parse_ldgsts（操作数形态不同）
    }
    return m.rfind("STG", 0) == 0 || m.rfind("LDG", 0) == 0 || m.rfind("STS", 0) == 0 ||
           m.rfind("LDS", 0) == 0 || m.rfind("STL", 0) == 0 || m.rfind("LDL", 0) == 0 ||
           m.rfind("ST.", 0) == 0 || m.rfind("LD.", 0) == 0;  // generic（`ST.E` / `LD.E`）
}

// 控制类（走 `parse_control`）：BRA / ISETP / FSETP + device call 的 CALL / RET。
bool is_control_mnemonic(const std::string& m) {
    return m == "BRA" || m.rfind("ISETP", 0) == 0 || m.rfind("FSETP", 0) == 0 ||
           m == "CALL.REL.NOINC" || m == "RET.REL.NODEC";
}

ParseResult parse_bra(const std::string& operands);
ParseResult parse_call(const std::string& operands);
ParseResult parse_ret(const std::string& operands);
ParseResult parse_isetp(const std::string& mnemonic, const std::string& operands);

// 控制类（BRA / ISETP）合一个入口，省 parse_insn_body 的分派分支。
ParseResult parse_control(const std::string& mnemonic, const std::string& operands) {
    if (mnemonic == "BRA") {
        return parse_bra(operands);
    }
    if (mnemonic == "CALL.REL.NOINC") {
        return parse_call(operands);
    }
    if (mnemonic == "RET.REL.NODEC") {
        return parse_ret(operands);
    }
    return parse_isetp(mnemonic, operands);
}

// `.EX` 形态（64 位比较的高半）：`ISETP.GT.AND.EX P0, PT, Ra, Rb, PT, P0` —— 6 个操作数，
// 最后一个 `Pn` 是**额外谓词**（= 低半那次比较的结果，见 spike/isetp64/）。
// 前 5 个照普通形态解析。抽成独立函数是为了不把 parse_isetp_ops 的 CCN 顶穿。
bool parse_isetp_ex_ops(const std::vector<std::string>& ops, Insn& insn) {
    if (ops.size() != 6) {
        return false;
    }
    if (!parse_isetp_ops(std::vector<std::string>(ops.begin(), ops.begin() + 5), insn)) {
        return false;
    }
    if (!parse_combine_pred(ops[5], insn.isetp_ex_pred)) {
        return false;
    }
    insn.isetp_ex = true;
    return true;
}

ParseResult parse_isetp(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    const std::size_t first = mnemonic.find('.');
    if (first == std::string::npos) {
        return result;
    }
    const std::size_t second = mnemonic.find('.', first + 1);
    const std::string rel = mnemonic.substr(
        first + 1, (second == std::string::npos ? mnemonic.size() : second) - first - 1);
    Insn insn;
    if (!rel_to_cmp(rel, insn.cmp)) {
        return result;
    }
    const std::vector<std::string> ops = split_operands(operands);
    if (mnemonic.find(".EX") != std::string::npos ? !parse_isetp_ex_ops(ops, insn)
                                                  : !parse_isetp_ops(ops, insn)) {
        return result;
    }
    // `.U32` 是**无符号**；文本里没有它 = **有符号**（w2 bit9，见 spike/isetp64/）。
    insn.isetp_signed = mnemonic.find(".U32") == std::string::npos;
    // BoolOp：`.OR` / `.XOR`（默认 `.AND`）。
    if (mnemonic.find(".OR") != std::string::npos) {
        insn.isetp_boolop = 1;
    } else if (mnemonic.find(".XOR") != std::string::npos) {
        insn.isetp_boolop = 2;
    }
    // `FSETP.<rel>.AND …` 与 ISETP 走同一份 ops 解析，只有 opcode 不同（浮点比较）。
    if (mnemonic.rfind("FSETP", 0) == 0) {
        insn.op = insn.op == Op::IsetpReg ? Op::FsetpReg : Op::FsetpImm;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// `BRA <tok>`：tok 是数字就当偏移，否则当标签名（偏移由 parse_text 两遍回填）。
ParseResult parse_bra(const std::string& operands) {
    ParseResult result;
    if (operands.empty()) {
        return result;
    }
    Insn insn;
    insn.op = Op::Bra;
    insn.pred = 7;  // 无条件；谓词由 parse_insn 的外层覆盖
    // 数字（含负数 / 0x）当偏移，否则当标签名。
    const bool numeric = !operands.empty() && (operands[0] == '-' || operands[0] == '+' ||
                                               (operands[0] >= '0' && operands[0] <= '9'));
    if (numeric) {
        insn.imm = static_cast<std::uint32_t>(std::strtol(operands.c_str(), nullptr, 0));
    } else {
        result.branch_target = operands;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// `CALL.REL.NOINC <imm>`：imm 是「相对 pc+16」的有符号偏移（同 BRA 的那套）。
ParseResult parse_call(const std::string& operands) {
    ParseResult result;
    if (operands.empty()) {
        return result;
    }
    Insn insn;
    insn.op = Op::CallRel;
    insn.imm = static_cast<std::uint32_t>(std::strtol(operands.c_str(), nullptr, 0));
    result.insn = insn;
    result.ok = true;
    return result;
}

// `RET.REL.NODEC R<n>, <imm>`：w0.byte3 = 返回地址寄存器；imm 相对函数头（同 pc+16）。
// ptxas 的文本尾巴 `(k)` 这种符号注释它们不产 —— 我们只认数字形态。
ParseResult parse_ret(const std::string& operands) {
    ParseResult result;
    const std::size_t comma = operands.find(',');
    if (comma == std::string::npos) {
        return result;
    }
    const int reg = parse_reg(operands.substr(0, comma));
    if (reg < 0) {
        return result;
    }
    Insn insn;
    insn.op = Op::RetRel;
    insn.src_tail = reg;
    insn.imm =
        static_cast<std::uint32_t>(std::strtol(operands.substr(comma + 1).c_str(), nullptr, 0));
    result.insn = insn;
    result.ok = true;
    return result;
}

}  // namespace

ParseResult parse_insn_body(const std::string& text);
ParseResult parse_insn(const std::string& text) {
    // 先剥 `@P0 ` / `@!P1 ` 前缀（SASS 文本里谓词写在助记符前面）。
    std::uint8_t pred = 7;
    bool pred_not = false;
    std::string body = text;
    if (!body.empty() && body[0] == '@') {
        const std::size_t sp = body.find(' ');
        if (sp == std::string::npos || !parse_pred(body.substr(0, sp), pred, pred_not)) {
            return ParseResult{};
        }
        body = body.substr(sp + 1);
    }
    ParseResult result = parse_insn_body(body);
    if (result.ok && pred != 7) {
        result.insn.pred = pred;
        result.insn.pred_not = pred_not;
    }
    return result;
}

// `BAR.SYNC.DEFER_BLOCKING 0x0` —— barrier 编号是十六进制（0x 前缀）。
ParseResult parse_bar_sync(const std::string& operands) {
    ParseResult result;
    std::uint32_t barrier = 0;
    if (!parse_hex(operands, barrier)) {
        return result;
    }
    Insn insn;
    insn.op = Op::BarSync;
    insn.imm = barrier;
    result.insn = insn;
    result.ok = true;
    return result;
}

// `FFMA Rd, Ra, Rb|0x.., Rc`（`fma.rn.f32`，2026-12-20，spike/ffma/）：与 IMAD **同构** ——
// dst = w0.byte2、Ra = w0.byte3、Rb = w1（寄存器号 / 浮点立即数的位模式）、**Rc = w2 低字节**。
// Rb 是寄存器 → `FfmaReg`（0x7223）；是立即数 → `FfmaImm`（0x7823）。
ParseResult parse_ffma(const std::string& mnemonic, const std::string& operands) {
    (void)mnemonic;
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 4) {
        return result;
    }
    Insn insn;
    insn.op = Op::FfmaReg;
    insn.dst = parse_reg(ops[0]);
    insn.src_tail = parse_reg(ops[1]);
    insn.rc_reg = parse_reg(ops[3]);
    if (insn.dst < 0 || insn.src_tail < 0 || insn.rc_reg < 0) {
        return result;
    }
    const int rb = parse_reg(ops[2]);
    if (rb >= 0) {
        insn.src2_reg = rb;
    } else {
        std::uint32_t imm = 0;
        if (!parse_hex(ops[2], imm)) {
            return result;
        }
        insn.op = Op::FfmaImm;
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// `IABS Rd, Rs`（`abs.s32`，2026-12-21，spike/abs/）—— 与 I2F 同形：
// dst = w0.byte2、**源在 w1**（src2_reg）、w0.byte3 恒 0。
ParseResult parse_iabs(const std::string& mnemonic, const std::string& operands) {
    (void)mnemonic;
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 2) {
        return result;
    }
    Insn insn;
    insn.op = Op::Iabs;
    insn.dst = parse_reg(ops[0]);
    insn.src2_reg = parse_reg(ops[1]);
    insn.src_tail = 0;
    if (insn.dst < 0 || insn.src2_reg < 0) {
        return result;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// `SEL Rd, Ra, Rb|imm, Pn` / `FSEL …`（`selp.b32|u32|f32`，2026-12-21，spike/selp/）：
// Rd = w0.byte2、Ra = w0.byte3、Rb = w1、**谓词在 w2 的 bit23..25（取反 bit26）**。
// 助记符前缀 FSEL / SEL 决定 opcode 组（0x72xx/0x78xx 对 0x7208/0x7808）。
// `P0` / `!P1` → `@P0` / `@!P1`（`parse_pred` 只认带 `@` 的形态）。
std::string pred_tok_with_at(const std::string& tok) {
    return tok.empty() || tok[0] == '@' ? tok : "@" + tok;
}

ParseResult parse_sel(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 4) {
        return result;
    }
    const bool fsel = mnemonic.rfind("FSEL", 0) == 0;
    Insn insn;
    insn.dst = parse_reg(ops[0]);
    insn.src_tail = parse_reg(ops[1]);
    if (insn.dst < 0 || insn.src_tail < 0) {
        return result;
    }
    if (!parse_pred(pred_tok_with_at(ops[3]), insn.pred, insn.pred_not)) {
        return result;
    }
    std::uint32_t imm = 0;
    const int rb = parse_reg(ops[2]);
    if (rb >= 0) {
        insn.src2_reg = rb;
        insn.op = fsel ? Op::FselReg : Op::SelReg;
    } else if (parse_hex(ops[2], imm)) {
        insn.imm = imm;
        insn.imm_is_const = false;
        insn.op = fsel ? Op::FselImm : Op::SelImm;
    } else {
        return result;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// `PRMT Rd, Ra, <选择子>, Rb`（`prmt.b32`，2026-12-21，spike/prmt/）—— 与 nvdisasm 的
// 打印顺序一致：第 3 个操作数是**选择子**（寄存器 → 0x7216 / 立即数 → 0x7816），
// 第 4 个是第二个数据字（**w2 低字节**）。
ParseResult parse_prmt(const std::string& mnemonic, const std::string& operands) {
    (void)mnemonic;
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 4) {
        return result;
    }
    Insn insn;
    insn.dst = parse_reg(ops[0]);
    insn.src_tail = parse_reg(ops[1]);
    insn.rc_reg = parse_reg(ops[3]);
    if (insn.dst < 0 || insn.src_tail < 0 || insn.rc_reg < 0) {
        return result;
    }
    std::uint32_t imm = 0;
    const int sel = parse_reg(ops[2]);
    if (sel >= 0) {
        insn.op = Op::PrmtReg;
        insn.src2_reg = sel;
    } else if (parse_hex(ops[2], imm)) {
        insn.op = Op::PrmtImm;
        insn.imm = imm;
        insn.imm_is_const = false;
    } else {
        return result;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// `F2I[.U32][.{TRUNC|FLOOR|CEIL}].NTZ Rd, Rs`（`cvt.*.f32`，2026-12-21，spike/f2i/）：
// dst = w0.byte2、**源在 w1**（src2_reg）、byte3 恒 0；w2 的 bit14..15 = 舍入、bit8 = 有符号。
ParseResult parse_f2i(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 2) {
        return result;
    }
    Insn insn;
    insn.op = Op::F2I;
    insn.dst = parse_reg(ops[0]);
    insn.src2_reg = parse_reg(ops[1]);
    insn.src_tail = 0;
    if (insn.dst < 0 || insn.src2_reg < 0) {
        return result;
    }
    insn.src_unsigned = mnemonic.find(".U32") != std::string::npos;
    if (mnemonic.find(".TRUNC") != std::string::npos) {
        insn.f2i_round = 3;
    } else if (mnemonic.find(".FLOOR") != std::string::npos) {
        insn.f2i_round = 1;
    } else if (mnemonic.find(".CEIL") != std::string::npos) {
        insn.f2i_round = 2;
    } else {
        insn.f2i_round = 0;  // rni（nvdisasm 不写舍入名）
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// `FRND[.{TRUNC|FLOOR|CEIL}] Rd, Rs`（`cvt.*.f32.f32`，2026-12-21，spike/frnd/）——
// 与 F2I 同形（dst = w0.byte2、源在 w1、byte3 恒 0）；w2 的 bit14..15 = 舍入。
ParseResult parse_frnd(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 2) {
        return result;
    }
    Insn insn;
    insn.op = Op::FRND;
    insn.dst = parse_reg(ops[0]);
    insn.src2_reg = parse_reg(ops[1]);
    insn.src_tail = 0;
    if (insn.dst < 0 || insn.src2_reg < 0) {
        return result;
    }
    if (mnemonic.find(".TRUNC") != std::string::npos) {
        insn.f2i_round = 3;
    } else if (mnemonic.find(".FLOOR") != std::string::npos) {
        insn.f2i_round = 1;
    } else if (mnemonic.find(".CEIL") != std::string::npos) {
        insn.f2i_round = 2;
    } else {
        insn.f2i_round = 0;  // rni（nvdisasm 不写舍入名）
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// `HMMA.16816.F32 Rd, Ra, Rb, Rc` —— 四个操作数都是**寄存器组的起点**
// （dst/Ra/Rc 各 4 连号、Rb 2 连号）；`WARPSYNC 0xffffffff` 是 `.sync.aligned` 的产物。
ParseResult parse_hmma(const std::string& /*mnemonic*/, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 4) {
        return result;
    }
    Insn insn;
    insn.op = Op::Hmma;
    insn.dst = parse_reg(ops[0]);
    insn.src_tail = parse_reg(ops[1]);
    insn.src2_reg = parse_reg(ops[2]);
    insn.rc_reg = parse_reg(ops[3]);
    if (insn.dst < 0 || insn.src_tail < 0 || insn.src2_reg < 0 || insn.rc_reg < 0) {
        return result;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

ParseResult parse_warpsync(const std::string& /*mnemonic*/, const std::string& operands) {
    ParseResult result;
    std::uint32_t imm = 0;
    if (!parse_hex(operands, imm) || imm != 0xffffffffu) {
        return result;
    }
    result.insn = Insn{Op::Warpsync};
    result.ok = true;
    return result;
}

// `SHF.L.U64.HI Rd, Ra, imm, Rc`（`shl.b64` 的高半，2026-12-25）—— 4 个操作数。
ParseResult parse_shfl_u64(const std::string& /*mnemonic*/, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 4) {
        return result;
    }
    Insn insn;
    insn.op = Op::ShfL;
    insn.shf_u64 = true;
    insn.dst = parse_reg(ops[0]);
    insn.src_tail = parse_reg(ops[1]);
    insn.rc_reg = parse_reg(ops[3]);
    if (insn.dst < 0 || insn.src_tail < 0 || insn.rc_reg < 0 || !parse_hex(ops[2], insn.imm)) {
        return result;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// `F2FP.F16.F32.PACK_AB Rd, RZ, Ra` / `HADD2.F32 Rd, -RZ, Ra.H0_H0`（2026-12-25，spike/f16/）——
// 两条的 Ra 槽都是固定 RZ（一个正、一个取负），只有 dst 与「源」在变。
ParseResult parse_f2fp(const std::string& /*mnemonic*/, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 3) {
        return result;
    }
    Insn insn;
    insn.op = Op::F2fp;
    insn.dst = parse_reg(ops[0]);
    insn.src2_reg = parse_reg(ops[2]);
    if (insn.dst < 0 || insn.src2_reg < 0) {
        return result;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

ParseResult parse_hadd2(const std::string& /*mnemonic*/, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 3) {
        return result;
    }
    std::string src = ops[2];
    const std::size_t dot = src.find('.');  // 去掉 `.H0_H0`
    if (dot != std::string::npos) {
        src = src.substr(0, dot);
    }
    Insn insn;
    insn.op = Op::Hadd2;
    insn.dst = parse_reg(ops[0]);
    insn.src2_reg = parse_reg(src);
    if (insn.dst < 0 || insn.src2_reg < 0) {
        return result;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// 取 `[ … ]` 里的内容（从 pos 起往后找）。
bool take_bracket(const std::string& s, std::size_t pos, std::string& out, std::size_t& after) {
    const std::size_t lb = s.find('[', pos);
    const std::size_t rb = lb == std::string::npos ? std::string::npos : s.find(']', lb);
    if (rb == std::string::npos) {
        return false;
    }
    out = s.substr(lb + 1, rb - lb - 1);
    after = rb + 1;
    return true;
}

// 助记符里的宽度与 `.BYPASS`（`LDGSTS.E[.BYPASS][.64|.128]`）。
void ldgsts_size(const std::string& mnemonic, Insn& insn) {
    insn.cp_bytes = mnemonic.find(".128") != std::string::npos
                        ? 16
                        : (mnemonic.find(".64") != std::string::npos ? 8 : 4);
    insn.cp_bypass = mnemonic.find("BYPASS") != std::string::npos;
}

// `LDGSTS.E[.BYPASS][.64|.128] [Rd(+off)], [Rs.64]`（`cp.async`，2026-12-25 spike/cp.async/）——
// 两个方括号：第一个是**共享**地址（可带共享偏移），第二个是 global 地址。
ParseResult parse_ldgsts(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    std::string shared;
    std::string global;
    std::size_t pos = 0;
    if (!take_bracket(operands, 0, shared, pos) || !take_bracket(operands, pos, global, pos)) {
        return result;
    }
    Insn insn;
    insn.op = Op::Ldgsts;
    ldgsts_size(mnemonic, insn);
    const std::size_t plus = shared.find('+');  // 共享偏移 `R21+0x300`
    if (plus != std::string::npos) {
        if (!parse_hex(shared.substr(plus + 1), insn.imm)) {
            return result;
        }
        shared = shared.substr(0, plus);
    }
    const std::size_t dot = global.find('.');  // 去掉 `.64`
    if (dot != std::string::npos) {
        global = global.substr(0, dot);
    }
    insn.dst = parse_reg(shared);
    insn.addr_reg = parse_reg(global);
    if (insn.dst < 0 || insn.addr_reg < 0) {
        return result;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// `DEPBAR.LE SB0, N`（`cp.async.wait_group N`）：N 在第二个操作数。
ParseResult parse_depbar(const std::string& /*mnemonic*/, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    std::uint32_t n = 0;
    if (ops.size() != 2 || !parse_hex(ops[1], n)) {
        return result;
    }
    Insn insn;
    insn.op = Op::Depbar;
    insn.imm = n;
    result.insn = insn;
    result.ok = true;
    return result;
}

// `LDGDEPBAR`（`cp.async.commit_group`）—— 无操作数。
ParseResult parse_ldgdbar(const std::string& /*mnemonic*/, const std::string& /*operands*/) {
    ParseResult result;
    result.insn = Insn{Op::Ldgdbar};
    result.ok = true;
    return result;
}

// `POPC Rd, Rs` / `BREV Rd, Rs` / `FLO.U32 Rd, Rs` —— 两个操作数，源在 w1（`src2_reg`）、
// dst 在 w0.byte2（2026-12-24 实测，spike/misc-batch/）。三者的差别只在 opcode + w2。
ParseResult parse_unary_w1(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() != 2) {
        return result;
    }
    Insn insn;
    insn.op = mnemonic == "POPC" ? Op::Popc : (mnemonic == "BREV" ? Op::Brev : Op::Flo);
    insn.dst = parse_reg(ops[0]);
    insn.src2_reg = parse_reg(ops[1]);
    if (insn.dst < 0 || insn.src2_reg < 0) {
        return result;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// 助记符按 `.` 切段：`ATOMG.E.ADD.F32.FTZ.RN.STRONG.GPU` → 8 段。
std::vector<std::string> split_dots(const std::string& s) {
    std::vector<std::string> parts;
    std::string cur;
    for (char c : s) {
        if (c == '.') {
            parts.push_back(cur);
            cur.clear();
            continue;
        }
        cur.push_back(c);
    }
    parts.push_back(cur);
    return parts;
}

// 原子操作名 → 4 位 op 码；不认识返回 -1。
int atom_op_code(const std::string& name) {
    static const std::pair<const char*, std::uint8_t> kOp[] = {
        {"ADD", 0}, {"MIN", 1}, {"MAX", 2}, {"INC", 3},  {"DEC", 4},
        {"AND", 5}, {"OR", 6},  {"XOR", 7}, {"EXCH", 8},
    };
    for (const auto& [n, code] : kOp) {
        if (name == n) {
            return code;
        }
    }
    return -1;
}

// 类型段 → w2 的 3 位类型码；不是类型段返回 -1（`.F32.FTZ.RN` 里只有 `F32` 命中）。
int atom_type_code(const std::string& part) {
    static const std::pair<const char*, std::uint8_t> kType[] = {
        {"S32", 1}, {"64", 2}, {"F32", 3}, {"S64", 5}, {"F64", 6},
    };
    for (const auto& [n, code] : kType) {
        if (part == n) {
            return code;
        }
    }
    return -1;
}

// 助记符的后半段：op / 类型 / `.STRONG.GPU`（**只认**我们发的那个形态，别的位不猜）。
bool fill_atom_head(const std::vector<std::string>& parts, Insn& insn) {
    insn.op = parts[2] == "CAS" ? Op::AtomgCas : Op::Atomg;
    if (insn.op == Op::Atomg) {
        const int code = atom_op_code(parts[2]);
        if (code < 0) {
            return false;
        }
        insn.atom_op = static_cast<std::uint8_t>(code);
    }
    bool strong = false;
    bool gpu = false;
    for (std::size_t i = 3; i < parts.size(); ++i) {
        strong = strong || parts[i] == "STRONG";
        gpu = gpu || parts[i] == "GPU";
        const int t = atom_type_code(parts[i]);
        if (t >= 0) {
            insn.atom_type = static_cast<std::uint8_t>(t);
        }
    }
    return strong && gpu;
}

// 操作数：`PT, Rd, [Ra(+off)], src`（CAS 再加一个 `new`）。
bool fill_atom_operands(const std::vector<std::string>& ops, Insn& insn) {
    insn.dst = parse_reg(ops[1]);
    std::uint32_t offset = 0;
    int addr = -1;
    const bool addr_ok = parse_addr(ops[2], addr, offset);
    insn.addr_reg = addr;
    insn.imm = offset;  // w1 高 24 位的地址偏移（与 STG 同一个字段）
    insn.src2_reg = parse_reg(ops[3]);
    if (insn.dst < 0 || !addr_ok || insn.src2_reg < 0) {
        return false;
    }
    if (insn.op != Op::AtomgCas) {
        return true;
    }
    insn.atom_new = parse_reg(ops[4]);
    return insn.atom_new >= 0;
}

// `ATOMG.E.ADD.STRONG.GPU PT, R15, [R4.64], R15` /
// `ATOMG.E.CAS.64.STRONG.GPU PT, R4, [R10], R4, R6` —— 与 `format_atomg`（encode.cpp）互为逆。
// 拆成 4 个小函数是为了压 CCN（一版写下来是 26，门限 10）。
ParseResult parse_atomg(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> parts = split_dots(mnemonic);
    if (parts.size() < 4 || parts[0] != "ATOMG" || parts[1] != "E") {
        return result;
    }
    Insn insn;
    if (!fill_atom_head(parts, insn)) {
        return result;
    }
    const std::vector<std::string> ops = split_operands(operands);
    const std::size_t want = insn.op == Op::AtomgCas ? 5u : 4u;
    if (ops.size() != want || ops[0] != "PT" || !fill_atom_operands(ops, insn)) {
        return result;
    }
    result.insn = insn;
    result.ok = true;
    return result;
}

// 助记符前缀 → 解析函数（**加一条指令 = 加一行**）。
// 这些 op 的字段布局与寄存器型那条通用路径不同（源在 w1 / 源在 w2 低字节 / 合并谓词…），
// 各自一个 parse 函数。放在这里而不是 parse_reg_insn：后者的 CCN 已经贴着 10 的上限。
bool parse_by_table(const std::string& mnemonic, const std::string& operands, ParseResult& out) {
    using Fn = ParseResult (*)(const std::string&, const std::string&);
    static const std::pair<const char*, Fn> kTable[] = {
        {"I2F", parse_i2f},           {"SHF.R", parse_shfr},         {"SHF.L.W", parse_shfr},
        {"IMNMX", parse_imnmx},       {"FFMA", parse_ffma},          {"IABS", parse_iabs},
        {"SEL", parse_sel},           {"FSEL", parse_sel},           {"PRMT", parse_prmt},
        {"F2I", parse_f2i},           {"FRND", parse_frnd},          {"ATOMG", parse_atomg},
        {"POPC", parse_unary_w1},     {"BREV", parse_unary_w1},      {"FLO.U32", parse_unary_w1},
        {"HMMA", parse_hmma},         {"WARPSYNC", parse_warpsync},  {"LDGSTS", parse_ldgsts},
        {"LDGDEPBAR", parse_ldgdbar}, {"DEPBAR", parse_depbar},      {"F2FP", parse_f2fp},
        {"HADD2", parse_hadd2},       {"SHF.L.U64", parse_shfl_u64},
    };
    for (const auto& [prefix, fn] : kTable) {
        if (mnemonic.rfind(prefix, 0) == 0) {
            out = fn(mnemonic, operands);
            return true;
        }
    }
    return false;
}

// 特殊助记符的分派（访存 / ULDC / S2R / 控制流）。
// 抽出来压 parse_insn_body 的 CCN（加 BAR.SYNC 后它到了 12，上限 10）。
// 返回 true = 已处理（`out` 是结果）；false = 交给寄存器型那条通用路径。
bool parse_special(const std::string& mnemonic, const std::string& operands, ParseResult& out) {
    if (is_mem_mnemonic(mnemonic)) {
        out = parse_mem_insn(mnemonic, operands);
        return true;
    }
    if (mnemonic.rfind("ULDC", 0) == 0) {
        out = parse_uldc_insn(operands);
        return true;
    }
    if (mnemonic == "S2R") {
        out = parse_s2r_ops(split_operands(operands));
        return true;
    }
    if (parse_by_table(mnemonic, operands, out)) {
        return true;  // I2F / SHF.R / IMNMX —— 见 kTable
    }
    if (is_control_mnemonic(mnemonic)) {
        out = parse_control(mnemonic, operands);
        return true;
    }
    return false;
}

ParseResult parse_insn_body(const std::string& text) {
    const std::size_t space = text.find(' ');
    const std::string mnemonic = space == std::string::npos ? text : text.substr(0, space);
    if (mnemonic == "EXIT" || mnemonic == "NOP") {
        ParseResult result;
        result.insn = Insn{mnemonic == "EXIT" ? Op::Exit : Op::Nop};
        result.ok = true;
        return result;
    }
    if (mnemonic == "LDGDEPBAR") {  // `cp.async.commit_group` —— 无操作数
        ParseResult result;
        result.insn = Insn{Op::Ldgdbar};
        result.ok = true;
        return result;
    }
    if (mnemonic == "BAR.SYNC.DEFER_BLOCKING") {
        return parse_bar_sync(space == std::string::npos ? std::string() : text.substr(space + 1));
    }
    if (space == std::string::npos) {
        return ParseResult{};
    }
    const std::string operands = text.substr(space + 1);
    // 按助记符分派：**不能看有没有方括号** —— `c[0x0][0x28]` 里也有，
    // 那会把常量引用的寄存器型指令误判成访存。
    ParseResult special;
    if (parse_special(mnemonic, operands, special)) {
        return special;
    }
    return parse_reg_insn(mnemonic, operands);
}

namespace {

// 去首尾空白（标签行判断要用）。
std::string trim_copy(const std::string& s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r')) {
        ++b;
    }
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r')) {
        --e;
    }
    return s.substr(b, e - b);
}

// 第一遍：切行、跳过空行与 `#` 注释、收集标签。
// 返回「指令行」（保留行号给报错用）；标签记成「第几条指令」——分支偏移按指令
// 索引算，不是按行号。
std::vector<std::pair<std::size_t, std::string>> collect_lines(
    const std::string& text, std::unordered_map<std::string, std::size_t>& labels) {
    std::vector<std::pair<std::size_t, std::string>> out;
    std::size_t line_no = 0;
    std::size_t pos = 0;
    std::size_t insn_count = 0;
    while (pos <= text.size()) {
        const std::size_t end = text.find('\n', pos);
        const std::string raw =
            text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        pos = end == std::string::npos ? text.size() + 1 : end + 1;
        ++line_no;

        const std::string line = trim_copy(raw);
        if (line.empty() || line[0] == '#') {
            continue;
        }
        // 标签行：以 `:` 结尾且中间没空格（`.L_x_0:`）。
        if (line.back() == ':' && line.find(' ') == std::string::npos) {
            labels.emplace(line.substr(0, line.size() - 1), insn_count);
            continue;
        }
        out.emplace_back(line_no, line);
        ++insn_count;
    }
    return out;
}

}  // namespace

bool parse_text(const std::string& text, std::vector<Insn>& out, std::string& error) {
    out.clear();
    std::unordered_map<std::string, std::size_t> labels;
    const auto lines = collect_lines(text, labels);
    for (const auto& [line_no, line] : lines) {
        const ParseResult parsed = parse_insn(line);
        if (!parsed.ok) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "第 %zu 行解析失败：", line_no);
            error = buf + line;
            return false;
        }
        Insn insn = parsed.insn;
        if (!parsed.branch_target.empty()) {
            const auto it = labels.find(parsed.branch_target);
            if (it == labels.end()) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "第 %zu 行：未知标签 ", line_no);
                error = buf + parsed.branch_target;
                return false;
            }
            // 目标 = 自身地址 + imm + 16  =>  imm = (目标索引 - 自身索引) * 16 - 16
            const auto delta =
                static_cast<long long>(it->second) - static_cast<long long>(out.size());
            insn.imm = static_cast<std::uint32_t>(delta * 16 - 16);
        }
        out.push_back(insn);
    }
    return true;
}

}  // namespace ctxas::sass
