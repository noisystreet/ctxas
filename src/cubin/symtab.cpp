#include "ctxas/cubin/symtab.hpp"

#include <algorithm>

namespace ctxas::cubin {
namespace {

constexpr std::size_t kSymSize = 24;

void put_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v));
    out.push_back(static_cast<std::uint8_t>(v >> 8));
}

void put_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

void put_u64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

// 名字表里已有这个名字就返回旧偏移，否则追加。偏移 0 留给空串。
std::uint32_t intern(std::vector<std::uint8_t>& tab, const std::string& name) {
    if (name.empty()) {
        return 0;
    }
    for (std::size_t at = 1; at < tab.size();) {
        std::size_t term = at;
        while (term < tab.size() && tab[term] != 0) {
            ++term;
        }
        if (term < tab.size() && name.size() == term - at &&
            std::equal(name.begin(), name.end(), tab.begin() + static_cast<std::ptrdiff_t>(at))) {
            return static_cast<std::uint32_t>(at);
        }
        at = term + 1;
    }
    const auto off = static_cast<std::uint32_t>(tab.size());
    tab.insert(tab.end(), name.begin(), name.end());
    tab.push_back(0);
    return off;
}

}  // namespace

SymtabBlob build_symtab(std::vector<Symbol> symbols) {
    // 稳定排序：LOCAL 必须全部排在 GLOBAL 前面（ELF 硬要求，`sh_info` 依赖它）。
    std::stable_sort(symbols.begin(), symbols.end(), [](const Symbol& a, const Symbol& b) {
        return static_cast<std::uint8_t>(a.bind) < static_cast<std::uint8_t>(b.bind);
    });

    SymtabBlob out;
    out.strtab.push_back(0);  // 偏移 0 = 空串
    // 下标 0：null 符号（全零）。ELF 要求存在。
    for (std::size_t i = 0; i < kSymSize; ++i) {
        out.symtab.push_back(0);
    }

    std::uint32_t idx = 1;  // 下一个符号的下标（null 已占 0）
    out.first_global = static_cast<std::uint32_t>(symbols.size()) + 1;
    for (const auto& s : symbols) {
        if (s.bind == Bind::Global) {
            out.first_global = idx;
            break;
        }
        ++idx;
    }

    for (const auto& s : symbols) {
        put_u32(out.symtab, intern(out.strtab, s.name));
        const auto info = static_cast<std::uint8_t>((static_cast<std::uint8_t>(s.bind) << 4) |
                                                    static_cast<std::uint8_t>(s.type));
        out.symtab.push_back(info);
        out.symtab.push_back(s.other);
        put_u16(out.symtab, s.shndx);
        put_u64(out.symtab, s.value);
        put_u64(out.symtab, s.size);
    }
    return out;
}

}  // namespace ctxas::cubin
