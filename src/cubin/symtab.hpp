// `.symtab` / `.strtab` 的生成（M-c：内容也自产）。
//
// 格式来自 ELF64：`Elf64_Sym` 是定长 24 字节
//   st_name(4) st_info(1) st_other(1) st_shndx(2) st_value(8) st_size(8)
// 其中 `st_info = (bind << 4) | type`。
//
// **`.symtab` 有一条硬性顺序要求**：所有 `STB_LOCAL` 符号必须排在 `STB_GLOBAL` 之前，
// 并且段头的 `sh_info` 要写「第一个 GLOBAL 符号的下标」。程序里靠 `sort_locals_first()`
// 保证这一点 —— 顺序错了 driver 找不到 kernel。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ctxas::cubin {

// 符号绑定（st_info 的高 4 位）。
enum class Bind : std::uint8_t {
    Local = 0,
    Global = 1,
};

// 符号类型（st_info 的低 4 位）。
enum class SymType : std::uint8_t {
    NoType = 0,
    Object = 1,
    Func = 2,
    Section = 3,
};

struct Symbol {
    std::string name;  // 空 = null 符号（必占下标 0）
    Bind bind = Bind::Local;
    SymType type = SymType::NoType;
    std::uint8_t other = 0;
    std::uint16_t shndx = 0;  // 所属段索引；0 = SHN_UNDEF
    std::uint64_t value = 0;
    std::uint64_t size = 0;
};

struct SymtabBlob {
    std::vector<std::uint8_t> symtab;
    std::vector<std::uint8_t> strtab;
    // 段头的 `sh_info`：第一个 GLOBAL 符号的下标（全 LOCAL 时等于符号数）。
    std::uint32_t first_global = 1;
};

// 生成 `.symtab` + `.strtab`。
//
// 会自动在最前面插 null 符号（ELF 要求下标 0 全零），并把所有 LOCAL 排到 GLOBAL 前面。
// 返回的 `first_global` 就是 `sh_info` 该写什么。
SymtabBlob build_symtab(std::vector<Symbol> symbols);

}  // namespace ctxas::cubin
