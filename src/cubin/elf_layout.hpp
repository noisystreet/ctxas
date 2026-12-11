// cubin writer 的内部工具：ELF64 字节级布局与头写入。
//
// **不是公开 API** —— 这个头在 `src/` 下（PRIVATE），只有 writer.cpp 用。
//
// 抽出来的理由：`writer.cpp` 里混了两类东西，变更频率不同：
//   * ELF 编码（段怎么对齐、头怎么写）—— 格式定死，几乎不动；
//   * 段集合与重建（`.nv.info` / note / symtab）—— 还在解，经常改。
// 分开之后，动后者不用在 500 行里翻前者。
//
// 签名是**照 writer.cpp 的实际定义抄的**，不是凭印象写的。
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "ctxas/cubin/writer.hpp"

namespace ctxas::cubin::detail {

// ELF64 的固定值。ptxas 实测，不是从规范抄的（`ELFOSABI_CUDA` 在规范里没写死）。
inline constexpr std::size_t kEhdrSize = 64;  // ELF64 头
inline constexpr std::size_t kShdrSize = 64;  // ELF64 段表项
inline constexpr std::size_t kMaxSections = 0xFFFF;
inline constexpr std::uint8_t kElfClass64 = 2;
inline constexpr std::uint8_t kElfDataLsb = 1;
inline constexpr std::uint8_t kElfVersion = 1;
inline constexpr std::uint16_t kEtExec = 2;
inline constexpr std::uint8_t kElfOsabiCuda = 0x41;  // ELFOSABI_CUDA
inline constexpr std::uint8_t kElfAbiVersion = 8;    // ptxas 实测值

// ---- 小端写入 ------------------------------------------------------------

std::uint64_t align_up(std::uint64_t v, std::uint64_t a);
void put_u8(std::vector<std::uint8_t>& out, std::uint8_t v);
void put_u16(std::vector<std::uint8_t>& out, std::uint16_t v);
void put_u32(std::vector<std::uint8_t>& out, std::uint32_t v);
void put_u64(std::vector<std::uint8_t>& out, std::uint64_t v);
void pad_to(std::vector<std::uint8_t>& out, std::size_t size);

// ---- 布局 ----------------------------------------------------------------

// 段名字符串表（含开头那个 '\0'）；同时填出每段的 name 字段偏移。
std::vector<std::uint8_t> build_shstrtab(const std::vector<OutSection>& secs,
                                         std::vector<std::uint32_t>& name_off);
// 段名 -> 段表索引。重名返回 nullopt。
std::optional<std::unordered_map<std::string, std::uint16_t>> name_index(
    const std::vector<OutSection>& secs);
// 每段在文件里的起始偏移（按 align 对齐）。
std::vector<std::uint64_t> layout_offsets(const std::vector<OutSection>& secs);

// ---- 头与程序头 ----------------------------------------------------------

void write_ehdr(std::vector<std::uint8_t>& out, const Header& h, std::uint64_t shoff,
                std::uint16_t shnum, std::uint16_t shstrndx, std::uint64_t phoff,
                std::uint16_t phnum);
void write_shdr(std::vector<std::uint8_t>& out, std::uint32_t name_off, std::uint32_t type,
                std::uint64_t flags, std::uint64_t off, std::uint64_t size, std::uint32_t link,
                std::uint32_t info, std::uint64_t align, std::uint64_t entsize);

// `sh_link` / `sh_info` 从「段索引」解析成「段名在 shstrtab 里的偏移」。
// **注意存的是 uint32_t 偏移，不是名字** —— 最终写进段头的就是它。
struct Refs {
    std::vector<std::uint16_t> links;
    std::vector<std::uint32_t> infos;
};
std::optional<Refs> resolve_refs(const std::vector<OutSection>& secs,
                                 const std::unordered_map<std::string, std::uint16_t>& index);

void write_phdr(std::vector<std::uint8_t>& out, std::uint32_t type, std::uint32_t flags,
                std::uint64_t off, std::uint64_t size, std::uint64_t align);
std::vector<std::uint8_t> emit_phdrs(const std::vector<OutSection>& all,
                                     const std::vector<std::uint64_t>& offs, std::uint64_t shoff,
                                     std::uint64_t phoff);

}  // namespace ctxas::cubin::detail
