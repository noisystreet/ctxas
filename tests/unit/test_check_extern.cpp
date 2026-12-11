#include <string>
#include <vector>

#include "ctxas/check/extern_func.hpp"
#include "ctxas/ptx/source.hpp"
#include "ctxas/ptx/token.hpp"
#include "support/check.hpp"

namespace {

std::vector<ctxas::Diagnostic> run(const std::string& ptx_text) {
    return ctxas::check_extern_funcs(ctxas::tokenize(ctxas::split_lines(ptx_text)));
}

}  // namespace

int main() {
    // --- 负例：声明了、被 call、但没有定义 → 必须报，且指向 call 那一行 ---
    // 这个形状就是 hacc 历史上 `vote.*` / `activemask` / `cp.async.commit_group`
    // 踩过的「静默退化成未定义外部调用」。
    const std::string undefined = R"PTX(
.version 7.0
.target sm_80
.extern .func (.param .b32 func_retval0) sqrtx
(
	.param .b32 sqrtx_param_0
);
.visible .entry k(
)
{
	call.uni (retval0),
sqrtx,
(
	3
);
	ret;
}
)PTX";
    const std::vector<ctxas::Diagnostic> bad = run(undefined);
    CHECK_EQ(static_cast<long long>(bad.size()), 1);
    if (!bad.empty()) {
        CHECK_EQ(bad[0].line, 11);  // call.uni 所在行
        CHECK(bad[0].message.find("sqrtx") != std::string::npos);
        CHECK(bad[0].message.find("只有声明、没有定义") != std::string::npos);
    }

    // --- 正例 1：声明 + 定义 + 调用 → 不报（防误报）---
    const std::string defined = R"PTX(
.version 7.0
.target sm_80
.extern .func (.param .b32 func_retval0) sqrtx
(
	.param .b32 sqrtx_param_0
);
.visible .func (.param .b32 func_retval0) sqrtx
(
	.param .b32 sqrtx_param_0
)
{
	ret;
}
.visible .entry k(
)
{
	call.uni (retval0),
sqrtx,
(
	3
);
	ret;
}
)PTX";
    CHECK_EQ(static_cast<long long>(run(defined).size()), 0);

    // --- 正例 2：只声明、不调用 → 不报（这条很关键：coolrt 会成批声明内建）---
    const std::string declared_only = R"PTX(
.version 7.0
.target sm_80
.extern .func (.param .b32 func_retval0) cosf
(
	.param .b32 cosf_param_0
);
.visible .entry k(
)
{
	ret;
}
)PTX";
    CHECK_EQ(static_cast<long long>(run(declared_only).size()), 0);

    // --- 正例 3：调用 `.entry` 之外的、同文件已定义的函数 → 不报 ---
    const std::string call_defined = R"PTX(
.version 7.0
.target sm_80
.visible .func (.param .b32 func_retval0) add2
(
	.param .b32 add2_param_0
)
{
	ret;
}
.visible .entry k(
)
{
	call.uni (retval0),
add2,
(
	1
);
	ret;
}
)PTX";
    CHECK_EQ(static_cast<long long>(run(call_defined).size()), 0);

    return ctxas::test::summary("test_check_extern");
}
