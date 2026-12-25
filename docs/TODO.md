# ctxas 待办（活清单）

> 本文件是 **ctxas 的状态真相**：做到哪、下一步做什么、什么被刻意不做。
> `docs/plan.md` 只写分期与验收口径，`spike/*/README.md` 只写探针结论，
> `AGENTS.md` 只写协作约定 —— 三者都不记「进度」。
>
> 更新纪律：整个功能落地时**当轮**改本文件 + `CHANGELOG.md`。
> 测试计数是**多副本**的（本文件 / README / handoff），改一处等于没改。

## 基线

| 项 | 值 |
| --- | --- |
| 基线 commit | 以 `git log -1` 为准（本文不记 hash，免得改一处漏一处） |
| `make check` | **74/74**，零 SKIP |
| 已实现校验规则 | R1–R6（**M0 规则面齐**，见 [rules.md](rules.md)） |
| 已实现 SASS 指令 | 以 `src/sass/instruction.hpp` 的 `Op` 枚举为准（本文件不抄清单） |
| 真机 e2e | `u32_shared_f32_e2e` / `u32_shared64_e2e` / `u32_generic_ld_e2e` / `rebuild_smoke` / `f32_e2e_add` / `f32_e2e_mul` / `u32_loop_e2e` / `u32_ldglob_e2e` / `u32_mulwide_e2e` / `u32_add64_e2e` / `u32_movb32_e2e` / `u32_ntid_e2e` / `u32_shared_e2e` / `u32_shared_sym_e2e` / `u32_local_e2e` / `u32_struct_param_e2e` / `u32_bar_e2e` / `u32_cvt_s32_e2e` / `u32_cvt_u32_e2e` / `u32_shr_u32_e2e` / `u32_shr_s32_e2e` / `u32_imnmx_max_s32_e2e` / `u32_imnmx_max_u32_e2e` / `u32_mov_pred_n0_e2e` / `u32_mov_pred_n1_e2e` / `u32_atom_e2e` / `u32_atom_off_e2e` / `u32_atom_cas_e2e` / `u32_bits_e2e`；无卡时记 SKIP（rc=77） |
| 工具链依赖 | 本体**不依赖** CUDA toolkit；`nvcc`/`ptxas`/`nvdisasm` 只在探针与对照里用。⚠️ **跑真机 e2e 要 `PATH` 里有 `nvcc`**（harness 用它造容器模板）：不在 PATH 时 **46 条 e2e（#28 起）全记 SKIP（74 条里 28 条通过），而 `make check` 仍打印 `100% tests passed`、rc=0** → 判据必须看 SKIP 计数；`PATH=/usr/local/cuda/bin:$PATH make check` 才是 **74/74** 零 SKIP（2026-12-24 实测） |

## M0 · PTX 校验（✅ 规则面完成 2026-12-13，口径收尾 2026-12-22）

- [x] R1 `.extern .func` 未定义却被调用
- [x] R2 `.target` 与 `--arch` 不一致
- [x] R3 未知指令名 —— 白名单来自 `spike/instruction-set/`（98 个 hacc 产物 → 40 个基础助记符）
- [x] R4 操作数个数与位宽 —— 个数表按**基础助记符收「允许集合」**；位宽分访存 / 算术两档
- [x] R5 架构门槛 —— 13 条，ptxas 当 oracle 实测（`spike/feature-gates/`）
- [x] R6 地址空间 —— `cp.async` 的空间链 + 段符号 vs 指令空间
- [x] 多条诊断时的输出顺序与退出码细则（2026-12-22 钉住）—— 顺序固定
      R1→R2→R3→R5→R4→R6（**按规则、不按行号**：R6 那条的 57 比 R4 的 94 小）；
      有诊断就 rc=1、汇总行 `ctxas: N 个问题` 在**最后**。判据
      `tests/cases/multi_diag.ptx`（基底 `e2e_cp_async.ptx`，六条规则各注入一处 → 10 条）
      + `tests/scripts/check_diag_order.sh`（断行号**序列**逐项相等 + 末行计数），
      ctest `cli_check_diag_order`。反向验证两次：R4/R6 顺序对调 → 序列红；
      汇总行挪到诊断之前 → 末行断言红。`make check` 62 → **63**。

> R4/R6 的表来自 `spike/operand-arity/`（99 个 hacc 产物普查 + ptxas 位宽 oracle）。
> 两条被实测订正的预设：① 「`bar.red` 三操作数」不成立 —— hacc 既产 3 个也产 2 个
> （`ia.ptx`），固定个数会误杀；② 位宽不能一律等宽 —— hacc 真产 `ld.local.u32 %rd11`，
> 访存只拦「窄了」，算术才要求等宽。**别追求覆盖全部 PTX** —— 子集外报错是设计。
>
> **为什么 M0 优先**：它是本项目**唯一**不依赖 SASS 逆向、不依赖 GPU 的方向，
> 也是 README/plan 宣称的核心价值（G1「不装 toolkit 也能拦语义缺陷」）。
> → 主线在 M2 的「指令（`lower`）」那一节（当前覆盖率与阻塞分布见
> [instruction-gaps.md](instruction-gaps.md)）。

## M1 · 与 hacc 质量门接线（✅ 已完成 2026-12-12）

- [x] `hacc_add_ctxas_test()`（与 `hacc_add_ptxas_test()` 并列；**只加测试注册，不改 hacc `src/`**）
- [x] 四条 ptxas 兜底各接一份 ctxas 断言：`atomic_incdec` / `atomic64` / `cp_async` / `wmma`
- [x] 硬指标：把真实产物的助记符写坏（`ld.param` → `lld.param`），ctxas 必须红
      （`hacc/tests/scripts/check_ctxas_negative.sh`；反向验证：注入改成不改文件 → 该测试立刻红）
- [x] `ptxas` 降级为可选交叉验证（找不到只记 SKIP，不影响 `check-strict` 对 ctxas 的判定）；
      反过来 ctxas 找不到时同样记 SKIP（实测 5 条 SKIP、不是 FAIL）

> 实测：hacc `make check` **365/365**（原 360 + 5 条），三态（找到 / 清掉 / 负向）都验过。
> 接线的持久化证据在 `hacc/tests/CMakeLists.txt` 顶部注释与 `hacc/CHANGELOG.md`。

## M2 · cubin 产出

### 容器（M-c）：已基本自产

- [x] ELF 头 / 段表 / program header / `.shstrtab` / `.symtab` / `.strtab`
- [x] `.note.nv.cuinfo`（逐字节对齐 ptxas）、`.note.nv.tkinfo`（arch 可换）
- [x] `.note.nv.tkinfo` 的**工具名署 `ctxas`**（同长替换 `ptxas\0`→`ctxas\0`）
- [x] `.nv.rel.action`（只有首字节 `0x73` 有意义）、`.nv.info`（逐字节对齐）、`.nv.constant0`（零缓冲）
- [ ] `tkinfo` 的**版本串**自产 —— 需要先解出 desc 里的字符串偏移表；当前「选择不猜」
- [ ] 去掉 `rebuild-cubin` 对 `base.cubin` 的依赖（现在仍需一份 ptxas 产物当模板）

### 基础功能（**先做这些** —— 它们不是「加一条指令」，而是补缺口）

> 2026-12-19 盘点：71 个卡住的产物里，**一大半不是「缺某条指令」**，而是几个
> **结构性缺口**。先把这些补上，后面的指令才能「一条顶一片」。
> 按「投入产出」排（每条后面是它解锁的产物数）。

- [x] **① 谓词复用（2026-12-19 完成，阻塞下移）** —— 现在谓词按 `%p<N>` 固定编号
      （`pred_map[N] = next_pred + need`），一个 `%p<N>` 占一个物理谓词**全程**。
      实际产物里谓词是**短命**的（`setp` 后紧跟 `@%p bra`，之后不再用）。
      现在：**按生命期复用**（像通用寄存器那样，但谓词池只有 P0..P5 六个）——
      `pred_of` 在收集遍把谓词的生命期记进 `ranges_`（key = `"p#<N>"`）+ cfg 的
      use/def 事实；`allocate_preds` 按生命期分配（**优先「声明号 - 1」**，保持老映射）；
      `alloc_pred` 不再在声明阶段报「谓词超过 6 个」（超限检查交给分配阶段）。
      **效果：谓词超限 5 → 0**（5 个产物前进到下一层阻塞：`%SPL` / `not.b32`）。
      判据：`test_lower` 的 `check_pred_reuse`（声明 `%p<9>` 用 8 个短命谓词 →
      能 lower，物理谓词号 ≤ P5）+ 反向验证（不复用 → 红）。

- [x] **② `%SPL` + `st.local`/`ld.local`（2026-12-19 完成，阻塞下移）** ——
      `mov.u64 %SPL, __local_depot0` + `add.u64 %rd, %SPL, N` + `st.local.u32`。
      现在：**`%SPL` = R1**（stack pointer，prologue 已发 `MOV R1, c[0x0][0x28]`）——
      `reg_of` 特判 + `record_reg_decl` 不给它占寄存器池；
      `mov.u64 %SPL, <local 符号>` → **栈帧分配** `IADD3 R1, R1, -<size>, RZ`
      （size = local 段总大小**向上对齐 8**；实测 4→8 / 12→16 / 36→40 / 64→64）；
      `st.local.*` → `STL`（0x7387）、`ld.local.*` → `LDL`（0x7983）——
      字段布局与 STG/LDG **同构**（见 [spike/sass-local/](../spike/sass-local/README.md)），
      只差 opcode / w2 宽度 / **LDL 的 w1.low8 = 0**（LDG 是 0x04）。
      **效果：`%SPL` 阻塞 7 → 0**（5+ 个产物前进到下一层：`shr.s32` / `cvta.local`）。
      判据：`test_lower` 的 `check_local_spl`（-16 = 0xfffffff0 + STL + LDL）+
      真机 `u32_local_e2e`（out[0] = n = 42，经 local 存/读）+ 反向验证
      （st.local 偏移写错 → e2e 红；栈帧符号写错 → 单测红）。
      ⚠️ 该链还带 `atom.global` + 内联汇编块 `{` + `shr` / `cvta.local`（见 ④ 与指令清单）。

- [x] **③ struct 参数 + 向量加载（2026-12-19 完成，覆盖率 28 → 31）** ——
      `collect_params` 用 `bits_of_type(tokens[i+1])` 算字节数，但 struct 参数的
      token 序列是 `.param` `.align` `N` `.b8` `name` `[` `12` `]` ——
      `tokens[i+1]` 是 `.align`，`bits_of_type` 返回 0 → 报「不支持的参数类型」。
      现在：`parse_param_decl` 认 `.b8 NAME[SIZE]`（struct）+ 记 `.align N`；
      `collect_params` 按 align 对齐（实测：`.align 16` 的 struct 之后是 0x170，不是 0x16c）；
      `emit_ld_param` 支持 `[name+off]`（struct 字段）；
      `emit_ld_param_vec` 展开 `ld.param.v4.f32` / `v2.u32` 成 N 条 MOV。
      **解锁 3 个**（`e2e_dim3_param` / `e2e_vector_type` / `m33_probe`）。
      判据：`test_lower` 的 `check_struct_param`（0x160/0x164/0x168 + `!saw_16c`）+
      真机 `u32_struct_param_e2e`（out[0] = d.x+d.y+d.z = 6）+ 反向验证
      （对齐写错 → 两个都红）。

- [ ] **④ 内联汇编块 `{ ... }`（3 个产物）→ 实为 device function call 块（2026-12-19 核实）**
      —— 之前以为只是「块作用域 `.reg` 声明」；**实测是 device 调用**。3 个产物
      （`e2e_device_call` / `e2e_recursion` / `shapes`）里的 `{` 全是
      **`// callseq N, 0` 块**：块内 `.param .b32 param0;` + `st.param.b32 [param0+0], %r1;`
      + `call.uni (retval0), forward_use, (param0);` + `ld.param.b32 %r2, [retval0+0];`。
      要做：**device 函数调用**（`.visible .func` / `.param` 参数区 / `call.uni` /
      返回 `retval0` / CALL 指令编码）—— **大工程**，不是「块作用域的 .reg」。
      ⚠️ 重新排期：先做 ⑤ / ⑥ 与指令清单（见下）。

- [x] **⑤ 通用寄存器超 256（2026-12-19 完成，阻塞下移）** —— `e2e_sgemm_reg` / `e2e_gemm_f16`。
      原来 `record_reg_decl` 按**声明数**卡 256（`next + width*count > 256` 就报错）。
      但真正的分配是 `allocate_registers` 按**生命期**做的（只有「实际用到」的 vreg
      才进 `ranges`）—— 声明数只是上界。
      实测 `e2e_sgemm_reg`：声明 306 个（`%r<65>` + `%f<125>` + `%rd<60>`×2）但只用 209 个。
      现在：**去掉声明数的硬门槛**，真放不下时 `allocate_registers` 报
      「寄存器不够用（已用到上限）」（它本来就会报）。
      `RegInfo.base` 仍按声明顺序累加（只作未走分配时的兜底起点，不是门槛）。
      **效果：阻塞 2 → 0**（两个产物前进到 `shr.u32` / `cvta.shared.u64`）。

- [x] **⑥ 全局变量区（`c[0x4]`）—— 2026-12-22 落地（`mov` 形态 + 容器 + 编码）**
      ✅ 做了：cubin 的 `.nv.constant4` / `.rel.nv.constant4` / `.nv.global.init` + `OBJECT
      GLOBAL` 符号（`cubin/globals.cpp`、`rebuild-cubin --globals=name:size:align[:init]`）、
      编码 `Insn::const_bank`（`c[0x4]` → w1 bit24..31 = 1）、lower 的 `mov.u64 %rd, g_*`
      （`MOV Rd, c[0x4][槽*8]` + `IMAD.MOV.U32 Rd+1, …, c[0x4][槽*8+4]`）。
      判据：golden `global_cbank` + `test_lower` 的 `check_global_symbol_lowered` /
      `check_global_slots_in_order` + 真机 `u32_global_e2e`（`out[0] = g_counter + 1` = 101）；
      反向验证两次（bank 字节写 0 → golden + e2e 红；高半读错槽 → 形态 + e2e 红）。
      ✅ 同轮还做了**符号直接做地址**（`ld/st.global [g_cnt]`）：token 级改写成
      `mov.u64 %gq1, g_ctr; ld ... [%gq1]`（`lower_mem.cpp: resolve_global_addrs`，
      自带 `.reg .b64 %gq1;` 声明）→ **覆盖率 50 → 51**、缺口表 333 → 300 → **268 处**。
      ✅ 再接 `.const`（2026-12-22 三连）：`.nv.constant3`（**无重定位**）+ `--consts=`；
      `ld.const.*` → `MOV Rd, c[0x3][off]`；bank 字段的真相是 **w1 bit22..25 = bank 原值**
      （`c[0x4]` 的 `1<<24` 就是 `4<<22`；`c[0x3]` = `3<<22` = 0x00c00000，ptxas 的
      `FMUL R5, R0, c[0x3][0x0]` 实测）→ **覆盖率 51 → 52**、缺口表 → **267 处**。
      判据：golden `global_cbank` 加一行 `MOV R3, c[0x3][0x0]` +
      `test_lower` 的 `check_ld_const` + 真机 `u32_const_e2e`（10.0f 平方 → 100.0f）。
      ✅ 尾巴也清了（2026-12-22）：**`.nv.global`（NOBITS）** —— 有初值的进
      `.nv.global.init`、**没初值的进 `.nv.global`（type 8，`nobits_size`、文件里不占字节）**，
      两个游标各走各的（`--globals=a:4:4:100,b:4:4` 第 4 段不给 = 无初值）。
      `OutSection::nobits_size` + `layout_offsets` 不为 NOBITS 推游标。
      判据：`test_cubin_file` 的 `test_global_sections_split`（段名/type/data/nobits_size）+
      真机 `u32_global_e2e` 加了 `g_zero`（无初值 → 驱动补 0，读回 0 才对 → 201）；
      反向验证：把 `has_init` 写死 false → e2e 得 1（期望 201）红。**⑥ 到此全清**。
      ⚠️ **坑**：有全局变量时不能把那几个「可丢段」丢成 SHT_NULL（丢了 `cuModuleLoadData` 报
      **200**；无全局时同样丢法没事）—— 根因未查，现在 `--globals` 时按不丢走。
      下面的旧记录保留：
      **spike 已过（2026-12-22，`spike/cubin-global/`）**：要有 4 个段 ——
      `.nv.constant4`（每符号 8 字节地址槽，按声明序）+ `.rel.nv.constant4`（重定位，
      `r_info = sym<<32|2`）+ `.nv.global.init` / `.nv.global`(NOBITS) 初值区，
      外加 symtab 的 `OBJECT GLOBAL` 符号与两个 SECTION 符号。
      **真机判据**：删掉 `.rel` → **700**（必须有）；清空 `.nv.global.init` → 结果变 0（初值生效）；
      改 `0x0a` 的 bank（4→0/7/255）**无影响**（驱动不看）→ 实现里继续写 4 + 注释说明。
      编码侧：`c[0x4]` 的 opcode 与 `c[0x0]` 同档，差别只在 **w1 bit24..31 = 1** →
      `Insn::const_bank`。三处（容器 / 编码 / lower）要一起动，判据清单见该 README §7。
      ⚠️ 2026-12-19 试过 115 行后回滚 —— 这次先量后写。

### 指令（`lower`）：按「能让多少真实 kernel 编过」排

> **「缺哪些」看 [instruction-gaps.md](instruction-gaps.md)**（2026-12-22 登记：39 类 / 333 处，
> 脚本 `tests/scripts/lower_gaps.py`）。本节只留「阻塞第一条」的口径与逐条落地记录。

> **本轮（2026-12 续 4，浮点族 / cvt 族拍数）**：`FADD` / `FFMA` 与 `FMUL` 一样 **4 拍**
> → 加进 `register_latency`（`make check` 70/70）。
> ⚠️ **`I2F` 与 `F2I` 都是「任何 stall 都盖不住」**（换掉消费者只留 `I2F → STG` 也全错）→
> cvt 族不是「固定延迟 + stall」能覆盖的，**不进表**（仍靠 stall 0 兜底）。
> `FRND` 的用例（`→ STG`）不敏感（n=1 就对）→ 拍数**未知**，也没进表。
> 记号在 `spike/wait-model/README.md` §10。

> **本轮（2026-12 续 3，把 4/5 拍写进 `apply_wait_model` 的寄存器 RAW）**：
> `register_latency(op)` 查表 —— 整数管线 **5** 拍、`FMUL` **4** 拍、**没量过的一律 0（不动）**；
> `needed_stall(a, b)` 判「谓词 RAW（4 拍）/ 寄存器 RAW（`writes_gpr(a)` × `b` 读 `a.dst`）」，
> 减去基准 stall（ISETP/FSETP=2）得 `stall_extra`。`kWaitsAfterPred` 改名 `kPredReadStall`
> （改按**总拍数**记，4）。`make check` 仍 70/70。
> **✅ 这次有数值判据了**：把 `IADD3`/`LOP3` 的 5 改 4 → 3 条真机 e2e 红
> （`u32_device_call` / `u32_fsetp` / `u32_mullo`）+ 单测红 → 回滚绿。
> 还没量/没抬的：`FADD` / `FFMA` / `I2F` / `F2I` / `FRND`（都不抬 → 仍安全但慢）；
> `I2F` 那条**不能**抬（任何 stall 都盖不住，§8）。

> **本轮（2026-12 续 2，stall 拍数实测）**：**只做测量**，代码没动（`make check` 70/70）。
> 用临时 `CTXAS_FORCE_STALL=<n>` 旋钮 + 真机 e2e 量（用例 `spike/wait-model/dep_*.ptx`）：
> - ✅ **`stall 0` = 「等到一切都就绪」在本机 sm_89 上确认**（所有用例 n=0 都对）——
>   这才是我们全仓 `kControlWord` 安全网的本机判据（此前只有外部 sm_120 的说法）。
> - `IADD3` 相邻 RAW 要 **5** 拍、`IMAD.MOV` 也要 **5**、`FMUL` 要 **4**
>   （外部说 4，口径差 1 —— 以本机为准）。
> - ⚠️ **`I2F` → 消费者任何 stall（≤15）都盖不住**（n=1/2 读旧值、n≥5 得 0）；
>   把它当 scoreboard 生产者试过，**假设被推翻**。查清之前**不能抬带 I2F 的链的 stall**。
> 下一步：把这三档写进 `apply_wait_model`（寄存器 RAW，按 op 族取 4/5），并先解开 I2F 那条。

> **本轮（2026-12 续，守卫谓词 + scoreboard）**：`make check` **68 → 70/70**。
> ① **守卫谓词（`@%p bra`）**：新用例 `min_bra_guard.ptx` + 两条 e2e
> （`u32_bra_guard_hit_e2e` / `_miss_e2e`）。**sm_89 实测 stall 2 就够**（把
> `kWaitsAfterPred` 设 0/1/2 都过）—— 和外部资料 sm_120 的 13 拍不同；hacc 语料里带
> 谓词前缀的全是 `bra`（131 条，普查过）。
> ② **scoreboard（`wbar` + `wait` 掩码）**：`apply_scoreboards`（encode.cpp）——
> 变长延迟的读（LDG / LD.E / LDS / LDL）挂号、消费者用 `wait_mask` 等；
> 「可能被读」取保守超集、屏障按「最后一次被读」释放（**有回边就不释放** —— 线性扫
> 看不见循环）、6 个占满就先等全部再复用 0 号。
> `Insn` 加 `wbar` / `wait_mask`，`word3_for` 合并进 w3 的 bit14..16 / bit20..25。
> 判据：单测 `test_scoreboards`（形态）+ 反向验证（注掉合并 → 2 条断言红）。
> ⚠️ **没有 e2e 能抓到缺 scoreboard**（stall 0 = 等到一切就绪，把洞盖住）——
> 要用数值抓，得先把 stall 抬起来（未做）。

> **本轮（2026-12，等待模型：控制字 w3 的字段 + 谓词 RAW 的 stall）**：`make check` 仍 68/68。
> ① **控制字布局实测定位**（`spike/wait-model/`，ptxas 的 264 条 w3 拆字段）：
> bit 9..12 = **stall**、13 = yield、14..16 = 写屏障、17..19 = 读屏障、20..25 = 等待掩码。
> `kControlWord` 0x000fc000 拆出来是「无屏障 + stall 0」；`kIsetpWord3` 0x000fe400 是
> **stall=2 + yield=1**。
> ② **逐位扫描**（临时环境变量掩码，真机 e2e 32 次）＋**分类扫描**（只给 ISETP / 只给其他
> 指令加 n 拍）：**相邻的谓词 RAW 要 ISETP 的 stall ≥ 4**（+2 拍）；+1 拍不够。
> ③ 新增 `apply_wait_model()`（encode.cpp）：扫相邻两条，前一条定义了谓词、后一条读了它
> → 把前一条的 `stall_extra` 设 2；`word3_for` 把它加进 stall 字段。
> **调用点在 `emit-text`**（`run_emit_text`，parse 之后）—— `encode` 是逐条的、看不到邻居，
> 而 `lower` 产的文本不带 stall。
> ④ `lower.cpp` 里 EQ 快路那个 `NOP` **删掉了**（真机 e2e + 反向验证：注掉调用 → 结果 0）。
> ⑤ 单测 `test_wait_model`（相邻 RAW 改、无 RAW 不改）。
> **下一步（大坑）**：ptxas 的 **load→use 走 `wbar` + `wait` 掩码**（8 个样本里的 `LDS` 都是），
> ctxas **完全没有屏障模型** —— 现在 68 个用例全绿是「LDS 延迟恰好被别的东西盖住」。
> 要做得补屏障（wbar 分配 + wait 掩码）。另记一条**未解释**：只给非 ISETP 指令加 4 拍以上
> 反而失败（重复 5 次一致）—— 可能失败点不止谓词 RAW 一处。
> **外部印证（2026-12 联网，见 `spike/wait-model/README.md` §6）**：位号与我们实测逐位一致；
> 两条要点改变了下一步的优先级：(a) **stall=0 是「等到一切都就绪」**（慢但安全）——
> 我们全仓 `kControlWord` 正是 stall 0，所以 68 个用例一直是对的，而 ISETP 抄来的
> stall=2 是「精确值」→ 一短就静默错；(b) **谓词当守卫（`@P0` 前缀）要长得多**
> （sm_120 实测 13 拍，数据读只要 5）—— 我们的模型**没盖守卫**，也没盖 load→use 的
> scoreboard。

> **本轮（2026-12，架构整理：w2 的四张分派表 → 一张）**：`make check` 仍 **68/68**、零 SKIP
> （行为不变，golden 逐字节 + 68 条测试兜着）。`encode.cpp` 的 `word2_of_reg` /
> `word2_unary` / `word2_special` / `word2_of_mem` 合成 `word2_for` 的**一张 49 行表**
> （`{Op, uint32_t(*)(const Insn&)}`，按 `Op` 精确匹配、**顺序无关**）。
> 原先 `word2_for` 的 if 链（无操作数 / 分支 / CALL·RET / isetp 公式 / 浮点）各自变成
> 2~3 行的小函数进了表（`w2_exit` / `w2_bra` / `w2_call_ret` / `w2_isetp` / `w2_fp_arith`）。
> 好处：**加一条指令的 w2 一定是「在表里加一行」**，不再需要判断该进哪张、也不用担心顺序；
> `Iabs` 这种原先不在任何表里（靠 default 0）的也显式成一行。
> **剩余（下一步）**：`word0_special` / `word1_for` / `to_string_special` / `format_reg_insn` /
> `format_mem_insn` 还是 5 张表 —— 并进同一张（每行 `{op, w0, w1, w2, text}`）才是真正的
> 「一条指令一份记录」。`encode.cpp` 现有 8 张 `kTable[]`（其中 2 张是宽度码查表，不算分派）。

> **本轮（2026-12，低成本批次 7 条 + mov.f32）**：`make check` **65 → 68/68**，
> 覆盖率 **52 → 56 / 86（65%；真分母 85 → 66%）**，缺口 **34 类 / 221 处 / 首错 29**。
> ① **shared 宽度档**：`st.shared.{f32,u64,b16,u16}` / `ld.shared.f32` → 宽度码在 w2 低 16 位
> （u16 0x400 / u32 0x800 / .64 0xa00，与 local 同一套；ctxas 的 0x4000 那个位不变）。
> ② **`ld.shared.v2/v4.f32`** → 展开成 N 条 `LDS`（不打包 .64/.128 —— 那要目的寄存器
> 连续且对齐，分配器只保证 64 位成对）。③ **`ld.global.nc.*`** → `LDG.E.CONSTANT`
> （同 opcode 0x7981，w2 多 bit15）。④ **generic `ld`**（`ld.u32/f32/s32`）→ `LD.E`
> （opcode 0x7980、w2 0x0c101900；`ld.s32` 目的 64 位 → 高半符号扩展）。
> ⑤ **`mov.f32`**：`is_load_or_mov` 漏了它（`is_mov_head` 有）→ 一行接头。
> 判据：golden `ldg_constant` / `ld_e_generic` + `test_lower` 四条 + 三条真机 e2e；
> 反向验证两次（去掉 `.CONSTANT` 的 bit15 → golden 红；U64 宽度码改成 0x800 → e2e 红）。
> **同轮两个真机才暴露的坑**（记在 `spike/lowcost-batch/README.md`）：
> (a) **`setp.eq.s64` 的 EQ 快路是真机错的** —— 两条 ISETP 相邻时第二条读第一条刚写的
> 谓词得假（比较恒 false）；垫一条 `NOP` 就对，根因未查（我们不填调度/等待位）。
> 其它关系走 3 条 ISETP 的形态，实测无此问题。
> (b) `parse_addr_tok(tok, tok, off)` 入参与出参同一个 string → `std::out_of_range`
> （对 5 字符串 substr(6)）；`lower_gaps.py` sweep 到 `ld.shared.v4.f32 … [%rd58+-8]` 时崩。
> **同一轮修了 `lower_gaps.py` 的两处误归类**：`未知参数` 里混着「device call ABI 的
> callseq 没被改写」，`call.uni`/`st.param.b64`/`ld.param.s32`/`and.b64` 原来落到 `??`。
> 顺带把 `word2_of_mem` / `format_mem_insn` 改成表驱动（加 shared 宽度后 CCN 到 12–13）。

> **覆盖率的量法（2026-12-22 复测）**：把 hacc `build/` 下
> **86 个带 `.entry` 的 kernel** 喂 `ctxas lower`，只看**第一条**错误 ——
> **52 个能 lower（60%）**。全部自带 `--baseline`。
> （分母已剔掉 13 个没有 `.entry` 的 spike 产物 —— 它们**永远过不了**，`lower_coverage.py`
> 现在单独报数；老写法 `37/99` 里含 13 个不可能项。）
> （`cvta.to.global`+`ld.global` 1 → 6 → `mul.wide` 6 → 13 → 64 位算术改成报错 13 → 6 →
> 真做了 `add.s64/u64` 又回 **13** → `mov.b32` **13 → 20** → `%ntid` **20 → 22** →
> shared 访存 + shared 符号 **22 → 22** → `bar.sync` **22 → 25** →
> 谓词按使用分配 + 访存偏移 **25 → 25** → `.u32` shared 标量 + 符号名做地址 **25 → 28** →
> struct 参数 + 向量加载 **28 → 31** → 谓词复用 **31 → 31** → `%SPL` + local **31 → 31** →
> `mov` reg-reg + ⑤ 去声明数门槛 **31 → 31** → `mad.lo.s32` **31 → 31** →
> `cvt.rn.f32.s32/u32`（I2F）**31 → 34** → `shr.s32/u32`（SHF.R）**34 → 35** →
> `max/min.s32/u32`（IMNMX）**35 → 36** → `mov.pred` **36 → 37** → `fma.rn.f32` **37 → 38** →
> `mul.lo.s32` **38 → 39** → `abs`+`selp` **39 → 41** → `prmt`+`shf.wrap` **41 → 43** → F2I **43 → 45** →
> FSETP+`abs.f32` **45 → 46** → `sub.s64` **46 → 47** → `setp.*.s64` **47 → 49** →
> device call 内联 **49 → 50** → 全局变量区（`c[0x4]`）**50 → 51** → `.const`（`c[0x3]`）**51 → 52** →
> `atom.global.*`（ATOMG / ATOMG.E.CAS）**56 → 58** → 位操作小件（not / popc / clz / brev /
> neg.s32 + 裸名字寄存器）**58 → 60**。
> 后六步里前五步是**阻塞下移**（谓词超限 5→0、`%SPL` 7→0、寄存器超 256 2→0、
> `mov` reg 4→0、mad 5→0），**最后一步是真解锁**：`tests/e2e_incrdecr` +
> `spike_gaps/incrdecr_e2e`（`cvt.rn.f32.s32`）、`tests/template_device_naming`
> （`cvt.rn.f32.u32`）。）
> **当前阻塞分布（2026-12-22 复测，`lower_coverage.py --top 40`；36 个卡住的产物）**：
>
> - **结构性**：符号地址 7（`g_cnt` 3 / `g_sum` / `g_counter` / `g_seq` / `.const c_scale`）→ ⑥；
>   动态 shared 1（`s_dyn` = `.extern .shared`，要 uniform 通路）；device call ABI 4
>   （`vprintf` 2 + 实参 `paramN` 没 `st.param` 2）；`wmma.load` 4（`.a` 3 + `.c` 1）；
>   `cp.async` 2。
> - **单条指令 / 形态**：`ld.global.uN` 2、`cvt.rn.fN.fN` 2、`sqrt.rn.fN` 2，
>   另 `mul.lo.sN`、`st.shared.fN`、`selp.uN`、`not.bN`、`mov.fN`、`ld.global.nc.f32`、
>   `cvt.uN.uN`、`lld.param.uN`、`trap`、`bar.warp.sync` 各 1。
> - **疑似解析缺陷（不是「缺指令」）**：`e2e_sync_red`（立即数被当成虚拟寄存器）、
>   `e2e_logical_ptr`（`%SP`）—— 先看一眼再定。
>
> **下一步顺序（2026-12-25）**：`ld.local.s8`（`e2e_compound`）→ 其余小件（`sqrt.rn.f32` /
> `ld.param.s32` / `st.param.b32` / `trap` / `membar.gl` / `bar.warp.sync` / `ld.global.u64` …）。
> ✅ **`shl.b64`（2026-12-25）**：`SHF.L.U32 lo` + **`SHF.L.U64.HI hi, a_lo, N, a_hi`**
> （同 opcode 0x7819，w2 = 0x00010200|Rc；N=0/32/33..63 走搬字），覆盖率 **68 → 69 / 86**。
> ✅ **`e2e_wmma_half` 真机对照一致**（`spike/f16/cmp_wmma_half.py`）—— 根因是 `parse_by_table`
> 漏了 `{"SHF.L.U64", parse_shfl_u64}`：`emit-text` 把 `SHF.L.U64.HI` 解析回 `SHF.L.U32`（w2 掉成
> 0x6ff）→ 高半错 → 下标越界。**golden 的字节档抓到的**（文本档看不见）。
> ⚠️ 同轮修了两个真 bug：① **`cvta.shared.u64` 不是别名**（shared 偏移 → generic =
> `c[0x0][0x18]+s`；当别名只在 `ld.shared`/`st.shared` 后才碰巧对，`wmma.load` 这类 generic
> 访存拿 0xc 当地址 → 700）；② **`ld.local.s32 %rdN` 要补高半**（且只在 dst 是 64 位 vreg 时补）。
> ⚠️ **harness**：`rebuild-cubin` 会丢 `.nv.shared.*`（SHT_NOBITS）→ generic 访 shared 就 out of
> bounds；`cmp_wmma_half.py` 改成原地换 `.text` 字节 + 补 `sh_info` regcount 高字节 +
> `.nv.info` 的 EIATTR_REGCOUNT(0x2F)。
> ✅ **`%rs<N>` 16 位寄存器第一批（2026-12-25）**：`.b16/.u16/.s16/.f16` 声明进 `bits_of_type`（16 →
> 占 32 位槽的低半）；`cvt.rn.f16.f32` → **`F2FP.F16.F32.PACK_AB`**（0x723e）、`cvt.f32.f16` →
> **`HADD2.F32 Rd, -RZ, Ra.H0_H0`**（0x7230）、`cvt.u16.u32`/`cvt.u32.u16` → `LOP3 & 0xffff`、
> `cvt.u32.u64` → 取低字；`selp.u16` → SEL；`setp.*.s64` 加**立即数**形态（搬进合成寄存器对）；
> `st.local.b16`/`ld.local.b16` → `STL/LDL.U16`。真机对照：`spike/f16/cmp_half.py`（`e2e_half_convert`
> 与 ptxas 的 cubin 逐字一致）；覆盖率 **65 → 68 / 86**。
> ✅ **`cp.async` 族（2 / 8，+2）2026-12-25 落地**：`cp.async.ca|cg.shared.global [d],[s],N` →
> `LDGSTS.E[.BYPASS][.64|.128]`；`commit_group` → `LDGDEPBAR`；`wait_group N` → `DEPBAR.LE SB0, N`；
> 真机与 ptxas 逐字一致（`spike/cp.async/cmp_cp_async.py`）；覆盖率 **63 → 65 / 86**。
> ⚠️ 顺手订正既有 bug：shared 访存的 `w2` 去掉 `0x4000`（那是 `.X4` 字索引档）——
> 以前 lowering 传字节偏移、编码按字索引缩放 → 只要 shared 地址非零就 4 倍化（真机 700）。
> `%rs<N>` 16 位寄存器（7 / 19，级联）→ 其余小件（`selp.u16` / `ld.global.u16` /
> `ld.local.s8` / `mul.rn.f32` 立即数 / `and.b64` / `setp.*.s64` 立即数 …）。
> ⚠️ **`mul.lo.s64` 不是小件** —— ptxas 拿 3×`IMAD.WIDE.U32` + `IADD3`/`IADD3.X` 约 6 条展开
> （`spike/misc-batch/` §5），要单独一轮。
> 完整的「只差它」表见 [instruction-gaps.md](instruction-gaps.md) §7。
>
> ✅ **第 1 步小件批（2026-12-24）**：`neg.s32`（IADD3 三源取负）/ `not.b32`（LOP3 LUT 0x33）
> / `popc.b32`（POPC 0x7309）/ `brev.b32`（BREV 0x7301）/ `clz.b32`（**FLO.U32 0x7300 +
> `IADD3 Rd,-Rd,0x1f,RZ`**，不是一条指令；一源取负 = **w2 bit8**，与 neg 的 w1 bit31 不同位）
> + **裸名字寄存器**（块作用域 `.reg .s32 temp;`：`parse_reg_decl` / `Emitter::vreg_key`，
> 只认**声明过**的裸名）。判据：golden `bits.txt`（6 行 ptxas -O0 实测）+ `test_lower:
> check_bits` + 真机 `u32_bits_e2e`（n=10 → 148）。反向验证两次（去 `iadd3_neg_a` 的 0x100 →
> golden + e2e 双红；`w2_flo` 写 0 → golden 红、**e2e 抓不到**）。
> **覆盖率 58 → 60**（`e2e_int_builtins` / `e2e_atomics` 通了）。
> review 后补三处：① 裸名字 key 加 `@`（防与 `%temp1` 撞）；② `iadd3_neg_a` + 进位形态
> **没量过 → 编码器拒**（`EncodeError::BadOperandCombo` + `test_neg_a_combo_rejected`）；
> ③ 订正 SKIP 数（没 `nvcc` 时 **46 条 e2e / 74 条里 28 条通过**）。
>
> ✅ **`atom.global.*` → ATOMG 已落地（2026-12-24）** —— `Op::Atomg`(0x79a8) /
> `Op::AtomgCas`(0x73a9) + `Insn::{atom_op, atom_type, atom_new}`；`w0_atom` / `w1_atom` /
> `w2_atomg` / `format_atomg`（encode）、`parse_atomg`（拆 4 个小函数压 CCN）、
> `emit_atom` / `atom_fields` / `atom_operand` / `synth_reg`（lower）。
> **字段**（[`spike/atom/`](../spike/atom/README.md)）：`w0 = 0x79a8 | dst<<16 | addr<<24`、
> `w1 = 值寄存器 | 偏移<<8`、`w2 = 0x081ee1c4 | op<<23 | type<<9`（op：ADD0/MIN1/MAX2/INC3/
> DEC4/AND5/OR6/XOR7/EXCH8；type 0=u32·b32、1=s32、2=64 位、3=f32、5=s64、6=f64）；
> `cas` 是另一个 opcode（w1 = compare、`w2 = 0x001ee100 | type<<9 | new`）。
> **实现上三条**：① 立即数**没有槽** → 先 `MOV` 进**合成临时寄存器**（`synth_reg`，key `tt#1`
> /`tt#2`，走同一张 `ranges_` 参与分配）；② 偏移走 **w1 高 24 位**（与 STG 同一个字段）——
> ptxas -O0 自己走 IADD3，我们走字段，**真机由 `u32_atom_off_e2e` 断言**；
> ③ generic（无 `.global`）/ `.shared` / `.local` 一律**明确报错**。
> **判据**：golden `tests/golden/sass/atomg.txt`（29 行 ptxas -O0 实测 + 1 行**自定约定**的
> 偏移行）+ `test_lower: check_atom` + 真机 `u32_atom_e2e`(21) / `u32_atom_off_e2e`(1) /
> `u32_atom_cas_e2e`(94)。**反向验证两次**：丢 w1 偏移 → `u32_atom_off_e2e` 红；
> `op << 23` 改成 `<< 22` → golden 19 条形态断言红。
> **覆盖率 56 → 58**（`e2e_atomic_incdec` / `spike_atomic/atomic_incdec` 通了）；`e2e_atomics`
> 还差 `neg.s32` + 裸名字寄存器 `temp`；`e2e_atomic64` 卡 64 位 ld/st。
> 负向用例的宿主又换人：`test_lower` 那条「不支持的语句」原拿 `atom.global.add.u32` 当宿主
> → 改成 **`membar.gl`**（刻意不做，能活得久）。
> 指令类里 `cvt.*` 还是块头最大，但**剩下的几种形态是不同的指令**
> （`cvt.sN.sN` 整数扩展、`cvt.rn.fN.fN` 是 f16、`cvt.uN.uN` 截断）—— 不是「把 I2F 放宽一点」。
>
> ⚠️ **`.u32` shared 标量 + 符号名做地址**（2026-12-19）：hacc 产物里有
> `.shared .align 4 .u32 __shared_A_$_0;`（标量，不是 `.b8` 数组）+ `st.shared.u32 [__shared_A_$_0], %r`
> （**符号名直接做地址**，不经 `mov.u64`）。ptxas 编成 `STS [RZ], R0`（addr_reg = RZ、偏移进 imm）。
> 偏移规则与 `.b8` 数组一致（按声明顺序累加，`.u32` 大小 4）。
> 效果：覆盖率 **25 → 28**（+3）。
>
> ⚠️ **谓词按实际使用分配**（2026-12-19）：LLVM 后端批量声明 `%p<9>` / `%p<25>`，
> 实际只用几个 —— 按声明数分配会撞「谓词声明超过 6 个」的上限。**优先老路**
> （按声明数不超限 → 保持 `%p<N>` → P<N-1> 的映射，行为不变）；超限时才按使用压缩。
> 效果：谓词超限 **10 → 5**（5 个产物前进到下一层阻塞）。
>
> ⚠️ **访存地址偏移**（2026-12-19）：`st.global.u32 [%rd1+4], %r9` 这种带偏移的地址
> （`%rd1+4` 被 tokenize 成一个 token）。偏移进 `insn.imm`（编码器存原值，不 <<6）。
> 效果：未声明虚拟寄存器 **5 → 0**（5 个产物前进到下一层阻塞）。
>
> ✅ **`mad.lo.s32` 2026-12-19 已做（阻塞 5 → 0）** —— `IMAD Rd, Ra, Rb, Rc`：
> `Rd` = w0.byte2、`Ra` = w0.byte3、`Rb` = **w1**、`Rc` = **w2 的低字节**；
> opcode 随 Rb 的类型变：reg `0x7224`（与 IMAD.MOV.U32 同一档）/ imm `0x7824`
> （**不能**用 0x7424 —— nvdisasm 报 `imad__RRsI_RRI` undefined：那个 opcode 不接受非 RZ 的 Ra/Rc）；
> w2 还要 **0x200**（signed → nvdisasm 显示 `IMAD`，无它显示 `IMAD.U32`）。
> 实现：`Insn::rc_reg`（Rc）+ `Insn::imad_signed`；`emit_mad` → `Op::ImadImm`(0x7824) /
> `Op::ImadMovReg`(0x7224)。golden `imad_signed` + `check_mad` + 反向验证（去 0x200 → 红）。
> ⚠️ 仍**不做** ptxas 的 `LEA` 强度削减（2 的幂乘数）：我们一律发 `IMAD`，语义一样。
> ⚠️ `mad.lo.s32 %r, %r, imm, imm`（c 也是立即数，hacc 里有 1 条）→ 明确报错。
>
> ⚠️ **`mov.u64` 不是独立收益**（2026-12-19 实测）：把 18 个产物的第一条 `mov.u64` 临时
> 换成 `mov.u32` 后，**没有一个能过** —— 每个都立刻卡在下一个阻塞（`g_cnt` / `__shared_*` /
> `%SPL` / `st.shared` / `add.s64`）。所以「做完 `mov.u64` 就 +1」是错的：
> **它必须和「符号地址 + shared/local 访问」整条链一起做**。
>
> **`spike/shared-symbol/`（2026-12-19）结论**：`mov.u64 %rd, __shared_*` 在 SASS 里是
> **立即数偏移**（`STS [RZ]` / `STS [0x200]`），**按声明顺序累加大小**（文档没规定，
> 是 ptxas 实现细节 → 必须实测）；`mov`+`add` 的链整体折成带偏移的 `STS`；
> **动态 shared（`.extern .shared`）走 uniform register**（`ULDC UR4, c[0x0][0x160]` +
> `STS [UR4]`），ctxas 现在没有这条路径。
> **量法已固化成脚本**：`tests/scripts/lower_coverage.py`（ctest `lower_coverage`，
> 基线 **50** —— 现值以 `tests/CMakeLists.txt` 里的 `--baseline` 为准，别在文档里抄第二份）。
> 新指令落地后**同步改 CMakeLists 里的 `--baseline` 与本节数字**，否则这条会红 —— 这是故意的。

> ⚠️ **能 lower 的 50 个仍要当心**：**其它** 64 位形态（`mul.lo.s64` / `st.global.f64` /
> `setp.*.f64`…）仍是明确报错；已做的 64 位只有 `add` / `sub` / `neg` / `shr` / `setp` /
> `cvt` / `mul.wide`（`add.s64` 是真两半 —— 进位走 P6）。

> ⚠️ **全局符号做地址（`g_counter` 等）没做**（2026-12-19 调研后放弃）：
> `ld.global.u32 %r2, [g_counter]` / `st.global.u32 [g_counter], %r3` ——
> ptxas 编成 `MOV Rn, c[0x4][0x0]`（地址从 **c[0x4]** 读，不是 c[0x0]）+
> `LDG.E Rd, [Rn.64]`。**bank 号在 w1 bit 24..31**，且 `c[0x4]` 对应 **1**（不是 4）——
> 这条已实测（改字节 → nvdisasm 判定）。
> **但**：ctxas 的 cubin 生成器**只构建 constant0（c[0x0]）**（`build_constant0`），
> **没有 c[0x4]** —— 真机上 `c[0x4][0x0]` 读到垃圾（实测 e2e 报「sync 失败（非法地址/越界）」）。
> 要做它必须**同时**给 cubin 加全局变量区（另一套 ELF 段 + 符号表）—— 工作量比预想大，
> 本轮试过后**回滚了**（实现 115 行，全撤）。
> → **2026-12-22 spike 已过**，规格见 [`spike/cubin-global/`](../spike/cubin-global/README.md)
> 与上面 ⑥。
>
> ⚠️ **`%SPL`（local 栈指针）也没做**：`mov.u64 %SPL, __local_depot0` + `add.u64 %rd, %SPL, N`
> + `st.local.u32` —— 后面接 `st.local` / `ld.local`（ctxas 不支持），
> 且 `%SPL` 不是合法虚拟寄存器名（`split_vreg` 要求以数字结尾）。
> 5 个产物卡在这里，**链很长**（st.local + atom.global + 内联汇编块 `{`）。

- [x] **架构整理（P1）：表驱动分派**（2026-12-20）—— `lower` 的 `emit_other`（`kHeadTable`）、
      `parse` 的 `parse_by_table` + `op_from_mnemonic`、`encode` 的 `word0_unary` / `word2_unary`
      都换成表（**加一条指令 = 加一行**）。删了 `is_arith` / `emit_arith_special` /
      `parse_reg_insn` 的 I2F 分支；CCN=10 的函数 **20 → 17**。
      ⚠️ 表内**顺序即优先级**（`mul.wide.` 必须在 `mul.` 前）；反向验证：把 `mul.` 提到前面 →
      `test_lower` + `u32_mulwide_e2e` 红。
      **第二轮也做完了**：`word0_special` / `word1_for` / `word2_of_reg` / `to_string_special` /
      `format_reg_insn`（encode）、`arith_op` / `emit_load` / `emit_store`（lower）——
      「按指令分派」的链**全部表化**，CCN=10 的函数 20 → **12**（剩下 12 个不是分派链：
      CLI 参数解析 / cubin writer / `reg_of` / `pred_of` / `emit_ld_param` 等）。
      反向验证：`w1_barsync` 位移 22→21 → `test_sass_encode` 的 `bar_sync 0x1` 行红。
      ⚠️ 陷阱：注入时「删掉表里一行」会让那个 handler 变成 unused-function → **编译失败**
      （`-Werror=unused-function`），测的是旧二进制 —— 要选「改值不改引用」的注入。
- [x] **架构整理（P2）：`lower.cpp` 按指令族拆三个 TU**（2026-12-20）——
      2622 行 → `lower.cpp` **1520**（骨架：阶段驱动 / 寄存器·谓词分配 / CFG / 公共小工具）
      + `lower_arith.cpp` **364**（算术族）+ `lower_mem.cpp` **504**（访存族）
      + `lower_internal.hpp` **369**（`Emitter` 类声明 + 跨 TU 的类型/辅助函数声明）。
      **只搬定义、不改逻辑**；原匿名空间里的实体改住 `ctxas::codegen::lower_detail`
      （跨 TU 必须给名字），`lower_entry` 前 `using namespace lower_detail`。
      `CMakeLists.txt` 加两个源文件。`make check` 仍 **49/49**、零 SKIP。
      ⚠️ 拆法：脚本按「顶层块」搬（按 `{}` 深度切，**先剥注释与字符串** —— 直接数 `{`
      会被注释里的花括号带偏，第一次就翻车）；头里 `RangeTable` / `kNpos` 必须排在
      `class Emitter` 之前（第一遍编译错就是它）。
- [ ] **架构整理（P3，未做）**：`lower` 的「三遍扫」还是**文本级**的（collect / alloc / emit
      各自重解析同一批 token）。真要降复杂度得上显式 IR + 分配 pass。**先不做**：
      P1/P2 已把「加一条指令」压到「一行表项 + 一个 `emit_xxx`」。
- [x] **架构整理（P0）**（2026-12-20）—— 三条都不是「加指令」，是把**同一件事的重复实现**收掉：
      ① **参数偏移**：`ptx/param_layout` 当唯一实现（原来 lower 只在写了 `.align` 才对，
         `.u32,.u64` 里 u64 落到 0x164 而 ptxas 是 **0x168** —— 静默错值，见上面
         `spike/param-layout/`）；`cubin/nv_info` 也改成调它。
      ② **语句切分**：`lower` 复用 `ptx/statement`（`instruction_positions` +
         `instruction_operands`）→ `{ … }` 不再被当成语句头（首错 `{` → `st.param`）。
      ③ **`spike/README.md` 索引**（31 个目录）+ `lower_coverage.py` 分母剔掉 13 个没有
         `.entry` 的产物（`37/99` → **`37/86`**）。
      `make check` 48 → 49（新增 `test_param_layout`）；两次反向验证（不对齐 / 丢 `@%p`）。
- [x] **`cvt.{rzi,rmi,rpi,rni}.f32.f32` → FRND**（2026-12-21，`spike/frnd/`）——
      **覆盖率没变**（`e2e_round_fma` 还差 `abs.f32` 与 `FSETP`，见下）。与 F2I 同形
      （源在 w1、byte3 恒 0），`w2 = 0x00201000 | (舍入 << 14)`（比 F2I 少「有符号」位）。
      四件套齐；golden `frnd.txt`（4 行）+ `check_frnd`。
- [x] **修掉静默错值：`setp.{lt,le,gt,ge}.s32` 以前按无符号编**（2026-12-21，
      `spike/isetp64/`）—— `format_isetp` 与 w2 都写死 U32（无 bit9）→ `-1 < 0` 判成假。
      语料里 47 个能 lower 的产物中 **10 个**受影响（e2e_sgemm / e2e_loop_control /
      e2e_ternary / byte_perm_funnel …）。
      修法：Insn 加 `isetp_signed` → w2 `| 0x200`（ptxas：`ISETP.GT.AND` w2=0x03f04270
      vs 无符号 0x03f24070）、文本**不写** `.U32`、parse 按助记符反推。
      判据：golden `isetp_signed.txt` + 真机 `u32_setp_s32_e2e`（n=0xFFFFFFFF → 1）；
      反向验证：`isetp_signed=false` → 真机红（得 0）→ 回滚绿。
- [x] **`setp.*.s64`：绕开 `.EX`，用 PTX 的 BoolOp 拼**（2026-12-21，`spike/isetp64/`）——
      `.EX` 的字段摸清了（bit8 = 0x100、`.EX` 时 bit4..6 = 额外谓词）但**语义没验对**
      （真机：高字相等时不管那个谓词真假结果都是假）。**线索来自 `agent_space/ptx-isa-9.5.md`
      §9.7.7.2**：`setp.CmpOp.BoolOp  p, a, b, c` → `p = BoolOp(t, c)`，BoolOp = and/or/xor；
      ptxas 实测它们各占 w2 一个位：**OR = 0x400、XOR = 0x800**。
      于是 64 位比较拼成 2~3 条 ISETP（`emit_setp_64`）：`EQ.AND`（高字相等）→
      `低字 rel .AND 高字相等` → `高字 rel .OR 上面`；临时谓词借 `kCarryPred`（P6）。
      真机 `u32_setp_s64_e2e`；反向验证（OR→AND）→ 红 → 回滚绿。
      **覆盖率 47 → 49 / 86**（`e2e_ptr_diff` / `ptr_diff` 各 44 条指令通了）。
      make check 60 → **61**；baseline 47 → **49**。
- [x] **`shr.u64` + `neg.s64`**（2026-12-21，`spike/shr64/`）—— `shr.u64`：位移 1..31 →
      低半 `SHF.R.U64 Rd, Ra_lo, imm, Ra_hi`（**funnel**，byte3 是 Ra、w2 低字节是 Rc；
      w2 = 0x1200 | rc）+ 高半 `SHF.R.U32.HI Rd+1, RZ, imm, Ra_hi`；**位移 32 是搬字**
      （SHF 位移量只有 5 位）。`neg.s64` = 0 − a（与 sub.s64 同形、第一源 RZ）。
      顺带把 `emit_arith_64` 改成表驱动分派（add/sub/neg/shr），并且 `w0_shfr` 的 byte3
      对 funnel 档也要写 Ra（写死 RZ 会把低字抹 0 —— golden 立刻红）。
      **覆盖率 47 不变**：`e2e_ptr_diff` / `ptr_diff` 下一站是 `setp.gt.s64`（要 ISETP
      的 `.EX` 形态：w2 加 0x100、bit4..6 换成「额外谓词」而不是 7=PT、高半用 signed）。
      测试：golden `shr64.txt` + `check_shr64` / `check_neg64` + 真机 `u32_shr64_e2e` /
      `u32_neg64_e2e`。make check 57 → **59**。
- [x] **`sub.s64` / `sub.u64`**（2026-12-21，`spike/sub64/`）—— 与 `add.s64` 共用进位谓词
      P6：低半 `IADD3 Rd, P6, Ra, -Rb, RZ`、高半 `IADD3.X Rd+1, Ra+1, ~Rb+1, RZ, P6, !PT`。
      **`-` 与 `~` 是同一个 w1 bit31**（只差文本；实测字节一样）。立即数形态同 ptxas：
      低半 `0 - imm`、高半 **0xFFFFFFFF**（⚠️ 不是 `~imm`）。
      顺带修掉一个**静默错值**：`reg_word1` 没置修饰位 → 寄存器源的 `sub.s32` 编出的是加法；
      并让 `-R` / `~R` 前缀在 parse 两侧都认（`emit-text` round-trip 以前对 `-R5` 就打不开）。
      **覆盖率 46 → 47 / 86**（`e2e_pointer_address_space` 通了；同批另两个下一站 `shr.u64`）。
      测试：golden `iadd3_sub.txt`（2 行 ptxas 实测）+ `check_sub64` + 真机 `u32_sub64_e2e`
      （`(o+8)-8 == o`）；反向验证 `lo.negate=false` → 单测 + 真机双红。
      make check 56 → **57**；baseline 46 → **47**。
- [x] **`st.param` / device call：走了 PTX 级内联**（2026-12-21，`spike/call/`）——
      `st.param` 没有自己的指令（参数落 param bank）；`call.uni` → `CALL.REL.NOINC`、
      `ret` → `RET.REL.NODEC R2 (k)` —— 那是整套 device call ABI。
      本轮做的是 **① 内联**（`src/codegen/inline_calls.cpp`，token 流预处理）：entry 里
      每个 `call.uni` 的 callseq 块整块换成 callee 的体（寄存器加 `d<k>` 前缀防撞；
      `ld.param` → `mov`、`st.param [func_retval0]` → `mov` 到调用方 retval 目的地、
      `ret` 丢掉）。限制都**明确报错**：外部函数（没 `.func` 体）/ 递归 / 有分支的 callee。
      **覆盖率 49 → 50 / 86**（`e2e_device_call` 通了，17 条指令）。
      真机 `u32_device_call_e2e`（add2(a,b) → n+7=42）；反向验证（形参都绑第 1 个实参）
      → 70 ≠ 42 红 → 回滚绿。make check 61 → **62**；baseline 49 → **50**。
- [ ] **device call ABI（第 ② 条）** —— `vprintf_ok` / `vprintf_args`（外部函数）、
      `e2e_recursion` / `shapes`（递归）内联救不了。剩余项里最大的一件。
      **2026-12-22 spike 已过**（`spike/call/` 的 `abi_probe.py`，快照 `abi_probe-output.txt`）：
      - cubin **只有一个 `.text.k`**（callee 体就接在后面，无 `.rel.text.*`）；
        多一条符号 **`$k$add2`**（FUNC GLOBAL，`value`=段内偏移）→ 容器要支持「一段多符号」；
      - `CALL.REL.NOINC`：opcode **0x7944**，**w1 = 相对目标**（自身+16+imm，同 BRA），
        w2 = 0x03c00000；`RET.REL.NODEC`：opcode **0x7950**，w0.byte3 = 返回地址寄存器，
        **w1 = 相对函数头的偏移**，w2 = 0x03c3ffff；
      - 返回地址是**绝对 in-text 偏移**（调用方 `MOV R2, 0x40` 自己装）→ 要二次定位；
      - **-O2 那份是优化掉的**：`st.param` 一条指令都没发（参数直接读调用方 param bank 槽）。
        **`--opt-level=0` 才露真约定**（快照 `spike/call/abi_o0-sass.txt`）：形参 **R0 / R2**
        （步长 2）、返回值 **R0**、返回地址 **R3**（调用方 `MOV R3, 0x120` 绝对 in-text 偏移）。
        CALL 自己**不写**寄存器 → 这套约定是**我们自己定的**（与 -O0 一致就行）。
      - ✅ **钉死物理号**（2026-12-22 已做）：`%pin<K>` → R<K-1>（`fixed_phys` 与 `%SPL`→R1 同处），
        `LiveRange::pinned` + 分配器 `reserve_pinned()` 先占号；判据 `check_pinned_reg`
        （① 落 R2；② 别的 vreg 不碰 R2 —— **判据要挑池内的号** R2/R3，R0 不在池里咬不住）。
      - ✅ **编码**（2026-12-22）：`Op::CallRel`(0x7944) / `Op::RetRel`(0x7950)，encode+parse+format
        全通；golden `call_ret` 两行逐字节对 ptxas（只差 w3）；反向验证：w2 底换成 BRA 的
        0x03800000 → 两行红。⚠️ 坑：新助记符**要加进 `is_control_mnemonic`**（否则
        `parse_insn_body` 根本不走 `parse_control`，报「解析失败」）。
      - ✅ **合成语句 + 二遍定位**（2026-12-22）：`call.abi <标签>;` → `CALL.REL.NOINC <回填>`、
        `ret.abi <标签>;` → `RET.REL.NODEC R2, <回填>`（返回地址寄存器固定 **R2**）—— 都复用
        `resolve_branches` 的 `pending_`（`delta*16-16`，与 BRA 同一套）。判据
        `test_lower: check_call_ret_abi`（直接喂合成语句 → 两种指令都要出现）。
      - ✅ **`device_call_abi` 预处理**（2026-12-22，`src/codegen/device_call_abi.cpp`）：
        `st.param [paramK]` → `mov.b32 %pin(2K+1)`；`call.uni (retval0), f, ()` →
        `mov.u32 %pin4, 0` + `call.abi $Lf_f`；`ld.param [retval0]` → `mov.b32 %d, %pin1`；
        callee 的 `ld.param [形参]` → `mov.b32 %fr, %pin(2k+1)`、`st.param [func_retval0]` →
        `mov.b32 %pin1, %fr`、`ret` → `mov.b32 %pin3, %pin4` + `ret.abi $Lf_entry`
        （R3 → R2 再 RET R2）。callee 的体插在 entry 的 `}` **之前**（lower 只扫 entry 的体），
        寄存器加 `f_` 前缀防撞（`@%p1` 是单个 token，@ 要留着）。
        选路：`resolve_calls`（lower.cpp）—— 先试内联，内联报错才试 ABI；两条都不行 →
        两条原因一起报（只看内联那条会误判「只能内联」）。
        判据 `test_lower: check_device_call_abi`（callee 带分支 → 内联拒 → ABI 接手）。
        限制：一份 `.func`、≤2 个 `.b32` 形参；callee 里的**标签不改名**（重名会撞）。
      - ✅ **返回地址的绝对 pc 回填**（2026-12-22）：`retaddr.abi %pin4;` → `IMAD.MOV.U32 Rd,
        RZ, RZ, <imm>`，imm = `(idx+2)*16`（CALL 的下一条的 pc）由 `resolve_branches` 回填；
        并校验它后面**紧跟** `call.abi`（否则报错，不给静默错值）。判据 `check_device_call_abi`
        的第二段：CALL 前一条的立即数必须 == `(call_index + 1) * 16`。
      - **真机 e2e 第一轮（2026-12-22，RTX 4060 / sm_89）**：`spike/e2e-simple/run_e2e.py`
        加了 `--min-insn N`（容器 .text 不够就用**运行时**算术链撑大）+ `ptx_params` 只数
        `.entry` 的参数组（device call 的 PTX 里还有 `.func` 形参和 callseq 的
        `.param .b32 param0/retval0`，全算进去 `cuLaunchKernel` 直接 CUresult=1）。
        实测结论（都是真机/驱动给的）：
        * `ptxas -O0 abi_probe.ptx` 的 cubin 跑通 → 期望值 2 ✅（harness 这条路没问题）。
        * 我们的 bytes：**CALL 能跑**（RET 换成 EXIT 时不炸，只是没回到 caller）；
          **炸在 RET**（compute-sanitizer：`Invalid PC at k+0x110`）。
        * RET 的 w1 必须**指向函数头（pc 0）**：原来走标签 → 标签落在 pc 0x20 → 718。
          改成直接算 `-(idx+1)*16` 后（`pending_ret_`），718 变成别的错 → 这一项对了。
        * 还没解掉：把 callee 放到 ptxas 容器里 `$k$add2` 符号的位置（0x1b0，有 callgraph /
          `.nv.info` 的 frame size / REGCOUNT 10）+ 手工避开寄存器冲突 → 仍然炸
          （700/715/718 之间跳）。**待查**。
        * 顺带发现一个真 bug：callee 的 vreg 与 caller 的**活跃** vreg 撞物理号
          （caller 的 out 指针在 R4/R5，callee 拿 R4/R5 当临时 → 返回后 `STG [R4.64]` 越界）。
          根因：活性分析把 callee 当直线代码的一段，看不到 CALL→callee→返回到下一条的**边**。
      - ✅ **真机 e2e 绿了**（2026-12-22，`run_e2e.py --ptx spike/call/abi_probe.ptx --args 1
        --expect 2 --min-insn 32` → `✅ 数值正确（2）`）。两条**真机实测**的规矩（都带判据）：
        ① `ret.abi` 前必须 **先清 R3**（`mov.b32 %pin4, 0`）—— 不清就 RET 会 trap
        （sanitizer：Invalid PC at RET）；顺序是 `R2←R3` 再清 R3。
        ② callee 的寄存器**不许撞 caller 的活跃值**：`%f_*` 的生命期在 `record_live_range`
        里**保守地从 0 起算**（线性扫描看不到 CALL→callee→返回 这条边）。不这么做 →
        返回后 `STG [R4.64]` 越界（ILLEGAL_ADDRESS）。
        判据：`check_device_call_abi` 补了「RET 前两条 == 清 R3 / R2←R3」+「STG 的指针号
        不被 EXIT 之后的语句写」。
        已知松口：此时寄存器用到 R0..R9（容器 REGCOUNT=8），真机照跑 —— REGCOUNT 是否真被
        硬件执行**未验**；容器侧的多符号（`$k$add2` 符号 / frame size / `.nv.callgraph`）
        也还没做（真机 e2e 不需要它）。
      - ✅ **callee 的谓词与 caller 分家**（2026-12-22）：谓词分配表按**槽号**当 key，
        callee 的 `%f_p*` 原来与 caller 的 `%p<N>` 同槽 → 分到同一个物理谓词。现在
        `pred_slot()` 给 callee 谓词 **+64** 槽，且生命期同 `%f_*` 的 vreg 保守从 0 起。
        判据 `test_lower: check_device_call_abi_preds`（两条 ISETP 的物理谓词必须不同）；
        反向验证做过（去掉 +64 → `caller_pred != callee_pred` 红 → 回滚 → 绿）。
        真机：`spike/call/abi_probe_pred.ptx`（caller 也有 `setp`）→ args 1 ⇒ 2 ✅、
        args 0 ⇒ 99 ✅。
        另修：`run_e2e.py --min-insn` 的算术链 `x = x*3+1` 被 LLVM 折成一次乘加（k 再大也
        只有 24 条）→ 改成 `x = (x*3+1) ^ (x>>5)` 才真的撑得大（768 字节 / 48 条实测）。
      - **hacc 真实产物（`hacc/build/tests/e2e_device_call.ptx`，3 个 kernel / 5 个 device
        函数）**（2026-12-22）：`call_add_scale` 端到端 ✅（inline 路径）——
        `run_e2e.py --ptx ../hacc/build/tests/e2e_device_call.ptx --args 1 --expect 3` ⇒ 3
        （`scale3(add2(tid.x,1))` = 3×1）。顺手修 inline 的两个洞：
        * `call.uni` **void 形态**（没有 `(retval0)` 组，`call.uni setv, (…)`）—— 原来把 `,`
          当 callee 名 → 报「不支持的调用：`,`」（`call_name_at()` 抽出，CCN 12→ok）；
        * `st.param.b64` 也认（`setv(int*, …)` 的第一个实参是指针）。
        剩下两个 kernel 各自卡在别处（**都不是 device-call ABI 的问题**）：
        * `call_void`：`st.u32`（**generic** store）没有 lowering —— ptxas 给的是 `ST.E`
          （不是 `STG.E`），要新编码；
        * `call_forward`：**嵌套调用**（`user → forward_use`，callee 里再 `call.uni`）+
          多 `.func`（ABI 侧 `collect_funcs` 只收一份）。
      - ✅ **`st.u32` → `ST.E` + `mov.b64` 两条搬运**（2026-12-22）—— `st.u32`（generic store）
        opcode **0x7985**（与 STG.E 0x7986 只差 1，w1/w2 相同；见 `spike/st-generic/README.md`）。
        顺手揪出并修掉：`mov.b64` / 64 位形参拷贝原来只发低半（`mov.b32 %f_rd, %rd`）→
        高半是垃圾 → 真机 700。现在 64 位搬运发**两条**（base、base+1）。
        → hacc 的 `call_void`（`setv(int*, int, int)`，3 形参含 `.b64` 指针 + generic store）
        **端到端 ✅ 777**（`spike/call/hacc_call_void.ptx`，从 hacc 产物里切出来的）。
        判据 `test_lower: check_generic_store_and_mov64`（ST.E 存在 + 它前两条是 mov 的低/高半）。
        hacc 三个 kernel 现在 **2/3 通**：`call_add_scale` ✅ 3、`call_void` ✅ 777；
        剩 `call_forward`（`spike/call/hacc_call_forward.ptx`）卡在**嵌套调用 + 多 `.func`**。
      - ✅ **多 `.func` + 前向声明 + 嵌套调用**（2026-12-22）—— hacc 三个 kernel **3/3 全通**：
        `call_add_scale` ✅ 3、`call_void` ✅ 777、`call_forward` ✅ 1。
        * `collect_funcs` 收**多份**定义；`.func … ;`（前向声明，hacc 的 `forward_use`）跳过。
        * 每个 callee 一个**独立 vreg 前缀**（`%f1_`、`%f2_` …）—— 原来都叫 `%f_` → 两个 callee
          的 `%r1` 撞成同一个 vreg（真机 715/quirk）。`is_callee_key()`（lower）跟着改成认
          `f<数字>_` 这种 key（`%f_` 的老判据会失效）。
        * 嵌套 callee（体里还有 `call.uni`）：进体先把**自己的返回地址**（R3）抄进自己的槽
          `%<prefix>q<k>`，`ret` 时从槽里搬 R2（内层 call 会把 R3 改成它自己的）——
          ptxas -O0 同款。内层 callseq 走同一套 caller 改写（`in_callee` 时 vreg 要按前缀改名）。
        * **REGCOUNT**：harness 加 `bump_regcount()` —— `.text.*` 的 `sh_info` 高字节
          (= `SHI_REGISTERS`) 抬到 32。不抬 → 用 20 个寄存器（R0..R19）的 `call_forward`
          **必炸 715**（容器只声明 8；≤16 的 probe 侥幸能跑）。`rebuild-cubin` 还不重算这个
          字段（**该做**）。
        判据 `test_lower: check_device_call_abi_nested`（两条 CALL / 两条 RET；嵌套 callee 的
        RET 源不是 R3）。
      - ✅ **`rebuild-cubin --regcount=N`**（2026-12-22）—— `.text.*` 的 `sh_info` 高字节
        （= `SHI_REGISTERS`）写成 N；0/不给 = 不动。harness 改成 `max_reg(sass)+1` **向上取整
        到 8 的倍数**再传（删掉手工改字节的 `bump_regcount`）。
        ⚠️ **N 必须是 8 的倍数**（硬件分配粒度）：实测 `call_forward`（用到 R19）
        rc=20 → 仍 715、rc=24 → 通。这条也写进了 CLI 的注释。
      - ✅ **ABI 侧形参 >2**（2026-12-22）—— 形参 k → **R(2k)**（R0、R2、R4、R6 …，跳过
        R1 = SPL 与 R3 = 返回地址）；`.b32`、≤8 个（别的明确报错）。
        spike `spike/call-params/`：ptxas -O0 对 4 个形参用的是 R0、R2、R3、R4（**它自己挑的**，
        不是固定 ABI —— `.func` 与调用方同模块，所以没有跨模块的寄存器契约； unsere 那套
        自洽即可）。
        真机：`spike/call-params/p4.ptx`（4 个 `.b32` 形参 + 分支）→ **✅ 10**（1+2+3+4）。
        判据 `test_lower: check_device_call_abi_4params`（第 3/4 个实参进 R4/R6）。
      - ✅ **容器多符号 `--funcs=name:offset[:size]`**（2026-12-22）：在 `.text.<k>` 里再添
        **FUNC 符号**（device call 的 callee）。ptxas 的 callee 符号是
        `GLOBAL|FUNC|other=0` + `st_value` = 段内偏移 + `st_size`（实测 `$k$add2`：
        0x1b0 / 0x150）；主 kernel 的 `other` 才是 0x10 —— 照抄。
        验证：`cuobjdump -symbols` 出现 `STT_FUNC STB_GLOBAL STV_DEFAULT $k$user /
        $k$forward_use`（kernel `k` 仍是 `STO_ENTRY`）；带 `--self-symtab --funcs=…`
        的 cubin 真机仍 ✅ 1。
        另查明：`.nv.callgraph` / `.nv.rel.action` 两个段 nvcc 的无调用 kernel 与 ptxas 的
        调用 kernel **字节完全一样**（都是那 32 / 16 字节的定值）→ 跟 call 无关，**不用动**。
        还没做：`.nv.info` 里 callee 的 `EIATTR_FRAME_SIZE` / REGCOUNT（ptxas 有；driver
        目前不要）；harness 还没自动算 callee 的 offset（得先从 `lower` 拿 label 位置）。
      - ✅ **`lower --labels` + harness 自动 `--funcs=`**（2026-12-22）：
        `ctxas lower <ptx> --labels` 在指令之间插 `# label <名> @0x<偏移>` 注释行（`Lowered`
        加了 `labels`；`Emitter::labels()` 露出来；渲染抽成 `lower_text()`、拷贝抽成
        `fill_labels()` —— 两处 CCN 回到阈值内）。harness 解析 `$Lf_<callee>` 标签 →
        `--funcs=$k$<名>:0x<off>:0x<size>`（size = 下一个标签 − 自己，最后一个 0 → 到段尾）
        + `--self-symtab`。真机：`call_forward` e2e 打出「callee 标签 2 个」并 ✅ 1；
        6 个 e2e 全绿。
      - ✅ **ABI 侧 `.b64` 形参**（2026-12-22）—— 形参 k 的 `.b64` 占 **R(2k)、R(2k+1)**
        两个号（k=0 → **R0、R1**）；`st.param.b64` / `ld.param.u64` → **`mov.b64`**
        （lower 拆两条并**钉住高半**：新 `pin_hi()` —— 不钉的话分配器会把 R(2k+1) 分给别的
        vreg）。64 位**返回值**明确报错（约定是 R0 一个号）。
        真机：`spike/call-params/p64.ptx`（`.b64` 指针 + 2 个 `.b32`，callee 带分支 →
        ABI 路径）→ **✅ 4242**。判据 `check_device_call_abi_param64`（R0/R1 一对）。
        顺带把 `--regcount` 的规矩钉正：**8 的倍数、且严格 > max+1**（实测 max=15 →
        rc=16 → 715、rc=24 → 通；max=19 → rc=20 → 715、rc=24 → 通）—— harness 取整改成
        `((max+1)//8 + 1) * 8`。
      - ✅ **模块级 `.nv.info` 重写**（2026-12-22）：`rebuild_symtab` 时按**新**符号下标重写
        `.nv.info`（实测 nvcc 容器重建成 **0 字节**）：
        `04 <attr> <size=8> <sym:u32> <value:u32>` 每 12 字节一条 ——
        `0x2f` REGCOUNT{k, --regcount}、`0x11` FRAME_SIZE{每个 callee, 0} + {k, 0}、
        `0x12` MIN_STACK_SIZE{k, 0}（pxtas 的顺序照抄）。`rebuild_symbols` 里抽
        `rewrite_module_nv_info()`（CCN 12 → ok）。真机：带它跑 ✅ 1；符号下标核对：
        k=0x0b / $k$user=0x0c / $k$forward_use=0x0d，`.nv.info` 里引的就是这三个。
        判据 `test_nv_info: test_module_nv_info_matches_ptxas_bytes`（**逐字节**对 ptxas 的
        48 字节样本 + 无 callee 36 字节 + regcount=0 → 24 字节）。
      - ✅ **`.b64` 返回值**（2026-12-22）—— `st.param.b64 [func_retval0]` / `ld.param.b64
        [retval0]` → `mov.b64`（占 **R0、R1**，与 `.b64` 形参同一套号）。去掉了那条
        「64 位返回值还没做」的报错。
        真机：`spike/call-params/p64ret.ptx`（callee 把 `.b64` 形参原样当返回值还回来，
        带分支 → ABI；entry 用返回值当地址写 4242）→ **✅ 4242**。
        判据 `check_device_call_abi_ret64`（callee 写 R0/R1 一对、caller 从 R0/R1 读一对）。
      - ✅ **`.nv.info` 段头补齐**（2026-12-22）：`to_out_sections(keep=false)` 把 `.nv.info`
        降成 **SHT_NULL 占位**（type 0 / align 1 / 空 / link 0），重写内容时得把段头也补上：
        `type = 0x70000000`（CUDA_INFO，ptxas 值）、`align = 4`；`link`（ptxas = 3 → `.symtab`）
        要在 **占位那一步**就挂 `link_name = ".symtab"`（`build()` 里 links 在
        `maybe_rebuild_symbols` **之前**算好，事后设 link_name 没用）。
        核对（`cf_self`）：`.nv.info` type=0x70000000 link=3 align=4 size=60 —— 与 container /
        ptxas 的段头一致。真机：8 个 e2e 全绿 + 不带 `--self-symtab` 的路径也 ✅ 1。
      - ✅ **嵌套 callee 带 `.b64` 形参**（2026-12-22）：`outer → leaf` 两层都有 `.b64`
        形参 —— **不用改代码就通**（内层 callseq 走 `caller_st_param` 的前缀路径：
        `%rd1` → `%f1_rd1` 再 `mov.b64 %pin1, %f1_rd1`）。
        真机：`spike/call-params/pn64.ptx` → **✅ 4242**（顺带验证了**负偏移的 CALL**：
        内层 call 往回去调 leaf，imm = 0x1f0+0x10-0x160 → 0xa0）。
        判据 `test_lower: check_device_call_abi_nested_b64`（2 CALL / 2 RET；R0/R1 对搬
        ≥2 次 = entry→outer 与 outer→leaf 各一次）。
      **下一步**：① `hacc` 的更多产物；② 多 `.text.*`（多个 kernel / 多个真 FUNC 符号）——
        现在 `rewrite_module_nv_info` 假设只有一份 `.text.*`。
- [x] **cvta 四族全折**（2026-12-21，`spike/cvta-fold/` 追加）—— `cvta.shared.u64`
      （hacc 21 次）/ `cvta.local.u64`（1）/ `cvta.to.local.u64`（1）与原来的
      `cvta.to.global.u64` 一样**不产指令**（ptxas 实测：shared 走窗口基址
      `c[0x0][0x18]`、local 走算出来的栈基址）→ 都记别名 `d = s`。
      判据：`is_cvta_alias(head)`（表驱动）；`emit_cvta_global` 更名 `emit_cvta_alias`。
      测试：单测 `check_cvta_shared`（STS/LDS 同一个地址号 + 那个号**被写过** —— 后者
      才抓得到「别名没接上」，注入实测地址号会变成没人写过的 R8）+ 真机 e2e
      `u32_cvta_shared_e2e`（shared 里存 n 再读回 → out[0] = n）。
      **覆盖率没涨**（46 不变）：堵它的 5 个产物下一站是 wmma.load（3）/ st.param（1）/
      `%SP`（1），都是大件。头号阻塞因此变成 **st.param.bN 4**。
      make check 55 → **56**。
- [x] **`setp.{eq,ne,lt,le,gt,ge}.f32` → FSETP**（2026-12-21，`spike/fsetp/`）——
      ⚠️ 原先按**整数** ISETP 编（比位模式：`-1.0f > 0.0f` 会成真）= **静默错值**。
      opcode reg 0x720b / imm 0x780b（常量 bank 0x7a0b）；**与 ISETP 同一个位域**
      （dst<<17、combine<<23、Ra 在 w0.byte3），差别是**比较码 4 位**（bit12..15）且
      **没有** 0x70 的 U32/S32 尾（骨架 0x03f00000）。码 0..7 与 ISETP 同一套，PTX 的
      有序比较直接对上（**不**取反谓词）；8..15 是无序档，`setp.*u.f32` 语料里没有 → 不认。
      四件套：Op::FsetpReg/FsetpImm / w2_fsetp + format_fsetp / parse（与 ISETP 共用
      parse_isetp_ops，只换 opcode）/ lower 的 `setp_float_fixup`。
      测试：golden `fsetp.txt`（3 行 ptxas 实测）+ 真机 e2e `min_fsetp`（-1.0f 与 0.0f：
      整数比较会得 1065353217、浮点得 1065353216 —— 差 1 立刻红）+ 反向验证做过。
- [x] **`abs.f32` → `LOP3.LUT Rd, Ra, 0x7fffffff, RZ, 0xc0`**（2026-12-21）——
      ptxas 用的是 `FADD Rd, |Ra|, -RZ`（w2 的 0x200 = |Ra|、w1 bit31 = -RZ）；
      ctxas 走**已有的 LOP3 立即数路**清符号位（那条路的编码早验过），语义等价
      （fabs 就是清符号位：-0.0 → +0.0）。`neg.f32` 的位（w2 的 0x100）探到了但没实现
      （语料里没有）。
- [x] **覆盖率 45 → 46 / 86（53%）**：`e2e_round_fma` 整条通了（49 条指令）。
      baseline 45 → **46**；make check 54 → **55**（新增 `u32_fsetp_e2e`）。
- [x] **`cvt.{rzi,rmi,rpi,rni}.f32.f32` → FRND**（2026-12-21，`spike/frnd/`）——
      与 F2I 同形（源在 w1、byte3 恒 0），`w2 = 0x00201000 | (舍入 << 14)`（比 F2I 少
      「有符号」位）。golden `frnd.txt`（4 行）+ `check_frnd`。
- [x] **`cvt.{rzi,rmi,rpi,rni}.{s32,u32}.f32` → F2I**（2026-12-21，`spike/f2i/`）——
      **覆盖率 43 → 45**（`range_for` + `e2e_range_for`；这两个产物**只差这一条**）。
      与 I2F 同形：dst = w0.byte2、源在 w1、byte3 恒 0；`w2 = 0x00203000 |
      (有符号 ? 0x100 : 0) | (舍入 << 14)`（rn=0/rm=1/rp=2/rz=3）。四种舍入都做了（探针
      全拍过）。`lower.cpp: f2i_form`（表驱动：前缀 → 舍入）+ `emit_f2i` + `parse_f2i`
      + encode 的 `w2_f2i` / `format_f2i`（文本与 nvdisasm 同形：`F2I.TRUNC.NTZ`、rni 省略
      舍入名）。
      测试：golden `f2i.txt`（5 行）+ `check_cvt_more` + 真机 `u32_f2i_e2e`（3.75f 四种舍入
      → 3+3+4+4 = **14**；舍入位写错就变 16）。反向验证：`w2_f2i` 的舍入位移位写死 0 →
      golden 4 行 + e2e 红。
      ⚠️ 探针：源直接读参数会被 ptxas 折成常量 bank（opcode 0x7b05）→ 看寄存器源要先算一步。
- [x] **`cvt.u64.u32` / `cvt.s64.s32`**（2026-12-21，`spike/cvt64/`）—— **覆盖率没变**
      （做完卡在 `sub.s64` / `mul.lo.s64`，见下）。ptxas 走 **UR**（`USHF.R.S32.HI UR4` +
      `HFMA2.MMA` 造 0）；ctxas 没有 uniform 通路 → 普通寄存器对：低半 `IMAD.MOV.U32 Rd, RZ,
      RZ, Rs`，高半 `0` / `SHF.R.S32.HI Rd+1, RZ, 0x1f, Rs`。测试：`check_cvt_more` 的形态断言
      （高半必须是 `…, RZ` / `SHF.R.S32.HI …, 0x1f, …`）。
      **下一步要做完这条链**：`sub.s64`（`ptr_diff` / `e2e_ptr_diff`）、`mul.lo.s64`（`rec_check`）。
- [x] **`prmt.b32` → PRMT + `shf.l|r.wrap.b32` → SHF.L.W.U32.HI / SHF.R.W.U32**
      （2026-12-21，`spike/prmt/` + `spike/shfwrap/`）—— **覆盖率 41 → 43**（`byte_perm_funnel`
      与 `e2e_byte_perm_funnel` 两条都通了）。两条是**同一条链**：只做 prmt 停在 `shf.l.wrap`。
      PRMT：`Rd`=w0.byte2、`Ra`=w0.byte3（数据字 a）、**w1 = 选择子**（reg 0x7216 / imm 0x7816）、
      **w2 低字节 = 数据字 b**；⚠️ ptxas 还有一种 `0x7616`（把 w1 与 w2.low 换位，好让常量 bank
      进 w1）—— ctxas 不发。
      SHF.W：三源（Ra = 低字、w1 = 位移量、w2.low = 高字），w2 = `0x400 | 0x200 | 0x800 |`
      `(左移 ? 0x10000 : 0x1000) | b`；**两个方向同一条约定**（{b 高, a 低}）。
      ⚠️ **`w0_dst_rz` 坑**：原来 SHF.R 的 byte3 写死 RZ，`.W` 档要写低字 → 不改就会把半个
      数据抹成 0（e2e 上「少了一半」）。⚠️ 我按直觉给 `.r` 换过位 —— 换了立刻红（约定是统一的）。
      ⚠️ parse 前缀：`SHF` 会把 `SHF.L.U32`（shl 的文本）也抢走 → 要用 `SHF.R` + `SHF.L.W`
      两条前缀。
      测试：golden `prmt.txt` + `shf_wrap.txt`、`check_prmt_shf`、真机 `u32_prmt_e2e`
      （476152749，**期望值是 ptxas 自己编同一段 PTX 跑出来的**）。反向验证：`w0_shfr` 的
      `shf_wrap` 写成 false → golden 两行 + e2e 红。
- [x] **`abs.s32` → IABS + `selp.b32|u32|f32` → SEL / FSEL**（2026-12-21，
      `spike/abs/` + `spike/selp/`）—— **覆盖率 39 → 41**（`e2e_ternary` 与 `ternary_full`
      两条都通了）。`abs.s32` 与 I2F 同形（源在 w1、byte3 恒 0、w2 恒 0，opcode 0x7213）。
      `selp` 是四操作数 + 谓词：**谓词在 w2 的 bit23..25、取反 bit26**（与 ISETP 的合并
      谓词同一个位域）；`selp.f32` 是 **FSEL**（0x7208/0x7808），不是 SEL。
      ⚠️ SEL 只有**一个**立即数槽（w1、Ra 是 w0.byte3 只能放寄存器）：
      ① a 是立即数 → **换位 + 谓词取反**；② 两个源都是立即数 → 先 `IMAD.MOV.U32 Rd, RZ,
      RZ, a` 再 `SEL Rd, Rd, b, P`（Ra == Rd 合法）。`emit_selp_src` CCN 15 → 拆了
      `sel_op` / `sel_operand` / `emit_selp_imm_imm` 三小函数；`parse_sel` 也超（11）→ 拆
      `pred_tok_with_at`（`P0` 不带 `@`，而 `parse_pred` 只认 `@P0`）。
      测试：golden `sel.txt`（5 行 ptxas 实测）+ `check_selp`（判据：谓词必须落在第 4 个
      操作数、必须出现 `!Pn`、必须出现那条 `IMAD.MOV.U32`）+ 真机 `u32_selp_e2e`（60）。
      反向验证：`w2_sel` 的取反位写死 0 → golden 三行红 + `u32_selp_e2e` 红。
      ⚠️ 探针坑：`setp` 与 `selp` 互相关联时 ptxas 把整个 selp 折成 `IMNMX`。
- [x] **`mul.lo.s32` → `IMAD Rd, Ra, Rb|imm, RZ`**（2026-12-21，`spike/mullo/`）——
      **覆盖率 38 → 39**（`e2e_make_vectors` 通，88 条指令）。与 `mad.lo.s32` **同一条
      IMAD**，只是第三源恒 RZ（w2 低字节 0xff）→ 只要 `rc_reg = sass::kRz` +
      `imad_signed = true`。`lower_arith.cpp: emit_mul_lo` + `kHeadTable` 一行 + 类声明；
      不用动 encode/parse（ImadImm/ImadMovReg 已覆盖）。
      测试：`test_lower` 的 `check_mul_lo`（判据 = **第四个操作数是 RZ**）、golden
      `imad_signed.txt` 加一行 `IMAD R7, R5, 0x7, RZ`、真机 `u32_mullo_e2e`（84）。
      反向验证：`rc_reg` 写成 `src_tail`（Rc = Ra）→ `check_mul_lo` 的 `ops[3]=="RZ"` 与
      `u32_mullo_e2e` 双红。
      ⚠️ **负向用例的宿主换人了**：`test_lower` 那条「不支持的语句必须带行号」原来拿
      `mul.lo.s32` 当宿主（`shl.b32` → `mul.lo.s32` → 现在 → **`atom.global.add.u32`**）。
      ⚠️ 探针坑：三条乘法取同一个操作数会被 ptxas CSE 成一条（第一版只拍到一条 IMAD）。
- [x] **`fma.rn.f32` → FFMA**（2026-12-20，`spike/ffma/`）—— **覆盖率 37 → 38**（`e2e_sgemm`
      整条通了，58 条指令）。三源：`Rd`=w0.byte2、`Ra`=w0.byte3、`Rb`=w1、**`Rc`=w2 低字节**
      —— 与 IMAD 同构，所以 encode 侧直接复用 `rc_reg`（`w2_ffma` 一行）。
      两个 opcode：寄存器源 `0x7223` / 立即数源 `0x7823`（`0fXXXXXXXX` 的位模式原样进 w1）。
      四件套：`lower_arith.cpp: emit_fma`（4 操作数，`emit_arith` 只管 3 个）+ `kHeadTable`
      一行 + `encode` 的 `word2_unary`/`to_string_special` 各一行 + `parse.cpp: parse_ffma`
      （`parse_by_table` 一行）。测试：`test_sass_encode` 的 `test_ffma`（字节逐对比
      ptxas）+ `test_lower` 的 `check_fma` + 真机 `f32_e2e_fma`（10.25）。
      反向验证：`w2_ffma` 的 Rc 错一位（`^ 1u`）→ `test_sass_encode` + `f32_e2e_fma` 红，
      回滚即绿。⚠️ 注入「直接 `return 0`」会 `-Werror=unused-parameter` 编译失败（又是
      上一轮那个坑）—— 要「改值不改引用」。
      ⚠️ 另外 4 个含 fma 的产物**仍卡在别的指令**（`cvt.rzi.*` / `cvt.u16.u32` /
      `mul.lo.s32`），所以 fma 只 +1 不是 +3。
- [x] **`mov.pred %pX, 0|-1|%pY` → ISETP**（2026-12-20）—— **覆盖率 36 → 37**
      （+1，`spike/logic_ptr.ptx`）。**SASS 没有谓词搬移指令** → 三种形态都编成 ISETP：
      0 → `ISETP.NE.U32.AND Px, PT, RZ, RZ, PT`（RZ≠RZ ⇒ 假）、-1 → `.EQ`（真）、
      **复制 → `ISETP.T.U32.AND Px, PT, RZ, RZ, Py`**（cmp=T 恒真 AND **合并谓词** = Py）。
      副产物：ISETP 的**合并谓词**字段（`Insn::isetp_combine`，w2 的 bit23..25、7 = PT，
      bit26 = 取反）—— `spike/movpred/probe.py` 的改字节实测；骨架 0x03f00070 里本来就是 7，
      所以**老 golden 一字不改**。
      新增 `emit_mov_pred`；`format_isetp` / `parse_combine_pred` 认 `PT`/`Pn`；
      golden `isetp_combine.txt`（**注明不是 ptxas 产物**，是 round-trip 验证 —— 同 IADD3 reg 先例）；
      e2e `u32_mov_pred_n0_e2e`（→1011）/ `u32_mov_pred_n1_e2e`（→11）+ 容器 `mov_pred_cont.cu`
      （本用例 17 条 > 默认容器 16 槽）。
      反向验证三次（encode 忽略 combine 字段 / `-1` 编成假 / 复制不设 combine）都先红后绿。
      ⚠️ 谓词复制**不能**用别名糊 —— 实测里那是**条件**赋值（`mov.pred %p8,0; @%p5 bra L;
      mov.pred %p8,%p1`），别名会把 `%p1` 改掉（`spike/logic_ptr.ptx` 后面还要用它）。
      ⚠️ 带谓词的 `mov.pred`（`@%p` 前缀）明确报错（hacc 的 131 条谓词前缀全是 `bra`）。
- [x] **`max/min.s32/u32` → `IMNMX[.U32] Rd, Ra, Rb, !PT|PT`**（2026-12-20）——
      **覆盖率 35 → 36**（+1，`tests/e2e_scalar_kernel`）。
      字段（`spike/imnmx/` 实测）：w0 opcode `0x7817`（立即数）/ `0x7217`（寄存器）——
      就是 `0x7a17` 按源类型清 bit9/bit11（**与 IADD3 同一套**，所以 `apply_src_type_bits`
      的 typed_src 列表加 `Imnmx` 就行）；w2 = `0x03800000`
      | **`0x04000000` = max**（`!PT`）| **`0x200` = 有符号**（四种组合都实测）。
      新增 `Op::Imnmx` + `Insn::imnmx_max`；`emit_imnmx`（`max.f32` 等明确报错）+
      `parse_imnmx` + `format_imnmx`。
      ⚠️ 顺带把 `word2_special` 的 I2F / SHF.R 两分支抽成 `word2_unary`（它已顶到 CCN 10）。
      ⚠️ ptxas 会**交换 max 的操作数**（`max.s32 %r, %r, 0` → `IMNMX R5, RZ, R0, !PT`）；
      ctxas 不学它，发 `IMNMX Rd, Ra, 0x0, !PT` —— 语义等价。
      判据：golden `imnmx.txt` 五行 + `test_lower` 的 `check_imnmx` + 真机
      `u32_imnmx_max_s32_e2e`（-4 → 7）+ `u32_imnmx_max_u32_e2e`（4294967292 → 4294967292）
      + 反向验证三次（w2 的 max 位 / lower 忽略 max 标志 / lower 忽略 unsigned）。
- [x] **`shr.s32/u32` → `SHF.R.{S32,U32}.HI Rd, RZ, <位移量>, Rs`**（2026-12-20）——
      **覆盖率 34 → 35**（+1，`tests/e2e_bitwise`）。
      字段（`spike/shr/` 实测）：opcode **`0x7819`**（位移量是立即数）/ **`0x7219`**（寄存器）、
      dst = w0.byte2、**byte3 恒 RZ(0xff)**（`.HI`）、**被移位的源在 w2 低字节**（`rc_reg`）、
      位移量在 w1；w2 = `0x00011400` | (unsigned ? `0x200` : 0) | 源。
      ⚠️ **与 SHF.L 的布局完全不同**（ShfL 的源在 w0.byte3、w2 = 0x000006ff），别照抄。
      ⚠️ **不能给 ShfR 一个与 `ShfL` 同值的枚举**（第一版 `ShfR = 0x7a19`）——
      那样 `SHF.L` 的 golden 立刻被当成 `SHF.R` 而红；拆成 `ShfRImm/ShfRReg` 两个实测 opcode。
      `emit_shr`（经 `emit_arith_special`，**`shr.u64` 明确报错**）+ `parse_shfr` +
      `format_shfr`；golden `tests/golden/sass/shf_r.txt`。
      判据：`test_lower` 的 `check_shr` + 真机 `u32_shr_u32_e2e`（0xFFFFFFF0 >> 2 = 1073741820）+
      `u32_shr_s32_e2e`（算术右移 → 4294967292）+ 反向验证三次（w2 的 0x200 / lower 忽略 unsigned /
      源填进 byte3 而不是 w2 低字节）。
      ⚠️ 探针的坑：把六条 shr 的结果相加 → ptxas 融成 `LEA.HI`，SHF.R 根本不出现；
      **每条单独 `st.global`** 才有干净样本。
- [x] **`cvt.rn.f32.s32/u32` → `I2F[.U32] Rd, Rs`**（2026-12-20）—— **覆盖率 31 → 34**（**真解锁** +3）。
      `e2e_incrdecr` / `spike_gaps/incrdecr_e2e`（s32）+ `tests/template_device_naming`（u32）。
      字段（`spike/i2f/` 实测）：opcode **`0x7306`**（寄存器源；常量 bank 档是 `0x7b06`，ctxas 不做
      ld.param 折叠所以不走）、dst = w0.byte2、**源在 w1**（**不是** byte3 —— 与 IADD3/SHF 相反）、
      w0.byte3 恒 0；w2 = `0x00201000` | (signed << 10)（有符号 `0x00201400` / 无符号 `0x00201000`）。
      新增 `Op::I2F` + `Insn::cvt_unsigned`；`emit_cvt` 只认 `.rn` + s32/u32 源
      （别的 cvt 形态明确报错）；`parse_i2f` + `format_i2f`（`to_string` 抽出 `to_string_special`
      压 CCN）；golden `tests/golden/sass/i2f.txt`（signed/unsigned 两行）。
      判据：`test_lower` 的 `check_cvt`（**源寄存器 = 装参数的那个**）+ 真机 `u32_cvt_s32_e2e`
      （n=4294967292 → -4.0f = 0xC0800000）+ `u32_cvt_u32_e2e`（n=3e9 → 0x4F32D05E，
      少了 0x400 就变负）+ 反向验证三次（w2 的 signed 位 → golden 字节红 + e2e 红；
      lower 忽略 unsigned → `check_cvt` 与 u32 e2e 红；源填进 byte3 而不是 w1 → `check_cvt` 红
      + 两条 e2e 的 emit-text 红）。
      ⚠️ 舍入字段（bit 14..15：rn=0/rm=1/rp=2/rz=3）四种都实测了，**但 lower 只放 `.rn`**；
      uniform 源（`I2F R0, UR4`，0x7d06）未验、也没有路径。
      ⚠️ **`cvt` 这个家族不止 I2F**：`cvt.sN.sN` / `cvt.rn.fN.fN`（f16）/ `cvt.uN.uN` 是**另外三条
      指令**，别把它当成「同一个 cvt 的其它参数」。
- [x] **`.u32` shared 标量 + 符号名做地址**（2026-12-19）—— **覆盖率 25 → 28**（+3）。
      hacc 产物里有 `.shared .align 4 .u32 __shared_A_$_0;`（标量，不是 `.b8` 数组）+
      `st.shared.u32 [__shared_A_$_0], %r`（**符号名直接做地址**，不经 `mov.u64`）。
      ptxas 编成 `STS [RZ], R0`（addr_reg = RZ、偏移进 imm）。
      偏移规则与 `.b8` 数组一致（按声明顺序累加，`.u32` 大小 4 —— 实测 s0/s1/s2 → 0/4/8）。
      判据：`test_lower` 的 `check_shared_scalar_sym`（`STS [RZ.64]` + `+0x4`）+
      真机 `u32_shared_sym_e2e`（out[0] = s0 + s1 = 49）+ 反向验证
      （标量大小写错 4→8 → `test_lower` 1 断言红 → 回滚绿）。
      ⚠️ **反向验证的教训**：e2e 抓不到「偏移一致地错」（s1 的写和读都用错偏移 →
      结果仍对）—— 只能靠形态断言（检查 `+0x4`）抓到。所以 e2e 改成 `s0 + s1` 也没用。
- [x] **谓词按实际使用分配 + 访存地址偏移**（2026-12-19）—— **覆盖率 25 → 25**（阻塞下移）。
      ① **谓词按实际使用分配**：LLVM 后端批量声明 `%p<9>` / `%p<25>`，实际只用几个。
      **优先老路**（按声明数不超限 → 保持 `%p<N>` → P<N-1>` 的映射，行为不变）；
      超限时才按使用压缩。效果：谓词超限 **10 → 5**。
      ② **访存地址偏移**：`st.global.u32 [%rd1+4], %r9` 这种（`%rd1+4` 是一个 token）。
      偏移进 `insn.imm`（编码器存原值，不 <<6）。效果：未声明虚拟寄存器 **5 → 0**。
      判据：`test_lower` 的 `check_pred_by_usage`（声明 %p<9> 只用 1 个 → 压缩成 P0）+
      `check_mem_offset`（`[%rd1+4]` → `STG.E …+0x4`）+ 反向验证（退回按声明数分配 →
      `test_lower` 2 断言红 → 回滚绿）。
      ✅ `mad.lo.s32` **2026-12-19 已做**（阻塞 5 → 0）：`IMAD Rd, Ra, Rb, Rc` = w0.b2/b3/w1/w2.low8，
      opcode reg 0x7224 / imm 0x7824，w2 带 0x200（signed）—— 详见下面「指令」那节的注。
      （不做 ptxas 的 LEA 强度削减，一律发 IMAD，语义一样。）
- [x] **`bar.sync`**（2026-12-19）—— **覆盖率 22 → 25**（+3）。
      `bar.sync N` → `BAR.SYNC.DEFER_BLOCKING N`（`spike/sass-bar/` 实测）：
      opcode `0x7b1d`、**barrier 编号在 w1 bit 22**（`n << 22`）、w2 = `0x00010000`。
      判据：`test_lower` 的 `check_bar_sync_lowering`（0x0 / 0x1 两个编号）+
      真机 `u32_bar_e2e`（out[0] == 42）+ golden `bar_sync.txt`（两行字节）+
      反向验证（barrier 位移 22→21 → `test_sass_encode` 红
      「got 1d7b000000002000… want 1d7b000000004000…」→ 回滚绿）。
      ⚠️ **反向验证的教训**：`bar.sync 0` 的编号是 0，位移写错也编出 0 ——
      只有 `bar.sync 1` 才能抓到。所以 golden 里必须有 0x1 那一行。
      顺带：`emit_stmt` 抽 `emit_other`、`parse_insn_body` 抽 `parse_special`、
      `word0_for` 抽 `word0_special`、`word2_for` 抽 `word2_special`
      （加 bar 后 CCN 到 11–13，上限 10）。
- [x] **shared 访存 + shared 符号地址**（2026-12-19）—— **覆盖率 22 → 22**（阻塞下移，没新增通过）。
      `st.shared.u32` → `STS`（opcode `0x7388`）、`ld.shared.u32` → `LDS`（`0x7984`），
      字段布局与 STG/LDG **同构**（`spike/sass-shared/`，改字节让 nvdisasm 判定）：
      数据寄存器 STS 在 w1.low8 / LDS 在 w0.byte2、地址 w0.byte3、偏移 w1.hi24（存原值）、
      w2 = `0x00004800`。
      `mov.u64 %rd, __shared_*` → **立即数偏移**（`spike/shared-symbol/`：按声明顺序累加大小，
      单个 → 0、a[512]/b[256] → 0/0x200）。⚠️ 这个排布 **PTX ISA 9.5 没规定**（实测才知）。
      判据：`test_lower` 的 `check_shared_lowering` / `check_shared_multi_offsets` /
      `check_global_symbol_rejected` + 真机 `u32_shared_e2e`（out[0] == 42）+
      反向验证（STS 数据寄存器位置写错 → `test_sass_encode` 7 断言红 + 真机 e2e 红
      「结果 2666627525，期望 42」→ 回滚绿）。
      **非 shared 符号（`g_cnt` 等）仍明确报错**；`%SPL`（local 栈）未做。
- [x] **`%ntid.x` / `%ntid.y`**（2026-12-13）—— **覆盖率 20 → 22**（+2）。
      **不是 S2R**，是常量 bank 0x0 的读（ptxas 逐个实测：x→`c[0x0][0x0]`、
      y→`c[0x0][0x4]`、z→`c[0x0][0x8]`，**步长 4**）。编码走 `imm_is_const = true`
      （与 `ld.param` 同一条路，编码器无需改）。`%ntid.z` 暂不支持（hacc 产物没出现过）
      → 明确报错。判据：`test_lower` 的 `kNtid`（形态断言找 `c[0x0][0x0]`/`c[0x0][0x4]`）
      + 真机 `u32_ntid_e2e`（block_x=8, block_y=3 → 8+3=11）+ 反向验证（y 的偏移
      0x4→0x8 → 单测与真机**双红** → 回滚绿）。
      `u32_e2e.py` 加可选 `block_x` / `block_y`（第 6/7 个参数，默认 1）。
      ⚠️ 教训：**偏移要逐个单独测** —— 早先在一个 x/y 同时出现的样本里误读成「步长 8」。
- [x] **`mov.b32` 立即数形态**（2026-12-13）—— **覆盖率 13 → 20**（+7）。
      `.b32` 是「无符号位模式」，与 `.u32` 语义等价：**ptxas 对两者产出同一串 SASS**
      （实测 `mov.u32 99` 与 `mov.b32 99` 都是同一编码）→ 共用 `emit_load` 的
      `emit_mov_imm` 路径，不另开分支。根因是 `is_load_or_mov` 只认 `mov.u32`。
      判据：`test_lower` 的 `kMovB32`（99 / -1 两个立即数）+ 真机 `u32_movb32_e2e`
      （`out[0] = 99`）+ 反向验证（去掉 `mov.b32` → 三条测试全红，报错指向
      `min_movb32.ptx 第 21 行：不支持的语句：mov.b32`，覆盖率掉回 13）。
      **寄存器搬运形态 `mov.b32 %r2, %f1`（跨寄存器类）仍明确报错**，不猜。
- [x] **`cvta.to.global` + `ld.global`**（2026-12-13）—— `cvta.to.global.u64` 在 SASS 里
      **没有指令**（ptxas 实测折掉，见 `spike/cvta-fold/`）→ 当**别名**：一条 Insn 不发，
      分配前把源区间扩到覆盖目的、分配后把目的的号改成源的（不这么做就是**静默垃圾值**）。
      `ld.global.u32` / `.f32` → `LDG.E`（无偏移、两档）。**覆盖率 1 → 6**；
      判据：`test_lower` 的 `check_cvta_aliased` + 真机 `u32_ldglob_e2e`
      （`out[0] = out[0] + 1` → 1）、两条反向验证。
      只认 `cvta.to.global.u64`；`cvta.shared` / `cvta.to.local` 等形态**明确报错**、不猜
      （2026-12-21 起这四族都认了，见下条）
- [x] **`mul.wide.s32/u32`（`IMAD.WIDE`）**（2026-12-13）—— 覆盖率 6 → **13**。
      真字节与字段见 `spike/mul-wide/`：opcode `0x7a25` 走与 `IADD3` 同一套 bit9/bit11 规则，
      **signed/unsigned 只差 `w2` 的 bit 9**（`0x078e02ff` vs `0x078e00ff`）。
      golden `imad_wide.txt` 六行 + `test_lower` 的 `check_mul_wide_lowering` +
      真机 `u32_mulwide_e2e`（`out[0] = low32(n*5)`，n=7 → 35）。**不融合**（ptxas 会把
      `mul.wide` + `add.s64` 并成 `IMAD.WIDE …, acc`，我们两条各发各的）。
      **顺带修一个真机才暴露的坑**：64 位目的必须**偶数对齐** —— 分到奇数起始的
      `R5:R6` 时驱动 `sync` 报 **700**；`find_free_run` 现在按宽度对齐（之前纯属运气）。
- [x] **真 64 位加法 `add.s64` / `add.u64`**（2026-12-13）—— 一条拆两条：低半
      `IADD3 Rd, P6, Ra, Rb, RZ`（进位写进**保留谓词 P6**）+ 高半
      `IADD3.X Rd+1, Ra+1, Rb+1, RZ, P6, !PT`。位域（实测，`spike/add64/`）：
      低半 `w2 = 0x07f1e0ff | (pred << 17)`、`.X` 高半 `w2 = 0x007fe4ff | (pred << 23)`；
      **编号 7 是 PT（= 不写进位）** —— 所以进位只能是 P0..P6，`kCarryPred = 6`，
      用户谓词上限从 8 降到 **6**（P0..P5；`%p<7>` 及以上的产物现在报「谓词声明超过 6 个」）。
      判据：golden `iadd3_carry.txt` 五行 + `test_lower` 的形态断言（两条 + 高半 = 低半 +1）
      + 真机 `u32_add64_e2e`（`o=buf+4` 加 `-4` → 写 42 到 `buf[0]`）；两条反向验证。
      **覆盖率 6 → 13**；剩余 64 位形态（`sub.s64`/`setp.s64`/`st.global.f64`…）仍明确报错。
- [x] ~~P0 静默错值（64 位算术只算低半）→ 已改成「明确报错」~~（2026-12-13），现已被上面的真实现取代。
      `emit_arith` / `emit_setp` / `emit_st_global` 对 64 位源都只发**一条** 32 位指令
      （高半丢 → 静默错值）。现在 `has_64bit_type`（`.s64/.u64/.b64/.f64`）一律拒绝：
      「不支持的 64 位算术：add.s64（…）」。**覆盖率 13 → 6**（掉下去的 7 个原本算错）。
      判据：`test_lower` 的 `check_64bit_rejected`（6 条：add/sub/and/shl/setp/st）+ 反向验证。
- [ ] **真正的 64 位加法**（`add.s64` 等）：形态已 spike 出来（`spike/add64/`：低半
      `IADD3 Rd, Pn, Ra, Rb, RZ` 写进位到谓词、高半 `IADD3.X Rd+1, Ra+1, Rb+1, RZ, Pn, !PT`），
      但**要先把 `.X` 的位域与进位谓词号吃透**（现在只定位到低半 w2 的 `1 << 17`），
      还要给谓词分配加「内部保留 scratch」—— 现在谓词按 `%p<N>` 固定编号，hacc 已用到 `%p<5>`。
      —— 卡在这块之前，15 个产物会一直停在报错上。
- [ ] 整数 `mul` / `shr` —— `arith_op` 缺这两条（hacc 产物里高频）
- [ ] `%ntid` / `%nctaid`（`special_reg_num` 只认 `%tid` / `%ctaid`，8 个产物卡在这里）
- [ ] `selp` / `cvt` / `div` / `rem` / `mad`·`fma`
- [ ] `ld.shared` / `st.shared` / `bar.sync`
- [x] 原子（`atom.*`）—— **2026-12-24 落地**（`Atomg` / `AtomgCas` + `emit_atom` + golden
      `atomg.txt` + 三条真机 e2e；覆盖率 **56 → 58**）。
      只做 `.global`：generic（无空间）在 ptxas 里是重试循环，`.shared`/`.local` 没验过 →
      明确报错。**剩下 1 处**是 `e2e_atomics` 的 `temp`（裸名字寄存器，见 §7 的尾巴）。
- [x] **寄存器分配改按 CFG 活跃性**（2026-12-13）—— 直线区间看不见回边：循环头读的上界
      寄存器在直线序里「最后一次出现」就在循环头，区间在循环体开头就结束，于是循环体里
      新起的 vreg 拿到同一个物理号 → 回边之后读回被覆盖的值（**静默错值、不报错**）。
      现在：收集遍逐语句记 def/use + 分支 / 返回事实 → 逆向数据流求 live-in
      （`live_in[s] = uses[s] ∪ (⋃ live_in[后继] \ defs[s])`）→ 区间扩到真活跃处，
      再走同一个线性扫描。判据：`tests/cases/min_loop.ptx` 真机出 **45**（修之前 **0**）
      + `test_lower` 的不变量「循环头读的上界寄存器不得在循环体里被写成目的」。
      **顺手修掉一个被杀出来的 bug**：负偏移 BRA（循环回边）的 `w2` 少了低 18 位的符号扩展
      → 驱动 **sync 700**（从前只验过前向分支）。见 `spike/sass-pred/` 的订正节。
- [ ] `wmma` / `cp.async` 这类多指令序列（最后做）
- [ ] 多 kernel 一个模块、`__launch_bounds__`、多参数布局的真 kernel 复验

## 待决策 / 已登记但不排期

- [ ] **`vprintf` 外部函数（2 产物）建议定成「不做，明确报错」**（2026-12 提）：
  它要 `CALL` 一个**不在我们 cubin 里**的实现（CUDA 的 device runtime 才有），
  和 R1（`.extern .func` 未定义是错误）口径一致 → 建议登记成子集外。待拍板。
- [ ] **`membar.*` 与 `trap`**：编码已摸清（`spike/lowcost-batch/README.md`）但缺可断言的
  数值 e2e —— `trap` 要新开「期待失败」的 harness 模式；`membar` 单线程下不可观测。
- [ ] **S3（性能）从未做**：plan §5 把它列为 M2 门禁之一，但 M-a 是直接开工的。
      要么补测（朴素实现 vs `ptxas -O3` 的落后倍数），要么明确登记成「不做」。
- [ ] **fuzz 加固**：等规则变多再做（`ARCHITECTURE.md` 的 Open Decisions 里仍未决）
- [ ] **`lower_coverage.py` 的分母含 1 个人为破坏的产物**（2026-12-22 发现）——
  **本轮口径**：报百分比时按真分母 85 写（56/85 = 66%），`lower_coverage.py` 的分母**没动**
  （剔了 `--baseline` 仍是 56）—— 要动就动脚本 + 这处数字。
  `hacc/build/tests/ctxas_negative_mnemonic.ptx` 是 hacc 的负向测试产物
  （`check_ctxas_negative.sh` 把 `ld.param.u64` 改成 `lld.param.u64`），**永远编不过**，
  却算在 86 个分母里 → 真分母 **85**（50/85 = 59%）。要么在 `lower_coverage.py` 里剔掉
  （`--baseline` 仍是 50，只有百分比变），要么明确登记「分母故意含它」。见
  [instruction-gaps.md](instruction-gaps.md) §1。
- [x] ~~`ARCHITECTURE.md` 的 Open Decisions 三条已过期~~ —— 已核：三条都已划线定案，无遗留

## 已关闭

- 建仓（独立 git 仓 + pre-commit + CI，已推 `github.com:noisystreet/ctxas`）
- S1（容器可自产）/ S2（字段差分）/ 调度字 word3 / 寄存器源 / 访存 / 谓词 / 分支 / note / symtab
- f32 参数与 `add.f32` / `mul.f32`（含真机 e2e 与反向验证）
- S2R（`%tid` / `%ctaid`），多线程 kernel 能上机跑对
