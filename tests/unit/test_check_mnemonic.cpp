// R3（未知指令名）的单元测试。
//
// 这里**手工构造 token 流**而不是读 .ptx 文件：规则只吃 token，用文件反而把
// tokenizer 的行为混进来（那有它自己的测试）。CLI 侧另有一条读真实产物的集成断言。
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "ctxas/check/mnemonic.hpp"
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

void test_known_instructions_pass() {
    const auto tokens = build({
        {".reg", 3},
        {".b32", 3},
        {"%r<4>", 3},
        {";", 3},
        {"ld.param.u32", 4},
        {"%r1", 4},
        {",", 4},
        {"[k_param_0]", 4},
        {";", 4},
        {"add.s32", 5},
        {"%r2", 5},
        {",", 5},
        {"%r1", 5},
        {",", 5},
        {"1", 5},
        {";", 5},
        {"ret", 6},
        {";", 6},
    });
    CHECK_EQ(ctxas::check_mnemonics(tokens).size(), 0u);
}

void test_unknown_reported_with_line() {
    const auto tokens = build({
        {"{", 4},
        {"moov.u32", 5},
        {"%r1", 5},
        {",", 5},
        {"1", 5},
        {";", 5},
        {"}", 6},
    });
    const auto diags = ctxas::check_mnemonics(tokens);
    CHECK_EQ(diags.size(), 1u);
    if (diags.empty()) {
        return;
    }
    CHECK_EQ(diags[0].line, 5);
    CHECK(diags[0].message.find("moov") != std::string::npos);
}

void test_predicate_prefix_is_not_the_mnemonic() {
    // `@%p1` / `@!%p2` 是谓词前缀，指令名在它后面 —— 拼错的要被抓到。
    const auto ok = build({
        {"{", 1},
        {"@%p1", 2},
        {"bra", 2},
        {"$L__BB0_1", 2},
        {";", 2},
        {"}", 3},
    });
    CHECK_EQ(ctxas::check_mnemonics(ok).size(), 0u);

    const auto bad = build({
        {"{", 1},
        {"@!%p2", 2},
        {"brra", 2},
        {"$L__BB0_1", 2},
        {";", 2},
        {"}", 3},
    });
    CHECK_EQ(ctxas::check_mnemonics(bad).size(), 1u);
}

void test_instruction_after_label_is_checked() {
    const auto tokens = build({
        {"{", 1},
        {"$L__BB0_1:", 2},
        {"moov.u32", 3},
        {";", 3},
        {"}", 4},
    });
    CHECK_EQ(ctxas::check_mnemonics(tokens).size(), 1u);
}

void test_pseudo_operands_are_not_instructions() {
    // `.reg .b32 %r<4>;` 与 `.param .u64 k_param_0;` 的操作数都不是指令名。
    const auto tokens = build({
        {".reg", 1},
        {".b32", 1},
        {"%r<4>", 1},
        {";", 1},
        {".param", 2},
        {".u64", 2},
        {"k_param_0", 2},
        {";", 2},
    });
    CHECK_EQ(ctxas::check_mnemonics(tokens).size(), 0u);
}

void test_two_statements_on_one_line() {
    // hacc 的 assert 失败路径就是 `trap; exit;` 写在一行 —— 靠 `;` 分开两条。
    // 统计脚本第一版按行处理，因此**漏掉了 `exit`**（白名单少了它 → 普查误报）。
    const auto ok = build({
        {"{", 1},
        {"trap", 2},
        {";", 2},
        {"exit", 2},
        {";", 2},
        {"}", 3},
    });
    CHECK_EQ(ctxas::check_mnemonics(ok).size(), 0u);

    // 同一行第二句拼错也必须抓到（「只看行首」的实现会漏）。
    const auto bad = build({
        {"{", 1},
        {"trap", 2},
        {";", 2},
        {"exitt", 2},
        {";", 2},
        {"}", 3},
    });
    CHECK_EQ(ctxas::check_mnemonics(bad).size(), 1u);
}

void test_vector_braces_are_not_statement_boundary() {
    // `st.shared.v4.f32 [%rd1], {%f1, %f2, %f3, %f4};` 里的 `{` `}` 不是块边界。
    // 当成块边界的话，后面每个寄存器都会被报成「未知指令」（实测误报 17 个文件）。
    const auto tokens = build({
        {"{", 1},
        {"st.shared.v4.f32", 2},
        {"[", 2},
        {"%rd1", 2},
        {"]", 2},
        {",", 2},
        {"{", 2},
        {"%f1", 2},
        {",", 2},
        {"%f2", 2},
        {"}", 2},
        {";", 2},
        {"}", 3},
    });
    CHECK_EQ(ctxas::check_mnemonics(tokens).size(), 0u);
}

void test_call_operands_across_lines_are_not_instructions() {
    // hacc 真实产物的形状（`e2e_device_call.ptx`）：`call.uni (retval0),` 折行后
    // `forward_use,` / `(` / `param0` / `);` 全在下一行 —— 它们不是指令。
    const auto tokens = build({
        {"{", 1},
        {"call.uni", 2},
        {"(", 2},
        {"retval0", 2},
        {")", 2},
        {",", 2},
        {"forward_use", 3},
        {",", 3},
        {"(", 4},
        {"param0", 5},
        {")", 6},
        {";", 6},
        {"ret", 7},
        {";", 7},
        {"}", 8},
    });
    CHECK_EQ(ctxas::check_mnemonics(tokens).size(), 0u);
}

}  // namespace

int main() {
    test_known_instructions_pass();
    test_unknown_reported_with_line();
    test_predicate_prefix_is_not_the_mnemonic();
    test_instruction_after_label_is_checked();
    test_pseudo_operands_are_not_instructions();
    test_two_statements_on_one_line();
    test_vector_braces_are_not_statement_boundary();
    test_call_operands_across_lines_are_not_instructions();
    return ctxas::test::summary("test_check_mnemonic");
}
