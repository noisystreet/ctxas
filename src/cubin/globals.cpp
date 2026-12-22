#include "ctxas/cubin/globals.hpp"

namespace ctxas::cubin {
namespace {

// 一个地址槽 8 字节（64 位地址；`spike/cubin-global/` 实测 `g2` 两个变量 → size 16）。
constexpr std::uint32_t kSlotBytes = 8;
// 重定位条目 16 字节：`r_offset`(8) + `r_info`(8)，`entsize` 也写 16。
constexpr std::uint32_t kRelBytes = 16;
// `r_info = sym << 32 | 2` —— type 2 是 ptxas 给「全局变量地址」用的那个（实测）。
constexpr std::uint64_t kRelType = 2;
// 段的 type / flags 都抄自 ptxas（见 spike/cubin-global/README.md §1 的表）。
constexpr std::uint32_t kProgBits = 1;
constexpr std::uint32_t kRel = 9;
constexpr std::uint64_t kFlagAlloc = 0x2;
constexpr std::uint64_t kFlagWrite = 0x1;
constexpr std::uint64_t kFlagInfoLink = 0x40;

std::uint32_t align_up(std::uint32_t value, std::uint32_t align) {
    if (align <= 1) {
        return value;
    }
    const std::uint32_t rem = value % align;
    return rem == 0 ? value : value + (align - rem);
}

// 初值按 `size` 小端写进数据区（`size` 最大 8 —— 语料里只有 u32）。
void write_init(std::vector<std::uint8_t>& data, std::uint32_t offset, const GlobalVar& var) {
    for (std::uint32_t i = 0; i < var.size; ++i) {
        data[offset + i] = static_cast<std::uint8_t>((var.init >> (8 * (i < 8 ? i : 0))) & 0xFF);
    }
}

}  // namespace

std::vector<GlobalSlot> layout_globals(const std::vector<GlobalVar>& vars) {
    std::vector<GlobalSlot> out;
    std::uint32_t off = 0;
    for (std::size_t i = 0; i < vars.size(); ++i) {
        off = align_up(off, vars[i].align);
        out.push_back({static_cast<std::uint32_t>(i * kSlotBytes), off});
        off += vars[i].size;
    }
    return out;
}

std::vector<OutSection> build_global_sections(const std::vector<GlobalVar>& vars) {
    if (vars.empty()) {
        return {};
    }
    const std::vector<GlobalSlot> slots = layout_globals(vars);
    const std::uint32_t total = slots.back().data_offset + vars.back().size;
    std::vector<std::uint8_t> data(total, 0);
    std::uint32_t align_max = 1;
    for (std::size_t i = 0; i < vars.size(); ++i) {
        write_init(data, slots[i].data_offset, vars[i]);
        if (vars[i].align > align_max) {
            align_max = vars[i].align;
        }
    }

    OutSection cbank;
    cbank.name = ".nv.constant4";
    cbank.type = kProgBits;
    cbank.flags = kFlagAlloc;
    cbank.align = 8;
    cbank.data.assign(vars.size() * kSlotBytes, 0);

    OutSection rel;
    rel.name = ".rel.nv.constant4";
    rel.type = kRel;
    rel.flags = kFlagInfoLink;
    rel.align = 8;
    rel.entsize = kRelBytes;
    rel.link_name = ".symtab";
    rel.info_name = ".nv.constant4";
    rel.data.resize(vars.size() * kRelBytes, 0);  // 符号下标由 rebuild_symbols() 回填
    for (std::size_t i = 0; i < vars.size(); ++i) {
        const std::uint32_t at = static_cast<std::uint32_t>(i * kRelBytes);
        const std::uint32_t off = slots[i].cbank_offset;
        for (int k = 0; k < 8; ++k) {
            rel.data[at + k] =
                static_cast<std::uint8_t>(static_cast<std::uint64_t>(off) >> (8 * k));
        }
        // r_info 的**低 32 位**是 type；高 32 位是符号下标（先 0，稍后回填）。
        for (int k = 0; k < 4; ++k) {
            rel.data[at + 8 + k] = static_cast<std::uint8_t>(kRelType >> (8 * k));
        }
    }

    OutSection init;
    init.name = ".nv.global.init";
    init.type = kProgBits;
    init.flags = kFlagAlloc | kFlagWrite;
    init.align = align_max;
    init.data = data;

    std::vector<OutSection> out;
    out.push_back(std::move(cbank));
    out.push_back(std::move(rel));
    out.push_back(std::move(init));
    return out;
}

std::vector<OutSection> build_const_sections(const std::vector<GlobalVar>& vars) {
    if (vars.empty()) {
        return {};
    }
    const std::vector<GlobalSlot> slots = layout_globals(vars);
    std::uint32_t align_max = 1;
    for (const GlobalVar& v : vars) {
        align_max = v.align > align_max ? v.align : align_max;
    }
    OutSection sec;
    sec.name = ".nv.constant3";
    sec.type = kProgBits;
    sec.flags = kFlagAlloc;
    sec.align = align_max;
    sec.data.assign(slots.back().data_offset + vars.back().size, 0);
    for (std::size_t i = 0; i < vars.size(); ++i) {
        write_init(sec.data, slots[i].data_offset, vars[i]);
    }
    return {std::move(sec)};
}

}  // namespace ctxas::cubin
