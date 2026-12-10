// SASS 编码实现。
//
// 四个 32-bit word 的分工（sm_89，来自 `spike/sass-s2/`）：
//   word0: bit 0..15 = opcode、16..23 = 目标寄存器、24..31 = 第二个源寄存器
//   word1: 立即数原值，或常量 bank 偏移（<<6）
//   word2: 各 op 自己的修饰域（LOP3 的 LUT 在 bit 72..79 即 word2 的 byte1）
//   word3: 控制字（统一填 kControlWord，不做调度）
#include "sass/encode.hpp"

#include <cstdio>

#include "sass/instruction.hpp"

namespace ctxas::sass {
namespace {

// 常量 bank 偏移在 word1 里是「字节偏移 << 6」（实测 0x28 → 0x0a00），
// 等价说法：低 6 位隐含为 0。
constexpr std::uint32_t kConstShift = 6;
constexpr std::uint32_t kConstOffsetMax = 1u << 26;  // 26 位可表示
constexpr std::uint32_t kNegateBit = 0x80000000u;    // word1 的 bit31（整条指令的 bit 63）

bool valid_reg(int reg) {
    return reg >= 0 && reg <= 255;
}

// 参数校验。拆出来是为了让 `encode` 本体只做「拼字」，CCN 压在门槛内。
EncodeError validate(const Insn& insn) {
    const bool uses_regs = insn.op != Op::Exit;
    if (uses_regs && (!valid_reg(insn.dst) || !valid_reg(insn.src_tail))) {
        return EncodeError::BadRegister;
    }
    if (!insn.imm_is_const) {
        return EncodeError::None;
    }
    // 偏移必须 4 字节对齐：编码里低 6 位被丢掉，不对齐的值会被静默截断成别的地址。
    if ((insn.imm & 0x3u) != 0 || insn.imm >= kConstOffsetMax) {
        return EncodeError::BadConstOffset;
    }
    return EncodeError::None;
}

std::uint32_t word0_for(const Insn& insn) {
    const std::uint32_t opcode = static_cast<std::uint32_t>(insn.op);
    if (insn.op == Op::Exit) {
        return opcode;
    }
    return opcode | (static_cast<std::uint32_t>(insn.dst) << 16) |
           (static_cast<std::uint32_t>(insn.src_tail) << 24);
}

std::uint32_t word1_for(const Insn& insn) {
    if (insn.op == Op::Exit) {
        return 0;
    }
    std::uint32_t word = insn.imm_is_const ? (insn.imm << kConstShift) : insn.imm;
    // `sub` 不换 opcode，而是把第三源取反（实测 bit 63）。
    if (insn.op == Op::Iadd3 && insn.negate) {
        word |= kNegateBit;
    }
    return word;
}

// word2 的固定修饰字（LUT 之外的部分），逐 op 实测所得：
//   IMAD.MOV 与 LOP3 共用 0x078e00ff 的骨架（LOP3 把 LUT 填进 byte1）
//   MOV 只要 0x00000f00；SHF 是 0x000006ff；EXIT 是 0x03800000
std::uint32_t word2_for(const Insn& insn) {
    switch (insn.op) {
        case Op::ImadMovImm:
        case Op::ImadMovConst:
            return 0x078e00ffu;
        case Op::MovConst:
            return 0x00000f00u;
        case Op::Iadd3:
            return 0x07ffe0ffu;
        case Op::Lop3:
            return 0x078e00ffu | (static_cast<std::uint32_t>(insn.lut) << 8);
        case Op::ShfL:
            return 0x000006ffu;
        case Op::Exit:
            return 0x03800000u;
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
    char buf[32];
    if (insn.imm_is_const) {
        std::snprintf(buf, sizeof(buf), "c[0x0][0x%x]", insn.imm);
    } else {
        std::snprintf(buf, sizeof(buf), "0x%x", insn.imm);
    }
    return buf;
}

std::string lut_of(std::uint8_t lut) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "0x%02x", lut);
    return buf;
}

}  // namespace

EncodeResult encode(const Insn& insn) {
    EncodeResult result;
    result.error = validate(insn);
    if (!result.ok()) {
        return result;
    }

    const std::uint32_t words[4] = {word0_for(insn), word1_for(insn), word2_for(insn),
                                    kControlWord};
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
    }
    return "unknown";
}

std::string to_string(const Insn& insn) {
    switch (insn.op) {
        case Op::ImadMovImm:
        case Op::ImadMovConst:
            return "IMAD.MOV.U32 " + reg_name(insn.dst) + ", RZ, RZ, " + src_of(insn);
        case Op::MovConst:
            return "MOV " + reg_name(insn.dst) + ", " + src_of(insn);
        case Op::Iadd3:
            return "IADD3 " + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " +
                   (insn.negate ? "-" : "") + src_of(insn) + ", RZ";
        case Op::Lop3:
            return "LOP3.LUT " + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " +
                   src_of(insn) + ", RZ, " + lut_of(insn.lut) + ", !PT";
        case Op::ShfL:
            return "SHF.L.U32 " + reg_name(insn.dst) + ", " + reg_name(insn.src_tail) + ", " +
                   src_of(insn) + ", RZ";
        case Op::Exit:
            return "EXIT";
    }
    return "<unknown>";
}

}  // namespace ctxas::sass
