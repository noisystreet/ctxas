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
constexpr std::uint32_t kNoBits = 8;  // `.nv.global`（无初值的全局变量）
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
    std::uint32_t init_off = 0;    // `.nv.global.init`（有初值）
    std::uint32_t nobits_off = 0;  // `.nv.global`（NOBITS，无初值）
    for (std::size_t i = 0; i < vars.size(); ++i) {
        std::uint32_t& cur = vars[i].has_init ? init_off : nobits_off;
        cur = align_up(cur, vars[i].align);
        out.push_back({static_cast<std::uint32_t>(i * kSlotBytes), cur, vars[i].has_init});
        cur += vars[i].size;
    }
    return out;
}

// 两个数据段的大小 + `.nv.global.init` 的初值字节。
// （抽出来是因为 `build_global_sections` 加了 NOBITS 之后 CCN 到 12。）
// `.nv.global`（**NOBITS**，只有段头 + `nobits_size`，文件里不占字节）。
// ptxas 就是这么分的（`spike/cubin-global/` §1：`atomic_incdec` 两个段都在）。
namespace {

struct GlobalData {
    std::vector<std::uint8_t> init;  // `.nv.global.init` 的字节（空 = 没有有初值的变量）
    std::uint32_t nobits_size = 0;   // `.nv.global`（NOBITS）的大小
    std::uint32_t align_max = 1;
};

GlobalData build_global_data(const std::vector<GlobalVar>& vars,
                             const std::vector<GlobalSlot>& slots) {
    GlobalData out;
    std::uint32_t init_size = 0;
    for (std::size_t i = 0; i < vars.size(); ++i) {
        const std::uint32_t end = slots[i].data_offset + vars[i].size;
        if (slots[i].initialized) {
            init_size = end;
        } else {
            out.nobits_size = end;
        }
        out.align_max = vars[i].align > out.align_max ? vars[i].align : out.align_max;
    }
    out.init.assign(init_size, 0);
    for (std::size_t i = 0; i < vars.size(); ++i) {
        if (slots[i].initialized) {
            write_init(out.init, slots[i].data_offset, vars[i]);
        }
    }
    return out;
}

}  // namespace

std::vector<OutSection> build_global_sections(const std::vector<GlobalVar>& vars) {
    if (vars.empty()) {
        return {};
    }
    const std::vector<GlobalSlot> slots = layout_globals(vars);
    const GlobalData data = build_global_data(vars, slots);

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

    std::vector<OutSection> out;
    out.push_back(std::move(cbank));
    out.push_back(std::move(rel));
    if (!data.init.empty()) {
        OutSection init;
        init.name = ".nv.global.init";
        init.type = kProgBits;
        init.flags = kFlagAlloc | kFlagWrite;
        init.align = data.align_max;
        init.data = data.init;
        out.push_back(std::move(init));
    }
    if (data.nobits_size != 0) {
        OutSection nobits;
        nobits.name = ".nv.global";
        nobits.type = kNoBits;
        nobits.flags = kFlagAlloc | kFlagWrite;
        nobits.align = data.align_max;
        nobits.nobits_size = data.nobits_size;  // 文件里不占字节（`data` 空）
        out.push_back(std::move(nobits));
    }
    return out;
}

std::vector<OutSection> build_const_sections(const std::vector<GlobalVar>& vars) {
    if (vars.empty()) {
        return {};
    }
    // `.const` 的数据都在 `.nv.constant3` 里（没有 NOBITS 那一档）→ 统一按「有初值」排。
    std::vector<GlobalVar> all_init = vars;
    for (GlobalVar& v : all_init) {
        v.has_init = true;
    }
    const std::vector<GlobalSlot> slots = layout_globals(all_init);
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
