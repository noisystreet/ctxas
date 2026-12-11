#include <string>
#include <vector>

#include "ctxas/ptx/source.hpp"
#include "ctxas/ptx/token.hpp"
#include "support/check.hpp"

namespace {

bool has_token(const std::vector<ctxas::Token>& tokens, const std::string& text) {
    for (const ctxas::Token& t : tokens) {
        if (t.text == text) {
            return true;
        }
    }
    return false;
}

// 返回某 token 首次出现的行号；找不到返回 -1。
int line_of(const std::vector<ctxas::Token>& tokens, const std::string& text) {
    for (const ctxas::Token& t : tokens) {
        if (t.text == text) {
            return t.line;
        }
    }
    return -1;
}

}  // namespace

int main() {
    // 形态取自 hacc 真实产物（e2e_device_call.ptx）：函数名在行尾、参数组下一行，
    // `call.uni (retval0),` 也换行 —— 按行解析会在这些地方失效，按 token 才行。
    const std::string text =
        "//\n"
        "// 注释里的 .extern .func 不应被当成语义\n"
        "//\n"
        ".version 7.0\n"
        ".target sm_80\n"
        ".visible .func  (.param .b32 func_retval0) forward_use\n"
        "(\n"
        "\t.param .b64 forward_use_param_0\n"
        ")\n"
        "{\n"
        "\tret;\n"
        "}\n"
        ".visible .entry call_forward(\n"
        ")\n"
        "{\n"
        "\t.reg .b32 \t%r<3>;\n"
        "\tcall.uni (retval0), \n"
        "forward_use, \n"
        "(\n"
        "\tretval0\n"
        ");\n"
        "\tret;\n"
        "}\n";

    const std::vector<ctxas::Token> tokens = ctxas::tokenize(ctxas::split_lines(text));

    // 1) 注释被去掉（否则「注释里的关键字」会污染规则）。
    CHECK(!has_token(tokens, ".extern"));

    // 2) 跨行的函数名能取到，且行号指向**名字所在行**。
    CHECK(has_token(tokens, "forward_use"));
    CHECK_EQ(line_of(tokens, "forward_use"), 6);

    // 3) 结构字符各自成 token（规则靠它们做括号配对）。
    CHECK(has_token(tokens, "("));
    CHECK(has_token(tokens, ")"));
    CHECK(has_token(tokens, ","));

    // 4) 跨行的 call 目标在流的后面，行号是 call 指令行（第 17 行）。
    CHECK_EQ(line_of(tokens, "call.uni"), 17);

    // 5) 括号配对跳过：从 `.func` 之后的 `(` 跳到 `)` 之后，落点是函数名。
    std::vector<ctxas::Token> flat = {{".func", 1}, {"(", 1},   {".param", 1}, {".b32", 1},
                                      {")", 1},     {"foo", 1}, {"(", 1},      {")", 1}};
    const std::size_t after = ctxas::skip_paren_group(flat, 1);
    CHECK_EQ(static_cast<long long>(after), 5);
    CHECK(flat[after].text == "foo");

    return ctxas::test::summary("test_tokenize");
}
