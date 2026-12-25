// ctxas lower —— 算术族（`add/sub/and/or/xor/shl`、`mul.wide`、`mad`、`shr`、`min/max`、`cvt`
// 外的整数算术）
//
// 定义在 `ctxas::codegen::lower_detail`（声明见 `lower_internal.hpp`；原 lower.cpp
// 搬来，逻辑未改）。
#include "codegen/lower_internal.hpp"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ctxas::codegen::lower_detail {

// 算术助记符 → (SASS op, LUT, 取反位)。**表驱动**：加一条 = 加一行。
// `sub` 不换 opcode，靠 negate 位；`.f32` 那两行必须先判（`add.f32` 也以 `add.` 开头，
// 落到整数表会被当成 IADD3）—— 所以表里带 `fp` 标记，按「是不是 .f32」筛。
bool arith_op(const std::string& head, Insn& insn) {
    const bool fp = head.find(".f32") != std::string::npos;
    struct Entry {
        const char* prefix;
        bool fp;
        Op op;
        std::uint8_t lut;
        bool negate;
    };
    static constexpr Entry kTable[] = {
        {"add.", true, Op::FaddConst, 0, false},  // 立即数/常量档；寄存器源由 refine_fp_op 改
        {"mul.", true, Op::FmulConst, 0, false}, {"add.", false, Op::Iadd3, 0, false},
        {"sub.", false, Op::Iadd3, 0, true},     {"and.", false, Op::Lop3, 0xc0, false},
        {"or.", false, Op::Lop3, 0xfc, false},   {"xor.", false, Op::Lop3, 0x3c, false},
        {"shl.", false, Op::ShfL, 0, false},
    };
    for (const Entry& e : kTable) {
        if (e.fp != fp || head.rfind(e.prefix, 0) != 0) {
            continue;
        }
        insn.op = e.op;
        insn.lut = e.lut;
        insn.negate = e.negate;
        return true;
    }
    return false;
}

// `add.u32 %r3, %r1, %r2;` → IADD3 R3, R1, R2, RZ
//
// 浮点的具体形态要等第二源解析完才知道：寄存器 → Reg 变体，普通数字 → Imm 变体，
// 常量 bank → 保持 arith_op 定的 Const 变体。抽出来是为了压 emit_arith 的 CCN。
bool refine_fp_op(Insn& insn, std::string& why) {
    const bool mul = is_fmul(insn.op);
    if (insn.src2_reg >= 0) {
        insn.op = mul ? Op::FmulReg : Op::FaddReg;
        return true;
    }
    if (!insn.imm_is_const) {
        if (mul) {
            why = "FMUL 的立即数源尚未实测，暂不支持";
            return false;
        }
        insn.op = Op::FaddImm;
    }
    return true;
}

// tokenize 把 `,` 切成独立 token，所以三个操作数在 begin+1 / +3 / +5。
bool Emitter::arith_regs(const std::vector<Token>& t, std::size_t begin, Insn& insn,
                         std::string& why) {
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.src_tail = reg_of(t[begin + 3].text, why);
    return insn.src_tail >= 0;
}

// `fma.rn.f32 d, a, b, c;` → `FFMA Rd, Ra, Rb, Rc`（2026-12-20，spike/ffma/）。
// 四个操作数（不是 emit_arith 的三操作数形态），所以单开一个发射函数：
// dst = begin+1、Ra = begin+3、Rb = begin+5、Rc = begin+7。
// Rb 是寄存器 → FfmaReg（0x7223）；是立即数 → FfmaImm（0x7823）。
// 只实测过 `.rn` 一档 —— rm/rp/rz 明确报错，不猜（同 cvt 的口径）。
bool Emitter::emit_fma(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why) {
    if (t[begin].text != "fma.rn.f32") {
        why = "不支持的 fma 形态：" + t[begin].text;
        return false;
    }
    if (end < begin + 8) {
        why = "fma 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::FfmaReg;
    if (!arith_regs(t, begin, insn, why)) {  // dst = begin+1、Ra = begin+3
        return false;
    }
    insn.rc_reg = reg_of(t[begin + 7].text, why);
    if (insn.rc_reg < 0) {
        return false;
    }
    std::string ignored;
    const int rb = reg_of(t[begin + 5].text, ignored);
    if (rb >= 0) {
        insn.src2_reg = rb;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "fma 的第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.op = Op::FfmaImm;
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insns.push_back(insn);
    return true;
}

// `mul.wide.*` / `mad.*` 的专属路径（不是普通 32 位算术）。
// 抽出来压 `emit_arith` 的 CCN（加 mad 后它到了 11）。
// 返回 true = 已处理（`ok` 是结果）。
bool Emitter::emit_arith(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                         std::string& why) {
    if (has_64bit_type(t[begin].text)) {
        return emit_arith_64(t, begin, end, why);
    }
    if (end < begin + 6) {
        why = "算术语句形态不认识";
        return false;
    }
    Insn insn;
    if (!arith_op(t[begin].text, insn)) {
        why = "不支持的算术：" + t[begin].text;
        return false;
    }
    if (!arith_regs(t, begin, insn, why)) {
        return false;
    }

    // 第二源：寄存器或立即数。先试寄存器，失败再看是不是数字。
    std::string ignored;
    const int src2 = reg_of(t[begin + 5].text, ignored);
    if (src2 >= 0) {
        insn.src2_reg = src2;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    // 浮点的三种形态在 arith_op 里只能定到「FADD/FMUL 大类」，具体到哪个 Op
    // 要等第二源解析完才知道（见 refine_fp_op）。
    if (is_fp_arith(insn.op) && !refine_fp_op(insn, why)) {
        return false;
    }
    insns.push_back(insn);
    return true;
}

// 64 位减法 `sub.s64 / sub.u64 d, a, b` —— 与加法**同一套进位谓词**，只是第三源的修饰：
//   IADD3   Rd,   P6, Ra,   -Rb,  RZ            低半（取反 → 进位就是「借位」）
//   IADD3.X Rd+1,     Ra+1, ~Rb+1, RZ, P6, !PT  高半（**按位非**，不是取反）
// 形态见 spike/sub64/（ptxas：`IADD3 R15, P1, RZ, -c[0x0][0x180], RZ` +
// `IADD3.X R17, RZ, ~R11, RZ, P1, !PT`）。`-` 与 `~` 是**同一个 w1 bit31**。
// 立即数形态：ptxas 把常数**先在编译期取负**（`-0x64`，高半 `-0x1`）→ 我们也这么算：
// 低半 = 0 - imm，高半 = ~imm（32 位立即数的高半恒 0）。
bool Emitter::emit_sub_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                          std::string& why) {
    if (end < begin + 6) {
        why = "64 位减形态不认识";
        return false;
    }
    Insn lo;
    lo.op = Op::Iadd3;
    lo.dst = reg_of(t[begin + 1].text, why, true);
    if (lo.dst < 0) {
        return false;
    }
    lo.src_tail = reg_of(t[begin + 3].text, why);
    if (lo.src_tail < 0) {
        return false;
    }
    lo.carry_out = static_cast<std::uint8_t>(kCarryPred);
    Insn hi;
    hi.op = Op::Iadd3;
    hi.dst = lo.dst + 1;
    hi.src_tail = lo.src_tail + 1;
    hi.carry_in = kCarryPred;
    std::string ignored;
    const int src2 = reg_of(t[begin + 5].text, ignored);
    if (src2 >= 0) {
        lo.src2_reg = src2;
        lo.negate = true;  // -Rb
        hi.src2_reg = src2 + 1;
        hi.not_b = true;  // ~Rb
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "64 位减的第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        lo.imm = 0u - imm;  // 低半：编译期取负（ptxas 也是 -0x64）
        lo.imm_is_const = false;
        // 高半：**不是** `~imm` —— 32 位立即数的高半是 0，它的按位非是 0xFFFFFFFF
        // （ptxas 高半发 `-0x1`）。写 `~imm` 会得到 0xFFFFFF9C，差得离谱。
        hi.imm = 0xFFFFFFFFu;
        hi.imm_is_const = false;
    }
    insns.push_back(lo);
    insns.push_back(hi);
    return true;
}

// `neg.s64 d, a` = 0 - a —— 与 `sub.s64` 同形，只是第一源取 RZ（= 0）：
//   IADD3   Rd,   P6, RZ, -Ra_lo, RZ
//   IADD3.X Rd+1,     RZ, ~Ra_hi, RZ, P6, !PT
// （语料里 `neg.s64` 只有 hacc 的两处；ptxas 有时会把它折成别的形状，语义相同。）
bool Emitter::emit_neg_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                          std::string& why) {
    if (end < begin + 4) {
        why = "neg.s64 形态不认识";
        return false;
    }
    Insn lo;
    lo.op = Op::Iadd3;
    lo.dst = reg_of(t[begin + 1].text, why, true);
    if (lo.dst < 0) {
        return false;
    }
    const int src = reg_of(t[begin + 3].text, why);
    if (src < 0) {
        return false;
    }
    lo.src_tail = sass::kRz;  // 0 - a
    lo.src2_reg = src;
    lo.negate = true;
    lo.carry_out = static_cast<std::uint8_t>(kCarryPred);
    Insn hi;
    hi.op = Op::Iadd3;
    hi.dst = lo.dst + 1;
    hi.src_tail = sass::kRz;
    hi.src2_reg = src + 1;
    hi.not_b = true;
    hi.carry_in = kCarryPred;
    insns.push_back(lo);
    insns.push_back(hi);
    return true;
}

// 64 位右移 `shr.u64 d, a, imm`（语料里位移量只有立即数：1 / 2 / 32，见 spike/shr64/）。
//   imm 1..31：低半 `SHF.R.U64 Rd, Ra_lo, imm, Ra_hi`（funnel：**两个源字都进**）
//              高半 `SHF.R.U32.HI Rd+1, RZ, imm, Ra_hi`
//   imm == 32：低半 = 高字（`IMAD.MOV.U32 Rd, RZ, RZ, Ra_hi`）、高半 = 0（`… Rd+1, RZ, RZ, RZ`）
//   imm == 0 ：低半 = 低字、高半 = 高字（两条 MOV）
// 注意 SHF 的位移量是 5 位（& 31）→ **imm 32 不能直接喂 SHF**（会变成不移位）。
// `shl.b64 %rd44, %rd11, 2` —— 64 位左移**立即数**（2026-12-25，spike/f16/probe7.ptx）：
//   N in 1..31： hi = `SHF.L.U64.HI Rd+1, a_lo, N, a_hi`（funnel：两源字拼起来左移取高半）
//                lo = `SHF.L.U32 Rd, a_lo, N, RZ`
//   N == 0：     纯搬字；(lo, hi) = (a_lo, a_hi)
//   N == 32：    (lo, hi) = (0, a_lo)
//   N in 33..63：(lo, hi) = (0, a_lo << (N-32))
bool Emitter::emit_shl_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                          std::string& why) {
    if (end < begin + 6) {
        why = "shl.b64 形态不认识";
        return false;
    }
    const int dst = reg_of(t[begin + 1].text, why, true);
    if (dst < 0) {
        return false;
    }
    const int src = reg_of(t[begin + 3].text, why);
    if (src < 0) {
        return false;
    }
    std::uint32_t imm = 0;
    if (!parse_u32(t[begin + 5].text, imm)) {
        why = "shl.b64 只认立即数位移量：" + t[begin + 5].text;
        return false;
    }
    if (imm >= 64) {
        why = "shl.b64 的位移量只做了 0..63：" + t[begin + 5].text;
        return false;
    }
    Insn lo;
    lo.dst = dst;
    Insn hi;
    hi.dst = dst + 1;
    if (imm == 0) {  // 纯搬字
        lo.op = Op::ImadMovReg;
        lo.rc_reg = src;
        hi.op = Op::ImadMovReg;
        hi.rc_reg = src + 1;
    } else if (imm >= 32) {  // 低字归零，高字 = a_lo << (imm-32)
        lo.op = Op::ImadMovReg;
        lo.rc_reg = sass::kRz;
        if (imm == 32) {
            hi.op = Op::ImadMovReg;
            hi.rc_reg = src;
        } else {
            hi.op = Op::ShfL;
            hi.src_tail = src;
            hi.imm = imm - 32;
            hi.imm_is_const = false;
        }
    } else {
        lo.op = Op::ShfL;
        lo.src_tail = src;
        lo.imm = imm;
        lo.imm_is_const = false;
        hi.op = Op::ShfL;
        hi.shf_u64 = true;  // 高位那半（带 Rc = 高字）
        hi.src_tail = src;
        hi.rc_reg = src + 1;
        hi.imm = imm;
        hi.imm_is_const = false;
    }
    // **先 hi 后 lo**：`dst == src`（就地位移）时 lo 会先把 a_lo 覆盖掉，而 hi 还要读它。
    // 两条互不依赖（hi 读 a_lo/a_hi 写 dst+1，lo 读 a_lo 写 dst）→ 换个顺序就安全。
    insns.push_back(hi);
    insns.push_back(lo);
    return true;
}

bool Emitter::emit_shr_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                          std::string& why) {
    if (end < begin + 6) {
        why = "shr.u64 形态不认识";
        return false;
    }
    const int dst = reg_of(t[begin + 1].text, why, true);
    if (dst < 0) {
        return false;
    }
    const int src = reg_of(t[begin + 3].text, why);
    if (src < 0) {
        return false;
    }
    std::uint32_t imm = 0;
    if (!parse_u32(t[begin + 5].text, imm)) {
        why = "shr.u64 只认立即数位移量：" + t[begin + 5].text;
        return false;
    }
    if (imm > 32) {
        why = "shr.u64 的位移量只做了 0..32：" + t[begin + 5].text;
        return false;
    }
    Insn lo;
    lo.dst = dst;
    Insn hi;
    hi.dst = dst + 1;
    if (imm == 0 || imm == 32) {
        // 纯搬字：imm 0 → (lo, hi) = (低字, 高字)；imm 32 → (高字, 0)
        lo.op = Op::ImadMovReg;
        lo.rc_reg = imm == 0 ? src : src + 1;
        hi.op = Op::ImadMovReg;
        hi.rc_reg = imm == 0 ? src + 1 : sass::kRz;
    } else {
        lo.op = Op::ShfRImm;
        lo.shf_u64 = true;
        lo.src_tail = src;    // Az = 低字
        lo.rc_reg = src + 1;  // Rc = 高字（funnel 的另一个源字）
        lo.imm = imm;
        lo.imm_is_const = false;
        hi.op = Op::ShfRImm;
        hi.src_tail = sass::kRz;  // `.HI` 档 byte3 恒 RZ
        hi.rc_reg = src + 1;
        hi.src_unsigned = true;
        hi.imm = imm;
        hi.imm_is_const = false;
    }
    insns.push_back(lo);
    insns.push_back(hi);
    return true;
}

// 64 位算术：`add.s64` / `add.u64` —— 一条拆成两条（进位写进保留谓词 P7）：
//   IADD3   Rd,      P7, Ra,   Rb,   RZ         低半（进位输出）
//   IADD3.X Rd + 1,      Ra+1, Rb+1, RZ, P7, !PT  高半（进位输入）
// 形态与位域见 spike/add64/。减法走 emit_sub_64。其余 64 位算术（and/shl/setp/st…）仍**明确报错**
// ——只发一条 32 位指令会把高半丢掉（静默错值）。
// 64 位算术的分派表（**加一条形态 = 加一行**）。
bool Emitter::emit_arith_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    using Fn = bool (Emitter::*)(const std::vector<Token>&, std::size_t, std::size_t, std::string&);
    static const std::pair<const char* const, Fn> kTable[] = {
        {"add.s64", &Emitter::emit_add_64}, {"add.u64", &Emitter::emit_add_64},
        {"sub.s64", &Emitter::emit_sub_64}, {"sub.u64", &Emitter::emit_sub_64},
        {"neg.s64", &Emitter::emit_neg_64}, {"shr.u64", &Emitter::emit_shr_64},
        {"shl.b64", &Emitter::emit_shl_64},
    };
    for (const auto& e : kTable) {
        if (t[begin].text == e.first) {
            return (this->*e.second)(t, begin, end, why);
        }
    }
    why = "不支持的 64 位算术：" + t[begin].text + "（做了 add/sub 的 s64/u64 与 shr.u64/shl.b64）";
    return false;
}

bool Emitter::emit_add_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                          std::string& why) {
    if (end < begin + 6) {
        why = "64 位加形态不认识";
        return false;
    }
    Insn lo;
    lo.op = Op::Iadd3;
    lo.dst = reg_of(t[begin + 1].text, why, true);
    if (lo.dst < 0) {
        return false;
    }
    lo.src_tail = reg_of(t[begin + 3].text, why);
    if (lo.src_tail < 0) {
        return false;
    }
    lo.carry_out = static_cast<std::uint8_t>(kCarryPred);
    std::string ignored;
    const int src2 = reg_of(t[begin + 5].text, ignored);
    if (src2 >= 0) {
        lo.src2_reg = src2;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "64 位加的第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        lo.imm = imm;
        lo.imm_is_const = false;
    }
    // 高半：同一对寄存器的 +1，进位从 P7 进；第二源若是寄存器也 +1，立即数则是 0。
    Insn hi;
    hi.op = Op::Iadd3;
    hi.dst = lo.dst + 1;
    hi.src_tail = lo.src_tail + 1;
    hi.carry_in = kCarryPred;
    if (lo.src2_reg >= 0) {
        hi.src2_reg = lo.src2_reg + 1;
    } else {
        hi.imm = 0;
        hi.imm_is_const = false;
    }
    insns.push_back(lo);
    insns.push_back(hi);
    return true;
}

// `mul.wide.s32 %rd2, %r1, 4;` → `IMAD.WIDE R2, R4, 0x4, RZ`
// —— 64 位目的（成对寄存器）+ 两个 32 位源。u32 档只差 word2 的 bit 9。
// 第三源恒 RZ：ptxas 会把 `mul.wide` 与后面的 `add.s64` 融成 `IMAD.WIDE …, acc`，
// 我们**不做融合**（两步各自编，语义一样）。
bool Emitter::emit_mul_wide(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    const std::string& head = t[begin].text;
    if (head != "mul.wide.s32" && head != "mul.wide.u32") {
        why = "不支持的 mul.wide 形态：" + head;
        return false;
    }
    if (end < begin + 6) {
        why = "mul.wide 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::ImadWide;
    insn.wide_unsigned = head == "mul.wide.u32";
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.src_tail = reg_of(t[begin + 3].text, why);
    if (insn.src_tail < 0) {
        return false;
    }
    std::string ignored;
    const int src2 = reg_of(t[begin + 5].text, ignored);
    if (src2 >= 0) {
        insn.src2_reg = src2;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "mul.wide 的第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insns.push_back(insn);
    return true;
}

// `mad.lo.s32 d, a, b, c` → `IMAD Rd, Ra, Rb, Rc`（2026-12-19 实测）：
//   Rd = w0.byte2、Ra = w0.byte3、Rb = w1、Rc = w2 的低字节。
//   Rb 是寄存器 → opcode 0x7224（与 IMAD.MOV.U32 同一档）；Rb 是立即数 → 0x7824
//   （**不能**用 0x7424：那个 opcode 不接受非 RZ 的 Ra/Rc）。
// ⚠️ c 必须是寄存器 —— hacc 里有一条 `mad.lo.s32 %r16, %r15, -1431655765, 715827882`
//    （c 也是立即数），那种形态明确报错、不猜。
bool Emitter::emit_mad(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why) {
    if (t[begin].text != "mad.lo.s32") {
        why = "不支持的 mad 形态：" + t[begin].text;
        return false;
    }
    if (end < begin + 8) {
        why = "mad 形态不认识";
        return false;
    }
    const int dst = reg_of(t[begin + 1].text, why, true);
    if (dst < 0) {
        return false;
    }
    const int ra = reg_of(t[begin + 3].text, why);
    if (ra < 0) {
        return false;
    }
    const int rc = reg_of(t[begin + 7].text, why);
    if (rc < 0) {
        return false;  // c 不是寄存器（hacc 那条 `mad.lo.s32 %r, %r, imm, imm`）→ 报错
    }
    Insn insn;
    insn.dst = dst;
    insn.src_tail = ra;
    insn.rc_reg = rc;
    insn.imad_signed = true;  // `mad.lo.s32` → w2 的 0x200 位（nvdisasm 显示 "IMAD"）
    std::string ignored;
    const int rb = reg_of(t[begin + 5].text, ignored);
    if (rb >= 0) {
        insn.op = Op::ImadMovReg;
        insn.src2_reg = rb;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "mad 的第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.op = Op::ImadImm;
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insns.push_back(insn);
    return true;
}

// `shf.l.wrap.b32 d, a, b, c;` / `shf.r.wrap.b32 …` → `SHF.L.W.U32.HI` / `SHF.R.W.U32`
// （2026-12-21，spike/shfwrap/）。四操作数：d、**a（第一个数据字 → w0.byte3）**、
// **b（第二个数据字 → w2 低字节）**、c（位移量 → w1）。
// ⚠️ 与 `shr.*`（SHF.R…HI）的布局**不同**：那边只有一个数据字（在 w2 低字节）、
//    w0.byte3 恒 RZ —— 别照抄。
// ── 位操作小件（2026-12-24，第 1 步批，spike/misc-batch/）──────────────────────
// `neg.s32 %d, %s` → `IADD3 Rd, RZ, -Rs, RZ`（w1 = 0x80000001 | Rs —— 负号就是 w1 bit31）
// `not.b32 %d, %s` → `LOP3.LUT Rd, RZ, Rs, RZ, 0x33, !PT`（0x33 = 按位非的 LUT）
// 两条都**不产新编码**：复用已有的 IADD3（negate 位）与 LOP3（lut 0x33）。
bool Emitter::emit_unary_logic(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                               std::string& why) {
    const std::string& head = t[begin].text;
    if (head != "neg.s32" && head != "not.b32") {
        why = "不支持的语句：" + head;
        return false;
    }
    if (end < begin + 4) {
        why = head + " 形态不认识";
        return false;
    }
    const int dst = reg_of(t[begin + 1].text, why, true);
    if (dst < 0) {
        return false;
    }
    const int src = reg_of(t[begin + 3].text, why);
    if (src < 0) {
        return false;
    }
    Insn insn;
    insn.dst = dst;
    insn.src_tail = sass::kRz;
    insn.src2_reg = src;
    if (head == "neg.s32") {
        insn.op = Op::Iadd3;
        insn.negate = true;  // 0 − Rs（w1 的 bit31）
    } else {
        insn.op = Op::Lop3;
        insn.lut = 0x33;
    }
    insns.push_back(insn);
    return true;
}

// `popc.b32` / `brev.b32` / `clz.b32`（2026-12-24，spike/misc-batch/）：
//   popc → `POPC Rd, Rs`；brev → `BREV Rd, Rs`；
//   clz  → `FLO.U32 Rd, Rs` + `IADD3 Rd, -Rd, 0x1f, RZ`（clz = 31 − flo，**不是一条指令**）。
bool Emitter::emit_bitop(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                         std::string& why) {
    const std::string& head = t[begin].text;
    if (head != "popc.b32" && head != "brev.b32" && head != "clz.b32") {
        why = "不支持的位操作：" + head;
        return false;
    }
    if (end < begin + 4) {
        why = head + " 形态不认识";
        return false;
    }
    const int dst = reg_of(t[begin + 1].text, why, true);
    if (dst < 0) {
        return false;
    }
    const int src = reg_of(t[begin + 3].text, why);
    if (src < 0) {
        return false;
    }
    Insn insn;
    insn.dst = dst;
    insn.src2_reg = src;
    insn.op = head == "popc.b32" ? Op::Popc : (head == "brev.b32" ? Op::Brev : Op::Flo);
    insns.push_back(insn);
    if (insn.op != Op::Flo) {
        return true;
    }
    Insn fix;  // clz 的第二条：`IADD3 Rd, -Rd, 0x1f, RZ`（第一源取负 = w2 的 bit8）
    fix.op = Op::Iadd3;
    fix.dst = dst;
    fix.src_tail = dst;
    fix.iadd3_neg_a = true;
    fix.imm = 0x1fu;
    fix.imm_is_const = false;
    insns.push_back(fix);
    return true;
}

bool Emitter::emit_shf(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why) {
    const std::string& head = t[begin].text;
    const bool left = head == "shf.l.wrap.b32";
    if ((!left && head != "shf.r.wrap.b32") || end < begin + 8) {
        why = "不支持的 shf 形态：" + head;
        return false;
    }
    Insn insn;
    insn.op = Op::ShfRImm;  // 位移量是立即数 / 寄存器 → ShfRImm / ShfRReg
    insn.shf_wrap = true;
    insn.shf_left = left;
    insn.src_unsigned = true;  // `.b32` → U32（spike 实测 w2 带 0x200）
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    // 两个方向**同一个约定**（实测定过，别照「.l 用 a、.r 用 b」的直觉猜）：SASS 的 Ra（w0.byte3）
    // 是**低**字、w2 低字节是**高**字，PTX 的 a 也恒是低字 ——
    //   shf.l: d = high32({b,a} << c) = (b<<c)|(a>>(32-c))
    //   shf.r: d = low32 ({b,a} >> c) = (a>>c)|(b<<(32-c))
    insn.src_tail = reg_of(t[begin + 3].text, why);  // a（低字）→ Ra
    if (insn.src_tail < 0) {
        return false;
    }
    insn.rc_reg = reg_of(t[begin + 5].text, why);  // b（高字）→ w2 低字节
    if (insn.rc_reg < 0) {
        return false;
    }
    std::string ignored;
    const int shift_reg = reg_of(t[begin + 7].text, ignored);
    if (shift_reg >= 0) {
        insn.op = Op::ShfRReg;
        insn.src2_reg = shift_reg;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 7].text, imm)) {
            why = "shf 的位移量既不是寄存器也不是立即数：" + t[begin + 7].text;
            return false;
        }
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insns.push_back(insn);
    return true;
}

// `abs.s32 d, a;` → `IABS Rd, Ra`（2026-12-21，spike/abs/）。
// 与 I2F 同形：dst = w0.byte2、**源在 w1**（src2_reg）、w0.byte3 恒 0、w2 恒 0。
// 只认 `.s32`（hacc 语料里只有它）；`abs.f32` 是另一套（没有 IABS 形态）→ 报错不猜。
bool Emitter::emit_abs(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why) {
    if (t[begin].text == "abs.f32") {
        // 浮点没有 IABS。ptxas 走 `FADD Rd, |Ra|, -RZ`（w2 的 0x200 = |Ra|、w1 bit31 = -RZ）；
        // ctxas 走**已有的 LOP3 立即数路**：清符号位
        //   `LOP3.LUT Rd, Ra, 0x7fffffff, RZ, 0xc0, !PT`（= `and.b32 d, a, 0x7fffffff`）
        // —— 那条路的编码早就有 golden 验过，不用新造修饰位。
        // 语义等价：fabs 就是清符号位（-0.0 → +0.0，NaN 的符号位也一并清掉）。
        if (end - begin != 4) {
            why = "abs 语句形态不认识";
            return false;
        }
        Insn insn;
        insn.op = Op::Lop3;
        insn.lut = 0xc0;  // AND
        insn.dst = reg_of(t[begin + 1].text, why, true);
        if (insn.dst < 0) {
            return false;
        }
        insn.src_tail = reg_of(t[begin + 3].text, why);
        if (insn.src_tail < 0) {
            return false;
        }
        insn.imm = 0x7fffffffu;
        insn.imm_is_const = false;
        insns.push_back(insn);
        return true;
    }
    if (t[begin].text != "abs.s32") {
        why = "不支持的 abs 形态：" + t[begin].text;
        return false;
    }
    if (end - begin != 4) {
        why = "abs 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::Iabs;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.src2_reg = reg_of(t[begin + 3].text, why);
    if (insn.src2_reg < 0) {
        return false;
    }
    insn.src_tail = 0;  // w0.byte3 恒 0（实测）
    insns.push_back(insn);
    return true;
}

// `mul.lo.s32 d, a, b;` → `IMAD Rd, Ra, Rb|imm, RZ`（2026-12-21，spike/mullo/）。
// 与 `mad.lo.s32` 是**同一条 IMAD**，只是第三源恒 RZ（w2 低字节 = 0xff）——
// 实测 ptxas：`IMAD R7, R5, 0x7, RZ` → 0x05077824 0x00000007 0x078e02ff（w2 带 0x200）。
// 只认 `.s32`（hacc 语料里只有它）；`.u32` 没实测 → 报错不猜。
bool Emitter::emit_mul_lo(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                          std::string& why) {
    if (t[begin].text != "mul.lo.s32") {
        why = "不支持的 mul 形态：" + t[begin].text;
        return false;
    }
    if (end < begin + 6) {
        why = "mul.lo 形态不认识";
        return false;
    }
    Insn insn;
    if (!arith_regs(t, begin, insn, why)) {  // dst = begin+1、Ra = begin+3
        return false;
    }
    insn.imad_signed = true;  // w2 的 0x200 位（nvdisasm 显示 "IMAD"）
    insn.rc_reg = sass::kRz;  // 第三源恒 RZ（→ w2 低字节 0xff）
    std::string ignored;
    const int rb = reg_of(t[begin + 5].text, ignored);
    if (rb >= 0) {
        insn.op = Op::ImadMovReg;
        insn.src2_reg = rb;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "mul.lo 的第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.op = Op::ImadImm;
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insns.push_back(insn);
    return true;
}

// `shr.s32/shr.u32 %r5, %r4, 2;`（位移量也可以是寄存器）→
//   `SHF.R.S32.HI Rd, RZ, 0x2, Rc` / `SHF.R.U32.HI …`（2026-12-20，spike/shr/）。
// 字段与 SHF.L **不同**：dst = w0.byte2、byte3 恒 RZ（`.HI`）、**被移位的源在 w2 低字节**
// （→ rc_reg）、位移量在 w1（立即数或寄存器，opcode 的 bit11/bit9 按源类型清）。
// ⚠️ 64 位（`shr.u64`）明确报错 —— 只发 32 位会把高半丢掉（静默错值）。
bool Emitter::emit_shr(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why) {
    const std::string& head = t[begin].text;
    if (has_64bit_type(head)) {  // `shr.u64` → emit_arith_64 的表里那条
        return emit_arith_64(t, begin, end, why);
    }
    if (head != "shr.s32" && head != "shr.u32") {
        why = "不支持的 shr 形态：" + head;
        return false;
    }
    if (end < begin + 6) {
        why = "shr 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::ShfRImm;  // 位移量是立即数 / 寄存器 → 两个实测 opcode
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.rc_reg = reg_of(t[begin + 3].text, why);  // 被移位的源（w2 低字节）
    if (insn.rc_reg < 0) {
        return false;
    }
    insn.src_tail = sass::kRz;  // w0.byte3 恒 RZ（`.HI` 形态）
    std::string ignored;
    const int shift_reg = reg_of(t[begin + 5].text, ignored);
    if (shift_reg >= 0) {
        insn.op = Op::ShfRReg;
        insn.src2_reg = shift_reg;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "shr 的位移量既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insn.src_unsigned = head == "shr.u32";
    insns.push_back(insn);
    return true;
}

// `max.s32 %r4, %r3, 0;` / `min.u32 %r5, %r4, %r3;` → `IMNMX[.U32] Rd, Ra, Rb, !PT|PT`
// （2026-12-20，spike/imnmx/）。字段与 IADD3 **同一套**：dst = w0.byte2、Ra = w0.byte3、
// Rb = w1（立即数 / 寄存器，opcode 的 bit9 / bit11 按源类型清）；
// w2 = 0x03800000 | (max ? 0x04000000 : 0) | (有符号 ? 0x200 : 0)。
// 只认 s32 / u32 四种（hacc 就产这四种）；`max.f32` 等明确报错。
bool Emitter::emit_imnmx(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                         std::string& why) {
    const std::string& head = t[begin].text;
    if (head != "max.s32" && head != "max.u32" && head != "min.s32" && head != "min.u32") {
        why = "不支持的 max/min 形态：" + head;
        return false;
    }
    if (end < begin + 6) {
        why = "max/min 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::Imnmx;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.src_tail = reg_of(t[begin + 3].text, why);
    if (insn.src_tail < 0) {
        return false;
    }
    insn.imnmx_max = head.rfind("max.", 0) == 0;
    insn.src_unsigned = head.find(".u32") != std::string::npos;
    std::string ignored;
    const int rb = reg_of(t[begin + 5].text, ignored);
    if (rb >= 0) {
        insn.src2_reg = rb;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "max/min 的第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insns.push_back(insn);
    return true;
}

}  // namespace ctxas::codegen::lower_detail
