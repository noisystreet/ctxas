// R5（架构门槛）的单元测试。
//
// 门槛表来自 ptxas 实测（`spike/feature-gates/`）。这里测的是**规则逻辑**：
// 声明 `.target` 与指令要求的比较、同族指令的覆盖、以及「缺 .target 时不重复报」。
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "ctxas/check/arch_gate.hpp"
#include "support/check.hpp"

namespace {

using ctxas::Token;

std::vector<Token> build(std::initializer_list<std::pair<const char*, int>> items) {
    std::vector<Token> out;
    for (const auto& [text, line] : items) {
        out.push_back({text, line});
    }
    return out;
}

// `.target sm_XX` + 一条指令的最小流。
std::vector<Token> with_target(const char* target,
                               std::initializer_list<std::pair<const char*, int>> body) {
    std::vector<Token> out;
    out.push_back({".version", 1});
    out.push_back({"7.0", 1});
    out.push_back({".target", 2});
    out.push_back({target, 2});
    out.push_back({";", 2});
    for (const auto& item : body) {
        out.push_back({item.first, item.second});
    }
    out.push_back({"ret", 9});
    out.push_back({";", 9});
    return out;
}

void test_cp_async_needs_sm_80() {
    const auto low = with_target("sm_75", {{"cp.async.ca.shared.global", 5}, {";", 5}});
    CHECK_EQ(ctxas::check_arch_gates(low).size(), 1u);

    const auto ok = with_target("sm_80", {{"cp.async.ca.shared.global", 5}, {";", 5}});
    CHECK_EQ(ctxas::check_arch_gates(ok).size(), 0u);
}

void test_diagnostic_mentions_both_arches() {
    // add.f64 要求 sm_60；声明 sm_50 必须报，且文案里两个 arch 都要出现。
    const auto low = with_target("sm_50", {{"atom.global.add.f64", 7}, {";", 7}});
    const auto diags = ctxas::check_arch_gates(low);
    CHECK_EQ(diags.size(), 1u);
    if (diags.empty()) {
        return;
    }
    CHECK_EQ(diags[0].line, 7);
    CHECK(diags[0].message.find("sm_60 或更高") != std::string::npos);
    CHECK(diags[0].message.find("sm_50") != std::string::npos);
}

void test_family_variants_are_covered() {
    // 同族指令共用一档：vote.sync.* / shfl.sync.* / wmma.* 全部 30 / 70。
    const auto vote = with_target("sm_20", {{"vote.sync.ballot.b32", 5}, {";", 5}});
    CHECK_EQ(ctxas::check_arch_gates(vote).size(), 1u);
    const auto shfl = with_target("sm_20", {{"shfl.sync.down.b32", 5}, {";", 5}});
    CHECK_EQ(ctxas::check_arch_gates(shfl).size(), 1u);
    const auto wmma =
        with_target("sm_60", {{"wmma.load.a.sync.aligned.row.m16n16k16.f16", 5}, {";", 5}});
    CHECK_EQ(ctxas::check_arch_gates(wmma).size(), 1u);
    const auto wmma_ok =
        with_target("sm_70", {{"wmma.load.a.sync.aligned.row.m16n16k16.f16", 5}, {";", 5}});
    CHECK_EQ(ctxas::check_arch_gates(wmma_ok).size(), 0u);
}

void test_ungated_instructions_pass_at_old_targets() {
    // 实测无门槛的几条：bar.red / atom.global.inc / prmt / sub.s64（sm_20 就接受）。
    const auto tokens = with_target("sm_20", {
                                                 {"bar.red.popc.u32", 5},
                                                 {";", 5},
                                                 {"atom.global.inc.u32", 6},
                                                 {";", 6},
                                                 {"prmt.b32", 7},
                                                 {";", 7},
                                                 {"sub.s64", 8},
                                                 {";", 8},
                                             });
    CHECK_EQ(ctxas::check_arch_gates(tokens).size(), 0u);
}

void test_missing_target_does_not_duplicate() {
    // 缺 `.target` 由 R2 报，这里必须闭嘴（否则同一个问题报两次）。
    const auto tokens = build({{"cp.async.ca.shared.global", 1}, {";", 1}});
    CHECK_EQ(ctxas::check_arch_gates(tokens).size(), 0u);
}

void test_kernel_name_is_not_an_instruction() {
    // `.entry wmma_kernel(` 里的 `wmma_kernel` 以 `wmma` 开头，但不是指令。
    const auto tokens = with_target("sm_60", {
                                                 {".visible", 4},
                                                 {".entry", 4},
                                                 {"wmma_kernel", 4},
                                                 {"(", 4},
                                                 {")", 4},
                                                 {"{", 4},
                                                 {"cp.async.commit_group", 6},
                                                 {";", 6},
                                                 {"}", 8},
                                             });
    const auto diags = ctxas::check_arch_gates(tokens);
    CHECK_EQ(diags.size(), 1u);  // 只有 cp.async 那条，不是 2 条
}

}  // namespace

int main() {
    test_cp_async_needs_sm_80();
    test_diagnostic_mentions_both_arches();
    test_family_variants_are_covered();
    test_ungated_instructions_pass_at_old_targets();
    test_missing_target_does_not_duplicate();
    test_kernel_name_is_not_an_instruction();
    return ctxas::test::summary("test_arch_gate");
}
