# ctxas 计划：PTX 工具链（对标 `ptxas` 的位置）

> 状态：**进行中**。M0 规则面完成（R1–R6）、M1 已完成（与 hacc 质量门接线）；
> M2 主体已跑通（容器基本自产）。**进度与基线一律以 [TODO.md](TODO.md) 为准**（活清单）；
> 本文只写分期与验收口径。
> 生成时间：2026-12-09（立项）。立项时的基线快照：hacc `7f4d7b0`、coolruntime `6f1dfa1`、
> coblas `f4da6ef` —— **这是立项快照，别当当前值用**。
> 事实核查材料：[`../spike/ptxas-feasibility/`](../spike/ptxas-feasibility/)（`sh run.sh` 可复现）。

---

## 0. 一句话结论

**值得做的是「PTX 校验器 + 与 hacc 的接线」；「SASS 汇编器」已决定要做（M2），且 S1 门禁已通过。**
>
> 2026-12-09 更新：**M2 立项，S1（cubin 容器可自产）已实测通过** —— 全 14 段由我们自己重排版后
> 驱动 load+launch+sync 全成功，并摸到了最小必需段集（见 [`../spike/cubin-s1/`](../spike/cubin-s1/)）。
> 但「容器能自产」≠「指令编码能自产」：**S2 仍是决定成败的门槛**（见 §5 M2）。
理由是实测出来的两条事实：① 本工具链的**运行链路根本不调 `ptxas`**（加载靠驱动 JIT PTX）；
② SASS 的指令编码没有公开文档，`ptxas` 的价值主要在寄存器分配与调度，不在「变成字节能被驱动吃」。

所以 `ctxas` 的定位不是「重造 ptxas」，而是：

> **把 PTX 从「只能交给 ptxas 才能验证」的产物，变成本工具链自己能读、能查、能锁的中间表示。**

---

## 1. 是什么 / 不是什么

| | 内容 |
| --- | --- |
| **是** | PTX 的**解析 + 语义校验**器（M0）、与 hacc 质量门的**接线**（M1）；**可选**再谈 cubin 产出（M2）与 JIT 缓存（M3） |
| **不是** | 不承诺与 `ptxas` 逐位等价；不承诺超越 `ptxas` 的性能；不承诺覆盖 NVIDIA 未公开的 ISA 演进 |
| **命名** | `ctxas`（用户指定）。仓内符号前缀用 `ctxas`/`ctxas::`，与 `hacc`/`cool` 保持一致风格 |
| **依赖方向** | `ctxas` **只吃文本 PTX**（`hacc --emit=ptx` 的产物），**不认识 EDG / LLVM / 报表结构**；反过来 hacc 也不依赖 ctxas（ctxas 挂在质量门里，不挂在流水线里） |

这条「只吃 PTX 文本」的边界很重要：它让 ctxas 不碰 hacc 的 EDG 适配层，也不碰 coolrt 的 ABI，
是一个**纯文本进、诊断出**的独立仓，因此不会被任一侧的架构变动拖累。

---

## 2. 现状事实（都带可复现证据）

### 2.1 `ptxas` 现在到底被用在哪

| 位置 | 用途 | 是否必需 |
| --- | --- | --- |
| `hacc/src/**` | **只在注释里出现**（`grep ptxas hacc/src` 全命中注释），driver 只产 PTX | — |
| `hacc/tests/CMakeLists.txt` | **4 条** `hacc_add_ptxas_test(...)`：`atomic_incdec` / `atomic64` / `cp_async` / `wmma` | 质量门 |
| `coolruntime/src/backend/cuda/cuda_backend.cpp:1016` | `cuModuleLoadData(&cuModule, image)` —— **驱动 JIT PTX** | 运行链路，**不经过 ptxas** |
| `hacc --emit=cubin` | **不存在**（`src/device/main.cpp:91` 记着属 M6） | — |

**推论**：没有 `ptxas`，工具链照样能编、能跑；少的只是「汇编器级的校验」。
（历史上 `ptxas` 不在 PATH 时 ctest 报 `Not Run` 而非 FAIL，已治本为显式 SKIP + `check-strict` 失败，
见 `hacc:docs/dev-environment.md` §3。）

### 2.2 LLVM 帮不上忙（实测，别指望捷径）

```
llc-19 -march=nvptx64 -mcpu=sm_89 -filetype=obj k.ll
→ llc: error: target does not support generation of this file type

printf '.version 7.0' | llvm-mc-19 -triple=nvptx64-nvidia-cuda -show-encoding
→ llvm-mc-19: error: this target does not support assembly parsing.
```

LLVM 的 NVPTX 只做 **IR → PTX 输出**，不做 PTX 汇编、也不产 ELF object。
所以「接一下 LLVM 的物件产出就得到 cubin」这条路**不存在**。

### 2.3 cubin 里到底是什么（`nvcc -cubin` 对照）

同一个 kernel（[`k.cu`](../spike/ptxas-feasibility/k.cu)）：

- **PTX 17 条指令 → SASS 32 条**（约 1.9×，全是 ptxas 自己加的：`S2R`、`IMAD.WIDE` 地址计算、
  `ISETP.GE.AND` + `@P0 EXIT` 谓词、`LDG.E`、`FFMA`、`ULDC.64`、`.reuse` 标记）
- cubin 段（`readelf -S`）：`.text.k`（**SASS 二进制**）、`.nv.info`、`.nv.info.k`、
  `.nv.callgraph`、`.nv.rel.action`、`.nv.constant0.k`、`.note.nv.{tkinfo,cuinfo}`

也就是说要做真 cubin，必须自己完成：**指令选择 → 寄存器分配（R0..R255 + bank）→ 调度/`.reuse`
→ 常量 bank 与参数偏移布局（`c[0x0][0x160]` 这种）→ 版本化 `.nv.info` 元数据 → ELF 打包**。

### 2.4 目前质量门里 `ptxas` 抓的是什么

四条兜底测试覆盖的正是历史上最贵的一类假绿：

| 测试 | 抓的缺陷 | 只靠 PTX 文本能否抓 |
| --- | --- | --- |
| `..._atomic_incdec_ptxas` | `atom.global.cas.b32` 重试循环（intrinsic 存在但没指令选择） | ✅ 能（否定断言「无 `cas`」） |
| `..._atomic64_ptxas` | `atom.add.f64` 的 sm 版本门槛 | ✅ 能（`.target` + 指令表） |
| `..._cp_async_ptxas` | `commit_group`/`wait_group` 退化成 `.extern .func` + `call.uni` | ✅ 能（否定断言「无 `.extern .func`」） |
| `..._wmma_ptxas` | `wmma.*` 的形状/类型与 sm 门槛 | ⚠️ 部分（需指令签名表） |

**结论**：这四条里有三条**本来就该由 PTX 文本断言抓**（hacc 现在也各有一条 `_instr` 形态断言在做），
`ptxas` 在这里是「交叉验证」，不是唯一防线。这直接决定了 M0 的收益边界（见 §5.2）。

---

## 3. 目标（按优先级）

| # | 目标 | 判据 |
| --- | --- | --- |
| G1 | **不依赖 CUDA toolkit 也能跑质量门** | 无 `ptxas`/`nvcc` 的机器上，PTX 语义缺陷仍能被拦下 |
| G2 | 把「PTX 里不该出现的东西」变成**可枚举、可测**的规则 | 每条规则一个用例 + 反向验证 |
| G3 | 与 hacc 的接线**零侵入** | hacc 侧只加测试注册；不改 `src/` |
| G4 | （可选）产 cubin | 见 M2，且必须先过 S1–S3 门禁 |
| G5 | （可选）离线/低时延分发 | 见 M3 |

**不写在目标里**：性能对齐 `ptxas`、支持任意架构、支持任意 PTX 输入（只支持 hacc 产出的子集）。

---

## 4. 非目标

- **不做**通用 PTX 汇编器（不承诺吃 nvcc/LLVM 之外任何来源的 PTX）。
- **不做** SASS 反汇编/优化器。
- **不做** fatbin/dlink/分离编译。
- **不追求**与 `ptxas` 诊断文案逐字一致（对齐「能红」即可，文案按本项目中文风格）。
- **不把 `ptxas` 移除**：M1 之后 `ptxas` 从「必需」降为「可选交叉验证」（有就跑，没有就 SKIP）。

---

## 5. 分期

### M0 · PTX 解析 + 语义校验器（推荐先做，1～2 周量级）

**产物**：`ctxas` 可执行文件，`ctxas check <file.ptx> [--arch=sm_XY]`（命名待定，见 §9 Q2）。

**能力**：
1. **词法/语法**：`.version` / `.target` / `.address_size` / `.visible .entry` / `.func` /
   `.reg` / `.param` / `.shared` / `.global` / `.const` / 指令与操作数全量解析（hacc 会产出的子集）。
2. **语义规则**（每条都要有独立用例）：
   - 指令名存在性（拼错 → 报「未知指令」而不是静默放过）
   - 操作数个数与类型（`bar.red` 三操作数、`shf.*.b32` 的 `.b32`、`atom.*` 的 `.u32/.s64/…` 与指针位宽一致）
     > **实测订正（2026-12-13）**：「`bar.red` 三操作数」不成立 —— hacc 既产 3 个也产 2 个
     > （`ia.ptx`）。落地口径见 `docs/rules.md` R4：个数表按基础助记符收**允许集合**；
     > 位宽分两档（访存只拦「窄了」、算术要求等宽）。依据 `spike/operand-arity/`。
   - **`.extern .func` / `call.uni` 目标必须已定义**（历史假绿第一名）
   - **架构/版本门槛**：`shf.*` ≥ sm_32、`atom.add.f64` ≥ sm_60、`cp.async` / `bar.red` 相关 ≥ sm_80；
     `.target` 与传入 `--arch` 不一致要报
   - 地址空间：`cp.async` 的 dst 必须 `shared`、`ld/st` 的 `addrspace` 与指针来源一致
   - `__shared__` 声明对齐/大小与 `.shared` 段一致
3. **输出**：`ctxas: <file>:<line>: <中文诊断>`（与 hacc 的诊断风格一致，带位置）。

**验收**（沿用 hacc 的纪律）：
- 每条规则一个 `.ptx` 用例（放在 `ctxas/tests/cases/`），正/负各一条；
- **反向验证三步**：注入一条违反规则的 PTX → 必须变红且报错指向预期行；回滚 → 绿；
- **对 hacc 的 360 条测试零影响**（ctxas 是新增仓，不改 hacc `src/`）；
- 三态探针：无 `ptxas` 的机器上 `ctxas` 自己的测试必须照常全绿。

### M1 · 与 hacc 质量门接线（1～2 天）

- hacc `tests/CMakeLists.txt` 增加 `hacc_add_ctxas_test()`（与现有 `hacc_add_ptxas_test()` 并列），
  把 §2.4 的四条兜底各接一份 `ctxas` 断言；
- `ptxas` 降级为**可选交叉验证**：找不到时该组只记 SKIP、不影响 `check-strict`
  对 ctxas 断言的判定；
- 判定标准：**故意把 intrinsic 名字写错**时，ctxas 必须变红（这是 M1 的唯一硬指标）。

### M2 · （可选，需决策）cubin 产出 + 三个前置 spike

**门禁（不过就不做）**：

| # | Spike | 要回答 | 判据 |
| --- | --- | --- | --- |
| S1 | 最小 cubin 能否被驱动接受 | 手拼 ELF 装空 kernel，`cuModuleLoadData` 是否接受 | ✅ **已通过（2026-12-09）**：见 [`../spike/cubin-s1/README.md`](../spike/cubin-s1/README.md)。最小必需内容集 = `.text.<k>` / `.note.nv.{tkinfo,cuinfo}` / `.nv.rel.action` / `.nv.constant0.<k>` / `.symtab`（+ strtab/shstrtab）；`.nv.info*` / `.nv.callgraph` / `.debug_frame` 对空 kernel 可空但段表项要留 |
| S2 | SASS 编码来源 | 差分法能否定位字段并枚举 opcode？ | ✅ **通过（2026-12-09）**：见 [`../spike/sass-s2/README.md`](../spike/sass-s2/README.md)。已定位 opcode（word0 bit 0..15）、目标寄存器（bit 16..23）、立即数（word1）、常量偏移 `<<6` 与 bit9 标记、LOP3 的 LUT（bit 72..79）、IADD3 取反（bit 63）。**关键发现：位运算三条 PTX 共用一个 LOP3 编码（只差 LUT），sub 复用 add 的编码（差取反位）** —— 枚举量大幅低于预估。调度位（word3）也已验证：填 `0x000fc000` 通用可用、填 `0` 会 hang（`spike/word3/`）—— **不必先做调度计算**。
  容器侧也已打通「定位-改写」：`ctxas patch-cubin` 能按 kernel 改 `.nv.info` 里的参数总大小
  （`EIATTR_PARAM_CBANK`，attr `0x0a`，靠 empty(8) vs p3(16) 两组样本交叉验证），
  见 [`../spike/nv-info/README.md`](../spike/nv-info/README.md) |
| S3 | 性能差多少 | 同一 PTX 用 `ptxas -O0` vs `-O3`，量化朴素实现的落后倍数 | 落后 >10× → 明确只作教学/离线用途 |

**S1 得出的三条硬约束（M-c 直接照此实现）**：

1. `.note.nv.{tkinfo,cuinfo}` 与 `.nv.rel.action` **必须产**（清空即 200 invalid image）；
   `.symtab` 的内容被 `.nv.info` 的 sval 按**符号索引**引用，不能随意重排 —— 重编号必须同步
   改 `sh_link`/`sh_info`/`st_shndx`（`s1.py` 的 `renumber()` 是可用参考实现）。
2. **`load` 成功不等于 `launch` 成功**：把 `.nv.constant0.<k>` 清空后 load 仍返回 0，
   直到 `cuLaunchKernel` 才报 701。**M2 的验收必须是 launch 级**（与项目「① 双档断言」同型教训）。
3. `.note.nv.tkinfo` 里的工具名串可以改成 `ctxas` 而不被拒 —— **不必伪造 ptxas**。

**若 S2/S3 也过**，按 M-a…M-d 拆：

- 🟡 **M-a PTX→SASS 指令选择**（**第一批已落地 2026-12-09**：`src/sass/` 编码器 + `tests/golden/sass/`
  实测字节 + `test_sass_encode` 双档断言。已覆盖 7 个编码形态：`IMAD.MOV`(imm/const) / `MOV`(const) /
  `IADD3` / `LOP3`(3 个 LUT) / `SHF` / `EXIT`；**访存 `STG.E`/`LDG.E`（u32 + STG 的 u8）也已落地**，
  字段见 [`../spike/sass-mem/README.md`](../spike/sass-mem/README.md) —— 注意 `STG` 的数据寄存器在
  word1、`LDG` 的在 word0，且内存偏移**不 <<6**）。
  **e2e 已通（2026-12-09）**：`ctxas emit-text` 产的 `.text` 塞进真实 cubin 容器，驱动
  load+launch+sync 成功、`out[0] == 42`（[`../spike/e2e-simple/`](../spike/e2e-simple/README.md)）。
  期间发现一条「只给 700 不报错」的硬约束：`[R2.64]` 的地址高 32 位必须显式装进 R3
  （只装低半 → 野地址）。`ULDC.64 UR4` 经单变量隔离后确认**本例非必需**（去掉仍跑出 42），
  保守保留但不算结论。
  **算术语义已落地**（`add`/`sub`/`and`/`or`/`xor`/`shl`，寄存器源与立即数源都支持）。
  **控制流第一批已落地（2026-12-10）**：`BRA`（谓词 + 偏移回填）/ `ISETP`（八种比较码全实测）/
  谓词前缀 `@P0`·`@!P0` / 标签两遍回填；带 `if` 的 kernel 已上机跑对（`spike/e2e-if/`）。
  **f32 第一批也已落地（2026-12-11）**：`FADD` / `FMUL` 的三种源形态 + `ld.param.f32`，
  真机 e2e 通过。**仍缺**（清单见 [TODO.md](TODO.md)）：`mul.wide`（`IMAD.WIDE`，23 个产物卡它）、
  整数 `mul`/`shr`、`ld.global.u64`、
  shared / `bar.sync`、原子、`wmma` / `cp.async`。
  **`cvta.to.global` + `ld.global.u32/f32` 已落地（2026-12-13）**：cvta 在 SASS 里没有指令
  （ptxas 折掉）→ 当别名处理；覆盖率 1 → 6 个产物。
  **`mul.wide.s32/u32` → `IMAD.WIDE[.U32]` 也已落地**（覆盖率 → 13）：signed/unsigned 只差
  `w2` 的 bit 9；同轮修掉「64 位目的必须偶数对齐」（奇数起始会让驱动 sync 700）。
  **64 位加法 `add.s64/u64` 已实现**（2026-12-13）：低半 `IADD3 Rd, P6, Ra, Rb, RZ`
  （进位写进保留谓词）+ 高半 `IADD3.X …`（`spike/add64/`）。其余 64 位形态（`sub.s64` /
  `setp.s64` / `st.global.f64` …）仍明确报错。覆盖率 6 → 13。
  **寄存器分配已改按 CFG 活跃性（2026-12-13）**：直线区间看不见回边 → 循环头读的 vreg
  会被循环体的新 vreg 抢走物理号（静默错值）。现在先求 live-in 再扩区间。
  同轮修掉**负偏移 BRA 的符号扩展**（`w2` 低 18 位）—— 从前只验过前向分支。
  寄存器源（reg-reg）编码也已落地（[`../spike/sass-regop/`](../spike/sass-regop/README.md)）：
  opcode bit11 清掉 = word1 放寄存器号；`IADD3/LOP3/SHF` 的 reg-reg 形态经 round-trip 验证。
  规模已量化（hacc 52 个 PTX 产物统计）：约 **20～25 条 opcode**
  覆盖绝大多数用例 —— `ld/st/add/mov/mul/mad/fma/cvta/setp/selp/bra/shr/shl/and/or/xor/not/cvt/
  atom/bar/shfl/sub/ret`，外加 `wmma`(19 次) 与 `cp.async`(5 次) 这类**多指令序列**（后放）。
- **M-b 寄存器分配**（线性扫描 + **按 CFG 活跃性扩区间**，不做 bank 优化；
  `__launch_bounds__` 显式给上限时才能对照）。
- **M-c ELF/元数据打包**（按上面三条约束；`s1.py` 可作实现起点）。
- **M-d `__launch_bounds__` / debug info / 多 kernel / 带参数 kernel**（参数布局落在 `.nv.constant0`）。

### M3 · （可选，成本最低的一条）JIT 缓存路线

不造汇编器，用驱动当后端：`coolModuleLoadDataEx` + JIT cache（或先 JIT 一次把 cubin 缓存到磁盘）。
适合「启动时延/离线分发」诉求。**与 M2 互斥**：M3 能满足就别做 M2。

---

## 6. 验收总则（沿用本项目既有纪律）

1. **双档断言**：数值/行为断言 + 形态断言必须并存（本项目 ①）。对 ctxas 而言 = 「报错文本」+
   「报错位置/编号」都要断，且都要能红。
2. **反向验证三步**：注入 → 确认红且指向预期位置 → 回滚确认绿（本项目 ②）。
3. **不要空转的断言**：用例 PTX 必须是 hacc **真实产出**的（`tests/cases/` 里存 hacc 产物快照），
   不是手写理想样例——否则测的是我们的想象。
4. **CCN ≤ 10 / 函数 ≤ 200 行**，无豁免清单（与 hacc 一致）。
5. **零 SKIP 才能发布**（`check-strict` 口径）。

---

## 7. 与三仓的衔接 / 单一真相分配

| 想查什么 | 去哪 |
| --- | --- |
| ctxas 的目标、分期、验收 | **本文** |
| ctxas 的活待办与当前基线 | **`ctxas/docs/TODO.md`**（已建，状态真相） |
| hacc 对 cubin 的诉求与 M6 决策 | `hacc:docs/TODO.md`（只在那边留指针，不在本文复制） |
| 驱动 JIT / `cuModuleLoadDataEx` 的能力现状 | `coolrt:docs/TODO.md` B.4（R9 已完成） |
| 跨仓纪律与踩坑 | `agent_space/s2-handoff.md` |

**纪律**：本文不复制 hacc/coolrt 的待办条目；侧边只留指针（复制必然漂移）。

---

## 8. 风险登记

| # | 风险 | 影响 | 缓解 |
| --- | --- | --- | --- |
| R1 | **SASS 编码不公开**，只能逆向 | M2 成本上限，且随时被新架构打断 | M2 设为可选 + S1–S3 门禁；主线放 M0/M1 |
| R2 | 架构漂移（每代新增/改指令） | 维护成本线性增长 | 只支持「hacc 产出子集」+ 单/双架构；用 `.target` 明确拒绝 |
| R3 | 与 `ptxas` 行为漂移（我们的校验更松/更严） | 误报伤害信任、漏报造成假绿 | 每条规则都要有「正向不误报」用例（照 KI-3 红线②的口径：**可证明才报错**） |
| R4 | 过度承诺「替代 ptxas」 | 团队预期错位 | 本文 §0/§4 明写非目标；M1 之后 ptxas 保留为交叉验证 |
| R5 | 用例来自手写样例而非真实产物 | 断言空转（本项目最贵的教训） | 用例必须是 hacc 产物快照（§6.3） |

---

## 9. 开放问题（需拍板，按影响排序）

1. **M2 到底做不做？** 取决于「离线分发 / 不暴露 PTX / 启动时延」是否是真实诉求。
   如果只是「不想装 CUDA toolkit」，M0+M1 就够，**不要开 M2**。
2. **`ctxas` 的 CLI 形态**：`ctxas check` vs `ctxas -arch=sm_XY file.ptx -o out.cubin`
   （后者为将来 M2 留位）。倾向前者先落地，M2 再加子命令。
3. **是否独立 git 仓**？工作区现有三仓各自为仓；ctxas 建成第四仓还是并入 hacc `tools/`？
   倾向独立仓（它不需要 EDG/LLVM，构建依赖与 hacc 完全不同）。
4. **`ptxas` 是否允许继续作为可选交叉验证**（而非彻底移出测试）？
   倾向保留：它是唯一能发现「我们规则漏了」的外部参照。
5. **规则集的首批范围**：先做 §5 M0 列出的 6 条，还是先只做「`.extern .func` 未定义 + 指令名」两条
   最小可用版？倾向后者（半天可用），再按触发频率扩。

---

## 10. 探针材料

[`../spike/ptxas-feasibility/`](../spike/ptxas-feasibility/)：

| 文件 | 作用 |
| --- | --- |
| `run.sh` | 一次跑完 §2.2 / §2.3 的全部事实核查（可复现） |
| `k.cu` | 对照用 kernel |
| `expected-output.txt` | 本机实测输出（2026-12-09，sm_89） |
| `k.ptx` / `k.cubin` | 生成物（可删可重生，不入库时记得 gitignore） |

[`../spike/cubin-s1/`](../spike/cubin-s1/)（**S1 门禁本体**）：

| 文件 | 作用 |
| --- | --- |
| `s1.py` | ELF 解析 + 重打包 + 段子集矩阵 + ctypes 调驱动（load/launch/sync） |
| `empty.cu` | 空 kernel 源 |
| `s1-results.txt` | 11 个变体的实测结果快照 |
| `README.md` | 结论矩阵 + 最小必需段集 + 未验项 |

**材料放置规则**（与 `AGENTS.md` 验证纪律 ⑧ 一致）：结论证据（脚本 + 输出快照）入库；
生成物与临时探索放 `build/`（gitignore）；几百 MB 级的外置材料放 `../agent_space/ctxas-*/`，
但**结论必须回写仓内**。

**未在本机核对**：`nvdisasm` 对未公开架构（sm_100+）的行为；`cuModuleLoadData` 对我们手拼
ELF 的接受度（这是 S1，还没做）；`ptxas` 在禁网环境下的许可证/分发限制（做 M2 前要查）。

---

## 11. 尚未完成

> **逐条待办与状态以 [TODO.md](TODO.md) 为准**（本节只留分期层面的结转项，
> 免得两处各写一份清单再漂移）。

- [x] 建仓决策（§9 Q3）→ **已定：独立 git 仓**；`AGENTS.md` / `CHANGELOG.md` / `Makefile` / CI 齐备
- [x] M0 的规则表 → `docs/rules.md`（**R1–R6 全部已实现**；逐条状态与判据见该文件与 TODO.md）
- [x] M1 的 CMake 钩子（`hacc_add_ctxas_test()`）—— 已完成（2026-12-12，hacc 侧 5 条）
- [x] **S1（cubin 容器可自产）** —— 2026-12-09 通过（`spike/cubin-s1/`）
- [x] **S2（差分定位字段）** —— 2026-12-09（`spike/sass-s2/`）。已定位 opcode / 寄存器 / 立即数 /
      常量偏移 / LOP3 LUT / IADD3 取反位；并发现「共享编码」能显著压缩枚举量
- [x] **S2 第二步（调度位 word3）** —— 2026-12-09（`spike/word3/`）：**填 `0x000fc000` 通用可用**，
      填 `0` 会 hang。→ **M-a 不必先实现调度计算**，可按 format 分批推进
- [x] **S2 遗留的谓词与控制流** —— `ISETP` 八种比较码、`BRA` 偏移与谓词前缀均已实测落地
- [ ] **S2 仍待测**：内存依赖（STG→LDG 同址）、`bar.sync`、`shfl`/`vote` 是否需 word3 等掩码
- [ ] **S3（性能）未做** —— plan 原把它列为 M2 门禁，但 M-a 是直接开工的。
      见 TODO.md「待决策」：要么补测（朴素实现 vs `ptxas -O3`），要么明确登记「不做」
- [ ] **真 kernel 的 S1 复验**：多 kernel / `__launch_bounds__` / 多参数布局
      —— 现有结论只覆盖单 kernel，别当成已验
- [ ] 把本项目结论回写 `hacc:docs/TODO.md`（那边目前只写「cubin 属后续阶段」）
