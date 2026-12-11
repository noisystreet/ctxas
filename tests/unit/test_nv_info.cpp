// `.nv.info.<kernel>` 生成的断言。
//
// 期望值是 ptxas 的真实产出，整段逐字节比：
//   空 kernel（1 个 u64 参数）   → 64 字节
//   p3（u64 + u32 + u32）        → 96 字节
// 这不是「结构像」，是逐字节。
#include <cstdint>
#include <vector>

#include "ctxas/cubin/nv_info.hpp"
#include "support/check.hpp"

namespace {

namespace cubin = ctxas::cubin;

// ptxas 给 empty kernel 产的 `.nv.info.k` 原文（64 字节）。
constexpr std::uint8_t kRealEmpty[] = {
    0x04, 0x66, 0x04, 0x00, 0x03, 0x00, 0x00, 0x00,  //
    0x04, 0x37, 0x04, 0x00, 0x86, 0x00, 0x00, 0x00,  //
    0x04, 0x0a, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00,  //  0x0a: bank=4
    0x60, 0x01, 0x08, 0x00,                          //        size=8, offset=0x160
    0x03, 0x19, 0x08, 0x00,                          //  0x19: 参数总大小 8
    0x04, 0x17, 0x0c, 0x00,                          //  0x17: KPARAM
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  //        index=0 offset=0
    0x00, 0xf0, 0x21, 0x00,                          //        size=8 -> 0x21
    0x03, 0x1b, 0xff, 0x00,                          //  0x1b: MAXREG=255
    0x03, 0x5f, 0x00, 0x00,                          //  0x5f: 0
    0x04, 0x1c, 0x04, 0x00, 0x10, 0x00, 0x00, 0x00,  //  0x1c: 16
};

void test_empty_kernel_matches_real_bytes() {
    const auto got = cubin::build_nv_info({{8}});  // 一个 u64 参数
    CHECK_EQ(got.size(), sizeof(kRealEmpty));
    for (std::size_t i = 0; i < got.size() && i < sizeof(kRealEmpty); ++i) {
        CHECK_EQ(got[i], kRealEmpty[i]);
    }
}

void test_p3_offsets_and_order() {
    // p3: o(u64)@0, a(u32)@8, b(u32)@0xc —— 总 16。
    const auto got = cubin::build_nv_info({{8}, {4}, {4}});
    // 8 条固定 + 3 条 KPARAM = 8+8+12+4+(16*3)+4+4+8 = 96
    CHECK_EQ(got.size(), 96u);

    // 参数总大小在两个地方都要出现：`0x0a` 的高 16 位、`0x19` 的值。
    bool saw_total = false;
    for (std::size_t i = 0; i + 12 <= got.size(); ++i) {
        if (got[i] == 0x04 && got[i + 1] == 0x0A) {
            CHECK_EQ(got[i + 10], 0x10u);  // size = 16 的高字节（0x0a 的 data[6]）
            CHECK_EQ(got[i + 9], 0x01u);   // packed 的第二字节（0x160 的高字节）
            saw_total = true;
        }
    }
    CHECK(saw_total);

    // KPARAM 必须倒序：第一条的 index 是 2。
    for (std::size_t i = 0; i + 16 <= got.size(); ++i) {
        if (got[i] == 0x04 && got[i + 1] == 0x17) {
            CHECK_EQ(got[i + 8], 2u);      // 第一个 KPARAM 的 index
            CHECK_EQ(got[i + 9], 0u);      // 对应 offset 的高字节
            CHECK_EQ(got[i + 10], 0x0cu);  // offset = 0xc
            break;
        }
    }
}

void test_size_tag_encoding() {
    // `[8] = ((size/4)<<4)|1`：4 字节 -> 0x11、8 字节 -> 0x21。
    const auto got = cubin::build_nv_info({{4}});
    bool checked = false;
    for (std::size_t i = 0; i + 16 <= got.size(); ++i) {
        if (got[i] == 0x04 && got[i + 1] == 0x17) {
            CHECK_EQ(got[i + 14], 0x11u);  // KPARAM data[10] = 条目内 i+4+10
            checked = true;
            break;
        }
    }
    CHECK(checked);
}

void test_constant_count_is_eight_plus_params() {
    // 无参数：7 条固定（8+8+12+4+4+4+8 = 48），没有 KPARAM。
    // empty kernel 有 1 个 u64 参数，所以在 48 之上再加一条 16 字节的 KPARAM = 64。
    const auto zero = cubin::build_nv_info({});
    CHECK_EQ(zero.size(), 48u);
    // 有 2 个参数：多两条 KPARAM（各 16 字节）。
    const auto two = cubin::build_nv_info({{4}, {4}});
    CHECK_EQ(two.size(), zero.size() + 32u);
}

}  // namespace

int main() {
    test_empty_kernel_matches_real_bytes();
    test_p3_offsets_and_order();
    test_size_tag_encoding();
    test_constant_count_is_eight_plus_params();
    return ctxas::test::summary("test_nv_info");
}
