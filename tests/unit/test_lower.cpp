// codegen 的单测：PTX 文本 → SASS 指令序列。
//
// 断言的是**渲染后的文本序列**（不是字节）：这一层的职责是「选哪条指令、用哪个寄存器」，
// 字节对不对由 `test_sass_encode` 的 golden 管。两层分开测，坏了能立刻分清是哪层。
#include <cstdio>
#include <string>
#include <vector>

#include "ctxas/codegen/lower.hpp"
#include "ctxas/ptx/source.hpp"
#include "ctxas/ptx/token.hpp"
#include "ctxas/sass/instruction.hpp"
#include "support/check.hpp"

namespace {

std::vector<std::string> lower_to_text(const std::string& ptx) {
    const std::vector<ctxas::Token> tokens = ctxas::tokenize(ctxas::split_lines(ptx));
    const ctxas::codegen::Lowered lowered = ctxas::codegen::lower_entry(tokens);
    std::vector<std::string> out;
    if (!lowered.ok) {
        out.push_back("<ERROR> " + lowered.error);
        return out;
    }
    for (const ctxas::sass::Insn& insn : lowered.insns) {
        out.push_back(ctxas::sass::to_string(insn));
    }
    return out;
}

// 最小可跑 kernel 的 PTX（与 tests/cases/min_store42.ptx 同一形态）。
const char* kStore42 = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0
)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<2>;

    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, 42;
    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";

// 带一个回边循环的最小 kernel：验证标签与 bra 能落到指令序列里。
const char* kLoop = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0
)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<2>;

    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, 0;
L1:
    add.u32 %r1, %r1, 1;
    bra.uni L1;
    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";

// 带条件分支的 kernel：setp + @%p bra，验证谓词与条件跳转能落到指令序列里。
const char* kCond = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0
)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<3>;
    .reg .pred %p<3>;

    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, 5;
    setp.lt.u32 %p2, %r1, 10;
    @%p2 bra L_skip;
    mov.u32 %r2, 1;
L_skip:
    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";

}  // namespace

int main() {
    // --- 1) 最小 kernel：prologue + 参数装载 + 存 + EXIT ---
    {
        const std::vector<std::string> got = lower_to_text(kStore42);
        const std::vector<std::string> want = {
            "IMAD.MOV.U32 R1, RZ, RZ, c[0x0][0x28]",  // stack pointer（ptxas 也这么做）
            "ULDC.64 UR4, c[0x0][0x118]",             // global descriptor（缺了会 700）
            "MOV R2, c[0x0][0x160]",                  // 参数低 32 位
            "MOV R3, c[0x0][0x164]",                  // 参数高 32 位（64 位地址必须成对）
            "IMAD.MOV.U32 R4, RZ, RZ, 0x2a",          // 42
            "STG.E [R2.64], R4",
            "EXIT",
        };
        CHECK_EQ(static_cast<long long>(got.size()), static_cast<long long>(want.size()));
        for (std::size_t i = 0; i < got.size() && i < want.size(); ++i) {
            if (got[i] != want[i]) {
                std::fprintf(stderr, "FAILED: [%zu] got \"%s\" want \"%s\"\n", i, got[i].c_str(),
                             want[i].c_str());
                ++ctxas::test::failures();
            }
        }
    }

    // --- 2) 两个参数：偏移按类型大小累加（u64 后是 u32）---
    {
        const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<2>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";
        const std::vector<std::string> got = lower_to_text(ptx);
        // 第 1 个参数在 0x168（0x160 起、u64 占 8 字节）
        bool found = false;
        for (const std::string& line : got) {
            if (line == "IMAD.MOV.U32 R4, RZ, RZ, c[0x0][0x168]") {
                found = true;
            }
        }
        CHECK(found);
    }

    // --- 2c) f32 加法：参数类型、ld.param.f32、add.f32 三处都要认 ---
    {
        const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.visible .entry k(.param .u64 k_param_0, .param .f32 k_param_1, .param .f32 k_param_2)
{
    .reg .b64 %rd<2>;
    .reg .f32 %f<4>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.f32 %f1, [k_param_1];
    ld.param.f32 %f2, [k_param_2];
    add.f32 %f3, %f1, %f2;
    st.global.f32 [%rd1], %f3;
    ret;
}
)PTX";
        const std::vector<std::string> got = lower_to_text(ptx);
        // ctxas 不做 ptxas 那种 ld.param→FADD 的常量合并，所以两个操作数各自装进
        // 寄存器，FADD 拿到的是**寄存器源**形态。这正是 FaddReg 存在的理由。
        bool found_fadd = false;
        for (const std::string& line : got) {
            if (line.rfind("FADD R", 0) == 0 && line.find(", R") != std::string::npos &&
                line.find("c[0x0]") == std::string::npos) {
                found_fadd = true;
            }
        }
        CHECK(found_fadd);
        // 两个 f32 参数要各占 4 字节：0x160 是 u64 指针，所以它们在 0x168 / 0x16c。
        bool has_168 = false;
        bool has_16c = false;
        for (const std::string& line : got) {
            if (line.find("c[0x0][0x168]") != std::string::npos) {
                has_168 = true;
            }
            if (line.find("c[0x0][0x16c]") != std::string::npos) {
                has_16c = true;
            }
        }
        CHECK(has_168);
        CHECK(has_16c);
    }

    // --- 2b) 算术：寄存器源 / 立即数源都要选对形态 ---
    {
        const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.visible .entry k(.param .u64 p0, .param .u32 p1, .param .u32 p2)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<8>;
    ld.param.u64 %rd1, [p0];
    ld.param.u32 %r1, [p1];
    ld.param.u32 %r2, [p2];
    add.u32 %r3, %r1, %r2;
    xor.b32 %r4, %r3, 7;
    sub.u32 %r5, %r4, %r1;
    st.global.u32 [%rd1], %r5;
    ret;
}
)PTX";
        const std::vector<std::string> got = lower_to_text(ptx);
        const std::vector<std::string> want = {
            "IMAD.MOV.U32 R1, RZ, RZ, c[0x0][0x28]",
            "ULDC.64 UR4, c[0x0][0x118]",
            "MOV R2, c[0x0][0x160]",
            "MOV R3, c[0x0][0x164]",
            "IMAD.MOV.U32 R4, RZ, RZ, c[0x0][0x168]",
            "IMAD.MOV.U32 R5, RZ, RZ, c[0x0][0x16c]",
            "IADD3 R6, R4, R5, RZ",                 // 寄存器源加法
            "LOP3.LUT R5, R6, 0x7, RZ, 0x3c, !PT",  // 立即数源的 xor
            "IADD3 R6, R5, -R4, RZ",                // sub = IADD3 + 取反
            "STG.E [R2.64], R6",
            "EXIT",
        };
        CHECK_EQ(static_cast<long long>(got.size()), static_cast<long long>(want.size()));
        for (std::size_t i = 0; i < got.size() && i < want.size(); ++i) {
            if (got[i] != want[i]) {
                std::fprintf(stderr, "FAILED(arith): [%zu] got \"%s\" want \"%s\"\n", i,
                             got[i].c_str(), want[i].c_str());
                ++ctxas::test::failures();
            }
        }
    }

    // --- 2c) 寄存器分配：64 位与 32 位共用同一个池，不许撞车 ---
    //
    // 早期是两套独立映射（64 位从 R2、32 位从 R6），`%rd<4>` 一多就会占到 R6:R7
    // 而 `%r` 也从 R6 起 —— 撞车且**不报错**。这里把「不相交」钉死。
    {
        const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.visible .entry k(.param .u64 p0, .param .u32 p1, .param .u32 p2)
{
    .reg .b64 %rd<4>;
    .reg .b32 %r<4>;
    ld.param.u64 %rd1, [p0];
    ld.param.u32 %r1, [p1];
    ld.param.u32 %r2, [p2];
    add.u32 %r3, %r1, %r2;
    st.global.u32 [%rd1], %r3;
    ret;
}
)PTX";
        const std::vector<std::string> got = lower_to_text(ptx);
        // 生命期复用生效时，`%rd<4>` 只用到 rd1（R2:R3），32 位从 R4 起；
        // 整段不该出现 R10 以上（那是「不复用 + 两套映射」时的老行为）。
        bool saw_r4 = false;
        bool saw_high = false;
        for (const std::string& line : got) {
            if (line.find("R4,") != std::string::npos) {
                saw_r4 = true;
            }
            if (line.find("R10") != std::string::npos || line.find("R11") != std::string::npos) {
                saw_high = true;
            }
        }
        CHECK(saw_r4);
        CHECK(!saw_high);
    }

    // --- 3) 不支持的语句必须报错，且带行号（静默产出坏代码是最坏的结果）---
    {
        const std::string ptx = R"PTX(
.version 7.0
.visible .entry k(.param .u64 k_param_0)
{
    .reg .b32 %r<2>;
    mul.lo.s32 %r1, %r1, 3;
    ret;
}
)PTX";
        // 注意：`shl.b32` 现在**已支持**，所以这里改用仍未支持的 `mul.lo.s32`。
        const std::vector<std::string> got = lower_to_text(ptx);
        CHECK(!got.empty());
        CHECK(got[0].find("<ERROR>") == 0);
        CHECK(got[0].find("行") != std::string::npos);
        CHECK(got[0].find("mul.lo.s32") != std::string::npos);
    }

    // --- 4) 没有 .entry（纯校验用的 .func）也要明确报错，而不是产出空代码 ---
    {
        const std::string ptx = R"PTX(
.version 7.0
.visible .func f(.param .b32 p)
{
    ret;
}
)PTX";
        const std::vector<std::string> got = lower_to_text(ptx);
        CHECK(!got.empty());
        CHECK(got[0].find("<ERROR>") == 0);
    }

    // --- 循环：`L1:` 标签 + `bra.uni L1` ---
    // add 展开成 1 条 IADD3，bra 紧跟其后：偏移 = (5 - 6) * 16 - 16 = -32。
    {
        const std::vector<std::string> got = lower_to_text(kLoop);
        bool found = false;
        for (const std::string& line : got) {
            if (line == "BRA -32") {
                found = true;
            }
        }
        CHECK(found);
        if (!found) {
            for (const std::string& line : got) {
                std::printf("  got: %s\n", line.c_str());
            }
        }
    }

    // --- 条件分支：setp.lt + @%p1 bra ---
    {
        const std::vector<std::string> got = lower_to_text(kCond);
        bool has_setp = false;
        bool has_cond_bra = false;
        for (const std::string& line : got) {
            if (line.rfind("ISETP.LT.U32.AND P1,", 0) == 0) {
                has_setp = true;
            }
            if (line.rfind("@P1 BRA ", 0) == 0) {
                has_cond_bra = true;
            }
        }
        CHECK(has_setp);
        CHECK(has_cond_bra);
        if (!has_setp || !has_cond_bra) {
            for (const std::string& line : got) {
                std::printf("  got: %s\n", line.c_str());
            }
        }
    }

    return ctxas::test::summary("lower");
}
