# `lower` 指令缺口登记表（PTX → SASS）

> **状态**：2026-12-22 实测。数字由 [`tests/scripts/lower_gaps.py`](../tests/scripts/lower_gaps.py) 产出
> （可重跑，§5）。
> 本文件回答「**缺哪些**」；「**能编过几个**」的门禁仍是
> `tests/scripts/lower_coverage.py --baseline 50` —— 那条才是门禁，本文件**不设基线**
> （每落地一条指令，这里的数字都会变）。
> 查语义用 **NVIDIA 官方《PTX ISA》9.5**（原文：
> <https://docs.nvidia.com/cuda/parallel-thread-execution/index.html>）。
> 本工作区有一份它的 Markdown 全文快照 `agent_space/ptx-isa-9.5.md`（**不在版本控制**，
> 2026-12-19 抓取）—— 表里的「ISA §」两边**章节号一致**（快照就是官方单页正文转的）。

## 1. 一句话

85 个真 hacc 产物里 **50 个能 lower（59%）**、**35 个卡住**；这 35 个一共
**39 类**不支持的形态（**300 处**）：**结构性 9 类**（57 处、首错 9）+
**指令级 30 类**（243 处、首错 26）。
（2026-12-22 ⑥ 做完「`mov.u64 %rd, g_*`」之后从 333 处 → 300 处；覆盖率没动（首错只是下移到
`atom.global`）。）

⚠️ **分母里的一个噪声**：`hacc/build/tests/ctxas_negative_mnemonic.ptx` 是 hacc 的
**负向测试产物**（`check_ctxas_negative.sh` 把 `ld.param.u64` 改写成 `lld.param.u64`），
**永远编不过**，却混在 `lower_coverage.py` 的 86 个分母里。剔掉它 → 真分母 **85**（上段数字）。
含它 → 86 / 36 卡住 / **40 类** / 346 处（多的一条是 `lld.param.u64`，它只是同一份
`e2e_cp_async.ptx` 的改写）。
**待决定**：要不要把 `lower_coverage.py` 的分母也剔掉（剔了 `--baseline` 仍是 50，但百分比变）。

## 2. 怎么读这张表

- **产物**：有多少个产物撞上这一类；**处**：共多少处语句（同产物多处重复计）。
- **首错**：这一类是几个产物的**第一条**错误 —— 就是 `lower_coverage.py` 的阻塞分布，
  「做完这一条能涨多少」看这一列。
- **ISA §**：NVIDIA 官方《PTX ISA》9.5 的章节号（`9.7.x.y` 是 `9.7. Instructions` 的子节）；
  线上文档与本地快照 `agent_space/ptx-isa-9.5.md` 编号一致，按号即可查。
- 标**级联**的不是独立缺口：它是「替换语句再扫」的次生报错，修掉前置就消失。

## 3. 结构性缺口（9 类 / 90 处 / 首错 13）

| 缺口 | 形态（例） | 产物 | 处 | 首错 | 归到哪 |
| --- | --- | --- | --- | --- | --- |
| 全局符号做地址（**只剩直接符号形态**） | `ld.global.u32 %r, [g_cnt];`、`st.global.u32 [g_cnt], %r` | 5 | 32 | 2 | `mov.u64 %rd, g_*` 2026-12-22 已做（走 `c[0x4]`）；剩下的「符号直接做地址」要先生成一条地址（temp vreg）再访存 —— 未做 |
| `.const` 符号做地址 | `ld.const.f32 %f2, [c_scale];`（报「未知参数」） | 1 | 1 | 1 | 同上（常量 bank；`ld.const` 归 ISA §9.7.10.8） |
| 动态 shared（`.extern .shared`） | `mov.u64 %rd6, s_dyn;` | 1 | 1 | 1 | ptxas 走 uniform register（`ULDC UR4, c[0x0][0x160]` + `STS [UR4]`，见 `spike/shared-symbol/`）；ctxas 没有 uniform 通路 |
| device call ABI：外部函数 | `call.uni (retval0), vprintf, (…)` | 2 | 2 | 2 | **TODO ④**：`CALL.REL.NOINC` + param bank + `RET` + cubin 多 `.text`（ISA §9.7.14.5） |
| device call ABI：递归 / shapes | 实参 `paramN` 没有 `st.param` 赋值 | 2 | 2 | 2 | 同上 —— PTX 级内联救不了递归 |
| 内联汇编块 `{ … }` | `{ .reg .pred %hacc_p; setp.ne.b32 …; bar.red.popc.u32 … }` | 1 | 7 | 0 | hacc 的 `__syncthreads_{count,and,or}` 走内联汇编；**`bar.red.*`** 没 SASS 编码，块的 `.reg` 也不支持（ISA §9.7.15.1） |
| `%SP`（栈指针的另一种名字） | `cvta.local.u64 %SP, %SPL;` + `add.u64 %rd10, %SP, 12;` | 1 | 2 | 1 | `%SPL` 已做（2026-12-19），`%SP` 是第二套名字 —— 当别名之前**先实测**两者关系 |
| 泛型 `ld.f32`（没写地址空间） | `ld.f32 %f2, [%rd14];`（报「未知参数」） | 1 | 1 | 0 | 无空间修饰的 `ld` 是 generic 访问；ctxas 只认 `ld.param` + 具体空间（ISA §9.7.10.8） |
| 16 位寄存器 `%rs<N>`（`.reg .b16`）未登记 | `st.local.u8 [%rd3], %rs1;` → 「未声明的虚拟寄存器」 | 2 | 9 | 0 | **级联**：`cvt.u16.u32` 之类做完才会出现 `%rs` 寄存器 |

## 4. 指令级缺口（30 类 / 243 处 / 首错 22）

按「撞上的产物数」排；同数按处数。

| 缺口 | 形态（例） | 产物 | 处 | 首错 | ISA § |
| --- | --- | --- | --- | --- | --- |
| `wmma`（load / store / mma） | `wmma.load.a.sync.aligned.row.m16n16k16.f16 {…}, [%rd]`；`wmma.mma…`；`wmma.store.d…` | 7 | 32 | 4 | §9.7.16.4.3 / .4 / .5 |
| `ld.shared.f32` / `.v4.f32` | `ld.shared.v4.f32 {%f1,…}, [%rd7];`（只做了 `.u32`） | 6 | 16 | 0 | §9.7.10.8 |
| `st.shared.u16` / `.b16` / `.f32` | `st.shared.f32 [%rd17], %f1;`（只做了 `.u32`） | 6 | 11 | 1 | §9.7.10.11 |
| `atom.*` | `atom.global.inc.u32 %r2, [%rd3], 100000;`、`atom.global.add.f64`、`cas.b64`、`max/min.u64/s64`、`exch/xor/and/or` | 4 | 56 | 0 | §9.7.15.5 |
| `cvt`（f16 / 16 位 / u64 截断） | `cvt.rn.f16.f32`、`cvt.u16.u32`、`cvt.u32.u16`、`cvt.u32.u64`、`cvt.f32.f16` | 4 | 10 | 3 | §9.7.10.24 |
| `ld.global.u64` / `.u16` / `.f64` | `ld.global.u16 %rs1, [%rd44];` | 3 | 17 | 2 | §9.7.10.8 |
| `not.b32` / `not.pred` | `not.b32 %r3, %r2;` | 3 | 7 | 1 | §9.7.9.4 |
| `mov.f32`（立即数 / 寄存器） | `mov.f32 %f21, 0f00000000;`、`mov.f32 %f78, %f77;` | 2 | 34 | 1 | §9.7.10.3 / .4 |
| `cp.async` | `cp.async.ca.shared.global [%rd7], [%rd8], 16;`、`cp.async.cg…`、`commit_group`、`wait_group` | 2 | 8 | 2 | §9.7.10.28.3.1–.3 |
| `selp.s32` / `selp.u16` | `selp.u16 %rs1, 1, 0, %p6;` | 2 | 5 | 1 | §9.7.7.3 |
| `sqrt.rn.f32` | `sqrt.rn.f32 %f2, %f1;` | 2 | 2 | 2 | §9.7.3.15 |
| `shfl.sync`（down / up / idx / bfly） | `shfl.sync.down.b32 %r5, %r4, 16, 31, -1;` | 1 | 9 | 0 | §9.7.10.6 |
| `popc.b32` | `popc.b32 %r44, %r43;` | 1 | 5 | 0 | §9.7.1.15 |
| `clz.b32` | `clz.b32 %r41, %r13;` | 1 | 4 | 0 | §9.7.1.16 |
| `st.global.f64` | `st.global.f64 [%rd1], %fd1;` | 1 | 3 | 0 | §9.7.10.11 |
| `membar.gl` / `.cta` / `.sys` | `membar.gl;` | 1 | 3 | 0 | §9.7.15.4 |
| `vote.sync`（ballot / any / all） | `vote.sync.ballot.b32 %r22, %p2, -1;` | 1 | 3 | 0 | §9.7.15.10 |
| `brev.b32` | `brev.b32 %r18, %r13;` | 1 | 2 | 0 | §9.7.1.19 |
| `ld.global.nc.u32` / `.f32` | `ld.global.nc.f32 %f1, [%rd11];` | 1 | 2 | 1 | §9.7.10.9 |
| `bar.warp.sync` | `bar.warp.sync -1;` | 1 | 2 | 1 | §9.7.15.2 |
| `setp.*.s64`（**立即数**形态） | `setp.gt.s64 %p3, %rd11, 255;`（寄存器形态已做） | 1 | 2 | 0 | §9.7.7.2 |
| `shl.b64` / `.b16` | `shl.b64 %rd44, %rd11, 2;` | 1 | 2 | 0 | §9.7.9.8 |
| `mul.lo.s64` | `mul.lo.s64 %rd9, %rd7, %rd8;` | 1 | 1 | 1 | §9.7.1.3 |
| `trap` | `trap; exit;` | 1 | 1 | 1 | §9.7.21.4 |
| `neg.s32` | `neg.s32 temp, %r12;`（只做了 `neg.s64`） | 1 | 1 | 0 | §9.7.1.12 |
| `ld.local.s8` / `.u8` | `ld.local.s8 %r39, [%rd3];` | 1 | 1 | 0 | §9.7.10.8 |
| `mul.rn.f32` 的**立即数源** | `mul.rn.f32 %f3, %f2, 0f41200000;` | 1 | 1 | 0 | §9.7.3.5 |
| `st.local.u8` / `.b16` | `st.local.b16 [%rd6], %rs1;` | 1 | 1 | 0 | §9.7.10.11 |
| `mad.lo.s32` 的「两个立即数」 | `mad.lo.s32 %r16, %r15, -1431655765, 715827882;` | 1 | 1 | 1 | §9.7.1.4 |
| `activemask.b32` | `activemask.b32 %r25;` | 1 | 1 | 0 | §9.7.15.12 |

## 5. 怎么重跑

```bash
# 本文表里的数字（剔掉 hacc 的负向测试产物）→ 39 类 / 333 处 / 首错 35
python3 tests/scripts/lower_gaps.py build/ctxas --exclude 'ctxas_negative_*'

# 连它一起算（= lower_coverage 的分母）→ 40 类 / 346 处 / 首错 36
python3 tests/scripts/lower_gaps.py build/ctxas

# 门禁（只看第一条错误）
python3 tests/scripts/lower_coverage.py build/ctxas --baseline 50
```

`lower_gaps.py` 的扫法：把产物复制到临时文件，逐条把**报错那一行所在的整条语句**换成
`bar.sync 0;`（保持行数，行号不漂），再跑 `ctxas lower`，直到编过 —— 沿途每条报错都记下来。
它的 `classify()` 按**根因**归类（同一条指令的不同类型合一行），所以类别数是「要做的活」的量，
不是文案条数。`--json` 可以拿到逐类的产物清单。

## 6. 明确不做（不在这张表里）

- **PTX ISA 里 hacc 从不产的指令**（tex / surf / mbarrier / bulk async / tcgen05 / video…）——
  AGENTS 硬约束 2：只支持 hacc 会产出的子集，子集外**报错**，清单不登记它们。
- **hacc 已声明但 ctxas 只做了一半的形态**（例如 `cvt` 的舍入档、`ld.param` 的某些类型）不在此表：
  表里只记「**撞到了、编不过**」的东西。
- `lld.param.u64`：**不是真产物**（hacc 的负向测试注入的假助记符，ISA 里查不到）→ 不算缺口。

## 7. 优先级（看「首错」+「只差这一类就通」）

「**只差这一类**」= 该产物除这一类外没有别的缺口，做完它直接 +N（数字可从 `--json` 复算）：

| 缺口 | 只差它的产物 | 首错 | 备注 |
| --- | --- | --- | --- |
| `wmma`（load/store/mma） | +3 | 4 | 成族，要连着做；`e2e_wmma.ptx` 只差它 |
| device call ABI：外部函数（vprintf） | +2 | 2 | 与下面那条同一件工程 |
| device call ABI：递归 / shapes | +2 | 2 | 同上 |
| `sqrt.rn.f32` | +2 | 2 | 单条（ISA §9.7.3.15） |
| 全局符号做地址（**直接符号形态**） | +1 | 2 | `mov.u64 %rd, g_*` 那条已做（2026-12-22） |
| `.const` 符号做地址 | +1 | 1 | 与上一条同一个容器改动 |
| `mov.f32` / `ld.global.nc` / `%SP` / `mul.lo.s64` / `trap` | +1 each | 1 | 单条，成本低 |

**建议顺序**：① ⑥ 剩余（直接符号地址 + `.const`；容器已就绪）→
② device call ABI（+4 产物，最大一件）→ ③ `wmma` 族（+3、7 产物）→
④ `sqrt.rn.f32`（+2，单条最便宜）→ ⑤ 其余小件（`not.b32` / `mov.f32` / `selp` /
`ld.shared.f32` / `st.shared.f32` / `popc` / `clz` / `brev` …）逐条清扫。
