# ctxas

> ⚠️ **学习 / 研究性质的项目，不是生产级软件。**
>
> - **目的**：搞清楚 PTX → SASS → cubin 这条链怎么走通，以及每一步的编码细节。
>   结论都留在 `spike/`，各带复现脚本与实测输出。
> - **不用于生产**：没经过真实负载、边界条件、并发、长时间运行的检验。
>   已知缺口见 `docs/TODO.md` 与 `docs/mb-gaps.md`。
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

## 状态（2026-12-09）

**M0 已起步**：工程骨架 + token 流 + 两条规则可用。尚无 cubin 产出。

| 期 | 内容 | 状态 |
| --- | --- | --- |
| M0 | PTX 解析 + 语义校验 | 🟡 骨架 + **R1/R2 已实现**；R3–R6 待做（见 `docs/rules.md`） |
| M1 | 与 hacc 质量门接线（`ptxas` 降级为可选交叉验证） | ⬜ 未开工 |
| M2 | cubin 产出 | 🟢 S1+S2 通过；🟢 **M-a 编码器 + e2e 通过**（自产 .text 能跑出 42）；缺 PTX 前端 / 寄存器分配 / 自产容器 |
| M3 | 借驱动 JIT + 缓存（离线 / 低时延） | ⬜ 与 M2 互斥，暂不做 |

已核过的事实（都有脚本 + 实测输出，见 [`spike/`](spike/)）：

- 本工具链**运行链路不经过 `ptxas`**：hacc 只产 PTX，coolrt 用 `cuModuleLoadData` 让驱动 JIT；
  `ptxas` 只出现在 hacc 质量门的 4 条兜底测试里。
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
```

退出码：`0` 通过 / `1` 有诊断 / `2` 用法或 IO 错误。

探针（不需要构建，但可能用到 nvcc/ptxas 做对照）：

```bash
sh spike/ptxas-feasibility/run.sh              # ptxas 角色 / LLVM 捷径 / cubin 结构
cd spike/cubin-s1 && python3 s1.py empty.cubin # S1：自打包 cubin 的驱动接受度（需卡）
```

## 目录

```text
ctxas/
├── CMakeLists.txt / Makefile        构建与质量门入口（check = fmt+ccn+docs+build+test）
├── .clang-format / .clang-tidy      格式与静态检查（与 hacc 同风格）
├── .pre-commit-config.yaml          提交钩子：空白/大文件/私钥/markdown 行宽/project check
├── docs/
│   ├── plan.md                      分期、门禁、风险、开放问题（唯一真相）
│   ├── ARCHITECTURE.md              模块边界、依赖方向、数据模型、开放决策
│   └── rules.md                     校验规则表（R1/R2 已实现）
├── src/
│   ├── support/version             版本串（CMake 注入）
│   ├── ptx/source, ptx/token       读文件 → 行 → token 流（跨行安全）
│   ├── check/extern_func, arch     一条规则一个函数，只上抛 Diagnostic
│   └── cli/main                    参数解析 + 诊断打印 + 退出码
├── tests/
│   ├── unit/                       纯逻辑单测（4 个）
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
│   ├── sass-regop/                 寄存器源编码 + round-trip 验证（编→nvdisasm 解）
│   ├── sass-pred/                  ISETP/谓词字段定位（第一轮，未做编码器）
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
- 规则目前只有 **R1（`.extern .func` 未定义）/ R2（`.target` 与 `--arch` 不一致）**；
  指令名、操作数、架构门槛、地址空间等规则待做。
- **SASS 指令编码尚未解决**（S2）：`nvdisasm` 只反汇编、不给 opcode 数值。
- S1 结论只覆盖**空 kernel**；带参数 / shared / 多 kernel / `__launch_bounds__` 未验。

## 文档索引

- [docs/plan.md](docs/plan.md) — 分期（M0–M3）、S1–S3 门禁、风险、开放问题
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — 模块边界、数据模型、Open Decisions
- [docs/rules.md](docs/rules.md) — 规则表与反向验证记录
- [spike/ptxas-feasibility/README.md](spike/ptxas-feasibility/README.md) — ptxas 可行性三条结论
- [spike/cubin-s1/README.md](spike/cubin-s1/README.md) — S1 结果矩阵 + 最小必需段集
- [spike/sass-s2/README.md](spike/sass-s2/README.md) — S2 字段布局 + 对 M-a 的判据
- [spike/word3/README.md](spike/word3/README.md) — word3 固定值验证（M-a 不必先做调度）
- [spike/sass-golden/README.md](spike/sass-golden/README.md) — golden 表怎么来的、比较口径
- [spike/sass-mem/README.md](spike/sass-mem/README.md) — 访存字段（含 STG/LDG 的非对称性）
- [spike/e2e-simple/README.md](spike/e2e-simple/README.md) — 自产 .text 的 e2e（含 700 陷阱与一次错误归因的更正）
- [spike/sass-regop/README.md](spike/sass-regop/README.md) — 寄存器源编码 + round-trip 验证手段
- [spike/sass-pred/README.md](spike/sass-pred/README.md) — ISETP/谓词字段 + 控制流为何要独立立项
- [spike/nv-info/README.md](spike/nv-info/README.md) — .nv.info 格式（M-c 的前置）
- [AGENTS.md](AGENTS.md) · [CONTRIBUTING.md](CONTRIBUTING.md) · [SECURITY.md](SECURITY.md) ·
  [CHANGELOG.md](CHANGELOG.md)

## 许可证

**Apache License 2.0**（见 [LICENSE](LICENSE)，SPDX：`Apache-2.0`）。

**不含 LLVM exception**（与 `hacc` 的 `Apache-2.0 WITH LLVM-exception` 不同）：那条例外是为
「把本软件嵌进 Object 形式再分发」以及 GPL 混合场景准备的，而本仓**不链、不派生 LLVM 代码**，
纯 Apache-2.0 更贴实际。若将来并入 hacc、或需要与 LLVM 混合分发，需重新评估。

## 尚未完成

- **建仓决策**（独立 git 仓 / 并入 `hacc/tools/`）——当前 `ctxas/` 尚未 `git init`。
- 规则 R3–R6、M1 的 `hacc_add_ctxas_test()` 钩子、S2 差分实验、fuzz 加固。
  完整清单见 [docs/plan.md §11](docs/plan.md) 与 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) 的 Open Decisions。
