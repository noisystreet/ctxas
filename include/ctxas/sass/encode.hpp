// SASS 编码：Insn → 16 字节（小端 4 个 32-bit word）。
//
// **不做调度**：控制字统一填 `kControlWord`（依据见 `spike/word3/`）。
// 因此本模块产出的字节与 ptxas 的字节**前 12 字节相同、word3 不同** ——
// golden 断言就是按这个口径写的（见 tests/unit/test_sass_encode.cpp）。
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "ctxas/sass/instruction.hpp"

namespace ctxas::sass {

// 一条 SASS 指令恒为 16 字节（`spike/sass-s2/` 实测：全部变体的 .text 都是 16 的倍数）。
inline constexpr std::size_t kInsnSize = 16;

// 编码失败的原因。先只区分「不该发生」与「参数越界」，后续按需扩展。
enum class EncodeError {
    None,
    BadRegister,     // 寄存器号不在 0..255
    BadConstOffset,  // 常量 bank 偏移不是 4 字节对齐，或超出 26 位
    BadMemOffset,    // 访存偏移超出 24 位（word1 的 bit 8..31）
};

struct EncodeResult {
    std::array<std::uint8_t, kInsnSize> bytes{};
    EncodeError error = EncodeError::None;

    [[nodiscard]] bool ok() const { return error == EncodeError::None; }
};

EncodeResult encode(const Insn& insn);

// **等待模型**：按相邻指令的「谓词写 → 读」把前一条的 stall 抬到 3 拍。
// 必须在 `encode` **之前**对整份指令表调用一次 —— `encode` 是逐条的、看不到邻居，
// 而 `lower` 产的是**文本**（stall 不进文本），所以调用点在 `emit-text`（产出字节那一侧）。
void apply_wait_model(std::vector<Insn>& insns);

// 便于把 `EncodeError` 写进断言消息。
const char* to_string(EncodeError error);

}  // namespace ctxas::sass
