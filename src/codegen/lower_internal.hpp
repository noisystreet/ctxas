// ctxas lower 的内部头 —— `Emitter` 的类声明 + 跨 TU 共享的类型/辅助函数声明。
//
// 为什么有它：lower.cpp 原本 2600+ 行、一个 `Emitter` 背着 30 多个 `emit_*`，改一条指令
// 要在整文件里滚。按指令族拆成三个 TU：
//   lower.cpp        骨架：阶段驱动 / 寄存器与谓词分配 / CFG / 公共小工具
//   lower_arith.cpp  算术族：arith_op / emit_arith(_64) / mul.wide / mad / shr / imnmx
//   lower_mem.cpp    访存族：ld.* / st.* / ld.param / bar.sync / emit_load / emit_store
//
// **只搬定义，不改一行逻辑**：所有实体仍住同一个命名空间 `ctxas::codegen::lower_detail`
// （原先是匿名空间 —— 跨 TU 就必须给个名字）。改指令时看族选文件，别再往一个文件里堆。
#pragma once

#include "ctxas/codegen/lower.hpp"

#include "ctxas/ptx/param_layout.hpp"
#include "ctxas/ptx/statement.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ctxas::codegen::lower_detail {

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

struct EntryLoc {
    std::size_t entry = 0;      // `.entry` 的位置
    std::size_t paren_end = 0;  // 参数组 `)` 的位置
    std::size_t body = 0;       // `{` 的位置
    std::size_t body_end = 0;   // 配对 `}` 之后
    bool ok = false;
};

// `%rd<2>` → (key="rd", count=2)；`%r1` → (key="r", count=1)。
// count 决定要占几个名额 —— 分配器靠它算「下一个声明的起点」。
struct RegDecl {
    std::string key;
    int count = 1;
};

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
    // **钉死的物理号**（`%pinK` → R<K-1>，device call ABI 的形参/返回值/返回地址用）。
    // `-1` = 走正常分配；否则分配器**先把这个号占掉**，别的 vreg 不许用它。
    int pinned = -1;
};

using RangeTable = std::map<std::string, LiveRange>;

// 「没找到」的哨兵下标（`match_brace` 等用它，而不是 -1 的 size_t 回绕）。
constexpr std::size_t kNpos = static_cast<std::size_t>(-1);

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
    // `.const` 变量的段内偏移表（`collect_const_offsets` 的产物）。
    void set_const_offsets(std::map<std::string, std::uint32_t> offs) {
        const_offsets_ = std::move(offs);
    }
    // 全局变量槽位表（`collect_global_slots` 的产物）—— `name` → `c[0x4]` 的槽号。
    void set_global_slots(std::map<std::string, std::uint32_t> slots) {
        global_slots_ = std::move(slots);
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
        // `ret.abi`：w1 指向**函数头（pc 0）**—— 与 ptxas 一致（-O2 的 0xffffff30 从 0xc0 算回
        // 0x0）。 不能走标签：lower 的 prologue 排在标签前面，标签会落在 pc 0x20 上。
        for (const std::size_t idx : pending_ret_) {
            insns[idx].imm = static_cast<std::uint32_t>(-(static_cast<long long>(idx) + 1) * 16);
        }
        for (const std::size_t idx : pending_abs_) {
            if (idx + 1 >= insns.size() || insns[idx + 1].op != Op::CallRel) {
                why = "retaddr.abi 后面不是 call.abi";
                return false;
            }
            // 绝对偏移：CALL 的下一条（idx 是 MOV、idx+1 是 CALL）→ (idx + 2) * 16。
            insns[idx].imm = static_cast<std::uint32_t>((idx + 2) * 16);
        }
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

    // 标签表（`note_label` 填）：名字 → 指令下标。`--labels` 通过 `Lowered::labels` 露出去。
    const std::map<std::string, std::size_t>& labels() const { return labels_; }
    // wmma 的 fragment 组（收集遍记）：分配器要整段占「连号 + 对齐」的号。
    const std::vector<std::vector<std::string>>& groups() const { return groups_; }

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
    // **合成语句**（device call ABI 的预处理会造出来，PTX 里没有）：
    //   `call.abi <标签>;` → `CALL.REL.NOINC <回填>`（w1 由 resolve_branches 按标签算）；
    //   `ret.abi <标签>;`  → `RET.REL.NODEC R2, <回填>`（返回地址寄存器固定 R2，同 ptxas -O0）；
    //   `retaddr.abi %pin4;` → 返回地址 = **绝对 in-text 偏移**（CALL 的下一条），
    //     由 `resolve_branches` 回填成 `(idx + 2) * 16` —— 约定它后面紧跟着 `call.abi`。
    bool emit_retaddr(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                      std::string& why);
    bool emit_call_abi(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    bool emit_ret_abi(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                      std::string& why);
    // `ld.const.<t> %x, [<.const 符号>]` → `MOV Rd, c[0x3][offset]`（`.nv.constant3`）。
    bool emit_ld_const(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    // `mov.u64 %rd, <全局变量>` → 地址从 `c[0x4]` 的槽里读（spike/cubin-global/ §6）。
    bool emit_mov_global(const std::vector<Token>& t, std::size_t begin, std::uint32_t slot,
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
    // `st.u32 [%rd], %r`（**generic**，无状态空间）→ `ST.E`（与 STG.E 只差 opcode 1）。
    bool emit_st_generic(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                         std::string& why);
    bool emit_st_shared(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why);
    // local（`st.local` / `ld.local`）—— 2026-12-19。
    bool emit_st_local(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    // `atom.global.*` → ATOMG / ATOMG.E.CAS（2026-12-24，spike/atom/）。
    bool emit_atom(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                   std::string& why);
    // atom 的一个操作数：寄存器直接用；立即数先 MOV 进**合成临时寄存器**（slot 1 / 2）。
    bool atom_operand(const std::string& tok, int slot, int bits, int& reg, std::string& why);
    // atom 的操作数 → Insn 字段（dst / 地址 / 值；CAS 还有 compare 与 new）。
    bool atom_fields(const std::vector<Token>& t, std::size_t begin, bool cas, int bits, Insn& insn,
                     std::string& why);
    // 合成临时寄存器（key = "tt"，走同一张 ranges_ 参与分配）。
    int synth_reg(int slot, int bits, std::string& why);
    // 目的 vreg 是不是 64 位（`%rd<N>`）？32 位 load 落进它才要补高半（否则会踩邻居）。
    bool dst_is_64(const std::string& tok) const;
    bool emit_ld_local(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    // `mov.u64 %SPL, __local_depot0` → 栈帧分配 `IADD3 R1, R1, -<size>, RZ`。
    bool emit_spl_frame(const std::vector<Token>& t, std::string& why);
    // `st.*` / `bar.*` 的分派（global / shared / barrier）—— 抽出来压 `emit_stmt` 的 CCN。
    bool emit_store(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                    std::size_t end, std::string& why);
    // `emit_stmt` 的「其他」分派（算术 / 分支）—— 同上。
    bool emit_other(const std::string& head, const std::vector<Token>& t, std::size_t b,
                    std::size_t end, std::uint8_t pred, bool pred_not, std::string& why);
    bool emit_ld_shared(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why);
    // generic load（`ld.u32` / `ld.f32` / `ld.s32`，无状态空间）→ `LD.E`（`ld.s32` 另加符号扩展）。
    bool emit_ld_generic(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                         std::string& why);
    // `ld.shared.v2|v4.f32` → 展开成 N 条 LDS（不打包成 .64/.128 —— 那边要目的寄存器连续对齐）。
    bool emit_ld_shared_vec(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                            std::string& why);
    // shared 地址 token → (addr_reg, offset)：符号名给偏移（addr_reg = RZ），寄存器走 reg_of。
    bool shared_addr(const std::string& tok, int& addr_reg, std::uint32_t& offset,
                     std::string& why);
    bool emit_bar_sync(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    // `shf.l|r.wrap.b32` → SHF.L.W.U32.HI / SHF.R.W.U32（三源，布局与 shr 不同）。
    bool emit_shf(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                  std::string& why);
    // `cvt.*.f32` 这一族：F2I（→ 整数）与 FRND（f32 → f32 舍入）。
    // `cvt.rn.f16.f32` → F2FP；`cvt.f32.f16` → HADD2.F32（2026-12-25，spike/f16/）。
    // `cvt.u32.u64` → 取低字（`IMAD.MOV.U32`）。
    bool emit_cvt_trunc64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                          std::string& why);
    // `cvt.u16.u32` / `cvt.u32.u16` → `LOP3 & 0xffff`（16 位截断 / 零扩展）。
    bool emit_cvt_trunc16(const std::vector<Token>& t, std::size_t begin, std::string& why);
    bool emit_cvt_f16(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                      std::size_t end, std::string& why);
    bool emit_cvt_f32_family(const std::string& head, const std::vector<Token>& t,
                             std::size_t begin, std::size_t end, std::string& why);
    bool emit_frnd(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                   std::uint8_t round, std::string& why);
    // `cvt.{rzi,rmi,rpi,rni}.{s32,u32}.f32` → F2I（浮点 → 整数）。
    bool emit_f2i(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                  std::uint8_t round, bool is_unsigned, std::string& why);
    // `cvt.u64.u32` / `cvt.s64.s32` —— 32 → 64 位（两条指令：低半 + 高半）。
    bool emit_cvt_64(const std::vector<Token>& t, std::size_t begin, std::size_t end, bool sign,
                     std::string& why);
    // `prmt.b32` → PRMT（w1 = 选择子、w2 低字节 = 第二个数据字）。
    bool emit_prmt(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                   std::string& why);
    // `selp.b32|u32|f32` → SEL / FSEL（谓词在 w2 的 bit23..25）。
    bool emit_selp(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                   std::string& why);
    bool emit_selp_src(const std::vector<Token>& t, std::size_t begin, Insn& insn, bool is_f32,
                       std::string& why);
    bool sel_operand(const std::string& tok, int& reg, std::uint32_t& imm);
    void emit_selp_imm_imm(Insn& insn, std::uint32_t imm_a, std::uint32_t imm_b, bool is_f32);
    // `abs.s32` → IABS（与 I2F 同形：源在 w1）。
    bool emit_abs(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                  std::string& why);
    // `neg.s32`（IADD3 的 negate）/ `not.b32`（LOP3 的 LUT 0x33）—— 2026-12-24。
    bool emit_unary_logic(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                          std::string& why);
    // `popc.b32` / `brev.b32` / `clz.b32`（clz = FLO + IADD3 两条）—— 2026-12-24。
    // `wmma.mma` → WARPSYNC + 2 条 HMMA（2026-12-25，spike/wmma/）。
    bool emit_wmma_mma(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    bool wmma_fragments(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::vector<std::vector<std::string>>& names, std::string& why);
    bool wmma_regs(const std::vector<std::vector<std::string>>& names,
                   std::vector<std::vector<int>>& regs, std::string& why);
    bool wmma_groups(const std::vector<std::vector<std::string>>& names, std::string& why);
    // wmma.load / wmma.store 的展开（lane 地址 + 4 子块访存；f32 成对 = LD.E.64 / ST.E.64）。
    bool emit_wmma_mem(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    // `cp.async.*`（LDGSTS / LDGDEPBAR / DEPBAR）。
    bool emit_cp_async(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    bool cp_async_copy(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       const std::string& head, std::string& why);
    bool cp_async_ldgsts(const std::vector<std::string>& addrs, std::uint32_t bytes, bool bypass,
                         std::string& why);
    bool wmma_mem_addr(const std::vector<Token>& t, std::size_t lb, std::size_t end, int& base,
                       std::string& why);
    bool wmma_mem_frag(const std::vector<Token>& t, std::size_t ob, std::size_t end, bool store,
                       std::vector<std::string>& names, std::vector<int>& frag, std::string& why);
    bool wmma_lane_addr(int base, std::uint32_t stride, int& addr, std::string& why);
    void wmma_dup(std::vector<int>& frag);
    void wmma_slots(const std::vector<int>& frag, int addr, bool paired, bool store,
                    const std::uint32_t* offsets);
    bool wmma_note_pairs(const std::vector<std::string>& names, std::string& why);
    // 记一个「连号组」（注册名 → range_key），与旧组合并/去重。
    bool note_group(const std::vector<std::string>& names, std::string& why);
    bool emit_bitop(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                    std::string& why);
    // `mul.lo.s32` 的三操作数形态（IMAD + RZ，与 mad 同一条指令）。
    bool emit_mul_lo(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                     std::string& why);
    // `fma.rn.f32` 的四操作数形态（emit_arith 只管三操作数）。
    bool emit_fma(const std::vector<Token>& t, std::size_t begin, std::size_t end,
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
    bool emit_arith_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    bool emit_sub_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                     std::string& why);
    bool emit_add_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                     std::string& why);
    // `shl.b64 d, a, imm` → SHF.L.U32 + SHF.L.U64.HI（2026-12-25）。
    bool emit_shl_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                     std::string& why);
    bool emit_shr_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                     std::string& why);
    bool emit_neg_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                     std::string& why);
    // 取 dst 与第一源两个寄存器（任一取不到就 false）。抽出来是为了压 emit_arith 的 CCN。
    bool arith_regs(const std::vector<Token>& t, std::size_t begin, Insn& insn, std::string& why);
    bool emit_bra(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                  std::uint8_t pred, bool pred_not, std::string& why);
    // `setp.*.s64` 的第二源：寄存器 / 立即数（立即数搬进合成寄存器对）。
    bool setp64_operand(const std::string& head, const std::string& tok, int& b, std::string& why);
    bool emit_setp_64(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                      std::string& why);
    bool emit_setp(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                   std::string& why);
    // `cvt.rn.f32.s32/u32` → I2F（整数 → f32，2026-12-19）。
    bool emit_cvt(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                  std::string& why);
    // `mov.pred %pX, 0|-1|%pY` → ISETP（SASS 没有谓词搬移，2026-12-20）。
    bool emit_mov_pred(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                       std::string& why);
    bool emit_load(const std::string& head, const std::vector<Token>& t, std::size_t begin,
                   std::size_t end, std::string& why);
    bool emit_ld_global(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                        std::string& why);
    // `cvta.shared.u64` → `d = c[0x0][0x18] + s`（shared 偏移转 generic）。
    bool emit_cvta_shared(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                          std::string& why);
    bool emit_cvta_alias(const std::vector<Token>& t, std::size_t begin, std::size_t end,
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
    std::vector<std::size_t> pending_abs_;  // 绝对 pc 回填（`retaddr.abi`）
    std::vector<std::size_t> pending_ret_;  // `ret.abi`：w1 指函数头（pc 0）
    // wmma 的 fragment 组（range_key 列表）：分配器按组占号。
    std::vector<std::vector<std::string>> groups_;
    // `is_def` = 这条语句**写**这个寄存器。活跃性分析必须分清 def 与 use：
    // 不分的话活跃集会一路回溯到函数开头，所有区间都变成 [0, n-1]，寄存器复用就没了。
    int reg_of(const std::string& tok, std::string& why, bool is_def = false);
    // 虚拟寄存器名 → (key, index)：`%rd12` → ("rd",12)；**裸名字** `temp` → ("temp",1)
    // （块作用域 `.reg .s32 temp;`，只认声明过的）。
    bool vreg_key(const std::string& tok, std::string& key, int& index) const;
    void record_live_range(const std::string& rk, const std::string& key, int index, int bits,
                           int pinned = -1);
    // `%pin<K>`（钉死物理号）—— 见定义处。
    int pin_reg(const std::string& key, int index, bool is_def);
    // `%pin<P>` 的 **64 位**用法：高半要用 R(P) —— 也得钉住（不然会被别的 vreg 分走）。
    void pin_hi(const std::string& tok, bool is_def);
    // 固定物理号的特例（`%SPL` → R1、`%pin<K>` → R<K-1>）；-1 = 不是特例。
    int fixed_phys(const std::string& tok, bool is_def);

    const std::map<std::string, RegInfo>& regs_;
    const std::vector<Param>& params_;
    // shared 变量名 → 段内偏移（spike/shared-symbol/：按声明顺序累加大小）。
    // 空表 = 没有 `.shared` 声明（或还没扫）—— 此时 `mov.u64 %rd, <符号>` 明确报错。
    std::map<std::string, std::uint32_t> shared_offsets_;
    // 全局变量名 → `c[0x4]` 里的**槽号**（0,1,2…；地址槽偏移 = 槽号 * 8）。
    // 依据 `spike/cubin-global/`：槽按**声明顺序**排，每槽 8 字节（64 位地址）。
    std::map<std::string, std::uint32_t> global_slots_;
    // `.const` 变量名 → `.nv.constant3` 里的字节偏移（`ld.const` 读 c[0x3] 用它）。
    std::map<std::string, std::uint32_t> const_offsets_;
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

// ---- 跨 TU 的辅助函数（定义在 lower.cpp 或各自的族文件里） ----
std::size_t find_token(const std::vector<Token>& tokens, std::size_t from, const std::string& what);
std::size_t match_brace(const std::vector<Token>& tokens, std::size_t open);
EntryLoc locate_entry(const std::vector<Token>& tokens);
int bits_of_type(const std::string& type);
bool parse_reg_decl(const std::string& name, RegDecl& out);
std::vector<int> collect_used_preds(const std::vector<Token>& tokens, std::size_t begin,
                                    std::size_t end);
bool alloc_pred(const RegDecl& decl, const std::vector<int>& used, int& next_pred, RegInfo& info,
                std::string& why);
bool record_reg_decl(const std::vector<Token>& tokens, std::size_t i,
                     std::map<std::string, RegInfo>& regs, int& next, int& next_pred,
                     const std::vector<int>& used, std::string& why);
bool parse_shared_decl(const std::vector<Token>& tokens, std::size_t i, std::size_t end,
                       std::string& name, std::uint32_t& align, std::uint32_t& size);
std::map<std::string, std::uint32_t> collect_global_slots(const std::vector<Token>& tokens);
std::map<std::string, std::uint32_t> collect_shared_offsets(const std::vector<Token>& tokens,
                                                            std::size_t begin, std::size_t end);
std::uint32_t collect_local_size(const std::vector<Token>& tokens);
std::size_t skip_align(const std::vector<Token>& tokens, std::size_t j, std::size_t end,
                       int& align);
bool parse_param_decl(const std::vector<Token>& tokens, std::size_t i, std::size_t end, Param& p);
std::uint32_t param_slot_align(const Param& p);
std::vector<Param> collect_params(const std::vector<Token>& tokens, std::size_t begin,
                                  std::size_t end);
const Param* find_param(const std::vector<Param>& params, const std::string& name);
bool split_vreg(const std::string& tok, std::string& key, int& index);
// 裸名字寄存器（块作用域 `.reg .s32 temp;`）的判断：标识符形状。
bool bare_reg_name(const std::string& tok);
bool split_ptx_pred(const std::string& tok, std::string& pred_tok, bool& negate);
bool setp_cmp(const std::string& head, sass::CmpCode& out);
bool parse_u32(const std::string& tok, std::uint32_t& out);
int pick_pred(const LiveRange* r, const std::vector<int>& busy_end);
std::map<int, int> allocate_preds(const RangeTable& ranges, std::string& error);
std::string range_key(const std::string& key, int index);
int find_free_run(const std::vector<bool>& used, int width);
void release_dead(std::vector<LiveRange*>& active, std::vector<bool>& used, int current_start);
bool allocate_registers(RangeTable& ranges, const std::vector<std::vector<std::string>>& groups,
                        std::string& error);
std::vector<std::vector<int>> build_successors(const CfgFacts& cfg, int stmt_count);
std::vector<std::set<std::string>> compute_live_in(const CfgFacts& cfg,
                                                   const std::vector<std::vector<int>>& succ);
void widen_ranges_for_cfg(RangeTable& ranges, const CfgFacts& cfg, int stmt_count);
void widen_cvta_aliases(RangeTable& ranges,
                        const std::vector<std::pair<std::string, std::string>>& aliases);
void bind_cvta_aliases(RangeTable& ranges,
                       const std::vector<std::pair<std::string, std::string>>& aliases);
std::string rk_of(const std::string& tok);
bool has_64bit_type(const std::string& head);
int fallback_reg(const RegInfo& info, int index);
bool parse_addr_tok(const std::string& tok, std::string& reg_tok, std::uint32_t& offset);
// 「全局符号直接做地址」的访存 → token 级改写成 `mov.u64 %gq1, <sym>; ld ... [%gq1];`。
std::vector<Token> resolve_global_addrs(const std::vector<Token>& in);
// `.const` 变量名 → `.nv.constant3` 里的字节偏移（按声明顺序、按 align 对齐）。
std::map<std::string, std::uint32_t> collect_const_offsets(const std::vector<Token>& tokens);
int vec_lanes(const std::string& type);
bool collect_vec_regs(const std::vector<Token>& t, std::size_t begin, std::size_t end,
                      std::vector<std::string>& dsts, std::size_t& close);
bool special_reg_num(const std::string& name, std::uint8_t& out);
bool ntid_offset(const std::string& name, std::uint32_t& out);
bool is_load_or_mov(const std::string& head);
bool arith_op(const std::string& head, Insn& insn);
bool refine_fp_op(Insn& insn, std::string& why);
// 这几族 cvta 在 SASS 里没有指令（d = s），见 spike/cvta/。
bool is_cvta_alias(const std::string& head);
bool is_mov_head(const std::string& head);
void emit_prologue(std::vector<Insn>& insns, bool needs_global_desc);
bool needs_global_desc(const std::vector<Token>& tokens, const EntryLoc& loc);
void statement_span(const std::vector<Token>& tokens, std::size_t head, std::size_t begin_hint,
                    std::size_t& span_begin, std::size_t& span_end);
bool translate_body(const std::vector<Token>& tokens, std::size_t begin, std::size_t end,
                    Emitter& emitter, std::string& why);
bool check_params(const std::vector<Param>& params, const std::vector<Token>& tokens,
                  std::size_t entry, std::string& error);
bool alloc_preds_into(RangeTable& ranges, Emitter& emitter, std::string& error);
bool collect_pass(const std::vector<Token>& tokens, const EntryLoc& loc, RangeTable& ranges,
                  Emitter& collector, std::string& error);
bool decl_regs(const std::vector<Token>& tokens, const EntryLoc& loc,
               std::map<std::string, RegInfo>& regs, int& next_reg, int& next_pred,
               std::string& error);

}  // namespace ctxas::codegen::lower_detail
