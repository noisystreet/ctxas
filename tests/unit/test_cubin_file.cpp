// `.nv.info` 的「定位-改写」断言。
//
// 被测的字节全是**真实的**：`kEmptyNvInfo` 就是 ptxas 给 `__global__ void k(){...}`
// 产出的 `.nv.info.k` 段原文（64 字节），提取方式与交叉验证过程见 `spike/nv-info/`。
// 用真字节而不是构造的，是因为这套定位规则本来就只对 ptxas 的产物承诺。
//
// 为什么不测「从零生成」：整段条目切分格式还没完全解开（4 字节头的两种假设只能
// 对上前两条），所以本模块刻意只做「改一个已知字段」——测试也照这个边界写。
#include <cstdint>
#include <span>
#include <vector>

#include "cubin/cubin_file.hpp"
#include "support/check.hpp"

namespace {

namespace cubin = ctxas::cubin;

// ptxas 产出的 `.nv.info.k` 原文（empty kernel：参数 `o` 一个 u64 = 8 字节）。
constexpr std::uint8_t kEmptyNvInfo[] = {
    0x04, 0x66, 0x04, 0x00, 0x03, 0x00, 0x00, 0x00,  //
    0x04, 0x37, 0x04, 0x00, 0x86, 0x00, 0x00, 0x00,  //
    0x04, 0x0a, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00,  //  <- EIATTR_PARAM_CBANK 头 + bank
    0x60, 0x01, 0x08, 0x00, 0x03, 0x19, 0x08, 0x00,  //  <- (size<<16|offset) = 0x0008:0x0160
    0x04, 0x17, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00,  //
    0x00, 0x00, 0x00, 0x00, 0x00, 0xf0, 0x21, 0x00,  //
    0x03, 0x1b, 0xff, 0x00, 0x03, 0x5f, 0x00, 0x00,  //
    0x04, 0x1c, 0x04, 0x00, 0x10, 0x00, 0x00, 0x00,  //
};

// 参数大小在 `EIATTR_PARAM_CBANK` 的数据里：条目恒从偏移 16 起，
// 4 字节头之后是 bank(4B) + packed(4B)，而 `packed = size << 16 | offset` ——
// 所以 **低 16 位是 offset（24..26）、高 16 位是 size（26..28）**。
// 与文档的 `0x4 0x1c0160` 同构：size=0x1c 在高半、offset=0x160 在低半。
constexpr std::size_t kOffsetAt = 24;
constexpr std::size_t kParamSizeAt = 26;

void test_find_param_cbank_on_real_bytes() {
    const auto found = cubin::find_param_cbank(kEmptyNvInfo);
    CHECK(found.has_value());
    if (!found) {
        return;
    }
    CHECK_EQ(found->bank, 4u);
    CHECK_EQ(found->offset, 0x160u);
    CHECK_EQ(found->size, 8u);  // empty kernel 只有一个 u64 参数
    CHECK_EQ(found->entry_offset, 16u);
}

void test_patch_param_size_changes_only_that_field() {
    std::vector<std::uint8_t> blob(std::begin(kEmptyNvInfo), std::end(kEmptyNvInfo));
    CHECK(cubin::patch_param_size(blob, 24u));

    CHECK_EQ(blob[kParamSizeAt], 24u);     // size 低字节
    CHECK_EQ(blob[kParamSizeAt + 1], 0u);  // size 高字节
    // offset 字段（低 16 位）必须原样保留。
    CHECK_EQ(blob[kOffsetAt], 0x60u);
    CHECK_EQ(blob[kOffsetAt + 1], 0x01u);

    // 除这 4 字节外，整段不许有任何变化。
    for (std::size_t i = 0; i < blob.size(); ++i) {
        if (i >= kParamSizeAt && i < kParamSizeAt + 2) {
            continue;
        }
        CHECK_EQ(blob[i], kEmptyNvInfo[i]);
    }

    // 改完再找，读回来的是新值。
    const auto after = cubin::find_param_cbank(blob);
    CHECK(after.has_value());
    if (after) {
        CHECK_EQ(after->size, 24u);
        CHECK_EQ(after->offset, 0x160u);
    }
}

void test_reject_bad_size() {
    std::vector<std::uint8_t> blob(std::begin(kEmptyNvInfo), std::end(kEmptyNvInfo));
    const std::vector<std::uint8_t> before(blob);
    CHECK(!cubin::patch_param_size(blob, 100000u));  // 超出合理上限
    CHECK(blob == before);                           // 失败时不许动任何字节
}

void test_missing_entry_is_nullopt() {
    // 把 attr 从 0x0a 改成 0x0b：不再是我们认识的条目。
    std::vector<std::uint8_t> blob(std::begin(kEmptyNvInfo), std::end(kEmptyNvInfo));
    blob[17] = 0x0b;
    CHECK(!cubin::find_param_cbank(blob).has_value());
    CHECK(!cubin::patch_param_size(blob, 16u));
}

void test_ambiguous_entry_is_nullopt() {
    // 复制一份参数条目 → 两处匹配。宁可不猜，也不能改错那一处。
    std::vector<std::uint8_t> blob(std::begin(kEmptyNvInfo), std::end(kEmptyNvInfo));
    constexpr std::size_t kEntryStart = 16;
    for (std::size_t i = 0; i < 12; ++i) {
        blob.push_back(kEmptyNvInfo[kEntryStart + i]);
    }
    CHECK(!cubin::find_param_cbank(blob).has_value());
}

void test_offset_mismatch_is_rejected() {
    // offset 不是 0x160 → 不是参数布局，跳过这条。
    std::vector<std::uint8_t> blob(std::begin(kEmptyNvInfo), std::end(kEmptyNvInfo));
    blob[kOffsetAt] = 0x70;  // 0x160 -> 0x170（只动 offset，size 仍合法）
    blob[kOffsetAt + 1] = 0x01;
    CHECK(!cubin::find_param_cbank(blob).has_value());
}

void test_sections_on_non_elf() {
    const std::vector<std::uint8_t> garbage{0x00, 0x01, 0x02, 0x03};
    CHECK(cubin::sections(garbage).empty());
    CHECK(!cubin::find_section(garbage, ".text").has_value());
}

}  // namespace

int main() {
    test_find_param_cbank_on_real_bytes();
    test_patch_param_size_changes_only_that_field();
    test_reject_bad_size();
    test_missing_entry_is_nullopt();
    test_ambiguous_entry_is_nullopt();
    test_offset_mismatch_is_rejected();
    test_sections_on_non_elf();
    return ctxas::test::summary("test_cubin_file");
}
