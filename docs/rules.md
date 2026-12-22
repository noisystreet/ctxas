# 校验规则表

一条规则一节：触发条件 / 正例 / 负例 / 实现位置 / 反向验证记录。
规则实现一律在 `src/check/<rule>.cpp`，**一条规则一个函数**，且不直接打印（上抛 `Diagnostic`）。

状态：`✅` 已实现并有测试；`⬜` 计划中（M0 后续）。

| # | 规则 | 判据 | 状态 |
| --- | --- | --- | --- |
| R1 | `.extern .func` 只有声明、却被 `call` 调用 | 会退化成未定义外部调用 | ✅ |
| R2 | `.target` 与 `--arch=` 不一致 / 缺少 `.target` | 目标架构不可确认 | ✅ |
| R3 | 未知指令名（拼错） | hacc 产物指令表（基础名） | ✅ |
| R4 | 操作数个数/位宽不符（如 `shf.*` 四操作数、64 位指令配 32 位寄存器） | 指令签名表 + `.reg` 声明 | ✅ |
| R5 | 架构门槛（`shf.*` ≥ sm_32、`atom.add.f64` ≥ sm_60、`cp.async` ≥ sm_80） | 指令版本表 | ✅ |
| R6 | 地址空间不匹配（`cp.async` 的 dst 必须 shared、段符号与指令空间一致） | 段声明 + 指令名空间链 | ✅ |

---

## R1 `.extern .func` 未定义却被调用

**触发**：token 流里存在 `.extern .func (...) NAME`，且某处 `call` / `call.uni` 的目标是 `NAME`，
但全文没有同名定义（`.func NAME` / `.entry NAME`）。

**为什么排第一**：这是 hacc 历史上最贵的一类假绿 —— intrinsic 名字或后缀写错时，LLVM 不报错，
PTX 里静默生成 `.extern .func` + `call.uni`，只有 ptxas 或真机才暴露
（`vote.*`、`activemask`、`cp.async.commit_group` 都踩过）。

**实现**：`src/check/extern_func.cpp`

**正例**（不得误报）：
- 声明 + 定义 + 调用（`tests/unit/test_check_extern.cpp` 的 `defined`）
- 只声明不调用（同文件的 `declared_only`）—— coolrt 会成批声明内建，误报会直接毁掉可用性
- 调用同文件已定义的函数（`hacc_device_call.ptx`，**hacc 真实产物**）

**负例**：`tests/cases/extern_undefined.ptx`（人工注入，期望 1 条诊断，指向 `call.uni` 那一行）

**反向验证**：删掉「跳过紧邻 `.func` 的 `++i`」→ 单元测试与 CLI 集成**双红**；恢复 → 全绿。
> 第一版实现就是这个 bug：`.extern .func` 里的 `.func` 在下一轮被当成定义，负例被自己的声明洗白。

---

## R2 `.target` 与 `--arch` 不一致

**触发**：找到 `.target` 后取紧随的架构 token；若 `--arch=` 非空且不等 → 报错并指向 `.target` 行。
全文找不到 `.target` → 报错（`line = 0`，与具体行无关）。

**为什么在意**：arch 不一致时 PTX 在新/旧卡上「照样能跑」，只是用不到目标级优化
（hacc B1 曾长期在不知情地用 sm_80 编译，全绿且无人发现，最后是 `coblasGetProperty` 查出来的）。

**实现**：`src/check/arch.cpp`

**正例**：`.target sm_80` + `--arch=sm_80`；不传 `--arch` 时只要求存在 `.target`
**负例**：`hacc_device_call.ptx`（真实产物，`sm_80`）+ `--arch=sm_89`

**反向验证**：把比较改成恒假 → 单元测试与 CLI 集成**双红**；恢复 → 全绿。

---

## R3 未知指令名

**触发**：语句位置的基础助记符不在 `src/check/mnemonic.cpp` 的 `kMnemonics` 表里。

**表从哪来**：[`../spike/instruction-set/`](../spike/instruction-set/) —— 98 个 hacc 真实产物
统计出的 40 个基础助记符。**不凭记忆列**，理由见该目录 README。

**只管基础名**：`ld.global.nc.f32` 比的是 `ld`。修饰符链的组合是开放的、没有可核对的表，
硬做只会误杀；而 hacc 侧真正贵的错（内建名写错，如 `vote.sync.ballotx`）会退化成
`.extern .func`，由 R1 接住。

**不算指令的东西**（每一条都是实测踩出来的，漏一个就误报）：

- 伪指令与声明（`.reg` / `.param` / `.loc` …）：到 `;` 为止都是它的操作数；
- 标签前缀（`$L__BB0_1:`）：剥掉后**继续**看同一语句后面的指令；
- 向量操作数里的 `{` `}`：`st.shared.v4.f32 [%rd1], {%f1, %f2, %f3, %f4};`；
- 跨行实参：`call.uni (retval0),` 折行后的 `forward_use,` / `(` / `param0`；
- 同一行的第二条指令：`trap; exit;`（按 `;` 切，不按行看）。

**实现**：`src/check/mnemonic.cpp`

**正例**：hacc 全部 98 个 PTX 产物 —— 「未知指令」诊断数 **0**（普查脚本见 spike README）。

**负例**：`tests/cases/unknown_mnemonic.ptx`（真实产物里 `shl.b32` → `shll.b32`，期望 1 条）

**反向验证**：把 `exit` 从表里删掉 → `test_check_mnemonic` 的 `trap; exit;` 用例红
（`got 1, want 0`）；恢复 → 20/20 绿。

---

## R5 架构门槛

**触发**：某条指令要求的最低 `.target sm_NN` 高于文件声明的 `.target`。

**表从哪来**：[`../spike/feature-gates/`](../spike/feature-gates/) —— 用 `ptxas` 当 oracle 逐条
实测（`probe_gates.py`，快照 `gates.txt`）。关键手法：**门槛判定看文件里的 `.target`，不看
`-arch`**，所以固定 `-arch=sm_89` 就能测出 sm_20 起的老架构门槛。

**13 条**（按前缀收，同族已交叉实测）：`shf.{l,r}.wrap` 32、`atom.global.{max,min}.{u64,s64}` 32、
`atom.global.add.f64` 60、`cp.async` 80、`activemask` / `vote.sync` / `shfl.sync` 30、
`ld.global.nc` 32、`wmma` 70。

**这是 ptxas 汇编门槛，不是硬件语义门槛**：`bar.red.*`、`atom.global.inc.u32` 在 ptxas 层
**没有**门槛（sm_20 就接受），本规则不报它们 —— plan 早期「`bar.red` ≥ sm_80」的说法在
ptxas 层不成立，已订正。低 arch 上它们被展开成 CAS 循环是**性能**问题，不是汇编错误。

**实现**：`src/check/arch_gate.cpp`（语句定位复用 `src/ptx/statement.cpp`）

**正例**：hacc 全部 98 个 PTX 产物（`.target sm_80` / `sm_89`）—— 门槛诊断 **0** 条。

**负例**：`tests/cases/gate_too_low.ptx`（真实 `e2e_cp_async.ptx`，`.target` 从 `sm_80` 改成
`sm_75`，期望 **5 条**：3 条 `cp.async.ca` + `commit_group` + `wait_group`）

**反向验证**：把 `cp.async` 的门槛从 80 改成 75 → `test_arch_gate` 第 44 行红
（`got 0, want 1`）+ `cli_check_arch_gate` 报「退出码 0，期望 1」；恢复 → 22/22 绿。

**不重复报**：缺 `.target` 时本规则直接返回空（那是 R2 的职责，同一个问题不报两次）。

---

## R4 操作数个数与位宽

**触发**（两条互相独立）：

1. **个数**：语句的操作数个数不在该基础助记符的「允许集合」里。
2. **位宽**：指令后缀写明位宽、且操作数是能用 `.reg` 声明**证明**的寄存器，但位宽对不上。

**表从哪来**：[`../spike/operand-arity/`](../spike/operand-arity/) —— 99 个 hacc 真实产物的普查
（`arity.txt`）+ ptxas 当 oracle 的位宽探针（`ptxas-width-probe.txt`）。
**计划里原写的「`bar.red` 三操作数」被普查打掉**：hacc 既产 `bar.red.popc.u32 %r1, 0, %p;`（3 个）
也产 `bar.red.popc.u32 %r1, %p;`（2 个，`ia.ptx`）—— 所以表收「集合」而不是固定数字：
`atom` {3,4}、`bar` {1,2,3}、`cp` {0,1,3}、`wmma` {2,4}、`call` {2,3}，其余 35 个单值。

**位宽为什么要分两档**（ptxas 13 / sm_80 实测）：hacc 的真实产物里就有
`ld.local.u32 %rd11, [%rd7];`（宽寄存器装 32 位读）与 `ld.local.u8 %rs2, …`（`.b16` 装 u8）。
「等宽硬卡」会**误杀 6 个产物**（第一版就是这么翻的车）。实测口径：

| 形态 | ptxas |
| --- | --- |
| `ld.global.u32 %rd1` / `st.global.u8 [%rd0], %rd1`（**宽**） | 接受 |
| `ld.global.u64 %r1` / `st.global.u64 [%rd0], %r1`（窄） | 拒绝 `Arguments mismatch` |
| `add.u32 %rd1, %rd0, 1`（宽）/ `add.u64 %r1, …`（窄） | 都拒绝 |

所以规则是：**访存只拦「窄了」，算术要求等宽**；`mul.wide.*` 整条跳过（目的位宽是源的两倍）。

**口径：可证明才报错** —— 未声明的寄存器（`%tid.x` 这类特殊寄存器）、同名键在不同 kernel 里
声明冲突、`.pred`、向量组 `{…}` / 地址 `[…]` 操作数，一律放行。位宽白名单不含
`cvt`（两个后缀）/ `wmma` / `call` / `cp` / `bar` / `vote`（口径没验过，不猜）。

**实现**：`src/check/operand.cpp`（个数表 `kArity`、位宽白名单 `kWidthBases`），
操作数切分复用 `src/ptx/statement.cpp` 的 `instruction_operands`（**顶层逗号**才分隔 ——
`{%r1, %r2, %r3, %r4}` 里有两个逗号，但整条 `ld` 只有 2 个操作数）。

**正例**：hacc 全部 99 个产物 —— R4 诊断 **0** 条。

**负例**（都是真实产物改一处）：
- `tests/cases/bad_operand_count.ptx`：`add.s32 %r3, %r1, %r2;` → `%r1;`，
  期望 `add.s32 的操作数个数应为 3 个，实际 2 个`（1 条）
- `tests/cases/bad_operand_width.ptx`：`add.s64 %rd3, %rd1, %rd2;` → `%r2;`，
  期望 `add.s64 需要 64 位寄存器，而 %r2 声明为 32 位`（1 条）

**反向验证**（各一次，注入 → 红 → 回滚 → 绿）：
- 把 `{"add", arity_mask({3})}` 放宽成 `{2,3}` → `cli_check_operand_count` 红；恢复 → 绿。
- 把位宽判定写反成 `memory && got > want` → `test_check_operand` + `cli_check_operand_width` 红；恢复 → 绿。

---

## R6 地址空间不匹配

只做**语法层能证明**的两条（口径同 KI-3 红线②）：

1. `cp.async.*` 的两个状态空间必须是 `.shared.global`（目的 shared、源 global）；
   写反 / 写漏 → 驱动能 load 但拷错方向，属「能跑但算错」那一类。
2. 指令名里**明确写了**地址空间（`ld.shared.u32` / `st.global.f32` / `ld.global.nc.f32`），
   而地址操作数是**段声明的符号**（`[__shared_A_$_0]`、`[g_cnt]`）时，两者的段必须一致。

**不做**：寄存器里的地址来自哪个空间（要数据流分析）→ 放行；
不带空间修饰的 generic 访问段符号是合法的（hacc 产 `st.u32 [s_dat], %r1;`）→ 不报。

**实现**：`src/check/addr_space.cpp`。段关键字**带点不带点都认**：段声明里是 `.shared`、
指令名里是 `shared` —— 第一版只认裸词，于是「声明扫得到、指令名扫不到」，规则其实是死的
（单元用例与普查全绿才发现）。

**正例**：hacc 全部 99 个产物 —— R6 诊断 **0** 条。

**负例**（真实产物改一处）：
- `tests/cases/bad_cp_async_space.ptx`：`cp.async.ca.shared.global` → `.global.shared`
  （`e2e_cp_async.ptx` 里 3 处，期望 3 条诊断）
- `tests/cases/bad_ld_space.ptx`：`ld.shared.u32 %r8, [__shared_A_$_0];` → `ld.global.u32`，
  期望 `ld.global.u32 用的是 .global 地址空间，而 __shared_A_$_0 声明在 .shared 段`（1 条）

**反向验证**（各一次）：
- `chain.size() == 2 && chain[0] == "shared" && chain[1] == "global"` → 只看个数不看顺序
  → `test_check_addr_space` + `cli_check_cp_async_space` 红；恢复 → 绿。
- 段符号比对整体关掉 → `test_check_addr_space` + `cli_check_ld_space` 红；恢复 → 绿。

---

## 诊断输出：顺序 / 退出码 / 计数

`ctxas check` 一次可能报多条，三条细则都由 `cli_check_diag_order` 钉住：

1. **顺序恒为 R1 → R2 → R3 → R5 → R4 → R6**（`src/cli/main.cpp: run_check` 的 append 顺序）
   —— **按规则排、不按行号排**。判据用例里 R6 那条在第 57 行、R4 那条在第 94 行，
   所以「改成按行号排序」或「规则顺序被调换」都会红。
2. **退出码**：有诊断 → `1`；通过 → `0`；用法 / IO 错误 → `2`。
3. **汇总行** `ctxas: N 个问题` 打在**所有诊断之后**（最后一行），N = 实际诊断条数。

**判据**：`tests/cases/multi_diag.ptx`（基底 `e2e_cp_async.ptx`，六条规则各注入一处 →
**10 条**诊断：R1 1 + R2 1 + R3 1 + R5 5 + R4 1 + R6 1）+
`tests/scripts/check_diag_order.sh`（断行号**序列**逐项相等 + 末行计数）。

**反向验证**（各一次）：① `check_operands` 与 `check_address_spaces` 的调用顺序对调 →
序列红；② 把汇总行挪到诊断循环之前 → 「末行」断言红。恢复 → 绿。
