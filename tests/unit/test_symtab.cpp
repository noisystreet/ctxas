// `.symtab` / `.strtab` 生成的断言。
//
// 符号数据取自 ptxas 给 empty kernel 产的真实 `.symtab`（9 条，见
// `spike/m-c-minimal/README.md`）。这里断言的是**结构**而不是逐字节相等：
// ptxas 的 `.strtab` 里还塞了 `.shstrtab`/`.strtab` 这类不属于任何符号的名字，
// 我们只写符号名 —— 长度不同是正常的，`st_name` 指向对就行。
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "ctxas/cubin/symtab.hpp"
#include "support/check.hpp"

namespace {

namespace cubin = ctxas::cubin;

std::uint32_t sym_name(std::span<const std::uint8_t> symtab, std::size_t idx) {
    const std::size_t at = idx * 24;
    return static_cast<std::uint32_t>(symtab[at]) |
           (static_cast<std::uint32_t>(symtab[at + 1]) << 8) |
           (static_cast<std::uint32_t>(symtab[at + 2]) << 16) |
           (static_cast<std::uint32_t>(symtab[at + 3]) << 24);
}

std::uint8_t sym_info(std::span<const std::uint8_t> symtab, std::size_t idx) {
    return symtab[idx * 24 + 4];
}

std::uint16_t sym_shndx(std::span<const std::uint8_t> symtab, std::size_t idx) {
    const std::size_t at = idx * 24 + 6;
    return static_cast<std::uint16_t>(symtab[at] | (symtab[at + 1] << 8));
}

std::string str_at(std::span<const std::uint8_t> strtab, std::uint32_t off) {
    std::string out;
    while (off < strtab.size() && strtab[off] != 0) {
        out.push_back(static_cast<char>(strtab[off++]));
    }
    return out;
}

void test_null_symbol_is_first() {
    const auto blob =
        cubin::build_symtab({{"k", cubin::Bind::Global, cubin::SymType::Func, 0x10, 3, 0, 0x80}});
    CHECK_EQ(blob.symtab.size(), 2u * 24);  // null + k
    // 下标 0 必须全零。
    for (std::size_t i = 0; i < 24; ++i) {
        CHECK_EQ(blob.symtab[i], 0u);
    }
    CHECK_EQ(blob.strtab[0], 0u);  // 名字表以空串开头
}

void test_locals_come_before_globals() {
    // 故意把 GLOBAL 放前面传入，build_symtab 必须把它排到后面。
    const auto blob = cubin::build_symtab({
        {"k", cubin::Bind::Global, cubin::SymType::Func, 0x10, 3, 0, 0x80},
        {".text.k", cubin::Bind::Local, cubin::SymType::Section, 0, 3, 0, 0},
    });
    // null(0) + section(1, local) + k(2, global)
    CHECK_EQ(sym_info(blob.symtab, 1), 0x03u);  // LOCAL | SECTION
    CHECK_EQ(sym_info(blob.symtab, 2), 0x12u);  // GLOBAL | FUNC
    CHECK_EQ(blob.first_global, 2u);            // 段头 sh_info
    CHECK_EQ(sym_shndx(blob.symtab, 1), 3u);
    CHECK_EQ(sym_shndx(blob.symtab, 2), 3u);
}

void test_names_resolve_through_strtab() {
    const auto blob = cubin::build_symtab({
        {".text.k", cubin::Bind::Local, cubin::SymType::Section, 0, 3, 0, 0},
        {"k", cubin::Bind::Global, cubin::SymType::Func, 0x10, 3, 0, 0x80},
    });
    CHECK(str_at(blob.strtab, sym_name(blob.symtab, 1)) == ".text.k");
    CHECK(str_at(blob.strtab, sym_name(blob.symtab, 2)) == "k");
}

void test_duplicate_names_are_interned() {
    const auto blob = cubin::build_symtab({
        {"dup", cubin::Bind::Local, cubin::SymType::Section, 0, 3, 0, 0},
        {"dup", cubin::Bind::Local, cubin::SymType::Section, 0, 4, 0, 0},
    });
    // 同名只写一份：偏移必须相同。
    CHECK_EQ(sym_name(blob.symtab, 1), sym_name(blob.symtab, 2));
    // 但 shndx 各自不同。
    CHECK_EQ(sym_shndx(blob.symtab, 1), 3u);
    CHECK_EQ(sym_shndx(blob.symtab, 2), 4u);
}

void test_nine_real_symbols_roundtrip() {
    // ptxas 给 empty kernel 产的 9 条（真实数据），重建后逐条读回来必须对上。
    const std::vector<cubin::Symbol> real = {
        {".note.nv.tkinfo", cubin::Bind::Local, cubin::SymType::Section, 0, 5, 0, 0},
        {".note.nv.cuinfo", cubin::Bind::Local, cubin::SymType::Section, 0, 6, 0, 0},
        {".text.k", cubin::Bind::Local, cubin::SymType::Section, 0, 13, 0, 0},
        {".nv.constant0.k", cubin::Bind::Local, cubin::SymType::Section, 0, 12, 0, 0},
        {".debug_frame", cubin::Bind::Local, cubin::SymType::Section, 0, 4, 0, 0},
        {".nv.callgraph", cubin::Bind::Local, cubin::SymType::Section, 0, 9, 0, 0},
        {".nv.rel.action", cubin::Bind::Local, cubin::SymType::Section, 0, 10, 0, 0},
        {"k", cubin::Bind::Global, cubin::SymType::Func, 0x10, 13, 0, 0x100},
    };
    const auto blob = cubin::build_symtab(real);
    CHECK_EQ(blob.symtab.size(), 9u * 24);  // null + 8
    CHECK_EQ(blob.first_global, 8u);        // k 在下标 8
    CHECK(str_at(blob.strtab, sym_name(blob.symtab, 8)) == "k");
    CHECK_EQ(sym_info(blob.symtab, 8), 0x12u);
    CHECK_EQ(sym_shndx(blob.symtab, 8), 13u);
}

}  // namespace

int main() {
    test_null_symbol_is_first();
    test_locals_come_before_globals();
    test_names_resolve_through_strtab();
    test_duplicate_names_are_interned();
    test_nine_real_symbols_roundtrip();
    return ctxas::test::summary("test_symtab");
}
