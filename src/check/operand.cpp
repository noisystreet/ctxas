#include "ctxas/check/operand.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <utility>

#include "ctxas/ptx/statement.hpp"

namespace ctxas {
namespace {

constexpr std::uint32_t arity_mask(std::initializer_list<int> counts) {
    std::uint32_t mask = 0;
    for (const int c : counts) {
        mask |= 1u << c;
    }
    return mask;
}

struct ArityRow {
    std::string_view base;
    std::uint32_t allowed;  // bit n = 「n 个操作数」允许
};

// 40 个基础助记符的**允许操作数个数**，来自 `spike/operand-arity/arity.txt`
// （hacc 99 个真实产物的普查）。与 R3 的 kMnemonics 同一份普查、同一组 base。
// 表外助记符放行；hacc 新增指令形态时重跑普查再改这张表（同 R3 的维护口径）。
constexpr std::array<ArityRow, 40> kArity = {{
    {"ld", arity_mask({2})},        {"st", arity_mask({2})},
    {"add", arity_mask({3})},       {"mov", arity_mask({2})},
    {"bra", arity_mask({1})},       {"cvta", arity_mask({2})},
    {"mul", arity_mask({3})},       {"ret", arity_mask({0})},
    {"setp", arity_mask({3})},      {"atom", arity_mask({3, 4})},  // cas 多一个比较值
    {"shr", arity_mask({3})},       {"shl", arity_mask({3})},
    {"bar", arity_mask({1, 2, 3})},  // bar.sync 1 个；bar.red 实测 2 个和 3 个都有
    {"selp", arity_mask({4})},      {"and", arity_mask({3})},
    {"cvt", arity_mask({2})},       {"mad", arity_mask({4})},
    {"wmma", arity_mask({2, 4})},  // load/store 2 个、mma 4 个
    {"fma", arity_mask({4})},       {"sub", arity_mask({3})},
    {"call", arity_mask({2, 3})},   // 无返回值 / 有返回值
    {"cp", arity_mask({0, 1, 3})},  // commit_group / wait_group / cp.async
    {"prmt", arity_mask({4})},      {"or", arity_mask({3})},
    {"not", arity_mask({2})},       {"shfl", arity_mask({5})},
    {"popc", arity_mask({2})},      {"shf", arity_mask({4})},
    {"max", arity_mask({3})},       {"xor", arity_mask({3})},
    {"clz", arity_mask({2})},       {"neg", arity_mask({2})},
    {"abs", arity_mask({2})},       {"membar", arity_mask({0})},
    {"vote", arity_mask({3})},      {"brev", arity_mask({2})},
    {"sqrt", arity_mask({2})},      {"activemask", arity_mask({1})},
    {"exit", arity_mask({0})},      {"trap", arity_mask({0})},
}};

// 位宽检查的助记符白名单。**不在这里的一律不查位宽**，理由逐个说清：
//   cvt（两个后缀，先目的后源）、wmma（向量组操作数）、call / cp / bar / vote（无普通寄存器语义）、
//   bra / ret / exit / trap / membar / activemask（没有可比的寄存器操作数）。
constexpr std::array<std::string_view, 29> kWidthBases = {
    "ld",   "st",  "atom", "add", "sub",  "mul",  "and", "or",   "xor",  "shl",
    "shr",  "mad", "fma",  "max", "min",  "abs",  "neg", "not",  "selp", "setp",
    "prmt", "shf", "shfl", "mov", "cvta", "popc", "clz", "brev", "sqrt",
};

std::string base_of(const std::string& name) {
    return name.substr(0, name.find('.'));
}

const ArityRow* arity_row(const std::string& base) {
    for (const ArityRow& row : kArity) {
        if (row.base == base) {
            return &row;
        }
    }
    return nullptr;
}

bool width_checked(const std::string& base) {
    for (const std::string_view b : kWidthBases) {
        if (b == base) {
            return true;
        }
    }
    return false;
}

std::string describe_allowed(std::uint32_t mask) {
    std::string out;
    for (int n = 0; n <= 8; ++n) {
        if ((mask & (1u << n)) == 0) {
            continue;
        }
        if (!out.empty()) {
            out += " 或 ";
        }
        out += std::to_string(n);
    }
    return out;
}

// `.b32` / `.u32` / `.s32` / `.f32` → 32。`.pred` 与修饰词（`.lo` / `.rn` / `.global`…）→ 0。
int modifier_width(const std::string& mod) {
    static const std::array<std::pair<const char*, int>, 16> kTable = {{
        {".b8", 8},
        {".u8", 8},
        {".s8", 8},
        {".b16", 16},
        {".u16", 16},
        {".s16", 16},
        {".f16", 16},
        {".b32", 32},
        {".u32", 32},
        {".s32", 32},
        {".f32", 32},
        {".b64", 64},
        {".u64", 64},
        {".s64", 64},
        {".f64", 64},
        {".b128", 128},
    }};
    for (const auto& [name, bits] : kTable) {
        if (mod == name) {
            return bits;
        }
    }
    return 0;
}

// `ld.global.u32` → 32；`mad.lo.s32` → 32（跳过 `.lo` 这种非位宽修饰）。无位宽后缀 → 0。
int name_width(const std::string& name) {
    std::size_t pos = name.find('.');
    while (pos != std::string::npos) {
        const std::size_t next = name.find('.', pos + 1);
        const std::size_t len = (next == std::string::npos) ? std::string::npos : next - pos;
        const int bits = modifier_width(name.substr(pos, len));
        if (bits != 0) {
            return bits;
        }
        pos = next;
    }
    return 0;
}

// `%r<22>` / `%r17` / `%hacc_p` → 名字键（去掉 `%` 与末尾数字 / `<N>`）。
// 与 `src/codegen/lower.cpp` 的 `split_vreg` 同一套键 —— 两处对「同一个寄存器」的理解必须一致。
std::string reg_key(const std::string& tok) {
    std::string key = tok.substr(1);
    if (!key.empty() && key.back() == '>') {
        const std::size_t lt = key.find('<');
        if (lt != std::string::npos) {
            key.resize(lt);
        }
    }
    while (!key.empty() && key.back() >= '0' && key.back() <= '9') {
        key.pop_back();
    }
    return key;
}

// 名字键 → 位宽。值 0 = 不参与比对（`.pred` / 同名键声明冲突 / 未声明）。
using RegBits = std::map<std::string, int>;

// 把一条 `.reg` 声明里的寄存器名记进位宽表（`bits` 为当前声明的类型位宽）。
void note_reg_bits(RegBits& out, const std::string& key, int bits) {
    const auto it = out.find(key);
    if (it == out.end()) {
        out.emplace(key, bits);  // bits 可能是 0（谓词）
        return;
    }
    if (it->second != bits) {
        it->second = 0;  // 同名键在这里对不上 → 证不出来，放行（不猜）
    }
}

// 类型修饰 → 位宽；不是类型修饰就保持原值（`.align` / 其它修饰词不影响）。
int type_bits(const std::string& text, int fallback) {
    if (text == ".pred") {
        return 0;
    }
    const int w = modifier_width(text);
    return w != 0 ? w : fallback;
}

// 一条 `.reg` 声明（从 `.reg` 到它的 `;`）。返回 `;` 的下标，调用方据此跳过整条声明。
std::size_t record_reg_decl(const std::vector<Token>& tokens, std::size_t i, RegBits& out) {
    int bits = -1;  // -1 = 还没看到类型修饰
    std::size_t j = i + 1;
    for (; j < tokens.size() && tokens[j].text != ";"; ++j) {
        const std::string& text = tokens[j].text;
        if (text == ".align") {
            ++j;  // 跳过 `.align N` 的 N
            continue;
        }
        if (!text.empty() && text[0] == '.') {
            bits = type_bits(text, bits);
            continue;
        }
        if (bits >= 0 && !text.empty() && text[0] == '%') {
            note_reg_bits(out, reg_key(text), bits);
        }
    }
    return j;
}

// 扫 `.reg` 声明。`.reg .b32 %r<22>;` 这类向量声明按**名字键**展开，
// 不需要知道编号从 0 还是 1 起（与 `lower.cpp` 的 `split_vreg` 同一套键）。
void collect_reg_bits(const std::vector<Token>& tokens, RegBits& out) {
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].text == ".reg") {
            i = record_reg_decl(tokens, i, out);
        }
    }
}

// 这条指令要不要查位宽：表内助记符、后缀写明位宽、且不是 `.wide`
// （`.wide` 的目的位宽是源的两倍 —— `mul.wide.s32 %rd, %r, %r`）。
bool width_applicable(const std::string& name) {
    if (name.find(".wide") != std::string::npos) {
        return false;
    }
    if (name_width(name) == 0) {
        return false;
    }
    return width_checked(base_of(name));
}

// 这个操作数能不能**证明**与指令后缀不符。`got` 回写声明的位宽（只用于拼诊断）。
bool width_mismatch(const std::string& tok, int want, bool memory, const RegBits& regs, int& got) {
    if (tok.empty() || tok[0] != '%') {
        return false;  // 立即数 / 符号 / 段名
    }
    const auto it = regs.find(reg_key(tok));
    if (it == regs.end()) {
        return false;  // 未声明（`%tid.x` 这类特殊寄存器）→ 放行
    }
    got = it->second;
    if (got <= 0) {
        return false;  // 谓词或同名键声明冲突
    }
    if (got == want) {
        return false;
    }
    // 访存允许寄存器**更宽**；算术要求等宽。依据是 ptxas 实测（`spike/operand-arity/`）：
    // `ld.global.u32 %rd1` / `st.global.u8 [%rd0], %rd1`（宽）→ 接受，
    // `ld.global.u64 %r1`（窄）→ `Arguments mismatch`，`add.u32 %rd1, …`（宽）→ 也报。
    return !(memory && got > want);
}

// 个数不对就返回 true（此已报过，位宽比对无意义 —— 操作数错位了）。
bool check_arity(const std::string& name, const std::string& base, int line, std::size_t count,
                 std::vector<Diagnostic>& out) {
    const ArityRow* row = arity_row(base);
    if (row == nullptr || count > 31) {
        return false;  // 表外助记符 / 个数离谱到没法查表：放行
    }
    if ((row->allowed & (1u << count)) != 0) {
        return false;
    }
    out.push_back({line, name + " 的操作数个数应为 " + describe_allowed(row->allowed) +
                             " 个，实际 " + std::to_string(count) + " 个"});
    return true;
}

void check_widths(const std::vector<Token>& tokens, std::size_t pos,
                  const std::vector<std::pair<std::size_t, std::size_t>>& ops, const RegBits& regs,
                  std::vector<Diagnostic>& out) {
    const std::string& name = tokens[pos].text;
    if (!width_applicable(name)) {
        return;
    }
    const int want = name_width(name);
    const std::string base = base_of(name);
    const bool memory = (base == "ld" || base == "st");
    for (const auto& [op_begin, op_end] : ops) {
        if (op_end - op_begin != 1) {
            continue;  // 向量组 `{…}`、地址 `[…]`、立即数表达式：没有单个寄存器可比
        }
        const std::string& tok = tokens[op_begin].text;
        int got = 0;
        if (!width_mismatch(tok, want, memory, regs, got)) {
            continue;
        }
        out.push_back({tokens[pos].line, name + " 需要 " + std::to_string(want) + " 位寄存器，而 " +
                                             tok + " 声明为 " + std::to_string(got) + " 位"});
    }
}

}  // namespace

std::vector<Diagnostic> check_operands(const std::vector<Token>& tokens) {
    RegBits regs;
    collect_reg_bits(tokens, regs);

    std::vector<Diagnostic> out;
    for (const std::size_t pos : instruction_positions(tokens)) {
        const std::string& name = tokens[pos].text;
        const auto ops = instruction_operands(tokens, pos);
        if (!check_arity(name, base_of(name), tokens[pos].line, ops.size(), out)) {
            check_widths(tokens, pos, ops, regs, out);
        }
    }
    return out;
}

}  // namespace ctxas
