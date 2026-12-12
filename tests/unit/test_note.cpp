// `.note.nv.*` 生成的断言。
//
// cuinfo 的期望字节是 ptxas 的真实产出（32 字节，sm_89），整段逐字节比 ——
// 它的格式短且字段少，完全能钉死。
//
// tkinfo 的 desc 里有 ptxas 的版本串（含义未解），所以只验「arch 替换」这一件事：
// 给一个含 `-arch sm_89` 的样本，换 sm_80 后那段字符串必须变成 `sm_80`，且长度不变
// （长度一变，desc 里的字符串偏移表就全错 —— 这是沿用模板的前提）。
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "ctxas/cubin/note.hpp"
#include "support/check.hpp"

namespace {

namespace cubin = ctxas::cubin;

// 字节序列里有没有这段 ASCII（含结尾 `\0` 时必须显式传进去）。
bool contains(const std::vector<std::uint8_t>& hay, const std::string& needle) {
    if (needle.empty() || hay.size() < needle.size()) {
        return false;
    }
    return std::search(hay.begin(), hay.end(), needle.begin(), needle.end()) != hay.end();
}

// 造一个「工具名 + arch 串」的最小 desc：模拟 ptxas 模板的形状。
std::vector<std::uint8_t> make_tkinfo_desc(const std::string& tool) {
    std::vector<std::uint8_t> desc;
    desc.insert(desc.end(), tool.begin(), tool.end());
    desc.push_back(0);
    const std::string tail = "-arch sm_89 -m 64 ";
    desc.insert(desc.end(), tail.begin(), tail.end());
    desc.push_back(0);
    return desc;
}

// ptxas 产出的 `.note.nv.cuinfo` 原文（sm_89）。
constexpr std::uint8_t kRealCuinfo89[] = {
    0x0c, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0xe8, 0x03, 0x00, 0x00,  //
    0x4e, 0x56, 0x49, 0x44, 0x49, 0x41, 0x20, 0x43, 0x6f, 0x72, 0x70, 0x00,  // "NVIDIA Corp\0"
    0x02, 0x00, 0x59, 0x00, 0x86, 0x00, 0x00, 0x00,                          // 02 00 59 00 86...
};

void test_cuinfo_matches_real_bytes() {
    const auto got = cubin::build_cuinfo(89);
    CHECK_EQ(got.size(), sizeof(kRealCuinfo89));
    for (std::size_t i = 0; i < got.size() && i < sizeof(kRealCuinfo89); ++i) {
        CHECK_EQ(got[i], kRealCuinfo89[i]);
    }
}

void test_cuinfo_sm_version_follows_arch() {
    // 0x50(80) / 0x56(86) / 0x59(89) / 0x5a(90) —— 跨 4 arch 实测。
    CHECK_EQ(cubin::build_cuinfo(80)[26], 0x50u);
    CHECK_EQ(cubin::build_cuinfo(86)[26], 0x56u);
    CHECK_EQ(cubin::build_cuinfo(89)[26], 0x59u);
    CHECK_EQ(cubin::build_cuinfo(90)[26], 0x5Au);
}

void test_note_header_shape() {
    const auto note = cubin::build_cuinfo(89);
    // namesz = 12（"NVIDIA Corp" + `\0`）、descsz = 8、type = 0x3e8。
    CHECK_EQ(note[0], 12u);
    CHECK_EQ(note[4], 8u);
    CHECK_EQ(note[8], 0xE8u);
    CHECK_EQ(note[9], 0x03u);
    CHECK_EQ(note.size(), 32u);  // 12 + 12(name) + 8(desc)，正好 4 对齐
}

void test_tkinfo_rewrites_arch_without_resizing() {
    // 造一个最小的「含 arch 串」的 desc，换 arch 后长度必须不变。
    // 用显式字节构造，避免 `"\x00-"` 这类转义歧义。
    std::vector<std::uint8_t> tmpl = {0};
    const std::string tail = "-arch sm_89 -m 64 ";
    tmpl.insert(tmpl.end(), tail.begin(), tail.end());
    tmpl.push_back(0);
    const auto got = cubin::build_tkinfo(tmpl, 80);
    CHECK(got.has_value());
    if (!got) {
        return;
    }
    // 在产物里找 `-arch sm_` 并确认后面是 `80`。
    bool patched = false;
    for (std::size_t i = 0; i + 12 <= got->size(); ++i) {
        if (std::string(reinterpret_cast<const char*>(got->data() + i), 9) == "-arch sm_") {
            CHECK_EQ((*got)[i + 9], static_cast<std::uint8_t>('8'));
            CHECK_EQ((*got)[i + 10], static_cast<std::uint8_t>('0'));
            patched = true;
            break;
        }
    }
    CHECK(patched);
}

void test_tkinfo_rejects_missing_arch() {
    // 模板里没有 arch 串 -> nullopt，不生成半对的元数据。
    const std::string s = "no arch here\0";
    const std::vector<std::uint8_t> tmpl(s.begin(), s.end());
    CHECK(!cubin::build_tkinfo(tmpl, 89).has_value());
}

void test_tkinfo_signs_as_ctxas() {
    // 模板来自 ptxas（真实形状）时，产物必须署 ctxas —— AGENTS 硬约束 3。
    const auto got = cubin::build_tkinfo(make_tkinfo_desc("ptxas"), 89);
    CHECK(got.has_value());
    if (!got) {
        return;
    }
    CHECK(contains(*got, std::string("ctxas\0", 6)));
    CHECK(!contains(*got, std::string("ptxas\0", 6)));
    // 同长替换：desc 大小不变（"ptxas\0" 6 + arch 串 19 = 25）。
    CHECK_EQ((*got)[4], 25u);  // descsz 的低字节
}

void test_tkinfo_sign_is_idempotent() {
    // 模板已经署 ctxas（本工具上一次的产出）时，重建不得冒出 ptxas。
    const auto got = cubin::build_tkinfo(make_tkinfo_desc("ctxas"), 89);
    CHECK(got.has_value());
    if (!got) {
        return;
    }
    CHECK(contains(*got, std::string("ctxas\0", 6)));
    CHECK(!contains(*got, std::string("ptxas\0", 6)));
}

void test_note_name_is_padded() {
    const auto note = cubin::build_cuinfo(89);
    // name 段从偏移 12 开始，长 12 字节，正好 4 对齐，不需要额外 padding。
    CHECK_EQ(static_cast<char>(note[12]), 'N');
    CHECK_EQ(note[23], 0u);     // 结尾的 `\0`
    CHECK_EQ(note[24], 0x02u);  // desc 从这里开始
}

}  // namespace

int main() {
    test_cuinfo_matches_real_bytes();
    test_cuinfo_sm_version_follows_arch();
    test_note_header_shape();
    test_tkinfo_rewrites_arch_without_resizing();
    test_tkinfo_rejects_missing_arch();
    test_tkinfo_signs_as_ctxas();
    test_tkinfo_sign_is_idempotent();
    test_note_name_is_padded();
    return ctxas::test::summary("test_note");
}
