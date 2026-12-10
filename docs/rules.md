# 校验规则表

一条规则一节：触发条件 / 正例 / 负例 / 实现位置 / 反向验证记录。
规则实现一律在 `src/check/<rule>.cpp`，**一条规则一个函数**，且不直接打印（上抛 `Diagnostic`）。

状态：`✅` 已实现并有测试；`⬜` 计划中（M0 后续）。

| # | 规则 | 判据 | 状态 |
| --- | --- | --- | --- |
| R1 | `.extern .func` 只有声明、却被 `call` 调用 | 会退化成未定义外部调用 | ✅ |
| R2 | `.target` 与 `--arch=` 不一致 / 缺少 `.target` | 目标架构不可确认 | ✅ |
| R3 | 未知指令名（拼错） | 指令表外 | ⬜ |
| R4 | 操作数个数/类型不符（如 `bar.red` 三操作数、`shf.*.b32`） | 指令签名表 | ⬜ |
| R5 | 架构门槛（`shf.*` ≥ sm_32、`atom.add.f64` ≥ sm_60、`cp.async` ≥ sm_80） | 指令版本表 | ⬜ |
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
