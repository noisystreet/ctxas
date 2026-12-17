// R4（操作数个数 / 位宽）的单元测试。
//
// 用例走**真 tokenizer**（`split_lines` + `tokenize`）：这条规则的判据依赖
// 「顶层逗号才分隔操作数」，手搓 token 流就测不出切分本身对不对。
// 表来自 `spike/operand-arity/`；位宽口径由 ptxas 实测（见该目录 README）。
#include <string>
#include <vector>

#include "ctxas/check/operand.hpp"
#include "ctxas/ptx/source.hpp"
#include "ctxas/ptx/token.hpp"
#include "support/check.hpp"

namespace {

using ctxas::Token;

std::vector<Token> tokens_of(const std::string& body) {
    const std::string ptx =
        ".version 7.0\n.target sm_80\n.address_size 64\n\n"
        ".visible .entry k()\n{\n" +
        body + "\n\tret;\n}\n";
    return ctxas::tokenize(ctxas::split_lines(ptx));
}

// 一段带 `.reg` 声明的 body（行号从 7 起，便于断位置）。
std::string regs(const std::string& decls, const std::string& insn) {
    return "\t" + decls + "\n\t" + insn;
}

void test_arity_too_few() {
    const auto tokens =
        tokens_of(regs(".reg .b32 %r<4>; .reg .b64 %rd<2>;", "shf.l.wrap.b32 %r1, %r2, %r3;"));
    const auto diags = ctxas::check_operands(tokens);
    CHECK_EQ(diags.size(), 1u);
    if (!diags.empty()) {
        CHECK(diags[0].message.find("操作数个数应为 4 个，实际 3 个") != std::string::npos);
    }
}

void test_arity_allows_the_measured_set() {
    // `bar.red` 在 hacc 的真实产物里 2 个和 3 个操作数都有 —— 固定个数会误杀（见头文件）。
    for (const char* insn : {"bar.red.popc.u32 %r1, %p1;", "bar.red.popc.u32 %r1, 0, %p1;"}) {
        const auto tokens = tokens_of(regs(".reg .b32 %r<2>; .reg .pred %p<2>;", insn));
        CHECK_EQ(ctxas::check_operands(tokens).size(), 0u);
    }
}

void test_vector_operand_counts_as_one() {
    // `{%r1, %r2, %r3, %r4}` 里有两个逗号，但只是 **1** 个操作数（整条 `ld` 是 2 个）。
    const auto tokens = tokens_of(regs(".reg .b32 %r<5>; .reg .b64 %rd<2>;",
                                       "ld.global.v4.u32 {%r1, %r2, %r3, %r4}, [%rd1];"));
    CHECK_EQ(ctxas::check_operands(tokens).size(), 0u);
}

void test_unknown_mnemonic_is_not_our_business() {
    // 表外助记符放行（R3 管它）；这里不该冒第二条诊断。
    const auto tokens = tokens_of(regs(".reg .b32 %r<2>;", "lld.param.u32 %r1, [x];"));
    CHECK_EQ(ctxas::check_operands(tokens).size(), 0u);
}

void test_arith_width_must_match() {
    const auto tokens =
        tokens_of(regs(".reg .b32 %r<4>; .reg .b64 %rd<4>;", "add.s64 %rd3, %rd1, %r2;"));
    const auto diags = ctxas::check_operands(tokens);
    CHECK_EQ(diags.size(), 1u);
    if (!diags.empty()) {
        CHECK(diags[0].message.find("%r2") != std::string::npos);
        CHECK(diags[0].message.find("需要 64 位寄存器") != std::string::npos);
        CHECK(diags[0].message.find("32 位") != std::string::npos);
    }
}

void test_memory_allows_wider_register() {
    // ptxas 实测：`ld.global.u32 %rd1` 与 `st.global.u8 [%rd0], %rd1` 都**接受**
    // （hacc 的真实产物里就有 `ld.local.u32 %rd11`），等宽硬卡会误杀 6 个产物。
    for (const char* insn : {"ld.global.u32 %rd1, [%rd0];", "st.global.u8 [%rd0], %rd1;"}) {
        const auto tokens = tokens_of(regs(".reg .b32 %r<2>; .reg .b64 %rd<3>;", insn));
        CHECK_EQ(ctxas::check_operands(tokens).size(), 0u);
    }
}

void test_memory_rejects_narrower_register() {
    // 反过来，`ld.global.u64 %r1` 在 ptxas 报 `Arguments mismatch for instruction 'ld'`。
    const auto tokens =
        tokens_of(regs(".reg .b32 %r<2>; .reg .b64 %rd<3>;", "ld.global.u64 %r1, [%rd0];"));
    const auto diags = ctxas::check_operands(tokens);
    CHECK_EQ(diags.size(), 1u);
    if (!diags.empty()) {
        CHECK(diags[0].message.find("%r1") != std::string::npos);
    }
}

void test_predicate_operand_is_skipped() {
    // `setp` 与 `selp` 的操作数里有谓词（`.pred` 没有整数位宽）—— 不能拿去比位宽。
    for (const char* insn : {"setp.eq.s32 %p1, %r1, 0;", "selp.b32 %r1, 1, 0, %p1;"}) {
        const auto tokens = tokens_of(regs(".reg .b32 %r<2>; .reg .pred %p<2>;", insn));
        CHECK_EQ(ctxas::check_operands(tokens).size(), 0u);
    }
}

void test_conflicting_declarations_are_skipped() {
    // 同名键在不同 `.reg` 里声明成不同位宽 → 证不出来，放行（不猜）。
    const auto tokens = tokens_of(
        "\t.reg .b32 %r<2>;\n\t.reg .b64 %r<2>;\n\t.reg .b64 %rd<2>;\n\tadd.s64 %rd1, %rd0, %r1;");
    CHECK_EQ(ctxas::check_operands(tokens).size(), 0u);
}

}  // namespace

int main() {
    test_arity_too_few();
    test_arity_allows_the_measured_set();
    test_vector_operand_counts_as_one();
    test_unknown_mnemonic_is_not_our_business();
    test_arith_width_must_match();
    test_memory_allows_wider_register();
    test_memory_rejects_narrower_register();
    test_predicate_operand_is_skipped();
    test_conflicting_declarations_are_skipped();
    return ctxas::test::summary("test_check_operand");
}
