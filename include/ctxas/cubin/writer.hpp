// 从「段列表」组一个 ELF64 cubin（M-c：自产容器）。
//
// 当前阶段只做**布局**：段内容由调用方给（可以抄自 ptxas 产的模板），
// 本模块负责 ELF 头、段偏移/对齐、段名字符串表、段表这些结构性部分。
// 「连内容都自己算」（`.note.nv.*` / `.symtab`）是下一阶段。
//
// 段集合的依据是 `spike/m-c-minimal/` 的减法实验：9 个段足够 load + launch。
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ctxas/cubin/cubin_file.hpp"
#include "ctxas/cubin/nv_info.hpp"

namespace ctxas::cubin {

// 一个要写进 cubin 的段。
//
// `link_name` 非空时表示 sh_link 指向那个段的**索引**（用名字而不是下标，
// 调用方就不必关心段的排列顺序，也允许前向引用）。空表示 sh_link = 0。
struct OutSection {
    std::string name;
    std::uint32_t type = 0;
    std::uint64_t flags = 0;
    std::vector<std::uint8_t> data;
    std::uint64_t align = 1;
    std::string link_name;
    std::uint32_t info = 0;
    // `info_name` 非空时，sh_info 写「那个段的索引」而不是字面值。
    // 只有 `.nv.info.<k>` / `.nv.constant0.<k>` 这类「info 指向 .text」的段才需要；
    // `.symtab` 的 sh_info 是「第一个全局符号下标」、`.text` 的是 flags，都不能这么处理。
    std::string info_name;
    // sh_entsize。`.symtab` 是 24、`.rel.*` 是 16 —— 写 0 会让 driver 无法遍历符号表。
    std::uint64_t entsize = 0;
    // **NOBITS 段**（`type = 8`，如 `.nv.global`）的 sh_size：文件里不占字节（`data` 为空），
    // 但段头要写 size。0 = 按 `data.size()` 算（普通段）。
    std::uint64_t nobits_size = 0;
};

// 段头的 sh_size：NOBITS 用 `nobits_size`，其余用 `data.size()`。
inline std::uint64_t out_section_size(const OutSection& s) {
    return s.nobits_size != 0 ? s.nobits_size : static_cast<std::uint64_t>(s.data.size());
}

// 一个模块级 `.global` 变量（`c[0x4]` 地址槽 + `.nv.global.init` 里的数据）。
// 规格见 `spike/cubin-global/`；段由 `cubin/globals.cpp` 生成。
struct GlobalVar {
    std::string name;
    std::uint32_t size = 4;   // 字节数（hacc 的产物都是 4）
    std::uint32_t align = 4;  // 段内对齐
    // 有初值吗？有 → `.nv.global.init`（PROGBITS，存字节）；没有 → `.nv.global`（**NOBITS**）。
    // ptxas 就是这么分的（`atomic_incdec` 两个段都在）——见 `spike/cubin-global/` §1。
    bool has_init = false;
    std::uint64_t init = 0;   // 初值（按 `size` 小端写；无初值的写 0）
};

// 一个额外 **FUNC 符号**（device call 的 callee，见 CLI 的 `--funcs=`）：落在
// `.text.<k>` 的 `offset` 处、长 `size` 字节（`size = 0` → 到段尾）。
// 实测（`spike/call/` 的 ptxas 产物）：callee 符号 `$k$add2` 是
// `bind=GLOBAL | type=FUNC | other=0`，`st_value` = 段内偏移（0x1b0）、`st_size` = 0x150；
// 主 kernel 的 `other` 才是 0x10。
struct ExtraFunc {
    std::string name;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
};

// ELF 头里那些与布局无关、但 driver 会看的字段。
struct Header {
    // e_flags：sm_89 的 ptxas 产出是 0x6005904（见 spike/m-c-minimal/README.md）。
    std::uint32_t e_flags = 0x6005904;
    // e_machine：EM_CUDA = 0xbe。
    std::uint16_t e_machine = 0xbe;
    // 是否生成 program header 表。ptxas 真的会产 3 个（PT_PHDR + 两个 PT_LOAD），
    // 而 ELF 头的 `e_phnum` 若是 0，driver 会直接崩 —— 所以默认开启。
    bool emit_phdrs = true;
    // 是否用 `build_symtab()` 重新生成 `.symtab` / `.strtab`（而不是沿用调用方给的）。
    // 打开后，段符号按「除 shstrtab/strtab/symtab 外的每个段」自动生成，
    // 每个 `.text.<k>` 额外产一个 GLOBAL|FUNC 符号 `<k>`。
    bool rebuild_symtab = false;
    // 非 0 时用 `note` 模块重新生成 `.note.nv.cuinfo` / `.note.nv.tkinfo`：
    //   0 = 不动（沿用调用方给的字节）
    //   89 = 按 sm_89 生成（cuinfo 的 sm 字段 + tkinfo 的 `-arch sm_89` 一起改）
    std::uint16_t sm_version = 0;
    // 非空时用 `build_nv_info` / `build_constant0` 重建 `.nv.info.*` 与 `.nv.constant0.*`。
    // 参数顺序即声明顺序，offset 由两个生成器各自算（规则共享 `param_total_size`）。
    std::vector<KernelParam> params;
    // 全局变量（`--globals=`）。非空时：
    //   1. `rebuild_symbols` 额外产 `OBJECT GLOBAL` 符号（并在 `.rel.nv.constant4` 里回填下标）；
    //   2. 三个段（`.nv.constant4` / `.rel.nv.constant4` / `.nv.global.init`）由**调用方**
    //      先用 `build_global_sections()` 追加进段列表（build() 不替它加，因为 sh_link 的解析
    //      发生在传入的段列表上）。
    std::vector<GlobalVar> globals;
    // `.const` 变量（`--consts=`）→ `.nv.constant3` + `OBJECT GLOBAL` 符号（无重定位）。
    std::vector<GlobalVar> consts;
    // 额外 FUNC 符号（`--funcs=`）—— device call 的 callee。只在 rebuild_symtab 时写。
    std::vector<ExtraFunc> funcs;
    // `--regcount=N`：模块级 `.nv.info` 的 EIATTR_REGCOUNT 写这个值（0 = 不写那条）。
    std::uint32_t regcount = 0;
};

// 组 cubin。
//
// 会自动追加一个 `.shstrtab` 段（调用方不要自己带名字表）；段表放在文件末尾。
// 段顺序 = 传入顺序，但**第一个段恒为 SHT_NULL**（ELF 惯例，索引 0 保留）。
//
// 失败情形：段名重复、`link_name` 指向不存在的段、段数超过 0xFFFF。
std::optional<std::vector<std::uint8_t>> build(std::vector<OutSection> sections,
                                               const Header& header);

// 把 `dot_text` 写进所有 `.text.*` 段。
//
// **要求同尺寸**：不同尺寸要重排版（改段头、移后续偏移、修 symtab 的 st_value），
// 那是另一件事，没做。所以这里只做「等长替换」，尺寸不符直接返回 false 并给出 `why`。
[[nodiscard]] bool replace_text_sections(std::vector<OutSection>& sections,
                                        const std::vector<std::uint8_t>& dot_text,
                                        std::string& why);

// 减法实验的结论：这些段清零后驱动照样能 load+launch（见 spike/cubin-s1/）。
// `.shstrtab` 由 build() 自己补，也必须排掉。
[[nodiscard]] bool is_droppable_section(std::string_view name);

// 把 `read_sections` 读出来的段转成 build() 的入参。
//
// 三件容易出错的事都在这里（都有实测依据）：
//   1. SHT_NULL 与原 `.shstrtab` **真跳过**（后者由 build() 重建，留着会成两份）；
//   2. 可丢段不真删、只写 SHT_NULL 占位 —— `.symtab` 的 `st_shndx` 是段索引，删段会全失效；
//   3. `sh_link` / `.nv.info.*` 的 `sh_info` 是索引，统一换成段名（重排后索引就变了）。
[[nodiscard]] std::vector<OutSection> to_out_sections(const std::vector<std::uint8_t>& raw,
                                                     const std::vector<Section>& sections,
                                                     bool keep_debug);

}  // namespace ctxas::cubin
