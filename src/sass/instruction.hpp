// SASS 指令描述（M-a 的第一批：mov/add/and/or/xor/shl/exit 与它们的常量形态）。
//
// 只描述**编码需要的字段**，不描述语义、不做指令选择 —— 那是后续步骤。
// 字段布局的来源：`spike/sass-s2/README.md`（差分定位）+ `tests/golden/sass/`（实测字节）。
#pragma once

#include <cstdint>
#include <string>

namespace ctxas::sass {

// RZ 在编码里就是 255。这不是"约定的 255"，而是实测出来的：`RZ` 一律编成 0xff。
inline constexpr int kRz = 255;

// 控制字（每条指令的第 4 个 32-bit word）。
//
// 取 `NOP`/`BRA` 的原值，而不是 ptxas 为每条指令算的那串值。
// 依据：`spike/word3/README.md` —— 三个 kernel（含 104 条真分支）× 六分组实测，
// 填这个值全部跑对；填 0 会 hang（单条 `EXIT` 改成 0 就整 kernel 挂）。
// 因此 M-a 不需要实现调度计算，但**必须**用这个非零值。
inline constexpr std::uint32_t kControlWord = 0x000fc000;

// opcode 的取值直接来自实测（word0 的 bit 0..15）。
// 注意 `ImadMovConst` 与 `ImadMovImm` 只差 bit 9：这是"源是常量 bank 还是立即数"的标记。
enum class Op : std::uint16_t {
    ImadMovImm = 0x7424,    // IMAD.MOV.U32 Rd, RZ, RZ, <imm>
    ImadMovConst = 0x7624,  // IMAD.MOV.U32 Rd, RZ, RZ, c[0][off]
    MovConst = 0x7a02,      // MOV Rd, c[0][off]
    Iadd3 = 0x7a10,         // IADD3 Rd, Rs, c[0][off], RZ
    Lop3 = 0x7a12,          // LOP3.LUT Rd, Rs, c[0][off], RZ, <lut>, !PT
    ShfL = 0x7a19,          // SHF.L.U32 Rd, Rs, c[0][off], RZ
    Exit = 0x794d,          // EXIT
};

// 一条指令的编码输入。字段按"编码上的作用"命名，不按 SASS 语法的操作数顺序 ——
// 后者随 format 变（`STG` 的源寄存器在 word1，而这批指令的在 word0），照着抄容易错。
struct Insn {
    Op op = Op::Exit;
    int dst = 0;            // 目标寄存器 R0..R255
    int src_tail = kRz;     // word0 的 byte3：这批指令里是第二个源寄存器
    std::uint32_t imm = 0;  // 立即数原值，或常量 bank 的字节偏移（看 imm_is_const）
    bool imm_is_const = false;
    std::uint8_t lut = 0;  // 仅 Lop3：三输入真值表（AND=0xc0 / OR=0xfc / XOR=0x3c）
    bool negate = false;   // 仅 Iadd3：第三源取反（= 减法，不单独占 opcode）
};

// 供诊断/单测用的可读形式，例如 `IADD3 R5, R5, c[0x0][0x16c], RZ`。
std::string to_string(const Insn& insn);

}  // namespace ctxas::sass
