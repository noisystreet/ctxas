#include "sass/parse.hpp"

#include <cstdio>

namespace ctxas::sass {
namespace {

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

// `R12` / `RZ` → 寄存器号；不是寄存器返回 -1。
int parse_reg(const std::string& tok) {
    if (tok == "RZ") {
        return kRz;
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

// `c[0x0][0x160]` → 偏移。
bool parse_const(const std::string& tok, std::uint32_t& out) {
    const std::string prefix = "c[0x0][";
    if (tok.rfind(prefix, 0) != 0 || tok.back() != ']') {
        return false;
    }
    const std::string inner = tok.substr(prefix.size(), tok.size() - prefix.size() - 1);
    return std::sscanf(inner.c_str(), "%x", &out) == 1;
}

// `UR4` → uniform register 号；不是 UR 返回 -1。
int parse_ur(const std::string& tok) {
    if (tok.size() < 3 || tok[0] != 'U' || tok[1] != 'R') {
        return -1;
    }
    int value = 0;
    for (std::size_t i = 2; i < tok.size(); ++i) {
        if (tok[i] < '0' || tok[i] > '9') {
            return -1;
        }
        value = value * 10 + (tok[i] - '0');
    }
    return value;
}

bool parse_hex(const std::string& tok, std::uint32_t& out) {
    return tok.rfind("0x", 0) == 0 && std::sscanf(tok.c_str(), "%x", &out) == 1;
}

// `[R2.64]` / `[R4.64+0x10]` → 地址寄存器 + 字节偏移。
bool parse_addr(const std::string& tok, int& reg, std::uint32_t& offset) {
    if (tok.size() < 3 || tok.front() != '[' || tok.back() != ']') {
        return false;
    }
    std::string inner = tok.substr(1, tok.size() - 2);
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

// 源操作数：`c[0x0][off]` 优先，其次寄存器（reg-reg 形态），最后纯立即数。
bool find_source(const std::vector<std::string>& ops, Insn& insn) {
    for (const std::string& tok : ops) {
        std::uint32_t value = 0;
        if (parse_const(tok, value)) {
            insn.imm = value;
            insn.imm_is_const = true;
            return true;
        }
    }
    // 第二源是寄存器。**必须按 op 限定**：`IMAD.MOV.U32 Rd, RZ, RZ, src` 也有 4 个操作数，
    // 但它的 src 在 ops[3]，ops[2] 是个占位 RZ —— 不限定就会把占位符当成源（第一版就这么错了）。
    const bool three_src = insn.op == Op::Iadd3 || insn.op == Op::Lop3 || insn.op == Op::ShfL;
    if (three_src && ops.size() > 2) {
        const int reg = parse_reg(ops[2]);
        if (reg >= 0) {
            insn.src2_reg = reg;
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

// `ULDC.64 UR4, c[0x0][0x118]`：目标是 uniform register，源一定是常量 bank。
ParseResult parse_uldc_insn(const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() < 2) {
        return result;
    }
    Insn insn;
    insn.op = Op::Uldc64;
    insn.dst = parse_ur(ops[0]);
    if (insn.dst < 0) {
        return result;
    }
    std::uint32_t offset = 0;
    if (!parse_const(ops[1], offset)) {
        return result;
    }
    insn.imm = offset;
    insn.imm_is_const = true;
    result.insn = insn;
    result.ok = true;
    return result;
}

ParseResult parse_reg_insn(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    Op op = Op::Exit;
    if (!op_from_mnemonic(mnemonic, op)) {
        return result;
    }
    Insn insn;
    insn.op = op;
    const std::vector<std::string> ops = split_operands(operands);
    parse_dst_and_tail(ops, insn);

    const bool have_source = find_source(ops, insn);
    if (insn.op == Op::ImadMovImm && insn.imm_is_const) {
        insn.op = Op::ImadMovConst;
    }
    if (insn.op == Op::Lop3) {
        find_lut(ops, insn);
    }
    result.insn = insn;
    result.ok = have_source || insn.op == Op::MovConst;
    return result;
}

// `STG.E [R2.64+0x10], R5` / `LDG.E R3, [R2.64]` / `STG.E.U8 [R2.64], R5`
//
// 单独一条路径：访存的字段位置与寄存器型不同（见 instruction.hpp 注释），
// 硬塞进寄存器型那条只会让两边都难读。
ParseResult parse_mem_insn(const std::string& mnemonic, const std::string& operands) {
    ParseResult result;
    const std::vector<std::string> ops = split_operands(operands);
    if (ops.size() < 2) {
        return result;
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
        return result;
    }
    insn.imm = offset;
    insn.dst = parse_reg(data_tok);
    result.insn = insn;
    result.ok = true;
    return result;
}

}  // namespace

ParseResult parse_insn(const std::string& text) {
    const std::size_t space = text.find(' ');
    const std::string mnemonic = space == std::string::npos ? text : text.substr(0, space);
    if (mnemonic == "EXIT" || mnemonic == "NOP") {
        ParseResult result;
        result.insn = Insn{mnemonic == "EXIT" ? Op::Exit : Op::Nop};
        result.ok = true;
        return result;
    }
    if (space == std::string::npos) {
        return ParseResult{};
    }
    const std::string operands = text.substr(space + 1);
    // 按助记符分派：**不能看有没有方括号** —— `c[0x0][0x28]` 里也有，
    // 那会把常量引用的寄存器型指令误判成访存。
    if (mnemonic.rfind("STG", 0) == 0 || mnemonic.rfind("LDG", 0) == 0) {
        return parse_mem_insn(mnemonic, operands);
    }
    if (mnemonic.rfind("ULDC", 0) == 0) {
        return parse_uldc_insn(operands);
    }
    return parse_reg_insn(mnemonic, operands);
}

bool parse_text(const std::string& text, std::vector<Insn>& out, std::string& error) {
    out.clear();
    std::size_t line_no = 0;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const std::size_t end = text.find('\n', pos);
        const std::string line =
            text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        pos = end == std::string::npos ? text.size() + 1 : end + 1;
        ++line_no;

        if (line.empty() || line[0] == '#') {
            continue;
        }
        const ParseResult parsed = parse_insn(line);
        if (!parsed.ok) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "第 %zu 行解析失败：", line_no);
            error = buf + line;
            return false;
        }
        out.push_back(parsed.insn);
    }
    return true;
}

}  // namespace ctxas::sass
