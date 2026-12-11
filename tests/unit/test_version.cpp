#include <string>

#include "ctxas/support/version.hpp"
#include "support/check.hpp"

int main() {
    const std::string version = ctxas::version_string();

    // 版本号必须由 CMake 注入（CTXAS_VERSION_STRING）。脱离构建系统单独编译时
    // 会退化成占位串 —— 这条断言就是防「构建配置丢了注入」这种静默退化。
    CHECK(!version.empty());
    CHECK(version != "0.0.0-unknown");
    CHECK(version.find('.') != std::string::npos);

    return ctxas::test::summary("test_version");
}
