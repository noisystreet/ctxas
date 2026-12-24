# `lower` 指令缺口登记表（PTX → SASS）

> **状态**：2026-12 实测（`atom.*` 落地后）。数字由
> [`tests/scripts/lower_gaps.py`](../tests/scripts/lower_gaps.py) 产出（可重跑，§5）。
> 本文件回答「**缺哪些**」；「**能编过几个**」的门禁仍是
> `tests/scripts/lower_coverage.py --baseline 58` —— 那条才是门禁，本文件**不设基线**
> （每落地一条指令，这里的数字都会变）。
> 查语义用 **NVIDIA 官方《PTX ISA》9.5**（原文：
> <https://docs.nvidia.com/cuda/parallel-thread-execution/index.html>）。
> 本工作区有一份它的 Markdown 全文快照 `agent_space/ptx-isa-9.5.md`（**不在版本控制**）。

## 1. 一句话

85 个真 hacc 产物里 **58 个能 lower（68%）**、**27 个卡住**；这 27 个一共
**34 类**不支持的形态（**168 处**）：**结构性 6 类**（37 处、首错 3）+
**指令级 28 类**（131 处、首错 24）。

（上一版（`atom.*` 落地前）记的是 29 个卡住 / 34 类 / 221 处、56 个能 lower。
`atom.global.*` → ATOMG 把 4 个产物里的 56 处原子做掉之后是上面这组数，
覆盖率 56 → **58**；剩下的 1 处 atom 是 `e2e_atomics` 的 `temp`（**没有 `%` 前缀**，
块作用域 `.reg .s32 temp;`）—— 归到 §4 的 atom 那一行。）

⚠️ **分母里的一个噪声**：`hacc/build/tests/ctxas_negative_mnemonic.ptx` 是 hacc 的
**负向测试产物**（把 `ld.param.u64` 改成 `lld.param.u64`），**永远编不过**，却混在
`lower_coverage.py` 的 86 个分母里。剔掉它 → 真分母 **85**（即 §1 的数字）。
**待决定**：要不要把 `lower_coverage.py` 的分母也剔掉（剔了 `--baseline` 仍是 58，只是百分比变）。

## 2. 怎么读这张表

- **产物**：有多少个产物撞上这一类；**处**：共多少处语句（同产物多处重复计）。
- **首错**：这一类是几个产物的**第一条**错误 —— 就是 `lower_coverage.py` 的阻塞分布，
  「做完这一条能涨多少」看这一列。
- **标「级联」的**不是独立缺口：它是「替换语句再扫」的次生报错，修掉前置就消失。

## 3. 结构性缺口（6 类 / 37 处 / 首错 3）

| 缺口 | 形态（例） | 产物 | 处 | 首错 |
| --- | --- | --- | --- | --- |
| 16 位寄存器 `%rs<N>`（`.reg .b16`）未登记（级联） | `st.shared.u16  [%rd43], %rs1;` | 7 | 19 | 0 |
| device call ABI：外部函数（vprintf） | `st.param.b64  [param0+0], %rd6;` | 2 | 6 | 1 |
| device call ABI：callseq 没被改写（retval0 / callee 前缀寄存器） | `ld.param.b32  %r1, [retval0+0];` | 2 | 2 | 0 |
| 内联汇编块 `{ … }`（bar.red 三条内建） | `{ .reg .pred %hacc_p; setp.ne.b32 %hacc_p, %r2, 0; bar.red.popc.u32 %r` | 1 | 7 | 0 |
| `%SP`（栈指针的另一种名字） | `cvta.local.u64  %SP, %SPL;` | 1 | 2 | 1 |
| 动态 shared（`.extern .shared`） | `mov.u64  %rd6, s_dyn;` | 1 | 1 | 1 |

## 4. 指令级缺口（28 类 / 131 处 / 首错 24）

按「撞上的产物数」排；同数按处数。

| 缺口 | 形态（例） | 产物 | 处 | 首错 |
| --- | --- | --- | --- | --- |
| wmma（load / store / mma） | `wmma.load.a.sync.aligned.row.m16n16k16.f16  {%r1, %r2, %r3, %r4, %r5,` | 7 | 32 | 4 |
| cvt（f16 / 16 位 / u64 截断） | `cvt.u32.u64  %r5, %rd20;` | 5 | 11 | 3 |
| not.b32 / not.pred | `not.pred  %p5, %p4;` | 4 | 8 | 1 |
| ld.global.u64 / u16 / f64 | `ld.global.u16  %rs1, [%rd44];` | 3 | 17 | 3 |
| cp.async（ca / cg / commit_group / wait_group） | `cp.async.ca.shared.global [%rd7], [%rd8], 16;` | 2 | 8 | 2 |
| selp.s32 / u16 | `selp.u16  %rs1, 1, 0, %p6;` | 2 | 5 | 1 |
| setp.*.s64（立即数形态） | `setp.eq.b64  %p2, %rd16, 1;` | 2 | 3 | 0 |
| mul.lo.s64 | `mul.lo.s64  %rd9, %rd7, %rd8;` | 2 | 2 | 2 |
| sqrt.rn.f32 | `sqrt.rn.f32  %f2, %f1;` | 2 | 2 | 2 |
| shfl.sync（down / up / idx / bfly） | `shfl.sync.down.b32 %r5, %r4, 16, 31, -1;` | 1 | 9 | 0 |
| popc.b32 | `popc.b32  %r44, %r43;` | 1 | 5 | 0 |
| clz.b32 | `clz.b32  %r41, %r13;` | 1 | 4 | 0 |
| st.global.f64 | `st.global.f64  [%rd1], %fd1;` | 1 | 3 | 0 |
| membar.gl / cta / sys | `membar.gl;` | 1 | 3 | 1 |
| vote.sync（ballot / any / all） | `vote.sync.ballot.b32  %r22, %p2, -1;` | 1 | 3 | 0 |
| brev.b32 | `brev.b32  %r18, %r13;` | 1 | 2 | 0 |
| bar.warp.sync | `bar.warp.sync  -1;` | 1 | 2 | 1 |
| shl.b64 / b16 | `shl.b64  %rd44, %rd11, 2;` | 1 | 2 | 0 |
| ld.param.s32（64 位目的） | `ld.param.s32  %rd3, [k_param_1];` | 1 | 1 | 1 |
| and/or/xor.b64 | `and.b64   %rd16, %rd20, 1;` | 1 | 1 | 0 |
| trap | `trap; exit;` | 1 | 1 | 1 |
| neg.s32 | `neg.s32  temp, %r12;` | 1 | 1 | 1 |
| atom.*（inc/dec/add/or/and/xor/cas/exch/max/min） | `atom.global.add.u32  %r13, [%rd18], temp;` | 1 | 1 | 0 |
| ld.local.s8 / u8 | `ld.local.s8  %r39, [%rd3];` | 1 | 1 | 0 |
| mul.rn.f32 的立即数源 | `mul.rn.f32  %f3, %f2, 0f41200000;` | 1 | 1 | 0 |
| st.local.u8 / b16 | `st.local.b16  [%rd6], %rs1;` | 1 | 1 | 0 |
| mad.lo.s32 的「两个立即数」形态 | `mad.lo.s32  %r16, %r15, -1431655765, 715827882;` | 1 | 1 | 1 |
| activemask.b32 | `activemask.b32  %r25;` | 1 | 1 | 0 |

## 5. 怎么重跑

```bash
# 本文表里的数字（剔掉 hacc 的负向测试产物）
python3 tests/scripts/lower_gaps.py build/ctxas --exclude 'ctxas_negative_*'

# 连它一起算（= lower_coverage 的分母）
python3 tests/scripts/lower_gaps.py build/ctxas

# 门禁（只看第一条错误）
python3 tests/scripts/lower_coverage.py build/ctxas --baseline 56
```

`lower_gaps.py` 的扫法：把产物复制到临时文件，逐条把**报错那一行所在的整条语句**换成
`bar.sync 0;`（保持行数，行号不漂），再跑 `ctxas lower`，直到编过 —— 沿途每条报错都记下来。
它的 `classify()` 按**根因**归类（同一条指令的不同类型合一行），所以类别数是「要做的活」的量，
不是文案条数。`--json` 可以拿到逐类的产物清单。

⚠️ **2026-12 修过两处误归类**：① `未知参数` 原来一律记成「泛型 `ld.f32`」——
其实里面一半是 **device call ABI 的 callseq 没被改写**（`[retval0]` / callee 前缀寄存器
`%f1_rd1`），现在分开了；② `call.uni` / `st.param.b64` / `ld.param.s32` / `and.b64`
原来落到 `??`，现在各有名字。

## 6. 明确不做（不在这张表里）

- **PTX ISA 里 hacc 从不产的指令**（tex / surf / mbarrier / bulk async / tcgen05 / video…）——
  AGENTS 硬约束 2：只支持 hacc 会产出的子集，子集外**报错**，清单不登记它们。
- **hacc 已声明但 ctxas 只做了一半的形态**（例如 `cvt` 的舍入档、`ld.param` 的某些类型）不在此表。
- `lld.param.u64`：**不是真产物**（hacc 的负向测试注入的假助记符，ISA 里查不到）→ 不算缺口。

> 另记两条**编码已摸清、但本轮刻意没做**的（见 `spike/lowcost-batch/README.md`）：
> `membar.*`（opcode 0x7992、w2 = 0/0x2000/0x3000）与 `trap`（`BPT.TRAP 0x1`）——
> 都能编，但缺「能断言的数值 e2e」（`trap` 一跑就非法指令；`membar` 单线程下不可观测）。

## 7. 优先级（看「首错」+「只差这一类就通」）

「**只差这一类**」= 该产物除这一类外没有别的缺口，做完它直接 +N（数字可从 `--json` 复算）：

| 缺口 | 只差它 |
| --- | --- |
| wmma（load / store / mma） | +3 |
| cp.async（ca / cg / commit_group / wait_group） | +2 |
| sqrt.rn.f32 | +2 |
| mul.lo.s64 | +1 |
| membar.gl / cta / sys | +1 |
| `%SP`（栈指针的另一种名字） | +1 |
| trap | +1 |

**建议顺序**：~~① `atom.*`~~（**2026-12-24 已落地**：4 产物 / 56 处 → 只剩 1 处 `temp`）→
① `wmma` 族（7 产物 / 32 处，+3；要「4 个连续且对齐的寄存器组」，分配器现在没这个能力）→
② `cp.async`（2，hacc 侧 C16 已落地的内建，编不过就是回归面）→
③ `%rs<N>` 16 位寄存器（7 产物 19 处，级联缺口，做 `cvt.u16.*` 之后才出现）→
④ 其余小件（`not.b32` / `mul.lo.s64` / `selp.u16` / `ld.global.u16` …）逐条清扫。
⑤ **`atom.*` 尾巴**：剩下那 1 处是 `e2e_atomics` 的 `temp`（**裸名字寄存器**，块作用域
`.reg .s32 temp;`）—— 不是「缺指令」，`reg_of` 的 `split_vreg` 要求 `%` 前缀。
它前面还压着 `neg.s32`（同一产物），两条一起做才有 +1。
