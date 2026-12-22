#include "ctxas/cubin/writer.hpp"

#include "cubin/elf_layout.hpp"

#include "ctxas/cubin/cubin_file.hpp"
#include "ctxas/cubin/globals.hpp"
#include "ctxas/cubin/note.hpp"
#include "ctxas/cubin/nv_info.hpp"
#include "ctxas/cubin/symtab.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_map>

namespace ctxas::cubin {
namespace {

// `.rel.nv.constant4` 的 `r_info` 高 32 位 = 符号下标 —— 段生成（`build_global_sections`）
// 时 symtab 还没建，所以那时先写 0，这里按下标回填（`first_index` = 第一个全局变量符号的下标）。
void patch_global_relocs(std::vector<OutSection>& all, std::uint32_t first_index) {
    for (auto& s : all) {
        if (s.name != ".rel.nv.constant4") {
            continue;
        }
        for (std::size_t at = 0; at + 16 <= s.data.size(); at += 16) {
            const auto idx = first_index + static_cast<std::uint32_t>(at / 16);
            for (int k = 0; k < 4; ++k) {
                s.data[at + 12 + static_cast<std::size_t>(k)] =
                    static_cast<std::uint8_t>(idx >> (8 * k));
            }
        }
    }
}

// 全局变量：每个一条 `OBJECT GLOBAL`（`st_value` = `.nv.global.init` 里的段内偏移）。
// 变量区的段索引（1-based）。`.nv.global.init` = 有初值的全局变量、`.nv.global` = 无初值
// （NOBITS）、`.nv.constant3` = `.const` 变量。
// （抽出来是因为往 rebuild_symbols 里塞一堆 if 会把它的 CCN 顶过 10。）
struct VarSections {
    std::uint16_t init = 0;
    std::uint16_t nobits = 0;
    std::uint16_t const3 = 0;
};

VarSections var_section_indexes(const std::vector<OutSection>& all) {
    VarSections out;
    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto idx = static_cast<std::uint16_t>(i + 1);
        if (all[i].name == ".nv.global.init") {
            out.init = idx;
        } else if (all[i].name == ".nv.global") {
            out.nobits = idx;
        } else if (all[i].name == ".nv.constant3") {
            out.const3 = idx;
        }
    }
    return out;
}

// `.const` 变量：一条 `OBJECT GLOBAL` 指到 `.nv.constant3`（`st_value` = 段内偏移）。
void add_const_symbols(std::vector<Symbol>& syms, const std::vector<GlobalVar>& consts,
                       std::uint16_t const_shndx) {
    const auto slots = layout_globals(consts);
    for (std::size_t i = 0; i < consts.size(); ++i) {
        Symbol c;
        c.name = consts[i].name;
        c.bind = Bind::Global;
        c.type = SymType::Object;
        c.shndx = const_shndx;
        c.value = slots[i].data_offset;
        c.size = consts[i].size;
        syms.push_back(c);
    }
}

void add_global_symbols(std::vector<Symbol>& syms, const std::vector<GlobalVar>& globals,
                        const VarSections& sec) {
    const auto slots = layout_globals(globals);
    for (std::size_t i = 0; i < globals.size(); ++i) {
        Symbol g;
        g.name = globals[i].name;
        g.bind = Bind::Global;
        g.type = SymType::Object;
        // 有初值 → `.nv.global.init`；没初值 → `.nv.global`（NOBITS）。
        g.shndx = slots[i].initialized ? sec.init : sec.nobits;
        g.value = slots[i].data_offset;
        g.size = globals[i].size;
        syms.push_back(g);
    }
}

bool has_section(const std::vector<OutSection>& sections, const char* name) {
    return std::any_of(sections.begin(), sections.end(),
                       [name](const OutSection& s) { return s.name == name; });
}

// `.text.<k>` 里再添 callee 的 FUNC 符号（`--funcs=`）：`other = 0`（kernel 是 0x10），
// `st_value` = 段内偏移、`st_size` = 长度（0 → 到段尾）。
void add_extra_funcs(std::vector<Symbol>& syms, const std::vector<ExtraFunc>& funcs,
                     std::uint16_t shndx, std::size_t text_size, std::uint32_t& n_funcs) {
    for (const ExtraFunc& ef : funcs) {
        Symbol extra;
        extra.name = ef.name;
        extra.bind = Bind::Global;
        extra.type = SymType::Func;
        extra.shndx = shndx;
        extra.value = ef.offset;
        extra.size = ef.size == 0 ? text_size - ef.offset : ef.size;
        syms.push_back(extra);
        ++n_funcs;
    }
}

// 模块级 `.nv.info` 按**新的**符号下标重写（container 里那份在重建符号表后就指错了 ——
// 实测 nvcc 容器重建成**空**）：REGCOUNT / FRAME_SIZE / MIN_STACK_SIZE。
// 假设只有一份 `.text.*`：kernel 符号 = first_global，callee 紧跟其后。
void rewrite_module_nv_info(std::vector<OutSection>& all, std::uint32_t first_global,
                            std::size_t n_callees, std::uint32_t regcount) {
    std::vector<std::uint32_t> callee_syms;
    for (std::size_t k = 0; k < n_callees; ++k) {
        callee_syms.push_back(first_global + 1 + static_cast<std::uint32_t>(k));
    }
    for (auto& s : all) {
        if (s.name == ".nv.info") {
            s.data = build_module_nv_info(first_global, callee_syms, regcount);
            // `to_out_sections`（keep=false）把 `.nv.info` 降成 **SHT_NULL 占位**（type 0 /
            // 空 data / align 1）—— 内容我们自己写了，类型也得补回去：ptxas 是
            // **CUDA_INFO = 0x70000000**、align 4（实测 container 与 ptxas 样本一致）。
            s.type = 0x70000000;
            s.align = 4;
        }
    }
}

void rebuild_symbols(std::vector<OutSection>& all, const std::vector<GlobalVar>& globals,
                     const std::vector<GlobalVar>& consts, const std::vector<ExtraFunc>& funcs,
                     std::uint32_t regcount) {
    std::vector<Symbol> syms;
    std::uint32_t n_funcs = 0;  // GLOBAL 里排在全局变量之前的 kernel 符号个数
    const VarSections sec = var_section_indexes(all);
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
        ++n_funcs;
        add_extra_funcs(syms, funcs, sec.shndx, s.data.size(), n_funcs);
    }
    add_global_symbols(syms, globals, sec);
    add_const_symbols(syms, consts, sec.const3);
    const auto blob = build_symtab(std::move(syms));
    patch_global_relocs(all, blob.first_global + n_funcs);
    rewrite_module_nv_info(all, blob.first_global, funcs.size(), regcount);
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
    // 有全局变量就**必须**重建 symtab —— 否则没有 `OBJECT GLOBAL` 符号，重定位指不到东西。
    if (header.rebuild_symtab || !header.globals.empty() || !header.consts.empty()) {
        rebuild_symbols(all, header.globals, header.consts, header.funcs, header.regcount);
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

// 入参体检（两处都在 build() 开头；抽出来是因为加了 globals 之后 build() 的 CCN 到 12）：
//   1. 段数上限（+1 SHT_NULL、+1 .shstrtab）；
//   2. 有全局变量就必须有 `.nv.global.init`（调用方忘了 build_global_sections() → 宁可不写）。
bool inputs_ok(const std::vector<OutSection>& sections, const Header& header) {
    if (sections.size() + 2 > detail::kMaxSections) {
        return false;
    }
    if (!header.consts.empty() && !has_section(sections, ".nv.constant3")) {
        return false;
    }
    return header.globals.empty() || has_section(sections, ".nv.global.init") ||
           has_section(sections, ".nv.global");
}

std::optional<std::vector<std::uint8_t>> build(std::vector<OutSection> sections,
                                               const Header& header) {
    if (!inputs_ok(sections, header)) {
        return std::nullopt;
    }
    // `.shstrtab` 由本模块补：调用方不该关心名字表。
    OutSection strtab;
    strtab.name = ".shstrtab";
    strtab.type = 3;  // SHT_STRTAB
    strtab.align = 1;

    const auto index = detail::name_index(sections);
    const auto refs = index ? detail::resolve_refs(sections, *index) : std::nullopt;
    if (!refs) {
        return std::nullopt;  // 段名重复 / link_name·info_name 指不到段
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
    all[0].data = detail::build_shstrtab(all, name_off);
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
    const auto offs = detail::layout_offsets(all);
    const std::uint64_t shoff = detail::align_up(offs.back() + out_section_size(all.back()), 8);
    const std::uint64_t phoff = shoff + detail::kShdrSize * shnum;
    const std::uint16_t phnum = header.emit_phdrs ? 3 : 0;

    std::vector<std::uint8_t> out;
    out.reserve(static_cast<std::size_t>(phoff) + (phnum ? 56 * phnum : 0));
    detail::write_ehdr(out, header, shoff, shnum, shstrndx, phoff, phnum);

    // 段内容（按各自 align 补洞）。
    for (std::size_t i = 0; i < all.size(); ++i) {
        detail::pad_to(out, static_cast<std::size_t>(offs[i]));
        out.insert(out.end(), all[i].data.begin(), all[i].data.end());
    }

    // 段表：先 SHT_NULL，再逐个真实段。
    detail::pad_to(out, static_cast<std::size_t>(shoff));
    detail::write_shdr(out, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    for (std::size_t i = 0; i < all.size(); ++i) {
        detail::write_shdr(out, name_off[i], all[i].type, all[i].flags, offs[i],
                           out_section_size(all[i]), all_links[i], all_infos[i], all[i].align,
                           all[i].entsize);
    }
    if (phnum != 0) {
        const auto phdrs = detail::emit_phdrs(all, offs, shoff, phoff);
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

// 占位段（被降成 SHT_NULL 的那些）也要把 sh_link 记上：`.nv.info` 的 sh_link 在 ptxas 里
// 指符号表（实测 3）。等 `rewrite_module_nv_info` 补完 type/data 后 link 就对得上。
// 必须在 `to_out_sections` 里就设 —— `build()` 的 links 在 maybe_rebuild_symbols 之前算好。
void note_placeholder_link(OutSection& s) {
    if (s.name == ".nv.info") {
        s.link_name = ".symtab";
    }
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
            note_placeholder_link(placeholder);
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
