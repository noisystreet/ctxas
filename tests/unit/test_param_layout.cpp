// `ptx/param_layout` 的断言：kernel 参数偏移的**唯一实现**。
//
// 期望值全部是 ptxas -arch=sm_80 实测（spike/param-layout/README.md）：
//   `(.u32, .u64, .u32)`        → 0x160 / 0x168 / 0x170   （u64 按 8 对齐！）
//   `(.u32, .align 16 .b8 s[12], .u32)` → 0x160 / 0x170 / 0x17c
//   `(.u32, .b8 s[8], .u32)`    → 0x160 / 0x164 / 0x16c   （.b8 数组默认只到 4 对齐）
#include <cstdint>
#include <vector>

#include "ctxas/ptx/param_layout.hpp"
#include "support/check.hpp"

namespace {

namespace ptx = ctxas::ptx;

std::vector<std::uint32_t> offs(std::initializer_list<ptx::ParamSlot> slots) {
    return ptx::param_offsets(std::vector<ptx::ParamSlot>(slots));
}

// 标量按自身大小对齐 —— `.u64` 在 `.u32` 之后是 8，不是 4。
// 这条正是统一之前 lower 算错的地方（它只在写了 `.align` 才对）。
void test_scalars_align_to_own_size() {
    const auto v = offs({{4, 0}, {8, 0}, {4, 0}});
    CHECK_EQ(v.size(), 3u);
    CHECK_EQ(v[0], 0u);
    CHECK_EQ(v[1], 8u);
    CHECK_EQ(v[2], 16u);
    CHECK_EQ(ptx::param_total_size({{4, 0}, {8, 0}, {4, 0}}), 20u);
}

// 显式 `.align 16` 的 struct：u32 之后落在 16 的倍数上（实测 0x170）。
void test_explicit_align_wins() {
    const auto v = offs({{4, 0}, {12, 16}, {4, 0}});
    CHECK_EQ(v[1], 16u);
    CHECK_EQ(v[2], 28u);
    CHECK_EQ(ptx::param_total_size({{4, 0}, {12, 16}, {4, 0}}), 32u);
}

// `.b8[N]` 数组的默认对齐是 4（调用方填 align=4）—— 不按 size 对齐。
void test_byte_array_aligns_to_four() {
    const auto v = offs({{4, 0}, {8, 4}, {4, 0}});
    CHECK_EQ(v[1], 4u);
    CHECK_EQ(v[2], 12u);
    CHECK_EQ(ptx::param_total_size({{4, 0}, {8, 4}, {4, 0}}), 16u);
}

// 老口径：size 0 按 4 算（cubin 侧的 `--params` 可能给 0）；空表总大小 0。
void test_zero_size_and_empty() {
    const auto v = offs({{0, 0}, {0, 0}});
    CHECK_EQ(v[0], 0u);
    CHECK_EQ(v[1], 4u);
    CHECK_EQ(ptx::param_total_size({}), 0u);
}

// 与 golden nv_info 的 p3 一致：`(u64, u32, u32)` → 0 / 8 / 12（总 16）。
void test_p3_layout() {
    const auto v = offs({{8, 0}, {4, 0}, {4, 0}});
    CHECK_EQ(v[0], 0u);
    CHECK_EQ(v[1], 8u);
    CHECK_EQ(v[2], 12u);
    CHECK_EQ(ptx::param_total_size({{8, 0}, {4, 0}, {4, 0}}), 16u);
}

}  // namespace

int main() {
    test_scalars_align_to_own_size();
    test_explicit_align_wins();
    test_byte_array_aligns_to_four();
    test_zero_size_and_empty();
    test_p3_layout();
    return ctxas::test::summary("param_layout");
}
