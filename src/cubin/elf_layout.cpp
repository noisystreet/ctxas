// 从 writer.cpp 抽出：纯 ELF64 字节布局与头写入。
// 与「cubin 该有哪些段」无关，见 elf_layout.hpp 顶部说明。

#include "cubin/elf_layout.hpp"

namespace ctxas::cubin::detail {

std::uint64_t align_up(std::uint64_t v, std::uint64_t a) {
    if (a <= 1) {
        return v;
    }
    return (v + a - 1) / a * a;
}

void put_u8(std::vector<std::uint8_t>& out, std::uint8_t v) {
    out.push_back(v);
}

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

void pad_to(std::vector<std::uint8_t>& out, std::size_t size) {
    if (out.size() < size) {
        out.resize(size, 0);
    }
}

// 段名表：`.shstrtab` 的内容 + 每个段名在表里的偏移。
// 表以 `\0` 开头（偏移 0 是空名，SHT_NULL 段用）。
std::vector<std::uint8_t> build_shstrtab(const std::vector<OutSection>& secs,
                                         std::vector<std::uint32_t>& name_off) {
    std::vector<std::uint8_t> tab{0};
    name_off.assign(secs.size(), 0);
    for (std::size_t i = 0; i < secs.size(); ++i) {
        name_off[i] = static_cast<std::uint32_t>(tab.size());
        tab.insert(tab.end(), secs[i].name.begin(), secs[i].name.end());
        tab.push_back(0);
    }
    return tab;
}

// 名字 → 段索引（`.shstrtab` 自己也在里面，供可能的 link 使用）。
std::optional<std::unordered_map<std::string, std::uint16_t>> name_index(
    const std::vector<OutSection>& secs) {
    std::unordered_map<std::string, std::uint16_t> map;
    for (std::size_t i = 0; i < secs.size(); ++i) {
        // 索引 0 恒为 SHT_NULL，真实段从 1 开始。
        const auto idx = static_cast<std::uint16_t>(i + 1);
        if (!map.emplace(secs[i].name, idx).second) {
            return std::nullopt;  // 重名
        }
    }
    return map;
}

// 每个段的文件内偏移：按 align 顺排，起点是 ELF 头之后。
std::vector<std::uint64_t> layout_offsets(const std::vector<OutSection>& secs) {
    std::vector<std::uint64_t> off(secs.size(), 0);
    std::uint64_t cur = kEhdrSize;
    for (std::size_t i = 0; i < secs.size(); ++i) {
        cur = align_up(cur, std::max<std::uint64_t>(secs[i].align, 1));
        off[i] = cur;
        // NOBITS（`nobits_size != 0`）在文件里不占字节 —— 只给 sh_offset，不推游标。
        cur = align_up(cur + (secs[i].nobits_size != 0 ? 0 : secs[i].data.size()), 1);
    }
    return off;
}

void write_ehdr(std::vector<std::uint8_t>& out, const Header& h, std::uint64_t shoff,
                std::uint16_t shnum, std::uint16_t shstrndx, std::uint64_t phoff,
                std::uint16_t phnum) {
    out.reserve(kEhdrSize);
    put_u8(out, 0x7F);
    put_u8(out, 'E');
    put_u8(out, 'L');
    put_u8(out, 'F');
    put_u8(out, kElfClass64);
    put_u8(out, kElfDataLsb);
    put_u8(out, kElfVersion);
    // OSABI 必须是 0x41（ELFOSABI_CUDA）、ABIVERSION 是 8 —— 这是 ptxas 产物的实测值，
    // 写成 0 会被 driver 当成「非 CUDA 的 ELF」拒掉。
    put_u8(out, kElfOsabiCuda);
    put_u8(out, kElfAbiVersion);
    for (int i = 0; i < 7; ++i) {
        put_u8(out, 0);  // padding
    }
    put_u16(out, kEtExec);
    put_u16(out, h.e_machine);
    put_u32(out, kElfVersion);
    put_u64(out, 0);  // e_entry
    put_u64(out, phoff);
    put_u64(out, shoff);
    put_u32(out, h.e_flags);
    put_u16(out, static_cast<std::uint16_t>(kEhdrSize));
    put_u16(out, phnum == 0 ? 0 : static_cast<std::uint16_t>(56));  // e_phentsize
    put_u16(out, phnum);
    put_u16(out, static_cast<std::uint16_t>(kShdrSize));
    put_u16(out, shnum);
    put_u16(out, shstrndx);
}

// 一个段表项。`null` 表示 SHT_NULL（索引 0 那个）。
void write_shdr(std::vector<std::uint8_t>& out, std::uint32_t name_off, std::uint32_t type,
                std::uint64_t flags, std::uint64_t off, std::uint64_t size, std::uint32_t link,
                std::uint32_t info, std::uint64_t align, std::uint64_t entsize) {
    put_u32(out, name_off);
    put_u32(out, type);
    put_u64(out, flags);
    put_u64(out, 0);  // sh_addr：cubin 不用虚拟地址
    put_u64(out, off);
    put_u64(out, size);
    put_u32(out, link);
    put_u32(out, info);
    put_u64(out, align);
    put_u64(out, entsize);
}

// 把 `link_name` / `info_name` 解析成段索引（+1 因为前面插了 `.shstrtab`）。
// 任何一处指不到就返回 nullopt —— 宁可整体失败，也不要写出半对的段表。
std::optional<Refs> resolve_refs(const std::vector<OutSection>& secs,
                                 const std::unordered_map<std::string, std::uint16_t>& index) {
    Refs out;
    out.links.assign(secs.size(), 0);
    out.infos.assign(secs.size(), 0);
    for (std::size_t i = 0; i < secs.size(); ++i) {
        out.infos[i] = secs[i].info;
        if (!secs[i].link_name.empty()) {
            const auto it = index.find(secs[i].link_name);
            if (it == index.end()) {
                return std::nullopt;
            }
            out.links[i] = static_cast<std::uint16_t>(it->second + 1);
        }
        // sh_info 里也有段索引引用（`.nv.info.*` / `.nv.constant0.*` 指向 `.text`）。
        // 写字面值而段被重排，driver 会读到不存在的索引 —— 实测是浮点异常直接崩。
        if (!secs[i].info_name.empty()) {
            const auto it = index.find(secs[i].info_name);
            if (it == index.end()) {
                return std::nullopt;
            }
            out.infos[i] = static_cast<std::uint32_t>(it->second + 1);
        }
    }
    return out;
}

// 一个 Elf64_Phdr（56 字节）。
void write_phdr(std::vector<std::uint8_t>& out, std::uint32_t type, std::uint32_t flags,
                std::uint64_t off, std::uint64_t size, std::uint64_t align) {
    put_u32(out, type);
    put_u32(out, flags);
    put_u64(out, off);   // p_offset
    put_u64(out, 0);     // p_vaddr：cubin 不用虚拟地址
    put_u64(out, 0);     // p_paddr
    put_u64(out, size);  // p_filesz
    put_u64(out, size);  // p_memsz
    put_u64(out, align);
}

// 生成 program header 表。
//
// ptxas 的成品里固定 3 个（实测 sm_89 / CUDA 13.4）：
//   [0] PT_PHDR  覆盖这张表自己
//   [1] PT_LOAD  覆盖「常量区 + 代码」（从第一个可加载段到段表起点）
//   [2] PT_LOAD  也覆盖这张表
// ELF 头的 `e_phnum` 若是 0，driver 会直接崩 —— 这是 `cmp` 只剩 7 字节时暴露出来的。
std::vector<std::uint8_t> emit_phdrs(const std::vector<OutSection>& all,
                                     const std::vector<std::uint64_t>& offs, std::uint64_t shoff,
                                     std::uint64_t phoff) {
    constexpr std::uint32_t kPtLoad = 1;
    constexpr std::uint32_t kPtPhdr = 6;
    constexpr std::uint32_t kFlagsRx = 5;  // R|X
    constexpr std::uint64_t kPhdrSize = 56;
    constexpr std::uint16_t kPhnum = 3;

    // 「可加载」= `.nv.constant0.*` 与 `.text.*`：driver 只把这两类搬进设备。
    std::uint64_t first = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
        const bool loadable =
            all[i].name.rfind(".nv.constant0.", 0) == 0 || all[i].name.rfind(".text.", 0) == 0;
        if (loadable && (first == 0 || offs[i] < first)) {
            first = offs[i];
        }
    }
    const std::uint64_t table_size = kPhdrSize * kPhnum;

    std::vector<std::uint8_t> out;
    out.reserve(static_cast<std::size_t>(table_size));
    write_phdr(out, kPtPhdr, kFlagsRx, phoff, table_size, 8);
    write_phdr(out, kPtLoad, kFlagsRx, first, shoff - first, 8);
    write_phdr(out, kPtLoad, kFlagsRx, phoff, table_size, 8);
    return out;
}

// 用 `build_symtab()` 重新生成 `.symtab` / `.strtab`。
//
// 段索引就是 `all` 里的位置 +1（`all[0]` 是 `.shstrtab`，索引 1）。
// 每个 `.text.<k>` 额外产一个 `GLOBAL|FUNC` 符号 `<k>`——driver 靠这个名字找 kernel。

}  // namespace ctxas::cubin::detail
