#include "ctxas/cubin/note.hpp"

#include <array>
#include <cstring>

namespace ctxas::cubin {
namespace {

constexpr std::uint32_t kCuinfoType = 0x3E8;
constexpr std::uint32_t kTkinfoType = 0x7D0;
// cuinfo 的 desc 里第 5..8 字节恒为它（与 `.nv.info` 的 attr 0x37 恰好同值 134，
// 但两者无关 —— 跨 4 个 arch 实测过，见 spike/m-c-minimal/README.md）。
constexpr std::uint32_t kCuinfoTrailer = 0x86;

void put_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v));
    out.push_back(static_cast<std::uint8_t>(v >> 8));
}

void put_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

// 补到 4 的倍数（ELF note 要求 name 与 desc 各自齐 4）。
void pad4(std::vector<std::uint8_t>& out) {
    while (out.size() % 4 != 0) {
        out.push_back(0);
    }
}

}  // namespace

std::optional<ParsedNote> parse_note(std::span<const std::uint8_t> blob) {
    if (blob.size() < 12) {
        return std::nullopt;
    }
    const auto rd32 = [&blob](std::size_t at) {
        return static_cast<std::uint32_t>(blob[at]) |
               (static_cast<std::uint32_t>(blob[at + 1]) << 8) |
               (static_cast<std::uint32_t>(blob[at + 2]) << 16) |
               (static_cast<std::uint32_t>(blob[at + 3]) << 24);
    };
    const std::uint32_t namesz = rd32(0);
    const std::uint32_t descsz = rd32(4);
    ParsedNote out;
    out.type = rd32(8);
    const std::size_t desc_off = 12 + ((static_cast<std::size_t>(namesz) + 3) / 4) * 4;
    if (desc_off + descsz > blob.size()) {
        return std::nullopt;
    }
    out.desc.assign(blob.begin() + static_cast<std::ptrdiff_t>(desc_off),
                    blob.begin() + static_cast<std::ptrdiff_t>(desc_off + descsz));
    return out;
}

std::vector<std::uint8_t> build_note(std::uint32_t type, const std::vector<std::uint8_t>& desc) {
    // namesz 含结尾的 `\0`：`"NVIDIA Corp"` 是 11 字节，加 `\0` = 12。
    const auto namesz = static_cast<std::uint32_t>(std::strlen(kNoteName) + 1);
    std::vector<std::uint8_t> out;
    out.reserve(12 + namesz + 4 + desc.size() + 4);
    put_u32(out, namesz);
    put_u32(out, static_cast<std::uint32_t>(desc.size()));
    put_u32(out, type);
    out.insert(out.end(), kNoteName, kNoteName + namesz);  // 含结尾 `\0`
    pad4(out);
    out.insert(out.end(), desc.begin(), desc.end());
    pad4(out);
    return out;
}

std::vector<std::uint8_t> build_cuinfo(std::uint16_t sm) {
    std::vector<std::uint8_t> desc;
    desc.reserve(8);
    put_u16(desc, 2);  // 实测固定值
    put_u16(desc, sm);
    put_u32(desc, kCuinfoTrailer);
    return build_note(kCuinfoType, desc);
}

std::optional<std::vector<std::uint8_t>> build_tkinfo(const std::vector<std::uint8_t>& tmpl_desc,
                                                      std::uint16_t sm) {
    // 找 `-arch sm_` 后面的两位数字。长度固定（两位），所以替换不改变 desc 大小 ——
    // 这正是沿用模板的前提：字符串区偏移表之类都不用重算。
    constexpr std::array<std::uint8_t, 9> kMarker = {'-', 'a', 'r', 'c', 'h', ' ', 's', 'm', '_'};
    std::vector<std::uint8_t> desc = tmpl_desc;
    bool patched = false;
    for (std::size_t i = 0; i + kMarker.size() + 2 <= desc.size(); ++i) {
        if (std::memcmp(desc.data() + i, kMarker.data(), kMarker.size()) != 0) {
            continue;
        }
        // 两位数字：`89` -> `0x38 0x39`
        std::size_t at = i + kMarker.size();
        if (desc[at] < '0' || desc[at] > '9' || desc[at + 1] < '0' || desc[at + 1] > '9') {
            continue;
        }
        desc[at] = static_cast<std::uint8_t>('0' + (sm / 10) % 10);
        desc[at + 1] = static_cast<std::uint8_t>('0' + sm % 10);
        patched = true;
        break;
    }
    if (!patched) {
        return std::nullopt;  // 模板里没有 arch 串 —— 不猜
    }
    return build_note(kTkinfoType, desc);
}

std::vector<std::uint8_t> build_rel_action() {
    // 后 15 字节实测无关紧要（清零也能跑），但保持 16 字节长度 —— 段大小本身就是元数据。
    std::vector<std::uint8_t> out(16, 0);
    out[0] = 0x73;
    return out;
}

}  // namespace ctxas::cubin
