// `.note.nv.*` 段的生成（M-c：内容自产）。
//
// ELF note 的布局（注意 name/desc 后面都要按 4 字节补齐）：
//   namesz(4) descsz(4) type(4)  name[namesz 补齐到 4]  desc[descsz 补齐到 4]
//
// 两个 note 的实测结构（sm_89 / CUDA 13.4，见 `spike/m-c-minimal/README.md`）：
//
//   .note.nv.cuinfo    type=0x3e8  desc = `02 00 <sm:u16> 86:u32`
//                      sm 版本随 arch 变：0x50(80) / 0x56(86) / 0x59(89) / 0x5a(90)
//
//   .note.nv.tkinfo    type=0x7d0  desc = 6 个 u32 + 一串字符串
//                      其中含 `"-arch sm_89 -m 64 "` —— 换 arch 必须一起改
//
// tkinfo 的 desc 里还有版本串，含义未完全解出，所以**沿用模板、只改两件事**：
//   1. arch 数字（`-arch sm_XY`，同位同长替换）；
//   2. 工具名 `ptxas\0` -> `ctxas\0`（同长替换，AGENTS 硬约束 3「如实署名」）。
// 这条路线能保证换 arch 时元数据自洽，又不至于瞎猜那些未知字段。
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ctxas::cubin {

// 从 note 段里解出来的内容。
struct ParsedNote {
    std::uint32_t type = 0;
    std::vector<std::uint8_t> desc;
};

// 解析一个 note 段。布局不符（namesz/descsz 越界）返回 nullopt。
std::optional<ParsedNote> parse_note(std::span<const std::uint8_t> blob);

// ELF note 里的 name 字段，两个段都是它。
inline constexpr char kNoteName[] = "NVIDIA Corp";

// 组一个 note 段：`namesz/descsz/type` + name + desc，各自按 4 字节补齐。
std::vector<std::uint8_t> build_note(std::uint32_t type, const std::vector<std::uint8_t>& desc);

// `.note.nv.cuinfo`：`02 00 <sm> 00 86 00 00 00`。`sm` 是 89 这种两位数。
std::vector<std::uint8_t> build_cuinfo(std::uint16_t sm);

// `.note.nv.tkinfo`：把模板 desc 里的 arch 数字改成 `sm`，并把工具名署成 `ctxas`。
//
// 模板里必须有 `-arch sm_XY` 这一段；找不到就返回 nullopt —— 不猜、不生成半对的元数据。
// 工具名是**同长替换**（`ptxas\0` -> `ctxas\0`）：找不到就原样保留，不报错 ——
// 模板未必来自 ptxas（可能来自本工具的上一次产出），签名缺失不该让重建失败。
std::optional<std::vector<std::uint8_t>> build_tkinfo(const std::vector<std::uint8_t>& tmpl_desc,
                                                      std::uint16_t sm);

// `.nv.rel.action`：16 字节，**只有首字节 0x73 有意义**。
//
// 实测（sm_89 / CUDA 13.4）：
//   * 整段内容清零 -> load + launch + sync 照常通过
//   * 只把首字节 0x73 改成 0x74 -> CUresult=200
// 跨 sm_80/86/89 三个 arch 完全相同；sm_90 干脆没有这个段（新 ABI 不需要）。
std::vector<std::uint8_t> build_rel_action();

}  // namespace ctxas::cubin
