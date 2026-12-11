#include "ctxas/cubin/cubin_file.hpp"

#include <cstring>

namespace ctxas::cubin {
namespace {

constexpr std::uint8_t kFmtFixed4 = 0x04;         // 条目格式：size=4 的那一档
constexpr std::uint8_t kAttrParamCbank = 0x0a;    // EIATTR_PARAM_CBANK
constexpr std::uint16_t kEntryDataSize = 0x0008;  // 该条目的数据长度
constexpr std::uint32_t kParamOffset = 0x160;     // c[0x0][0x160]，三个样本一致
constexpr std::uint32_t kMaxParamSize = 4096;
// 参数总大小在 `.nv.info` 里存了**两份**：`0x0a`（EIATTR_PARAM_CBANK 的高 16 位）
// 和 `0x19`（一个 2 字节内联值，格式 `03 19 <u16>`）。两份必须一致 ——
// 只改一份会让驱动看到自相矛盾的元数据。0x19 是靠「1/3/4 个参数 → 8/16/24」三次对照确认的。
constexpr std::uint8_t kAttrParamSizeShadow = 0x19;
constexpr std::uint8_t kFmtInline2 = 0x03;  // 合理性上限（防止把垃圾当 size）
constexpr std::size_t kEntryHeaderSize = 4;
constexpr std::size_t kEntryTotalSize = kEntryHeaderSize + kEntryDataSize;

// ELF64 头部与段头部的固定偏移。
constexpr std::size_t kElfShoff = 0x28;
constexpr std::size_t kElfShentsize = 0x3A;
constexpr std::size_t kElfShnum = 0x3C;
constexpr std::size_t kElfShstrndx = 0x3E;
constexpr std::size_t kShName = 0x00;
constexpr std::size_t kShOffset = 0x18;
constexpr std::size_t kShSize = 0x20;
constexpr std::size_t kMinShentSize = 0x28;
constexpr std::size_t kElfHeaderSize = 0x40;
constexpr std::uint8_t kElfMagic0 = 0x7F;
constexpr std::uint8_t kElfMagic1 = 'E';
constexpr std::uint8_t kElfMagic2 = 'L';
constexpr std::uint8_t kElfMagic3 = 'F';
constexpr std::uint8_t kElfClass64 = 2;
constexpr std::size_t EI_NIDENT_SIZE = 5;  // 只比 magic + class 这 5 字节

std::uint16_t read_le16(std::span<const std::uint8_t> b, std::size_t at) {
    return static_cast<std::uint16_t>(b[at] | (static_cast<std::uint16_t>(b[at + 1]) << 8));
}

std::uint32_t read_le32(std::span<const std::uint8_t> b, std::size_t at) {
    return static_cast<std::uint32_t>(b[at]) | (static_cast<std::uint32_t>(b[at + 1]) << 8) |
           (static_cast<std::uint32_t>(b[at + 2]) << 16) |
           (static_cast<std::uint32_t>(b[at + 3]) << 24);
}

std::uint64_t read_le64(std::span<const std::uint8_t> b, std::size_t at) {
    return static_cast<std::uint64_t>(read_le32(b, at)) |
           (static_cast<std::uint64_t>(read_le32(b, at + 4)) << 32);
}

void write_le32(std::span<std::uint8_t> b, std::size_t at, std::uint32_t v) {
    b[at] = static_cast<std::uint8_t>(v);
    b[at + 1] = static_cast<std::uint8_t>(v >> 8);
    b[at + 2] = static_cast<std::uint8_t>(v >> 16);
    b[at + 3] = static_cast<std::uint8_t>(v >> 24);
}

bool in_bounds(std::size_t offset, std::uint64_t size, std::size_t total) {
    return size <= total && offset <= total - static_cast<std::size_t>(size);
}

// 从 ELF 头里取出段表与 strtab 的位置。任一字段越界或自相矛盾就返回 nullopt。
struct ElfLayout {
    std::uint64_t shoff = 0;
    std::uint16_t shentsize = 0;
    std::uint16_t shnum = 0;
    std::uint64_t strtab_off = 0;
    std::uint64_t strtab_size = 0;
};

std::optional<ElfLayout> parse_elf_layout(std::span<const std::uint8_t> file) {
    constexpr std::uint8_t kMagic[EI_NIDENT_SIZE] = {kElfMagic0, kElfMagic1, kElfMagic2, kElfMagic3,
                                                     kElfClass64};
    if (file.size() < kElfHeaderSize || std::memcmp(file.data(), kMagic, EI_NIDENT_SIZE) != 0) {
        return std::nullopt;
    }
    ElfLayout out;
    out.shoff = read_le64(file, kElfShoff);
    out.shentsize = read_le16(file, kElfShentsize);
    out.shnum = read_le16(file, kElfShnum);
    const std::uint16_t shstrndx = read_le16(file, kElfShstrndx);
    const std::uint64_t table_size = static_cast<std::uint64_t>(out.shentsize) * out.shnum;
    if (out.shentsize < kMinShentSize || out.shnum == 0 || shstrndx >= out.shnum ||
        !in_bounds(static_cast<std::size_t>(out.shoff), table_size, file.size())) {
        return std::nullopt;
    }
    const std::size_t strtab_hdr =
        static_cast<std::size_t>(out.shoff) + static_cast<std::size_t>(shstrndx) * out.shentsize;
    out.strtab_off = read_le64(file, strtab_hdr + kShOffset);
    out.strtab_size = read_le64(file, strtab_hdr + kShSize);
    if (!in_bounds(static_cast<std::size_t>(out.strtab_off), out.strtab_size, file.size())) {
        return std::nullopt;
    }
    return out;
}

// 段名字符串的起止：必须在 strtab 内且以 NUL 结尾，否则返回 nullopt（坏名字不造半截 view）。
std::optional<std::string_view> section_name(std::span<const std::uint8_t> file,
                                             std::uint64_t strtab_off, std::uint64_t strtab_size,
                                             std::uint32_t name_off) {
    if (name_off >= strtab_size) {
        return std::nullopt;
    }
    const std::size_t name_at = static_cast<std::size_t>(strtab_off) + name_off;
    const std::size_t name_end =
        static_cast<std::size_t>(strtab_off) + static_cast<std::size_t>(strtab_size);
    std::size_t term = name_at;
    while (term < name_end && file[term] != 0) {
        ++term;
    }
    if (term == name_end) {
        return std::nullopt;
    }
    return std::string_view(reinterpret_cast<const char*>(file.data() + name_at), term - name_at);
}

// 解一个段头；名字或范围有任何不对就返回 nullopt（跳过该段，不报错）。
std::optional<Section> decode_section_header(std::span<const std::uint8_t> file, std::size_t hdr,
                                             std::uint64_t strtab_off, std::uint64_t strtab_size) {
    const std::uint32_t name_off = read_le32(file, hdr + kShName);
    const std::uint64_t sec_off = read_le64(file, hdr + kShOffset);
    const std::uint64_t sec_size = read_le64(file, hdr + kShSize);
    if (!in_bounds(static_cast<std::size_t>(sec_off), sec_size, file.size())) {
        return std::nullopt;
    }
    const auto name = section_name(file, strtab_off, strtab_size, name_off);
    if (!name) {
        return std::nullopt;
    }
    Section out;
    out.name = *name;
    out.type = read_le32(file, hdr + 0x04);
    out.flags = read_le64(file, hdr + 0x08);
    out.offset = sec_off;
    out.size = sec_size;
    out.link = read_le32(file, hdr + 0x28);
    out.info = read_le32(file, hdr + 0x2C);
    out.align = read_le64(file, hdr + 0x30);
    out.entsize = read_le64(file, hdr + 0x38);
    return out;
}

}  // namespace

std::vector<Section> sections(std::span<const std::uint8_t> file) {
    std::vector<Section> out;
    const auto layout = parse_elf_layout(file);
    if (!layout) {
        return out;
    }
    out.reserve(layout->shnum);
    for (std::uint16_t i = 0; i < layout->shnum; ++i) {
        const std::size_t hdr = static_cast<std::size_t>(layout->shoff) +
                                static_cast<std::size_t>(i) * layout->shentsize;
        if (auto sec = decode_section_header(file, hdr, layout->strtab_off, layout->strtab_size)) {
            out.push_back(*sec);
        }
    }
    return out;
}

std::optional<Section> find_section(std::span<const std::uint8_t> file, std::string_view name) {
    for (const auto& sec : sections(file)) {
        if (sec.name == name) {
            return sec;
        }
    }
    return std::nullopt;
}

// 定位「参数总大小」的第二份副本（`03 19 <u16>`）。
// 返回**值所在**的偏移（即 attr 之后那 2 字节）。找不到或有歧义返回 nullopt。
std::optional<std::size_t> find_param_size_shadow(std::span<const std::uint8_t> nv_info) {
    std::optional<std::size_t> found;
    for (std::size_t i = 0; i + 4 <= nv_info.size(); ++i) {
        if (nv_info[i] != kFmtInline2 || nv_info[i + 1] != kAttrParamSizeShadow) {
            continue;
        }
        if (found) {
            return std::nullopt;  // 歧义
        }
        found = i + 2;
    }
    return found;
}

std::optional<ParamCbank> find_param_cbank(std::span<const std::uint8_t> nv_info) {
    std::optional<ParamCbank> found;
    for (std::size_t i = 0; i + kEntryTotalSize <= nv_info.size(); ++i) {
        if (nv_info[i] != kFmtFixed4 || nv_info[i + 1] != kAttrParamCbank ||
            read_le16(nv_info, i + 2) != kEntryDataSize) {
            continue;
        }
        ParamCbank candidate;
        candidate.entry_offset = i;
        candidate.bank = read_le32(nv_info, i + kEntryHeaderSize);
        const std::uint32_t packed = read_le32(nv_info, i + kEntryHeaderSize + 4);
        candidate.size = packed >> 16;
        candidate.offset = packed & 0xFFFFu;
        // 二次校验：offset 必须是参数起点，size 得在合理范围。两条都过才算数。
        if (candidate.offset != kParamOffset || candidate.size > kMaxParamSize) {
            continue;
        }
        if (found) {
            return std::nullopt;  // 歧义：不敢猜
        }
        found = candidate;
    }
    return found;
}

bool patch_param_size(std::span<std::uint8_t> nv_info, std::uint32_t new_size) {
    if (new_size > kMaxParamSize) {
        return false;
    }
    // 先把两处都定位到，任何一处找不到就整体失败 —— 不能只改半份元数据。
    const auto cbank = find_param_cbank(nv_info);
    const auto shadow = find_param_size_shadow(nv_info);
    if (!cbank || !shadow) {
        return false;
    }
    const std::uint32_t packed = (new_size << 16) | (cbank->offset & 0xFFFFu);
    write_le32(nv_info, cbank->entry_offset + kEntryHeaderSize + 4, packed);
    nv_info[*shadow] = static_cast<std::uint8_t>(new_size & 0xFFu);
    nv_info[*shadow + 1] = static_cast<std::uint8_t>((new_size >> 8) & 0xFFu);
    return true;
}

std::vector<std::uint8_t> build_constant0(std::uint32_t param_size) {
    return std::vector<std::uint8_t>(kParamOffset + param_size, 0);
}

}  // namespace ctxas::cubin
