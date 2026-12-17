// R6（地址空间不匹配）的单元测试。
//
// 只测**语法层能证明**的两条：`cp.async` 的空间链、以及「明确写了地址空间的 ld/st
// 访问的是别的段的符号」。「寄存器里的地址来自哪个空间」要数据流分析，本规则不管。
#include <string>
#include <vector>

#include "ctxas/check/addr_space.hpp"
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

void test_cp_async_needs_shared_global() {
    const auto ok = tokens_of("\tcp.async.ca.shared.global [%rd1], [%rd2], 16;");
    CHECK_EQ(ctxas::check_address_spaces(ok).size(), 0u);

    const auto swapped = tokens_of("\tcp.async.ca.global.shared [%rd1], [%rd2], 16;");
    const auto diags = ctxas::check_address_spaces(swapped);
    CHECK_EQ(diags.size(), 1u);
    if (!diags.empty()) {
        CHECK(diags[0].message.find(".shared.global") != std::string::npos);
        CHECK(diags[0].message.find(".global.shared") != std::string::npos);
    }
}

void test_cp_async_group_ops_have_no_space_chain() {
    // `cp.async.commit_group` / `wait_group` 没有地址空间修饰 —— 不是这条规则的活。
    CHECK_EQ(ctxas::check_address_spaces(tokens_of("\tcp.async.commit_group;")).size(), 0u);
    CHECK_EQ(ctxas::check_address_spaces(tokens_of("\tcp.async.wait_group 0;")).size(), 0u);
}

void test_shared_symbol_accessed_as_global() {
    const auto tokens = tokens_of("\t.shared .align 4 .u32 s_dat;\n\tld.global.u32 %r1, [s_dat];");
    const auto diags = ctxas::check_address_spaces(tokens);
    CHECK_EQ(diags.size(), 1u);
    if (!diags.empty()) {
        CHECK(diags[0].message.find("s_dat") != std::string::npos);
        CHECK(diags[0].message.find(".shared 段") != std::string::npos);
    }
}

void test_matching_space_passes() {
    const auto tokens = tokens_of(
        "\t.shared .align 4 .u32 s_dat;\n\tld.shared.u32 %r1, [s_dat];\n"
        "\tst.shared.u32 [s_dat], %r1;");
    CHECK_EQ(ctxas::check_address_spaces(tokens).size(), 0u);
}

void test_generic_access_is_legal() {
    // 不带空间修饰 = generic 访问，段符号走 generic 是合法的（hacc 产 `st.u32`）。
    const auto tokens = tokens_of("\t.shared .align 4 .u32 s_dat;\n\tst.u32 [s_dat], %r1;");
    CHECK_EQ(ctxas::check_address_spaces(tokens).size(), 0u);
}

void test_register_address_is_not_provable() {
    // `[%rd7+28]` 里是寄存器：地址来自哪个空间要数据流分析 → 放行（口径：证不出来不报）。
    const auto tokens = tokens_of("\tld.global.f32 %f1, [%rd7+28];");
    CHECK_EQ(ctxas::check_address_spaces(tokens).size(), 0u);
}

void test_global_symbol_accessed_as_shared() {
    const auto tokens =
        tokens_of("\t.visible .global .align 4 .u32 g_cnt;\n\tld.shared.u32 %r1, [g_cnt];");
    const auto diags = ctxas::check_address_spaces(tokens);
    CHECK_EQ(diags.size(), 1u);
    if (!diags.empty()) {
        CHECK(diags[0].message.find("g_cnt") != std::string::npos);
        CHECK(diags[0].message.find(".global 段") != std::string::npos);
    }
}

}  // namespace

int main() {
    test_cp_async_needs_shared_global();
    test_cp_async_group_ops_have_no_space_chain();
    test_shared_symbol_accessed_as_global();
    test_matching_space_passes();
    test_generic_access_is_legal();
    test_register_address_is_not_provable();
    test_global_symbol_accessed_as_shared();
    return ctxas::test::summary("test_check_addr_space");
}
