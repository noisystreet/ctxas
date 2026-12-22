# ctxas

> ⚠️ **学习 / 研究性质的项目，不是生产级软件。**
>
> - **目的**：搞清楚 PTX → SASS → cubin 这条链怎么走通，以及每一步的编码细节。
>   结论都留在 `spike/`，各带复现脚本与实测输出。
> - **不用于生产**：没经过真实负载、边界条件、并发、长时间运行的检验。
>   已知缺口与未实现的部分见 `docs/mb-gaps.md`。
> - **不保证兼容性**：CLI 参数、`Insn` 结构、golden 表格式、SASS 编码常量
>   都可能在下一次提交里改掉，不做弃用周期，不提供迁移说明。
>   依赖它等于接受随时跟着改。
>
> 要的是**能用**的 PTX 汇编器 / cubin 工具链的话，请用 NVIDIA 官方的
> `ptxas` / `nvcc`。

**PTX 工具链**：在工具链里占据 `ptxas` 的位置（PTX → 校验 → cubin），但目标是让 PTX 变成
**本工具链自己能读、能查、能锁**的中间表示，而不是重做一个 SASS 汇编器。

- 上游消费者：[`hacc`](../hacc)（`hacc --emit=ptx` 的产物）
- 下游消费者：暂无（将来是 `--emit=cubin` 的产出方）
- 计划与验收口径：[docs/plan.md](docs/plan.md)（**唯一真相**）
- 模块边界与开放决策：[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- 规则表：[docs/rules.md](docs/rules.md)
- 协作约定：[AGENTS.md](AGENTS.md)

## 状态（2026-12-22）

> **状态真相在 [docs/TODO.md](docs/TODO.md)**（基线 commit、测试计数、下一步）。
> 本节只写粗粒度阶段，不抄数字 —— 抄一份就是漂移源。

**M2 主体已跑通**：PTX → SASS → cubin 全链路可用（`lower` / `emit-text` / `rebuild-cubin`）。
带 `if` 的 kernel 能产出自产 cubin，并被 `nvdisasm` 正确反汇编。
**已在真机上执行验证**（单线程 `if`、多线程 `threadIdx` 分支、多 block），
但每个用例都配了反向注入——只跑通不算数，要能证明测试抓得住错误。

**device call（`.func` + `call.uni`）也跑通了**：`inline`（直线 callee）与**真 ABI**
两条路（`CALL.REL.NOINC` / `RET.REL.NODEC`，形参 / 返回值 / 返回地址各有固定号，
见下文「device call 的 ABI 约定」）。hacc 的 `e2e_device_call.cu` 三个 kernel
（`call_add_scale` / `call_void` / `call_forward`）全部真机上跑出预期值，
含嵌套调用、`.b64` 形参 / 返回值、generic store。

| 期 | 内容 | 状态 |
| --- | --- | --- |
| M0 | PTX 解析 + 语义校验 | **规则面完成**：R1–R6（规则表见 docs/rules.md） |
| M1 | 与 hacc 质量门接线 | **已完成**：4 条产物各一份语义校验 + 1 条负向注入，见 `hacc:tests/CMakeLists.txt` |
| M2 | cubin 产出（指令选择 / 寄存器分配 / ELF 打包） | 主体跑通，已上机验证（覆盖范围有限，见 `spike/`） |
| M3 | 借驱动 JIT + 缓存 | 未开工（与 M2 互斥） |

**这里只写粗粒度阶段，不抄「实现了哪几条指令」「哪几条规则」这类细节** ——
数字和清单会随每次提交漂，抄一份就是漂移源。具体进度以这两处为准：

- 校验规则： [docs/rules.md](docs/rules.md)
- 指令编码的已解 / 未解： [docs/mb-gaps.md](docs/mb-gaps.md)（已实现哪些 `Op` 看
  `src/sass/instruction.hpp` 的枚举本身）

已核过的事实（都有脚本 + 实测输出，见 [`spike/`](spike/)）：

- 本工具链**运行链路不经过 `ptxas`**：hacc 只产 PTX，coolrt 用 `cuModuleLoadData` 让驱动 JIT；
  `ptxas` 只出现在 hacc 质量门的兜底测试里（具体哪几条见 hacc 那边）。hacc 的质量门现在还有
  **一组 ctxas 语义校验**（M1）：没装 CUDA toolkit 的机器上，未知指令名 / 架构门槛 / 未定义外部
  调用由它拦，`ptxas` 那边只是 SKIP。
- **LLVM 无捷径**：`llc -filetype=obj`（NVPTX）直接报「不支持该文件类型」，`llvm-mc` 也不支持 PTX 汇编。
- **cubin 容器可自产**：把 nvcc 产物拆开、按我们自己的布局重新打包后，
  `cuModuleLoadData` + `cuModuleGetFunction` + `cuLaunchKernel` + `cuCtxSynchronize` 全成功；
  最小必需段集、以及「load 成功 ≠ launch 成功」两条硬结论见
  [`spike/cubin-s1/README.md`](spike/cubin-s1/README.md)。

## 它是什么 / 不是什么

| | 内容 |
| --- | --- |
| **是** | PTX 的解析与语义校验器（M0）、hacc 质量门的汇编器级校验替代（M1）、cubin 打包器（M2） |
| **不是** | 生产级工具（见顶部声明：学习项目，不保证兼容性）；通用 PTX 汇编器（只吃 hacc 产出的子集）；不承诺与 `ptxas` 逐位等价或性能对齐；不做 SASS 反汇编/优化器；不做 fatbin / 分离编译 |
| **不依赖** | EDG（不认识 hacc 的前端）、LLVM（不链 libLLVM）、coolrt（不链运行时；e2e 里直接 `dlopen("libcuda.so.1")`） |

## 快速开始

```bash
make check                 # fmt-check + ccn（CCN≤10）+ docs-check + build + test —— 唯一质量入口
make test                  # 只跑测试
make lint                  # clang-tidy（未装则跳过）

./build/ctxas --version
./build/ctxas check tests/cases/hacc_device_call.ptx                 # 正例（hacc 真实产物）
./build/ctxas check tests/cases/hacc_device_call.ptx --arch=sm_89    # R2 负例
./build/ctxas check tests/cases/extern_undefined.ptx                # R1 负例

# M2 链路：PTX → SASS 文本 → 字节 → 换进 cubin
./build/ctxas lower k.ptx -o k.sass          # PTX → SASS 文本（带标签/分支偏移）
./build/ctxas lower k.ptx --labels           # 另插 `# label <名> @0x<偏移>` 注释行
./build/ctxas emit-text k.sass -o k.bin      # SASS 文本 → 字节（`#` 行是注释）
./build/ctxas rebuild-cubin base.cubin -o out.cubin --text k.bin   # 换掉 .text（要求同尺寸）
./build/ctxas patch-cubin in.cubin -o out.cubin --param-size=16    # 改 .nv.info 的参数大小
```

`rebuild-cubin` 的常用开关（都不给 = 沿用容器原样）：

| 开关 | 作用 |
| --- | --- |
| `--text FILE` | 换掉 `.text.*` 的内容（**要求同尺寸**） |
| `--params=8,4` | 按参数大小表重建 `.nv.info.<k>` + `.nv.constant0.<k>` |
| `--regcount=N` | 写 `.text.*` 的 `SHI_REGISTERS`（声明寄存器数）。**N 要 8 的倍数、且严格大于 `max_reg+1`**（实测等于 `max+1` 也 715） |
| `--funcs=name:offset[:size],...` | 在 `.text.*` 里添 FUNC 符号（device call 的 callee，如 `$k$add2:0x1b0:0x150`）。**要先给 `--self-symtab`** |
| `--self-symtab` | 重建 `.symtab`（符号下标变了 → 模块级 `.nv.info` 也按新下标重写） |
| `--sm=N` | 重建 `.note.nv.*` 的 sm 字段 |

device call 的 cubin 一行（callee 的 offset 从 `lower --labels` 拿）：

```bash
./build/ctxas rebuild-cubin base.cubin -o out.cubin --text k.bin \
    --params=8,4 --regcount=24 --self-symtab --funcs='$k$add2:0x1b0:0x150'
```

退出码：`0` 通过 / `1` 有诊断 / `2` 用法或 IO 错误。

打包（Debian 系出 `.deb`，其余平台回退 `.tgz`；只装 `usr/bin/ctxas`）：

```bash
cmake --build build --target package     # 产物在 build/ 下
```

一个完整的「带 `if` 的 kernel 走完全链路」的记录（含与 ptxas 的形态对照）在
[`spike/e2e-if/README.md`](spike/e2e-if/README.md)。

探针（不需要构建，但可能用到 nvcc/ptxas 做对照）：

```bash
sh spike/ptxas-feasibility/run.sh              # ptxas 角色 / LLVM 捷径 / cubin 结构
cd spike/cubin-s1 && python3 s1.py empty.cubin # S1：自打包 cubin 的驱动接受度（需卡）
```

## device call 的 ABI 约定

`.func` 与调用方在**同一个模块**里，SASS 层面没有跨模块的寄存器 ABI（ptxas -O0 的号是它
自己分配的，别当契约）—— 所以下面这套是**ctxas 自己的约定**（两边都由它编，自洽即可）：

| 项 | 约定 |
| --- | --- |
| 形参 k | **R(2k)**（k=0 → R0、k=1 → R2 …，跳过 R1=SPL 与 R3=返回地址）。`.b64` 占 **R(2k)、R(2k+1)** 两个号；`.b32`/`.b64`、≤8 个 |
| 返回值 | **R0**（`.b64` → **R0、R1**） |
| 返回地址 | 调用方 `retaddr.abi %pin4`（= CALL 的下一条的**绝对** pc）装 **R3**；callee `R2 ← R3`、**清 R3**、`RET.REL.NODEC R2` |
| 调用 | `CALL.REL.NOINC <相对 callee>`；`RET.REL.NODEC R2, <相对函数头>`（w1 指 pc 0，同 ptxas） |
| 嵌套 | callee 进体先把 R3 存进自己的槽（`%<前缀>q<k>`），内层 call 用自己那套；`ret` 时从槽里搬 |
| 多 callee / 前向声明 / 嵌套 | 都支持（`collect_funcs` 收多份定义，`.func … ;` 跳过） |

踩过的真机坑（都留了判据）：**RET 前必须先清 R3**（不清 → `Invalid PC`）；callee 的寄存器
不能与 caller 的**活跃**值撞号（线性扫描看不到 CALL 的边）；谓词分配表按槽号当 key（callee
与 caller 的 `%p1` 会撞 → callee 谓词 +64 槽）；`--regcount` 的取值规则见上表。

真机 e2e 脚本与用例（`spike/e2e-simple/`）：`--ptx <file>` 走完整链路（lower → emit-text
→ rebuild-cubin → 驱动执行）；`--args` / `--expect` 给数值，`--min-insn N` 把容器撑大。

## 目录

```text
ctxas/
├── CMakeLists.txt / Makefile        构建与质量门入口（check = fmt+ccn+docs+build+test）
├── .clang-format / .clang-tidy      格式与静态检查（与 hacc 同风格）
├── .pre-commit-config.yaml          提交钩子：空白/大文件/私钥/markdown 行宽/project check
├── docs/
│   ├── TODO.md                      活清单与状态真相（基线 / 下一步 / 待决策）
│   ├── plan.md                      分期、门禁、风险、开放问题
│   ├── ARCHITECTURE.md              模块边界、依赖方向、数据模型、开放决策
│   └── rules.md                     校验规则表（R1/R2 已实现）
├── src/
│   ├── support/version             版本串（CMake 注入）
│   ├── ptx/source, ptx/token       读文件 → 行 → token 流（跨行安全）
│   ├── check/extern_func, arch     一条规则一个函数，只上抛 Diagnostic
│   ├── codegen/lower               PTX → Insn 序列：寄存器分配（线性扫描）、
│   │                               标签收集、分支偏移回填、谓词池
│   ├── codegen/inline_calls        设备调用**内联**（改 token 流；只吃直线 callee）
│   ├── codegen/device_call_abi     设备调用**真 ABI**（`%pinK` + `call.abi`/`ret.abi`）
│   ├── sass/instruction, encode     Insn ↔ 16 字节（编码）
│   ├── sass/parse                  SASS 文本 → Insn（含标签两遍回填）
│   ├── cubin/cubin_file, note       cubin 容器：ELF 段解析 / note 段
│   ├── cubin/nv_info, symtab        .nv.info（参数大小）/ 符号表
│   ├── cubin/writer                按我们的布局重打 cubin
│   └── cli/main                    参数解析 + 诊断打印 + 退出码
├── tests/
│   ├── unit/                       纯逻辑单测（数量见 tests/CMakeLists.txt）
│   ├── golden/sass/                指令文本 ↔ 字节的冻结快照（ptxas 实测 + 改字节验证）
│   ├── cases/                      PTX 用例（正例 = hacc 真实产物；见其 README）
│   ├── scripts/check_cli_diag.sh   CLI 断言：退出码 + 输出正则
│   └── support/check.hpp           极简单测宏（不引框架）
├── tools/check_markdown_width.py   文档行宽检查（挂进 check 与 pre-commit）
├── spike/                          探针：结论的证据，**刻意入库**（AGENTS 纪律 ⑦/⑧）
│   ├── ptxas-feasibility/          ptxas 角色 / LLVM 捷径 / cubin 结构
│   ├── cubin-s1/                   S1：自打包 cubin 的驱动接受度
│   ├── sass-s2/                    S2：SASS 字段布局差分（opcode/寄存器/立即数/LOP3 LUT）
│   ├── word3/                      word3 调度字：固定值是否可用（结论：可用）
│   ├── sass-golden/                ptxas 实测字节 → tests/golden/sass/（单测不调 nvcc）
│   ├── sass-mem/                   LDG/STG 字段定位（STG 与 LDG 的字段位置不同）
│   ├── e2e-simple/                 我们编的 .text 塞进真实容器、跑驱动（数值正确）
│   │                               （`run_e2e.py --ptx` = 完整链路 + 数值断言）
│   ├── call/                       device call 真 ABI 的规格与 e2e 用例
│   ├── call-params/                形参 >2 / `.b64` 形参 / `.b64` 返回值 / 嵌套 的 probe
│   ├── st-generic/                 generic store `st.u32` → `ST.E`（与 STG.E 只差 opcode 1）
│   ├── sass-regop/                 寄存器源编码 + round-trip 验证（编→nvdisasm 解）
│   ├── sass-pred/                  ISETP 比较码定位（含「改字节让 nvdisasm 判定」的手法）
│   ├── mb-branch/                  BRA 的谓词/偏移字段，以及为何要两遍改造
│   ├── m-c-minimal/                M2-c 的最小容器实验
│   ├── e2e-if/                     带 if 的 kernel 走完整链路（PTX → cubin → nvdisasm）
│   └── nv-info/                    .nv.info 格式探查（MAXREG 已定位，其余未解）
└── .github/workflows/ci.yml        CI（本仓不依赖 GPU/toolkit，故可跑全套）
```

## 依赖

| 依赖 | 用途 | 何时需要 |
| --- | --- | --- |
| C++20 编译器 + CMake ≥ 3.15 | 构建 ctxas 本体 | 总是 |
| python3 | 文档行宽检查 / 探针脚本 | `make check` / 探针 |
| `clang-format`、`lizard` | 格式与 CCN 门禁（缺失时跳过并提示） | `make check` |
| `clang-tidy` | 静态检查（缺失时跳过） | `make lint` |
| NVIDIA 驱动（`libcuda`） | e2e：真的 load + launch 产物 | 只有真机验证 |
| CUDA toolkit（`nvcc`/`nvdisasm`/`ptxas`） | **仅探针与交叉验证**，不是构建依赖 | 可选 |

**设计约束**：ctxas 本体**不依赖 CUDA toolkit**——这正是 M0/M1 存在的理由（见 plan §3 G1）。

## 已知边界

- 只支持 **hacc 产出的 PTX 子集**（不是通用 PTX 实现）；子集外应明确报错，不做「尽力猜」。
- 规则覆盖以 [docs/rules.md](docs/rules.md) 为准：**R1–R6 都已有实现**（`.extern .func` 未定义、
  `.target` 与 `--arch` 不一致、**未知指令名**（`spike/instruction-set/`）、**架构门槛**
  （`spike/feature-gates/`）、操作数签名（`spike/operand-arity/`）、地址空间）。
  多条诊断的输出顺序与退出码口径同样钉在 `docs/rules.md` 末节。
- **SASS 编码只覆盖实测过的指令**（见 `src/sass/instruction.hpp` 的 `Op`）：
  `nvdisasm` 只反汇编、不给 opcode 数值，每条新指令都得靠差分或改字节验证，未验的不猜。
- S1 结论只覆盖**空 kernel**；带参数 / shared / 多 kernel / `__launch_bounds__` 未验。
- **device call**：ABI 路径做 ≤8 个 `.b32`/`.b64` 形参、`.b64` 返回值、多 `.func`、前向声明、
  嵌套调用；超出（>8 形参、其它类型）**明确报错**。内联路径只吃直线 callee。
- `rebuild-cubin --funcs=` 的 callee 下标仍**假设只有一份 `.text.*`**（多 kernel 时会算错）。
- 模块级 `.nv.info` 只在 `--self-symtab` 时重写（否则是 SHT_NULL 占位——driver 不抱怨）。

## 文档索引

- [docs/TODO.md](docs/TODO.md) — **活清单**：当前基线、下一步、待决策（**进度只看这里**）
- [docs/plan.md](docs/plan.md) — 分期（M0–M3）、S1–S3 门禁、风险、开放问题
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — 模块边界、数据模型、Open Decisions
- [docs/rules.md](docs/rules.md) — 规则表与反向验证记录
- [docs/instruction-gaps.md](docs/instruction-gaps.md) — **`lower` 的指令缺口登记**（39 类，含 ISA 章节号）
- [spike/ptxas-feasibility/README.md](spike/ptxas-feasibility/README.md) — ptxas 可行性三条结论
- [spike/cubin-s1/README.md](spike/cubin-s1/README.md) — S1 结果矩阵 + 最小必需段集
- [spike/sass-s2/README.md](spike/sass-s2/README.md) — S2 字段布局 + 对 M-a 的判据
- [spike/word3/README.md](spike/word3/README.md) — word3 固定值验证（M-a 不必先做调度）
- [spike/sass-golden/README.md](spike/sass-golden/README.md) — golden 表怎么来的、比较口径
- [spike/sass-mem/README.md](spike/sass-mem/README.md) — 访存字段（含 STG/LDG 的非对称性）
- [spike/e2e-simple/README.md](spike/e2e-simple/README.md) — 自产 .text 的 e2e（含 700 陷阱与一次错误归因的更正）
- [spike/call/README.md](spike/call/README.md) — device call 真 ABI：CALL/RET 编码、形参/返回值/返回地址的号
- [spike/call-params/README.md](spike/call-params/README.md) — 形参 >2 放哪（ptxas 自己挑号，没有固定 ABI）
- [spike/st-generic/README.md](spike/st-generic/README.md) — `st.u32` → `ST.E`（与 `STG.E` 只差 opcode 1）
- [spike/sass-regop/README.md](spike/sass-regop/README.md) — 寄存器源编码 + round-trip 验证手段
- [spike/sass-pred/README.md](spike/sass-pred/README.md) — ISETP/谓词字段 + 控制流为何要独立立项
- [spike/mb-branch/README.md](spike/mb-branch/README.md) — BRA 编码（谓词 / 偏移 / 两遍改造）
- [spike/e2e-if/README.md](spike/e2e-if/README.md) — 带 if 的 kernel 端到端，含与 ptxas 的形态对照
- [docs/mb-gaps.md](docs/mb-gaps.md) — 指令编码缺口（setp / f32 / 容器打包等）与已解部分
- [docs/adding-an-instruction.md](docs/adding-an-instruction.md) — **加一条 SASS 指令的检查单**
  （改哪几个文件、怎么验、反向验证怎么做）
- [spike/nv-info/README.md](spike/nv-info/README.md) — .nv.info 格式（M-c 的前置）
- [AGENTS.md](AGENTS.md) · [CONTRIBUTING.md](CONTRIBUTING.md) · [SECURITY.md](SECURITY.md) ·
  [CHANGELOG.md](CHANGELOG.md)

## 许可证

**Apache License 2.0**（见 [LICENSE](LICENSE)，SPDX：`Apache-2.0`）。

**不含 LLVM exception**（与 `hacc` 的 `Apache-2.0 WITH LLVM-exception` 不同）：那条例外是为
「把本软件嵌进 Object 形式再分发」以及 GPL 混合场景准备的，而本仓**不链、不派生 LLVM 代码**，
纯 Apache-2.0 更贴实际。若将来并入 hacc、或需要与 LLVM 混合分发，需重新评估。

## 尚未完成

- ~~建仓决策~~：已 `git init` 并推到 `github.com:noisystreet/ctxas`（`main`）。
- ~~M0 的 R3 / R5 与 M1 接线~~：2026-12-12 完成 —— R3 白名单来自 98 个 hacc 产物的普查，
  R5 的 13 条门槛全部用 ptxas 实测，M1 在 hacc 侧接了 4 条产物 + 1 条负向注入。
- **逐条待办以 [docs/TODO.md](docs/TODO.md) 为准**（活清单）：当前在做的是
  `lower` 的指令覆盖（见 [docs/instruction-gaps.md](docs/instruction-gaps.md)）、
  多 `.text.*` 的符号/`.nv.info` 下标，以及 `hacc` 更多产物的 e2e。
