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

#include "ctxas/cubin/cubin_file.hpp"
#include "ctxas/cubin/globals.hpp"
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
// 第二份副本：`03 19 <u16>` 在偏移 28 起，值落在 30..32。
constexpr std::size_t kShadowAt = 30;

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

    // 除「两份参数大小」之外，整段不许有任何变化。
    for (std::size_t i = 0; i < blob.size(); ++i) {
        const bool param_size = i >= kParamSizeAt && i < kParamSizeAt + 2;
        const bool shadow = i >= kShadowAt && i < kShadowAt + 2;
        if (param_size || shadow) {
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

void test_patch_updates_both_param_size_copies() {
    // `.nv.info` 里参数总大小存两份：`0x0a`（PARAM_CBANK 高 16 位）与 `0x19`（内联 u16）。
    // 只改一份 = 驱动读到自相矛盾的元数据。这条断言就是钉住「两份都改」。
    std::vector<std::uint8_t> blob(std::begin(kEmptyNvInfo), std::end(kEmptyNvInfo));
    CHECK(cubin::patch_param_size(blob, 24u));

    const auto cbank = cubin::find_param_cbank(blob);
    CHECK(cbank.has_value());
    if (cbank) {
        CHECK_EQ(cbank->size, 24u);
    }

    bool shadow_found = false;
    for (std::size_t i = 0; i + 4 <= blob.size(); ++i) {
        if (blob[i] == 0x03 && blob[i + 1] == 0x19) {
            CHECK_EQ(blob[i + 2], 24u);
            CHECK_EQ(blob[i + 3], 0u);
            shadow_found = true;
        }
    }
    CHECK(shadow_found);
}

void test_patch_fails_when_shadow_missing() {
    // 没有第二份副本时整条操作失败 —— 不允许「只改一半」成功返回。
    std::vector<std::uint8_t> blob(std::begin(kEmptyNvInfo), std::end(kEmptyNvInfo));
    for (std::size_t i = 0; i + 4 <= blob.size(); ++i) {
        if (blob[i] == 0x03 && blob[i + 1] == 0x19) {
            blob[i + 1] = 0x18;  // 改成不认识的属性
            break;
        }
    }
    const std::vector<std::uint8_t> before(blob);
    CHECK(!cubin::patch_param_size(blob, 24u));
    CHECK(blob == before);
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

void test_build_constant0() {
    // `.nv.constant0.*` = `0x160 + 参数总大小` 个全零字节（实测两个样本都对上）：
    //   empty（1 个 u64）   -> 0x168 = 360
    //   p3（u64+u32+u32）  -> 0x170 = 368
    const auto empty = cubin::build_constant0(8);
    CHECK_EQ(empty.size(), 360u);
    const auto p3 = cubin::build_constant0(16);
    CHECK_EQ(p3.size(), 368u);
    for (auto b : empty) {
        CHECK_EQ(b, 0u);
    }
    for (auto b : p3) {
        CHECK_EQ(b, 0u);
    }
}

// 全局变量区的段：**有初值**的进 `.nv.global.init`（PROGBITS，字节在文件里），
// **没初值**的进 `.nv.global`（**NOBITS**，只有 `nobits_size`、`data` 空）——
// ptxas 就是这么分的（`spike/cubin-global/` §1：`atomic_incdec` 两个段都在）。
// 两个游标各走各的：`g_a`(有初值) 与 `g_b`(无初值) 的 data_offset 都是 0，
// 但 c[0x4] 的槽仍按**声明顺序**（0 / 8）。
void test_global_sections_split() {
    using cubin::GlobalVar;
    GlobalVar a;
    a.name = "g_a";
    a.has_init = true;
    a.init = 7;
    GlobalVar b;
    b.name = "g_b";
    const std::vector<cubin::OutSection> secs = cubin::build_global_sections({a, b});
    CHECK(secs.size() == 4);
    // [2] = .nv.global.init（4 字节，值 7）、[3] = .nv.global（NOBITS，size 4）
    CHECK(secs[2].name == ".nv.global.init");
    CHECK(secs[2].data.size() == 4);
    CHECK(secs[2].data[0] == 7);
    CHECK(secs[3].name == ".nv.global");
    CHECK(secs[3].type == 8);  // SHT_NOBITS
    CHECK(secs[3].data.empty());
    CHECK(secs[3].nobits_size == 4);
    // 两个槽仍按声明顺序：0 与 8
    CHECK(cubin::layout_globals({a, b})[1].cbank_offset == 8);
    // 全都有初值 → 不产 NOBITS 段；全都无初值 → 不产 .init 段
    CHECK(cubin::build_global_sections({a}).size() == 3);
    CHECK(cubin::build_global_sections({b})[2].name == ".nv.global");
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
    test_patch_updates_both_param_size_copies();
    test_patch_fails_when_shadow_missing();
    test_reject_bad_size();
    test_missing_entry_is_nullopt();
    test_ambiguous_entry_is_nullopt();
    test_offset_mismatch_is_rejected();
    test_build_constant0();
    test_global_sections_split();
    test_sections_on_non_elf();
    return ctxas::test::summary("test_cubin_file");
}
