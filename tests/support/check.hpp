#pragma once

// 极简单测支撑：不引第三方框架（AGENTS.md：不为简单项目引入重框架）。
// 每个测试可执行文件独立编译，因此这里的 static 计数各自独立。
#include <cstdio>
#include <string>

namespace ctxas::test {

inline int& failures() {
    static int count = 0;
    return count;
}

inline void expect(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        ++failures();
        std::fprintf(stderr, "FAILED %s:%d: %s\n", file, line, expression);
    }
}

inline void expect_eq_int(long long got, long long want, const char* file, int line) {
    if (got != want) {
        ++failures();
        std::fprintf(stderr, "FAILED %s:%d: got %lld, want %lld\n", file, line, got, want);
    }
}

// 成功打印 `<name> OK`（ctest 用它做 PASS_REGULAR_EXPRESSION 的锚点）。
inline int summary(const char* name) {
    if (failures() == 0) {
        std::printf("%s OK\n", name);
        return 0;
    }
    std::fprintf(stderr, "%s FAILED: %d assertion(s)\n", name, failures());
    return 1;
}

}  // namespace ctxas::test

#define CHECK(condition) ::ctxas::test::expect((condition), #condition, __FILE__, __LINE__)
#define CHECK_EQ(got, want) ::ctxas::test::expect_eq_int((got), (want), __FILE__, __LINE__)
