// ctxas lower 的骨架 TU：阶段驱动（collect → alloc → emit）、寄存器/谓词分配、CFG 活跃性、
// 公共小工具（分词、参数/寄存器声明解析、`parse_u32` 等）。
//
// 按指令族拆出来的两个 TU（见 `lower_internal.hpp` 的说明）：
//   lower_arith.cpp  `add/sub/and/or/xor/shl`、`mul.wide`、`mad`、`shr`、`min/max`
//   lower_mem.cpp    `ld.*` / `st.*` / `ld.param` / `bar.sync` / `emit_load` / `emit_store`
//
// 加一条指令先认族：算术去 lower_arith.cpp、访存去 lower_mem.cpp，其余（mov/cvt/setp/
// bra/ntid/…）在本文件。**实体都在 `ctxas::codegen::lower_detail` 里**（原匿名空间）。
#include "ctxas/codegen/lower.hpp"

#include "codegen/lower_internal.hpp"

#include "ctxas/ptx/param_layout.hpp"
#include "ctxas/ptx/statement.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ctxas::codegen {
namespace lower_detail {

// ---------------------------------------------------------------- 定位

std::size_t find_token(const std::vector<Token>& tokens, std::size_t from,
                       const std::string& what) {
    for (std::size_t i = from; i < tokens.size(); ++i) {
        if (tokens[i].text == what) {
            return i;
        }
    }
    return tokens.size();
}

// 「找不到」的哨兵。**不能复用 tokens.size()**：`}` 恰好是最后一个 token 时，
// 配对的结束位置也就是 size()，两者会撞（这个 bug 让所有输入都报「找不到 .entry」）。

// 从 `{` 找到配对的 `}` **之后**的位置；找不到返回 kNpos。
std::size_t match_brace(const std::vector<Token>& tokens, std::size_t open) {
    int depth = 0;
    for (std::size_t i = open; i < tokens.size(); ++i) {
        if (tokens[i].text == "{") {
            ++depth;
        } else if (tokens[i].text == "}") {
            --depth;
            if (depth == 0) {
                return i + 1;
            }
        }
    }
    return kNpos;
}

EntryLoc locate_entry(const std::vector<Token>& tokens) {
    EntryLoc loc;
    loc.entry = find_token(tokens, 0, ".entry");
    if (loc.entry == tokens.size()) {
        return loc;
    }
    loc.paren_end = find_token(tokens, loc.entry, ")");
    if (loc.paren_end == tokens.size()) {
        return loc;
    }
    loc.body = find_token(tokens, loc.paren_end, "{");
    if (loc.body == tokens.size()) {
        return loc;
    }
    loc.body_end = match_brace(tokens, loc.body);
    loc.ok = loc.body_end != kNpos;
    return loc;
}

// ---------------------------------------------------------------- 寄存器与参数

// `.b64` / `.u32` … → 位数；不认识的返回 0。
int bits_of_type(const std::string& type) {
    if (type == ".pred") {
        return 1;  // 用 1 表示谓词，跟 32/64 区分开
    }
    // `.f32` 与 `.u32` 占同样的槽位（参数区里都是 4 字节，读写走同一条路）。
    // 16 位（`%rs<N>`）：SASS 没有 16 位寄存器 → 值放 32 位槽的**低半**，分配按 1 槽
    // （width 只对 64 位算 2）→ 不用另开池。
    static const std::pair<const char*, int> kTable[] = {
        {".b64", 64}, {".u64", 64}, {".s64", 64}, {".b32", 32}, {".u32", 32}, {".s32", 32},
        {".f32", 32}, {".b16", 16}, {".u16", 16}, {".s16", 16}, {".f16", 16},
    };
    for (const auto& [name, bits] : kTable) {
        if (type == name) {
            return bits;
        }
    }
    return 0;
}

bool parse_bare_reg_decl(const std::string& name, RegDecl& out);  // 定义在下面（裸名字那节）

bool parse_reg_decl(const std::string& name, RegDecl& out) {
    // **裸名字**（块作用域 `.reg .s32 temp;`，hacc 的 e2e_atomics 里有）走另一条路；
    // 空串与 `%` 以外的怪东西也交给它（它返回 false）。
    if (name.empty() || name[0] != '%') {
        return parse_bare_reg_decl(name, out);
    }
    std::string body = name.substr(1);
    const std::size_t lt = body.find('<');
    if (lt != std::string::npos) {
        const std::size_t gt = body.find('>');
        if (gt == std::string::npos) {
            return false;
        }
        out.count = std::atoi(body.substr(lt + 1, gt - lt - 1).c_str());
        out.key = body.substr(0, lt);
    } else {
        std::size_t pos = body.size();
        while (pos > 0 && body[pos - 1] >= '0' && body[pos - 1] <= '9') {
            --pos;
        }
        out.count = 1;
        out.key = body.substr(0, pos);
    }
    return !out.key.empty() && out.count > 0;
}

// 扫描 body 里**实际用到**的谓词号（`%p1` / `%p2` …）。
// 为什么需要：LLVM 后端会批量声明 `%p<9>` / `%p<25>`，但实际只用到其中几个
// （实测：e2e_sgemm 声明 %p<7> 只用 3 个；e2e_logical_ptr 声明 %p<25> 只用 9 个）。
// 按声明数分配会撞「谓词声明超过 6 个」的上限 —— 按实际使用分配就能过。
// 返回：用到的号（1-based，升序去重）。
std::vector<int> collect_used_preds(const std::vector<Token>& tokens, std::size_t begin,
                                    std::size_t end) {
    std::set<int> used;
    for (std::size_t i = begin; i < end; ++i) {
        const std::string& s = tokens[i].text;
        if (s.size() < 3 || s[0] != '%' || s[1] != 'p') {
            continue;
        }
        // `%p<N>`：后面的字符必须全是数字（排除 `%pred` 之类）
        bool digits = true;
        for (std::size_t k = 2; k < s.size(); ++k) {
            if (s[k] < '0' || s[k] > '9') {
                digits = false;
                break;
            }
        }
        if (!digits) {
            continue;
        }
        used.insert(std::atoi(s.c_str() + 2));
    }
    return std::vector<int>(used.begin(), used.end());
}

// 谓词声明的分配（`record_reg_decl` 的谓词分支）—— 抽出来压 CCN。
// 两条路（**优先老路**，保持 `%p<N>` → P<N-1> 的可预测映射）：
//   1) 按声明数分配不超限 → 老映射（base + N-1）。**行为不变**。
//   2) 超限 → 按**实际使用**压缩（LLVM 后端会批量声明 `%p<9>` / `%p<25>`，
//      实际只用几个）。`used` 是 body 里实际出现的号（升序）。
//
// ⚠️ 2026-12-19：**声明阶段不再报「谓词超过 6 个」** —— 现在有 `allocate_preds`
// 按生命期复用（池 P0..P5）。这里只记 `pred_map`（声明号 → 序号），超限检查
// 交给分配阶段（`allocate_preds` 装不下才报错）。
bool alloc_pred(const RegDecl& decl, const std::vector<int>& used, int& next_pred, RegInfo& info,
                std::string& why) {
    (void)why;
    info.bits = 1;
    info.base = next_pred;
    info.is_pred = true;
    if (next_pred + decl.count <= 6) {
        next_pred += decl.count;
        return true;  // 老路：pred_map 空 → pred_of 走 base + (N-1)
    }
    int need = 0;
    for (int n : used) {
        if (n >= 1 && n <= decl.count) {
            info.pred_map[n] = next_pred + need;
            ++need;
        }
    }
    next_pred += need;
    return true;
}

// 按声明顺序从统一池里发寄存器；`next` 是下一次可用号。
// 返回 false 表示寄存器用超了（必须报错，不能静默回绕）。
// 失败时把原因写进 `why`（谓词超限 与 通用寄存器超限 是两回事，文案不能混）。
bool record_reg_decl(const std::vector<Token>& tokens, std::size_t i,
                     std::map<std::string, RegInfo>& regs, int& next, int& next_pred,
                     const std::vector<int>& used, std::string& why) {
    // tokens[i] == ".reg"，tokens[i+1] == ".b64" 之类，tokens[i+2] == "%rd<2>"
    if (i + 2 >= tokens.size()) {
        return true;
    }
    const int bits = bits_of_type(tokens[i + 1].text);
    RegDecl decl;
    if (bits == 0 || !parse_reg_decl(tokens[i + 2].text, decl)) {
        return true;
    }
    // `%SPL` 是 stack pointer 的别名 —— 固定映射到 R1（见 `reg_of` 的特判），
    // **不占寄存器池**（否则会白吃一对寄存器、把别的 vreg 全部顶偏）。
    if (decl.key == "SPL") {
        return true;
    }
    if (regs.count(decl.key) != 0) {
        return true;  // 同一声明写两次，以第一次为准
    }
    if (bits == 1) {
        RegInfo info;
        if (!alloc_pred(decl, used, next_pred, info, why)) {
            return false;
        }
        regs[decl.key] = info;
        return true;
    }
    const int width = (bits == 64) ? 2 : 1;
    // ⚠️ 2026-12-19：**不再按「声明数」卡 256** —— 真正的分配是 `allocate_registers`
    // 按**生命期**做的（只有「实际用到」的 vreg 才进 `ranges`），声明数只是上界。
    // 实测 `e2e_sgemm_reg`：声明 306 个（%r<65> + %f<125> + %rd<60>×2）但只用 209 个。
    // 真放不下时 `allocate_registers` 会报「寄存器不够用（已用到上限）」。
    // `next` 仍按声明顺序累加（`RegInfo.base` 是未走分配时的兜底起点，这里只是让它
    // 保持单调，不再当硬门槛）。
    regs[decl.key] = RegInfo{bits, next, false, {}};
    next += width * decl.count;
    return true;
}

// 解析一个 `.shared` 声明（从 `.shared` 那个 token 起）。
// 两种形态（都是实测过的）：
//   `.shared` [`.align` N] `.b8` `NAME` `[` `SIZE` `]`  —— 数组（tokenize 把 `[` `]` 切开）
//   `.shared` [`.align` N] `.u32` `NAME`                —— 标量（大小 4）
// 返回 false = 不是这两种形态（跳过，不猜）。
bool parse_shared_decl(const std::vector<Token>& tokens, std::size_t i, std::size_t end,
                       std::string& name, std::uint32_t& align, std::uint32_t& size) {
    std::size_t j = i + 1;
    align = 1;
    if (j + 1 < end && tokens[j].text == ".align") {
        align = static_cast<std::uint32_t>(std::strtoul(tokens[j + 1].text.c_str(), nullptr, 0));
        j += 2;
    }
    if (j + 1 >= end) {
        return false;
    }
    if (tokens[j].text == ".u32") {
        // 标量：`NAME` 后没有 `[SIZE]` —— 大小 4（spike/shared-symbol/ 实测 s0/s1/s2 → 0/4/8）
        name = tokens[j + 1].text;
        size = 4;
        return true;
    }
    if (tokens[j].text != ".b8") {
        return false;  // 非 `.b8` / `.u32` 形态
    }
    name = tokens[j + 1].text;
    if (j + 4 >= end || tokens[j + 2].text != "[" || tokens[j + 4].text != "]") {
        return false;  // 不是 `NAME[SIZE]` 形态
    }
    size = static_cast<std::uint32_t>(std::strtoul(tokens[j + 3].text.c_str(), nullptr, 0));
    return true;
}

// shared 变量声明 → 段内偏移。规则（spike/shared-symbol/ 实测，ptxas 当 oracle）：
//   `.shared .align N .b8 NAME[SIZE];` 按**声明顺序**累加大小（按 align 对齐）。
//   单个变量 → 偏移 0；两个 a[512]/b[256] → 0 / 0x200；三个 → 0 / 0x200 / 0x300。
// ⚠️ PTX ISA 9.5 **没规定**这个排布（只说「offset in the state space」）——
//   是 ptxas 实现细节。所以只对**实测过的形态**（`.b8` 数组 + `.align`）做，别的跳过。
std::map<std::string, std::uint32_t> collect_shared_offsets(const std::vector<Token>& tokens,
                                                            std::size_t begin, std::size_t end) {
    std::map<std::string, std::uint32_t> out;
    std::uint32_t offset = 0;
    for (std::size_t i = begin; i + 3 < end; ++i) {
        if (tokens[i].text != ".shared") {
            continue;
        }
        std::string name;
        std::uint32_t align = 1;
        std::uint32_t size = 0;
        if (!parse_shared_decl(tokens, i, end, name, align, size)) {
            continue;
        }
        if (align > 1 && (offset % align) != 0) {
            offset += align - (offset % align);  // 按 align 对齐（实测：三个 16 对齐样本）
        }
        out[name] = offset;
        offset += size;
    }
    return out;
}

// `.global` 变量名 → `c[0x4]` 的**槽号**（0,1,2…）。
// 形态（hacc 产物）：`.visible .global .align 4 .u32 g_counter = 100;` / `... .u32 g_cnt;`
// 规则来自 `spike/cubin-global/` §1：**按声明顺序**排，一槽 8 字节（64 位地址）。
std::map<std::string, std::uint32_t> collect_global_slots(const std::vector<Token>& tokens) {
    std::map<std::string, std::uint32_t> out;
    std::uint32_t slot = 0;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].text != ".global") {
            continue;
        }
        std::size_t j = i + 1;
        int align = 1;
        j = skip_align(tokens, j, tokens.size(), align);
        if (j + 1 >= tokens.size()) {
            continue;
        }
        const std::string& name = tokens[j + 1].text;  // `.u32` 之后的标识符
        if (name.empty() || name[0] == '.' || !is_identifier(name)) {
            continue;  // `.b8 NAME[N]` 这种暂不认（hacc 的 `.global` 都是标量）
        }
        out[name] = slot++;
    }
    return out;
}

// local 段的总大小（2026-12-19）—— 扫描 `.local .align N .b8 NAME[SIZE]` 声明，
// 累加（按 align 对齐），再**向上对齐到 8 的倍数**（实测 ptxas：4→8、12→16、36→40、64→64）。
// 为什么需要：ptxas 在 kernel 开头发 `IADD3 R1, R1, -<size>, RZ`（栈帧分配）——
// `mov.u64 %SPL, __local_depot0` 就是它。
std::uint32_t collect_local_size(const std::vector<Token>& tokens) {
    std::uint32_t total = 0;
    for (std::size_t i = 0; i + 3 < tokens.size(); ++i) {
        if (tokens[i].text != ".local") {
            continue;
        }
        std::string name;
        std::uint32_t align = 1;
        std::uint32_t size = 0;
        if (!parse_shared_decl(tokens, i, tokens.size(), name, align, size)) {
            continue;
        }
        if (align > 1 && (total % align) != 0) {
            total += align - (total % align);
        }
        total += size;
    }
    if (total == 0) {
        return 0;
    }
    return (total + 7u) & ~7u;  // 向上对齐 8（实测）
}

// 跳过 `.align N`（若有），返回类型 token 的位置；`align` 记下 N。
std::size_t skip_align(const std::vector<Token>& tokens, std::size_t j, std::size_t end,
                       int& align) {
    align = 1;
    if (j + 1 < end && tokens[j].text == ".align") {
        align = static_cast<int>(std::strtoul(tokens[j + 1].text.c_str(), nullptr, 0));
        return j + 2;
    }
    return j;
}

// 解析一个 `.param` 声明（从 `.param` 那个 token 起）。
// 两种形态：
//   1) 标量：`.param` `.u64` `NAME`                 —— 大小 = bits_of_type/8
//   2) struct：`.param` [`.align` N] `.b8` `NAME` `[` `SIZE` `]` —— 大小 = SIZE
//      （2026-12-19 加：hacc 产物里 `dim3_kernel_param_0[12]` 这种）
// 返回 false = 形态不认识（调用方会报「不支持的参数类型」）。
bool parse_param_decl(const std::vector<Token>& tokens, std::size_t i, std::size_t end, Param& p) {
    const std::size_t j = skip_align(tokens, i + 1, end, p.align);
    if (j >= end) {
        return false;
    }
    if (tokens[j].text == ".b8") {
        // struct 参数：`.b8` `NAME` `[` `SIZE` `]`
        if (j + 4 >= end || tokens[j + 2].text != "[" || tokens[j + 4].text != "]") {
            return false;
        }
        p.name = tokens[j + 1].text;
        p.bytes = static_cast<int>(std::strtoul(tokens[j + 3].text.c_str(), nullptr, 0));
        p.is_array = true;
        return p.bytes > 0;
    }
    // 标量：`.u64` `NAME`（后面可能还有 `,` 或 `)`）
    if (j + 1 >= end) {
        return false;
    }
    const int bits = bits_of_type(tokens[j].text);
    if (bits <= 0) {
        return false;
    }
    p.name = tokens[j + 1].text;
    p.bytes = bits / 8;
    return p.bytes > 0;
}

// 参数槽位的**有效对齐**（0 = 用默认 = size）：
//   显式 `.align N`（N>1）优先；`.b8[N]` 数组默认只到 4；标量走默认（= size）。
std::uint32_t param_slot_align(const Param& p) {
    if (p.align > 1) {
        return static_cast<std::uint32_t>(p.align);
    }
    return p.is_array ? 4u : 0u;
}

// 参数偏移由**唯一实现** `ctxas/ptx/param_layout.cpp` 算 —— 与 cubin 的
// `.nv_info` 共用同一套规则。
// ⚠️ 以前这里「只在写了 `.align N` 才对齐」：于是 `(.u32, .u64)` 这种次序里 u64 落到
//    0x164，而 ptxas 放 **0x168**（实测）—— 静默错值（hacc 的
//    `e2e_byte_perm_funnel.ptx` 就是 `.u64, .u64, .u32, .u64, …`）。
std::vector<Param> collect_params(const std::vector<Token>& tokens, std::size_t begin,
                                  std::size_t end) {
    std::vector<Param> params;
    for (std::size_t i = begin; i + 2 < end; ++i) {
        if (tokens[i].text != ".param") {
            continue;
        }
        Param p;
        if (!parse_param_decl(tokens, i, end, p)) {
            // 形态不认识 —— 仍 push 一个 bytes=0 的占位，让 check_params 报错
            p.name = tokens[i + 1].text;
            p.bytes = 0;
        }
        params.push_back(p);
    }
    std::vector<ptx::ParamSlot> slots;
    slots.reserve(params.size());
    for (const Param& p : params) {
        slots.push_back(ptx::ParamSlot{static_cast<std::uint32_t>(p.bytes), param_slot_align(p)});
    }
    const std::vector<std::uint32_t> offs = ptx::param_offsets(slots);
    for (std::size_t i = 0; i < params.size(); ++i) {
        params[i].offset = kParamBase + offs[i];
    }
    return params;
}

const Param* find_param(const std::vector<Param>& params, const std::string& name) {
    for (const Param& p : params) {
        if (p.name == name) {
            return &p;
        }
    }
    return nullptr;
}

// `%rd1` → 前缀 `rd` + 序号 1。
bool split_vreg(const std::string& tok, std::string& key, int& index) {
    if (tok.size() < 2 || tok[0] != '%') {
        return false;
    }
    std::size_t pos = tok.size();
    while (pos > 1 && tok[pos - 1] >= '0' && tok[pos - 1] <= '9') {
        --pos;
    }
    if (pos == tok.size()) {
        return false;
    }
    key = tok.substr(1, pos - 1);
    index = std::atoi(tok.c_str() + pos);
    return true;
}

// `@%p1` / `@!%p2` -> 谓词 token + 取反位。PTX 里谓词引用总带 `%` 和编号，
// 所以 `p`（裸名字）不支持 —— 不猜格式。
bool split_ptx_pred(const std::string& tok, std::string& pred_tok, bool& negate) {
    if (tok.size() < 3 || tok[0] != '@') {
        return false;
    }
    std::size_t i = 1;
    negate = false;
    if (tok[i] == '!') {
        negate = true;
        ++i;
    }
    if (i >= tok.size() || tok[i] != '%') {
        return false;
    }
    pred_tok = tok.substr(i);
    return true;
}

// `setp.<rel>.u32` -> sass::CmpCode。关系名与 sass::CmpCode 一一对应，不做取反。
// **注意不跟着 ptxas 做 De Morgan**：我们直接按源码关系发 ISETP.<rel>，
// 语义就是对的；ptxas 的取反是它的指令选择策略，不是 ISA 的要求。
bool setp_cmp(const std::string& head, sass::CmpCode& out) {
    static const std::pair<const char*, sass::CmpCode> kMap[] = {
        {"lt", sass::CmpCode::LT}, {"le", sass::CmpCode::LE}, {"eq", sass::CmpCode::EQ},
        {"ne", sass::CmpCode::NE}, {"gt", sass::CmpCode::GT}, {"ge", sass::CmpCode::GE},
    };
    for (const auto& [name, code] : kMap) {
        if (head.rfind(std::string("setp.") + name, 0) == 0) {
            out = code;
            return true;
        }
    }
    return false;
}

// 解析立即数。**不要直接 stoul** —— 非数字 token 会抛 std::invalid_argument，
// 而这里的输入是外部文件（第一版就是这么崩的）。
bool parse_u32(const std::string& tok, std::uint32_t& out) {
    if (tok.empty()) {
        return false;
    }
    // PTX 的浮点立即数写作 `0f3F800000`：`0f` 前缀 + IEEE-754 位模式的八位 hex。
    // 这个位模式就是要写进 word1 的原值（实测 FADD Rd, Rs, 1 → w1 = 0x3f800000），
    // 所以不做任何数值转换。strtoul(...,0) 不认 `0f` 前缀，得单独处理。
    if (tok.size() == 10 && tok[0] == '0' && tok[1] == 'f') {
        char* fp_end = nullptr;
        const unsigned long bits = std::strtoul(tok.c_str() + 2, &fp_end, 16);
        if (fp_end == nullptr || *fp_end != '\0') {
            return false;
        }
        out = static_cast<std::uint32_t>(bits);
        return true;
    }
    char* end_ptr = nullptr;
    const unsigned long value = std::strtoul(tok.c_str(), &end_ptr, 0);
    if (end_ptr == nullptr || *end_ptr != '\0') {
        return false;
    }
    out = static_cast<std::uint32_t>(value);
    return true;
}

// ---------------------------------------------------------------- 生命期与分配

// 挑一个物理谓词号给 `r`：**优先「声明号 - 1」**（`%p2` → P1，保持老映射的
// 可预测性），否则找第一个已经死掉的（`busy_end < r->start`）。-1 = 装不下。
int pick_pred(const LiveRange* r, const std::vector<int>& busy_end) {
    const int prefer = r->index - 1;
    if (prefer >= 0 && prefer < 6 && busy_end[static_cast<std::size_t>(prefer)] < r->start) {
        return prefer;
    }
    for (int p = 0; p < 6; ++p) {
        if (busy_end[static_cast<std::size_t>(p)] < r->start) {
            return p;  // 这个号已经死了（end < 当前 start）→ 可复用
        }
    }
    return -1;
}

// 谓词的生命期分配（2026-12-19）—— 池 = P0..P5（**6 个**：P6 留给 64 位加法的进位、
// P7 是 PT）。按生命期复用（像通用寄存器那样）：死掉的号可以给下一个谓词。
// 为什么需要：LLVM 后端会声明 `%p<9>` / `%p<25>`（`e2e_compound` 用到 8 个、
// `e2e_int_builtins` 14 个），按「一个 %p<N> 占一个物理谓词**全程**」装不下。
// 实际产物里谓词**短命**（`setp` 后紧跟 `@%p bra`，之后不再用）。
// 返回：`%p<N>` 的 N → 物理谓词号；`error` 非空 = 装不下（报错）。
std::map<int, int> allocate_preds(const RangeTable& ranges, std::string& error) {
    // 只取谓词（key == "p"）
    std::vector<const LiveRange*> order;
    for (const auto& entry : ranges) {
        if (entry.second.key == "p") {
            order.push_back(&entry.second);
        }
    }
    if (order.empty()) {
        return {};
    }
    std::sort(order.begin(), order.end(), [](const LiveRange* a, const LiveRange* b) {
        return a->start != b->start ? a->start < b->start : a->index < b->index;
    });
    std::map<int, int> alloc;
    // 每个物理谓词号 → 当前占用的那个谓词的 end（-1 = 空闲）
    std::vector<int> busy_end(6, -1);
    for (const LiveRange* r : order) {
        const int chosen = pick_pred(r, busy_end);
        if (chosen < 0) {
            error = "谓词不够用（P0..P5 六个都被活着的谓词占着）—— 需要更多谓词复用";
            return {};
        }
        alloc[r->index] = chosen;
        busy_end[static_cast<std::size_t>(chosen)] = r->end;
    }
    return alloc;
}

std::string range_key(const std::string& key, int index) {
    return key + "#" + std::to_string(index);
}

// 从 `used[]` 里找 `width` 个连续空闲号；找不到返回 -1。
//
// **64 位（width=2）必须从偶数号起**（成对寄存器要对齐）：实测把 64 位目的分到
// 奇数起始的 R5:R6 会让驱动 `sync` 报 700（`tests/cases/min_mulwide.ptx` 暴露的）。
// 之前只靠“碰巧偶数”（先分配的 r2 起头都是偶数）才没踩到。
int find_free_run(const std::vector<bool>& used, int width) {
    for (int start = kFirstReg; start + width <= kMaxReg; ++start) {
        if (width > 1 && start % width != 0) {
            continue;  // 宽寄存器/组要对齐：64 位 → 偶起始；HMMA 的 4 连号 → 4 对齐
        }
        bool free_run = true;
        for (int i = 0; i < width; ++i) {
            if (used[start + i]) {
                free_run = false;
                break;
            }
        }
        if (free_run) {
            return start;
        }
    }
    return -1;
}

// 回收已经死掉的区间（end < 当前 start），把它们的号还回池子。
void release_dead(std::vector<LiveRange*>& active, std::vector<bool>& used, int current_start) {
    for (auto it = active.begin(); it != active.end();) {
        if ((*it)->end >= current_start) {
            ++it;
            continue;
        }
        const int width = ((*it)->bits == 64) ? 2 : 1;
        for (int i = 0; i < width; ++i) {
            used[(*it)->reg + i] = false;
        }
        it = active.erase(it);
    }
}

// 线性扫描：按 start 排序，遇死即回收，按需找连续空位。
// 直线代码（无分支）下这是精确的 —— 没有 CFG，生命期就是区间。
// 钉死物理号的 vreg（`%pinK`）**先占号**：它们不用扫，也不许别人来抢。
// （抽出来是为了压 `allocate_registers` 的 CCN —— 加这段后它到 13。）
void reserve_pinned(const std::vector<LiveRange*>& order, std::vector<bool>& used) {
    for (LiveRange* range : order) {
        if (range->pinned < 0) {
            continue;
        }
        range->reg = range->pinned;
        const int width = (range->bits == 64) ? 2 : 1;
        for (int i = 0; i < width && range->pinned + i < kMaxReg; ++i) {
            used[range->pinned + i] = true;
        }
    }
}

// HMMA 的操作数是**连号 + 对齐**的寄存器组（4 个 / 2 个）：先把这些组整段占掉。
// **保守**：整段从函数头占到尾（组员生命期本来就一样，不做时间复用）。
// 占完把它们标成 `pinned` → 主循环直接跳过（不需要再找号）。
bool reserve_groups(RangeTable& ranges, const std::vector<std::vector<std::string>>& groups,
                    std::vector<bool>& used, std::string& error) {
    for (const std::vector<std::string>& keys : groups) {
        const int width = static_cast<int>(keys.size());
        const int base = find_free_run(used, width);
        if (base < 0) {
            error = "寄存器不够用（HMMA 组要 " + std::to_string(width) + " 连号）";
            return false;
        }
        for (int i = 0; i < width; ++i) {
            auto it = ranges.find(keys[static_cast<std::size_t>(i)]);
            if (it == ranges.end()) {
                error = "HMMA 组的寄存器没有生命期：" + keys[static_cast<std::size_t>(i)];
                return false;
            }
            it->second.reg = base + i;
            it->second.pinned = base + i;
        }
        for (int i = 0; i < width; ++i) {
            used[base + i] = true;
        }
    }
    return true;
}

bool allocate_registers(RangeTable& ranges, const std::vector<std::vector<std::string>>& groups,
                        std::string& error) {
    std::vector<LiveRange*> order;
    order.reserve(ranges.size());
    for (auto& entry : ranges) {
        order.push_back(&entry.second);
    }
    std::sort(order.begin(), order.end(), [](const LiveRange* a, const LiveRange* b) {
        return a->start != b->start ? a->start < b->start : a->key < b->key;
    });

    std::vector<bool> used(kMaxReg, false);
    reserve_pinned(order, used);
    if (!reserve_groups(ranges, groups, used, error)) {
        return false;
    }
    std::vector<LiveRange*> active;
    for (LiveRange* range : order) {
        if (range->pinned >= 0) {
            continue;  // 上面已经钉好了
        }
        release_dead(active, used, range->start);
        const int width = (range->bits == 64) ? 2 : 1;
        const int reg = find_free_run(used, width);
        if (reg < 0) {
            error = "寄存器不够用（已用到上限）";
            return false;
        }
        range->reg = reg;
        for (int i = 0; i < width; ++i) {
            used[reg + i] = true;
        }
        active.push_back(range);
    }
    return true;
}

// ---------------------------------------------------------------- CFG 活跃性

// 语句 s 的后继。**`ret` 不落到下一条**；无条件分支只走目标；带谓词的分支两条都走。
// `cfg` 的四个向量已按语句数补齐（见 `CfgFacts::grow`），所以这里只判是否越界。
std::vector<std::vector<int>> build_successors(const CfgFacts& cfg, int stmt_count) {
    std::vector<std::vector<int>> succ(static_cast<std::size_t>(stmt_count));
    for (int s = 0; s < stmt_count; ++s) {
        if (cfg.returns[s]) {
            continue;
        }
        const std::string& target = cfg.branch_target[s];
        if (target.empty()) {
            if (s + 1 < stmt_count) {
                succ[s].push_back(s + 1);
            }
            continue;
        }
        const auto it = cfg.label_stmt.find(target);
        if (it != cfg.label_stmt.end() && it->second < stmt_count) {
            succ[s].push_back(it->second);
        }
        if (cfg.branch_cond[s] && s + 1 < stmt_count) {
            succ[s].push_back(s + 1);
        }
    }
    return succ;
}

// 逆向数据流求每条的 live-in：`live_in[s] = uses[s] ∪ (⋃ live_in[后继] \ defs[s])`。
// 语句数很小，迭代到不动点即可。
std::vector<std::set<std::string>> compute_live_in(const CfgFacts& cfg,
                                                   const std::vector<std::vector<int>>& succ) {
    const int n = static_cast<int>(succ.size());
    std::vector<std::set<std::string>> live_in(static_cast<std::size_t>(n));
    bool changed = true;
    while (changed) {
        changed = false;
        for (int s = n - 1; s >= 0; --s) {
            std::set<std::string> out;
            for (const int t : succ[s]) {
                out.insert(live_in[t].begin(), live_in[t].end());
            }
            for (const std::string& d : cfg.defs[s]) {
                out.erase(d);  // 本语句写掉的，不再算「活着进来」
            }
            out.insert(cfg.uses[s].begin(), cfg.uses[s].end());
            if (out != live_in[s]) {
                live_in[s] = std::move(out);
                changed = true;
            }
        }
    }
    return live_in;
}

// 把直线区间扩到**真正活跃**的范围。
//
// 为什么必须做：区间法只看「首次出现 / 末次出现」。循环上这会低估 —— 循环头读的 vreg
// 在直线序里「最后一次出现」就是循环头，区间在循环体开头就结束，于是循环体里新起的
// vreg 会拿到同一个物理寄存器 → 回边之后读回被覆盖的值。**静默错值、不报错**
// （实测：`tests/cases/min_loop.ptx` 出 0，正确值 45）。
void widen_ranges_for_cfg(RangeTable& ranges, const CfgFacts& cfg, int stmt_count) {
    const std::vector<std::vector<int>> succ = build_successors(cfg, stmt_count);
    const std::vector<std::set<std::string>> live_in = compute_live_in(cfg, succ);
    for (int s = 0; s < stmt_count; ++s) {
        for (const std::string& rk : live_in[static_cast<std::size_t>(s)]) {
            const auto it = ranges.find(rk);
            if (it == ranges.end()) {
                continue;
            }
            it->second.start = std::min(it->second.start, s);
            it->second.end = std::max(it->second.end, s);
        }
    }
}

// `cvta.to.global.u64 d, s` 在 SASS 里**没有指令** —— ptxas 示例（`e2e_tid_kernel.ptx`）：
// `ld.param.u64 %rd1 …; cvta.to.global.u64 %rd2, %rd1;` 编出来只有两条 MOV（装参数），
// 后面的 `st.global.u32 [%rd2], …` 直接用装参数的 R2 —— cvta 被折掉了（参数本来就是
// global 地址，见 spike 的 README）。所以 d 就是 s。
//
// 做法两段：分配前把 s 的区间扩到覆盖 d（这样没人会抢 s 的号），分配后把 d 的号改成 s 的。
// 不这么做：d 会被当成独立 vreg 分配 → 它的用途读到另一个寄存器 → **静默垃圾值**。
void widen_cvta_aliases(RangeTable& ranges,
                        const std::vector<std::pair<std::string, std::string>>& aliases) {
    for (const auto& [dst, src] : aliases) {
        auto it_dst = ranges.find(dst);
        auto it_src = ranges.find(src);
        if (it_dst == ranges.end() || it_src == ranges.end()) {
            continue;
        }
        it_src->second.start = std::min(it_src->second.start, it_dst->second.start);
        it_src->second.end = std::max(it_src->second.end, it_dst->second.end);
    }
}

void bind_cvta_aliases(RangeTable& ranges,
                       const std::vector<std::pair<std::string, std::string>>& aliases) {
    for (const auto& [dst, src] : aliases) {
        const auto it_dst = ranges.find(dst);
        const auto it_src = ranges.find(src);
        if (it_dst == ranges.end() || it_src == ranges.end()) {
            continue;
        }
        it_dst->second.reg = it_src->second.reg;
    }
}

// `%rd2` → "rd#2"（与 `reg_of` 里用的 key **同一套**）。不是虚拟寄存器 → 空串。
std::string rk_of(const std::string& tok) {
    std::string key;
    int index = 0;
    if (!split_vreg(tok, key, index) || index < 1) {
        return {};
    }
    return range_key(key, index);
}

// `add.s64` / `setp.gt.s64` / `st.global.f64` …：类型后缀是 64 位。
//
// **64 位现在一律拒绝**：emit_arith / emit_setp / emit_st_global 都只发一条 32 位指令
// （IADD3 / LOP3 / SHF / ISETP / STG.E U32），高半直接丢 —— 是**静默错值**。
// 真加法的形态已经 spike 出来（`spike/add64/`：低半 `IADD3 Rd, Pn, Ra, Rb, RZ` 写进位到
// 谓词、高半 `IADD3.X Rd+1, Ra+1, Rb+1, RZ, Pn, !PT`），但进位谓词的分配还没做
// → 在补齐前**宁可编不过**（口径：「宁可编不过，不要静默错值」）。
bool has_64bit_type(const std::string& head) {
    return head.find(".s64") != std::string::npos || head.find(".u64") != std::string::npos ||
           head.find(".b64") != std::string::npos || head.find(".f64") != std::string::npos;
}

// device call 的 callee 的 vreg / 谓词的 key（`%f<k>_r1` → key `f<k>_r`）—— 见
// device_call_abi.cpp 里每个 callee 一个前缀（`f1_`、`f2_` …）。
bool is_callee_key(const std::string& key) {
    if (key.size() < 3 || key[0] != 'f') {
        return false;
    }
    std::size_t i = 1;
    while (i < key.size() && key[i] >= '0' && key[i] <= '9') {
        ++i;
    }
    return i > 1 && i < key.size() && key[i] == '_';
}

// 把一个「使用/定义点」并进生命期区间：start 取最早，end 取最晚。
void Emitter::record_live_range(const std::string& rk, const std::string& key, int index, int bits,
                                int pinned) {
    LiveRange& range = (*ranges_)[rk];
    range.key = key;
    range.index = index;
    range.bits = bits;
    if (pinned >= 0) {
        range.pinned = pinned;
    }
    if (range.start < 0 || stmt_pos_ < range.start) {
        range.start = stmt_pos_;
    }
    // device call 的 callee 寄存器（`%f_*`，见 device_call_abi.cpp）**保守地当作从 0 起活跃**：
    // 它们的语句在流尾，但**执行**是在 CALL 之后、caller 的下一条之前 —— 线性扫描看不到这条边，
    // 就会把它们和 caller 的活跃值（例如 out 指针）分到同一个物理号（真机实测：返回后
    // `STG [R4.64]` 越界 → CUDA_ERROR_ILLEGAL_ADDRESS）。从 0 起算 → 区间重叠 → 不同号。
    if (is_callee_key(key)) {
        range.start = 0;
    }
    if (stmt_pos_ > range.end) {
        range.end = stmt_pos_;
    }
}

// 没走分配时的兜底：按声明起点算（保证不会编出越界号）。
int fallback_reg(const RegInfo& info, int index) {
    return info.base + (info.bits == 64 ? (index - 1) * 2 : (index - 1));
}

// `%pin<K>` = **钉死的物理寄存器** R<K-1>（内部约定，给 device call ABI 的形参 / 返回值 /
// 返回地址用 —— 见 spike/call/README.md）。不过分配器：收集遍记一个 `pinned` 的生命期区间
// （分配器**先把这个号占掉**，别的 vreg 不许用），发射遍直接给号。
// 抽成函数是为了压 `reg_of` 的 CCN（加这个分支后它到 13）。
int Emitter::pin_reg(const std::string& key, int index, bool is_def) {
    if (ranges_ != nullptr) {
        const std::string rk = range_key(key, index);
        record_live_range(rk, key, index, 32, index - 1);
        auto& bucket = is_def ? cfg_.defs : cfg_.uses;
        bucket[static_cast<std::size_t>(stmt_pos_)].insert(rk);
    }
    return index - 1;
}

// `%pin<P>` 的 **64 位**用法（`mov.b64 %pin5, %rd1`）：低半钉在 R(P-1)，高半要用 **R(P)** ——
// 高半也得钉住，不然分配器会把 R(P) 分给别的 vreg（形参 0 是 `.b64` 时 R1 就是这么被踩的）。
void Emitter::pin_hi(const std::string& tok, bool is_def) {
    std::string key;
    int index = 0;
    if (tok.rfind("%pin", 0) == 0 && split_vreg(tok, key, index)) {
        pin_reg(key, index + 1, is_def);
    }
}

// **固定物理号**的两个特例（返回 >= 0 = 命中；-1 = 不是特例、走普通 vreg）：
//   * `%SPL` —— stack pointer 的**别名**（不是虚拟寄存器）→ **R1**
//     （prologue 已发 `IMAD.MOV.U32 R1, RZ, RZ, c[0x0][0x28]`）。实测 ptxas：
//     `mov.u64 %SPL, __local_depot0` + `add.u64 %rd, %SPL, N` → 地址 = R1 + 偏移；
//   * `%pin<K>` → **R<K-1>**（device call ABI 的形参 / 返回值 / 返回地址，见
//   spike/call/README.md）。
// 合在一个函数里是为了不让 `reg_of` 的 CCN 超 10。
int Emitter::fixed_phys(const std::string& tok, bool is_def) {
    if (tok == "%SPL") {
        return 1;
    }
    std::string key;
    int index = 0;
    if (tok.rfind("%pin", 0) == 0 && split_vreg(tok, key, index) && index >= 1) {
        return pin_reg(key, index, is_def);
    }
    return -1;
}

// 裸名字寄存器（hacc 的**块作用域** `.reg .s32 temp;`，e2e_atomics 里就有）：
// 形如标识符（首字符非数字、其余字母数字下划线）—— **不是** `%` 前缀那种。
// 只有「声明过」的裸名字才被认（reg_of 里查 regs_）—— 别的照旧报「不是合法的虚拟寄存器」。
bool ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

bool bare_reg_name(const std::string& tok) {
    if (tok.empty() || (tok[0] >= '0' && tok[0] <= '9')) {
        return false;
    }
    for (char ch : tok) {
        if (!ident_char(ch)) {
            return false;
        }
    }
    return true;
}

// `.reg .s32 temp;` 那种**裸名字**声明（只认单实例）。不是裸名字 → false（交给 `%` 那条路）。
// key 加 `@` 前缀：`%temp1` 的 key 也是 `temp`（split_vreg 剥掉 `%` 与编号），不加前缀
// 两者会撞进同一张 `regs_` / `ranges_`（`temp#1` == `temp#1`）→ 静默错值。
bool parse_bare_reg_decl(const std::string& name, RegDecl& out) {
    if (name.empty() || name[0] == '%' || !bare_reg_name(name)) {
        return false;
    }
    out.key = "@" + name;
    out.count = 1;
    return true;
}

// `%rd12` → ("rd", 12)；裸名字 `temp` → ("@temp", 1)。两条路合一处，`reg_of` 的 CCN 不涨。
// ⚠️ 裸名字的 key 必须带 `@`（见 `parse_bare_reg_decl`）—— 否则与 `%temp1` 撞 key。
bool Emitter::vreg_key(const std::string& tok, std::string& key, int& index) const {
    if (split_vreg(tok, key, index) && index >= 1) {
        return true;
    }
    if (!bare_reg_name(tok) || regs_.find("@" + tok) == regs_.end()) {
        return false;
    }
    key = "@" + tok;
    index = 1;
    return true;
}

int Emitter::reg_of(const std::string& tok, std::string& why, bool is_def) {
    const int fixed = fixed_phys(tok, is_def);
    if (fixed >= 0) {
        return fixed;
    }
    std::string key;
    int index = 0;
    if (!vreg_key(tok, key, index)) {
        why = "不是合法的虚拟寄存器：" + tok;
        return -1;
    }
    const auto it = regs_.find(key);
    if (it == regs_.end()) {
        why = "未声明的虚拟寄存器：" + tok;
        return -1;
    }

    const std::string rk = range_key(key, index);
    if (ranges_ != nullptr) {
        record_live_range(rk, key, index, it->second.bits);
        // 逐语句的 def/use 事实（活跃性分析用）：同一条语句里 `add %r1, %r1, 1`
        // 会同时进 uses 与 defs —— 那是对的。
        auto& bucket = is_def ? cfg_.defs : cfg_.uses;
        bucket[static_cast<std::size_t>(stmt_pos_)].insert(rk);
    }
    if (dry_run_) {
        return 0;  // 占位：这一遍只收集，不关心物理号
    }
    if (assigned_ != nullptr) {
        const auto found = assigned_->find(rk);
        if (found == assigned_->end()) {
            why = "内部错误：未分配寄存器 " + tok;
            return -1;
        }
        return found->second.reg;
    }
    // 没走分配（理论上不该发生）：退回按声明起点算，保证不会编出越界号。
    return fallback_reg(it->second, index);
}

// PTX 的特殊寄存器名 -> 编号。只列实测过的，不猜。
// 编号来源：spike/sass-s2r/ —— 改 S2R 的 w2 byte1 能让 nvdisasm 在
// SR_TID.X/.Y/.Z 与 SR_CTAID.X/.Y/.Z 之间切换。
bool special_reg_num(const std::string& name, std::uint8_t& out) {
    static const std::pair<const char*, std::uint8_t> kMap[] = {
        {"%laneid", 0x00},  {"%tid.x", 0x21},   {"%tid.y", 0x22},   {"%tid.z", 0x23},
        {"%ctaid.x", 0x25}, {"%ctaid.y", 0x26}, {"%ctaid.z", 0x27},
    };
    for (const auto& [n, v] : kMap) {
        if (name == n) {
            out = v;
            return true;
        }
    }
    return false;
}

// `mov.u32` / `mov.b32` 的分派：特殊寄存器（S2R）→ `%ntid.*`（常量 bank）→ 立即数。
// 抽出来是为了压 `emit_load` 的 CCN（加 `%ntid` 分支后它到了 11，上限 10）。
// `.b32` 是「无符号位模式」，与 `.u32` 语义等价：ptxas 对两者**产出同一串 SASS**
// （实测 `mov.u32 99` 与 `mov.b32 99` 都是同一编码）→ 共用一条路径，不另开分支。
bool Emitter::emit_mov(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why) {
    // `mov.u32 %r, %tid.x` 是读特殊寄存器，不是立即数搬移 —— 走 S2R。
    std::uint8_t sr = 0;
    if (end - begin == 4 && special_reg_num(t[begin + 3].text, sr)) {
        Insn insn;
        insn.op = Op::S2R;
        insn.dst = reg_of(t[begin + 1].text, why, true);
        if (insn.dst < 0) {
            return false;
        }
        insn.sr = sr;
        insns.push_back(insn);
        return true;
    }
    // `%ntid.x` / `%ntid.y` 走常量 bank 0x0（不是 S2R）—— 见 ntid_offset 的注释。
    if (end - begin == 4 && t[begin + 3].text.rfind("%ntid.", 0) == 0) {
        return emit_ntid(t, begin, end, why);
    }
    // `mov.u64` 的符号源：`%SPL`（栈帧分配）/ shared 符号（段内偏移）。
    bool sym_ok = false;
    if (emit_mov_u64_sym(t, begin, end, sym_ok, why)) {
        return sym_ok;
    }
    return emit_mov_imm(t, begin, end, why);
}

// `mov.u64` 的符号源分派（抽出来压 `emit_mov` 的 CCN）：
//   `mov.u64 %SPL, __local_depot0` → **栈帧分配**（实测 ptxas：`IADD3 R1, R1, -<size>, RZ`，
//     size = local 段总大小对齐到 8 的倍数）。`%SPL` 本身 = R1（stack pointer，
//     prologue 已发 `MOV R1, c[0x0][0x28]`）。
//   `mov.u64 %rd, <shared 符号>` → 立即数偏移（spike/shared-symbol/）。
// 返回 true = 已处理（`ok` 里是结果）；false = 不是符号源（交给 emit_mov_imm）。
bool Emitter::emit_mov_u64_sym(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                               bool& ok, std::string& why) {
    if (end - begin != 4 || t[begin].text != "mov.u64") {
        return false;
    }
    if (t[begin + 1].text == "%SPL") {
        ok = emit_spl_frame(t, why);
        return true;
    }
    const auto it = shared_offsets_.find(t[begin + 3].text);
    if (it != shared_offsets_.end()) {
        ok = emit_mov_shared(t, begin, it->second, why);
        return true;
    }
    const auto gv = global_slots_.find(t[begin + 3].text);
    if (gv != global_slots_.end()) {
        ok = emit_mov_global(t, begin, gv->second, why);
        return true;
    }
    return false;
}

// `mov.u64 %SPL, __local_depot0` → `IADD3 R1, R1, -<size>, RZ`（栈帧分配，32 位）。
// 实测 ptxas：`.local .b8 x[36]` → `IADD3 R1, R1, -0x28, RZ`（36 向上对齐 8 → 40）。
// 立即数是**负数**（0 - size 的 32 位补码，`imm_is_const=false`）。
bool Emitter::emit_spl_frame(const std::vector<Token>& t, std::string& why) {
    (void)t;
    if (local_size_ == 0) {
        why = "mov.u64 %SPL 但没有 `.local` 声明（栈帧大小为 0）";
        return false;
    }
    Insn insn;
    insn.op = Op::Iadd3;
    insn.dst = 1;                 // R1 = stack pointer
    insn.src_tail = 1;            // R1
    insn.imm = 0u - local_size_;  // 负数（32 位补码）
    insn.imm_is_const = false;
    insns.push_back(insn);
    return true;
}

// `mov.u64 %rd4, __shared_sdata` → 立即数偏移（`IMAD.MOV.U32 Rd, RZ, RZ, <offset>`）。
// 依据 spike/shared-symbol/：ptxas 把 shared 变量地址编成**段内偏移的立即数**
// （`STS [RZ]` / `STS [0x200]`），按声明顺序累加大小。
// 64 位目的：低半装偏移、高半装 0（shared 偏移 < 4GB，高半恒 0）。
bool Emitter::emit_mov_shared(const std::vector<Token>& t, std::size_t begin, std::uint32_t offset,
                              std::string& why) {
    const int reg = reg_of(t[begin + 1].text, why, true);
    if (reg < 0) {
        return false;
    }
    Insn lo;
    lo.op = Op::ImadMovImm;
    lo.dst = reg;
    lo.imm = offset;
    lo.imm_is_const = false;
    insns.push_back(lo);
    Insn hi;
    hi.op = Op::ImadMovImm;
    hi.dst = reg + 1;
    hi.imm = 0;
    hi.imm_is_const = false;
    insns.push_back(hi);
    return true;
}

// `mov.u64 %rd, g_counter` → 地址从 **c[0x4]** 读（`spike/cubin-global/` §6 实测）：
//   `MOV Rd, c[0x4][槽*8]` + `IMAD.MOV.U32 Rd+1, RZ, RZ, c[0x4][槽*8+4]`
// 与 `c[0x0]` 那一档**同一个 opcode**，差别只在 w1 的 bank 字节（1 vs 0）。
// 地址本身由**驱动的重定位**填进 `.nv.constant4`（删掉 `.rel.nv.constant4` 真机 rc=700）。
bool Emitter::emit_mov_global(const std::vector<Token>& t, std::size_t begin, std::uint32_t slot,
                              std::string& why) {
    const int reg = reg_of(t[begin + 1].text, why, true);
    if (reg < 0) {
        return false;
    }
    const std::uint32_t off = slot * 8;
    Insn lo;
    lo.op = Op::MovConst;
    lo.dst = reg;
    lo.imm = off;
    lo.imm_is_const = true;
    lo.const_bank = 4;  // 文本是 `c[0x4]`（w1 的 bank 字节由 encode 映射成 1）
    insns.push_back(lo);
    Insn hi;
    hi.op = Op::ImadMovConst;
    hi.dst = reg + 1;
    hi.imm = off + 4;
    hi.imm_is_const = true;
    hi.const_bank = 4;
    insns.push_back(hi);
    return true;
}

// `mov.u32 %r1, 42` → IMAD.MOV.U32 Rd, RZ, RZ, 42
// 注意 tokenize 会把 `,` 切成独立 token，所以立即数在 begin+3 而不是 begin+2。
bool Emitter::emit_mov_imm(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                           std::string& why) {
    if (end < begin + 4) {
        why = "mov 形态不认识";
        return false;
    }
    const int reg = reg_of(t[begin + 1].text, why, true);
    if (reg < 0) {
        return false;
    }
    // **寄存器源**（`mov.u32 %r102, %r1`，2026-12-19）→ `IMAD.MOV.U32 Rd, RZ, RZ, Rs`
    // （opcode 0x7224，**源在 Rc = w2.low8**、w1 是 RZ —— 见 spike/sass-movreg/）。
    std::string ignored;
    const int src = reg_of(t[begin + 3].text, ignored);
    if (src >= 0) {
        Insn insn;
        insn.op = Op::ImadMovReg;
        insn.dst = reg;
        insn.rc_reg = src;
        insns.push_back(insn);
        // **64 位寄存器搬运 = 两条**：低半 base、高半 base+1（`mov.b64 %rdA, %rdB`）。
        // 早先只发低半 → 高半是垃圾（hacc 的 `setv(int*, …)`：指针高半丢 → 真机 700）。
        if (has_64bit_type(t[begin].text)) {
            pin_hi(t[begin + 1].text, true);  // 高半那半个号也要钉住
            pin_hi(t[begin + 3].text, false);
            Insn hi = insn;
            hi.dst = reg + 1;
            hi.rc_reg = src + 1;
            insns.push_back(hi);
        }
        return true;
    }
    std::uint32_t imm = 0;
    if (!parse_u32(t[begin + 3].text, imm)) {
        why = "mov 的立即数不是数字：" + t[begin + 3].text;
        return false;
    }
    Insn insn;
    insn.op = Op::ImadMovImm;
    insn.dst = reg;
    insn.imm = imm;
    insn.imm_is_const = false;
    insns.push_back(insn);
    return true;
}

// `%ntid.*` 在 SASS 里**不是 S2R** —— 是常量 bank 0x0 的读（ptxas 实测，sm_80）：
//   mov.u32 %r, %ntid.x  →  IMAD.MOV.U32 R5, RZ, RZ, c[0x0][0x0]
//   mov.u32 %r, %ntid.y  →  IMAD.MOV.U32 R5, RZ, RZ, c[0x0][0x4]
//   mov.u32 %r, %ntid.z  →  IMAD.MOV.U32 R5, RZ, RZ, c[0x0][0x8]
// **步长是 4**（逐个单独测出来的；早先「步长 8」的读数是误读 —— 那个样本里 x/y 同时出现）。
// `%ntid.z` 暂不支持：它在 hacc 产物里没出现过（那 3 个产物只用 x/y），
// 没验过的形态明确报错、不猜（AGENTS 硬约束 2）。
bool ntid_offset(const std::string& name, std::uint32_t& out) {
    if (name == "%ntid.x") {
        out = 0x0;
        return true;
    }
    if (name == "%ntid.y") {
        out = 0x4;
        return true;
    }
    return false;
}

// `mov.u32 %r1, %ntid.x` → IMAD.MOV.U32 Rd, RZ, RZ, c[0x0][0x0]（常量 bank 源，不是 S2R）。
// 编码走与 `ld.param` 同一条路：`imm_is_const = true` → 编码器把偏移 << 6、置 bit9。
// `%ntid.z` 的偏移随 ptxas 布局变（不可靠）→ 明确报错（见 ntid_offset 的注释）。
bool Emitter::emit_ntid(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why) {
    (void)end;  // 形态由调用方（`end - begin == 4`）保证，这里不再用
    std::uint32_t offset = 0;
    if (!ntid_offset(t[begin + 3].text, offset)) {
        why = "不支持的 ntid 分量：" + t[begin + 3].text +
              "（%ntid.z 的常量 bank 偏移随布局变，先不编）";
        return false;
    }
    const int reg = reg_of(t[begin + 1].text, why, true);
    if (reg < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::ImadMovImm;
    insn.dst = reg;
    insn.imm = offset;
    insn.imm_is_const = true;
    insns.push_back(insn);
    return true;
}

// PTX 算术助记符 → (SASS op, LUT)。`sub` 不换 opcode，靠 negate 位。
// 算术助记符判定。抽出来是为了让 `emit_stmt` 的分派链不至于把 CCN 顶穿。
bool is_load_or_mov(const std::string& head) {
    // `mov.b32` 与 `mov.u32` 语义等价（ptxas 两者产出同一串 SASS，见 emit_load 的注释）。
    // `mov.u64` 只认 shared 符号（`emit_mov_shared`）；别的形态会落到 emit_mov_imm 报错。
    return head.rfind("ld.", 0) == 0 || head == "mov.u32" || head == "mov.b32" ||
           head == "mov.u64" || head == "mov.b64" || head == "mov.f32" ||
           head.rfind("cvta.", 0) == 0;
}

// `bra L1;` / `bra.uni L1;` —— 目标先记名字，偏移由 resolve_branches 统一回填。
bool Emitter::strip_pred_prefix(const std::vector<Token>& t, std::size_t& b, std::size_t end,
                                std::uint8_t& pred, bool& pred_not, std::string& why) const {
    pred = 7;
    pred_not = false;
    if (t[b].text.empty() || t[b].text[0] != '@') {
        return true;
    }
    std::string pred_tok;
    if (!split_ptx_pred(t[b].text, pred_tok, pred_not)) {
        why = "认不出的谓词前缀：" + t[b].text;
        return false;
    }
    const int pd = pred_of(pred_tok, why);
    if (pd < 0) {
        return false;
    }
    pred = static_cast<std::uint8_t>(pd);
    ++b;
    if (b >= end) {
        why = "谓词后面没有指令";
        return false;
    }
    return true;
}

// 谓词**槽号**：callee 的谓词（`%f_p*`，device call 的预处理改出来的）**+64** ——
// 不然它和 caller 的 `%p<N>` 会算到同一个 rk（`pred_alloc_` 就是按槽号当 key 的），
// 两个不同的谓词被当成同一个 → 分到同一个物理谓词 → 互相踩。
int pred_slot(const std::string& key, int index) {
    return is_callee_key(key) ? index + 64 : index;
}

// 收集遍：把谓词的生命期记进 ranges_（key = "p#<槽号>"）+ cfg 的 use/def 事实。
// 抽出来压 pred_of 的 CCN。
void Emitter::record_pred_live(int slot, bool is_def) const {
    const std::string rk = "p#" + std::to_string(slot);
    LiveRange& range = (*ranges_)[rk];
    range.key = "p";
    range.index = slot;
    range.bits = 1;
    if (range.start < 0 || stmt_pos_ < range.start) {
        range.start = stmt_pos_;
    }
    if (slot >= 64) {
        range.start = 0;  // callee 的谓词：同 %f_* 的 vreg，保守从 0 起（见 record_live_range）
    }
    if (stmt_pos_ > range.end) {
        range.end = stmt_pos_;
    }
    auto& bucket = is_def ? cfg_.defs : cfg_.uses;
    bucket[static_cast<std::size_t>(stmt_pos_)].insert(rk);
}

int Emitter::pred_of(const std::string& tok, std::string& why, bool is_def) const {
    std::string key;
    int index = 0;
    if (!split_vreg(tok, key, index) || index < 1) {
        why = "不是合法的谓词：" + tok;
        return -1;
    }
    const auto it = regs_.find(key);
    if (it == regs_.end() || !it->second.is_pred) {
        why = "未声明的谓词：" + tok;
        return -1;
    }
    // 收集遍：记谓词的生命期（池只有 P0..P5，要按生命期复用）。
    const int slot = pred_slot(key, index);
    if (ranges_ != nullptr) {
        record_pred_live(slot, is_def);
    }
    // 分配后：查谓词分配结果（`pred_alloc_`，由 allocate_preds 填）。
    if (!pred_alloc_.empty()) {
        const auto m = pred_alloc_.find(slot);
        if (m == pred_alloc_.end()) {
            why = "谓词未分配：" + tok;
            return -1;
        }
        return m->second;
    }
    // 按实际使用分配的映射（`pred_map`）；空表 = 老路径（线性 `base + (index-1)`）。
    if (!it->second.pred_map.empty()) {
        const auto m = it->second.pred_map.find(index);
        if (m == it->second.pred_map.end()) {
            why = "谓词声明了但没用到（按实际使用分配）：" + tok;
            return -1;
        }
        return m->second;
    }
    return it->second.base + (index - 1);
}

// `mov.u32` / `mov.b32` / `mov.u64` / `mov.f32` 都走 `emit_mov` 分派。
// 抽出来压 `emit_load` 的 CCN（加 mov.f32 后它到了 11，上限 10）。
bool is_mov_head(const std::string& head) {
    return head == "mov.u32" || head == "mov.b32" || head == "mov.u64" || head == "mov.b64" ||
           head == "mov.f32";
}

// 这几族 cvta 在 SASS 里**都没有指令**（ptxas 折掉，spike/cvta/ 实测）→ 一律 d = s：
//   `cvta.to.global.u64`（hacc 里 172 次）/ `cvta.local.u64`（1）/ `cvta.to.local.u64`（1）。
//
// ⚠️ `cvta.shared.u64` **不在这张表里**（2026-12-25 订正）：它是 shared 偏移 → generic 地址，
// 要**加上 shared 窗口基址 `c[0x0][0x18]`** → 走 `emit_cvta_shared`。以前当别名用，
// 只有后续走 `ld.shared`/`st.shared` 才碰巧对（那本来也是类型不符的 PTX）；
// `wmma.load.*` 这类 generic 访存拿 0xc 当地址 → 真机 700。
bool is_cvta_alias(const std::string& head) {
    static const char* const kTable[] = {"cvta.to.global.u64", "cvta.local.u64",
                                         "cvta.to.local.u64"};
    for (const char* name : kTable) {
        if (head == name) {
            return true;
        }
    }
    return false;
}

// `cvta.shared.u64 d, s` —— **shared 偏移 → generic 地址**：`d = c[0x0][0x18] + s`
// （`c[0x0][0x18]` 是 shared 窗口的基址；ptxas 用 `ULDC.64 UR4, c[0x0][0x18]` + `LEA` 加）。
// 我们没 uniform 通路，用两条 `MOV Rd, c[0x0][off]` + `IADD3`/`IADD3.X` 拼。
bool Emitter::emit_cvta_shared(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                               std::string& why) {
    if (end - begin != 4) {
        why = "cvta 语句形态不认识";
        return false;
    }
    const int dst = reg_of(t[begin + 1].text, why, true);
    if (dst < 0) {
        return false;
    }
    const int src = reg_of(t[begin + 3].text, why);
    if (src < 0) {
        return false;
    }
    Insn lo;
    lo.op = Op::MovConst;
    lo.dst = dst;
    lo.imm = 0x18;
    lo.imm_is_const = true;
    insns.push_back(lo);
    Insn hi = lo;
    hi.dst = dst + 1;
    hi.imm = 0x1c;
    insns.push_back(hi);
    Insn add;
    add.op = Op::Iadd3;
    add.dst = dst;
    add.src_tail = dst;
    add.src2_reg = src;
    add.carry_out = static_cast<std::uint8_t>(kCarryPred);
    insns.push_back(add);
    Insn addhi;
    addhi.op = Op::Iadd3;
    addhi.dst = dst + 1;
    addhi.src_tail = dst + 1;
    addhi.src2_reg = src + 1;
    addhi.carry_in = kCarryPred;
    insns.push_back(addhi);
    return true;
}

// `cvta.to.global.u64 %rd2, %rd1;` → **不产指令**（ptxas 也折掉：参数本来就是 global 地址）。
// 只把 (d, s) 记成别名，由分配器让它们用同一个物理寄存器。
bool Emitter::emit_cvta_alias(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                              std::string& why) {
    if (end - begin != 4) {
        why = "cvta 语句形态不认识";
        return false;
    }
    if (reg_of(t[begin + 1].text, why, true) < 0 || reg_of(t[begin + 3].text, why) < 0) {
        return false;
    }
    const std::string dst = rk_of(t[begin + 1].text);
    const std::string src = rk_of(t[begin + 3].text);
    if (dst.empty() || src.empty()) {
        why = "cvta 的操作数不是虚拟寄存器";
        return false;
    }
    cfg_.aliases.emplace_back(dst, src);
    return true;
}

// `setp.<rel>.u32 %p1, %r1, %r2;` → ISETP.<rel>.U32.AND P1, PT, R1, R2, PT
// 第二源可以是立即数（此时换成 IsetpImm 的 opcode）。
// 把 ISETP 形态的 insn 改成 FSETP 形态（2026-12-21，spike/fsetp/）：只换 opcode。
// **比较码不动** —— PTX 的 `setp.{eq,ne,lt,le,gt,ge}.f32` 是**有序**比较（NaN → 假），
// 正好对上 FSETP 的 F/LT/EQ/LE/GT/NE/GE（同一套 0..7）；8..15 那半是 unordered 档
// （`setp.neu.f32` 之类，语料里没有 → 不认）。
// 抽成自由函数是为了压 emit_setp 的 CCN。
void setp_float_fixup(Insn& insn) {
    if (insn.op == Op::IsetpReg) {
        insn.op = Op::FsetpReg;
    } else if (insn.op == Op::IsetpImm) {
        insn.op = Op::FsetpImm;
    }
}

// 64 位比较 `setp.<rel>.{s64,u64} p, a, b` —— **不用 ISETP 的 `.EX`**（语义没验对，
// 见 spike/isetp64/README.md），改用 `setp.CmpOp.BoolOp` 那三个 BoolOp 拼（PTX ISA 9.5
// §9.7.7.2：`p = BoolOp(t, c)`）：
//   eq :  ISETP.EQ.AND P6, PT, a_hi, b_hi, PT      （高字相等）
//         ISETP.EQ.AND Pd, PT, a_lo, b_lo, P6      → (低字相等) AND (高字相等)
//   其它: ISETP.EQ.AND P6, PT, a_hi, b_hi, PT      （高字相等）
//         ISETP.<rel>.AND P6, PT, a_lo, b_lo, P6   → (低字 rel，**无符号**) AND 高字相等
//         ISETP.<rel>.OR  Pd, PT, a_hi, b_hi, P6   → (高字 rel) OR 上面
// 高字 rel 在 s64 是有符号、u64 无符号；低字一律**无符号**（符号位在高字）。
// 临时谓词借 `kCarryPred`（P6）：它跟 add/sub 的进位只在各自那对指令里活，不撞。
// `setp.*.s64` 的第二源：寄存器直接用；**立即数**先搬进一对合成寄存器
// （`IMAD.MOV.U32` ×2，高字按 s64 符号扩展）—— 后面的三条 ISETP 复用寄存器那条路。
bool Emitter::setp64_operand(const std::string& head, const std::string& tok, int& b,
                             std::string& why) {
    std::string ignored;  // 先试寄存器：失败会写 why，但下一步可能成功（立即数）→ 别污染 why
    b = reg_of(tok, ignored);
    if (b >= 0) {
        return true;
    }
    std::uint32_t imm = 0;
    if (!parse_u32(tok, imm)) {
        why = "setp 的第二源既不是寄存器也不是立即数：" + tok;
        return false;
    }
    b = synth_reg(1, 64, why);
    if (b < 0) {
        return false;
    }
    const bool sign_hi = head.find(".s64") != std::string::npos && (imm & 0x80000000u) != 0;
    Insn lo_c;
    lo_c.op = Op::ImadMovImm;
    lo_c.dst = b;
    lo_c.imm = imm;
    insns.push_back(lo_c);
    Insn hi_c = lo_c;
    hi_c.dst = b + 1;
    hi_c.imm = sign_hi ? 0xffffffffu : 0u;
    insns.push_back(hi_c);
    return true;
}

bool Emitter::emit_setp_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                           std::string& why) {
    const std::string& head = t[begin].text;
    if (end < begin + 6) {
        why = "setp 语句形态不认识";
        return false;
    }
    sass::CmpCode rel{};
    if (!setp_cmp(head, rel)) {
        why = "不支持的比较：" + head;
        return false;
    }
    const int pd = pred_of(t[begin + 1].text, why, true);
    if (pd < 0) {
        return false;
    }
    const int a = reg_of(t[begin + 3].text, why);  // 64 位寄存器对：a / a+1
    if (a < 0) {
        return false;
    }
    int b = 0;
    if (!setp64_operand(head, t[begin + 5].text, b, why)) {
        return false;
    }
    Insn p6;  // p6 = (a_hi == b_hi)
    p6.op = Op::IsetpReg;
    p6.cmp = sass::CmpCode::EQ;
    p6.dst = static_cast<std::uint8_t>(kCarryPred);
    p6.src_tail = a + 1;
    p6.src2_reg = b + 1;
    insns.push_back(p6);
    Insn lo = p6;
    lo.cmp = rel;
    lo.src_tail = a;
    lo.src2_reg = b;
    lo.isetp_combine = static_cast<std::uint8_t>(kCarryPred);  // `… , P6` —— AND 高字相等
    lo.isetp_signed = false;                                   // 低字：无符号
    if (rel == sass::CmpCode::EQ) {
        // ⚠️ 真机实测（2026-12，min_shared64.ptx / setp.eq.s64）：两条 ISETP **相邻**时，
        // 第二条读第一条刚写的 P6 会读到「假」（结果恒 0）。中间垫一条 `NOP` 就对了。
        // 根因未查：我们的控制字恒填 `kControlWord`（不做调度），没有 wait/stall 位。
        // 其它关系走 3 条 ISETP 的形态（lo → hi）实测没这个问题，所以只在这里垫。
        lo.dst = static_cast<std::uint8_t>(pd);
        insns.push_back(lo);
        return true;
    }
    insns.push_back(lo);  // 低字 rel 的结果留在 P6
    Insn hi = lo;
    hi.dst = static_cast<std::uint8_t>(pd);
    hi.src_tail = a + 1;
    hi.src2_reg = b + 1;
    hi.isetp_signed = head.find(".s64") != std::string::npos;  // 高字：s64 有符号
    hi.isetp_boolop = 1;                                       // OR
    insns.push_back(hi);
    return true;
}

bool Emitter::emit_setp(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why) {
    if (has_64bit_type(t[begin].text)) {  // `setp.*.s64/u64` → 2~3 条 ISETP（BoolOp 拼）
        return emit_setp_64(t, begin, end, why);
    }
    if (end < begin + 6) {
        why = "setp 语句形态不认识";
        return false;
    }
    Insn insn;
    if (!setp_cmp(t[begin].text, insn.cmp)) {
        why = "不支持的比较：" + t[begin].text;
        return false;
    }
    // `.s32` 是**有符号**（w2 bit9；文本不写 `.U32`）—— 以前一律当无符号编，是静默错值。
    insn.isetp_signed = t[begin].text.find(".s32") != std::string::npos;
    const int pd = pred_of(t[begin + 1].text, why, true);
    if (pd < 0) {
        return false;
    }
    insn.dst = pd;  // ISETP 的 dst 是目标谓词号
    insn.src_tail = reg_of(t[begin + 3].text, why);
    if (insn.src_tail < 0) {
        return false;
    }
    std::string ignored;
    const int src2 = reg_of(t[begin + 5].text, ignored);
    if (src2 >= 0) {
        insn.op = Op::IsetpReg;
        insn.src2_reg = src2;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.op = Op::IsetpImm;
        insn.imm = imm;
    }
    // `setp.*.f32` 是 **FSETP**（另一个 opcode + 4 位浮点比较码）—— 不能按 ISETP 编
    // （那是比位模式：-1.0f > 0.0f 会成真）。形态差异收在 setp_float_fixup 里。
    if (t[begin].text.find(".f32") != std::string::npos) {
        setp_float_fixup(insn);
    }
    insns.push_back(insn);
    return true;
}

bool Emitter::emit_bra(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::uint8_t pred, bool pred_not, std::string& why) {
    if (end - begin != 2) {
        why = "bra 只支持单目标";
        return false;
    }
    Insn insn;
    insn.op = Op::Bra;
    insn.pred = pred;  // 7 = 无条件
    insn.pred_not = pred_not;
    insns.push_back(insn);
    pending_.emplace_back(insns.size() - 1, t[begin + 1].text);
    // CFG 事实：带谓词的分支两条路都走，无条件的只走目标。
    cfg_.branch_target[static_cast<std::size_t>(stmt_pos_)] = t[begin + 1].text;
    cfg_.branch_cond[static_cast<std::size_t>(stmt_pos_)] = (pred != 7);
    return true;
}

// `call.abi <标签>;` —— **合成语句**（PTX 里没有；device call ABI 的预处理造出来的）。
// 发 `CALL.REL.NOINC`；w1（相对目标）= 标签所在指令 −（本条 + 1），由 `resolve_branches` 回填
// （与 BRA 同一套公式：`delta*16 - 16`）。
bool Emitter::emit_call_abi(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    if (end - begin < 2) {
        why = "call.abi 缺标签";
        return false;
    }
    Insn insn;
    insn.op = Op::CallRel;
    insns.push_back(insn);
    pending_.emplace_back(insns.size() - 1, t[begin + 1].text);
    return true;
}

// `retaddr.abi %pin4;` —— **合成语句**：把返回地址（**绝对 in-text 偏移** = CALL 的下一条）
// 装进 Rd（`IMAD.MOV.U32 Rd, RZ, RZ, <imm>`），imm 由 `resolve_branches` 回填。
// 依据 spike/call/README.md：ptxas -O0 自己就是 `MOV R2, 0x40`（call 的下一条），
// 返回地址**不是** CALL 硬件给的 —— 得调用方自己装。
bool Emitter::emit_retaddr(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                           std::string& why) {
    if (end - begin < 2) {
        why = "retaddr.abi 缺目的寄存器";
        return false;
    }
    const int reg = reg_of(t[begin + 1].text, why, true);
    if (reg < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::ImadMovImm;
    insn.dst = reg;
    insn.imm = 0;  // 占位；resolve_branches 回填绝对偏移
    insn.imm_is_const = false;
    insns.push_back(insn);
    pending_abs_.push_back(insns.size() - 1);
    return true;
}

// `ret.abi <函数标签>;` —— 发 `RET.REL.NODEC`：**返回地址寄存器固定 R2**（与 ptxas -O0 一致：
// callee 先 `mov.u32 %pin3, %pin4` 把 R3 里的返回地址搬进 R2，再 RET R2）；
// w1 = 相对「函数头」的偏移，标签就是函数头那条指令（同一个 resolve_branches 公式）。
bool Emitter::emit_ret_abi(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                           std::string& why) {
    if (end - begin < 2) {
        why = "ret.abi 缺函数标签";
        return false;
    }
    (void)t;  // 标签不用了：w1 直接按 pc 0 算（见 resolve_branches 的 pending_ret_）
    Insn insn;
    insn.op = Op::RetRel;
    insn.src_tail = 2;  // R2
    insns.push_back(insn);
    pending_ret_.push_back(insns.size() - 1);
    cfg_.returns[static_cast<std::size_t>(stmt_pos_)] = true;  // CFG：不落到下一条
    return true;
}

// `cvt.rn.f32.s32 %f1, %r1;` / `cvt.rn.f32.u32 %f1, %r1;` → `I2F Rd, Rs`（2026-12-19）。
// 实测（spike/i2f/）：opcode 0x7306（常量 bank 源是 0x7b06，ctxas 不产）；
// dst = w0.byte2、**源在 w1**、w0.byte3 恒 0；w2 = 0x00201000 | (signed << 10)。
// 只认这两种（hacc 只产 `.rn` + s32/u32 源）。别的 cvt 形态（`cvt.s64.s32` /
// `cvt.rn.f32.f32`（f16）/ `cvt.rzi.s32.f32`（F2I）…）明确报错，不猜。
// `cvt.<round>.{s32,u32}.f32` → F2I、`cvt.<round>.f32.f32` → FRND。
// 返回 0 = 不是这一族 / 1 = F2I / 2 = FRND；舍入取值与 w2 的 bit14..15 对齐
// （0 = rni / 1 = rmi / 2 = rpi / 3 = rzi）。
int cvt_f32_form(const std::string& head, std::uint8_t& round, bool& is_unsigned) {
    struct Entry {
        const char* prefix;
        std::uint8_t round;
    };
    static constexpr Entry kTable[] = {
        {"cvt.rni.", 0},
        {"cvt.rmi.", 1},
        {"cvt.rpi.", 2},
        {"cvt.rzi.", 3},
    };
    for (const Entry& e : kTable) {
        if (head.rfind(e.prefix, 0) != 0) {
            continue;
        }
        const std::string tail = head.substr(std::string(e.prefix).size());
        round = e.round;
        if (tail == "f32.f32") {
            return 2;  // FRND（`cvt.r*i.f32.f32`）
        }
        if (tail != "s32.f32" && tail != "u32.f32") {
            return 0;
        }
        is_unsigned = tail == "u32.f32";
        return 1;  // F2I
    }
    return 0;
}

// `cvt.rzi.s32.f32 %r1, %f1` → `F2I.TRUNC.NTZ R1, R_f`（2026-12-21，spike/f2i/）。
// 与 I2F 同形：dst = w0.byte2、**源在 w1**（src2_reg）、w0.byte3 恒 0；
// w2 = 0x00203000 | (有符号 ? 0x100 : 0) | (舍入 << 14)。
bool Emitter::emit_f2i(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::uint8_t round, bool is_unsigned, std::string& why) {
    if (end - begin != 4) {
        why = "cvt 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::F2I;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.src2_reg = reg_of(t[begin + 3].text, why);
    if (insn.src2_reg < 0) {
        return false;
    }
    insn.src_tail = 0;  // w0.byte3 恒 0（实测）
    insn.src_unsigned = is_unsigned;
    insn.f2i_round = round;
    insns.push_back(insn);
    return true;
}

// `cvt.rzi.f32.f32 %f1, %f2` → `FRND.TRUNC R1, R2`（2026-12-21，spike/frnd/）。
// 与 F2I 同形（只是没有 有符号/无符号 那位）：w2 = 0x00201000 | (舍入 << 14)。
bool Emitter::emit_frnd(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::uint8_t round, std::string& why) {
    if (end - begin != 4) {
        why = "cvt 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::FRND;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.src2_reg = reg_of(t[begin + 3].text, why);
    if (insn.src2_reg < 0) {
        return false;
    }
    insn.src_tail = 0;  // w0.byte3 恒 0（实测）
    insn.f2i_round = round;
    insns.push_back(insn);
    return true;
}

// `cvt.*.f32` 这一族（F2I / FRND）。命中就发射（或写 why）并返回 true；不是这一族 → false。
// 抽出来是为了压 emit_cvt 的 CCN（它已经 9）。
bool Emitter::emit_cvt_f32_family(const std::string& head, const std::vector<Token>& t,
                                  std::size_t begin, std::size_t end, std::string& why) {
    if (head == "cvt.rn.f16.f32" || head == "cvt.f32.f16" || head == "cvt.u16.u32" ||
        head == "cvt.u32.u16") {
        return emit_cvt_f16(head, t, begin, end, why);
    }
    std::uint8_t round = 0;
    bool is_unsigned = false;
    const int form = cvt_f32_form(head, round, is_unsigned);
    if (form == 1) {
        return emit_f2i(t, begin, end, round, is_unsigned, why);
    }
    if (form == 2) {
        return emit_frnd(t, begin, end, round, why);
    }
    return false;
}

// `cvt.u32.u64` —— 64 位源取**低字**（`IMAD.MOV.U32 Rd, RZ, RZ, Ra_lo`）。
bool Emitter::emit_cvt_trunc64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                               std::string& why) {
    if (end - begin != 4) {
        why = "cvt 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::ImadMovReg;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.rc_reg = reg_of(t[begin + 3].text, why);
    if (insn.rc_reg < 0) {
        return false;
    }
    insns.push_back(insn);
    return true;
}

// f16 ↔ f32 的转换（2026-12-25，spike/f16/）：
//   `cvt.rn.f16.f32 %rs1, %f1` → **`F2FP.F16.F32.PACK_AB Rd, RZ, Ra`**（0x723e，结果在低半）
//   `cvt.f32.f16 %f2, %rs1`    → **`HADD2.F32 Rd, -RZ, Ra.H0_H0`**（0x7230，读 H0）
// 两条的 Ra 槽都是**固定 RZ**（前者正、后者取负 → 0 + x），我们硬编码。
// ptxas 对 `cvt.rn.f16.f32` 还有一条 `F2F.F16.F32`（0x7304）的走法，语义相同，不发。
bool Emitter::emit_cvt_f16(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                           std::size_t end, std::string& why) {
    if (end - begin != 4) {
        why = "cvt 语句形态不认识";
        return false;
    }
    if (head == "cvt.u16.u32" || head == "cvt.u32.u16") {
        return emit_cvt_trunc16(t, begin, why);
    }
    Insn insn;
    insn.op = head == "cvt.rn.f16.f32" ? Op::F2fp : Op::Hadd2;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.src2_reg = reg_of(t[begin + 3].text, why);
    if (insn.src2_reg < 0) {
        return false;
    }
    insns.push_back(insn);
    return true;
}

// `cvt.u16.u32`（截断）/ `cvt.u32.u16`（零扩展）—— 都是**与 0xffff 按位与**：
// `LOP3.LUT Rd, Ra, 0xffff, RZ, 0xc0, !PT`（ptxas 同形，spike/f16/ probe4）。
bool Emitter::emit_cvt_trunc16(const std::vector<Token>& t, std::size_t begin, std::string& why) {
    Insn insn;
    insn.op = Op::Lop3;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    insn.src_tail = reg_of(t[begin + 3].text, why);
    insn.imm = 0xffffu;
    insn.lut = 0xc0;
    if (insn.dst < 0 || insn.src_tail < 0) {
        return false;
    }
    insns.push_back(insn);
    return true;
}

// `cvt.u64.u32` / `cvt.s64.s32` —— 32 位源 → **64 位目的**（2026-12-21，spike/cvt64/）。
// 目的是一对寄存器：低半 `IMAD.MOV.U32 Rd, RZ, RZ, Rs`，高半：
//   `cvt.u64.u32` → 0（`IMAD.MOV.U32 Rd+1, RZ, RZ, RZ`）
//   `cvt.s64.s32` → 源算术右移 31 位（`SHF.R.S32.HI Rd+1, RZ, 0x1f, Rs`）
// ⚠️ ptxas 把高半放进 **UR**（`USHF.R.S32.HI UR4, …` + `HFMA2.MMA` 造 0）—— ctxas 没有
//    uniform 数据通路，走普通寄存器对，语义一样（e2e 上验过）。
bool Emitter::emit_cvt_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                          bool sign, std::string& why) {
    if (end - begin != 4) {
        why = "cvt 语句形态不认识";
        return false;
    }
    const int dst = reg_of(t[begin + 1].text, why, true);
    if (dst < 0) {
        return false;
    }
    const int src = reg_of(t[begin + 3].text, why);
    if (src < 0) {
        return false;
    }
    Insn lo;
    lo.op = Op::ImadMovReg;
    lo.dst = dst;
    lo.rc_reg = src;
    insns.push_back(lo);
    Insn hi;
    if (sign) {
        hi.op = Op::ShfRImm;
        hi.dst = dst + 1;
        hi.src_tail = sass::kRz;  // `.HI` 形态：byte3 恒 RZ
        hi.imm = 31;
        hi.rc_reg = src;
    } else {
        hi.op = Op::ImadMovReg;
        hi.dst = dst + 1;
        hi.rc_reg = sass::kRz;  // 高半 = 0
    }
    insns.push_back(hi);
    return true;
}

bool Emitter::emit_cvt(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why) {
    const std::string& head = t[begin].text;
    if (head == "cvt.u64.u32" || head == "cvt.s64.s32") {
        return emit_cvt_64(t, begin, end, head == "cvt.s64.s32", why);
    }
    if (head == "cvt.u32.u64") {
        return emit_cvt_trunc64(t, begin, end, why);
    }
    if (emit_cvt_f32_family(head, t, begin, end, why)) {
        return true;
    }
    const bool unsigned_in = head == "cvt.rn.f32.u32";
    if (head != "cvt.rn.f32.s32" && !unsigned_in) {
        why = "不支持的 cvt 形态：" + head;
        return false;
    }
    if (end - begin != 4) {
        why = "cvt 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::I2F;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    // 源必须是虚拟寄存器：hacc 的 `cvt` 源总是 `ld.param` 之后的寄存器
    // （ptxas 会把 ld.param 折进 `I2F Rd, c[0x0][off]`，ctxas 不做这个折叠）。
    insn.src2_reg = reg_of(t[begin + 3].text, why);
    if (insn.src2_reg < 0) {
        return false;
    }
    insn.src_tail = 0;  // w0.byte3 恒 0（实测）
    insn.src_unsigned = unsigned_in;
    insns.push_back(insn);
    return true;
}

// `prmt.b32 d, a, b, sel;` → `PRMT Rd, Ra, <sel>, Rb`（2026-12-21，spike/prmt/）。
// 字段：Rd = w0.byte2、Ra = w0.byte3（**第一个数据字 a**）、**w1 = 字节选择子**
// （寄存器 0x7216 / 立即数 0x7816）、**w2 低字节 = 第二个数据字 b**。
// ⚠️ 两个「数据」槽不能对调：只有 w1 能放立即数（这就是 ptxas 另发 0x7616 的原因）。
bool Emitter::emit_prmt(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why) {
    if (t[begin].text != "prmt.b32" || end < begin + 8) {
        why = "不支持的 prmt 形态：" + t[begin].text;
        return false;
    }
    Insn insn;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.src_tail = reg_of(t[begin + 3].text, why);
    if (insn.src_tail < 0) {
        return false;
    }
    insn.rc_reg = reg_of(t[begin + 5].text, why);
    if (insn.rc_reg < 0) {
        return false;
    }
    std::string ignored;
    const int sel = reg_of(t[begin + 7].text, ignored);
    if (sel >= 0) {
        insn.op = Op::PrmtReg;
        insn.src2_reg = sel;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 7].text, imm)) {
            why = "prmt 的选择子既不是寄存器也不是立即数：" + t[begin + 7].text;
            return false;
        }
        insn.op = Op::PrmtImm;
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insns.push_back(insn);
    return true;
}

// `selp.b32|u32|f32 d, a, b, %pX;` → `SEL Rd, Ra, Rb, Pn`（`selp.f32` → **FSEL**）
// （2026-12-21，spike/selp/）：Rd = w0.byte2、Ra = w0.byte3、Rb = w1、
// **谓词在 w2 的 bit23..25，取反在 bit26** —— 与 ISETP 的合并谓词同一个位域。
//
// ⚠️ SEL 只有**一个**立即数槽（w1）。两种情形要特别处理：
//   ① a 是立即数、b 是寄存器 → **换位 + 谓词取反**（`P ? imm : b` == `!P ? b : imm`）；
//   ② 两个源都是立即数 → 先 `IMAD.MOV.U32 Rd, RZ, RZ, a` 把 a 放进 Rd，再
//      `SEL Rd, Rd, b, P`（Ra == Rd 是合法的 —— ptxas 也发 `SEL R5, R5, …, !P1`）。
// `selp` 的整数档（b32/u32/s32 与 16 位 b16/u16/s16 —— 16 位的值在低半，SEL 一样使）。
bool selp_is_int(const std::string& head) {
    static const char* const kInt[] = {"selp.b32", "selp.u32", "selp.s32",
                                       "selp.b16", "selp.u16", "selp.s16"};
    for (const char* name : kInt) {
        if (head == name) {
            return true;
        }
    }
    return false;
}

bool Emitter::emit_selp(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why) {
    const std::string& head = t[begin].text;
    const bool is_f32 = head == "selp.f32";
    const bool int_sel = selp_is_int(head);
    if ((!int_sel && !is_f32) || end < begin + 8) {
        why = "不支持的 selp 形态：" + head;
        return false;
    }
    Insn insn;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    const int pd = pred_of(t[begin + 7].text, why);
    if (pd < 0) {
        return false;
    }
    insn.pred = static_cast<std::uint8_t>(pd);
    return emit_selp_src(t, begin, insn, is_f32, why);
}

// emit_selp 的「源 → opcode」选择（CCN 压回门槛内：拆了三个小函数）。
Op sel_op(bool is_f32, bool imm) {
    if (is_f32) {
        return imm ? Op::FselImm : Op::FselReg;
    }
    return imm ? Op::SelImm : Op::SelReg;
}

// selp 的一个源：先试寄存器，再试数字。都不是 → false（不猜）。
bool Emitter::sel_operand(const std::string& tok, int& reg, std::uint32_t& imm) {
    std::string ignored;
    reg = reg_of(tok, ignored);
    return reg >= 0 || parse_u32(tok, imm);
}

// 两个源都是立即数：w1 只有一个立即数槽 → 先把 a 搬进 Rd，再 `SEL Rd, Rd, b, P`。
void Emitter::emit_selp_imm_imm(Insn& insn, std::uint32_t imm_a, std::uint32_t imm_b, bool is_f32) {
    Insn mov;
    mov.op = Op::ImadMovImm;
    mov.dst = insn.dst;
    mov.imm = imm_a;
    mov.imm_is_const = false;
    insns.push_back(mov);
    insn.src_tail = insn.dst;  // Ra = Rd（Ra == Rd 合法，ptxas 也这么发）
    insn.imm = imm_b;
    insn.imm_is_const = false;
    insn.op = sel_op(is_f32, true);
    insns.push_back(insn);
}

// emit_selp 的两个源 + opcode 选择（抽出来压 emit_selp 的 CCN）。
bool Emitter::emit_selp_src(const std::vector<Token>& t, std::size_t begin, Insn& insn, bool is_f32,
                            std::string& why) {
    int ra = -1;
    int rb = -1;
    std::uint32_t imm_a = 0;
    std::uint32_t imm_b = 0;
    if (!sel_operand(t[begin + 3].text, ra, imm_a) || !sel_operand(t[begin + 5].text, rb, imm_b)) {
        why = "selp 的源既不是寄存器也不是立即数：" + t[begin + 3].text + " / " + t[begin + 5].text;
        return false;
    }
    if (ra < 0 && rb < 0) {
        emit_selp_imm_imm(insn, imm_a, imm_b, is_f32);
        return true;
    }
    if (ra < 0) {  // a 是立即数 → 换位 + 谓词取反（Ra 槽放不了立即数）
        insn.src_tail = rb;
        insn.pred_not = !insn.pred_not;
        insn.imm = imm_a;
        insn.imm_is_const = false;
        insn.op = sel_op(is_f32, true);
        insns.push_back(insn);
        return true;
    }
    insn.src_tail = ra;
    if (rb < 0) {
        insn.imm = imm_b;
        insn.imm_is_const = false;
    } else {
        insn.src2_reg = rb;
    }
    insn.op = sel_op(is_f32, rb < 0);
    insns.push_back(insn);
    return true;
}

// `mov.pred %pX, 0;` / `mov.pred %pX, -1;` / `mov.pred %pX, %pY;`（2026-12-20）。
//
// SASS **没有谓词搬移指令** → 三种都编成 ISETP（实测见 spike/movpred/）：
//   常量 0   → `ISETP.NE.AND Px, PT, RZ, RZ, PT`  （RZ ≠ RZ ⇒ 假）
//   常量 -1  → `ISETP.EQ.AND Px, PT, RZ, RZ, PT`  （RZ == RZ ⇒ 真）
//   复制 %pY → `ISETP.T.AND  Px, PT, RZ, RZ, Py`  （**cmp=T 恒真 AND 合并谓词=Py** ⇒ 结果 = Py）
// 合并谓词在 w2 的 bit23..25（7 = PT）；ctxas 原来的 ISETP 骨架里那位就是 7（PT），
// 所以老 golden 一字不改。
bool Emitter::emit_mov_pred(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    if (t[begin].text != "mov.pred") {
        why = "不支持的 mov.pred 形态：" + t[begin].text;
        return false;
    }
    if (end - begin != 4) {
        why = "mov.pred 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::IsetpReg;
    const int pd = pred_of(t[begin + 1].text, why, true);
    if (pd < 0) {
        return false;
    }
    insn.dst = pd;              // ISETP 的 dst 是目标谓词号
    insn.src_tail = sass::kRz;  // 第一源 RZ
    insn.src2_reg = sass::kRz;  // 第二源 RZ（两个都 RZ —— 结果只由 cmp 码 / 合并谓词定）
    std::string ignored;
    const int src_pred = pred_of(t[begin + 3].text, ignored);
    if (src_pred >= 0) {
        insn.cmp = CmpCode::T;  // 恒真 AND 合并谓词 → 结果就是源谓词
        insn.isetp_combine = static_cast<std::uint8_t>(src_pred);
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 3].text, imm)) {
            why = "mov.pred 的源既不是谓词也不是常量：" + t[begin + 3].text;
            return false;
        }
        // 0 = 假（`RZ ≠ RZ`）；非 0（PTX 写 `-1`，strtoul 得 0xffffffff）= 真（`RZ == RZ`）。
        insn.cmp = imm == 0 ? CmpCode::NE : CmpCode::EQ;
    }
    insns.push_back(insn);
    return true;
}

bool Emitter::emit_stmt(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why) {
    if (begin >= end) {
        return true;  // 空语句（连续分号）
    }
    // 剥谓词前缀 `@%p1` / `@!%p2`。tokenizer 不切 `@`，所以符号+名字是一个 token。
    std::uint8_t pred = 7;
    bool pred_not = false;
    std::size_t b = begin;
    if (!strip_pred_prefix(t, b, end, pred, pred_not, why)) {
        return false;
    }
    const std::string& head = t[b].text;
    if (head == "ret") {
        emit_exit();
        cfg_.returns[static_cast<std::size_t>(stmt_pos_)] = true;  // CFG：ret 不落到下一条
        return true;
    }
    if (head.rfind("setp.", 0) == 0) {
        return emit_setp(t, b, end, why);
    }
    if (is_load_or_mov(head)) {
        return emit_load(head, t, b, end, why);
    }
    if (head.rfind("st.", 0) == 0 || head.rfind("bar.", 0) == 0) {
        return emit_store(head, t, b, end, why);
    }
    return emit_other(head, t, b, end, pred, pred_not, why);
}

// `emit_stmt` 的「其他」分派：算术（is_arith）与分支（bra）。
// 抽出来压 emit_stmt 的 CCN（加 bar. 后它到了 11，上限 10）。
bool Emitter::emit_other(const std::string& head, const std::vector<Token>& t, std::size_t b,
                         std::size_t end, std::uint8_t pred, bool pred_not, std::string& why) {
    // 助记符前缀 → 处理函数。**加一条指令 = 加一行**（不加 if 分支、不涨任何函数的 CCN）——
    // 这就是 AGENTS.md 那半句「查表分派」。顺序即优先级：`mul.wide.` 必须在 `mul.` 之前。
    using Fn = bool (Emitter::*)(const std::vector<Token>&, std::size_t, std::size_t, std::string&);
    static const std::pair<const char*, Fn> kHeadTable[] = {
        {"mul.wide.", &Emitter::emit_mul_wide},
        {"mul.lo.", &Emitter::emit_mul_lo},
        {"mad.", &Emitter::emit_mad},
        {"shr.", &Emitter::emit_shr},
        {"max.", &Emitter::emit_imnmx},
        {"min.", &Emitter::emit_imnmx},
        {"add.", &Emitter::emit_arith},
        {"sub.", &Emitter::emit_arith},
        {"neg.s64", &Emitter::emit_arith},  // 只认 64 位（neg.s32 仍落到「不支持的语句」）
        {"and.", &Emitter::emit_arith},
        {"or.", &Emitter::emit_arith},
        {"xor.", &Emitter::emit_arith},
        {"shl.", &Emitter::emit_arith},
        {"mul.", &Emitter::emit_arith},
        {"fma.", &Emitter::emit_fma},
        {"abs.", &Emitter::emit_abs},
        {"selp.", &Emitter::emit_selp},
        {"prmt.", &Emitter::emit_prmt},
        {"shf.", &Emitter::emit_shf},
        {"prmt.", &Emitter::emit_prmt},
        {"cvt.", &Emitter::emit_cvt},
        {"mov.pred", &Emitter::emit_mov_pred},
        // `neg.s32` / `not.b32`（复用 IADD3 / LOP3）；`popc` / `brev` / `clz`（新编码）。
        {"neg.s32", &Emitter::emit_unary_logic},
        {"not.", &Emitter::emit_unary_logic},
        {"popc.", &Emitter::emit_bitop},
        {"brev.", &Emitter::emit_bitop},
        {"clz.", &Emitter::emit_bitop},
        // `wmma.mma.sync.aligned.row.col.m16n16k16.f32.f32` → WARPSYNC + 2 条 HMMA（2026-12-25）。
        // `cp.async.*` → LDGSTS / LDGDEPBAR / DEPBAR（2026-12-25）。
        {"cp.async.", &Emitter::emit_cp_async},
        {"wmma.load.", &Emitter::emit_wmma_mem},
        {"wmma.store.", &Emitter::emit_wmma_mem},
        {"wmma.", &Emitter::emit_wmma_mma},
        // `atom.global.*` → ATOMG / ATOMG.E.CAS（2026-12-24，spike/atom/）。
        {"atom.", &Emitter::emit_atom},
        // device call ABI 的合成语句（见 `emit_call_abi` 的注释）。
        {"call.abi", &Emitter::emit_call_abi},
        {"ret.abi", &Emitter::emit_ret_abi},
        {"retaddr.abi", &Emitter::emit_retaddr},
    };
    if (pred != 7 && head.rfind("mov.pred", 0) == 0) {
        why = "带谓词的 mov.pred 暂不支持：" + head;
        return false;
    }
    for (const auto& [prefix, fn] : kHeadTable) {
        if (head.rfind(prefix, 0) == 0) {
            return (this->*fn)(t, b, end, why);
        }
    }
    if (head == "bra" || head.rfind("bra.", 0) == 0) {
        return emit_bra(t, b, end, pred, pred_not, why);
    }
    why = "不支持的语句：" + head;
    return false;
}

// ---------------------------------------------------------------- 阶段驱动

// 样板前缀：ptxas 在每个 kernel 开头都会放这两条，缺了会出问题（见 spike/e2e-simple 的 700 教训）。
void emit_prologue(std::vector<Insn>& insns, bool needs_global_desc) {
    Insn stack_ptr;
    stack_ptr.op = Op::ImadMovConst;
    stack_ptr.dst = 1;  // R1
    stack_ptr.imm = 0x28;
    stack_ptr.imm_is_const = true;
    insns.push_back(stack_ptr);

    if (!needs_global_desc) {
        return;
    }
    Insn desc;
    desc.op = Op::Uldc64;
    desc.dst = kGlobalDescUr;
    desc.imm = 0x118;
    desc.imm_is_const = true;
    insns.push_back(desc);
}

// 有访存就需要 global descriptor。
bool needs_global_desc(const std::vector<Token>& tokens, const EntryLoc& loc) {
    for (std::size_t i = loc.body; i < loc.body_end; ++i) {
        const std::string& text = tokens[i].text;
        if (text.rfind("st.global", 0) == 0 || text.rfind("ld.global", 0) == 0 ||
            text.rfind("atom.global", 0) == 0) {
            return true;
        }
    }
    return false;
}

// 指令头 → 语句的 token 区间 `[span_begin, span_end)`：
//   * `span_begin` 把谓词前缀 `@%p1` 算进去（它属于语句，由 `emit_stmt` 里剥）；
//   * `span_end` 是 `;`（或块花括号）那个 token 的下标 —— `instruction_operands` 的
//     最后一个区间末尾正好是它；无操作数时就是 head+1。
// 抽出来压 translate_body 的 CCN（它加了 12）。
void statement_span(const std::vector<Token>& tokens, std::size_t head, std::size_t begin_hint,
                    std::size_t& span_begin, std::size_t& span_end) {
    span_begin = (head > begin_hint && tokens[head - 1].text[0] == '@') ? head - 1 : head;
    const std::vector<std::pair<std::size_t, std::size_t>> ops = instruction_operands(tokens, head);
    span_end = ops.empty() ? head + 1 : ops.back().second;
}

// 逐条语句翻译。
//
// **语句切分复用 `ptx/statement`**（`instruction_positions` + `instruction_operands`）——
// 那一份处理了块花括号 / 标签 / 向量操作数里的逗号，而且 `check/*`（R3/R4/R6）用的就是它。
// 以前这里自己按 `;` 切，代价已经显出来了：
//   * 声明（`.` 开头）要另外判一次 `is_decl` 才能跳过；
//   * **`{` 被当成语句头** → 设备调用块（`// callseq N, 0` 那种）报「不支持的语句：{」，
//     而块里其实是 `st.param` / `call.uni`（3 个产物卡在这个假的报错上）。
bool translate_body(const std::vector<Token>& tokens, std::size_t begin, std::size_t end,
                    Emitter& emitter, std::string& why) {
    const std::vector<std::size_t> heads = instruction_positions(tokens);
    std::size_t k = 0;
    while (k < heads.size() && heads[k] < begin) {
        ++k;
    }
    for (std::size_t i = begin; i < end; ++i) {
        const std::string& text = tokens[i].text;
        // 标签：tokenizer 把 `L1:` 整个切成一个 token（不单切冒号），所以按「以 `:` 结尾」认。
        if (text.size() >= 2 && text.back() == ':') {
            emitter.note_label(text.substr(0, text.size() - 1));
            continue;
        }
        if (k >= heads.size() || heads[k] != i) {
            continue;  // 不是指令头（操作数 / 声明 / 标点）
        }
        ++k;
        std::size_t stmt_begin = 0;
        std::size_t stmt_end = 0;
        statement_span(tokens, i, begin, stmt_begin, stmt_end);
        emitter.next_stmt();
        if (!emitter.emit_stmt(tokens, stmt_begin, stmt_end, why)) {
            why = "第 " + std::to_string(tokens[stmt_begin].line) + " 行：" + why;
            return false;
        }
    }
    return true;
}

bool check_params(const std::vector<Param>& params, const std::vector<Token>& tokens,
                  std::size_t entry, std::string& error) {
    for (const Param& p : params) {
        if (p.bytes > 0) {
            continue;
        }
        error = "第 " + std::to_string(tokens[entry].line) + " 行附近：不支持的参数类型（参数 " +
                p.name + "）";
        return false;
    }
    return true;
}

// 谓词分配 + 注入派发器（lower_entry 的一步）—— 抽出来压 CCN。
// 返回 false = 装不下（error 已填）。
bool alloc_preds_into(RangeTable& ranges, Emitter& emitter, std::string& error) {
    const std::map<int, int> pred_alloc = allocate_preds(ranges, error);
    if (!error.empty()) {
        return false;
    }
    emitter.set_pred_alloc(pred_alloc);
    return true;
}

// 第一遍：收集生命期（`lower_entry` 的一步）—— 抽出来压 CCN。
// 返回 false = 收集遍失败（error 已填）。
bool collect_pass(const std::vector<Token>& tokens, const EntryLoc& loc, RangeTable& ranges,
                  Emitter& collector, std::string& error) {
    collector.set_shared_offsets(collect_shared_offsets(tokens, loc.body, loc.body_end));
    collector.set_global_slots(collect_global_slots(tokens));
    collector.set_const_offsets(collect_const_offsets(tokens));
    collector.set_local_size(collect_local_size(tokens));
    collector.collect_into(&ranges);
    if (!translate_body(tokens, loc.body + 1, loc.body_end - 1, collector, error)) {
        return false;
    }
    // 直线区间在循环上会低估（回边让「已经死掉」的 vreg 又活过来），按控制流扩一遍再分配。
    widen_ranges_for_cfg(ranges, collector.cfg(), collector.stmt_count());
    // `cvta.to.global.u64` 不产指令：分配前把源的区间扩到覆盖目的，分配后再对齐两者的号。
    widen_cvta_aliases(ranges, collector.cfg().aliases);
    return true;
}

// 声明寄存器（`lower_entry` 的一步）—— 抽出来压 CCN。
// 返回 false = 声明失败（error 已填）。
bool decl_regs(const std::vector<Token>& tokens, const EntryLoc& loc,
               std::map<std::string, RegInfo>& regs, int& next_reg, int& next_pred,
               std::string& error) {
    // 谓词按**实际使用**分配（LLVM 后端批量声明 `%p<9>` / `%p<25>`，实际只用几个）。
    const std::vector<int> used_preds = collect_used_preds(tokens, loc.body, loc.body_end);
    for (std::size_t i = loc.body; i < loc.body_end; ++i) {
        if (tokens[i].text == ".reg" &&
            !record_reg_decl(tokens, i, regs, next_reg, next_pred, used_preds, error)) {
            error = "第 " + std::to_string(tokens[i].line) + " 行：" + error;
            return false;
        }
    }
    return true;
}

}  // namespace lower_detail

// `lower_entry` 是公开入口（`ctxas::codegen` 里声明），内部实体都在 lower_detail。
using namespace lower_detail;  // NOLINT(google-build-using-namespace)

// 把标签表拷进 `Lowered::labels`（`--labels` 用）。抽出来是为了不涨 `lower_entry` 的 CCN。
void fill_labels(const Emitter& emitter, Lowered& result) {
    for (const auto& [name, idx] : emitter.labels()) {
        result.labels.emplace_back(name, idx);
    }
}

// device call 的两条路（改的都是 token 流）：先试**内联**（`inline_calls`），内联不了
// 再试**真 ABI**（`device_call_abi`）；两条都不行就报内联那条错（它更接近「为什么」）。
// 抽成函数是为了不涨 `lower_entry` 的 CCN。
std::vector<Token> resolve_calls(const std::vector<Token>& in, std::string& error) {
    std::string inline_error;
    std::vector<Token> out = inline_device_calls(in, inline_error);
    if (inline_error.empty()) {
        return out;
    }
    std::string abi_error;
    std::vector<Token> abi = resolve_device_calls(in, abi_error);
    if (abi_error.empty()) {
        return abi;
    }
    // 两条都不行：把两条原因都带上（只看内联那条容易误判「只能内联」）。
    error = inline_error + "；ABI 也不行：" + abi_error;
    return in;
}

Lowered lower_entry(const std::vector<Token>& in_tokens) {
    Lowered result;

    std::string call_error;
    const std::vector<Token> tokens = resolve_calls(in_tokens, call_error);
    if (!call_error.empty()) {
        result.error = call_error;
        return result;
    }

    // 「全局符号直接做地址」的访存：token 级改写成「先拿地址、再访存」两条语句。
    const std::vector<Token> resolved = resolve_global_addrs(tokens);

    const EntryLoc loc = locate_entry(resolved);
    if (!loc.ok) {
        result.error = "找不到可用的 .entry { ... }（只支持带 kernel 的 PTX）";
        return result;
    }

    const std::vector<Param> params = collect_params(resolved, loc.entry, loc.paren_end);
    if (!check_params(params, resolved, loc.entry, result.error)) {
        return result;
    }

    std::map<std::string, RegInfo> regs;
    int next_reg = kFirstReg;
    int next_pred = 0;
    if (!decl_regs(resolved, loc, regs, next_reg, next_pred, result.error)) {
        return result;
    }

    // 第一遍：只收集每个虚拟寄存器的生命期区间（不产出指令）。
    RangeTable ranges;
    Emitter collector(regs, params);
    if (!collect_pass(resolved, loc, ranges, collector, result.error)) {
        return result;
    }
    if (!allocate_registers(ranges, collector.groups(), result.error)) {
        return result;
    }
    bind_cvta_aliases(ranges, collector.cfg().aliases);

    // 第二遍：按分配结果真正发射。
    Emitter emitter(regs, params);
    emitter.set_shared_offsets(collect_shared_offsets(resolved, loc.body, loc.body_end));
    emitter.set_global_slots(collect_global_slots(resolved));
    emitter.set_const_offsets(collect_const_offsets(resolved));
    emitter.set_local_size(collect_local_size(resolved));
    // 谓词按生命期分配（池 P0..P5）—— 谓词池只有 6 个，按「一个 %p<N> 占一个全程」
    // 装不下（LLVM 后端会声明 `%p<9>` / `%p<25>`）。复用死掉的号。
    if (!alloc_preds_into(ranges, emitter, result.error)) {
        return result;
    }
    emitter.use_ranges(&ranges);
    emit_prologue(emitter.insns, needs_global_desc(resolved, loc));
    if (!translate_body(resolved, loc.body + 1, loc.body_end - 1, emitter, result.error)) {
        return result;
    }
    if (!emitter.resolve_branches(result.error)) {
        return result;
    }

    fill_labels(emitter, result);
    result.insns = std::move(emitter.insns);
    result.ok = true;
    return result;
}

}  // namespace ctxas::codegen
