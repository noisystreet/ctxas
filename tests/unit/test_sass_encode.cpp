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

#include "sass/encode.hpp"
#include "sass/instruction.hpp"
#include "support/check.hpp"

namespace {

using ctxas::sass::Insn;
using ctxas::sass::MemWidth;
using ctxas::sass::Op;

// --- 极简 SASS 文本解析（只为解析 golden 表里的行，不追求通用）---

std::vector<std::string> split_operands(const std::string& after_mnemonic) {
    std::vector<std::string> parts;
    std::string cur;
    for (char c : after_mnemonic) {
        if (c == ',') {
            parts.push_back(cur);
            cur.clear();
            continue;
        }
        cur.push_back(c);
    }
    parts.push_back(cur);
    for (std::string& p : parts) {
        while (!p.empty() && p.front() == ' ') {
            p.erase(p.begin());
        }
        while (!p.empty() && p.back() == ' ') {
            p.pop_back();
        }
    }
    return parts;
}

// 从 `R12` / `RZ` 取寄存器号；不是寄存器返回 -1。
int parse_reg(const std::string& tok) {
    if (tok == "RZ") {
        return ctxas::sass::kRz;
    }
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

// 从 `c[0x0][0x160]` 取偏移；不是常量引用返回 false。
bool parse_const(const std::string& tok, std::uint32_t& out) {
    const std::string prefix = "c[0x0][";
    if (tok.rfind(prefix, 0) != 0 || tok.back() != ']') {
        return false;
    }
    const std::string inner = tok.substr(prefix.size(), tok.size() - prefix.size() - 1);
    return std::sscanf(inner.c_str(), "%x", &out) == 1;
}

bool parse_hex(const std::string& tok, std::uint32_t& out) {
    return tok.rfind("0x", 0) == 0 && std::sscanf(tok.c_str(), "%x", &out) == 1;
}

struct Parsed {
    Insn insn;
    bool ok = false;
};

// 助记符 → Op。只认 golden 表里出现过的这几种，其余返回 false。
bool op_from_mnemonic(const std::string& mnemonic, Op& out) {
    if (mnemonic.rfind("IMAD.MOV", 0) == 0) {
        out = Op::ImadMovImm;  // Const 形态由源类型再改
        return true;
    }
    if (mnemonic == "MOV") {
        out = Op::MovConst;
        return true;
    }
    if (mnemonic.rfind("IADD3", 0) == 0) {
        out = Op::Iadd3;
        return true;
    }
    if (mnemonic.rfind("LOP3", 0) == 0) {
        out = Op::Lop3;
        return true;
    }
    if (mnemonic.rfind("SHF.L", 0) == 0) {
        out = Op::ShfL;
        return true;
    }
    return false;
}

// 源操作数：`c[0x0][off]` 优先，其次纯立即数。
bool find_source(const std::vector<std::string>& ops, Insn& insn) {
    for (const std::string& tok : ops) {
        std::uint32_t value = 0;
        if (parse_const(tok, value)) {
            insn.imm = value;
            insn.imm_is_const = true;
            return true;
        }
    }
    for (const std::string& tok : ops) {
        std::uint32_t value = 0;
        if (parse_hex(tok, value)) {
            insn.imm = value;
            insn.imm_is_const = false;
            return true;
        }
    }
    return false;
}

// LOP3 的 LUT 是最后一个 `0xNN`（`!PT` 之前那个）。
void find_lut(const std::vector<std::string>& ops, Insn& insn) {
    for (auto it = ops.rbegin(); it != ops.rend(); ++it) {
        std::uint32_t value = 0;
        if (parse_hex(*it, value) && value <= 0xff) {
            insn.lut = static_cast<std::uint8_t>(value);
            return;
        }
    }
}

// 目标寄存器与 word0 的 byte3。第二个操作数是寄存器时它就是 byte3；
// 否则（`MOV Rd, c[...]`）byte3 为 0。
void parse_dst_and_tail(const std::vector<std::string>& ops, Insn& insn) {
    insn.dst = parse_reg(ops[0]);
    const int tail = ops.size() > 1 ? parse_reg(ops[1]) : -1;
    insn.src_tail = tail >= 0 ? tail : 0;
}

Parsed parse_sass(const std::string& text) {
    Parsed parsed;
    const std::size_t space = text.find(' ');
    const std::string mnemonic = space == std::string::npos ? text : text.substr(0, space);
    if (mnemonic == "EXIT") {
        parsed.insn = Insn{Op::Exit};
        parsed.ok = true;
        return parsed;
    }
    Op op = Op::Exit;
    if (space == std::string::npos || !op_from_mnemonic(mnemonic, op)) {
        return parsed;
    }

    Insn insn;
    insn.op = op;
    const std::vector<std::string> ops = split_operands(text.substr(space + 1));
    parse_dst_and_tail(ops, insn);

    const bool have_source = find_source(ops, insn);
    if (insn.op == Op::ImadMovImm && insn.imm_is_const) {
        insn.op = Op::ImadMovConst;
    }
    if (insn.op == Op::Lop3) {
        find_lut(ops, insn);
    }

    parsed.insn = insn;
    parsed.ok = have_source || insn.op == Op::MovConst;
    return parsed;
}

// `[R2.64]` / `[R4.64+0x10]` → 地址寄存器 + 字节偏移。
bool parse_addr(const std::string& tok, int& reg, std::uint32_t& offset) {
    if (tok.size() < 3 || tok.front() != '[' || tok.back() != ']') {
        return false;
    }
    std::string inner = tok.substr(1, tok.size() - 2);  // R4.64+0x10
    offset = 0;
    const std::size_t plus = inner.find('+');
    if (plus != std::string::npos) {
        if (!parse_hex(inner.substr(plus + 1), offset)) {
            return false;
        }
        inner = inner.substr(0, plus);
    }
    const std::size_t dot = inner.find('.');  // 去掉 `.64`
    if (dot != std::string::npos) {
        inner = inner.substr(0, dot);
    }
    reg = parse_reg(inner);
    return reg >= 0;
}

// `STG.E [R2.64+0x10], R5` / `LDG.E R3, [R2.64]` / `STG.E.U8 [R2.64], R5`
// 单独一条路径：访存的字段位置与寄存器型不同（见 instruction.hpp 的注释），
// 硬塞进 parse_sass 只会让两边都难读。
Parsed parse_mem_sass(const std::string& text) {
    Parsed parsed;
    const std::size_t space = text.find(' ');
    if (space == std::string::npos) {
        return parsed;
    }
    const std::string mnemonic = text.substr(0, space);
    const std::vector<std::string> ops = split_operands(text.substr(space + 1));
    if (ops.size() < 2) {
        return parsed;
    }

    Insn insn;
    const bool is_stg = mnemonic.rfind("STG", 0) == 0;
    insn.op = is_stg ? Op::StgE : Op::LdgE;
    insn.width = mnemonic.find(".U8") != std::string::npos ? MemWidth::U8 : MemWidth::U32;

    // STG 的语法是 `[addr], data`，LDG 是 `data, [addr]` —— 地址总在带方括号的那侧。
    const std::string& addr_tok = is_stg ? ops[0] : ops[1];
    const std::string& data_tok = is_stg ? ops[1] : ops[0];
    std::uint32_t offset = 0;
    if (!parse_addr(addr_tok, insn.addr_reg, offset)) {
        return parsed;
    }
    insn.imm = offset;
    insn.dst = parse_reg(data_tok);
    parsed.insn = insn;
    parsed.ok = true;
    return parsed;
}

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

int main() {
    // --- 1) golden 表驱动的逐字节断言 ---
    const char* dir = CTXAS_GOLDEN_DIR;
    const char* files[] = {
        "imad_mov_imm",  "imad_mov_imm_small", "imad_mov_const",  "mov_const",
        "iadd3_reg",     "lop3_and",           "lop3_or",         "lop3_xor",
        "shf_l",         "stg_e_u32_off0",     "stg_e_u32_off16", "stg_e_u32_off400",
        "stg_e_u8_off0", "ldg_e_u32_off0",     "ldg_e_u32_off16",
    };

    int checked = 0;
    for (const char* name : files) {
        const std::string path = std::string(dir) + "/" + name + ".txt";
        const std::vector<GoldenRow> rows = read_golden_file(path);
        if (rows.empty()) {
            std::fprintf(stderr, "FAILED: golden 表为空或缺失：%s\n", path.c_str());
            return 1;
        }
        for (const GoldenRow& row : rows) {
            // 按助记符分派，**不能看有没有方括号** —— `c[0x0][0x28]` 里也有，
            // 那会把常量引用的寄存器型指令误判成访存（第一版就踩了这个）。
            const bool is_mem_row = row.text.rfind("STG", 0) == 0 || row.text.rfind("LDG", 0) == 0;
            const Parsed parsed = is_mem_row ? parse_mem_sass(row.text) : parse_sass(row.text);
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
            // word3：必须是我们声明的固定控制字。
            const std::uint32_t word3 = static_cast<std::uint32_t>(encoded.bytes[12]) |
                                        (static_cast<std::uint32_t>(encoded.bytes[13]) << 8) |
                                        (static_cast<std::uint32_t>(encoded.bytes[14]) << 16) |
                                        (static_cast<std::uint32_t>(encoded.bytes[15]) << 24);
            CHECK_EQ(static_cast<long long>(word3),
                     static_cast<long long>(ctxas::sass::kControlWord));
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

    // --- 2) 编码器的边界：非法输入必须报错，而不是编出垃圾字节 ---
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

    return ctxas::test::summary("sass_encode");
}
