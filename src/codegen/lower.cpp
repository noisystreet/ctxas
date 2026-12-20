#include "ctxas/codegen/lower.hpp"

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
namespace {

using sass::CmpCode;
using sass::Insn;
using sass::MemWidth;
using sass::Op;

// 寄存器分配的结果。规则极简，够用即可：
//   * 64 位虚拟寄存器 → 一对 (R2,R3)、(R4,R5) …（地址必须连续，见 spike/e2e-simple 的 700 教训）
//   * 32 位虚拟寄存器 → R6 起的单个寄存器
//   * R0/R1 留给样板（R1 = stack pointer），UR4 = global descriptor
// 寄存器分配：**统一一个池**，从 R2 起按声明顺序发。R0/R1 留给样板
// （R1 = stack pointer），UR4 = global descriptor。
//
// 早期版本是「64 位从 R2 起、32 位从 R6 起」两套独立映射 —— 那会撞车：
// 声明 `%rd<4>` 就占 R2:R3 与 R4:R5，再来 `%rd<3>` 就占到 R6:R7，而 `%r<2>` 也从 R6 起。
constexpr int kFirstReg = 2;
// 谓词池只有 P0..P7 八个，但**编号 7 在编码里是 PT（"不写进位"）**——
// 所以真正能当「谓词」用的只有 P0..P6。**P6 留给 64 位加法的进位**（`IADD3 Rd, P6, …` +
// `IADD3.X …, P6, !PT`，见 spike/add64/），用户声明的谓词只能用 P0..P5。
constexpr int kCarryPred = 6;
constexpr int kMaxReg = 256;
constexpr int kGlobalDescUr = 4;

struct Param {
    std::string name;
    std::uint32_t offset = 0;
    int bytes = 0;
    // `.param .align N` 的 N（对齐要求）—— 2026-12-19 加：
    // struct 参数 `.param .align 16 .b8 name[16]` 后面那个参数的偏移要按 16 对齐
    // （实测 ptxas：`c[0x0][0x160]` 的 struct 之后是 `c[0x0][0x170]`，不是 0x16c）。
    int align = 1;
    // `.b8 NAME[SIZE]` 形态（struct 参数）。默认对齐只到 4 —— 实测 `.b8[3/5/8/12/16]`
    // 在 u32 之后都落在 0x164（不按 size 对齐）。
    bool is_array = false;
};

struct RegInfo {
    int bits = 32;
    int base = kFirstReg;  // 该声明里第 1 个实例的物理寄存器号
    // 谓词是**独立的寄存器类**（P0..P7），不参与通用寄存器的分配池，
    // 所以单独编号、单独占一个 map。
    bool is_pred = false;
    // 谓词专用：`%p<N>` 的 N → 物理谓词号（紧凑，按实际使用）。
    // 空 = 走老的线性映射 `base + (N-1)`（没有「按使用分配」时）。
    // 为什么需要：LLVM 后端批量声明 `%p<9>` / `%p<25>`，实际只用几个 ——
    // 按声明数分配会撞「谓词声明超过 6 个」的上限。
    std::map<int, int> pred_map;
};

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
constexpr std::size_t kNpos = static_cast<std::size_t>(-1);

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

struct EntryLoc {
    std::size_t entry = 0;      // `.entry` 的位置
    std::size_t paren_end = 0;  // 参数组 `)` 的位置
    std::size_t body = 0;       // `{` 的位置
    std::size_t body_end = 0;   // 配对 `}` 之后
    bool ok = false;
};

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
    if (type == ".b64" || type == ".u64" || type == ".s64") {
        return 64;
    }
    if (type == ".b32" || type == ".u32" || type == ".s32") {
        return 32;
    }
    // `.f32` 与 `.u32` 占同样的槽位：参数区里两者都是 4 字节，
    // 读写指令也走同一条（ld.param.f32 → MOV，st.global.f32 → STG.E）。
    if (type == ".f32") {
        return 32;
    }
    return 0;
}

// `%rd<2>` → (key="rd", count=2)；`%r1` → (key="r", count=1)。
// count 决定要占几个名额 —— 分配器靠它算「下一个声明的起点」。
struct RegDecl {
    std::string key;
    int count = 1;
};

bool parse_reg_decl(const std::string& name, RegDecl& out) {
    if (name.size() < 2 || name[0] != '%') {
        return false;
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

// ---------------------------------------------------------------- 语句翻译

// ---------------------------------------------------------------- 生命期与分配

// 一个虚拟寄存器实例的生命期：从首次定义到最后一次使用（直线代码，没有 CFG 概念）。
//
// `key` + `index` 唯一标识 PTX 里的一个虚拟寄存器（`%rd<2>` 声明的 `%rd1` 就是 (rd,1)）。
struct LiveRange {
    std::string key;
    int index = 0;
    int bits = 32;
    int start = -1;  // 首次出现（定义或使用）的语句号
    int end = -1;    // 最后一次使用的语句号
    int reg = -1;    // 分配结果（64 位记低位那个）
};

using RangeTable = std::map<std::string, LiveRange>;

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
        if (width % 2 == 0 && start % 2 != 0) {
            continue;  // 宽寄存器要对齐：64 位 → 偶起始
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
bool allocate_registers(RangeTable& ranges, std::string& error) {
    std::vector<LiveRange*> order;
    order.reserve(ranges.size());
    for (auto& entry : ranges) {
        order.push_back(&entry.second);
    }
    std::sort(order.begin(), order.end(), [](const LiveRange* a, const LiveRange* b) {
        return a->start != b->start ? a->start < b->start : a->key < b->key;
    });

    std::vector<bool> used(kMaxReg, false);
    std::vector<LiveRange*> active;
    for (LiveRange* range : order) {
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

// 收集遍记下的控制流事实（逐语句）。发射遍不消费它。
struct CfgFacts {
    std::vector<std::set<std::string>> uses;  // 语句 → 读的虚拟寄存器（range_key）
    std::vector<std::set<std::string>> defs;  // 语句 → 写的虚拟寄存器
    std::vector<std::string> branch_target;   // 语句 → 目标标签（空 = 不是分支）
    std::vector<bool> branch_cond;            // 该分支带谓词 → 还会顺序往下走
    std::vector<bool> returns;                // 语句 → 是 `ret`
    std::map<std::string, int> label_stmt;    // 标签 → 语句号
    // `cvta.to.global.u64 d, s` 里 d 就是 s（ptxas 把这条折掉了，不产指令）→ (d, s) 别名对。
    std::vector<std::pair<std::string, std::string>> aliases;

    // 逐语句追加一行（`next_stmt()` 调用），保证各向量等长、下标就是语句号。
    void grow() {
        uses.emplace_back();
        defs.emplace_back();
        branch_target.emplace_back();
        branch_cond.push_back(false);
        returns.push_back(false);
    }
};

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

class Emitter {
   public:
    Emitter(const std::map<std::string, RegInfo>& regs, const std::vector<Param>& params)
        : regs_(regs), params_(params) {
        cfg_.grow();  // 语句 0 先占一行（`next_stmt` 之后每条各一行）
    }

    // shared 符号偏移表（`collect_shared_offsets` 的产物）—— 由 `lower_entry` 注入。
    void set_shared_offsets(std::map<std::string, std::uint32_t> offsets) {
        shared_offsets_ = std::move(offsets);
    }
    // 谓词分配结果（`allocate_preds` 的产物）—— 由 `lower_entry` 注入。
    void set_pred_alloc(std::map<int, int> alloc) { pred_alloc_ = std::move(alloc); }
    // local 段大小（`collect_local_size` 的产物，已对齐 8）—— 由 `lower_entry` 注入。
    void set_local_size(std::uint32_t size) { local_size_ = size; }

    // 收集模式：不产出 Insn，只把每个虚拟寄存器的 def/use 位置记进 `ranges`。
    // 分配完成后再用 `set_ranges` 让它按分配结果发射。
    void collect_into(RangeTable* ranges) {
        ranges_ = ranges;
        dry_run_ = true;
    }
    void use_ranges(const RangeTable* ranges) {
        assigned_ = ranges;
        dry_run_ = false;
    }
    void next_stmt() {
        ++stmt_pos_;
        cfg_.grow();
    }

    // 收集遍攒下的控制流事实 + 语句总数（发射遍调用也无害）。
    const CfgFacts& cfg() const { return cfg_; }
    int stmt_count() const { return stmt_pos_; }

    void emit_exit() {
        Insn insn;
        insn.op = Op::Exit;
        insns.push_back(insn);
    }

    // 记下标签落在第几条指令上。偏移要等全部指令发完才能算，
    // 因为一条 PTX 可能展开成多条 SASS。
    void note_label(const std::string& name) {
        labels_[name] = insns.size();
        cfg_.label_stmt[name] = stmt_pos_;  // CFG 用**语句号**，与指令号无关
    }

    bool resolve_branches(std::string& why) {
        for (const auto& [idx, target] : pending_) {
            const auto it = labels_.find(target);
            if (it == labels_.end()) {
                why = "未知标签：" + target;
                return false;
            }
            const auto delta = static_cast<long long>(it->second) - static_cast<long long>(idx);
            insns[idx].imm = static_cast<std::uint32_t>(delta * 16 - 16);
        }
        return true;
    }

    // 返回 false 表示这条语句不支持，`why` 给出原因。
    bool emit_stmt(const std::vector<Token>& tokens, std::size_t begin, std::size_t end,
                   std::string& why);

    std::vector<Insn> insns;

   private:
    bool emit_ld_param(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    // 向量加载：`ld.param.v4.f32 {%f1,%f2,%f3,%f4}, [name]` → 4 条 MOV。
    bool emit_ld_param_vec(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                           std::string& why);
    bool emit_mov_imm(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                      std::string& why);
    bool emit_mov(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                  std::string& why);
    bool emit_mov_shared(const std::vector<Token>& t, std::size_t begin, std::uint32_t offset,
                         std::string& why);
    // `mov.u64` 的符号源（%SPL / shared 符号）分派。
    bool emit_mov_u64_sym(const std::vector<Token>& t, std::size_t begin, std::size_t end, bool& ok,
                          std::string& why);
    bool emit_ntid(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                   std::string& why);
    bool emit_st_global(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why);
    bool emit_st_shared(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why);
    // local（`st.local` / `ld.local`）—— 2026-12-19。
    bool emit_st_local(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    bool emit_ld_local(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                       std::size_t end, std::string& why);
    // `mov.u64 %SPL, __local_depot0` → 栈帧分配 `IADD3 R1, R1, -<size>, RZ`。
    bool emit_spl_frame(const std::vector<Token>& t, std::string& why);
    // `st.*` / `bar.*` 的分派（global / shared / barrier）—— 抽出来压 `emit_stmt` 的 CCN。
    bool emit_store(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                    std::size_t end, std::string& why);
    // `emit_stmt` 的「其他」分派（算术 / 分支）—— 同上。
    bool emit_other(const std::string& head, const std::vector<Token>& t, std::size_t b,
                    std::size_t end, std::uint8_t pred, bool pred_not, std::string& why);
    bool emit_ld_shared(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                        std::size_t end, std::string& why);
    bool emit_bar_sync(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    bool emit_arith(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                    std::string& why);
    bool emit_mul_wide(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    bool emit_mad(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                  std::string& why);
    // `shr.s32/u32` → `SHF.R.*.HI`（2026-12-20）。
    bool emit_shr(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                  std::string& why);
    // `max/min.s32/u32` → `IMNMX[.U32]`（2026-12-20）。
    bool emit_imnmx(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                    std::string& why);
    // `mul.wide.*` / `mad.*` 的专属路径（true = 已处理）。
    bool emit_arith_special(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            bool& ok, std::string& why);
    bool emit_arith_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    // 取 dst 与第一源两个寄存器（任一取不到就 false）。抽出来是为了压 emit_arith 的 CCN。
    bool arith_regs(const std::vector<Token>& t, std::size_t begin, Insn& insn, std::string& why);
    bool emit_bra(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                  std::uint8_t pred, bool pred_not, std::string& why);
    bool emit_setp(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                   std::string& why);
    // `cvt.rn.f32.s32/u32` → I2F（整数 → f32，2026-12-19）。
    bool emit_cvt(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                  std::size_t end, std::string& why);
    // `mov.pred %pX, 0|-1|%pY` → ISETP（SASS 没有谓词搬移，2026-12-20）。
    bool emit_mov_pred(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    bool emit_load(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                   std::size_t end, std::string& why);
    bool emit_ld_global(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                        std::size_t end, std::string& why);
    bool emit_cvta_global(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                          std::string& why);
    // 谓词号：`%p<N>` → 物理谓词号。`is_def` = 这一处是定义（`setp` 的 dst）。
    // 收集遍会把谓词的生命期记进 ranges_（key = "p#<N>"），分配后查结果。
    int pred_of(const std::string& tok, std::string& why, bool is_def = false) const;
    // 收集遍：记谓词的生命期（key = "p#<N>"）+ cfg 的 use/def 事实。
    void record_pred_live(int index, bool is_def) const;
    // 剥掉 `@%p1` / `@!%p2` 前缀（没有就原样返回）。抽出来是为了压 emit_stmt 的 CCN。
    bool strip_pred_prefix(const std::vector<Token>& t, std::size_t& b, std::size_t end,
                           std::uint8_t& pred, bool& pred_not, std::string& why) const;

    std::map<std::string, std::size_t> labels_;
    std::vector<std::pair<std::size_t, std::string>> pending_;
    // `is_def` = 这条语句**写**这个寄存器。活跃性分析必须分清 def 与 use：
    // 不分的话活跃集会一路回溯到函数开头，所有区间都变成 [0, n-1]，寄存器复用就没了。
    int reg_of(const std::string& tok, std::string& why, bool is_def = false);
    void record_live_range(const std::string& rk, const std::string& key, int index, int bits);

    const std::map<std::string, RegInfo>& regs_;
    const std::vector<Param>& params_;
    // shared 变量名 → 段内偏移（spike/shared-symbol/：按声明顺序累加大小）。
    // 空表 = 没有 `.shared` 声明（或还没扫）—— 此时 `mov.u64 %rd, <符号>` 明确报错。
    std::map<std::string, std::uint32_t> shared_offsets_;
    // 谓词分配结果：`%p<N>` 的 N → 物理谓词号（0..5）。空 = 还没分配（走老路径）。
    std::map<int, int> pred_alloc_;
    // local 段总大小（已对齐 8）—— `mov.u64 %SPL, <local 符号>` 发栈帧分配时用。
    std::uint32_t local_size_ = 0;
    RangeTable* ranges_ = nullptr;          // 非空时记录生命期（收集模式）
    const RangeTable* assigned_ = nullptr;  // 非空时按分配结果取值
    mutable CfgFacts cfg_;  // 逐语句的控制流事实（mutable：pred_of 是 const 也要记 use/def）
    bool dry_run_ = false;
    int stmt_pos_ = 0;
};

// 把一个「使用/定义点」并进生命期区间：start 取最早，end 取最晚。
void Emitter::record_live_range(const std::string& rk, const std::string& key, int index,
                                int bits) {
    LiveRange& range = (*ranges_)[rk];
    range.key = key;
    range.index = index;
    range.bits = bits;
    if (range.start < 0 || stmt_pos_ < range.start) {
        range.start = stmt_pos_;
    }
    if (stmt_pos_ > range.end) {
        range.end = stmt_pos_;
    }
}

// 没走分配时的兜底：按声明起点算（保证不会编出越界号）。
int fallback_reg(const RegInfo& info, int index) {
    return info.base + (info.bits == 64 ? (index - 1) * 2 : (index - 1));
}

int Emitter::reg_of(const std::string& tok, std::string& why, bool is_def) {
    // `%SPL` 是 stack pointer 的**别名**（不是虚拟寄存器）—— 对应 **R1**
    // （prologue 已发 `IMAD.MOV.U32 R1, RZ, RZ, c[0x0][0x28]`，即 stack pointer）。
    // 实测 ptxas：`mov.u64 %SPL, __local_depot0` + `add.u64 %rd, %SPL, N` →
    // 地址算出来是 R1 + 偏移（`IADD3 R1, R1, -0x28` 是栈帧分配）。
    if (tok == "%SPL") {
        return 1;  // R1 = stack pointer（prologue 里已设）
    }
    std::string key;
    int index = 0;
    if (!split_vreg(tok, key, index) || index < 1) {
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

// 解析访存地址 token：`%rd1` 或 `%rd1+4`（PTX 的 `[%rd1+4]` 形态）。
// 返回 false = 不是这两种形态（不猜）。
// 为什么需要：hacc 产物里有 `st.global.u32 [%rd1+4], %r9` 这种带偏移的地址
// （`%rd1+4` 被 tokenize 成一个 token —— `+` 不是结构字符）。
// 也用于 `ld.param.u32 %r, [dim3_kernel_param_0+8]`（struct 字段）。
bool parse_addr_tok(const std::string& tok, std::string& reg_tok, std::uint32_t& offset) {
    offset = 0;
    const std::size_t plus = tok.find('+');
    if (plus == std::string::npos) {
        reg_tok = tok;
        return true;
    }
    reg_tok = tok.substr(0, plus);
    const std::string off = tok.substr(plus + 1);
    if (off.empty()) {
        return false;
    }
    offset = static_cast<std::uint32_t>(std::strtoul(off.c_str(), nullptr, 0));
    return true;
}

// 向量加载的 lane 数（`ld.param.v4.f32` → 4、`v2.u32` → 2）。0 = 不认识。
int vec_lanes(const std::string& type) {
    if (type == "ld.param.v4.f32") {
        return 4;
    }
    if (type == "ld.param.v2.u32") {
        return 2;
    }
    return 0;
}

// 从 `{` 到 `}` 之间收集寄存器名（跳过 `,` / `{`）。返回 false = 没找到 `}`。
bool collect_vec_regs(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                      std::vector<std::string>& dsts, std::size_t& close) {
    close = 0;
    for (std::size_t i = begin; i < end; ++i) {
        if (t[i].text == "}") {
            close = i;
            break;
        }
    }
    if (close == 0) {
        return false;
    }
    for (std::size_t i = begin + 1; i < close; ++i) {
        if (t[i].text != "," && t[i].text != "{") {
            dsts.push_back(t[i].text);
        }
    }
    return true;
}

// 向量加载：`ld.param.v4.f32 {%f1,%f2,%f3,%f4}, [name]` → 4 条 MOV（ptxas 实测：
// 展开成 `MOV Rd, c[0x0][off+k*4]`，**不需要新指令**）。
// token 形态：`ld.param.v4.f32` `{` `%f1` `,` `%f2` `,` `%f3` `,` `%f4` `}` `,` `[` `name` `]`
// 返回 false = 形态不认识。
bool Emitter::emit_ld_param_vec(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                                std::string& why) {
    const std::string& type = t[begin].text;
    const int lanes = vec_lanes(type);
    if (lanes == 0) {
        why = "不支持的向量 ld.param：" + type;
        return false;
    }
    std::vector<std::string> dsts;
    std::size_t close = 0;
    if (!collect_vec_regs(t, begin, end, dsts, close)) {
        why = "ld.param 向量形态不认识：" + type;
        return false;
    }
    if (close + 3 >= end || t[close + 2].text != "[") {
        why = "ld.param 向量形态不认识：" + type;
        return false;
    }
    // `[` 后面是参数名（可能带 +off）
    std::string name;
    std::uint32_t field_off = 0;
    if (!parse_addr_tok(t[close + 3].text, name, field_off)) {
        why = "ld.param 向量的地址形态不认识：" + t[close + 3].text;
        return false;
    }
    const Param* p = find_param(params_, name);
    if (p == nullptr) {
        why = "未知参数：" + name;
        return false;
    }
    if (static_cast<int>(dsts.size()) != lanes) {
        why = "ld.param 向量的寄存器个数不对：" + type;
        return false;
    }
    const std::uint32_t base_off = p->offset + field_off;
    for (int k = 0; k < lanes; ++k) {
        const int reg = reg_of(dsts[static_cast<std::size_t>(k)], why, true);
        if (reg < 0) {
            return false;
        }
        Insn insn;
        insn.op = Op::MovConst;
        insn.dst = reg;
        insn.imm = base_off + static_cast<std::uint32_t>(k * 4);
        insn.imm_is_const = true;
        insns.push_back(insn);
    }
    return true;
}

// `ld.param.u64 %rd1, [k_param_0]` → 两条 MOV（低/高 32 位）。
// 参数名可以带偏移（struct 字段）：`[dim3_kernel_param_0+8]` ——
// 偏移进 `p->offset` 之上（`parse_addr_tok` 拆 `name+off`）。
bool Emitter::emit_ld_param(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    if (end < begin + 5) {
        why = "ld.param 形态不认识";
        return false;
    }
    const std::string& dst = t[begin + 1].text;
    // `[name]` 或 `[name+off]`（struct 字段）
    std::string name;
    std::uint32_t field_off = 0;
    if (!parse_addr_tok(t[begin + 4].text, name, field_off)) {
        why = "ld.param 的地址形态不认识：" + t[begin + 4].text;
        return false;
    }
    const Param* p = find_param(params_, name);
    if (p == nullptr) {
        why = "未知参数：" + name;
        return false;
    }
    const int reg = reg_of(dst, why, true);
    if (reg < 0) {
        return false;
    }
    const std::uint32_t base_off = p->offset + field_off;
    const std::string& type = t[begin].text;
    if (type == "ld.param.u64") {
        if (p->bytes != 8) {
            why = "参数 " + name + " 不是 64 位";
            return false;
        }
        // 64 位参数占两个连续的 32 位寄存器（`[R2.64]` 是 R2:R3）。
        for (int half = 0; half < 2; ++half) {
            Insn insn;
            insn.op = Op::MovConst;
            insn.dst = reg + half;
            insn.imm = base_off + static_cast<std::uint32_t>(half * 4);
            insn.imm_is_const = true;
            insns.push_back(insn);
        }
        return true;
    }
    // `ld.param.f32` 与 `.u32` 走同一条：实测 ptxas 就是发 MOV Rd, c[0x0][off]，
    // MOV 不区分浮点/整型。
    if (type == "ld.param.u32" || type == "ld.param.f32") {
        Insn insn;
        insn.op = Op::ImadMovConst;
        insn.dst = reg;
        insn.imm = base_off;
        insn.imm_is_const = true;
        insns.push_back(insn);
        return true;
    }
    why = "不支持的 ld 类型：" + type;
    return false;
}

// PTX 的特殊寄存器名 -> 编号。只列实测过的，不猜。
// 编号来源：spike/sass-s2r/ —— 改 S2R 的 w2 byte1 能让 nvdisasm 在
// SR_TID.X/.Y/.Z 与 SR_CTAID.X/.Y/.Z 之间切换。
bool special_reg_num(const std::string& name, std::uint8_t& out) {
    static const std::pair<const char*, std::uint8_t> kMap[] = {
        {"%tid.x", 0x21},   {"%tid.y", 0x22},   {"%tid.z", 0x23},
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

// `st.global.u32 [%rd1], %r1` → STG.E [Rn.64], Rm
// 地址可以是 `[%rd1]` 或 `[%rd1+4]`（偏移进 `insn.imm`，编码器存原值不 <<6）。
bool Emitter::emit_st_global(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                             std::string& why) {
    if (has_64bit_type(t[begin].text)) {
        why = "不支持的 64 位存储：" + t[begin].text + "（STG.E 只发 32 位宽，先不编）";
        return false;
    }
    if (end < begin + 6) {
        why = "st.global 形态不认识";
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 2].text, addr_tok, offset)) {
        why = "st.global 的地址形态不认识：" + t[begin + 2].text;
        return false;
    }
    const int addr_reg = reg_of(addr_tok, why);
    if (addr_reg < 0) {
        return false;
    }
    const int value_reg = reg_of(t[begin + 5].text, why);
    if (value_reg < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::StgE;
    insn.dst = value_reg;
    insn.addr_reg = addr_reg;
    insn.imm = offset;
    insn.width = t[begin].text == "st.global.u8" ? MemWidth::U8 : MemWidth::U32;
    insns.push_back(insn);
    return true;
}

// `st.shared.u32 [%rd5], %r1` → `STS [Rn.64], Rm`
// 字段布局与 STG 同构（spike/sass-shared/）：数据寄存器在 w1.low8、地址 w0.byte3、
// 偏移 w1.hi24（存原值）。w2 是 0x00004800（不是 STG 的 0x0c101904）。
// 地址可以是寄存器（`[%rd5]`）或 **shared 符号名**（`[__shared_A_$_0]`）——
// 后者直接给偏移（`addr_reg = RZ`，`imm = 偏移`）：ptxas 编成 `STS [0x8], R0`。
// 只认 u32 一档（hacc 产物里的实际形态）；别的宽度明确报错，不猜。
bool Emitter::emit_st_shared(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                             std::string& why) {
    if (t[begin].text != "st.shared.u32") {
        why = "不支持的 st.shared 类型：" + t[begin].text + "（只做了 u32）";
        return false;
    }
    if (end < begin + 6) {
        why = "st.shared 形态不认识";
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 2].text, addr_tok, offset)) {
        why = "st.shared 的地址形态不认识：" + t[begin + 2].text;
        return false;
    }
    // 地址是 shared 符号名 → 直接给偏移（addr_reg = RZ）。
    int addr_reg = sass::kRz;
    const auto sym = shared_offsets_.find(addr_tok);
    if (sym != shared_offsets_.end()) {
        offset += sym->second;
    } else {
        addr_reg = reg_of(addr_tok, why);
        if (addr_reg < 0) {
            return false;
        }
    }
    const int value_reg = reg_of(t[begin + 5].text, why);
    if (value_reg < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::StsE;
    insn.dst = value_reg;
    insn.addr_reg = addr_reg;
    insn.imm = offset;
    insn.width = MemWidth::U32;
    insns.push_back(insn);
    return true;
}

// `st.local.u32 [%rd2], %r2` → `STL [Rn], Rm`（2026-12-19）。
// 与 st.shared 同构（都是 mem 家族）：数据在 w1.low8、偏移在 w1.hi24、地址在 w0.byte3。
// 宽度只认 u32/f32/b32/s32（→ U32）与 u8（→ U8）；别的明确报错。
bool Emitter::emit_st_local(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    const std::string& head = t[begin].text;
    if (end < begin + 6) {
        why = "st.local 形态不认识";
        return false;
    }
    MemWidth width = MemWidth::U32;
    if (head == "st.local.u8") {
        width = MemWidth::U8;
    } else if (head != "st.local.u32" && head != "st.local.f32" && head != "st.local.b32" &&
               head != "st.local.s32") {
        why = "不支持的 st.local 类型：" + head;
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 2].text, addr_tok, offset)) {
        why = "st.local 的地址形态不认识：" + t[begin + 2].text;
        return false;
    }
    const int addr_reg = reg_of(addr_tok, why);
    if (addr_reg < 0) {
        return false;
    }
    const int value_reg = reg_of(t[begin + 5].text, why);
    if (value_reg < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::StlE;
    insn.dst = value_reg;
    insn.addr_reg = addr_reg;
    insn.imm = offset;
    insn.width = width;
    insns.push_back(insn);
    return true;
}

// `ld.local.u32 %r3, [%rd2]` → `LDL Rd, [Rn]`（目的在 w0.byte2，与 LDG/LDS 同构）。
bool Emitter::emit_ld_local(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                            std::size_t end, std::string& why) {
    if (end < begin + 6) {
        why = "ld.local 形态不认识";
        return false;
    }
    MemWidth width = MemWidth::U32;
    if (head == "ld.local.u8") {
        width = MemWidth::U8;
    } else if (head != "ld.local.u32" && head != "ld.local.f32" && head != "ld.local.b32" &&
               head != "ld.local.s32") {
        why = "不支持的 ld.local 类型：" + head;
        return false;
    }
    const int dst_reg = reg_of(t[begin + 1].text, why, true);
    if (dst_reg < 0) {
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 4].text, addr_tok, offset)) {
        why = "ld.local 的地址形态不认识：" + t[begin + 4].text;
        return false;
    }
    const int addr_reg = reg_of(addr_tok, why);
    if (addr_reg < 0) {
        return false;
    }
    Insn insn;
    insn.op = Op::LdlE;
    insn.dst = dst_reg;
    insn.addr_reg = addr_reg;
    insn.imm = offset;
    insn.width = width;
    insns.push_back(insn);
    return true;
}

// `st.*` / `bar.*` 的分派：global（STG.E）/ shared（STS）/ local（STL）/ barrier（BAR.SYNC）。
// 抽出来压 emit_stmt 的 CCN。
bool Emitter::emit_store(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                         std::size_t end, std::string& why) {
    if (head.rfind("st.global", 0) == 0) {
        return emit_st_global(t, begin, end, why);
    }
    if (head.rfind("st.shared", 0) == 0) {
        return emit_st_shared(t, begin, end, why);
    }
    if (head.rfind("st.local", 0) == 0) {
        return emit_st_local(t, begin, end, why);
    }
    if (head.rfind("bar.", 0) == 0) {
        return emit_bar_sync(t, begin, end, why);
    }
    why = "不支持的存储：" + head;
    return false;
}

// `ld.shared.u32 %r4, [%rd8]` → `LDS Rd, [Rn.64]`
// 与 LDG 同构：目的寄存器在 w0.byte2（不是 w1.low8）、偏移 w1.hi24。
// 只认 u32 一档；别的宽度明确报错。
bool Emitter::emit_ld_shared(const std::string& head, const std::vector<Token>& t,
                             std::size_t begin, std::size_t end, std::string& why) {
    if (head != "ld.shared.u32") {
        why = "不支持的 ld.shared 类型：" + head + "（只做了 u32）";
        return false;
    }
    if (end < begin + 6) {
        why = "ld.shared 形态不认识";
        return false;
    }
    const int dst_reg = reg_of(t[begin + 1].text, why, true);
    if (dst_reg < 0) {
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 4].text, addr_tok, offset)) {
        why = "ld.shared 的地址形态不认识：" + t[begin + 4].text;
        return false;
    }
    // 地址是 shared 符号名 → 直接给偏移（addr_reg = RZ）。
    int addr_reg = sass::kRz;
    const auto sym = shared_offsets_.find(addr_tok);
    if (sym != shared_offsets_.end()) {
        offset += sym->second;
    } else {
        addr_reg = reg_of(addr_tok, why);
        if (addr_reg < 0) {
            return false;
        }
    }
    Insn insn;
    insn.op = Op::LdsE;
    insn.dst = dst_reg;
    insn.addr_reg = addr_reg;
    insn.imm = offset;
    insn.width = MemWidth::U32;
    insns.push_back(insn);
    return true;
}

// `bar.sync 0;` → `BAR.SYNC.DEFER_BLOCKING 0x0`
// 编码依据 spike/sass-bar/：opcode 0x7b1d、barrier 编号在 w1 bit22、w2 = 0x00010000。
// 只认 `bar.sync N`（单操作数）；`bar.sync N, M` / `bar.red` 等变体明确报错。
bool Emitter::emit_bar_sync(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    if (t[begin].text != "bar.sync") {
        why = "不支持的 bar 形态：" + t[begin].text + "（只做了 bar.sync N）";
        return false;
    }
    // token 形态：`bar.sync` `0` `;` → begin+1 是编号
    if (end < begin + 2) {
        why = "bar.sync 形态不认识";
        return false;
    }
    std::uint32_t barrier = 0;
    if (!parse_u32(t[begin + 1].text, barrier)) {
        why = "bar.sync 的编号不是数字：" + t[begin + 1].text;
        return false;
    }
    Insn insn;
    insn.op = Op::BarSync;
    insn.imm = barrier;
    insns.push_back(insn);
    return true;
}

// PTX 算术助记符 → (SASS op, LUT)。`sub` 不换 opcode，靠 negate 位。
// 算术助记符判定。抽出来是为了让 `emit_stmt` 的分派链不至于把 CCN 顶穿。
bool is_arith(const std::string& head) {
    static const char* kPrefixes[] = {"add.", "sub.", "and.", "or.",  "xor.", "shl.",
                                      "shr.", "mul.", "mad.", "max.", "min."};
    for (const char* prefix : kPrefixes) {
        if (head.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    return false;
}

bool is_load_or_mov(const std::string& head) {
    // `mov.b32` 与 `mov.u32` 语义等价（ptxas 两者产出同一串 SASS，见 emit_load 的注释）。
    // `mov.u64` 只认 shared 符号（`emit_mov_shared`）；别的形态会落到 emit_mov_imm 报错。
    return head.rfind("ld.", 0) == 0 || head == "mov.u32" || head == "mov.b32" ||
           head == "mov.u64" || head.rfind("cvta.", 0) == 0;
}

bool arith_op(const std::string& head, Insn& insn) {
    // 浮点必须先判：`add.f32` 也以 `add.` 开头，落到下面会被当成整数 IADD3。
    // 这里只设 op，立即数/常量那一档由调用方按 imm_is_const 改成 Imm 变体。
    if (head.find(".f32") != std::string::npos) {
        if (head.rfind("add.", 0) == 0) {
            insn.op = Op::FaddConst;
            return true;
        }
        if (head.rfind("mul.", 0) == 0) {
            insn.op = Op::FmulConst;
            return true;
        }
        return false;  // sub/mul 以外的 f32 运算暂不支持，交给调用方报错
    }
    if (head.rfind("add.", 0) == 0) {
        insn.op = Op::Iadd3;
        return true;
    }
    if (head.rfind("sub.", 0) == 0) {
        insn.op = Op::Iadd3;
        insn.negate = true;
        return true;
    }
    if (head.rfind("and.", 0) == 0) {
        insn.op = Op::Lop3;
        insn.lut = 0xc0;
        return true;
    }
    if (head.rfind("or.", 0) == 0) {
        insn.op = Op::Lop3;
        insn.lut = 0xfc;
        return true;
    }
    if (head.rfind("xor.", 0) == 0) {
        insn.op = Op::Lop3;
        insn.lut = 0x3c;
        return true;
    }
    if (head.rfind("shl.", 0) == 0) {
        insn.op = Op::ShfL;
        return true;
    }
    return false;
}

// `add.u32 %r3, %r1, %r2;` → IADD3 R3, R1, R2, RZ
//
// 浮点的具体形态要等第二源解析完才知道：寄存器 → Reg 变体，普通数字 → Imm 变体，
// 常量 bank → 保持 arith_op 定的 Const 变体。抽出来是为了压 emit_arith 的 CCN。
bool refine_fp_op(Insn& insn, std::string& why) {
    const bool mul = is_fmul(insn.op);
    if (insn.src2_reg >= 0) {
        insn.op = mul ? Op::FmulReg : Op::FaddReg;
        return true;
    }
    if (!insn.imm_is_const) {
        if (mul) {
            why = "FMUL 的立即数源尚未实测，暂不支持";
            return false;
        }
        insn.op = Op::FaddImm;
    }
    return true;
}

// tokenize 把 `,` 切成独立 token，所以三个操作数在 begin+1 / +3 / +5。
bool Emitter::arith_regs(const std::vector<Token>& t, std::size_t begin, Insn& insn,
                         std::string& why) {
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.src_tail = reg_of(t[begin + 3].text, why);
    return insn.src_tail >= 0;
}

// `mul.wide.*` / `mad.*` 的专属路径（不是普通 32 位算术）。
// 抽出来压 `emit_arith` 的 CCN（加 mad 后它到了 11）。
// 返回 true = 已处理（`ok` 是结果）。
bool Emitter::emit_arith_special(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                                 bool& ok, std::string& why) {
    if (t[begin].text.rfind("mul.wide.", 0) == 0) {
        ok = emit_mul_wide(t, begin, end, why);
        return true;
    }
    if (t[begin].text.rfind("mad.", 0) == 0) {
        ok = emit_mad(t, begin, end, why);
        return true;
    }
    if (t[begin].text.rfind("shr.", 0) == 0) {
        ok = emit_shr(t, begin, end, why);
        return true;
    }
    if (t[begin].text.rfind("max.", 0) == 0 || t[begin].text.rfind("min.", 0) == 0) {
        ok = emit_imnmx(t, begin, end, why);
        return true;
    }
    return false;
}

bool Emitter::emit_arith(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                         std::string& why) {
    bool special_ok = false;
    if (emit_arith_special(t, begin, end, special_ok, why)) {
        return special_ok;
    }
    if (has_64bit_type(t[begin].text)) {
        return emit_arith_64(t, begin, end, why);
    }
    if (end < begin + 6) {
        why = "算术语句形态不认识";
        return false;
    }
    Insn insn;
    if (!arith_op(t[begin].text, insn)) {
        why = "不支持的算术：" + t[begin].text;
        return false;
    }
    if (!arith_regs(t, begin, insn, why)) {
        return false;
    }

    // 第二源：寄存器或立即数。先试寄存器，失败再看是不是数字。
    std::string ignored;
    const int src2 = reg_of(t[begin + 5].text, ignored);
    if (src2 >= 0) {
        insn.src2_reg = src2;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    // 浮点的三种形态在 arith_op 里只能定到「FADD/FMUL 大类」，具体到哪个 Op
    // 要等第二源解析完才知道（见 refine_fp_op）。
    if (is_fp_arith(insn.op) && !refine_fp_op(insn, why)) {
        return false;
    }
    insns.push_back(insn);
    return true;
}

// 64 位算术：目前只做 `add.s64` / `add.u64` —— 一条拆成两条（进位写进保留谓词 P7）：
//   IADD3   Rd,      P7, Ra,   Rb,   RZ         低半（进位输出）
//   IADD3.X Rd + 1,      Ra+1, Rb+1, RZ, P7, !PT  高半（进位输入）
// 形态与位域见 spike/add64/。其余 64 位算术（sub/and/shl/setp/st…）仍**明确报错**
// ——只发一条 32 位指令会把高半丢掉（静默错值）。
bool Emitter::emit_arith_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    const std::string& head = t[begin].text;
    if (head != "add.s64" && head != "add.u64") {
        why = "不支持的 64 位算术：" + head + "（只做了 add.s64 / add.u64）";
        return false;
    }
    if (end < begin + 6) {
        why = "64 位加形态不认识";
        return false;
    }
    Insn lo;
    lo.op = Op::Iadd3;
    lo.dst = reg_of(t[begin + 1].text, why, true);
    if (lo.dst < 0) {
        return false;
    }
    lo.src_tail = reg_of(t[begin + 3].text, why);
    if (lo.src_tail < 0) {
        return false;
    }
    lo.carry_out = static_cast<std::uint8_t>(kCarryPred);
    std::string ignored;
    const int src2 = reg_of(t[begin + 5].text, ignored);
    if (src2 >= 0) {
        lo.src2_reg = src2;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "64 位加的第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        lo.imm = imm;
        lo.imm_is_const = false;
    }
    // 高半：同一对寄存器的 +1，进位从 P7 进；第二源若是寄存器也 +1，立即数则是 0。
    Insn hi;
    hi.op = Op::Iadd3;
    hi.dst = lo.dst + 1;
    hi.src_tail = lo.src_tail + 1;
    hi.carry_in = kCarryPred;
    if (lo.src2_reg >= 0) {
        hi.src2_reg = lo.src2_reg + 1;
    } else {
        hi.imm = 0;
        hi.imm_is_const = false;
    }
    insns.push_back(lo);
    insns.push_back(hi);
    return true;
}

// `mul.wide.s32 %rd2, %r1, 4;` → `IMAD.WIDE R2, R4, 0x4, RZ`
// —— 64 位目的（成对寄存器）+ 两个 32 位源。u32 档只差 word2 的 bit 9。
// 第三源恒 RZ：ptxas 会把 `mul.wide` 与后面的 `add.s64` 融成 `IMAD.WIDE …, acc`，
// 我们**不做融合**（两步各自编，语义一样）。
bool Emitter::emit_mul_wide(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why) {
    const std::string& head = t[begin].text;
    if (head != "mul.wide.s32" && head != "mul.wide.u32") {
        why = "不支持的 mul.wide 形态：" + head;
        return false;
    }
    if (end < begin + 6) {
        why = "mul.wide 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::ImadWide;
    insn.wide_unsigned = head == "mul.wide.u32";
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.src_tail = reg_of(t[begin + 3].text, why);
    if (insn.src_tail < 0) {
        return false;
    }
    std::string ignored;
    const int src2 = reg_of(t[begin + 5].text, ignored);
    if (src2 >= 0) {
        insn.src2_reg = src2;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "mul.wide 的第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insns.push_back(insn);
    return true;
}

// `mad.lo.s32 d, a, b, c` → `IMAD Rd, Ra, Rb, Rc`（2026-12-19 实测）：
//   Rd = w0.byte2、Ra = w0.byte3、Rb = w1、Rc = w2 的低字节。
//   Rb 是寄存器 → opcode 0x7224（与 IMAD.MOV.U32 同一档）；Rb 是立即数 → 0x7824
//   （**不能**用 0x7424：那个 opcode 不接受非 RZ 的 Ra/Rc）。
// ⚠️ c 必须是寄存器 —— hacc 里有一条 `mad.lo.s32 %r16, %r15, -1431655765, 715827882`
//    （c 也是立即数），那种形态明确报错、不猜。
bool Emitter::emit_mad(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why) {
    if (t[begin].text != "mad.lo.s32") {
        why = "不支持的 mad 形态：" + t[begin].text;
        return false;
    }
    if (end < begin + 8) {
        why = "mad 形态不认识";
        return false;
    }
    const int dst = reg_of(t[begin + 1].text, why, true);
    if (dst < 0) {
        return false;
    }
    const int ra = reg_of(t[begin + 3].text, why);
    if (ra < 0) {
        return false;
    }
    const int rc = reg_of(t[begin + 7].text, why);
    if (rc < 0) {
        return false;  // c 不是寄存器（hacc 那条 `mad.lo.s32 %r, %r, imm, imm`）→ 报错
    }
    Insn insn;
    insn.dst = dst;
    insn.src_tail = ra;
    insn.rc_reg = rc;
    insn.imad_signed = true;  // `mad.lo.s32` → w2 的 0x200 位（nvdisasm 显示 "IMAD"）
    std::string ignored;
    const int rb = reg_of(t[begin + 5].text, ignored);
    if (rb >= 0) {
        insn.op = Op::ImadMovReg;
        insn.src2_reg = rb;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "mad 的第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.op = Op::ImadImm;
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insns.push_back(insn);
    return true;
}

// `shr.s32/shr.u32 %r5, %r4, 2;`（位移量也可以是寄存器）→
//   `SHF.R.S32.HI Rd, RZ, 0x2, Rc` / `SHF.R.U32.HI …`（2026-12-20，spike/shr/）。
// 字段与 SHF.L **不同**：dst = w0.byte2、byte3 恒 RZ（`.HI`）、**被移位的源在 w2 低字节**
// （→ rc_reg）、位移量在 w1（立即数或寄存器，opcode 的 bit11/bit9 按源类型清）。
// ⚠️ 64 位（`shr.u64`）明确报错 —— 只发 32 位会把高半丢掉（静默错值）。
bool Emitter::emit_shr(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why) {
    const std::string& head = t[begin].text;
    if (head != "shr.s32" && head != "shr.u32") {
        why = "不支持的 shr 形态：" + head;
        return false;
    }
    if (end < begin + 6) {
        why = "shr 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::ShfRImm;  // 位移量是立即数 / 寄存器 → 两个实测 opcode
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.rc_reg = reg_of(t[begin + 3].text, why);  // 被移位的源（w2 低字节）
    if (insn.rc_reg < 0) {
        return false;
    }
    insn.src_tail = sass::kRz;  // w0.byte3 恒 RZ（`.HI` 形态）
    std::string ignored;
    const int shift_reg = reg_of(t[begin + 5].text, ignored);
    if (shift_reg >= 0) {
        insn.op = Op::ShfRReg;
        insn.src2_reg = shift_reg;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "shr 的位移量既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insn.src_unsigned = head == "shr.u32";
    insns.push_back(insn);
    return true;
}

// `max.s32 %r4, %r3, 0;` / `min.u32 %r5, %r4, %r3;` → `IMNMX[.U32] Rd, Ra, Rb, !PT|PT`
// （2026-12-20，spike/imnmx/）。字段与 IADD3 **同一套**：dst = w0.byte2、Ra = w0.byte3、
// Rb = w1（立即数 / 寄存器，opcode 的 bit9 / bit11 按源类型清）；
// w2 = 0x03800000 | (max ? 0x04000000 : 0) | (有符号 ? 0x200 : 0)。
// 只认 s32 / u32 四种（hacc 就产这四种）；`max.f32` 等明确报错。
bool Emitter::emit_imnmx(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                         std::string& why) {
    const std::string& head = t[begin].text;
    if (head != "max.s32" && head != "max.u32" && head != "min.s32" && head != "min.u32") {
        why = "不支持的 max/min 形态：" + head;
        return false;
    }
    if (end < begin + 6) {
        why = "max/min 语句形态不认识";
        return false;
    }
    Insn insn;
    insn.op = Op::Imnmx;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    insn.src_tail = reg_of(t[begin + 3].text, why);
    if (insn.src_tail < 0) {
        return false;
    }
    insn.imnmx_max = head.rfind("max.", 0) == 0;
    insn.src_unsigned = head.find(".u32") != std::string::npos;
    std::string ignored;
    const int rb = reg_of(t[begin + 5].text, ignored);
    if (rb >= 0) {
        insn.src2_reg = rb;
    } else {
        std::uint32_t imm = 0;
        if (!parse_u32(t[begin + 5].text, imm)) {
            why = "max/min 的第二源既不是寄存器也不是立即数：" + t[begin + 5].text;
            return false;
        }
        insn.imm = imm;
        insn.imm_is_const = false;
    }
    insns.push_back(insn);
    return true;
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

// 收集遍：把谓词的生命期记进 ranges_（key = "p#<N>"）+ cfg 的 use/def 事实。
// 抽出来压 pred_of 的 CCN。
void Emitter::record_pred_live(int index, bool is_def) const {
    const std::string rk = "p#" + std::to_string(index);
    LiveRange& range = (*ranges_)[rk];
    range.key = "p";
    range.index = index;
    range.bits = 1;
    if (range.start < 0 || stmt_pos_ < range.start) {
        range.start = stmt_pos_;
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
    if (ranges_ != nullptr) {
        record_pred_live(index, is_def);
    }
    // 分配后：查谓词分配结果（`pred_alloc_`，由 allocate_preds 填）。
    if (!pred_alloc_.empty()) {
        const auto m = pred_alloc_.find(index);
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
    return head == "mov.u32" || head == "mov.b32" || head == "mov.u64" || head == "mov.f32";
}

bool Emitter::emit_load(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                        std::size_t end, std::string& why) {
    if (head.rfind("cvta.", 0) == 0) {
        // 只认 `to.global`（hacc 的 172 次里 171 次是它）；别的形态明确报错，不猜。
        if (head != "cvta.to.global.u64") {
            why = "不支持的 cvta 形态：" + head;
            return false;
        }
        return emit_cvta_global(t, begin, end, why);
    }
    if (is_mov_head(head)) {
        return emit_mov(t, begin, end, why);
    }
    if (head.rfind("ld.global.", 0) == 0) {
        return emit_ld_global(head, t, begin, end, why);
    }
    if (head.rfind("ld.shared.", 0) == 0) {
        return emit_ld_shared(head, t, begin, end, why);
    }
    if (head.rfind("ld.local.", 0) == 0) {
        return emit_ld_local(head, t, begin, end, why);
    }
    // 向量 ld.param（`ld.param.v4.f32 {%f1,...}, [name]`）—— 展开成 N 条 MOV。
    if (head.rfind("ld.param.v", 0) == 0) {
        return emit_ld_param_vec(t, begin, end, why);
    }
    return emit_ld_param(t, begin, end, why);
}

// `ld.global.u32 %r1, [%rd2]` → `LDG.E R1, [R2.64]`（f32 同形，位模式而已）。
// u32/f32 两档 —— 这是 hacc 产物里的实际形态（56 + 33 次）。
// 地址可以是 `[%rd2]` 或 `[%rd2+4]`（偏移进 `insn.imm`）。
// 编码依据：`tests/golden/sass/ldg_e_u32_off0.txt`（ptxas 实测）。
bool Emitter::emit_ld_global(const std::string& head, const std::vector<Token>& t,
                             std::size_t begin, std::size_t end, std::string& why) {
    if (head != "ld.global.u32" && head != "ld.global.f32") {
        why = "不支持的 ld.global 类型：" + head;
        return false;
    }
    // token 形态：name, dst, ',', '[', addr, ']'
    if (end - begin != 6 || t[begin + 3].text != "[" || t[begin + 5].text != "]") {
        why = "ld.global 形态不认识：" + head;
        return false;
    }
    Insn insn;
    insn.op = Op::LdgE;
    insn.dst = reg_of(t[begin + 1].text, why, true);
    if (insn.dst < 0) {
        return false;
    }
    std::string addr_tok;
    std::uint32_t offset = 0;
    if (!parse_addr_tok(t[begin + 4].text, addr_tok, offset)) {
        why = "ld.global 的地址形态不认识：" + t[begin + 4].text;
        return false;
    }
    insn.addr_reg = reg_of(addr_tok, why);
    if (insn.addr_reg < 0) {
        return false;
    }
    insn.imm = offset;
    insns.push_back(insn);
    return true;
}

// `cvta.to.global.u64 %rd2, %rd1;` → **不产指令**（ptxas 也折掉：参数本来就是 global 地址）。
// 只把 (d, s) 记成别名，由分配器让它们用同一个物理寄存器。
bool Emitter::emit_cvta_global(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                               std::string& why) {
    if (end - begin != 4) {
        why = "cvta.to.global 形态不认识";
        return false;
    }
    if (reg_of(t[begin + 1].text, why, true) < 0 || reg_of(t[begin + 3].text, why) < 0) {
        return false;
    }
    const std::string dst = rk_of(t[begin + 1].text);
    const std::string src = rk_of(t[begin + 3].text);
    if (dst.empty() || src.empty()) {
        why = "cvta.to.global 的操作数不是虚拟寄存器";
        return false;
    }
    cfg_.aliases.emplace_back(dst, src);
    return true;
}

// `setp.<rel>.u32 %p1, %r1, %r2;` → ISETP.<rel>.U32.AND P1, PT, R1, R2, PT
// 第二源可以是立即数（此时换成 IsetpImm 的 opcode）。
bool Emitter::emit_setp(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why) {
    if (has_64bit_type(t[begin].text)) {
        why = "不支持的 64 位比较：" + t[begin].text + "（ISETP 只比 32 位，先不编）";
        return false;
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

// `cvt.rn.f32.s32 %f1, %r1;` / `cvt.rn.f32.u32 %f1, %r1;` → `I2F Rd, Rs`（2026-12-19）。
// 实测（spike/i2f/）：opcode 0x7306（常量 bank 源是 0x7b06，ctxas 不产）；
// dst = w0.byte2、**源在 w1**、w0.byte3 恒 0；w2 = 0x00201000 | (signed << 10)。
// 只认这两种（hacc 只产 `.rn` + s32/u32 源）。别的 cvt 形态（`cvt.s64.s32` /
// `cvt.rn.f32.f32`（f16）/ `cvt.rzi.s32.f32`（F2I）…）明确报错，不猜。
bool Emitter::emit_cvt(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                       std::size_t end, std::string& why) {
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
    if (is_arith(head)) {
        return emit_arith(t, b, end, why);
    }
    if (head.rfind("cvt.", 0) == 0) {
        return emit_cvt(head, t, b, end, why);
    }
    if (head.rfind("mov.pred", 0) == 0) {
        if (pred != 7) {
            why = "带谓词的 mov.pred 暂不支持：" + head;
            return false;
        }
        return emit_mov_pred(t, b, end, why);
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
        if (text.rfind("st.global", 0) == 0 || text.rfind("ld.global", 0) == 0) {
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

}  // namespace

Lowered lower_entry(const std::vector<Token>& tokens) {
    Lowered result;

    const EntryLoc loc = locate_entry(tokens);
    if (!loc.ok) {
        result.error = "找不到可用的 .entry { ... }（只支持带 kernel 的 PTX）";
        return result;
    }

    const std::vector<Param> params = collect_params(tokens, loc.entry, loc.paren_end);
    if (!check_params(params, tokens, loc.entry, result.error)) {
        return result;
    }

    std::map<std::string, RegInfo> regs;
    int next_reg = kFirstReg;
    int next_pred = 0;
    if (!decl_regs(tokens, loc, regs, next_reg, next_pred, result.error)) {
        return result;
    }

    // 第一遍：只收集每个虚拟寄存器的生命期区间（不产出指令）。
    RangeTable ranges;
    Emitter collector(regs, params);
    if (!collect_pass(tokens, loc, ranges, collector, result.error)) {
        return result;
    }
    if (!allocate_registers(ranges, result.error)) {
        return result;
    }
    bind_cvta_aliases(ranges, collector.cfg().aliases);

    // 第二遍：按分配结果真正发射。
    Emitter emitter(regs, params);
    emitter.set_shared_offsets(collect_shared_offsets(tokens, loc.body, loc.body_end));
    emitter.set_local_size(collect_local_size(tokens));
    // 谓词按生命期分配（池 P0..P5）—— 谓词池只有 6 个，按「一个 %p<N> 占一个全程」
    // 装不下（LLVM 后端会声明 `%p<9>` / `%p<25>`）。复用死掉的号。
    if (!alloc_preds_into(ranges, emitter, result.error)) {
        return result;
    }
    emitter.use_ranges(&ranges);
    emit_prologue(emitter.insns, needs_global_desc(tokens, loc));
    if (!translate_body(tokens, loc.body + 1, loc.body_end - 1, emitter, result.error)) {
        return result;
    }
    if (!emitter.resolve_branches(result.error)) {
        return result;
    }

    result.insns = std::move(emitter.insns);
    result.ok = true;
    return result;
}

}  // namespace ctxas::codegen
