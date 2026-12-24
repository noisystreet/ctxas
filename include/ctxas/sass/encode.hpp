// SASS 编码：Insn → 16 字节（小端 4 个 32-bit word）。
//
// **不做调度**：控制字的**默认**值是 `kControlWord`（stall 0 = 等到一切都就绪，
// 依据见 `spike/word3/`）。只有两个模型会改它 —— `apply_wait_model`（相邻的谓词
// 写→读抬 stall）与 `apply_scoreboards`（访存读挂写屏障、消费者等 wait 掩码），
// 见 `spike/wait-model/`。两者都必须在 `encode` 之前对整份指令表调用。
// golden 断言按「word3 默认值 / 首 12 字节」的口径写（tests/unit/test_sass_encode.cpp）。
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
    // **没量过的字段组合**（例：`IADD3` 的「第一源取负」＋进位形态）——
    // 分开两个都给过实测字节，**合起来**没有；宁可编不过，也不静默丢一位
    // （见 spike/misc-batch/ §2：`-Ra` 在 w2 的 bit8，而 `.X` 的骨架里那个位没见过）。
    BadOperandCombo,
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

// **scoreboard（屏障）模型**：变长延迟的读（LDG / LD.E / LDS / LDL）在 `wbar` 上挂号并
// 把它写的寄存器记下来；读到这些寄存器的指令在 `wait_mask` 里等那一位。
// 同样必须在 `encode` 之前对整份指令表调用一次（和 `apply_wait_model` 一起）。
void apply_scoreboards(std::vector<Insn>& insns);

// 便于把 `EncodeError` 写进断言消息。
const char* to_string(EncodeError error);

}  // namespace ctxas::sass
