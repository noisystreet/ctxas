// codegen 的单测：PTX 文本 → SASS 指令序列。
//
// 断言的是**渲染后的文本序列**（不是字节）：这一层的职责是「选哪条指令、用哪个寄存器」，
// 字节对不对由 `test_sass_encode` 的 golden 管。两层分开测，坏了能立刻分清是哪层。
#include <cstdio>
#include <cstdlib>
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

// 累加循环：out[0] = sum_{i=0}^{n-1} i。与 tests/cases/min_loop.ptx 同一份。
// **专门用来钉寄存器分配的那条静默错值**：`%r1`（上界）在直线序里最后一次出现就在循环头的
// `setp`，区间法会把它的物理号回收给循环体里新起的 `%r4` —— 回边之后比的是被覆盖的值
// （真机实测出 0，正确 45）。
const char* kLoopSum = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0,
    .param .u32 k_param_1
)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<5>;
    .reg .pred %p<2>;

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    mov.u32 %r2, 0;
    mov.u32 %r3, 0;
L0:
    setp.ge.s32 %p1, %r2, %r1;
    @%p1 bra L1;
    add.u32 %r4, %r3, %r2;
    add.u32 %r3, %r4, 0;
    add.u32 %r2, %r2, 1;
    bra L0;
L1:
    st.global.u32 [%rd1], %r3;
    ret;
}
)PTX";

// `mul.wide.s32 %rd2, %r1, 5;` → `IMAD.WIDE R?, R?, 0x5, RZ`（u32 档是 `IMAD.WIDE.U32`）。
// 与 tests/cases/min_mulwide.ptx 同一份。
const char* kMulWide = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0,
    .param .u32 k_param_1
)
{
    .reg .b64 %rd<3>;
    .reg .b32 %r<3>;

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    mul.wide.s32 %rd2, %r1, 5;
    st.global.u32 [%rd1], %rd2;
    ret;
}
)PTX";

std::vector<std::string> split_by_comma(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    for (const char c : line) {
        if (c == ',') {
            out.push_back(cur);
            cur.clear();
            continue;
        }
        cur += c;
    }
    out.push_back(cur);
    return out;
}

std::string trim_spaces(const std::string& s) {
    const std::size_t b = s.find_first_not_of(' ');
    if (b == std::string::npos) {
        return {};
    }
    return s.substr(b, s.find_last_not_of(' ') - b + 1);
}

// 一行 SASS 的第一个操作数位（助记符之后）。`@P0 BRA 64` 这种没有目的寄存器 → "64"。
std::string first_operand(const std::string& line) {
    const std::size_t sp = line.find(' ');
    if (sp == std::string::npos) {
        return {};
    }
    return trim_spaces(split_by_comma(line.substr(sp + 1))[0]);
}

// 不变量：循环头 `ISETP` 读的**上界**寄存器，在循环体里不得被写成目的。
// 写死「应该是 R4/R5」会随分配器改动而碎 —— 这条不变量就是这个 bug 本身。
void check_loop_bound_not_clobbered(const std::vector<std::string>& got) {
    std::size_t isetp = got.size();
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (got[i].rfind("ISETP", 0) == 0) {
            isetp = i;
            break;
        }
    }
    CHECK(isetp < got.size());
    if (isetp >= got.size()) {
        return;
    }
    const std::vector<std::string> fields = split_by_comma(got[isetp]);
    CHECK(fields.size() >= 4);
    if (fields.size() < 4) {
        return;
    }
    const std::string bound = trim_spaces(fields[3]);  // 第二个源寄存器 = 上界
    CHECK(bound.rfind("R", 0) == 0);
    for (std::size_t i = isetp + 1; i < got.size() && got[i] != "EXIT"; ++i) {
        if (first_operand(got[i]) != bound) {
            continue;
        }
        std::fprintf(stderr, "FAILED: 循环体把上界寄存器 %s 覆盖了：%s\n", bound.c_str(),
                     got[i].c_str());
        ++ctxas::test::failures();
    }
}

// `cvta.to.global.u64` + `ld.global.u32`：out[0] = out[0] + 1。与 tests/cases/min_ldglob.ptx
// 同一份。 钉两件事：cvta **不产指令**（`%rd2` 必须与 `%rd1` 共用同一个物理寄存器）、
// `ld.global.u32` → LDG.E（真机 e2e `u32_ldglob_e2e` 出 1）。
const char* kCvtaLd = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0,
    .param .u32 k_param_1
)
{
    .reg .b64 %rd<3>;
    .reg .b32 %r<4>;

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    cvta.to.global.u64 %rd2, %rd1;
    ld.global.u32 %r2, [%rd2];
    add.u32 %r3, %r2, 1;
    st.global.u32 [%rd1], %r3;
    ret;
}
)PTX";

// `cvta.shared.u64` 同样**不产指令**（2026-12-21，spike/cvta/）—— `%rd3` 必须与 `%rd2`
// 共用同一个号。判据：STS 与 LDS 的**地址寄存器同一个**（别名没接上 → LDS 读回垃圾）。
const char* kCvtaShared = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0,
    .param .u32 k_param_1
)
{
    .reg .b64 %rd<4>;
    .reg .b32 %r<4>;
    .shared .align 16 .b8 sa[64];

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    mov.u64 %rd2, sa;
    cvta.shared.u64 %rd3, %rd2;
    st.shared.u32 [%rd3], %r1;
    ld.shared.u32 %r2, [%rd3];
    st.global.u32 [%rd1], %r2;
    ret;
}
)PTX";

// 取 `[R6.64]` 里的 `R6`；没有方括号 → 空串。
std::string bracket_reg(const std::string& line) {
    const std::size_t lb = line.find('[');
    if (lb == std::string::npos) {
        return {};
    }
    const std::size_t rb = line.find_first_of(",.]", lb);
    if (rb == std::string::npos) {
        return {};
    }
    return line.substr(lb + 1, rb - lb - 1);
}

// 每行第一个操作数是 R<n> → 记下来（「这个号被写过」）。
std::vector<std::string> dst_regs(const std::vector<std::string>& got) {
    std::vector<std::string> out;
    for (const std::string& line : got) {
        const std::size_t sp = line.find(' ');
        if (sp == std::string::npos) {
            continue;
        }
        const std::string first = trim_spaces(split_by_comma(line.substr(sp + 1))[0]);
        if (first.size() >= 2 && first[0] == 'R' && first[1] >= '0' && first[1] <= '9') {
            out.push_back(first);
        }
    }
    return out;
}

// cvta.shared / cvta.local 折叠的判据（同 cvta.to.global）：d = s。
// 两条：① STS 与 LDS 的地址号**同一个**；② 那个号**被写过**。
//   —— ② 才是抓「别名没接上」的那条：不记别名时地址号是个没人写过的（实测 R8，
//   而 mov 写的是 R6）→ 真机读回垃圾（e2e 那时才红，单测得自己盯着）。
void check_cvta_shared(const std::vector<std::string>& got) {
    std::string sts_reg;
    std::string lds_reg;
    for (const std::string& line : got) {
        if (line.rfind("STS ", 0) == 0) {
            sts_reg = bracket_reg(line);
        }
        if (line.rfind("LDS ", 0) == 0) {
            lds_reg = bracket_reg(line);
        }
    }
    CHECK(!sts_reg.empty());
    CHECK(!lds_reg.empty());
    CHECK(sts_reg == lds_reg);  // 同一个号 = cvta 折叠生效
    bool written = false;
    for (const std::string& d : dst_regs(got)) {
        written = written || d == sts_reg;
    }
    CHECK(written);  // 地址号必须被写过（不然就是没接上别名）
}

// `ld.global.f32` 走同一条 LDG.E（f32 只是位模式）。
const char* kLdGlobF32 = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .f32 %f<3>;

    ld.param.u64 %rd1, [k_param_0];
    ld.global.f32 %f1, [%rd1];
    add.f32 %f2, %f1, %f1;
    st.global.f32 [%rd1], %f2;
    ret;
}
)PTX";

// 取 `MOV R<n>, c[0x0][0x160]` 里的 `<n>`（装第 1 个参数的那条）；找不到返回空串。
std::string param0_reg(const std::vector<std::string>& got) {
    for (const std::string& line : got) {
        const std::size_t sp = line.find(' ');
        if (line.rfind("MOV R", 0) != 0 || sp == std::string::npos) {
            continue;
        }
        if (line.find("c[0x0][0x160]") == std::string::npos) {
            continue;
        }
        return trim_spaces(split_by_comma(line.substr(sp + 1))[0]);  // "R2"
    }
    return {};
}

// cvta 折叠的判据：地址寄存器到处都必须是装参数的那一个（不然 %rd2 被当成独立 vreg，
// 它的用途读到另一个寄存器 → 静默垃圾值）。
void check_cvta_aliased(const std::vector<std::string>& got) {
    const std::string addr = param0_reg(got);
    CHECK(!addr.empty());
    if (addr.empty()) {
        return;
    }
    bool saw_ldg = false;
    bool saw_stg = false;
    for (const std::string& line : got) {
        if (line.rfind("LDG.E ", 0) == 0) {
            saw_ldg = true;
            CHECK(line.find("[" + addr + ".64]") != std::string::npos);
        }
        if (line.rfind("STG.E ", 0) == 0) {
            saw_stg = true;
            CHECK(line.find("[" + addr + ".64]") != std::string::npos);
        }
    }
    CHECK(saw_ldg);
    CHECK(saw_stg);
}

// `R6` → 6；不是 `R<n>` 返回 -1。
int reg_number(const std::string& tok) {
    if (tok.size() < 2 || tok[0] != 'R') {
        return -1;
    }
    int value = 0;
    for (std::size_t i = 1; i < tok.size(); ++i) {
        if (tok[i] < '0' || tok[i] > '9') {
            return -1;
        }
        value = value * 10 + (tok[i] - '0');
    }
    return value;
}

// 判据：`mul.wide.s32` 出 IMAD.WIDE（**不带** .U32），且**目的必须是偶数号** ——
// 成对寄存器要对齐，奇数起始的 R5:R6 实测让驱动 sync 报 700。
void check_mul_wide_lowering(const std::vector<std::string>& got) {
    bool saw = false;
    for (const std::string& line : got) {
        if (line.rfind("IMAD.WIDE ", 0) != 0) {
            continue;
        }
        saw = true;
        const int dst = reg_number(first_operand(line));
        CHECK(dst >= 0);
        CHECK_EQ(dst % 2, 0);
    }
    CHECK(saw);
}

// 64 位的算术 / 比较 / 存储都必须**明确报错** —— 只发一条 32 位指令 = 丢高半 = 静默错值。
// 已经做了的：`add.s64/u64`（spike/add64/）与 `sub.s64/u64`（spike/sub64/）—— 剩下的
// （and/xor/shl/setp/st …）仍「宁可编不过，不要静默错值」。
void check_64bit_rejected(const char* insn) {
    const std::string ptx =
        std::string(
            ".version 7.0\n.target sm_89\n.address_size 64\n\n"
            ".visible .entry k(.param .u64 k_param_0)\n{\n"
            "    .reg .b64 %rd<4>;\n    .reg .b32 %r<4>;\n    .reg .pred %p<2>;\n"
            "    ld.param.u64 %rd1, [k_param_0];\n    ") +
        insn + "\n    ret;\n}\n";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") == 0);
    CHECK(got[0].find("64 位") != std::string::npos);
    if (!got.empty() && got[0].find("64 位") == std::string::npos) {
        std::fprintf(stderr, "FAILED: %s → %s\n", insn, got[0].c_str());
    }
}

// `add.s64 %rd3, %rd1, %rd2;` → 两条带进位：
//   IADD3   Rd,   P6, Ra,   Rb,   RZ     低半（进位写到保留谓词 P6）
//   IADD3.X Rd+1,     Ra+1, Rb+1, RZ, P6, !PT   高半（进位从 P6 进）
// 与 tests/cases/min_add64.ptx 同一份。
const char* kAdd64 = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0,
    .param .u64 k_param_1
)
{
    .reg .b64 %rd<4>;

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u64 %rd2, [k_param_1];
    add.s64 %rd3, %rd1, %rd2;
    st.global.u32 [%rd1], %rd3;
    ret;
}
)PTX";

// `mov.b32` 与 `mov.u32` 语义等价（`.b32` 是「无符号位模式」；ptxas 对两者产出**同一串 SASS**，
// 实测 `mov.u32 99` 与 `mov.b32 99` 都是同一编码）。这里钉住两件事：
//   ① 它能 lower（此前 `is_load_or_mov` 只认 `mov.u32` → 12 个产物卡在这里）；
//   ② 它与 `mov.u32` 走**同一条**路径 —— 产出的指令文本与 `mov.u32` 版本逐字相同。
// 与 tests/cases/min_movb32.ptx 同一份（hacc 真实产物 `e2e_range_for.ptx` 的形态）。
const char* kMovB32 = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0
)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<3>;

    ld.param.u64 %rd1, [k_param_0];
    mov.b32 %r1, 99;
    mov.b32 %r2, -1;
    st.global.u32 [%rd1], %r1;
    st.global.u32 [%rd1], %r2;
    ret;
}
)PTX";

// `mov.b32 %r1, %f1;`（**寄存器源**的 mov，跨寄存器类 f32 → b32）——
// 2026-12-19 起**支持**：SASS 里寄存器不分类型（都在 R0..R255），
// 与 `mov.u32 %r1, %r2` 同一条编码 → `IMAD.MOV.U32 Rd, RZ, RZ, Rs`（opcode 0x7224）。
// （此前是「明确报错，不猜」—— 因为那时候还没有 reg-reg 的编码。）
// 判据：不报错，且输出里出现寄存器源的 `IMAD.MOV.U32 ... RZ, RZ, R?`。
void check_mov_b32_reg_form() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<2>;
    .reg .f32 %f<2>;
    ld.param.u64 %rd1, [k_param_0];
    mov.b32 %r1, %f1;
    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_mov_reg = false;
    for (const std::string& line : got) {
        if (line.rfind("IMAD.MOV.U32 ", 0) == 0 && line.find("RZ, RZ, R") != std::string::npos) {
            saw_mov_reg = true;  // IMAD.MOV.U32 Rd, RZ, RZ, Rs（寄存器源）
        }
    }
    CHECK(saw_mov_reg);
}

// `mov.u32 %r, %ntid.x` → IMAD.MOV.U32 Rd, RZ, RZ, c[0x0][0x0]（**常量 bank 源，不是 S2R**）。
// ptxas 实测（逐个单独测）：`%ntid.x` → c[0x0][0x0]、`%ntid.y` → c[0x0][0x4]、
// `%ntid.z` → c[0x0][0x8]。**步长 4**。
// `%ntid.z` 暂不支持（hacc 产物没出现过）→ 明确报错，不猜。
// 判据：形态断言（出现 c[0x0][0x0] / c[0x0][0x4]）+ `%ntid.z` 报错 + 真机 u32_ntid_e2e
// （block_x=8, block_y=3 → 8+3=11；1×1 启动下恒为 1，分不出对错）。
const char* kNtid = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0
)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<3>;

    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, %ntid.x;
    mov.u32 %r2, %ntid.y;
    st.global.u32 [%rd1], %r1;
    st.global.u32 [%rd1], %r2;
    ret;
}
)PTX";

// `%ntid.z` 的常量 bank 偏移随 ptxas 布局变（单独测 z 时落在 0x8，与 y 同偏移）→ 明确报错。
void check_ntid_z_rejected() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<2>;
    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, %ntid.z;
    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") == 0);
    CHECK(got[0].find("ntid") != std::string::npos);
}

// shared 访存 + shared 符号地址（spike/sass-shared/ 与 spike/shared-symbol/）：
//   `mov.u64 %rd, __shared_sdata` → 立即数偏移（`IMAD.MOV.U32 Rd, RZ, RZ, <off>`）
//   `st.shared.u32 [%rd], %r` → `STS [Rn.64], Rm`
//   `ld.shared.u32 %r, [%rd]` → `LDS Rd, [Rn.64]`
// 判据：形态断言（STS/LDS 出现 + 偏移立即数）+ 真机 u32_shared_e2e（out[0] == 42）。
const char* kShared = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0,
    .param .u32 k_param_1
)
{
    .reg .b64 %rd<4>;
    .reg .b32 %r<4>;
    .shared .align 4 .b8 __shared_sdata[64];

    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, 42;
    mov.u64 %rd2, __shared_sdata;
    st.shared.u32 [%rd2], %r1;
    ld.shared.u32 %r2, [%rd2];
    st.global.u32 [%rd1], %r2;
    ret;
}
)PTX";

// 判据：STS / LDS 都在，且 shared 符号的偏移是立即数 0（单个变量 → 偏移 0）。
void check_shared_lowering(const std::vector<std::string>& got) {
    bool saw_sts = false;
    bool saw_lds = false;
    bool saw_offset0 = false;
    for (const std::string& line : got) {
        if (line.rfind("STS ", 0) == 0) {
            saw_sts = true;
        }
        if (line.rfind("LDS ", 0) == 0) {
            saw_lds = true;
        }
        if (line.find("IMAD.MOV.U32") != std::string::npos &&
            line.find("0x0") != std::string::npos) {
            saw_offset0 = true;
        }
    }
    CHECK(saw_sts);
    CHECK(saw_lds);
    CHECK(saw_offset0);
}

// 多个 shared 变量：按声明顺序累加（spike/shared-symbol/ 实测：a[512] → 0、b[256] → 0x200）。
// 判据：第二个变量的偏移是 0x200（不是 0）。
void check_shared_multi_offsets() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<6>;
    .reg .b32 %r<4>;
    .shared .align 16 .b8 a[512];
    .shared .align 16 .b8 b[256];

    ld.param.u64 %rd1, [k_param_0];
    mov.u64 %rd2, a;
    mov.u64 %rd3, b;
    mov.u32 %r1, 1;
    st.shared.u32 [%rd2], %r1;
    st.shared.u32 [%rd3], %r1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_200 = false;
    for (const std::string& line : got) {
        if (line.find("0x200") != std::string::npos) {
            saw_200 = true;
        }
    }
    CHECK(saw_200);  // b 的偏移 = 0x200（512）
}

// `bar.sync N` → `BAR.SYNC.DEFER_BLOCKING 0xN`（spike/sass-bar/）。
// 判据：形态断言（BAR.SYNC 出现 + 编号对）+ 真机 u32_bar_e2e（out[0] == 42）。
void check_bar_sync_lowering() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<2>;
    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, 1;
    st.global.u32 [%rd1], %r1;
    bar.sync 0;
    bar.sync 1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw0 = false;
    bool saw1 = false;
    for (const std::string& line : got) {
        if (line == "BAR.SYNC.DEFER_BLOCKING 0x0") {
            saw0 = true;
        }
        if (line == "BAR.SYNC.DEFER_BLOCKING 0x1") {
            saw1 = true;
        }
    }
    CHECK(saw0);
    CHECK(saw1);
}

// 谓词按**实际使用**分配（2026-12-19）：
// LLVM 后端会批量声明 `%p<9>` / `%p<25>`，实际只用几个 —— 按声明数分配会撞
// 「谓词声明超过 6 个」的上限。按实际使用压缩就能过。
// 判据：声明 %p<9>（超限）但只用 2 个 → 能 lower，且谓词号紧凑（P0/P1）。
void check_pred_by_usage() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<4>;
    .reg .pred %p<9>;

    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, 5;
    setp.lt.u32 %p7, %r1, 10;
    @%p7 bra L_skip;
    mov.u32 %r2, 1;
L_skip:
    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    // 只用了 %p7 → 压缩成 P0（不是 P6）
    bool saw_p0 = false;
    for (const std::string& line : got) {
        if (line.rfind("ISETP.LT.U32.AND P0,", 0) == 0) {
            saw_p0 = true;
        }
    }
    CHECK(saw_p0);
}

// 访存地址带偏移：`[%rd1+4]` → 偏移进 `insn.imm`（编码器存原值，不 <<6）。
// 判据：能 lower 且文本是 `[R2.64+0x4]` 形态（不是报「未声明的虚拟寄存器」）。
void check_mem_offset() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<4>;

    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, 7;
    st.global.u32 [%rd1+4], %r1;
    ld.global.u32 %r2, [%rd1+8];
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_stg_off = false;
    bool saw_ldg_off = false;
    for (const std::string& line : got) {
        if (line.find("STG.E") != std::string::npos && line.find("+0x4") != std::string::npos) {
            saw_stg_off = true;
        }
        if (line.find("LDG.E") != std::string::npos && line.find("+0x8") != std::string::npos) {
            saw_ldg_off = true;
        }
    }
    CHECK(saw_stg_off);
    CHECK(saw_ldg_off);
}

// `.u32` shared 标量声明 + **符号名做地址**（2026-12-19）：
//   `.shared .align 4 .u32 s0;` → 偏移 0；`st.shared.u32 [s0], %r` → `STS [RZ.64], Rm`
// 判据：能 lower；STS 出现且地址是 RZ（不是报「不是合法的虚拟寄存器」）。
void check_shared_scalar_sym() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<4>;
    .shared .align 4 .u32 s0;
    .shared .align 4 .u32 s1;

    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, 7;
    st.shared.u32 [s0], %r1;
    add.u32 %r2, %r1, 1;
    st.shared.u32 [s1], %r2;
    ld.shared.u32 %r3, [s0];
    st.global.u32 [%rd1], %r3;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_sts0 = false;
    bool saw_sts4 = false;
    for (const std::string& line : got) {
        if (line.rfind("STS ", 0) == 0 && line.find("[RZ.64]") != std::string::npos) {
            saw_sts0 = true;
        }
        if (line.rfind("STS ", 0) == 0 && line.find("+0x4") != std::string::npos) {
            saw_sts4 = true;  // s1 的偏移 = 4（声明顺序累加）
        }
    }
    CHECK(saw_sts0);
    CHECK(saw_sts4);
}

// struct 参数 + 向量加载（2026-12-19）：
//   `.param .align 4 .b8 k_param_0[12]` → struct 参数（大小 12）
//   `ld.param.u32 %r1, [k_param_0+8]` → 带偏移的 param 读（`c[0x0][0x168]`）
//   `ld.param.v2.u32 {%r2,%r3}, [k_param_0]` → 展开成 2 条 MOV（0x160 / 0x164）
// 判据：偏移与 ptxas 对照一致（0x160 / 0x164 / 0x168）。
void check_struct_param() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .align 16 .b8 k_param_0[12],
    .param .u64 k_param_1
)
{
    .reg .b32 %r<8>;
    .reg .b64 %rd<2>;

    ld.param.u32 %r1, [k_param_0+8];
    ld.param.v2.u32 {%r2, %r3}, [k_param_0];
    ld.param.u64 %rd1, [k_param_1];
    add.u32 %r4, %r2, %r3;
    add.u32 %r5, %r4, %r1;
    st.global.u32 [%rd1], %r5;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_168 = false;
    bool saw_160 = false;
    bool saw_164 = false;
    bool saw_170 = false;
    bool saw_16c = false;
    for (const std::string& line : got) {
        if (line.find("c[0x0][0x168]") != std::string::npos) {
            saw_168 = true;  // k_param_0+8（struct 字段）
        }
        if (line.find("c[0x0][0x160]") != std::string::npos) {
            saw_160 = true;  // v2 的第 1 个
        }
        if (line.find("c[0x0][0x164]") != std::string::npos) {
            saw_164 = true;  // v2 的第 2 个
        }
        if (line.find("c[0x0][0x170]") != std::string::npos) {
            saw_170 = true;  // k_param_1 的低半（.align 16 对齐）
        }
        if (line.find("c[0x0][0x16c]") != std::string::npos) {
            saw_16c = true;  // 不该出现（未对齐的偏移）
        }
    }
    CHECK(saw_168);
    CHECK(saw_160);
    CHECK(saw_164);
    CHECK(saw_170);
    CHECK(!saw_16c);  // 对齐写错时 0x16c 会出现 —— 这条钉住「必须对齐」
}

// 谓词按生命期复用（2026-12-19）：
// LLVM 后端声明 `%p<9>` / `%p<25>`，实际用到 7–14 个 —— 谓词池只有 P0..P5 六个
// （P6 留给 64 位加法的进位、P7 是 PT）。**按生命期复用**（死掉的号给下一个）才装得下。
// 判据：声明 `%p<9>` 用 8 个短命谓词 → 能 lower，且物理谓词号**复用**（不超 P5）。
void check_pred_reuse() {
    // 8 个谓词，每个都是 `setp ... %pN; @%pN bra L;`（短命）
    std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<4>;
    .reg .pred %p<9>;

    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, 5;
)PTX";
    for (int i = 1; i <= 8; ++i) {
        ptx +=
            "    setp.lt.u32 %p" + std::to_string(i) + ", %r1, " + std::to_string(i + 10) + ";\n";
        ptx += "    @%p" + std::to_string(i) + " bra L_skip" + std::to_string(i) + ";\n";
        ptx += "L_skip" + std::to_string(i) + ":\n";
    }
    ptx += R"PTX(    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    // 物理谓词号必须都 <= P5（P6 留给进位、P7 是 PT）—— 8 个谓词复用 6 个号
    int max_pred = -1;
    for (const std::string& line : got) {
        const std::size_t p = line.find("ISETP");
        if (p == std::string::npos) {
            continue;
        }
        const std::size_t pn = line.find(" P", p);
        if (pn != std::string::npos && pn + 2 < line.size() && line[pn + 2] >= '0' &&
            line[pn + 2] <= '9') {
            const int n = line[pn + 2] - '0';
            if (n > max_pred) {
                max_pred = n;
            }
        }
    }
    CHECK(max_pred >= 0);
    CHECK(max_pred <= 5);  // 8 个谓词 → 复用后物理号不超过 P5
}

// local 空间（2026-12-19）：`.local` + `%SPL` + `st.local` / `ld.local`。
//   `mov.u64 %SPL, __local_depot0` → 栈帧分配 `IADD3 R1, R1, -<size>, RZ`
//     （size 向上对齐 8；实测 ptxas：4→8、12→16、36→40、64→64）
//   `st.local.u32 [%rd2], %r1` → `STL [Rn], Rm`
//   `ld.local.u32 %r2, [%rd2]` → `LDL Rd, [Rn]`
// 判据：栈帧的立即数（-16 = 0xfffffff0）+ STL/LDL 都出现。
void check_local_spl() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0,
    .param .u32 k_param_1
)
{
    .local .align 4 .b8 __local_depot0[16];
    .reg .b64 %SPL;
    .reg .b64 %rd<3>;
    .reg .b32 %r<4>;

    mov.u64 %SPL, __local_depot0;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    add.u64 %rd2, %SPL, 0;
    st.local.u32 [%rd2], %r1;
    ld.local.u32 %r2, [%rd2];
    st.global.u32 [%rd1], %r2;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_frame = false;
    bool saw_stl = false;
    bool saw_ldl = false;
    for (const std::string& line : got) {
        if (line.find("0xfffffff0") != std::string::npos) {
            saw_frame = true;  // IADD3 R1, R1, -0x10 = 栈帧分配
        }
        if (line.rfind("STL ", 0) == 0) {
            saw_stl = true;
        }
        if (line.rfind("LDL ", 0) == 0) {
            saw_ldl = true;
        }
    }
    CHECK(saw_frame);
    CHECK(saw_stl);
    CHECK(saw_ldl);
}

// `mad.lo.s32 d, a, b, c` → `IMAD Rd, Ra, Rb, Rc`（2026-12-19）：
//   Rd = w0.byte2、Ra = w0.byte3、Rb = w1、Rc = w2 低字节；
//   Rb 是寄存器 → opcode 0x7224（与 IMAD.MOV.U32 同一档）；Rb 是立即数 → 0x7824
//   （**不能**用 0x7424：那个 opcode 不接受非 RZ 的 Ra/Rc）；w2 带 0x200（signed）。
// 判据：输出里有 "IMAD R?, R?, R?, R?"（all-reg）与 "IMAD R?, R?, 0x.., R?"（imm 乘数）。
void check_mad() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<6>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    add.s32 %r2, %r1, 1;
    add.s32 %r3, %r1, 2;
    mad.lo.s32 %r4, %r2, %r3, %r1;
    mad.lo.s32 %r5, %r2, 10, %r1;
    st.global.u32 [%rd1], %r4;
    st.global.u32 [%rd1+4], %r5;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_reg = false;
    bool saw_imm = false;
    for (const std::string& line : got) {
        if (line.rfind("IMAD ", 0) != 0) {
            continue;
        }
        if (line.find("0x") != std::string::npos) {
            saw_imm = true;
        } else {
            saw_reg = true;
        }
    }
    CHECK(saw_reg);
    CHECK(saw_imm);
}

// `cvt.rn.f32.s32/u32` → `I2F Rd, Rs` / `I2F.U32 Rd, Rs`（2026-12-19）：
//   dst = w0.byte2、**源在 w1**、w0.byte3 恒 0；w2 = 0x00201000 | (signed << 10)。
// 判据（形态档）：输出里必须同时有 `I2F <dst>, <src>` 与 `I2F.U32 <dst>, <src>`，
// 且**源寄存器 = 装参数的那个寄存器**（写错字段会变成 RZ 或别的号）。
void check_cvt() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<4>;
    .reg .f32 %f<4>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    cvt.rn.f32.s32 %f1, %r1;
    cvt.rn.f32.u32 %f2, %r1;
    add.f32 %f3, %f1, %f2;
    st.global.f32 [%rd1], %f3;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    std::string param_reg;
    for (const std::string& line : got) {
        // `IMAD.MOV.U32 R4, RZ, RZ, c[0x0][0x168]` —— 取装载参数的目的寄存器
        const std::size_t off = line.find("c[0x0][0x168]");
        if (off != std::string::npos && line.rfind("IMAD.MOV.U32 ", 0) == 0) {
            param_reg = line.substr(13, line.find(',', 13) - 13);
        }
    }
    CHECK(!param_reg.empty());
    bool saw_signed = false;
    bool saw_unsigned = false;
    for (const std::string& line : got) {
        if (line.rfind("I2F ", 0) == 0 && line.find(", " + param_reg) != std::string::npos) {
            saw_signed = true;
        }
        if (line.rfind("I2F.U32 ", 0) == 0 && line.find(", " + param_reg) != std::string::npos) {
            saw_unsigned = true;
        }
    }
    CHECK(saw_signed);
    CHECK(saw_unsigned);
}

// `fma.rn.f32` → `FFMA Rd, Ra, Rb, Rc`（2026-12-20，spike/ffma/）：四操作数，
// 与 IMAD 同构（Rd=w0.byte2、Ra=w0.byte3、Rb=w1、Rc=w2 低字节）。
// 判据（形态档）：寄存器源那行是 `FFMA Rd, Ra, Rb, Rc`（**四个操作数**），
// 立即数源那行第三个操作数是 `0x40000000`（浮点位模式原样，没被换算成 2.0）。
// 两行都要有 —— 只认一行会漏掉 Rb 走 w1 的那半条路径。
void check_fma() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .f32 k_param_1, .param .f32 k_param_2)
{
    .reg .b64 %rd<2>;
    .reg .f32 %f<6>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.f32 %f1, [k_param_1];
    ld.param.f32 %f2, [k_param_2];
    fma.rn.f32 %f3, %f1, %f2, %f1;
    fma.rn.f32 %f4, %f2, 0f40000000, %f3;
    st.global.f32 [%rd1], %f4;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    int n_ffma = 0;
    bool saw_imm = false;
    for (const std::string& line : got) {
        if (line.rfind("FFMA ", 0) != 0) {
            continue;
        }
        ++n_ffma;
        if (line.find(", 0x40000000, ") != std::string::npos) {
            saw_imm = true;
            continue;
        }
        // 寄存器源那行：必须正好四个操作数（Rd, Ra, Rb, Rc）。
        const std::size_t sp = line.find(' ');
        CHECK_EQ(static_cast<long long>(split_by_comma(line.substr(sp + 1)).size()), 4LL);
    }
    CHECK_EQ(static_cast<long long>(n_ffma), 2LL);
    CHECK(saw_imm);
}

// `selp.b32|u32|f32 d, a, b, %p` → `SEL Rd, Ra, Rb, Pn`（`selp.f32` → FSEL）
// （2026-12-21，spike/selp/）。判据（形态档）：
//   ① 输出里同时有 SEL 与 FSEL（b32/u32 vs f32 走两个 opcode）；
//   ② 每行**第四个操作数是 `Pn` 或 `!Pn`**（谓词在 w2 的 bit23..25 —— 漏了它
//      就变成「永远选 Rb」）；
//   ③ 「a 是立即数、b 是寄存器」那行必须**换位 + 取反**（`!Pn`）——
//      不换位的话 Ra 槽放不了立即数，字节会错位；
//   ④ 「两个源都是立即数」那种会多出一条 `IMAD.MOV.U32`（把 a 先搬进 Rd）。
void check_selp() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<8>;
    .reg .f32 %f<4>;
    .reg .pred %p<4>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    setp.gt.s32 %p1, %r1, 5;
    selp.b32 %r2, %r1, 7, %p1;
    selp.u32 %r3, 9, %r1, %p1;
    selp.f32 %f1, 0f3FC00000, 0fC0200000, %p1;
    add.s32 %r4, %r2, %r3;
    st.global.u32 [%rd1], %r4;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    int n_sel = 0;
    int n_fsel = 0;
    bool saw_negated = false;
    bool saw_mov = false;
    for (const std::string& line : got) {
        if (line.rfind("IMAD.MOV.U32 ", 0) == 0) {
            saw_mov = true;
        }
        const bool fsel = line.rfind("FSEL ", 0) == 0;
        if (!fsel && line.rfind("SEL ", 0) != 0) {
            continue;
        }
        const std::size_t sp = line.find(' ');
        const std::vector<std::string> ops = split_by_comma(line.substr(sp + 1));
        CHECK_EQ(static_cast<long long>(ops.size()), 4LL);
        const std::string pred = trim_spaces(ops[3]);
        CHECK(pred.rfind("!P", 0) == 0 || pred.rfind("P", 0) == 0);  // 谓词必须落地
        if (pred[0] == '!') {
            saw_negated = true;
        }
        if (fsel) {
            ++n_fsel;
        } else {
            ++n_sel;
        }
    }
    CHECK_EQ(static_cast<long long>(n_sel), 2LL);
    CHECK_EQ(static_cast<long long>(n_fsel), 1LL);
    CHECK(saw_negated);  // 「a 是立即数」那行换位 + 取反
    CHECK(saw_mov);      // 「两个源都是立即数」→ 先搬进 Rd
}

// `sub.s64`（2026-12-21，spike/sub64/）：两条 —— 低半 `-Rb`（取反 + 进位出），
// 高半 `~Rb`（**按位非**）+ 进位进。判据：文本上低半有 `-R`、高半有 `~R`，
// 两条都写 P6（kCarryPred），且目的/源是成对的（+1）。
const char* kSub64 = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0,
    .param .u32 k_param_1
)
{
    .reg .b64 %rd<5>;
    .reg .b32 %r<3>;

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    mul.wide.u32 %rd2, %r1, 1;
    add.s64 %rd3, %rd1, %rd2;
    sub.s64 %rd4, %rd3, %rd2;
    mov.u32 %r2, 42;
    st.global.u32 [%rd4], %r2;
    ret;
}
)PTX";

// 64 位减法两条的判据（形态档）：低半 `-R`、高半 `~R`、都用 P6、目的成对。
void check_sub64(const std::vector<std::string>& got) {
    bool saw_lo = false;
    bool saw_hi = false;
    for (const std::string& line : got) {
        if (line.rfind("IADD3 R", 0) == 0 && line.find(", P6, ") != std::string::npos &&
            line.find(", -R") != std::string::npos) {
            saw_lo = true;
        }
        if (line.rfind("IADD3.X R", 0) == 0 && line.find(", ~R") != std::string::npos &&
            line.find("P6, !PT") != std::string::npos) {
            saw_hi = true;
        }
    }
    CHECK(saw_lo);  // 低半：取反（借位）
    CHECK(saw_hi);  // 高半：**按位非**（不是取反）
}

// `shr.u64`（2026-12-21，spike/shr64/）：位移量 1..31 用两条 SHF（低半 funnel、高半 `.HI`），
// 位移量 32 是**搬字**（SHF 的位移量只有 5 位，32 会被当成 0）。
const char* kShr64 = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(
    .param .u64 k_param_0,
    .param .u32 k_param_1
)
{
    .reg .b64 %rd<6>;
    .reg .b32 %r<3>;

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    mul.wide.u32 %rd2, %r1, 16;
    shr.u64 %rd3, %rd2, 2;
    shr.u64 %rd4, %rd3, 32;
    add.s64 %rd5, %rd3, %rd4;
    st.global.u32 [%rd1], %rd5;
    ret;
}
)PTX";

// shr.u64 的判据（形态档）：位移 2 → `SHF.R.U64`（byte3 是寄存器）+ `SHF.R.U32.HI`；
// 位移 32 → 两条 `IMAD.MOV.U32`（搬字），**不能**出现位移量 32 的 SHF。
void check_shr64(const std::vector<std::string>& got) {
    bool saw_u64 = false;
    bool saw_hi = false;
    bool saw_mov = false;
    for (const std::string& line : got) {
        if (line.rfind("SHF.R.U64 ", 0) == 0) {
            saw_u64 = true;
            CHECK(line.find(", RZ, ") == std::string::npos);  // byte3 是 Ra，不是 RZ
            CHECK(line.find("0x2,") != std::string::npos);
        }
        if (line.rfind("SHF.R.U32.HI ", 0) == 0) {
            saw_hi = true;
            CHECK(line.find("0x20,") == std::string::npos);  // 位移 32 不许喂给 SHF
        }
        if (line.rfind("IMAD.MOV.U32 ", 0) == 0) {
            saw_mov = true;
        }
    }
    CHECK(saw_u64);
    CHECK(saw_hi);
    CHECK(saw_mov);  // 位移 32 那条是搬字
}

// `neg.s64`（= 0 - a）：与 sub.s64 同形，第一源 RZ。
const char* kNeg64 = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<4>;
    .reg .b32 %r<3>;

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    mul.wide.u32 %rd2, %r1, 1;
    neg.s64 %rd3, %rd2;
    st.global.u32 [%rd1], %rd3;
    ret;
}
)PTX";

void check_neg64(const std::vector<std::string>& got) {
    bool saw_lo = false;
    bool saw_hi = false;
    for (const std::string& line : got) {
        if (line.rfind("IADD3 R", 0) == 0 && line.find(", P6, RZ, -R") != std::string::npos) {
            saw_lo = true;
        }
        if (line.rfind("IADD3.X R", 0) == 0 && line.find(", RZ, ~R") != std::string::npos &&
            line.find("P6, !PT") != std::string::npos) {
            saw_hi = true;
        }
    }
    CHECK(saw_lo);
    CHECK(saw_hi);
}

// `cvt.*.f32.f32` → `FRND`（2026-12-21，spike/frnd/）；`setp.*.f32` **必须报错**
// （它是 FSETP，不是 ISETP —— 早先按整数编是静默错值，2026-12-21 起改成明确拒绝）。
// 判据（形态档）：FRND 四种舍入名都出现、源不是 RZ；setp.gt.f32 得报错且文案提 FSETP。
void check_frnd() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .f32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .f32 %f<8>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.f32 %f1, [k_param_1];
    cvt.rzi.f32.f32 %f2, %f1;
    cvt.rni.f32.f32 %f3, %f1;
    cvt.rmi.f32.f32 %f4, %f1;
    cvt.rpi.f32.f32 %f5, %f1;
    add.f32 %f6, %f2, %f3;
    add.f32 %f6, %f6, %f4;
    add.f32 %f6, %f6, %f5;
    st.global.f32 [%rd1], %f6;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    int n = 0;
    bool saw_trunc = false;
    bool saw_floor = false;
    bool saw_ceil = false;
    bool saw_rni = false;
    for (const std::string& line : got) {
        if (line.rfind("FRND", 0) != 0) {
            continue;
        }
        ++n;
        CHECK(line.find(", RZ") == std::string::npos);  // 源在 w1，不能是 RZ
        saw_trunc = saw_trunc || line.find(".TRUNC ") != std::string::npos;
        saw_floor = saw_floor || line.find(".FLOOR ") != std::string::npos;
        saw_ceil = saw_ceil || line.find(".CEIL ") != std::string::npos;
        saw_rni = saw_rni || line.rfind("FRND ", 0) == 0;
    }
    CHECK_EQ(static_cast<long long>(n), 4LL);
    CHECK(saw_trunc);
    CHECK(saw_floor);
    CHECK(saw_ceil);
    CHECK(saw_rni);

    // `setp.*.f32` 是 **FSETP**（不是 ISETP —— 按整数编是静默错值：
    // -1.0f 的位模式 0xBF800000 当无符号比会「大于 0」）。
    const std::string ptx_bad = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .f32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .f32 %f<4>;
    .reg .pred %p<2>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.f32 %f1, [k_param_1];
    setp.gt.f32 %p1, %f1, %f1;
    selp.f32 %f2, %f1, %f1, %p1;
    st.global.f32 [%rd1], %f2;
    ret;
}
)PTX";
    const std::vector<std::string> bad = lower_to_text(ptx_bad);
    CHECK(!bad.empty());
    CHECK(bad[0].find("<ERROR>") != 0);
    bool saw_fsetp = false;
    bool saw_isetp = false;
    for (const std::string& line : bad) {
        if (line.rfind("FSETP.GT.AND ", 0) == 0) {
            saw_fsetp = true;
        }
        if (line.rfind("ISETP", 0) == 0) {
            saw_isetp = true;  // 浮点比较**不能**落成整数 ISETP
        }
    }
    CHECK(saw_fsetp);
    CHECK(!saw_isetp);
}

// `cvt.*.f32` → `F2I`（2026-12-21，spike/f2i/）与 `cvt.{u64.u32,s64.s32}`（spike/cvt64/）。
// 判据（形态档）：
//   ① F2I 四种舍入名都要出现（TRUNC / FLOOR / CEIL / 无后缀的 rni），且**源不是 RZ**
//      （源在 w1 —— 写成 byte3 就成 RZ 了）；
//   ② cvt.u64.u32 的第二条是 `IMAD.MOV.U32 …, RZ`（高半 = 0）；
//      cvt.s64.s32 的第二条是 `SHF.R.S32.HI …, RZ, 0x1f, …`（高半 = 符号位）。
void check_cvt_more() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<4>;
    .reg .b32 %r<8>;
    .reg .f32 %f<2>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    mov.b32 %f1, %r1;
    cvt.rzi.s32.f32 %r2, %f1;
    cvt.rmi.s32.f32 %r3, %f1;
    cvt.rpi.s32.f32 %r4, %f1;
    cvt.rni.s32.f32 %r5, %f1;
    // 两个 64 位结果用 `add.s64` 合起来、再当**地址**用（ctxas 没有 st.global.u64）。
    cvt.u64.u32 %rd2, %r5;
    cvt.s64.s32 %rd3, %r5;
    add.s64 %rd4, %rd2, %rd3;
    st.global.u32 [%rd4], %r5;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    int n_f2i = 0;
    bool saw_trunc = false;
    bool saw_floor = false;
    bool saw_ceil = false;
    bool saw_rni = false;
    bool saw_hi_zero = false;
    bool saw_hi_sign = false;
    for (const std::string& line : got) {
        if (line.rfind("F2I", 0) == 0) {
            ++n_f2i;
            CHECK(line.find(", RZ") == std::string::npos);  // 源不能是 RZ
            saw_trunc = saw_trunc || line.find(".TRUNC.") != std::string::npos;
            saw_floor = saw_floor || line.find(".FLOOR.") != std::string::npos;
            saw_ceil = saw_ceil || line.find(".CEIL.") != std::string::npos;
            saw_rni = saw_rni || line.find("F2I.NTZ ") == 0;
        }
        if (line.rfind("SHF.R.S32.HI ", 0) == 0 && line.find(", RZ, 0x1f, ") != std::string::npos) {
            saw_hi_sign = true;
        }
        if (line.rfind("IMAD.MOV.U32 ", 0) == 0 && line.size() >= 2 &&
            line.compare(line.size() - 2, 2, "RZ") == 0) {
            saw_hi_zero = true;
        }
    }
    CHECK_EQ(static_cast<long long>(n_f2i), 4LL);
    CHECK(saw_trunc);
    CHECK(saw_floor);
    CHECK(saw_ceil);
    CHECK(saw_rni);
    CHECK(saw_hi_zero);
    CHECK(saw_hi_sign);
}

// `prmt.b32` → `PRMT Rd, Ra, <sel>, Rb` 与 `shf.l|r.wrap.b32` → `SHF.L.W.U32.HI` /
// `SHF.R.W.U32`（2026-12-21，spike/prmt/ + spike/shfwrap/）。判据（形态档）：
//   ① PRMT 行有**四个操作数**、第 3 个是选择子（立即数那行是 `0x5410`）；
//   ② SHF 的 `.W` 两行要同时出现 `SHF.L.W.U32.HI` 与 `SHF.R.W.U32`，
//      且**第 2 个操作数是寄存器**（shr 那边第 2 个恒 RZ —— 布局不同，写错就成 RZ）。
void check_prmt_shf() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<8>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    prmt.b32 %r2, %r1, %r1, 0x5410;
    prmt.b32 %r3, %r1, %r2, %r1;
    shf.l.wrap.b32 %r4, %r1, %r2, 4;
    shf.r.wrap.b32 %r5, %r1, %r2, %r1;
    add.s32 %r6, %r2, %r3;
    st.global.u32 [%rd1], %r6;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    int n_prmt = 0;
    int n_lw = 0;
    int n_rw = 0;
    bool saw_sel_imm = false;
    for (const std::string& line : got) {
        const std::size_t sp = line.find(' ');
        if (sp == std::string::npos) {
            continue;
        }
        const std::vector<std::string> ops = split_by_comma(line.substr(sp + 1));
        if (line.rfind("PRMT ", 0) == 0) {
            ++n_prmt;
            CHECK_EQ(static_cast<long long>(ops.size()), 4LL);
            if (line.find(", 0x5410, ") != std::string::npos) {
                saw_sel_imm = true;
            }
            continue;
        }
        if (line.rfind("SHF.L.W.U32.HI ", 0) == 0 || line.rfind("SHF.R.W.U32 ", 0) == 0) {
            CHECK_EQ(static_cast<long long>(ops.size()), 4LL);
            CHECK(trim_spaces(ops[1]).rfind("RZ", 0) != 0);  // `.W` 档第 2 个是数据字，不是 RZ
            if (line.rfind("SHF.L.W.U32.HI ", 0) == 0) {
                ++n_lw;
            } else {
                ++n_rw;
            }
        }
    }
    CHECK_EQ(static_cast<long long>(n_prmt), 2LL);
    CHECK_EQ(static_cast<long long>(n_lw), 1LL);
    CHECK_EQ(static_cast<long long>(n_rw), 1LL);
    CHECK(saw_sel_imm);
}

// `mul.lo.s32` → `IMAD Rd, Ra, Rb|imm, RZ`（2026-12-21，spike/mullo/）—— 与 `mad.lo.s32`
// 同一条 IMAD，第三源恒 RZ（w2 低字节 0xff）。判据：两行 IMAD 的**第四个操作数是 RZ**
// （mad 那边第四个是寄存器；写成 mad 的形态就漏了「第三源 = RZ」这半条）。
void check_mul_lo() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<6>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    mul.lo.s32 %r2, %r1, 7;
    add.s32 %r3, %r1, 1;
    mul.lo.s32 %r4, %r3, %r1;
    add.s32 %r5, %r2, %r4;
    st.global.u32 [%rd1], %r5;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    int n_imad = 0;
    bool saw_imm = false;
    bool saw_reg = false;
    for (const std::string& line : got) {
        if (line.rfind("IMAD ", 0) != 0) {
            continue;
        }
        const std::size_t sp = line.find(' ');
        const std::vector<std::string> ops = split_by_comma(line.substr(sp + 1));
        CHECK_EQ(static_cast<long long>(ops.size()), 4LL);
        CHECK(trim_spaces(ops[3]) == "RZ");  // 第三源恒 RZ
        ++n_imad;
        if (line.find("0x") != std::string::npos) {
            saw_imm = true;
        } else {
            saw_reg = true;
        }
    }
    CHECK_EQ(static_cast<long long>(n_imad), 2LL);
    CHECK(saw_imm);
    CHECK(saw_reg);
}

// `shr.s32/u32` → `SHF.R.S32.HI` / `SHF.R.U32.HI`（2026-12-20）：
//   dst = w0.byte2、byte3 恒 RZ、位移量在 w1、**被移位的源在 w2 低字节**（打印在最后一个操作数）。
// 判据（形态档）：两条都要有，且**最后一个操作数 = 装参数的那个寄存器**、第三个操作数是位移量。
void check_shr() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<4>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    shr.u32 %r2, %r1, 2;
    shr.s32 %r3, %r1, 2;
    add.s32 %r2, %r2, %r3;
    st.global.u32 [%rd1], %r2;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    std::string param_reg;
    for (const std::string& line : got) {
        if (line.rfind("IMAD.MOV.U32 ", 0) == 0 &&
            line.find("c[0x0][0x168]") != std::string::npos) {
            param_reg = line.substr(13, line.find(',', 13) - 13);
        }
    }
    CHECK(!param_reg.empty());
    bool saw_u32 = false;
    bool saw_s32 = false;
    for (const std::string& line : got) {
        const bool tail_ok =
            line.size() > param_reg.size() &&
            line.compare(line.size() - param_reg.size(), param_reg.size(), param_reg) == 0;
        if (line.rfind("SHF.R.U32.HI ", 0) == 0 && tail_ok &&
            line.find(", RZ, 0x2, ") != std::string::npos) {
            saw_u32 = true;
        }
        if (line.rfind("SHF.R.S32.HI ", 0) == 0 && tail_ok &&
            line.find(", RZ, 0x2, ") != std::string::npos) {
            saw_s32 = true;
        }
    }
    CHECK(saw_u32);
    CHECK(saw_s32);
}

// `max.s32/u32` / `min.s32/u32` → `IMNMX[.U32] Rd, Ra, Rb, !PT|PT`（2026-12-20）：
//   字段与 IADD3 同一套（dst = byte2、Ra = byte3、Rb = w1）；`!PT` = max、`PT` = min。
// 判据（形态档）：max.s32 的寄存器源那条要打 `!PT`；min.u32 的立即数那条要打
// `IMNMX.U32 … 0x7, PT`（**符号位 / max-min 都藏在 w2**，所以两条都要断到）。
void check_imnmx() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<5>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    add.s32 %r2, %r1, 1;
    max.s32 %r3, %r1, %r2;
    min.u32 %r4, %r3, 7;
    st.global.u32 [%rd1], %r4;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_max = false;
    bool saw_min_u32 = false;
    for (const std::string& line : got) {
        if (line.rfind("IMNMX ", 0) == 0 && line.find("!PT") != std::string::npos) {
            saw_max = true;
        }
        if (line.rfind("IMNMX.U32 ", 0) == 0 && line.find("0x7") != std::string::npos &&
            line.size() >= 2 && line.compare(line.size() - 2, 2, "PT") == 0 &&
            line.find("!PT") == std::string::npos) {
            saw_min_u32 = true;
        }
    }
    CHECK(saw_max);
    CHECK(saw_min_u32);
}

// `mov.pred %pX, 0|-1|%pY` → 三条 ISETP（2026-12-20；SASS 没有谓词搬移指令）：
//   0   → `ISETP.NE.U32.AND Px, PT, RZ, RZ, PT`（RZ≠RZ ⇒ 假）
//   -1  → `ISETP.EQ.U32.AND Px, PT, RZ, RZ, PT`（RZ==RZ ⇒ 真）
//   复制 → `ISETP.T.U32.AND  Px, PT, RZ, RZ, Py`（cmp=T 恒真 AND 合并谓词 ⇒ 结果 = Py）
// 判据（形态档）：三条都必须出现（**合并谓词在 w2 的 bit23..25**，文本里就是最后一个操作数）。
void check_mov_pred() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<4>;
    .reg .pred %p<5>;
    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    setp.ne.s32 %p1, %r1, 0;
    mov.pred %p2, 0;
    mov.pred %p3, -1;
    mov.pred %p4, %p1;
    mov.u32 %r2, 1;
    @%p2 bra L1;
    add.u32 %r2, %r2, 10;
L1:
    @%p3 bra L2;
    add.u32 %r2, %r2, 100;
L2:
    @%p4 bra L3;
    add.u32 %r2, %r2, 1000;
L3:
    st.global.u32 [%rd1], %r2;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_false = false;
    bool saw_true = false;
    bool saw_copy = false;
    for (const std::string& line : got) {
        if (line.rfind("ISETP.", 0) != 0) {
            continue;
        }
        if (line.find("RZ, RZ, PT") != std::string::npos) {
            if (line.find("ISETP.NE.") == 0) {
                saw_false = true;
            }
            if (line.find("ISETP.EQ.") == 0) {
                saw_true = true;
            }
        }
        if (line.find("ISETP.T.") == 0 && line.find("RZ, RZ, P") != std::string::npos &&
            line.find("RZ, RZ, PT") == std::string::npos) {
            saw_copy = true;  // 合并谓词不是 PT → 复制那条
        }
    }
    CHECK(saw_false);
    CHECK(saw_true);
    CHECK(saw_copy);
}

// 参数布局：`(.u32, .u64, .u32)` → 0x160 / **0x168** / 0x170（ptxas 实测）。
// ⚠️ 这条是 2026-12-20 修的**静默错值**：统一之前 lower 只在写了 `.align` 才对齐，
//    于是 u64 落到 0x164。hacc 的 `e2e_byte_perm_funnel.ptx` 就是这种次序。
void check_param_offsets() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u32 k_param_0, .param .u64 k_param_1, .param .u32 k_param_2)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<4>;
    ld.param.u32 %r1, [k_param_0];
    ld.param.u64 %rd1, [k_param_1];
    ld.param.u32 %r2, [k_param_2];
    st.global.u32 [%rd1], %r1;
    st.global.u32 [%rd1+4], %r2;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_u64 = false;
    bool saw_c = false;
    bool saw_bad = false;
    for (const std::string& line : got) {
        if (line.find("c[0x0][0x168]") != std::string::npos) {
            saw_u64 = true;  // 第 2 个参数（u64）按 8 对齐
        }
        if (line.find("c[0x0][0x170]") != std::string::npos) {
            saw_c = true;  // 8 字节之后是 0x170
        }
        if (line.find("c[0x0][0x164]") != std::string::npos) {
            saw_bad = true;  // 老错法：u64 落在 0x164
        }
    }
    CHECK(saw_u64);
    CHECK(saw_c);
    CHECK(!saw_bad);
}

// 块语句 `{ … }`：语句切分复用 `ptx/statement` 之后，报错应该指向**块里的第一条指令**
// （`st.param`），而不是 `不支持的语句：{`。
// ⚠️ 那条假报错让 3 个 device-call 产物看起来「卡在块语法上」—— 实际卡的是块里的
//    `st.param` / `call.uni`。这里把这件事钉住。
void check_block_statement() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<2>;
    ld.param.u64 %rd1, [k_param_0];
    {
    .param .b32 param0;
    st.param.b32 [param0+0], %r1;
    }
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") == 0);
    CHECK(got[0].find("st.param") != std::string::npos);  // 指向块里的指令
    CHECK(got[0].find("：{") == std::string::npos);       // 不是「语句头是 `{`」
}

// 全局变量做地址（2026-12-22，`spike/cubin-global/`）—— **以前是明确报错，现在真做**：
// `mov.u64 %rd, g_cnt` → `MOV Rd, c[0x4][槽*8]` + `IMAD.MOV.U32 Rd+1, RZ, RZ, c[0x4][槽*8+4]`
// （地址槽按声明顺序；`c[0x4]` 与 `c[0x0]` 同 opcode，只差 w1 的 bank 字节）。
// 判据要**同时**命中「低半在 c[0x4][0x0]、高半在 c[0x4][0x4]、且是相邻的寄存器对」
// —— 只断「出现了 c[0x4]」抓不到「高半没发 / 发到同一个寄存器」。
void check_global_symbol_lowered() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .global .align 4 .u32 g_cnt = 7;

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<3>;
    .reg .b32 %r<3>;
    ld.param.u64 %rd1, [k_param_0];
    mov.u64 %rd2, g_cnt;
    ld.global.u32 %r1, [%rd2];
    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    int lo = -1;
    int hi = -1;
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (got[i].find("MOV R") != std::string::npos &&
            got[i].find("c[0x4][0x0]") != std::string::npos) {
            lo = static_cast<int>(i);
        }
        if (got[i].find("IMAD.MOV.U32") != std::string::npos &&
            got[i].find("c[0x4][0x4]") != std::string::npos) {
            hi = static_cast<int>(i);
        }
    }
    CHECK(lo >= 0);       // 低 32 位地址
    CHECK(hi >= 0);       // 高 32 位地址
    CHECK(hi == lo + 1);  // 两条相邻（中间插别的就是把高半弄丢了）
    // 寄存器对：低半的 `R<n>` 与高半的 `R<n+1>`（`IMAD.MOV.U32 R5, RZ, RZ, c[0x4][0x4]`）
    const std::size_t at = got[static_cast<std::size_t>(lo)].find("MOV R");
    const int lo_reg = std::atoi(got[static_cast<std::size_t>(lo)].c_str() + at + 5);
    const std::size_t at2 = got[static_cast<std::size_t>(hi)].find("IMAD.MOV.U32 R");
    const int hi_reg = std::atoi(got[static_cast<std::size_t>(hi)].c_str() + at2 + 14);
    CHECK(hi_reg == lo_reg + 1);
}

// 「符号直接做地址」（`ld.global.u32 %r, [g_cnt]` / `st.global.u32 [g_cnt], %r`）——
// 2026-12-22：token 级改写成 `mov.u64 %gq1, g_cnt; ld ... [%gq1];`，所以产物里
// 必须能看到 **c[0x4] 的地址装载** + **访存** + 一个**自己声明的 vreg**（`%gq1`）。
// 判据三条同时成立：出现 `c[0x4][0x0]`、出现 `LDG.E`、出现 `STG.E`。
void check_global_symbol_address() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .global .align 4 .u32 g_cnt = 7;

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<3>;
    ld.param.u64 %rd1, [k_param_0];
    ld.global.u32 %r1, [g_cnt];
    st.global.u32 [g_cnt], %r1;
    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_addr = false;
    bool saw_ldg = false;
    bool saw_stg = false;
    for (const std::string& line : got) {
        saw_addr = saw_addr || line.find("c[0x4][0x0]") != std::string::npos;
        saw_ldg = saw_ldg || line.find("LDG.E") != std::string::npos;
        saw_stg = saw_stg || line.find("STG.E") != std::string::npos;
    }
    CHECK(saw_addr);
    CHECK(saw_ldg);
    CHECK(saw_stg);
}

// `.const` 变量（`ld.const.f32 %f1, [c_scale]`）→ `MOV Rd, c[0x3][0]`：
// `.nv.constant3` 里的偏移（按声明顺序、按 align 对齐），**不是** `c[0x0]` 也不是 `c[0x4]`。
void check_ld_const() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .const .align 4 .f32 c_scale;

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .f32 %f<3>;
    ld.param.u64 %rd1, [k_param_0];
    ld.const.f32 %f1, [c_scale];
    st.global.f32 [%rd1], %f1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_const = false;
    for (const std::string& line : got) {
        saw_const = saw_const || line.find("c[0x3][0x0]") != std::string::npos;
    }
    CHECK(saw_const);
}

// `%pin<K>` = **钉死的物理寄存器** R<K-1>（device call ABI 的形参 / 返回值 / 返回地址用，
// 见 spike/call/README.md）。用 `%pin3`（→ **R2**，正是分配器 `kFirstReg` 起会发的第一个号）：
// 判据两条：① 它真的落在 R2（`IADD3 R2, …`）；② **别的 vreg 不会抢到 R2** ——
// 没预占的话 `ld.param` 的低半就会拿 R2（`MOV R2, c[0x0][0x160]`）。
// 只断①抓不到「抢号」那一半（第一版就是这么漏的：注入「不预占」测试照样绿）。
void check_pinned_reg() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .b32 %pin3;
    .reg .b32 %r<3>;
    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, 7;
    add.u32 %pin3, %r1, 1;
    st.global.u32 [%rd1], %pin3;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool pin_landed = false;
    bool others_keep_off_r2 = true;
    for (const std::string& line : got) {
        if (line.rfind("IADD3 R2,", 0) == 0) {
            pin_landed = true;  // `%pin3` → R2
            continue;
        }
        if (line.find(" R2,") != std::string::npos) {
            others_keep_off_r2 = false;  // 别的 vreg 抢到了 R2
        }
    }
    CHECK(pin_landed);
    CHECK(others_keep_off_r2);
}

// device call ABI 的**合成语句**（`call.abi <标签>` / `ret.abi <标签>`）：PTX 里没有，
// 是 ABI 预处理（还没写）会造出来的。这里直接喂合成语句，钉住：
//   ① `call.abi` → `CALL.REL.NOINC <imm>`（w1 由标签回填 —— 与 BRA 同一套 `delta*16-16`）；
//   ② `ret.abi`  → `RET.REL.NODEC R2, <imm>`（返回地址寄存器固定 **R2**，同 ptxas -O0）。
void check_call_ret_abi() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
$L_k:
    .reg .b64 %rd<2>;
    .reg .b32 %pin4;
    .reg .b32 %r<3>;
    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %pin4, 0;
    call.abi $L_add2;
    st.global.u32 [%rd1], %r2;
    ret;
$L_add2:
    mov.u32 %r2, 7;
    ret.abi $L_k;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_call = false;
    bool saw_ret = false;
    for (const std::string& line : got) {
        saw_call = saw_call || line.rfind("CALL.REL.NOINC ", 0) == 0;
        saw_ret = saw_ret || line.rfind("RET.REL.NODEC R2, ", 0) == 0;
    }
    CHECK(saw_call);
    CHECK(saw_ret);
}

// device call **真 ABI**（`device_call_abi.cpp`）：callee 里有分支 → 内联（只吃直线）不行，
// 走 ABI：callseq 改写成 `%pinK` + `call.abi`/`ret.abi`，callee 的体接在 entry 尾。
// 判据（形态）：`CALL.REL.NOINC` 与 `RET.REL.NODEC R2, …` 都要出现，且**调用点前后的
// 形参/回值都走 R0/R2**（`= R0` / `= R2` 的 MOV），callee 里的分支也得还在（ISETP）。
void check_device_call_abi() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_80
.address_size 64
.visible .func (.param .b32 func_retval0) add2(.param .b32 add2_param_0, .param .b32 add2_param_1)
{
    .reg .b32 %r<5>;
    .reg .pred %p<2>;
    ld.param.u32 %r1, [add2_param_0];
    ld.param.u32 %r2, [add2_param_1];
    add.s32 %r3, %r1, %r2;
    setp.lt.u32 %p1, %r3, 20;
    @%p1 bra $L_a;
    mov.u32 %r3, 0;
$L_a:
    st.param.b32 [func_retval0+0], %r3;
    ret;
}
.visible .entry k(.param .u64 p, .param .u32 n)
{
    .reg .b32 %r<6>;
    .reg .b64 %rd<2>;
    ld.param.u64 %rd1, [p];
    ld.param.u32 %r1, [n];
    {
        .param .b32 param0;
        st.param.b32 [param0+0], %r1;
        .param .b32 param1;
        st.param.b32 [param1+0], 1;
        .param .b32 retval0;
        call.uni (retval0), add2, (param0, param1);
        ld.param.b32 %r2, [retval0+0];
    }
    st.global.u32 [%rd1], %r2;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_call = false;
    bool saw_ret = false;
    bool saw_isetp = false;
    for (const std::string& line : got) {
        saw_call = saw_call || line.rfind("CALL.REL.NOINC ", 0) == 0;
        saw_ret = saw_ret || line.rfind("RET.REL.NODEC R2, ", 0) == 0;
        saw_isetp = saw_isetp || line.rfind("ISETP", 0) == 0;
    }
    CHECK(saw_call);
    CHECK(saw_ret);
    CHECK(saw_isetp);  // callee 的体真的接进来了（不只是 call 那一条）

    // 返回地址 = **绝对 in-text 偏移** = CALL 的下一条的 pc（ptxas -O0 就是 `MOV R2, 0x40`）。
    // 它在 CALL 的前一条（`retaddr.abi %pin4` → IMAD.MOV.U32 R3, RZ, RZ, <imm>）。
    std::size_t call_at = got.size();
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (got[i].rfind("CALL.REL.NOINC ", 0) == 0) {
            call_at = i;
            break;
        }
    }
    CHECK(call_at > 0 && call_at < got.size());
    const std::string& prev = got[call_at - 1];
    const std::size_t comma = prev.rfind(", ");
    CHECK(comma != std::string::npos);
    char want[16];
    std::snprintf(want, sizeof want, "0x%zx", (call_at + 1) * 16);
    CHECK(prev.substr(comma + 2) == want);

    // RET 前必须**先清 R3**（`mov.b32 %pin4, 0` → `IMAD.MOV.U32 R3, RZ, RZ, 0x0`）——
    // 真机实测（2026-12-22，4060/sm_89）：不清就 RET 会 trap（sanitizer: Invalid PC at RET）。
    // 顺序也钉住：`R2 ← R3` 在清 R3 **之前**（反了就返回 0 → 死循环）。
    std::size_t ret_at = got.size();
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (got[i].rfind("RET.REL.NODEC R2, ", 0) == 0) {
            ret_at = i;
            break;
        }
    }
    CHECK(ret_at > 1 && ret_at < got.size());
    CHECK(got[ret_at - 1] == "IMAD.MOV.U32 R3, RZ, RZ, 0x0");
    CHECK(got[ret_at - 2] == "IMAD.MOV.U32 R2, RZ, RZ, R3");

    // callee 的寄存器不许撞 caller 的**活跃**值：`STG.E [R<n>.64]` 的指针寄存器不能被
    // callee（EXIT 之后的那些语句）写过。真机实测：撞了 → STG 越界（ILLEGAL_ADDRESS）。
    std::size_t exit_at = got.size();
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (got[i] == "EXIT") {
            exit_at = i;
            break;
        }
    }
    CHECK(exit_at < got.size());
    const std::size_t lb = got[exit_at - 1].find('[');
    CHECK(lb != std::string::npos);
    const std::string ptr = got[exit_at - 1].substr(lb + 1, got[exit_at - 1].find('.') - lb - 1);
    for (std::size_t i = exit_at + 1; i < got.size(); ++i) {
        // 「写这个号」= 目的操作数在助记符之后第一段
        const std::size_t dot = got[i].find(' ');
        CHECK(got[i].find(ptr + ",") == std::string::npos || dot == 0);
        CHECK(got[i].rfind("IMAD.MOV.U32 " + ptr + ",", 0) != 0);
    }
}

// device call 的**谓词**也要分家：caller 的 `%p1` 与 callee 的 `%f_p1` 不是同一个谓词 ——
// 谓词分配表是按**槽号**当 key 的，撞了就会把两个谓词分到同一个物理谓词（互相踩）。
// 判据（形态）：两条 `ISETP...` 的物理谓词**不同**，且 `@P? BRA` 各自对得上。
void check_device_call_abi_preds() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_80
.address_size 64
.visible .func (.param .b32 func_retval0) add2(.param .b32 add2_param_0, .param .b32 add2_param_1)
{
    .reg .b32 %r<5>;
    .reg .pred %p<2>;
    ld.param.u32 %r1, [add2_param_0];
    ld.param.u32 %r2, [add2_param_1];
    add.s32 %r3, %r1, %r2;
    setp.lt.u32 %p1, %r3, 20;
    @%p1 bra $L_a;
    mov.u32 %r3, 0;
$L_a:
    st.param.b32 [func_retval0+0], %r3;
    ret;
}
.visible .entry k(.param .u64 p, .param .u32 n)
{
    .reg .b32 %r<6>;
    .reg .b64 %rd<2>;
    .reg .pred %p<2>;
    ld.param.u64 %rd1, [p];
    ld.param.u32 %r1, [n];
    setp.eq.u32 %p1, %r1, 0;
    @%p1 bra $L_skip;
    {
        .param .b32 param0;
        st.param.b32 [param0+0], %r1;
        .param .b32 param1;
        st.param.b32 [param1+0], 1;
        .param .b32 retval0;
        call.uni (retval0), add2, (param0, param1);
        ld.param.b32 %r2, [retval0+0];
    }
    st.global.u32 [%rd1], %r2;
    ret;
$L_skip:
    mov.u32 %r2, 99;
    st.global.u32 [%rd1], %r2;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    std::string caller_pred;
    std::string callee_pred;
    for (const std::string& line : got) {
        const std::size_t sp = line.find(' ');
        if (line.rfind("ISETP.", 0) == 0 && sp != std::string::npos) {
            const std::string rest = line.substr(sp + 1);
            const std::size_t c = rest.find(',');
            const std::string dst = rest.substr(0, c);
            if (caller_pred.empty()) {
                caller_pred = dst;
            } else {
                callee_pred = dst;
            }
        }
    }
    CHECK(!caller_pred.empty());
    CHECK(!callee_pred.empty());
    CHECK(caller_pred != callee_pred);  // 两个谓词必须分到不同的物理号
}

// **generic store**（`st.u32 [%rd], %r`，无状态空间）→ `ST.E`（opcode 0x7985，与 STG.E 只差 1，
// 见 spike/st-generic/）；`mov.b64 %rdA, %rdB` → **两条** 32 位搬运（低半 + 高半）——
// 早先只发低半 → 指针高半丢（hacc 的 `setv(int*, …)` 真机 700）。
void check_generic_store_and_mov64() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_80
.address_size 64
.visible .entry k(.param .u64 p, .param .u32 v)
{
    .reg .b32 %r<3>;
    .reg .b64 %rd<3>;
    ld.param.u64 %rd1, [p];
    ld.param.u32 %r1, [v];
    mov.b64 %rd2, %rd1;
    st.u32 [%rd2], %r1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    std::size_t st_at = got.size();
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (got[i].rfind("ST.E ", 0) == 0) {
            st_at = i;
            break;
        }
    }
    CHECK(st_at > 1 && st_at < got.size());  // 有 ST.E
    // ST.E 的地址寄存器（`[Rn.64]`）就是 mov.b64 的目的：低半 n、高半 n+1（紧挨着两条）
    const std::size_t lb = got[st_at].find('[');
    CHECK(lb != std::string::npos);
    const std::string rn = got[st_at].substr(lb + 1, got[st_at].find('.') - lb - 1);  // 例如 "R6"
    const int n = std::atoi(rn.c_str() + 1);
    char lo[64];
    char hi[64];
    std::snprintf(lo, sizeof lo, "IMAD.MOV.U32 R%d, RZ, RZ, R2", n);
    std::snprintf(hi, sizeof hi, "IMAD.MOV.U32 R%d, RZ, RZ, R3", n + 1);
    CHECK(got[st_at - 2] == lo);  // 低半
    CHECK(got[st_at - 1] == hi);  // 高半
}

// **多 `.func` + 嵌套调用**（hacc 的 `user → forward_use` 那种）+ 前向声明。
// 判据（形态）：两条 CALL（entry→user、user→forward_use）、两条 RET；**嵌套的那个 callee
// 的 RET 源不是 R3**（自己的返回地址先存进 `%f1_q*` 槽 —— 内层 call 会把 R3 改成它自己的）。
void check_device_call_abi_nested() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_80
.address_size 64
.visible .func (.param .b32 func_retval0) forward_use(.param .b32 forward_use_param_0)
;
.visible .func (.param .b32 func_retval0) user(.param .b32 user_param_0)
{
    .reg .b32 %r<5>;
    ld.param.u32 %r1, [user_param_0];
    {
        .param .b32 param0;
        st.param.b32 [param0+0], %r1;
        .param .b32 retval0;
        call.uni (retval0), forward_use, (param0);
        ld.param.b32 %r2, [retval0+0];
    }
    add.s32 %r4, %r2, 1;
    st.param.b32 [func_retval0+0], %r4;
    ret;
}
.visible .func (.param .b32 func_retval0) forward_use(.param .b32 forward_use_param_0)
{
    .reg .b32 %r<3>;
    ld.param.u32 %r1, [forward_use_param_0];
    shl.b32 %r2, %r1, 1;
    st.param.b32 [func_retval0+0], %r2;
    ret;
}
.visible .entry k(.param .u64 p, .param .u32 n)
{
    .reg .b32 %r<4>;
    .reg .b64 %rd<2>;
    ld.param.u64 %rd1, [p];
    ld.param.u32 %r1, [n];
    {
        .param .b32 param0;
        st.param.b32 [param0+0], %r1;
        .param .b32 retval0;
        call.uni (retval0), user, (param0);
        ld.param.b32 %r2, [retval0+0];
    }
    st.global.u32 [%rd1], %r2;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    std::size_t calls = 0;
    std::size_t rets = 0;
    std::size_t ret_src_not_r3 = 0;
    for (std::size_t i = 0; i < got.size(); ++i) {
        calls += got[i].rfind("CALL.REL.NOINC ", 0) == 0 ? 1 : 0;
        if (got[i].rfind("RET.REL.NODEC R2, ", 0) != 0) {
            continue;
        }
        ++rets;
        // RET 前两条 = `mov %pin3, <源>` + `mov %pin4, 0`：源不是 R3 ⇒ 嵌套 callee 的保存槽
        const std::string& src_line = got[i - 2];
        ret_src_not_r3 += src_line.find(", R3") == std::string::npos ? 1 : 0;
    }
    CHECK(calls == 2);
    CHECK(rets == 2);
    CHECK(ret_src_not_r3 == 1);  // 只有嵌套的那个 callee 从保存槽还返回地址
}

// **形参 > 2**：形参 k → **R(2k)**（R0、R2、R4、R6 …，跳过 R1=SPL 与 R3=返回地址）。
// 4 个 `.b32` 形参 + 分支（走 ABI 路径）。判据（形态）：调用方把第 3、4 个实参（3、4）
// 分别放进 **R4**、**R6**；callee 从 R4/R6 读回来。
void check_device_call_abi_4params() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_80
.address_size 64
.visible .func (.param .b32 func_retval0) f(.param .b32 f_param_0, .param .b32 f_param_1, .param .b32 f_param_2, .param .b32 f_param_3)
{
    .reg .b32 %r<8>;
    .reg .pred %p<2>;
    ld.param.u32 %r1, [f_param_0];
    ld.param.u32 %r2, [f_param_1];
    ld.param.u32 %r3, [f_param_2];
    ld.param.u32 %r4, [f_param_3];
    add.s32 %r5, %r1, %r2;
    add.s32 %r6, %r3, %r4;
    add.s32 %r7, %r5, %r6;
    setp.lt.u32 %p1, %r7, 100;
    @%p1 bra $L_a;
    mov.u32 %r7, 0;
$L_a:
    st.param.b32 [func_retval0+0], %r7;
    ret;
}
.visible .entry k(.param .u64 p)
{
    .reg .b32 %r<4>;
    .reg .b64 %rd<2>;
    ld.param.u64 %rd1, [p];
    {
        .param .b32 param0;
        st.param.b32 [param0+0], 1;
        .param .b32 param1;
        st.param.b32 [param1+0], 2;
        .param .b32 param2;
        st.param.b32 [param2+0], 3;
        .param .b32 param3;
        st.param.b32 [param3+0], 4;
        .param .b32 retval0;
        call.uni (retval0), f, (param0, param1, param2, param3);
        ld.param.b32 %r1, [retval0+0];
    }
    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool p2_ok = false;
    bool p3_ok = false;
    bool call_ok = false;
    bool ret_ok = false;
    for (const std::string& line : got) {
        p2_ok = p2_ok || line == "IMAD.MOV.U32 R4, RZ, RZ, 0x3";
        p3_ok = p3_ok || line == "IMAD.MOV.U32 R6, RZ, RZ, 0x4";
        call_ok = call_ok || line.rfind("CALL.REL.NOINC ", 0) == 0;
        ret_ok = ret_ok || line.rfind("RET.REL.NODEC R2, ", 0) == 0;
    }
    CHECK(p2_ok);  // 第 3 个形参 → R4
    CHECK(p3_ok);  // 第 4 个形参 → R6
    CHECK(call_ok);
    CHECK(ret_ok);
}

// **`.b64` 形参**占**两个**号：形参 k → R(2k)、R(2k+1)（k=0 → **R0、R1**）。
// 判据（形态）：调用方把 `.b64` 实参搬成 **R0/R1 一对**（两条相邻 mov，目的号连号）；
// callee 也从 R0/R1 一对读回来。
void check_device_call_abi_param64() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_80
.address_size 64
.visible .func setv(.param .b64 setv_param_0, .param .b32 setv_param_1)
{
    .reg .b32 %r<4>;
    .reg .b64 %rd<4>;
    .reg .pred %p<2>;
    ld.param.u64 %rd1, [setv_param_0];
    ld.param.u32 %r1, [setv_param_1];
    setp.gt.u32 %p1, %r1, 100;
    @%p1 bra $L_out;
    mul.wide.s32 %rd2, %r1, 4;
    add.s64 %rd3, %rd1, %rd2;
    mov.u32 %r3, 4242;
    st.global.u32 [%rd3], %r3;
$L_out:
    ret;
}
.visible .entry k(.param .u64 p, .param .u32 n)
{
    .reg .b64 %rd<2>;
    ld.param.u64 %rd1, [p];
    {
        .param .b64 param0;
        st.param.b64 [param0+0], %rd1;
        .param .b32 param1;
        st.param.b32 [param1+0], 0;
        call.uni setv, (param0, param1);
    }
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    // 找「相邻两条 mov，目的号连号，源分别是 R0 / R1」= callee 读 .b64 形参那一对
    bool callee_pair = false;
    bool caller_pair = false;
    for (std::size_t i = 0; i + 1 < got.size(); ++i) {
        if (got[i].find(", RZ, RZ, R0") == std::string::npos) {
            continue;
        }
        if (got[i + 1].find(", RZ, RZ, R1") != std::string::npos) {
            callee_pair = true;
        }
    }
    // 调用方：`mov.b64 %pin1, %rd` → 两条相邻 mov，目的 **R0 与 R1**
    for (std::size_t i = 0; i + 1 < got.size(); ++i) {
        if (got[i].rfind("IMAD.MOV.U32 R0, RZ, RZ, R", 0) == 0 &&
            got[i + 1].rfind("IMAD.MOV.U32 R1, RZ, RZ, R", 0) == 0) {
            caller_pair = true;
        }
    }
    CHECK(callee_pair);
    CHECK(caller_pair);
}

// **`.b64` 返回值**：占 **R0、R1**（与 `.b64` 形参同一套号）。
// 判据（形态）：callee 的 `st.param.b64 [func_retval0]` → 两条相邻 mov（目的 **R0、R1**）；
// 调用方的 `ld.param.b64 [retval0]` → 两条相邻 mov，源是 R0、R1。
void check_device_call_abi_ret64() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_80
.address_size 64
.visible .func (.param .b64 func_retval0) idptr(.param .b64 idptr_param_0, .param .b32 idptr_param_1)
{
    .reg .b32 %r<3>;
    .reg .b64 %rd<3>;
    .reg .pred %p<2>;
    ld.param.u64 %rd1, [idptr_param_0];
    ld.param.u32 %r1, [idptr_param_1];
    setp.gt.u32 %p1, %r1, 100;
    @%p1 bra $L_out;
    st.param.b64 [func_retval0+0], %rd1;
$L_out:
    ret;
}
.visible .entry k(.param .u64 p, .param .u32 n)
{
    .reg .b32 %r<4>;
    .reg .b64 %rd<3>;
    ld.param.u64 %rd1, [p];
    {
        .param .b64 param0;
        st.param.b64 [param0+0], %rd1;
        .param .b32 param1;
        st.param.b32 [param1+0], 0;
        .param .b64 retval0;
        call.uni (retval0), idptr, (param0, param1);
        ld.param.b64 %rd2, [retval0+0];
    }
    mov.u32 %r3, 4242;
    st.global.u32 [%rd2], %r3;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool callee_writes_pair = false;
    bool caller_reads_pair = false;
    for (std::size_t i = 0; i + 1 < got.size(); ++i) {
        if (got[i].rfind("IMAD.MOV.U32 R0, RZ, RZ, R", 0) == 0 &&
            got[i + 1].rfind("IMAD.MOV.U32 R1, RZ, RZ, R", 0) == 0) {
            callee_writes_pair = true;  // 目的 R0/R1 一对（也可能是 caller 的 .b64 形参那对）
        }
        if (got[i].find(", RZ, RZ, R0") != std::string::npos &&
            got[i + 1].find(", RZ, RZ, R1") != std::string::npos &&
            got[i].rfind("IMAD.MOV.U32 R0,", 0) != 0) {
            caller_reads_pair = true;  // 源 R0/R1 一对、目的不是 R0/R1（= 读返回值）
        }
    }
    CHECK(callee_writes_pair);
    CHECK(caller_reads_pair);
}

// **嵌套 callee 带 `.b64` 形参**（`outer → leaf`，两层都有 `.b64` 形参）：
// 内层 callseq 走 `caller_st_param` 的**前缀**路径 —— `%rd1` 要先按 callee 前缀改名成
// `%f1_rd1` 再 `mov.b64 %pin1, %f1_rd1`（不然撞 entry 的同名 vreg）。
// 判据（形态）：两条 CALL / 两条 RET；「搬进 R0/R1 一对」出现 **≥2 次**（entry→outer、
// outer→leaf 各一次）。
void check_device_call_abi_nested_b64() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_80
.address_size 64
.visible .func leaf(.param .b64 leaf_param_0, .param .b32 leaf_param_1)
{
    .reg .b32 %r<4>;
    .reg .b64 %rd<4>;
    ld.param.u64 %rd1, [leaf_param_0];
    ld.param.u32 %r1, [leaf_param_1];
    mul.wide.s32 %rd2, %r1, 4;
    add.s64 %rd3, %rd1, %rd2;
    mov.u32 %r2, 4242;
    st.global.u32 [%rd3], %r2;
    ret;
}
.visible .func outer(.param .b64 outer_param_0, .param .b32 outer_param_1)
{
    .reg .b32 %r<4>;
    .reg .b64 %rd<2>;
    ld.param.u64 %rd1, [outer_param_0];
    ld.param.u32 %r1, [outer_param_1];
    {
        .param .b64 param0;
        st.param.b64 [param0+0], %rd1;
        .param .b32 param1;
        st.param.b32 [param1+0], %r1;
        call.uni leaf, (param0, param1);
    }
    ret;
}
.visible .entry k(.param .u64 p, .param .u32 n)
{
    .reg .b64 %rd<2>;
    ld.param.u64 %rd1, [p];
    {
        .param .b64 param0;
        st.param.b64 [param0+0], %rd1;
        .param .b32 param1;
        st.param.b32 [param1+0], 0;
        call.uni outer, (param0, param1);
    }
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    std::size_t calls = 0;
    std::size_t rets = 0;
    std::size_t pair_writes = 0;
    for (std::size_t i = 0; i < got.size(); ++i) {
        calls += got[i].rfind("CALL.REL.NOINC ", 0) == 0 ? 1 : 0;
        rets += got[i].rfind("RET.REL.NODEC R2, ", 0) == 0 ? 1 : 0;
        if (i + 1 < got.size() && got[i].rfind("IMAD.MOV.U32 R0, RZ, RZ, R", 0) == 0 &&
            got[i + 1].rfind("IMAD.MOV.U32 R1, RZ, RZ, R", 0) == 0) {
            ++pair_writes;
        }
    }
    CHECK(calls == 2);
    CHECK(rets == 2);
    CHECK(pair_writes >= 2);  // entry→outer 与 outer→leaf 各一次
}

// 两个全局变量 → 槽号按**声明顺序**（g_a → 0x0、g_b → 0x8）。
void check_global_slots_in_order() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .global .align 4 .u32 g_a = 1;
.visible .global .align 4 .u32 g_b = 2;

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<4>;
    .reg .b32 %r<3>;
    ld.param.u64 %rd1, [k_param_0];
    mov.u64 %rd2, g_a;
    mov.u64 %rd3, g_b;
    ld.global.u32 %r1, [%rd2];
    st.global.u32 [%rd1], %r1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    bool saw_a = false;
    bool saw_b = false;
    for (const std::string& line : got) {
        if (line.find("c[0x4][0x0]") != std::string::npos) {
            saw_a = true;
        }
        if (line.find("c[0x4][0x8]") != std::string::npos) {
            saw_b = true;
        }
    }
    CHECK(saw_a);
    CHECK(saw_b);
}

// ── 低成本批次（spike/lowcost-batch/）：shared 宽度档 + 向量展开 + ld.global.nc
//    + generic ld + mov.f32。判据都是**形态**（行文本），数值由 e2e 兜。
bool has_text(const std::vector<std::string>& got, const std::string& needle) {
    for (const std::string& line : got) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// shared 的三档宽度：f32（= u32 档，无宽度后缀）/ b16（`STS.U16`）。
// hacc 的 `st.shared.f32` / `st.shared.b16` 原来只认 u32 → 报「只做了 u32」。
void check_shared_widths() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<3>;
    .reg .b32 %r<3>;
    .reg .f32 %f<4>;
    .shared .align 8 .b8 sdata[32];

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    cvt.rn.f32.u32 %f1, %r1;
    mov.u64 %rd2, sdata;
    st.shared.f32 [%rd2], %f1;
    ld.shared.f32 %f2, [%rd2];
    st.shared.b16 [%rd2+8], %r1;
    st.global.f32 [%rd1], %f2;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    CHECK(has_text(got, "STS ["));
    CHECK(has_text(got, "STS.U16 ["));
    CHECK(has_text(got, "LDS "));
}

// `ld.shared.v4.f32 {%f1, …}, [%rd]` → **4 条 LDS**（偏移 0x0 / 0x4 / 0x8 / 0xc）。
// 不打包成 `LDS.128`：那要求 4 个目的寄存器连续且 4 对齐（分配器只保证 64 位成对）。
void check_shared_vec() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<3>;
    .reg .f32 %f<5>;
    .shared .align 16 .b8 sdata[64];

    ld.param.u64 %rd1, [k_param_0];
    mov.u64 %rd2, sdata;
    ld.shared.v4.f32 {%f1, %f2, %f3, %f4}, [%rd2];
    st.global.f32 [%rd1], %f4;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    int lds = 0;
    for (const std::string& line : got) {
        lds += line.rfind("LDS ", 0) == 0 ? 1 : 0;
    }
    CHECK(lds == 4);
    CHECK(has_text(got, "+0x4]"));
    CHECK(has_text(got, "+0x8]"));
    CHECK(has_text(got, "+0xc]"));
}

// `ld.global.nc.u32` → `LDG.E.CONSTANT`（同 opcode，w2 多 bit15）；
// generic `ld.u32` → `LD.E`；`ld.s32`（64 位目的）→ `LD.E` + 高半符号扩展。
void check_ldg_nc_and_generic_ld() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<4>;
    .reg .b32 %r<4>;

    ld.param.u64 %rd1, [k_param_0];
    ld.global.nc.u32 %r1, [%rd1];
    ld.u32 %r2, [%rd1];
    ld.s32 %rd2, [%rd1];
    add.u32 %r3, %r1, %r2;
    st.global.u32 [%rd1], %r3;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    CHECK(has_text(got, "LDG.E.CONSTANT "));
    CHECK(has_text(got, "LD.E R"));
    // `ld.s32` 的符号扩展：`SHF.R.S32.HI Rd+1, RZ, 0x1f, Rs`（高半那个号 = 低半 +1）。
    CHECK(has_text(got, "SHF.R.S32.HI R"));
    CHECK(has_text(got, "0x1f"));
}

// `mov.f32 %f, 0f00000000`（hacc 的零初始化）= 立即数搬运，与 `mov.b32` 同一条路。
void check_mov_f32() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .f32 %f<3>;

    ld.param.u64 %rd1, [k_param_0];
    mov.f32 %f1, 0f00000000;
    mov.f32 %f2, 0f3f800000;
    add.f32 %f1, %f1, %f2;
    st.global.f32 [%rd1], %f1;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    // 两条立即数搬运：0x0 与 0x3f800000（浮点位模式原值，不做数值转换）。
    CHECK(has_text(got, "IMAD.MOV.U32 R"));
    CHECK(has_text(got, "0x3f800000"));
    CHECK(has_text(got, "FADD "));
}

// `atom.global.*` → ATOMG（2026-12-24，spike/atom/）。三件必须都对：
//   ① 立即数操作数先 `MOV` 进寄存器（ATOMG **没有立即数槽**）—— 这里 100000 → 0x186a0；
//   ② 地址偏移（`[%rd1+4]`）落在 w1 的高 24 位 → 文本里就是 `[R..+0x4]`；
//   ③ `cas` 走另一个 opcode（5 个操作数：dst / 地址 / compare / 新值）。
// 负向：没有 `.global` 的 generic `atom.*`（ptxas 里是重试循环）必须**明确报错**。
void check_atom() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<5>;

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    atom.global.inc.u32 %r2, [%rd1], 100000;
    atom.global.add.u32 %r3, [%rd1+4], %r2;
    atom.global.cas.b32 %r4, [%rd1+8], 0, 42;
    st.global.u32 [%rd1], %r3;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    CHECK(has_text(got, "ATOMG.E.INC.STRONG.GPU PT, R"));
    CHECK(has_text(got, "ATOMG.E.ADD.STRONG.GPU PT, R"));
    CHECK(has_text(got, "ATOMG.E.CAS.STRONG.GPU PT, R"));
    CHECK(has_text(got, "+0x4], R"));  // 偏移 4 进了地址（w1 的高 24 位）
    CHECK(has_text(got, "0x186a0"));   // 立即数 100000 先 MOV 进寄存器
    int mov_before_cas = 0;
    for (const std::string& line : got) {
        if (line.find("ATOMG.E.CAS") != std::string::npos) {
            break;
        }
        if (line.find("IMAD.MOV.U32") != std::string::npos) {
            ++mov_before_cas;
        }
    }
    // cas 的两个立即数（compare 0、new 42）各要一条 MOV：整个 kernel 至少有 3 条 MOV。
    CHECK(mov_before_cas >= 3);

    const std::string generic = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<3>;
    ld.param.u64 %rd1, [k_param_0];
    atom.add.u64 %rd2, [%rd1], %rd1;
    ret;
}
)PTX";
    const std::vector<std::string> bad = lower_to_text(generic);
    CHECK(!bad.empty());
    CHECK(bad[0].find("<ERROR>") == 0);
    CHECK(bad[0].find("原子") != std::string::npos);
}

// 位操作小件（2026-12-24，spike/misc-batch/）：
//   `neg.s32` → `IADD3 Rd, RZ, -Rs, RZ`（w1 bit31 = 第三源取负）
//   `not.b32` → `LOP3.LUT Rd, RZ, Rs, RZ, 0x33, !PT`
//   `popc.b32` → `POPC`；`brev.b32` → `BREV`；`clz.b32` → `FLO.U32` + `IADD3 Rd, -Rd, 0x1f, RZ`
//   （注意 clz 的 `-Rd` 是**第一源**取负 = w2 的 bit8，与 neg 的 w1 bit31 不是同一位）
// 外加：**裸名字寄存器**（块作用域 `.reg .s32 temp;`，hacc 的 e2e_atomics 里有）。
// `wmma.mma.sync.aligned.row.col.m16n16k16.f32.f32`（2026-12-25，spike/wmma/）：
//   落成 **`WARPSYNC 0xffffffff` + 2 条 `HMMA.16816.F32`**，而且每个操作数是
//   **连号 + 对齐** 的寄存器组（4 连号 / 2 连号）—— 分配器必须整段占号。
std::vector<int> hmma_regs(const std::string& line) {
    std::vector<int> out;
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (line[i] != 'R' || i + 1 >= line.size()) {
            continue;
        }
        int value = 0;
        std::size_t j = i + 1;
        while (j < line.size() && line[j] >= '0' && line[j] <= '9') {
            value = value * 10 + (line[j] - '0');
            ++j;
        }
        if (j > i + 1) {
            out.push_back(value);
        }
    }
    return out;
}

void check_wmma() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<33>;

    ld.param.u64 %rd1, [k_param_0];
    mov.u32 %r1, 0x3c00;
    mov.u32 %r2, 0x3c00;
    mov.u32 %r3, 0x3c00;
    mov.u32 %r4, 0x3c00;
    mov.u32 %r5, 0x3c00;
    mov.u32 %r6, 0x3c00;
    mov.u32 %r7, 0x3c00;
    mov.u32 %r8, 0x3c00;
    mov.u32 %r9, 0x3c00;
    mov.u32 %r10, 0x3c00;
    mov.u32 %r11, 0x3c00;
    mov.u32 %r12, 0x3c00;
    mov.u32 %r13, 0x3c00;
    mov.u32 %r14, 0x3c00;
    mov.u32 %r15, 0x3c00;
    mov.u32 %r16, 0x3c00;
    mov.u32 %r17, 0x3c00;
    mov.u32 %r18, 0x3c00;
    mov.u32 %r19, 0x3c00;
    mov.u32 %r20, 0x3c00;
    mov.u32 %r21, 0x3c00;
    mov.u32 %r22, 0x3c00;
    mov.u32 %r23, 0x3c00;
    mov.u32 %r24, 0x3c00;
    wmma.mma.sync.aligned.row.col.m16n16k16.f32.f32
        {%r25, %r26, %r27, %r28, %r29, %r30, %r31, %r32},
        {%r1, %r2, %r3, %r4, %r5, %r6, %r7, %r8},
        {%r9, %r10, %r11, %r12, %r13, %r14, %r15, %r16},
        {%r17, %r18, %r19, %r20, %r21, %r22, %r23, %r24};
    st.global.u32 [%rd1+100], %r25;
    st.global.u32 [%rd1+104], %r26;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    CHECK(has_text(got, "WARPSYNC 0xffffffff"));
    std::vector<std::vector<int>> hmma;
    std::size_t sync_at = got.size();
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (got[i].rfind("HMMA.16816.F32 ", 0) == 0) {
            hmma.push_back(hmma_regs(got[i]));
        }
        if (got[i] == "WARPSYNC 0xffffffff" && sync_at == got.size()) {
            sync_at = i;
        }
    }
    CHECK(hmma.size() == 2);  // 一条 wmma.mma = 2 条 HMMA
    if (hmma.size() != 2) {
        return;
    }
    CHECK(hmma[0].size() == 4 && hmma[1].size() == 4);
    const std::vector<int>& h1 = hmma[0];
    const std::vector<int>& h2 = hmma[1];
    CHECK(h1[0] % 4 == 0);      // dst 是 4 连号组的起点（且 4 对齐）
    CHECK(h2[0] == h1[0] + 4);  // 第二条 = d4..d7
    CHECK(h1[1] == h2[1]);      // A 两条**共用**同一个组
    CHECK(h1[1] % 4 == 0);
    CHECK(h1[2] % 2 == 0 && h1[3] % 4 == 0);  // B 2 连号 / C 4 连号
    CHECK(h2[2] % 2 == 0 && h2[3] % 4 == 0);
    CHECK(h2[2] != h1[2]);  // b0,b1 与 b2,b3 是两个不同的组
    CHECK(h2[3] != h1[3]);  // c0..c3 与 c4..c7 也是（组号不必相邻）
    CHECK(sync_at < got.size() && got[sync_at + 1].rfind("HMMA", 0) == 0);  // WARPSYNC 在前
}

// `wmma.load` / `wmma.store` 的展开（2026-12-25，spike/wmma/）：
//   lane 地址 = base + ((lane>>2)*8 + (lane&3)) * stride（S2R → &3 / >>2 → IMAD → IMAD.WIDE）
//   f16（a.row / b.col）→ 4 条 `LD.E` + 4 条**重复**的 MOV（后 4 个 = 前 4 个）
//   f32（c.row / d.row）→ 4 条 `LD.E.64` / `ST.E.64`（成对，目的/源是 2 连号的偶数号）
void check_wmma_mem() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u64 k_param_1)
{
    .reg .b64 %rd<3>;
    .reg .b32 %r<17>;

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u64 %rd2, [k_param_1];
    wmma.load.a.sync.aligned.row.m16n16k16.f16 {%r1, %r2, %r3, %r4, %r5, %r6, %r7, %r8}, [%rd1];
    wmma.load.c.sync.aligned.row.m16n16k16.f32 {%r9, %r10, %r11, %r12, %r13, %r14, %r15, %r16}, [%rd1];
    wmma.store.d.sync.aligned.row.m16n16k16.f32 [%rd2], {%r9, %r10, %r11, %r12, %r13, %r14, %r15, %r16};
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    CHECK(has_text(got, "S2R R"));
    CHECK(has_text(got, "SR_LANEID"));
    CHECK(has_text(got, "0x8, R"));         // IMAD off, hi, 0x8, low
    CHECK(has_text(got, "IMAD.WIDE.U32"));  // addr = off*stride + base
    CHECK(has_text(got, "LD.E R"));         // f16 的 4 条
    CHECK(has_text(got, "LD.E.64 R"));      // f32 的 4 条（成对）
    CHECK(has_text(got, "ST.E.64 ["));      // store 的 4 条（成对）
    CHECK(has_text(got, "+0x100"));         // a.row 的第二个子块
    CHECK(has_text(got, "+0x110"));
    CHECK(has_text(got, "+0x200"));  // c.row / d.row 的第二个子块
    int ld32 = 0, ld64 = 0, st64 = 0, wide = 0, dup = 0;
    for (const std::string& line : got) {
        if (line.rfind("LD.E R", 0) == 0) {
            ++ld32;
        }
        if (line.rfind("LD.E.64 R", 0) == 0) {
            ++ld64;
        }
        if (line.rfind("ST.E.64 [", 0) == 0) {
            ++st64;
        }
        if (line.rfind("IMAD.WIDE.U32", 0) == 0) {
            ++wide;
        }
        // 不算函数头那条 `IMAD.MOV.U32 R1, RZ, RZ, c[0x0][0x28]`（栈指针）
        if (line.rfind("IMAD.MOV.U32 R", 0) == 0 && line.find("c[0x0]") == std::string::npos) {
            ++dup;
        }
    }
    CHECK(ld32 == 4);  // wmma.load.a 的 4 个子块
    CHECK(ld64 == 4);  // wmma.load.c 的 4 个（成对）
    CHECK(st64 == 4);  // wmma.store.d 的 4 个（成对）
    CHECK(wide == 3);  // 三条 wmma 语句各一条 lane 地址
    CHECK(dup == 4);   // f16 的 4 条重复搬运
}

// `cp.async.*`（2026-12-25，spike/cp.async/）：
//   `cp.async.ca.shared.global [d], [s], N` → `LDGSTS.E[.64|.128] [Rd], [Rs.64]`
//   `cp.async.commit_group` → `LDGDEPBAR`；`cp.async.wait_group 0` → `DEPBAR.LE SB0, 0x0`
void check_cp_async() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<3>;
    .shared .align 16 .b8 sh[64];

    ld.param.u64 %rd1, [k_param_0];
    mov.u64 %rd2, sh;
    cp.async.ca.shared.global [%rd2], [%rd1], 16;
    cp.async.ca.shared.global [%rd2], [%rd1], 8;
    cp.async.ca.shared.global [%rd2], [%rd1], 4;
    cp.async.commit_group;
    cp.async.wait_group 0;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    CHECK(has_text(got, "LDGSTS.E.128 ["));  // 16 字节
    CHECK(has_text(got, "LDGSTS.E.64 ["));   // 8 字节
    CHECK(has_text(got, "LDGSTS.E ["));      // 4 字节（没后缀）
    CHECK(has_text(got, "], [R"));           // 第二个方括号是 global 地址（.64）
    CHECK(has_text(got, ".64]"));
    CHECK(has_text(got, "LDGDEPBAR"));
    CHECK(has_text(got, "DEPBAR.LE SB0, 0x0"));
}

// `%rs<N>` 16 位寄存器族（2026-12-25，spike/f16/）：
//   `cvt.rn.f16.f32` → F2FP.F16.F32.PACK_AB；`cvt.f32.f16` → HADD2.F32；
//   `cvt.u16.u32` / `cvt.u32.u16` → `LOP3 & 0xffff`；`st.local.b16` → STL.U16。
void check_f16() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<3>;
    .reg .b32 %r<3>;
    .reg .f32 %f<3>;
    .reg .b16 %rs<4>;
    .local .align 8 .b8 __local_depot0[8];

    ld.param.u64 %rd1, [k_param_0];
    ld.global.f32 %f1, [%rd1];
    cvt.rn.f16.f32 %rs1, %f1;
    mov.u64 %SPL, __local_depot0;
    add.u64 %rd2, %SPL, 0;
    st.local.b16 [%rd2], %rs1;
    cvt.f32.f16 %f2, %rs1;
    cvt.u16.u32 %rs2, %r1;
    cvt.u32.u16 %r2, %rs2;
    st.global.f32 [%rd1], %f2;
    st.global.u32 [%rd1+4], %r2;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    CHECK(has_text(got, "F2FP.F16.F32.PACK_AB "));
    CHECK(has_text(got, ", RZ, R"));  // F2FP 的 Ra 槽是 RZ
    CHECK(has_text(got, "HADD2.F32 "));
    CHECK(has_text(got, "-RZ, "));  // HADD2 的 Ra 是 -RZ
    CHECK(has_text(got, ".H0_H0"));
    CHECK(has_text(got, "0xffff"));   // 16 位截断的 LOP3
    CHECK(has_text(got, "STL.U16"));  // st.local.b16
}

// `shl.b64 %rd2, %rd1, 4` → `SHF.L.U32 lo` + `SHF.L.U64.HI hi, a_lo, 4, a_hi`（2026-12-25）。
void check_shl_64() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0)
{
    .reg .b64 %rd<4>;
    ld.param.u64 %rd1, [k_param_0];
    shl.b64 %rd2, %rd1, 4;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    CHECK(has_text(got, "SHF.L.U64.HI "));
    CHECK(has_text(got, "SHF.L.U32 "));
    // 顺序：hi 在前（`dst == src` 就地位移时，lo 会先把 a_lo 覆盖掉 → hi 必须先用）。
    int idx_hi = -1;
    int idx_lo = -1;
    for (int i = 0; i < static_cast<int>(got.size()); ++i) {
        if (got[static_cast<std::size_t>(i)].rfind("SHF.L.U64.HI ", 0) == 0 && idx_hi < 0) {
            idx_hi = i;
        }
        if (got[static_cast<std::size_t>(i)].rfind("SHF.L.U32 ", 0) == 0 && idx_lo < 0) {
            idx_lo = i;
        }
    }
    CHECK(idx_hi >= 0);
    CHECK(idx_lo >= 0);
    CHECK(idx_hi < idx_lo);
}

void check_bits() {
    const std::string ptx = R"PTX(
.version 7.0
.target sm_89
.address_size 64

.visible .entry k(.param .u64 k_param_0, .param .u32 k_param_1)
{
    .reg .b64 %rd<2>;
    .reg .b32 %r<5>;
    .reg .s32 temp;

    ld.param.u64 %rd1, [k_param_0];
    ld.param.u32 %r1, [k_param_1];
    neg.s32 %r2, %r1;
    not.b32 %r3, %r1;
    popc.b32 %r4, %r1;
    clz.b32 %r2, %r1;
    brev.b32 %r3, %r1;
    neg.s32 temp, %r1;
    st.global.u32 [%rd1], temp;
    ret;
}
)PTX";
    const std::vector<std::string> got = lower_to_text(ptx);
    CHECK(!got.empty());
    CHECK(got[0].find("<ERROR>") != 0);
    CHECK(has_text(got, "IADD3 R"));   // neg.s32 → IADD3 Rd, RZ, -Rs, RZ
    CHECK(has_text(got, ", RZ, -R"));  // 第三源取负（w1 bit31）
    CHECK(has_text(got, "0x33"));      // not.b32 → LOP3 LUT 0x33
    CHECK(has_text(got, "POPC R"));
    CHECK(has_text(got, "BREV R"));
    CHECK(has_text(got, "FLO.U32 R"));
    CHECK(has_text(got, ", -R"));  // clz 的第二条：第一源取负（w2 bit8）
    CHECK(has_text(got, "0x1f"));
}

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
    .reg .b64 %rd<2>;
    ld.param.u64 %rd1, [k_param_0];
    membar.gl;
    ret;
}
)PTX";
        // 这条负向用例换过三次宿主：`shl.b32` → `mul.lo.s32` → `atom.global.add.u32` →
        // **`membar.gl`**（前三个都实现掉了）。选 membar 是因为它**刻意不做**
        // （编码已摸清但缺可断言的数值 e2e，见 spike/lowcost-batch/）—— 能活得久一点。
        const std::vector<std::string> got = lower_to_text(ptx);
        CHECK(!got.empty());
        CHECK(got[0].find("<ERROR>") == 0);
        CHECK(got[0].find("行") != std::string::npos);
        CHECK(got[0].find("membar.gl") != std::string::npos);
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

    // --- 循环回边：循环头读的上界寄存器，不得在循环体里被写成目的 ---
    //
    // 这是「寄存器分配按直线区间」那条静默错值的钉子：区间法把 `%r1`（上界）的号
    // 回收给循环体里新起的 vreg，回边之后比的是被覆盖的值。真机 e2e（u32_loop_e2e）出 45。
    {
        const std::vector<std::string> got = lower_to_text(kLoopSum);
        check_loop_bound_not_clobbered(got);
    }

    // --- cvta.to.global 不产指令：`%rd2` 必须与 `%rd1` 共用同一个物理寄存器 ---
    {
        const std::vector<std::string> got = lower_to_text(kCvtaLd);
        check_cvta_aliased(got);
    }

    // --- shr.u64：位移 2 → SHF.R.U64 + .HI；位移 32 → 搬字 ---
    {
        const std::vector<std::string> got = lower_to_text(kShr64);
        check_shr64(got);
    }
    // --- neg.s64：0 - a，与 sub.s64 同形（第一源 RZ） ---
    {
        const std::vector<std::string> got = lower_to_text(kNeg64);
        check_neg64(got);
    }

    // --- sub.s64：低半 `-R`、高半 `~R`，同一个进位谓词 ---
    {
        const std::vector<std::string> got = lower_to_text(kSub64);
        check_sub64(got);
    }

    // --- cvta.shared 折叠：STS 与 LDS 用同一个地址寄存器 ---
    {
        const std::vector<std::string> got = lower_to_text(kCvtaShared);
        check_cvta_shared(got);
    }

    // --- ld.global.f32 与 ld.global.u32 同一条 LDG.E ---
    {
        const std::vector<std::string> got = lower_to_text(kLdGlobF32);
        bool saw_ldg = false;
        for (const std::string& line : got) {
            if (line.rfind("LDG.E ", 0) == 0) {
                saw_ldg = true;
            }
        }
        CHECK(saw_ldg);
    }

    // --- mul.wide.s32 → IMAD.WIDE，且 64 位目的必须偶数对齐 ---
    {
        const std::vector<std::string> got = lower_to_text(kMulWide);
        check_mul_wide_lowering(got);
    }

    // --- 64 位算术 / 比较 / 存储：宁可编不过（静默错值已修）---
    {
        check_64bit_rejected("xor.b64 %rd2, %rd1, %rd1;");
        check_64bit_rejected("and.b64 %rd2, %rd1, %rd1;");
        check_shl_64();  // 2026-12-25 落地（不再是「拒绝」清单里的）
        check_64bit_rejected("st.global.f64 [%rd1], %rd1;");
    }

    // --- add.s64 → 两条带进位的 IADD3（64 位加：低半写进位、高半用进位）---
    {
        const std::vector<std::string> got = lower_to_text(kAdd64);
        int lo_dst = -1;
        int hi_dst = -1;
        for (const std::string& line : got) {
            if (line.rfind("IADD3 ", 0) == 0 && line.find(", P6, R") != std::string::npos) {
                lo_dst = reg_number(first_operand(line));
            }
            if (line.rfind("IADD3.X ", 0) == 0 && line.find(", P6, !PT") != std::string::npos) {
                hi_dst = reg_number(first_operand(line));
            }
        }
        CHECK(lo_dst >= 0);
        CHECK(hi_dst >= 0);
        CHECK_EQ(hi_dst, lo_dst + 1);  // 高半 = 同一对寄存器的 +1
    }

    // --- mov.b32 立即数形态：与 mov.u32 同路径（此前 12 个产物卡在这里）---
    {
        const std::vector<std::string> got = lower_to_text(kMovB32);
        CHECK(!got.empty());
        CHECK(got[0].find("<ERROR>") != 0);
        bool saw_99 = false;
        bool saw_ff = false;
        for (const std::string& line : got) {
            if (line.find("0x63") != std::string::npos) {  // 99 = 0x63
                saw_99 = true;
            }
            if (line.find("0xffffffff") != std::string::npos) {  // -1
                saw_ff = true;
            }
        }
        CHECK(saw_99);
        CHECK(saw_ff);
    }

    // --- mov.b32 寄存器搬运形态：现在支持（reg-reg，IMAD.MOV.U32 Rd, RZ, RZ, Rs）---
    check_mov_b32_reg_form();

    // --- %ntid.x / %ntid.y：走常量 bank 0x0（不是 S2R）---
    {
        const std::vector<std::string> got = lower_to_text(kNtid);
        CHECK(!got.empty());
        CHECK(got[0].find("<ERROR>") != 0);
        bool saw_x = false;
        bool saw_y = false;
        for (const std::string& line : got) {
            if (line.find("c[0x0][0x0]") != std::string::npos) {
                saw_x = true;
            }
            if (line.find("c[0x0][0x4]") != std::string::npos) {
                saw_y = true;
            }
        }
        CHECK(saw_x);
        CHECK(saw_y);
    }

    // --- %ntid.z：偏移随 ptxas 布局变 → 明确报错 ---
    check_ntid_z_rejected();

    // --- shared 访存 + shared 符号地址（STS/LDS + 立即数偏移）---
    {
        const std::vector<std::string> got = lower_to_text(kShared);
        CHECK(!got.empty());
        CHECK(got[0].find("<ERROR>") != 0);
        check_shared_lowering(got);
    }
    check_shared_multi_offsets();
    check_global_symbol_lowered();
    check_global_slots_in_order();
    check_global_symbol_address();
    check_ld_const();
    check_shared_widths();
    check_shared_vec();
    check_ldg_nc_and_generic_ld();
    check_mov_f32();
    check_atom();
    check_bits();
    check_wmma();
    check_wmma_mem();
    check_cp_async();
    check_f16();
    check_pinned_reg();
    check_call_ret_abi();
    check_device_call_abi();
    check_device_call_abi_preds();
    check_generic_store_and_mov64();
    check_device_call_abi_nested();
    check_device_call_abi_4params();
    check_device_call_abi_param64();
    check_device_call_abi_ret64();
    check_device_call_abi_nested_b64();
    check_bar_sync_lowering();
    check_pred_by_usage();
    check_mem_offset();
    check_shared_scalar_sym();
    check_struct_param();
    check_pred_reuse();
    check_local_spl();
    check_mad();
    check_cvt();
    check_shr();
    check_fma();
    check_mul_lo();
    check_selp();
    check_prmt_shf();
    check_cvt_more();
    check_frnd();
    check_imnmx();
    check_mov_pred();
    check_param_offsets();
    check_block_statement();

    return ctxas::test::summary("lower");
}
