# AGENTS.md（ctxas）

本文件只写**本仓特有**的约定。跨仓约定（谁消费谁、提交纪律、文档分工）见工作区根
[`../AGENTS.md`](../AGENTS.md)；计划与验收口径见 [`docs/plan.md`](docs/plan.md)。

> 状态提醒：**代码已落地**（`src/` 与 `tests/` 都在，`make check` 可跑），下面的
> 「命令」「目录」都**可用**。进度与测试计数**只看 [`docs/TODO.md`](docs/TODO.md)** ——
> 本文不记数字（记一份就多一个漂移源），也不要照着手抄一份过期的。

## Project Identity

- Project: `ctxas`（用户的命名；含义未展开，按「CTX 工具链的汇编/校验器」使用）
- Purpose: 占据 `ptxas` 在工具链里的位置 —— **PTX 校验（M0）+ 与 hacc 质量门接线（M1）+ cubin 打包（M2）**
- Tech stack: C++20、CMake ≥ 3.15、CTest、clang-format；**不链 EDG、不链 LLVM、不链 coolrt**
- Target platform: Linux（x86_64）；e2e 需要 NVIDIA 驱动（`libcuda`），**不需要 CUDA toolkit**
- 语言：文档 / 注释 / 提交信息用中文；标识符用英文

## Directory Overview

```text
ctxas/
├── docs/plan.md        计划、分期、门禁、风险、开放问题（唯一真相）
├── docs/rules.md       校验规则表（R1–R6）
├── docs/TODO.md        活清单：基线 / 下一步 / 已关闭
├── spike/              探针脚本 + 实测输出：**刻意入库**（见验证纪律 ⑦）
├── include/ctxas/      公开头（check / ptx / sass / codegen / cubin / support）
├── src/                check / ptx / sass / codegen / cubin / cli
├── tests/              unit（纯逻辑）/ cases（hacc 真实产物快照）/ golden / scripts / e2e
└── README.md / AGENTS.md
```

## Hard Constraints

1. **只吃文本 PTX。** 输入是 `hacc --emit=ptx` 的产物；ctxas **不认识 EDG 的 IL / AST**，
   也不 include EDG 或 LLVM 的头。反过来 hacc 不依赖 ctxas（ctxas 挂在质量门里，不挂在流水线里）。
   > 违反这条会把 ctxas 变成「hacc 的第二个后端」，从此被前端的每个改动拖着走。
2. **不承诺通用 PTX。** 只支持 hacc 会产出的子集。遇到子集外的输入要**明确报错**，
   不要「尽力猜」——猜错的代价是产出一个能加载但算错的 cubin。
3. **不伪造 ptxas。** `.note.nv.tkinfo` 里的工具名写 `ctxas`（S1 已实测驱动不校验该串）。
   如实署名既是诚实要求，也让「cubin 出自谁手」可追溯。
4. **产物可复现**：相同输入 + 相同选项 → 相同字节。
5. **禁止把未验证的驱动行为写成约定。** 凡是「驱动会这样处理」的判断，必须能指到
   `spike/` 里的实测输出；否则写成待验项。
6. **不 vendor 第三方代码**（尤其社区逆向出来的 SASS 编码表）：要么自己测出来并记录过程，
   要么明确标注来源与许可证后再决定。
7. Security red lines：不提交密钥 / 证书 / 私有串；不绕过输入校验。

## 验证纪律（本仓最容易松的地方，逐条给原因）

① **双档断言**：诊断类功能要同时断「文案」与「位置」（`<file>:<line>`）；
cubin 类功能要同时断「**能 load**」与「**能 launch**」——
S1 实测：清空 `.nv.constant0.<k>` 后 `cuModuleLoadData` 仍返回 0，直到 `cuLaunchKernel` 才报 701。

② **反向验证三步，写完断言必须做一遍**：注入一处会改变行为的改动 → 确认变红且指向预期位置 →
回滚确认全绿。只做 1 和 3 等于不知道断言是否有效。

③ **用例必须是 hacc 的真实产物快照**，不许手写「理想 PTX」。手写样例测的是我们的想象，
不是编译器实际吐出来的东西（hacc 侧历史上多次因此假绿）。

④ **改解析器 / 规则后必须整组重跑**。`ctest -R <单条>` 读的可能是上一轮的产物
——hacc 侧为此踩过坑：只跑形态断言、读旧 PTX、断言假绿。

⑤ **CCN ≤ 10、函数 ≤ 200 行**，走 lizard 门禁，**不设豁免清单**（与 hacc 同口径：
超标就抽函数 / 查表分派，不加白名单）。

⑥ **零 SKIP 才能说「过」**。`make check` 允许 SKIP（无卡机器必须能跑），
发布/复验用严格模式；读结论要看 SKIP 计数，不能只看绿字。

⑦ **`spike/` 刻意入库**（与 hacc 把材料放 `build/spike_*` 的惯例不同）。理由：
这里的探针不是一次性草稿，而是**结论的证据**，要能被别人 `run.sh` 重跑复核。
新增探针时同时写：脚本 + 实测输出快照 + README（结论 / 未验项）。

⑧ **材料三分法**（别把三类混在一起）：

| 类别 | 位置 | 入库 | 判据 |
| --- | --- | --- | --- |
| 结论证据 | `spike/<topic>/` | ✅ | 纯文本、脚本能重跑、README 写了结论与未验项 —— 删了就没法复核的那部分 |
| 临时探索 | `build/`（gitignore） | ❌ | 生成物（`.cubin` / `.ptx` / `.o`）、失败尝试、一次性 dump |
| 大体积外置材料 | `../agent_space/ctxas-*/` | 非 git | 几百 MB 级（EDG 导出、trace、抓包）；**结论必须回写仓内 `spike/` 或 `docs/`** |

> 两条禁令：① **不要在仓内建 `agent_space/` 子目录** —— 工作区根已有同名目录（非 git 仓），
> 同名不同物就是漂移源；② **不要把结论证据只放在 `agent_space/`** —— 那里不在版本控制下，
> 建仓后 clone 不到，等于「结论不可验」（hacc 的 `build/spike_*` 指针已大面积失效，就是前车之鉴）。

## Required Commands（提交前必跑 `make check`）

```bash
make fmt          # clang-format
make fmt-check    # CI 用；未格式化即失败
make ccn          # lizard 门禁（CCN<=10 / 函数<=200）
make build        # cmake -S . -B build && cmake --build build -j
make test         # ctest --test-dir build --output-on-failure
make check        # fmt-check + ccn + build + test（提交前必跑）
make check-strict # 同上，但 SKIP 即失败（有卡机器 / 发布前）
```

现存可跑（都不需要构建）：

```bash
sh spike/ptxas-feasibility/run.sh                     # ptxas 角色 / LLVM 捷径 / cubin 结构
cd spike/cubin-s1 && python3 s1.py empty.cubin        # S1：自打包 cubin 的驱动接受度
```

## Coding Rules

- C++20；优先 RAII；固定宽度整型；避免隐式窄化。
- 命名：仓内符号前缀 `ctxas` / 命名空间 `ctxas::`；对外 CLI 名 `ctxas`。
- **诊断面向使用者的编译期问题**：含阶段、`<file>:<line>`、成因，不直接抛内部结构体字段名。
- **一条规则一个函数**（`check/` 下），便于单独测与单独反向验证；规则表与 `docs/rules.md` 一一对应。
- 解析器与规则**不共享全局状态**：`ParseResult` 显式传入，便于 fuzz / 单测。
- 十六进制 / 位域常量必须注明来源（`spike/` 的哪份输出）或标注「实测推断」。
- **SASS 编码表**（M2 起）单独成文件，每条指令注明「实测方式」（差分 / 反汇编对照 / 社区表+许可证）。

## Documentation Rules

单一真相分配（别在两处写同一件事）：

| 想查什么 | 去哪 |
| --- | --- |
| 目标、分期、门禁、风险、开放问题 | `docs/plan.md` |
| 规则清单与正/负用例 | `docs/rules.md`（M0 起） |
| 探针结论与未验项 | `spike/*/README.md` |
| 本仓协作约定 | 本文件 |
| 跨仓纪律 / 踩坑 / 实测结论 | `../agent_space/s2-handoff.md` |
| hacc 侧对 cubin 的诉求 | `../hacc/docs/TODO.md`（本文不复制） |

- 用户可见变更 → `CHANGELOG.md`（**建仓时创建**）。
- 结论性内容（spike 结果、驱动行为）**必须留可复现路径**，不能只写结论。

## Workflow Conventions

- 本仓是 **git 仓**（分支 `main`）；**未经明确要求不 push、不建 PR**。
- Conventional Commits（`feat(ptx): …` / `fix(elf): …` / `docs(plan): …`），正文中文。
- `pre-commit install` **已在本仓装好**（`.git/hooks/pre-commit`，属本地文件、不入库）：
  提交时自动跑「空白 / 大文件 / 私钥 / markdown 行宽 / `make check` / `ccn`」。
  **不要用 `--no-verify` 绕过** —— 门禁是唯一防线（hacc 有先例：绕过它把「ptxas 不在 PATH」
  造成的假绿带进了提交）。
- 禁止破坏性 git 操作（`reset --hard`、`checkout --`、强制推送）。
- 新增源文件先 `clang-format -i`。

## 与其它仓的边界

| 仓 | 关系 | 允许的接触面 |
| --- | --- | --- |
| `hacc` | **上游**（提供 PTX） | 只读它的 `.ptx` 产物；M1 时在它的 `tests/CMakeLists.txt` 加 `hacc_add_ctxas_test()`，**不改它的 `src/`** |
| `coolruntime` | **无关**（不链） | e2e 里可以 `dlopen("libcuda.so.1")` 直接验产物，**不经 coolrt** |
| `coblas` | 无关 | — |

改动若越界（比如为了省事去改 hacc 的翻译层），先停下来说明理由——那属于「另开一个功能」，
不属于「ctxas 实现细节」。
