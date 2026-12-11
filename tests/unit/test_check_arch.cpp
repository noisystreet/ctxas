#include <string>
#include <vector>

#include "ctxas/check/arch.hpp"
#include "ctxas/ptx/source.hpp"
#include "ctxas/ptx/token.hpp"
#include "support/check.hpp"

namespace {

std::vector<ctxas::Diagnostic> run(const std::string& ptx_text, const std::string& want) {
    return ctxas::check_arch(ctxas::tokenize(ctxas::split_lines(ptx_text)), want);
}

}  // namespace

int main() {
    const std::string with_target = R"PTX(
.version 7.0
.target sm_80
.visible .entry k(
)
{
	ret;
}
)PTX";

    // --- 一致 → 不报 ---
    CHECK_EQ(static_cast<long long>(run(with_target, "sm_80").size()), 0);

    // --- 不一致 → 报，且指向 .target 那一行（第 3 行）---
    const std::vector<ctxas::Diagnostic> mismatch = run(with_target, "sm_89");
    CHECK_EQ(static_cast<long long>(mismatch.size()), 1);
    if (!mismatch.empty()) {
        CHECK_EQ(mismatch[0].line, 3);
        CHECK(mismatch[0].message.find("sm_80") != std::string::npos);
        CHECK(mismatch[0].message.find("sm_89") != std::string::npos);
    }

    // --- 不指定 want → 只要求存在 .target ---
    CHECK_EQ(static_cast<long long>(run(with_target, "").size()), 0);

    // --- 缺 .target → 报，且与具体行无关（line 0）---
    const std::string no_target = R"PTX(
.version 7.0
.visible .entry k(
)
{
	ret;
}
)PTX";
    const std::vector<ctxas::Diagnostic> missing = run(no_target, "sm_80");
    CHECK_EQ(static_cast<long long>(missing.size()), 1);
    if (!missing.empty()) {
        CHECK_EQ(missing[0].line, 0);
        CHECK(missing[0].message.find(".target") != std::string::npos);
    }

    return ctxas::test::summary("test_check_arch");
}
