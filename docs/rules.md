# 校验规则表

一条规则一节：触发条件 / 正例 / 负例 / 实现位置 / 反向验证记录。
规则实现一律在 `src/check/<rule>.cpp`，**一条规则一个函数**，且不直接打印（上抛 `Diagnostic`）。

状态：`✅` 已实现并有测试；`⬜` 计划中（M0 后续）。

| # | 规则 | 判据 | 状态 |
| --- | --- | --- | --- |
| R1 | `.extern .func` 只有声明、却被 `call` 调用 | 会退化成未定义外部调用 | ✅ |
| R2 | `.target` 与 `--arch=` 不一致 / 缺少 `.target` | 目标架构不可确认 | ✅ |
| R3 | 未知指令名（拼错） | hacc 产物指令表（基础名） | ✅ |
| R4 | 操作数个数/类型不符（如 `bar.red` 三操作数、`shf.*.b32`） | 指令签名表 | ⬜ |
| R5 | 架构门槛（`shf.*` ≥ sm_32、`atom.add.f64` ≥ sm_60、`cp.async` ≥ sm_80） | 指令版本表 | ✅ |
| R6 | 地址空间不匹配（`cp.async` 的 dst 必须 shared） | 操作数地址空间 | ⬜ |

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
