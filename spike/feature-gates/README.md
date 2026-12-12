# 架构门槛：每条指令要求的最低 `.target`

R5（架构门槛）的表**只能**从这里来 —— 版本号凭印象写，就会误杀或漏报。

## 跑法

```bash
python3 probe_gates.py        # 需要 /usr/local/cuda/bin/ptxas
```

输出快照：[`gates.txt`](gates.txt)（ptxas 13.4，2026-12-12 实测）。

## 为什么能用 ptxas 测**老**架构

`ptxas -arch=sm_XX` 的 `XX` 只接受它自己支持的编译目标（**CUDA 13.4 是 sm_75 起**），
所以直接 `-arch=sm_60` 会报 `Value 'sm_60' is not defined for option 'gpu-name'`。

但**门槛判定走的是文件里的 `.target`，不是 `-arch`** —— 这是实测出来的关键事实：

```
.target sm_75 + cp.async   --arch=sm_80  -->  Feature 'cp.async' requires .target sm_80 or higher
```

于是只要固定 `-arch=sm_89`（能编译），把 `.target` 从 sm_20 往上逐个试，
就能测出「哪一档开始接受」。`.version` 要跟着 `.target` 走（实测 `.version 8.0` +
`.target sm_20` 也能过，所以脚本对该 arch 取「能编译空 kernel 的最高 `.version`」）。

## 结论（13 条门槛 + 若干「无门槛」）

| 指令（前缀） | 最低 target | ptxas 文案 |
| --- | --- | --- |
| `shf.l.wrap` / `shf.r.wrap` | sm_32 | `requires .target sm_32` |
| `atom.global.{max,min}.{u64,s64}` | sm_32 | `requires .target sm_32` |
| `atom.global.add.f64` | sm_60 | `requires .target sm_60` |
| `cp.async`（ca/cg/commit_group/wait_group） | sm_80 | `requires .target sm_80` |
| `activemask` / `vote.sync.*` / `shfl.sync.*` | sm_30 | `requires .target sm_30` |
| `ld.global.nc` | sm_32 | `requires .target sm_32` |
| `wmma.*`（load a/b/c） | sm_70 | `requires .target sm_70` |

**ptxas 层没有门槛的**（sm_20 就接受，别写进规则）：`bar.red.*`、`bar.sync`、
`atom.global.cas.b32`、`atom.global.inc.u32`、`atom.global.add.u64`、`prmt`、`brev`、
`popc`、`clz`、`cvt.rn.f16.f32`、`fma.rn.f32`、`mul.wide.s32`、`mad.lo.s32`、`sub.s64`、
`membar.gl`、`trap`。

## 二条必须记住的

1. **这是「ptxas 汇编门槛」，不是「硬件语义门槛」**。`bar.red.*` 在 ptxas 层没有门槛，
   但低 arch 上它会被展开成 CAS 重试循环；`vote.sync` 在 sm_30 就被接受，是因为 ptxas
   会合成。所以：**别把这张表当成「这条指令在 sm_XX 上高效」的依据**。
   （plan 早期写的「`bar.red` ≥ sm_80」在 ptxas 层不成立，已订正。）
2. **同族指令共用一档**（`atom.global.{max,min}.{u64,s64}` / `cp.async.*` /
   `vote.sync.*` / `shfl.sync.*` / `wmma.load.*` 都实测过），所以规则表按前缀收，
   不逐条枚举。

## 已知边界

- `-arch` 与 `.target` 差异过大时 ptxas 会拒绝（`sm_90` 就是这种情况：`.target sm_90` +
  `-arch=sm_89` 连空 kernel 都编不过），所以本次没测到 sm_90 档。对我们无影响 ——
  关心的门槛都 ≤ sm_80。
- 表只覆盖 hacc 会产出的指令。hacc 新增能力后要补测：加进 `FEATURES`、重跑、扩规则表。
- `wmma.mma` 的完整操作数形态没有单独测（用 `wmma.load.a/c` 代表 `wmma` 族，
  两者都是 sm_70）；要更强的证据就补一条 `wmma.mma` 模板。
