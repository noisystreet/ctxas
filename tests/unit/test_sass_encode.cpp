// SASS 编码器的 golden 断言。
//
// 双档断言的落法（本项目纪律 ①）：
//   形态档 —— 我们把 `Insn` 编出来的**字节**必须与 ptxas 实测字节逐字节一致（除 word3）；
//   语义档 —— `to_string()` 必须复现出与 golden 同一行的 SASS 文本，
//             防止「字节对上了但字段含义理解错了」（例如把 dst 与 src 编反了还能自洽）。
//
// word3 单独断言 == kControlWord：我们不做调度，用的是 spike/word3 验证过的固定值。
// 这不是"放宽断言"，而是**明确声明了差异范围**——若哪天 word3 之外的字节变了，测试照样红。
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "ctxas/sass/encode.hpp"
#include "ctxas/sass/instruction.hpp"
#include "ctxas/sass/parse.hpp"
#include "support/check.hpp"

namespace {

using ctxas::sass::Insn;
using ctxas::sass::MemWidth;
using ctxas::sass::Op;

std::string hex_of(const std::array<std::uint8_t, ctxas::sass::kInsnSize>& bytes,
                   std::size_t count) {
    std::string out;
    char buf[4];
    for (std::size_t i = 0; i < count; ++i) {
        std::snprintf(buf, sizeof(buf), "%02x", bytes[i]);
        out += buf;
    }
    return out;
}

struct GoldenRow {
    std::string text;
    std::string hex;
};

std::vector<GoldenRow> read_golden_file(const std::string& path) {
    std::vector<GoldenRow> rows;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::size_t tab = line.find('\t');
        if (tab == std::string::npos) {
            continue;
        }
        rows.push_back({line.substr(0, tab), line.substr(tab + 1)});
    }
    return rows;
}

}  // namespace

std::uint32_t word_of(const ctxas::sass::EncodeResult& r, int k) {
    const auto* b = r.bytes.data();
    return static_cast<std::uint32_t>(b[k * 4]) | (static_cast<std::uint32_t>(b[k * 4 + 1]) << 8) |
           (static_cast<std::uint32_t>(b[k * 4 + 2]) << 16) |
           (static_cast<std::uint32_t>(b[k * 4 + 3]) << 24);
}

// 期望的 word3（小端 hex）：按 op 取我们声明过的控制字。
// 这一层不做调度，所以 word3 是简化值 —— 不对照 ptxas，但也不许悄悄漂。
std::string want_word3_hex(ctxas::sass::Op op) {
    std::uint32_t w = ctxas::sass::kControlWord;
    if (ctxas::sass::is_isetp(op) || ctxas::sass::is_fsetp(op)) {
        w = 0x000fe400u;
    }
    char buf[9];
    std::snprintf(buf, sizeof(buf), "%02x%02x%02x%02x", w & 0xff, (w >> 8) & 0xff, (w >> 16) & 0xff,
                  (w >> 24) & 0xff);
    return buf;
}

void test_branch_parse();
void test_fp_arith();
void test_ffma();
void test_isetp();
void test_bra_cond_golden();
void test_neg_a_combo_rejected();
void run_sub_tests();

// golden 表清单（M-a 的寄存器型/访存型）。main 长度已经贴着阈值，放外面省地方。
const char* const kGoldenFiles[] = {
    "imad_mov_imm",
    "imad_mov_imm_small",
    "imad_mov_reg",
    // 通用 `IMAD Rd, Ra, Rb, Rc`（`mad.lo.s32`）：reg 0x7224 / imm 0x7824，w2 带 0x200。
    "imad_signed",
    "imad_mov_const",
    "mov_const",
    "iadd3_reg",
    "lop3_and",
    "lop3_or",
    "lop3_xor",
    "shf_l",
    "uldc64",
    "stg_e_u32_off0",
    "stg_e_u32_off16",
    "stg_e_u32_off400",
    "stg_e_u8_off0",
    "ldg_e_u32_off0",
    "ldg_e_u32_off16",
    // 控制流（M-c）：ISETP 六个比较码。GE/GT/NE 是 ptxas 真实产物，
    // LT/LE/EQ 是改字节后由 nvdisasm 判定 —— 见 spike/sass-pred/README.md
    "isetp_lt",
    "isetp_le",
    "isetp_eq",
    "isetp_gt",
    "isetp_ne",
    "isetp_ge",
    "isetp_imm",
    // IMAD.WIDE（`mul.wide.s32/u32`）：有符号/无符号只差 word2 的 bit 9。
    "imad_wide",
    // IADD3 的带进位形态（64 位加法的两半）：低半写进位、`.X` 高半用进位。
    "iadd3_carry",
    // BAR.SYNC.DEFER_BLOCKING（`bar.sync N`）：barrier 编号在 word1 bit 22。
    "bar_sync",
    // I2F（`cvt.rn.f32.s32/u32`）：源在 w1（不是 byte3），w2 的 bit10 = signed。
    "i2f",
    // SHF.R（`shr.s32/u32`）：源在 w2 低字节、位移量在 w1、byte3 恒 RZ。
    "shf_r",
    // IMNMX（`max/min.s32/u32`）：w2 的 bit26 = max、bit9 = 有符号。
    "imnmx",
    // ISETP 的合并谓词（`mov.pred` 落地的副产物）：w2 的 bit23..25，7 = PT。
    "isetp_combine",
    // SEL / FSEL（`selp.b32|u32|f32`）：谓词也在 w2 的 bit23..25（取反 bit26）。
    "sel",
    // PRMT（`prmt.b32`）：w1 = 选择子、w2 低字节 = 第二个数据字。
    "prmt",
    // SHF 的 `.W` 档（`shf.l|r.wrap.b32`）：三源，w2 bit11 = `.W`、bit16 = `.HI`。
    "shf_wrap",
    // F2I（`cvt.*.f32`）：与 I2F 同形；w2 的 bit14..15 = 舍入、bit8 = 有符号。
    "f2i",
    // FRND（`cvt.*.f32.f32`）：与 F2I 同形，w2 的 bit14..15 = 舍入。
    "frnd",
    // 全局变量地址的 `c[0x4]` 档：与 c[0x0] 同 opcode，只差 w1 的 bank 字节 = 1。
    "global_cbank",
    // device call ABI：CALL.REL.NOINC（0x7944）/ RET.REL.NODEC（0x7950），w2 底 0x03c00000。
    "call_ret",
    // FSETP（`setp.*.f32`）：与 ISETP 同一位域，但比较码 4 位、无 0x70 尾。
    "fsetp",
    // 64 位减法的两半：`-Rb`（低半）/ `~Rb`（高半）—— 同一个 w1 bit31。
    "iadd3_sub",
    // ISETP 有符号（bit9）与 .EX（bit8 + 额外谓词）。
    "isetp_signed",
    // SHF.R.U64（64 位右移低半，funnel 型）：byte3 = Ra、w2 低字节 = Rc。
    "shr64",
    // `ld.global.nc.*` → `LDG.E.CONSTANT`：与 LDG.E 同 opcode，w2 多 bit15（0x8000）。
    "ldg_constant",
    // generic load（`ld.f32` / `ld.s32`，无状态空间）→ `LD.E`：opcode 0x7980、w2 0x0c101900。
    "ld_e_generic",
    // ATOMG / ATOMG.E.CAS（`atom.global.*`）：opcode 0x79a8 / 0x73a9，op 在 w2 的 bit23..26、
    // type 在 bit9..11（spike/atom/）。
    "atomg",
    // 位操作小件：POPC / BREV / FLO.U32（clz 的一半）+ IADD3 的一源取负（clz 的另一半）
    // + `neg.s32`（IADD3 的三源取负）+ `not.b32`（LOP3 LUT 0x33）—— 2026-12-24。
    "bits",
    // wmma：`HMMA.16816.F32`（0x723c，操作数是**寄存器组起点**）+ `WARPSYNC`（0x7948）——
    // 2026-12-25。
    "wmma",
    // cp.async：LDGSTS（0x7fae）+ LDGDEPBAR（0x79af）+ DEPBAR（0x791a）—— 2026-12-25。
    "cpasync",
    // f16 ↔ f32：F2FP（0x723e）/ HADD2.F32（0x7230）+ 16 位截断的 LOP3 0xffff —— 2026-12-25。
    "f16",
};

// 等待模型（spike/wait-model/）：相邻的「谓词写 → 读」把**前一条**的 stall 从 2 抬到 4。
// 判据：① 相邻的谓词 RAW → 前一条 stall_extra=2、w3 的 stall 字段 = 4；
//       ② 没有谓词 RAW 的相邻对（IADD3 两条）→ 一个字都不改。
// scoreboard 模型：访存读挂 wbar，读到它结果的指令在 wait_mask 里等那一位。
// 判据：① `LDS` 之后紧跟的消费者 wait_mask 有那一位、LDS 自己 wbar=0；
//       ② 写进编码：w3 的 bit14..16 = wbar、bit20..25 = wait_mask。
void test_scoreboards() {
    const Insn ld = ctxas::sass::parse_insn("LDS R4, [R2.64]").insn;
    const Insn use = ctxas::sass::parse_insn("IADD3 R5, R4, R1, RZ").insn;
    std::vector<Insn> v{ld, use};
    ctxas::sass::apply_scoreboards(v);
    CHECK(v[0].wbar == 0);
    CHECK(v[0].wait_mask == 0);
    CHECK((v[1].wait_mask & 0x01u) != 0);
    const ctxas::sass::EncodeResult enc = ctxas::sass::encode(v[0]);
    CHECK(enc.ok());
    CHECK(((word_of(enc, 3) >> 14) & 7u) == 0u);  // wbar = 0
    CHECK(((word_of(enc, 3) >> 20) & 0x3fu) == 0u);
    const ctxas::sass::EncodeResult enc2 = ctxas::sass::encode(v[1]);
    CHECK(((word_of(enc2, 3) >> 20) & 0x3fu) == 0x01u);
}

void test_wait_model() {
    const Insn a = ctxas::sass::parse_insn("ISETP.EQ.U32.AND P0, PT, R1, R1, PT").insn;
    const Insn b = ctxas::sass::parse_insn("ISETP.EQ.U32.AND P1, PT, R2, R2, P0").insn;
    std::vector<Insn> raw{a, b};
    ctxas::sass::apply_wait_model(raw);
    CHECK(raw[0].stall_extra == 2);
    CHECK(raw[1].stall_extra == 0);
    const ctxas::sass::EncodeResult enc = ctxas::sass::encode(raw[0]);
    CHECK(enc.ok());
    CHECK(((word_of(enc, 3) >> 9) & 0xfu) == 4u);  // 基准 2 + 2

    // ② 寄存器 RAW（2026-12 续）：整数管线 **5 拍**（实测，spike/wait-model §8）。
    //    `IADD3 R1, R2, R3, RZ` → `IADD3 R4, R1, R5, RZ`（后者读 R1）→ 前一条 stall_extra=5。
    const Insn w = ctxas::sass::parse_insn("IADD3 R1, R2, R3, RZ").insn;
    const Insn r = ctxas::sass::parse_insn("IADD3 R4, R1, R19, RZ").insn;
    std::vector<Insn> dep{w, r};
    ctxas::sass::apply_wait_model(dep);
    CHECK(dep[0].stall_extra == 5);
    // ③ 无依赖的一对（读的寄存器不是它写的）→ 一个字都不改。
    const Insn x = ctxas::sass::parse_insn("IADD3 R1, R2, R3, RZ").insn;
    const Insn y = ctxas::sass::parse_insn("IADD3 R4, R5, R6, RZ").insn;
    std::vector<Insn> plain{x, y};
    ctxas::sass::apply_wait_model(plain);
    CHECK(plain[0].stall_extra == 0);
    test_scoreboards();
}

int main() {
    // --- 1) golden 表驱动的双档断言 ---
    const char* dir = CTXAS_GOLDEN_DIR;
    int checked = 0;
    for (const char* name : kGoldenFiles) {
        const std::string path = std::string(dir) + "/" + name + ".txt";
        const std::vector<GoldenRow> rows = read_golden_file(path);
        if (rows.empty()) {
            std::fprintf(stderr, "FAILED: golden 表为空或缺失：%s\n", path.c_str());
            return 1;
        }
        for (const GoldenRow& row : rows) {
            // 解析走库里的 parse_insn —— 与 `ctxas emit-text` 同一份实现，
            // 这样「测试能解析」等价于「工具能解析」，不会两套逻辑悄悄漂移。
            const ctxas::sass::ParseResult parsed = ctxas::sass::parse_insn(row.text);
            if (!parsed.ok) {
                std::fprintf(stderr, "FAILED: 解析不了 golden 行：%s\n", row.text.c_str());
                return 1;
            }
            const ctxas::sass::EncodeResult encoded = ctxas::sass::encode(parsed.insn);
            if (!encoded.ok()) {
                std::fprintf(stderr, "FAILED: 编码失败(%s)：%s\n",
                             ctxas::sass::to_string(encoded.error), row.text.c_str());
                return 1;
            }
            // 形态档：前 12 字节必须与 ptxas 完全一致（word3 见下）。
            const std::string got = hex_of(encoded.bytes, 12);
            if (got != row.hex.substr(0, 24)) {
                std::fprintf(stderr, "FAILED(形态): %s\n  got  %s\n  want %s\n", row.text.c_str(),
                             got.c_str(), row.hex.substr(0, 24).c_str());
                ++ctxas::test::failures();
            }
            // word3（控制字）**故意不对照 golden**：这一层不做调度，用的是简化值
            // （见 encode.hpp 的边界说明）。拿它对 ptxas 会全红，那不是 bug。
            // 但要守住：必须是「我们声明过的那个值」，不能悄悄漂。
            // 按 op 区分，是因为 BRA 与 ISETP 的控制字和其余指令不同。
            char buf3[9];
            std::snprintf(buf3, sizeof(buf3), "%02x%02x%02x%02x", encoded.bytes[12],
                          encoded.bytes[13], encoded.bytes[14], encoded.bytes[15]);
            const std::string got3(buf3);
            const std::string want3 = want_word3_hex(parsed.insn.op);
            if (got3 != want3) {
                std::fprintf(stderr, "FAILED(word3): %s\n  got  %s\n  want %s\n", row.text.c_str(),
                             got3.c_str(), want3.c_str());
                ++ctxas::test::failures();
            }
            // 语义档：to_string 必须复现 golden 的文本。
            const std::string rendered = ctxas::sass::to_string(parsed.insn);
            if (rendered != row.text) {
                std::fprintf(stderr, "FAILED(语义): got \"%s\" want \"%s\"\n", rendered.c_str(),
                             row.text.c_str());
                ++ctxas::test::failures();
            }
            ++checked;
        }
    }
    CHECK(checked >= 17);
    test_wait_model();
    // --- 2) parse_text：多行 / 注释 / 错误位置 ---
    {
        std::vector<Insn> insns;
        std::string error;
        const std::string ok_text =
            "# 注释行\n"
            "IMAD.MOV.U32 R5, RZ, RZ, 0x2a\n"
            "\n"
            "EXIT\n";
        CHECK(ctxas::sass::parse_text(ok_text, insns, error));
        CHECK_EQ(static_cast<long long>(insns.size()), 2);

        const std::string bad_text = "EXIT\nNOT_AN_INSN R0\n";
        CHECK(!ctxas::sass::parse_text(bad_text, insns, error));
        // 报错要指出行号（否则用户不知道哪行错）。
        CHECK(error.find("第 2 行") != std::string::npos);
    }

    // --- 2b) 寄存器源（reg-reg 形态）---
    //
    // 这两条的字节来自两条独立证据：
    //   * `SHF.L.U32 R5, R0, R5, RZ`：与 ptxas 实测字节完全一致（spike/sass-regop）；
    //   * `IADD3 R5, R0, R6, RZ`：拿不到 ptxas 样本（编译器对 a+b 一律用 IMAD.IADD），
    //     改用 round-trip 验证 —— 我们的字节喂给 nvdisasm 解出来就是这条指令
    //     （spike/sass-regop/verify.py）。
    {
        const auto shf = ctxas::sass::parse_insn("SHF.L.U32 R5, R0, R5, RZ");
        CHECK(shf.ok);
        const auto bytes = ctxas::sass::encode(shf.insn).bytes;
        // word0 = 0x00057219：注意 bit 11 是**清掉**的（常量形态是 0x7a19）
        CHECK_EQ(static_cast<long long>(bytes[0]), 0x19);
        CHECK_EQ(static_cast<long long>(bytes[1]), 0x72);
        CHECK_EQ(static_cast<long long>(bytes[2]), 0x05);  // dst = R5
        CHECK_EQ(static_cast<long long>(bytes[3]), 0x00);  // 第一源 = R0
        CHECK_EQ(static_cast<long long>(bytes[4]), 0x05);  // 第二源 = R5（word1）

        const auto iadd = ctxas::sass::parse_insn("IADD3 R5, R0, R6, RZ");
        CHECK(iadd.ok);
        const auto iadd_bytes = ctxas::sass::encode(iadd.insn).bytes;
        CHECK_EQ(static_cast<long long>(iadd_bytes[0]), 0x10);
        CHECK_EQ(static_cast<long long>(iadd_bytes[1]), 0x72);  // 0x7210（bit11 清）
        CHECK_EQ(static_cast<long long>(iadd_bytes[4]), 0x06);  // 第二源 = R6
        // 渲染要能还原出原文本（语义档）
        CHECK(ctxas::sass::to_string(iadd.insn) == "IADD3 R5, R0, R6, RZ");
        CHECK(ctxas::sass::to_string(shf.insn) == "SHF.L.U32 R5, R0, R5, RZ");
    }

    // --- 3) 编码器的边界：非法输入必须报错，而不是编出垃圾字节 ---
    {
        Insn insn;
        insn.op = Op::Iadd3;
        insn.dst = 256;  // 超范围
        CHECK(!ctxas::sass::encode(insn).ok());
    }
    {
        Insn insn;
        insn.op = Op::MovConst;
        insn.dst = 2;
        insn.imm = 0x162;  // 不对齐 4 字节
        insn.imm_is_const = true;
        CHECK(!ctxas::sass::encode(insn).ok());
    }
    {
        Insn insn;
        insn.op = Op::StgE;
        insn.dst = 5;
        insn.addr_reg = 2;
        insn.imm = 1u << 24;  // 超出 24 位偏移
        CHECK(!ctxas::sass::encode(insn).ok());
    }
    {
        // STG 的数据寄存器在 word1、LDG 的在 word0 —— 这条断言把非对称性钉死在测试里：
        // 若哪天有人"顺手统一"了两者的编码，这里会红。
        Insn stg;
        stg.op = Op::StgE;
        stg.dst = 7;
        stg.addr_reg = 2;
        const auto stg_bytes = ctxas::sass::encode(stg).bytes;
        CHECK_EQ(static_cast<long long>(stg_bytes[2]), 0);  // word0 byte2 为 0
        CHECK_EQ(static_cast<long long>(stg_bytes[4]), 7);  // 数据寄存器在 word1
        CHECK_EQ(static_cast<long long>(stg_bytes[3]), 2);  // 地址寄存器在 word0 byte3

        Insn ldg;
        ldg.op = Op::LdgE;
        ldg.dst = 7;
        ldg.addr_reg = 2;
        const auto ldg_bytes = ctxas::sass::encode(ldg).bytes;
        CHECK_EQ(static_cast<long long>(ldg_bytes[2]), 7);  // 目的寄存器在 word0 byte2
        CHECK_EQ(static_cast<long long>(ldg_bytes[3]), 2);
    }

    // BRA：谓词编码在 opcode 高 4 位（bit12..14 谓词号、bit15 取反）。
    // 期望值全部来自 spike/mb-branch/ 里 l1.cubin 的真实字节（11 条 BRA 对照）。
    {
        struct Case {
            std::uint8_t pred;
            bool not_;
            long long want;  // 期望的 word0 低 16 位
        };
        const Case cases[] = {
            {0, false, 0x0947},  // @P0
            {1, false, 0x1947},  // @P1
            {0, true, 0x8947},   // @!P0
            {1, true, 0x9947},   // @!P1
            {7, false, 0x7947},  // 无条件
        };
        for (const auto& c : cases) {
            Insn bra;
            bra.op = Op::Bra;
            bra.pred = c.pred;
            bra.pred_not = c.not_;
            bra.imm = 0x100;  // 随便给个偏移，这里只验 opcode
            const auto bytes = ctxas::sass::encode(bra).bytes;
            const long long w0 = bytes[0] | (bytes[1] << 8);
            CHECK_EQ(w0, c.want);
            // word2 = 0x03800000（小端 00 00 80 03）—— 与 EXIT 同值。
            // 中途曾改成 0x0383ffff，那是拿「跳到自己」的死代码 BRA 当样本得来的，
            // 两条真条件分支都是 0x03800000，已回退。
            CHECK_EQ(static_cast<long long>(bytes[8]), 0x00);
            CHECK_EQ(static_cast<long long>(bytes[9]), 0x00);
            CHECK_EQ(static_cast<long long>(bytes[10]), 0x80);
            CHECK_EQ(static_cast<long long>(bytes[11]), 0x03);
        }
        // 负偏移要按位模式原样写进 word1（目标 = 自身 + imm + 16）。
        Insn back;
        back.op = Op::Bra;
        back.pred = 7;
        back.imm = 0xFFFFFFF0u;  // -16
        const auto b = ctxas::sass::encode(back).bytes;
        CHECK_EQ(static_cast<long long>(b[4]), 0xF0);
        CHECK_EQ(static_cast<long long>(b[5]), 0xFF);
        CHECK_EQ(static_cast<long long>(b[6]), 0xFF);
        CHECK_EQ(static_cast<long long>(b[7]), 0xFF);
    }

    run_sub_tests();
    return ctxas::test::summary("sass_encode");
}

// `main` 已经顶到 200 行的门限 —— 尾巴这几个 case 收进一个小函数。
void run_sub_tests() {
    test_branch_parse();
    test_fp_arith();
    test_ffma();
    test_isetp();
    test_bra_cond_golden();
    test_neg_a_combo_rejected();
}

// `iadd3_neg_a`（第一源取负 = w2 bit8）只在**普通** IADD3 上量过字节；与进位形态
// （`.X` 的 `carry_in` / 带 `carry_out` 的低半）**组合**没量过 —— 编码必须拒，
// 否则 `iadd3_word2` 会静默丢一位（错值）。见 `encode.cpp: validate`。
void test_neg_a_combo_rejected() {
    const ctxas::sass::Insn base = ctxas::sass::parse_insn("IADD3 R6, -R6, 0x1f, RZ").insn;
    CHECK(base.iadd3_neg_a);
    CHECK(ctxas::sass::encode(base).ok());  // 单独用：能编
    ctxas::sass::Insn with_carry_in = base;
    with_carry_in.carry_in = 0;
    CHECK(ctxas::sass::encode(with_carry_in).error == ctxas::sass::EncodeError::BadOperandCombo);
    ctxas::sass::Insn with_carry_out = base;
    with_carry_out.carry_out = 6;
    CHECK(ctxas::sass::encode(with_carry_out).error == ctxas::sass::EncodeError::BadOperandCombo);
}

// 分支解析的用例单独成函数：全塞进 main 会把它顶过 CCN 阈值。
void test_branch_parse() {
    using ctxas::sass::Insn;
    using ctxas::sass::Op;
    // 标签 + 分支：parse_text 两遍算偏移。
    //   0: NOP      <- .L_x_0 指向第 1 条
    //   1: NOP
    //   2: BRA .L_x_0   -> 目标(1) - 自身(2) = -1 条 = -16 字节，再减 16 得 -32
    {
        const std::string src = "NOP\n.L_x_0:\nNOP\nBRA .L_x_0\n";
        std::vector<Insn> insns;
        std::string err;
        CHECK(ctxas::sass::parse_text(src, insns, err));
        CHECK_EQ(insns.size(), 3u);
        if (insns.size() == 3) {
            CHECK(insns[2].op == Op::Bra);
            CHECK_EQ(static_cast<long long>(static_cast<std::int32_t>(insns[2].imm)), -32);
            CHECK_EQ(static_cast<long long>(insns[2].pred), 7);  // 无条件
        }

        // 带谓词前缀的写法也要认。
        const std::string src2 = "NOP\n.L_y:\nBRA @!P0\n";
        err.clear();
        CHECK(!ctxas::sass::parse_text(src2, insns,
                                       err));  // @!P0 在助记符位置前，这里写成后缀应当失败
    }

    // 前向分支：目标在后面，偏移为正。
    {
        const std::string src = "BRA .L_f\nNOP\n.L_f:\nNOP\n";
        std::vector<Insn> insns;
        std::string err;
        CHECK(ctxas::sass::parse_text(src, insns, err));
        CHECK_EQ(insns.size(), 3u);
        if (insns.size() == 3) {
            // 0: BRA, 目标 2 -> (2-0)*16-16 = 16
            CHECK_EQ(static_cast<long long>(static_cast<std::int32_t>(insns[0].imm)), 16);
        }
    }

    // 谓词前缀单独验一条：`@!P0 BRA .L_x_0`。
    {
        const std::string src = "@!P0 BRA .L_x_0\n.L_x_0:\nNOP\n";
        std::vector<Insn> insns;
        std::string err;
        CHECK(ctxas::sass::parse_text(src, insns, err));
        CHECK_EQ(insns.size(), 2u);
        if (insns.size() == 2) {
            CHECK_EQ(static_cast<long long>(insns[0].pred), 0);
            CHECK(insns[0].pred_not);
        }
    }
}

// FADD / FMUL 的编码对照：样本全部来自 spike/sass-fadd 的 ptxas 实测。
// w3 一律是 kControlWord —— 我们不复现 ptxas 的调度值（见文件头说明）。
void test_fp_arith() {
    using ctxas::sass::Insn;
    using ctxas::sass::Op;

    struct Case {
        Op op;
        int dst;
        int src_tail;
        int src2_reg;
        std::uint32_t imm;
        bool imm_is_const;
        std::uint32_t w0;
        std::uint32_t w1;
        std::uint32_t w2;
        const char* text;
    };
    // 实测字节（ptxas 的 w3 是调度值，我们不比；见文件头说明）。
    //   FADD R5, R5, c[0x0][0x16c]   0x05057621 0x00005b00 0x00000000
    //   FADD R0, R0, R3              0x00007221 0x00000003 0x00000000
    //   FMUL R5, R5, c[0x0][0x16c]   0x05057a20 0x00005b00 0x00400000
    const Case cases[] = {
        {Op::FaddConst, 5, 5, -1, 0x16c, true, 0x05057621u, 0x00005b00u, 0x00000000u,
         "FADD R5, R5, c[0x0][0x16c]"},
        {Op::FaddReg, 0, 0, 3, 0, false, 0x00007221u, 0x00000003u, 0x00000000u, "FADD R0, R0, R3"},
        {Op::FmulConst, 5, 5, -1, 0x16c, true, 0x05057a20u, 0x00005b00u, 0x00400000u,
         "FMUL R5, R5, c[0x0][0x16c]"},
    };
    for (const Case& c : cases) {
        Insn i;
        i.op = c.op;
        i.dst = c.dst;
        i.src_tail = c.src_tail;
        i.src2_reg = c.src2_reg;
        i.imm = c.imm;
        i.imm_is_const = c.imm_is_const;
        const auto r = ctxas::sass::encode(i);
        CHECK(r.ok());
        // 形态档：前三个 word 必须与 ptxas 逐字节一致。
        const std::uint32_t want[3] = {c.w0, c.w1, c.w2};
        for (std::size_t k = 0; k < 3; ++k) {
            std::uint32_t got = 0;
            for (std::size_t b = 0; b < 4; ++b) {
                got |= static_cast<std::uint32_t>(r.bytes[k * 4 + b]) << (b * 8);
            }
            CHECK_EQ(static_cast<long long>(got), static_cast<long long>(want[k]));
        }
        // 语义档：文本要能复现同一行 SASS。
        CHECK(ctxas::sass::to_string(i) == std::string(c.text));
    }
}

// FFMA（`fma.rn.f32`）—— 字节全部来自 spike/ffma/ 的 ptxas 实测。
//   `FFMA R5, R0, R5, R7`        w0=0x00057223 w1=0x00000005 w2=0x00000007
//   `FFMA R7, R0, 2, R7`（0x40000000） w0=0x00077823 w1=0x40000000 w2=0x00000007
// 字段与 IMAD 同构：Rd=w0.byte2、Ra=w0.byte3、Rb=w1、**Rc=w2 低字节**。
void test_ffma() {
    using ctxas::sass::Insn;
    using ctxas::sass::Op;
    {
        Insn i;
        i.op = Op::FfmaReg;
        i.dst = 5;
        i.src_tail = 0;
        i.src2_reg = 5;  // Rb = R5
        i.rc_reg = 7;    // Rc = R7
        const auto r = ctxas::sass::encode(i);
        CHECK(r.ok());
        CHECK_EQ(word_of(r, 0), 0x00057223u);
        CHECK_EQ(word_of(r, 1), 0x00000005u);
        CHECK_EQ(word_of(r, 2), 0x00000007u);
        CHECK(ctxas::sass::to_string(i) == "FFMA R5, R0, R5, R7");
    }
    {
        Insn i;
        i.op = Op::FfmaImm;
        i.dst = 7;
        i.src_tail = 0;
        i.rc_reg = 7;
        i.imm = 0x40000000u;  // 2.0f 的位模式
        i.imm_is_const = false;
        const auto r = ctxas::sass::encode(i);
        CHECK(r.ok());
        CHECK_EQ(word_of(r, 0), 0x00077823u);
        CHECK_EQ(word_of(r, 1), 0x40000000u);
        CHECK_EQ(word_of(r, 2), 0x00000007u);
        CHECK(ctxas::sass::to_string(i) == "FFMA R7, R0, 0x40000000, R7");
    }
}

// ISETP 的字节对照：样本全部来自 spike/sass-pred 的实测（含改字节验证的比较码）。
void test_isetp() {
    using ctxas::sass::CmpCode;
    using ctxas::sass::Insn;
    using ctxas::sass::Op;

    // ISETP.GE.U32.AND P0, PT, R0, R3, PT
    //   实测 w0=0x0000720c w1=0x3 w2=0x03f06070 w3=0x000fe400
    {
        Insn i;
        i.op = Op::IsetpReg;
        i.cmp = CmpCode::GE;
        i.dst = 0;       // P0
        i.src_tail = 0;  // R0
        i.src2_reg = 3;  // R3
        const auto r = ctxas::sass::encode(i);
        CHECK(r.ok());
        CHECK_EQ(word_of(r, 0), 0x0000720cu);
        CHECK_EQ(word_of(r, 1), 0x3u);
        CHECK_EQ(word_of(r, 2), 0x03f06070u);
        CHECK_EQ(word_of(r, 3), 0x000fe400u);
        CHECK(ctxas::sass::to_string(i) == "ISETP.GE.U32.AND P0, PT, R0, R3, PT");
    }

    // 同一个比较关系换 P1：只有 word2 的 bit 17 变（谓词号 << 17）。
    {
        Insn i;
        i.op = Op::IsetpReg;
        i.cmp = CmpCode::GE;
        i.dst = 1;
        i.src_tail = 0;
        i.src2_reg = 3;
        const auto r = ctxas::sass::encode(i);
        CHECK_EQ(word_of(r, 2), 0x03f26070u);
    }

    // 比较码：LT/EQ/LE/GT 各自只差 word2 的 bit 12..14。
    {
        struct Case {
            CmpCode cmp;
            std::uint32_t w2;
            const char* text;
        };
        const Case cases[] = {
            {CmpCode::LT, 0x03f01070u, "ISETP.LT.U32.AND P0, PT, R0, R3, PT"},
            {CmpCode::EQ, 0x03f02070u, "ISETP.EQ.U32.AND P0, PT, R0, R3, PT"},
            {CmpCode::LE, 0x03f03070u, "ISETP.LE.U32.AND P0, PT, R0, R3, PT"},
            {CmpCode::GT, 0x03f04070u, "ISETP.GT.U32.AND P0, PT, R0, R3, PT"},
        };
        for (const Case& c : cases) {
            Insn i;
            i.op = Op::IsetpReg;
            i.cmp = c.cmp;
            i.dst = 0;
            i.src_tail = 0;
            i.src2_reg = 3;
            const auto r = ctxas::sass::encode(i);
            CHECK_EQ(word_of(r, 2), c.w2);
            CHECK(ctxas::sass::to_string(i) == c.text);
        }
    }

    // 第一源在 word0 的 byte3（改字节实测：byte3=5 -> Ra 变成 R5）。
    {
        Insn i;
        i.op = Op::IsetpReg;
        i.cmp = CmpCode::GE;
        i.dst = 0;
        i.src_tail = 5;
        i.src2_reg = 3;
        const auto r = ctxas::sass::encode(i);
        CHECK_EQ(word_of(r, 0), 0x0500720cu);
    }
}

// 从 golden 的 hex 里取第 k 个 32-bit word（小端）。
std::uint32_t word_from_hex(const std::string& hex, int k) {
    std::uint32_t w = 0;
    for (int i = 3; i >= 0; --i) {
        w = (w << 8) |
            static_cast<std::uint32_t>(std::stoul(hex.substr(k * 8 + i * 2, 2), nullptr, 16));
    }
    return w;
}

// 真条件分支的 golden 对照。
//
// 文本是 `@!P0 BRA `(.L_x_0)` —— 偏移要靠上下文算，单条 parse 恢复不出来，
// 所以 imm 从 golden 的 word1 反读，只对照前 12 字节（word3 是调度值，不比对）。
void test_bra_cond_golden() {
    const std::string path = std::string(CTXAS_GOLDEN_DIR) + "/bra_cond.txt";
    const std::vector<GoldenRow> rows = read_golden_file(path);
    CHECK(!rows.empty());
    for (const GoldenRow& row : rows) {
        const ctxas::sass::ParseResult parsed = ctxas::sass::parse_insn(row.text);
        CHECK(parsed.ok);
        if (!parsed.ok) {
            continue;
        }
        Insn bra = parsed.insn;
        bra.imm = word_from_hex(row.hex, 1);
        const auto enc = ctxas::sass::encode(bra);
        CHECK(enc.ok());
        const std::string got = hex_of(enc.bytes, 12);
        const std::string want = row.hex.substr(0, 24);
        CHECK(got == want);
        if (got != want) {
            std::fprintf(stderr, "FAILED(bra_cond): %s\n  got  %s\n  want %s\n", row.text.c_str(),
                         got.c_str(), want.c_str());
        }
    }
}
