#include "ctxas/cubin/writer.hpp"

#include "ctxas/cubin/cubin_file.hpp"
#include "ctxas/cubin/note.hpp"
#include "ctxas/cubin/nv_info.hpp"
#include "ctxas/cubin/symtab.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_map>

namespace ctxas::cubin {
namespace {

constexpr std::size_t kEhdrSize = 64;  // ELF64 头
constexpr std::size_t kShdrSize = 64;  // ELF64 段表项
constexpr std::size_t kMaxSections = 0xFFFF;
constexpr std::uint8_t kElfClass64 = 2;
constexpr std::uint8_t kElfDataLsb = 1;
constexpr std::uint8_t kElfVersion = 1;
constexpr std::uint16_t kEtExec = 2;
constexpr std::uint8_t kElfOsabiCuda = 0x41;  // ELFOSABI_CUDA
constexpr std::uint8_t kElfAbiVersion = 8;    // ptxas 实测值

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
        cur = align_up(cur + secs[i].data.size(), 1);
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
struct Refs {
    std::vector<std::uint16_t> links;
    std::vector<std::uint32_t> infos;
};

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
void rebuild_symbols(std::vector<OutSection>& all) {
    std::vector<Symbol> syms;
    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto& s = all[i];
        if (s.name == ".shstrtab" || s.name == ".strtab" || s.name == ".symtab") {
            continue;
        }
        Symbol sec;
        sec.name = s.name;
        sec.bind = Bind::Local;
        sec.type = SymType::Section;
        sec.shndx = static_cast<std::uint16_t>(i + 1);
        syms.push_back(sec);

        if (s.name.rfind(".text.", 0) != 0) {
            continue;
        }
        Symbol fn;
        fn.name = s.name.substr(6);  // 去掉 `.text.`
        fn.bind = Bind::Global;
        fn.type = SymType::Func;
        fn.other = 0x10;  // 实测值：ptxas 给 kernel 符号的就是 0x10
        fn.shndx = sec.shndx;
        fn.size = s.data.size();
        syms.push_back(fn);
    }
    const auto blob = build_symtab(std::move(syms));
    for (auto& s : all) {
        if (s.name == ".symtab") {
            s.data = blob.symtab;
            s.info = blob.first_global;  // sh_info = 第一个 GLOBAL 的下标
            s.entsize = 24;
        } else if (s.name == ".strtab") {
            s.data = blob.strtab;
        }
    }
}

// 用 `note` 模块重新生成两个 `.note.nv.*` 段。
//
// cuinfo 完全自产（格式已全解）；tkinfo 沿用原 desc、只改 arch —— 里面还有
// ptxas 的版本串和几个未解字段，不猜。任一步失败就保持原字节不动（宁可不改，
// 也不写半对的元数据）。
void rebuild_notes(std::uint16_t sm, std::vector<OutSection>& all) {
    for (auto& s : all) {
        if (s.name == ".note.nv.cuinfo") {
            s.data = build_cuinfo(sm);
            continue;
        }
        if (s.name != ".note.nv.tkinfo") {
            continue;
        }
        const auto parsed = parse_note(s.data);
        if (!parsed) {
            continue;
        }
        if (auto rebuilt = build_tkinfo(parsed->desc, sm)) {
            s.data = std::move(*rebuilt);
        }
    }
}

// `.nv.rel.action`：16 字节、只有首字节 0x73 有意义（见 note.hpp 的注释）。
void rebuild_rel_action(std::vector<OutSection>& all) {
    for (auto& s : all) {
        if (s.name == ".nv.rel.action") {
            s.data = build_rel_action();
        }
    }
}

// 用 `build_nv_info` / `build_constant0` 重建 kernel 元数据。
void rebuild_meta(const std::vector<KernelParam>& params, std::vector<OutSection>& all) {
    const auto info = build_nv_info(params);
    const auto c0 = build_constant0(param_total_size(params));
    for (auto& s : all) {
        if (s.name.rfind(".nv.info.", 0) == 0) {
            s.data = info;
        } else if (s.name.rfind(".nv.constant0.", 0) == 0) {
            s.data = c0;
        }
    }
}

// 包装：参数列表为空表示不改。
void maybe_rebuild_meta(const Header& header, std::vector<OutSection>& all) {
    if (!header.params.empty()) {
        rebuild_meta(header.params, all);
    }
}

// 包装：`sm_version == 0` 表示不改 note。
void maybe_rebuild_notes(const Header& header, std::vector<OutSection>& all) {
    if (header.sm_version == 0) {
        return;
    }
    rebuild_notes(header.sm_version, all);
    rebuild_rel_action(all);
}

// 包装一层：让 `build()` 的 CCN 不因这个开关增加。
void maybe_rebuild_symbols(const Header& header, std::vector<OutSection>& all) {
    if (header.rebuild_symtab) {
        rebuild_symbols(all);
    }
}

// `.symtab` 的 `sh_info` 被 `rebuild_symbols()` 改过，而 `infos` 是从**原始段**算的 ——
// 不同步就会把「第一个 GLOBAL 符号的下标」写错（实测写成 8，实际是 11）。
// driver 不靠这个字段找 kernel（靠扫 STT_FUNC），但它是逻辑错误。
void sync_symtab_info(const std::vector<OutSection>& all, std::vector<std::uint32_t>& all_infos) {
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (all[i].name == ".symtab") {
            all_infos[i] = all[i].info;
        }
    }
}

}  // namespace

std::optional<std::vector<std::uint8_t>> build(std::vector<OutSection> sections,
                                               const Header& header) {
    if (sections.size() + 2 > kMaxSections) {  // +1 SHT_NULL、+1 .shstrtab
        return std::nullopt;
    }
    // `.shstrtab` 由本模块补：调用方不该关心名字表。
    OutSection strtab;
    strtab.name = ".shstrtab";
    strtab.type = 3;  // SHT_STRTAB
    strtab.align = 1;

    const auto index = name_index(sections);
    if (!index) {
        return std::nullopt;  // 段名重复
    }
    const auto refs = resolve_refs(sections, *index);
    if (!refs) {
        return std::nullopt;  // link_name / info_name 指不到段
    }
    const auto& links = refs->links;
    const auto& infos = refs->infos;

    // `.shstrtab` 放在**第一个**（段索引 1），与 ptxas 的产物一致 ——
    // 放最后时 driver 直接 CUresult=200（实测），所以这不是风格问题而是硬要求。
    std::vector<OutSection> all;
    all.reserve(sections.size() + 1);
    all.push_back(strtab);
    for (auto& s : sections) {
        all.push_back(std::move(s));
    }
    std::vector<std::uint32_t> name_off;
    all[0].data = build_shstrtab(all, name_off);
    // 元数据 / 符号表 / note 都必须在**算偏移之前**定稿：长度都会影响后面所有段的位置。
    maybe_rebuild_meta(header, all);
    maybe_rebuild_notes(header, all);
    maybe_rebuild_symbols(header, all);

    // `links` 是按**传入的** sections 算的，而 `all` 前面多了一个 `.shstrtab`。
    // 不对齐就会把每个段的 link 错位给前一个段（实测：symtab 的 link 跑到了 strtab 上，
    // 结果是 driver 直接 CUresult=200）。这里补一个 0 让下标一致。
    std::vector<std::uint32_t> all_links;
    all_links.reserve(links.size() + 1);
    all_links.push_back(0);
    all_links.insert(all_links.end(), links.begin(), links.end());
    std::vector<std::uint32_t> all_infos;
    all_infos.reserve(infos.size() + 1);
    all_infos.push_back(0);
    all_infos.insert(all_infos.end(), infos.begin(), infos.end());
    sync_symtab_info(all, all_infos);

    const std::uint16_t shnum = static_cast<std::uint16_t>(all.size() + 1);  // + SHT_NULL
    const std::uint16_t shstrndx = 1;  // `.shstrtab` 恒在索引 1
    const auto offs = layout_offsets(all);
    const std::uint64_t shoff = align_up(offs.back() + all.back().data.size(), 8);
    const std::uint64_t phoff = shoff + kShdrSize * shnum;
    const std::uint16_t phnum = header.emit_phdrs ? 3 : 0;

    std::vector<std::uint8_t> out;
    out.reserve(static_cast<std::size_t>(phoff) + (phnum ? 56 * phnum : 0));
    write_ehdr(out, header, shoff, shnum, shstrndx, phoff, phnum);

    // 段内容（按各自 align 补洞）。
    for (std::size_t i = 0; i < all.size(); ++i) {
        pad_to(out, static_cast<std::size_t>(offs[i]));
        out.insert(out.end(), all[i].data.begin(), all[i].data.end());
    }

    // 段表：先 SHT_NULL，再逐个真实段。
    pad_to(out, static_cast<std::size_t>(shoff));
    write_shdr(out, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    for (std::size_t i = 0; i < all.size(); ++i) {
        write_shdr(out, name_off[i], all[i].type, all[i].flags, offs[i], all[i].data.size(),
                   all_links[i], all_infos[i], all[i].align, all[i].entsize);
    }
    if (phnum != 0) {
        const auto phdrs = emit_phdrs(all, offs, shoff, phoff);
        out.insert(out.end(), phdrs.begin(), phdrs.end());
    }
    return out;
}

bool replace_text_sections(std::vector<OutSection>& sections,
                           const std::vector<std::uint8_t>& dot_text, std::string& why) {
    bool touched = false;
    for (OutSection& o : sections) {
        if (o.name.rfind(".text.", 0) != 0) {
            continue;
        }
        if (o.data.size() != dot_text.size()) {
            why = "替换 .text 需同尺寸（段 " + std::to_string(o.data.size()) + " vs 文件 " +
                  std::to_string(dot_text.size()) + "）";
            return false;
        }
        o.data = dot_text;
        touched = true;
    }
    if (!touched) {
        why = "没有 .text.* 段可以替换";
        return false;
    }
    return true;
}

bool is_droppable_section(std::string_view name) {
    return name == ".shstrtab" || name == ".debug_frame" || name == ".rel.debug_frame" ||
           name == ".nv.callgraph" || name == ".nv.info";
}

// 必须**真跳过**（连占位都不留）的段：
//   * SHT_NULL —— writer 自己在索引 0 补一个；
//   * 原 `.shstrtab` —— writer 会重建，留着就成两份（实测会让整体索引 +1 而崩）。
bool skip_section(const Section& sec) {
    return sec.type == 0 || sec.name.empty() || sec.name == ".shstrtab";
}

// 把读出来的段转成 writer 的入参：索引形式的 sh_link 换成段名。
std::vector<OutSection> to_out_sections(const std::vector<std::uint8_t>& raw,
                                        const std::vector<Section>& secs, bool keep_debug) {
    std::vector<OutSection> out;
    // `sh_link` 是「段表第几项」（**含**索引 0 的 SHT_NULL），所以下面查名字时
    // 必须用完整的 secs —— 不能只在「保留的段」里找，否则整体错位一位。
    // `sections()` 会把 SHT_NULL 一起返回（name 为空、type 为 0），这里依赖这一点。
    const auto name_of = [&secs](std::uint32_t idx) -> std::string {
        return idx < secs.size() ? std::string(secs[idx].name) : std::string();
    };
    for (const auto& sec : secs) {
        if (skip_section(sec)) {
            continue;
        }
        if (!keep_debug && is_droppable_section(sec.name)) {
            // 不真删，写成 SHT_NULL 占位 —— 段索引必须保持不变。
            // `.symtab` 里每个符号的 `st_shndx` 是段索引，删段会让它们全部失效
            // （实测：真删 4 段 -> CUresult=999）。这也是 drop_sections.py 的「清零不删」手法。
            OutSection placeholder;
            placeholder.name = std::string(sec.name);
            out.push_back(std::move(placeholder));
            continue;
        }
        OutSection o;
        o.name = std::string(sec.name);
        o.type = sec.type;
        o.flags = sec.flags;
        o.align = sec.align == 0 ? 1 : sec.align;
        o.info = sec.info;
        o.entsize = sec.entsize;
        // `.nv.info.<k>` / `.nv.constant0.<k>` 的 sh_info 是**段索引**（指向 `.text`）。
        // 段被重排后字面值就失效了 —— 实测 driver 会浮点异常崩，所以改成按名字引用。
        const bool info_is_section =
            sec.name.rfind(".nv.info.", 0) == 0 || sec.name.rfind(".nv.constant0.", 0) == 0;
        if (info_is_section && sec.info < secs.size()) {
            o.info_name = std::string(secs[sec.info].name);
        }
        o.link_name = name_of(sec.link);
        o.data.assign(raw.begin() + static_cast<std::ptrdiff_t>(sec.offset),
                      raw.begin() + static_cast<std::ptrdiff_t>(sec.offset + sec.size));
        out.push_back(std::move(o));
    }
    return out;
}

}  // namespace ctxas::cubin
