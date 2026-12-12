# Architecture

本文只写**模块边界与依赖方向**、数据模型、开放决策。分期、门禁、风险见
[docs/plan.md](plan.md)（唯一真相），协作约定见 [AGENTS.md](../AGENTS.md)。

## Purpose

把 PTX 从「只能交给外部 `ptxas` 才能验证」的产物，变成工具链自己能读、能查、能锁的中间表示；
进一步（M2）产出可被驱动加载的 cubin。服务对象是 hacc（上游产物）与将来需要离线分发 cubin 的下游。

## Goals

- 不依赖 CUDA toolkit 也能做 PTX 语义校验（M0/M1）。
- cubin 产出（M2，已过 S1/S2 门禁；**S3 性能未做**，见 `docs/TODO.md`「待决策」）。
- 诊断带 `<file>:<line>`，能被脚本稳定断言。

## Non-Goals

通用 PTX 汇编器、SASS 反汇编/优化器、fatbin/分离编译、与 `ptxas` 性能对齐。
完整列表见 [docs/plan.md §4](plan.md)。

## System Overview

```text
        ┌──────────────┐
 PTX →  │ ptx/source   │ 读文件 → SourceLine（保行号，供诊断）
 (.ptx) └──────┬───────┘
                v
        ┌──────────────┐
        │ ptx/token    │ 去注释 → Token{text,line}（跨行安全）
        └──────┬───────┘
                v
        ┌──────────────────────┐
        │ check/*（一条规则一函数）│ → Diagnostic{line,message}
        └──────┬───────────────┘
                v
        ┌──────────────┐
        │ cli/main     │ 参数解析 + 输出 `ctxas: <file>:<line>: <msg>`；退出码 0/1/2
        └──────────────┘

M2（已落地）：codegen/lower（PTX → Insn）→ sass/（编码 / 解码）→ cubin/（ELF 打包）→ cli
```

## Module Boundaries

| 模块 | 职责 | 可依赖 |
| --- | --- | --- |
| `support/` | 版本串等无依赖小工具 | 无（最底层） |
| `ptx/` | 源文件按行读取、token 流 | `support/` |
| `check/` | 语义规则，一条规则一个函数 | `ptx/`、`support/` |
| `cli/` | 参数解析、诊断打印、退出码 | `check/`、`ptx/`、`support/` |
| `codegen/`（已实现） | PTX 语句 → `Insn` 序列（寄存器分配 / 标签偏移回填 / 谓词池） | `ptx/`、`sass/` |
| `sass/`（已实现） | SASS 指令编码表 + 编解码器 | `ptx/` |
| `cubin/`（已实现） | cubin 段布局、ELF/符号表/note/`.nv.info` 生成与打包 | `sass/` |

**禁止反向依赖**：`ptx/` 不得 include `check/`；`check/` 不得 include `cli/`。
规则函数不得直接 `printf`——诊断一律以返回值上抛，由 `cli/` 统一打印（否则无法单测）。

## Data Model

- `SourceLine{number, text}`：一行的原文 + 1-based 行号。**保留行**只为了诊断定位，不参与语法分析。
- `Token{text, line}`：语法与规则的唯一输入。注释被丢弃，结构字符（`,` `()` `{}` `[]`、`;`）单独成 token。
- `Diagnostic{line, message}`：`line = 0` 表示与具体行无关（例如「缺少 `.target`」）。

序列化/兼容性：无持久化格式；cubin 产物的兼容性由 `.version` / `.target` 显式声明。

## Configuration

优先级（当前只有 CLI）：

1. 命令行参数（`--arch=sm_XY`）
2. 环境变量（暂无）
3. 配置文件（暂无）
4. 默认值（`arch` 空 = 不比对，只要求存在 `.target`）

不引入配置文件是刻意的：编译器工具链的参数必须显式、可复现。

## Security Notes

- **信任边界**：PTX 输入视为不可信（可能来自任意编译器）。解析器只做单向前进，不回退、不递归下降。
- 敏感数据：无（不处理凭据、不联网）。
- 产物：cubin 会被驱动加载，编码错误可能造成 GPU 侧异常；M2 起每条指令必须与 `nvdisasm` 对得上。

## Open Decisions

| 决策 | 选项 | 负责人 | 期限 |
| --- | --- | --- | --- |
| ~~**许可证**~~ | ✅ **已定：Apache-2.0**（不含 LLVM exception；不链 LLVM，理由见 README「许可证」） | 用户 | 已定（2026-12-09） |
| ~~**是否独立 git 仓**~~ | ✅ **已定：独立仓**（`github.com:noisystreet/ctxas`） | 用户 | 已定（2026-12-10） |
| ~~**SASS 编码来源**~~ | ✅ **已定：自测差分表**（不抄社区表；每条编码注明实测方式） | 用户 | 已定（2026-12-09） |
| **M2 性能目标** | 与 `ptxas -O3` 对齐 / 只求能跑（教学用） | 用户 | **S3 未做，仍未决** |
| **fuzz 加固** | 现在做 / 等规则变多再做 | 维护者 | 未决（规则变多后再做） |
