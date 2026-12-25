# Changelog

格式参考 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，
版本号遵循 [Semantic Versioning](https://semver.org/lang/zh-CN/)。

## [Unreleased]

### Added

- **`shl.b64` 落地 + 两个真 bug**（2026-12-25，`spike/f16/`）—— 覆盖率 **68 → 69 / 86**。
  `shl.b64 d, a, imm` → `SHF.L.U32 lo` + **`SHF.L.U64.HI hi, a_lo, N, a_hi`**（同 opcode 0x7819，
  w2 = 0x00010200 | Rc）；N=0/32/33..63 走搬字。
  ⚠️ ① **`cvta.shared.u64` 不是别名**：shared 偏移 → generic 地址（`c[0x0][0x18] + s`），
  用 `MOV Rd/Rd+1, c[0x0][0x18/0x1c]` + `IADD3`/`IADD3.X`；② **`ld.local.s32 %rdN` 补高半**
  （`SHF.R.S32.HI`，LLVM 把 int 落进 64 位寄存器）。`tests/cases/min_cvta_shared.ptx` 重写。
  ✅ `e2e_wmma_half` 真机对照**一致**（`spike/f16/cmp_wmma_half.py`，256 字逐字）：根因是
  `parse_by_table` 漏了 `{"SHF.L.U64", parse_shfl_u64}` → `emit-text` 把 `SHF.L.U64.HI` 解析回
  `SHF.L.U32`（w2 掉成 0x6ff）→ 高半错。golden 的字节档抓到的。

- **`%rs<N>` 16 位寄存器第一批（f16 转换）**（2026-12-25，`spike/f16/`）—— 覆盖率 **65 → 68 / 86**（+3）。
  `bits_of_type` 认 `.b16/.u16/.s16/.f16`（值放 32 位槽**低半**，分配仍 1 槽）；
  `cvt.rn.f16.f32` → **`F2FP.F16.F32.PACK_AB`**（0x723e）、`cvt.f32.f16` → **`HADD2.F32 Rd, -RZ, Ra.H0_H0`**
  （0x7230，`w1 = 0x20000000|源`、`w2 = 0x4100`）、`cvt.u16.u32`/`cvt.u32.u16` → `LOP3 & 0xffff`、
  `cvt.u32.u64` → 取低字；`selp.u16` → `SEL`；`setp.*.s64` 加**立即数**形态（搬进合成寄存器对）；
  `st.local.b16`/`ld.local.b16` → `STL/LDL.U16`（local 宽度表 `.b16` 档）。
  **真机**（`spike/f16/cmp_half.py`）：`e2e_half_convert.ptx` 与 ptxas 的 cubin **逐字一致**。

- **`cp.async.*` 落地**（2026-12-25，`spike/cp.async/`）—— 覆盖率 **63 → 65 / 86**（+2）。
  `cp.async.ca|cg.shared.global [d], [s], 16|8|4` → **`LDGSTS.E[.BYPASS][.64|.128]`**
  （`Op::Ldgsts = 0x7fae`：`w0` byte2 = **共享**地址、byte3 = global 地址、`w1 = 共享偏移<<12`、
  `w2 = 0x0b921844 + 宽度码 − (cg ? 0x20000 : 0)`）；`cp.async.commit_group` → **`LDGDEPBAR`**（0x79af）；
  `cp.async.wait_group N` → **`DEPBAR.LE SB0, N`**（0x791a，`w1 = 0x8000 | N<<6`）。
  **真机语义对照**（`spike/cp.async/cmp_cp_async.py`）：hacc 的 `e2e_cp_async.ptx` 走 ctxas 与 ptxas，
  输出 128 字**逐字一致**；新增 `tests/cases/min_cp_async.ptx` 的最小真机 e2e（42 → 42）。
  **⚠️ 顺带修掉一个既有 bug**：`w2_mem_shared` 的 `0x4000`（`.X4` 字索引档）会让 shared 地址
  4 倍化 —— lowering 传的是**字节偏移**。只要 shared 地址非零（由寄存器算出来）就真机 700；
  现有的共享内存 e2e 全是「偏移 0」用例才一直没暴露。改为 `w2 = 宽度码`（ptxas 的字节寻址档）。

- **wmma 第 3 步（完）：`wmma.load` / `wmma.store` 的 lane 展开**（2026-12-25，`spike/wmma/`）——
  覆盖率 **60 → 63 / 86（73%）**（wmma 族 7 个产物全过）。三种形态都是「lane 地址 + 4 个子块访存」：
  `S2R SR_LANEID` → `&3` / `>>2` → `IMAD`（×8 + 另一支）→ `IMAD.WIDE.U32`（×stride + base）→
  `a.row f16` 4 条 `LD.E`（偏移 0 / 0x100 / 0x10 / 0x110，**后 4 个寄存器 = 前 4 个的重复**）、
  `b.col f16` 4 条 `LD.E`（0 / 0x10 / 0x100 / 0x110）、`c.row f32` 4 条 `LD.E.64`、
  `d.row f32` 4 条 `ST.E.64`（f32 成对，偏移 0 / 0x200 / 0x20 / 0x220）。
  **编码新增**：`LD.E.64` 0x0c101b00、`ST.E.64` 0x0c101b04（宽度 = w2 | 0x200）、`IMAD.WIDE` 的 Rc
  （64 位加数，w2 低字节）、`%laneid` → SR 0。**分配器**：`note_group` 合并/去重（f32 的 2 连号 pair
  被 HMMA 的 4 连号组吞掉）。**真机语义对照**（`spike/wmma/cmp_wmma_prod.py`）：hacc 的 `e2e_wmma.ptx`
  走 ctxas 与 ptxas，16×16 的 D（256 字）**逐字一致**。`make check` 74/74（`lower_coverage` 基线 60 → 63）。

- **wmma 第 2 步：`wmma.mma` 落地**（2026-12-25，`spike/wmma/`）—— `wmma.mma…m16n16k16.f32.f32`
  → **`WARPSYNC 0xffffffff` + 2 条 `HMMA.16816.F32`**（`Op::Hmma = 0x723c`、`w2 = 0x1800 | Rc`、
  `Op::Warpsync = 0x7948`，`tests/golden/sass/wmma.txt` 5 行）。fragment 映射钉死：
  A 只认 a0..a3、B 两条 b0,b1 / b2,b3、C/D 是 c0..c3→d0..d3 与 c4..c7→d4..d7。
  **分配器新增「连号 + 对齐组」**（`Emitter::groups_` → `reserve_groups`：HMMA 操作数要 4/2 连号段，
  先整段占号，保守不回收）。**真机语义对照**：同一份 PTX 走 ctxas 与 ptxas --opt-level=0，
  32 线程 × 8 字（256 字）**逐字一致**。`make check` 74/74。
  ⚠️ 覆盖率仍 **60/86** —— 产物卡在 `wmma.load.a` 上；`wmma.load/store`（lane 展开）+ `LEA` 是下一轮。

- **`wmma.*` 的 spike（2026-12-24，`spike/wmma/`）—— 零代码改动，结论是「它是一轮工程」**。
  `wmma.mma` → **2 条 `HMMA.16816.F32`**（opcode `0x723c`、`w2 = 0x1800 | Rc`、每操作数**4 连号**）；
  `wmma.load/store` **不是 LDSM**（ptxas 在 -O0/-O3 都是 **lane 展开** 的 `LD.E`/`ST.E.64`，
  要 `LEA` + `SR_LANEID` 的地址数学）；`.sync.aligned` 前面带 `WARPSYNC 0xffffffff`。
  前置三件：分配器 4 连号组、向量操作数 `{...}`（mma 还跨 4 行）、`LEA`/`LEA.HI.X`。
  **最大的未知 = fragment → HMMA 操作数组的映射**（8 个寄存器怎么分成两组 4）→ 下一轮先钉它。
  覆盖率不变（仍 60/86）；`make check` 仍 74/74。

- **位操作小件批：`neg.s32` / `not.b32` / `popc` / `clz` / `brev` + 裸名字寄存器**（2026-12-24，
  `spike/misc-batch/`）—— `lower` 覆盖率 **58 → 60 / 86（71%）**、`make check` **73 → 74/74**。
  `Op::Popc`(0x7309) / `Op::Brev`(0x7301) / `Op::Flo`(0x7300) + `Insn::iadd3_neg_a`
  （IADD3 的**第一源**取负 = w2 bit8；与 `negate` 的 w1 bit31 不是同一位）。
  `clz.b32` **不是一条指令**：`FLO.U32` + `IADD3 Rd,-Rd,0x1f,RZ`；`neg.s32` 复用 IADD3
  （`Rd, RZ, -Rs, RZ`）、`not.b32` 复用 LOP3（LUT 0x33）。另加**裸名字寄存器**
  （块作用域 `.reg .s32 temp;`，`parse_reg_decl` / `Emitter::vreg_key`，只认声明过的）。
  判据：golden `bits.txt`（6 行 ptxas -O0）、`test_lower: check_bits`、真机 `u32_bits_e2e`
  （n=10 → 148）；反向验证两次（去 `iadd3_neg_a` → golden + e2e 双红；`w2_flo` 写 0
  → golden 红、e2e 抓不到）。⚠️ **`mul.lo.s64` 是一串（≈6 条）不是一条** —— 本轮没做。
  另：裸名字寄存器的 key 带 `@` 前缀（防与 `%temp1` 撞）；`iadd3_neg_a` + 进位形态的组合
  **没量过 → 编码器拒**（`EncodeError::BadOperandCombo` + `test_neg_a_combo_rejected`）。

- **`atom.global.*` → `ATOMG` / `ATOMG.E.CAS`**（2026-12-24，`spike/atom/`）——
  `lower` 覆盖率 **56 → 58 / 86（67%）**、`make check` **70 → 73/73**。
  `Op::Atomg`(0x79a8) / `Op::AtomgCas`(0x73a9) + `Insn::{atom_op, atom_type, atom_new}`；
  `w0 = opcode | dst<<16 | addr<<24`、`w1 = 值 | 偏移<<8`、
  `w2 = 0x081ee1c4 | op<<23 | type<<9`（cas：`0x001ee100 | type<<9 | new`）。
  立即数没有槽 → 先用 `synth_reg` 造一个合成临时寄存器再 `MOV`；偏移走 **w1 高 24 位**
  （与 STG 同一字段）；generic（无 `.global`）/`.shared`/`.local` 明确报错。
  判据：golden `atomg.txt`（29 行 ptxas -O0 实测 + 1 行自定约定的偏移行）、
  `test_lower: check_atom`、真机 e2e `u32_atom_e2e`(21) / `u32_atom_off_e2e`(1) /
  `u32_atom_cas_e2e`(94)；反向验证两次（丢偏移 → e2e 红；`op<<23`→`<<22` → golden 19 条红）。

- **`atom.*` 的 SASS 编码 spike 已过**（2026-12-24，`spike/atom/`）——**零代码改动**。
  `ATOMG` 单指令族 opcode `0x79a8`（`w2 = 0x081ee1c4 | (op << 23) | (type << 9)`）、
  `cas` 是另一个 opcode `0x73a9`（w1 = compare、w2.low8 = 新值）；没有立即数槽（要先 `MOV`）；
  generic 空间的 `atom.*` 在 ptxas 里是重试循环 → 明确报错、不做；结果没人用时 ptxas 折成
  `RED`（0x798e）而 ctxas 一律发 ATOMG。另有改字节验证（`probe_flip.py`）：`w2` 低位字节
  bit6 必须为 1、bit7 = UR 偏移标志；**`w1` 的高 24 位 = 地址偏移**（原值，ptxas -O0 自己走
  IADD3，先按它来）。实测覆盖率预期：落地 **56 → 58**（+`neg.s32` → 59）。
  细节见 [`spike/atom/README.md`](spike/atom/README.md)。

- **低成本批次：shared 宽度档 / `ld.global.nc` / generic `ld` / `mov.f32`**（2026-12）——
  `lower` 覆盖率 **52 → 56 / 86**（65%）、`make check` **65 → 68/68**。
  ① `st.shared.{f32,u64,b16,u16}` 与 `ld.shared.f32`（宽度码在 w2 低 16 位：u16 0x400 /
  u32 0x800 / .64 0xa00，与 local 同一套）；② `ld.shared.v2/v4.f32` → **展开成 N 条 LDS**
  （不打包 .64/.128：那要目的寄存器连续且对齐，分配器只保证 64 位成对）；
  ③ `ld.global.nc.*` → `LDG.E.CONSTANT`（同 opcode 0x7981，w2 多 bit15）；
  ④ generic `ld.u32/f32/s32` → `LD.E`（opcode 0x7980、w2 0x0c101900；`ld.s32` 目的 64 位 →
  高半符号扩展）；⑤ `mov.f32`（`is_load_or_mov` 漏了它）。
  判据：golden `ldg_constant` / `ld_e_generic`、`test_lower` 四条形态断言、
  真机 e2e `u32_shared_f32_e2e` / `u32_shared64_e2e` / `u32_generic_ld_e2e`；
  反向验证两次（去 `.CONSTANT` 的 bit15 → golden 红；U64 宽度码改 0x800 → e2e 红）。
  证据见 `spike/lowcost-batch/`。

### Fixed

- **`FADD` / `FFMA` 的延迟也进表（4 拍）**（2026-12 续 4）——sm_89 实测同 `FMUL`。
  ⚠️ 同时量到 **`I2F` / `F2I` 任何 stall（≤15）都盖不住**（换掉消费者也一样）→
  两者**不进 `register_latency`**，仍靠 stall 0 兜底；`FRND` 的用例不敏感、拍数未知。
- **等待模型扩到寄存器 RAW（4/5 拍）**（2026-12 续）——`register_latency(op)`：整数管线
  （IADD3 / LOP3 / SHF / IMNMX / SEL / PRMT / IMAD.* / IABS）**5 拍**、`FMUL` **4 拍**，
  **没量过的一律 0（不动）**；`apply_wait_model` 先看谓词 RAW（`kPredReadStall`=4，按总拍数
  记），再看寄存器 RAW（`writes_gpr(a)` × b 读 `a.dst`），减去基准 stall 得 `stall_extra`。
  单测 `test_wait_model` 扩了寄存器 RAW 的正反两条。
  ✅ **反向验证**：把 IADD3/LOP3 的 5 改 4 → 3 条真机 e2e 红（`u32_device_call` /
  `u32_fsetp` / `u32_mullo`）+ 单测红 → 回滚绿 —— 这次**有数值判据**了
  （stall 不再是 0，模型错了 e2e 就红）。
  ⚠️ `I2F` 不在表里（实测任何 stall ≤15 都盖不住，见 `spike/wait-model/` §8）。
- **守卫谓词 + scoreboard（`wbar` + `wait` 掩码）**（2026-12 续）——
  ① 新 e2e `u32_bra_guard_{hit,miss}_e2e`（`tests/cases/min_bra_guard.ptx`）：
  **sm_89 上守卫谓词 stall 2 就够**（与「谓词当数据读」不同，那要 4）；
  hacc 带谓词前缀的全是 `bra`。
  ② `apply_scoreboards`：变长延迟的读（LDG / LD.E / LDS / LDL）挂 `wbar`，读到它结果的
  指令在 `wait_mask` 里等；`Insn` 加 `wbar` / `wait_mask`，`word3_for` 合并进 w3。
  判据：单测 `test_scoreboards`（形态）+ 反向验证（注掉合并 → 2 条断言红）。
  ⚠️ 缺 scoreboard 无法被 e2e 抓到（stall 0 = 等到一切就绪）。
- **等待模型：控制字 w3 的字段定位 + 谓词 RAW 的 stall**（2026-12）——
  ① 实测定位 w3 布局（`spike/wait-model/`）：bit 9..12 stall / 13 yield /
  14..16 写屏障 / 17..19 读屏障 / 20..25 等待掩码；`kControlWord` = 无屏障 + stall 0，
  `kIsetpWord3` = stall 2 + yield 1。② 逐位 + 分类扫描（真机 e2e）：**相邻的谓词 RAW
  要 ISETP 的 stall ≥ 4**。③ 新增 `apply_wait_model()`（encode.cpp）—— 扫相邻的
  「谓词写→读」把前一条 `stall_extra` 设 2；调用点在 `emit-text`（encode 逐条看不到邻居，
  lower 的文本不带 stall）。④ 删掉上一轮在 `setp.eq.s64` EQ 快路垫的那条 `NOP`。
  判据：`u32_shared64_e2e` 真机 42 + 反向验证（注掉调用 → 0）+ 单测 `test_wait_model`。
  **未解决**：ptxas 的 load→use 用 `wbar` + `wait` 掩码，ctxas 没有屏障模型。
- **`setp.eq.s64`（EQ 快路）在真机上是错的**（2026-12，`min_shared64.ptx` 抓到的静默错值）——
  它只发两条 ISETP（高字相等 → 低半带合并谓词），两条**相邻**时第二条读第一条刚写的 P6
  得到假 → 比较恒 false。中间垫一条 `NOP` 即对（根因未查：控制字恒填 `kControlWord`，
  不做调度、没有等待位）。其它关系走 3 条 ISETP 的形态，实测无此问题。
- **`parse_addr_tok(tok, tok, off)` 的 `std::out_of_range`**（入参与出参同一个 string →
  对 5 字符串 `substr(6)`）：`lower_gaps.py` sweep 到 `ld.shared.v4.f32 … [%rd58+-8]` 时崩。

### Changed

- **w2 的分派表 4 张 → 1 张**（2026-12，行为不变）：`word2_of_reg` / `word2_unary` /
  `word2_special` / `word2_of_mem` 合成 `word2_for` 的一张 **49 行表**（`{Op, fn}`，
  按 `Op` 精确匹配、顺序无关）。原 if 链里的特例（无操作数 / 分支 / CALL·RET / isetp 公式 /
  浮点）各变成 2~3 行小函数进了表；`Iabs` 这种原先靠 default 0 的也显式一行。
  下一步是把 `w0` / `w1` / `text`（另 5 张表）并进同一张 = 「一条指令一份记录」。
  `make check` 仍 68/68。
- `tests/scripts/lower_gaps.py` 的**两处误归类**：`未知参数` 里混着「device call ABI 的
  callseq 没被改写（`[retval0]` / callee 前缀寄存器）」，现在拆开命名；
  `call.uni` / `st.param.b64` / `ld.param.s32` / `and.b64` 原来落到 `??`，现在各有类别。
- `word2_of_mem` / `format_mem_insn` 改成**表驱动**（加 shared 宽度后 CCN 到 12–13，
  撞 `make ccn` 门限）；`lower_mem.cpp` 抽出 `shared_addr()`（三处共用）。
- `docs/instruction-gaps.md` 按 2026-12 实测重写：**34 类 / 221 处 / 首错 29**
  （结构性 6 类 + 指令级 28 类；上一版是 39 类 / 280 处）。

- **嵌套 callee 带 `.b64` 形参**（2026-12-22）—— 不用改代码（内层 callseq 走前缀路径）。
  真机 `spike/call-params/pn64.ptx`（`outer → leaf`，两层 `.b64` 形参；负偏移 CALL）→
  ✅ 4242；判据 `check_device_call_abi_nested_b64`。

- **`.nv.info` 段头补齐**（2026-12-22）—— 重写内容时把被降成 SHT_NULL 占位的段头补回：
  `type = 0x70000000`（CUDA_INFO）、`align = 4`；`sh_link` 在占位那一步挂
  `link_name=".symtab"`（build 里 links 在 maybe_rebuild_symbols 之前算好）。
  核对：type/link/align 与 container、ptxas 一致。

- **`.b64` 返回值**（2026-12-22）—— `st.param.b64 [func_retval0]` / `ld.param.b64 [retval0]`
  → `mov.b64`（占 R0、R1）。真机 `spike/call-params/p64ret.ptx` → ✅ 4242；判据
  `check_device_call_abi_ret64`。

- **模块级 `.nv.info` 重写**（2026-12-22）—— `build_module_nv_info()`：每 12 字节一条
  `04 <attr> <size=8> <sym:u32> <value:u32>`（`0x2f` REGCOUNT / `0x11` FRAME_SIZE /
  `0x12` MIN_STACK_SIZE），按重建后的新符号下标写（callee 各一条 FRAME_SIZE）。
  逐字节对 ptxas 样本：`test_nv_info` 新增 `test_module_nv_info_matches_ptxas_bytes`。

- **ABI 侧 `.b64` 形参**（2026-12-22）—— `.b64` 占 R(2k)、R(2k+1)（k=0 → R0、R1）；
  `st.param.b64` / `ld.param.u64` → `mov.b64`（lower 拆两条 + 新 `pin_hi()` 钉住高半）。
  64 位返回值明确报错。真机 `spike/call-params/p64.ptx` → ✅ 4242；判据
  `check_device_call_abi_param64`。
  另：`--regcount` 要 **8 的倍数且严格 > max+1**（实测 rc=max+1 也 715）—— harness 改成
  `((max+1)//8+1)*8`。

- **`lower --labels` + harness 自动算 `--funcs=`**（2026-12-22）—— `lower --labels` 插
  `# label <名> @0x<偏移>` 注释行（`Lowered::labels` / `Emitter::labels()`）；harness 解析
  `$Lf_<callee>` 标签 → `--funcs=$k$<名>:0x<off>:0x<size>` + `--self-symtab`（不再手写 offset）。
  真机 e2e 6 个仍全绿。

- **容器多符号：`rebuild-cubin --funcs=name:offset[:size]`**（2026-12-22）—— `.text.<k>` 里
  再添 FUNC 符号（device call 的 callee；`GLOBAL|FUNC|other=0`、`st_value`=段内偏移，
  与 ptxas 的 `$k$add2` 一致）。验证：`cuobjdump -symbols` 有 `$k$user` /
  `$k$forward_use`，`--self-symtab --funcs=…` 的 cubin 真机仍 ✅。
  另查明 `.nv.callgraph` / `.nv.rel.action` 与 call 无关（nvcc 无调用 kernel 的字节相同）。

- **ABI 侧形参 >2**（2026-12-22）—— 形参 k → **R(2k)**（R0/R2/R4/R6…，跳 R1=SPL、R3=返回
  地址），`.b32`、≤8 个。spike `spike/call-params/`（ptxas -O0 的号是它自己挑的，没有固定
  ABI）。真机 `p4.ptx`（4 形参 + 分支）→ ✅ 10；判据 `check_device_call_abi_4params`。

- **`rebuild-cubin --regcount=N`**（2026-12-22）—— 写 `.text.*` 的 `sh_info` 高字节
  （`SHI_REGISTERS`）；0/不给 = 不动。harness 用 `max_reg(sass)+1` 向上取整到 8 的倍数
  再传（原来手工改字节的 `bump_regcount` 删了）。**N 必须 8 的倍数**：实测 rc=20 → 715、
  rc=24 → 通。

- **多 `.func` + 前向声明 + 嵌套调用**（2026-12-22）—— hacc 三个 device-call kernel **3/3 通**
  （`call_add_scale` 3 / `call_void` 777 / `call_forward` 1）。每个 callee 一份 vreg 前缀
  （`%f1_`…，原来撞成同一个 `%f_`）；嵌套 callee 先把返回地址存自己的槽再调内层；
  harness 加 `bump_regcount()`（`.text` 的 `SHI_REGISTERS` 抬到 32 —— 20 个寄存器的
  `call_forward` 不抬必炸 715）。判据 `check_device_call_abi_nested`。

- **generic store `st.u32` → `ST.E`（0x7985）+ `mov.b64` 拆两条**（2026-12-22）——
  同一条 PTX 里 `st.u32` vs `st.global.u32` 实测只差 opcode 1（w1/w2 相同，
  `spike/st-generic/`）。另修：64 位寄存器搬运（`mov.b64` / 64 位形参）原来只搬低半 →
  高半垃圾（真机 700）。hacc 的 `call_void`（`setv(int*,int,int)`，含 `.b64` 形参 +
  generic store）端到端 ✅ 777；hacc 的三个 kernel **2/3 通**。
  判据 `test_lower: check_generic_store_and_mov64`。

- **hacc 真实 device-call 产物第一只跑通**（2026-12-22）—— `hacc/build/tests/e2e_device_call.ptx`
  的 `call_add_scale` 走 inline 路径端到端 ✅（`--args 1 --expect 3` ⇒ 3）。
  顺手修 inline 两个洞：`call.uni` 的 **void 形态**（无 `(retval0)` 组，`call_name_at()` 抽出）、
  `st.param.b64` 也认。另两个 kernel 卡在别处（不是 ABI）：`st.u32`（generic store，ptxas 出
  `ST.E`）没 lowering；`call_forward` 要嵌套调用 + 多 `.func`。

- **callee 的谓词与 caller 分家**（2026-12-22）—— 谓词分配表按**槽号**当 key，callee 的
  `%f_p*` 原来和 caller 的 `%p<N>` 同槽（分到同一个物理谓词）。`pred_slot()` 给 callee 谓词
  **+64** 槽，生命期同 `%f_*` 的 vreg 保守从 0 起。判据 `check_device_call_abi_preds`
  （反向验证做过：去掉 +64 → 红）。真机新 probe `spike/call/abi_probe_pred.ptx`：
  args 1 ⇒ 2、args 0 ⇒ 99 都 ✅。
  另修 `run_e2e.py --min-insn` 的链被 LLVM 折平（改成 `(x*3+1) ^ (x>>5)` 才撑得大）。

- **device call 真机 e2e 绿了**（2026-12-22，RTX 4060 / sm_89）—— 两条真机实测的规矩：
  ① `ret.abi` 前**先清 R3**（`mov.b32 %pin4, 0`，同 ptxas -O0 的 `MOV R3, 0x0`）：不清就 RET
  trap（sanitizer: Invalid PC at RET）；顺序是先 `R2←R3` 再清 R3。
  ② callee 的寄存器（`%f_*`）生命期**保守地从 0 起算**（`record_live_range`）—— 线性扫描看不到
  CALL→callee→返回 这条边，否则 callee 会和 caller 的活跃值（out 指针）撞号 → STG 越界。
  判据：`check_device_call_abi` 加「RET 前两条」+「STG 指针号不被 callee 写」。
  e2e：`run_e2e.py --ptx spike/call/abi_probe.ptx --args 1 --expect 2 --min-insn 32`。
  松口：用到 R0..R9（容器 REGCOUNT=8）照跑，REGCOUNT 是否被硬件执行未验。

- **真机 e2e 第一轮 + `ret.abi` 的 w1 修正**（2026-12-22）—— `ret.abi` 的 w1 直接按
  `-(idx+1)*16` 回填（**指向函数头 pc 0**，同 ptxas；原来走标签会落在 prologue 之后）。
  `spike/e2e-simple/run_e2e.py` 加 `--min-insn N`（容器撑大）并修 `ptx_params` 只看 `.entry`
  的参数组。真机结论：ptxas 的 cubin 跑通；我们的 **CALL 能跑、RET 炸**（sanitizer:
  `Invalid PC at k+0x110`）；另发现 callee 与 caller 活跃 vreg 撞物理号的活性 bug。未绿。

- **返回地址的绝对 pc 回填**（2026-12-22）—— 合成语句 `retaddr.abi %pin4;` → `IMAD.MOV.U32 Rd,
  RZ, RZ, <imm>`，imm = `(idx+2)*16`（CALL 的下一条的 pc，同 ptxas -O0 的 `MOV R2, 0x40`），
  由 `resolve_branches` 的 `pending_abs_` 回填；并校验后面紧跟 `call.abi`，否则报错
  （不给静默错值）。`device_call_abi` 现在发 `retaddr.abi` 而不是 `mov.u32 %pin4, 0`。
  判据：`check_device_call_abi` 第二段断言「CALL 前一条的立即数 == (call_index+1)*16」。

- **`device_call_abi` 预处理**（2026-12-22，`src/codegen/device_call_abi.cpp`）—— device call
  的真 ABI：callseq 改写成 `%pinK`（形参 R0/R2、返回值 R0、返回地址 R3）+ `call.abi`/`ret.abi`，
  callee 的体接在 entry 的 `}` 之前（寄存器加 `f_` 前缀）。选路 `resolve_calls`：先内联，
  内联报错才试 ABI，两条都不行把两条原因一起报。判据 `test_lower: check_device_call_abi`。
  限制：一份 `.func`、≤2 个 `.b32` 形参、callee 标签不改名。

- **device call ABI 的合成语句 + 二遍定位**（2026-12-22）—— `call.abi <标签>;` →
  `CALL.REL.NOINC <imm>`、`ret.abi <标签>;` → `RET.REL.NODEC R2, <imm>`（返回地址寄存器固定
  **R2**，同 ptxas -O0）。w1 复用 `resolve_branches` 的 `pending_`（`delta*16-16`，与 BRA 同一套
  公式）。挂在 `emit_other` 的 kHeadTable 里（不涨 `emit_stmt` 的 CCN）。判据 `test_lower` 的
  `check_call_ret_abi`。**还没写**：把真实 PTX（`st.param` / `call.uni` / `ld.param [retval0]`）
  改写成这批合成语句的 `device_call_abi` 预处理。

- **`CALL.REL.NOINC` / `RET.REL.NODEC` 的编码**（2026-12-22，接 TODO ②）—— `Op::CallRel`
  (0x7944) / `Op::RetRel` (0x7950)：CALL 的 w1 = 相对目标（同 BRA 的 pc+16）、RET 的
  w0.byte3 = 返回地址寄存器、w1 = 相对函数头的偏移，两者 w2 底 = **0x03c00000**（不是 BRA 的
  0x03800000，负偏移补 0x3ffff）。encode + parse（`CALL.REL.NOINC <imm>` /
  `RET.REL.NODEC Rn, <imm>`）+ to_string 都加了，挂进 `parse_control`（`is_control_mnemonic`
  要认这两个助记符，否则解析不到）。判据：golden `call_ret`（两行，逐字节对 ptxas 的
  `abi_probe` 实测，只差 w3 调度字）；反向验证：把 w2 底换成 BRA 那个 → 两行红。

- **钉死物理寄存器的 vreg（`%pin<K>` → R<K-1>）**（2026-12-22）—— device call ABI 的前置
  （形参 R0/R2、返回值 R0、返回地址 R3 要钉在固定号上）。`lower.cpp: fixed_phys()`（与
  `%SPL`→R1 同一处特判）+ `LiveRange::pinned` + 分配器 `reserve_pinned()` **先占号**。
  判据 `test_lower` 的 `check_pinned_reg`（① `%pin3` 落 `IADD3 R2, …`；② 别的 vreg 不碰 R2）；
  反向验证：注释掉 `reserve_pinned` → ② 红（`ld.param` 抢到 R2）→ 回滚绿。踩坑：第一版用
  `%pin1`(R0) 只断①，**注入不预占照样绿**（R0 不在分配池里，`kFirstReg=2`）→ 改挑池内的 R2。

- **device call ABI 的字节级 spike**（2026-12-22，`spike/call/abi_probe.py`）—— 为 TODO ② 做的
  规格测量：cubin **只有一个 `.text.k`**（callee 体接在后面、无 `.rel.text.*`）+ 一条
  `$k$add2` FUNC GLOBAL 符号；`CALL.REL.NOINC` opcode **0x7944**（w1 = 相对目标，同 BRA；
  w2=0x03c00000）、`RET.REL.NODEC` opcode **0x7950**（w0.byte3 = 返回地址寄存器，w1 = 相对
  函数头的偏移，w2=0x03c3ffff）；返回地址是**绝对 in-text 偏移**（调用方 `MOV R2, 0x40` 装）。
  未验：参数/返回值约定（`st.param` 一条指令都没发、返回值 ptxas 放 R5）。**还没写实现**。

- **全局变量区（`c[0x4]`）落地**（2026-12-22，接 TODO ⑥；规格见 `spike/cubin-global/`）——
  cubin 侧新增 `src/cubin/globals.cpp`：`.nv.constant4`（每符号 8 字节地址槽）+
  `.rel.nv.constant4`（重定位，`r_info = sym<<32|2`）+ `.nv.global.init` + `OBJECT GLOBAL` 符号
  （`writer.cpp: rebuild_symbols` 加符号并回填重定位下标）；CLI 加
  `rebuild-cubin --globals=name:size:align[:init],…`（`--self-symtab` 被它隐含打开）。
  编码侧加 `Insn::const_bank`（文本 `c[0x4]` → w1 bit24..31 = **1**，与 `c[0x0]` 同 opcode）。
  `lower` 支持 `mov.u64 %rd, g_*`（`MOV Rd, c[0x4][槽*8]` + `IMAD.MOV.U32 Rd+1, RZ, RZ,
  c[0x4][槽*8+4]`；旧用例 `check_global_symbol_rejected` 改成 `check_global_symbol_lowered`）。
  判据：golden `global_cbank`（2 行 ptxas 实测字节）+ `test_lower` 两个形态断言 + 真机
  `u32_global_e2e`（`out[0] = g_counter + 1` = 101，容器里没有全局变量）；反向验证两次
  （bank 字节写 0 → golden 两行 + e2e 红；高半读错槽 → 形态 + e2e 红）。`make check`
  63 → **64**。**坑**：有全局变量时不能把 `.nv.info` 等四个「可丢段」丢成 SHT_NULL（丢了
  `cuModuleLoadData` 报 200；无全局时同样丢法没事，根因未查 → `--globals` 时不丢）。
  同轮续做**符号直接做地址**（`ld/st.global [g_cnt]`）：`lower_mem.cpp:
  resolve_global_addrs` 在 token 级改写成 `mov.u64 %gq1, g_cnt; ld ... [%gq1];`
  （并补一条 `.reg .b64 %gq1;` 中间声明）→ **覆盖率 50 → 51**（`--baseline` 同步）、
  缺口表 300 → **268 处**；判据 `check_global_symbol_address` + `u32_global_e2e` 改成
  两条路都读（`out[0] = g+g+1` = **201**）；反向验证：关掉改写 → 形态 4 断言 + e2e 红。
  再续 **`.const`（`c[0x3]`）**：`cubin/globals.cpp` 加 `build_const_sections`（`.nv.constant3`，
  **无重定位**）+ `--consts=name:size:align[:init]`；`ld.const.*` → `MOV Rd, c[0x3][off]`
  （`emit_ld_const` + `collect_const_offsets`）；顺带**订正 bank 字段的位域** —— 它是
  w1 的 **bit22..25 且就是 bank 原值**（早先记的「bit24..31、`c[0x4]`→1」只是可见半截：
  `1<<24 == 4<<22`；`c[0x3]` = `3<<22` = 0x00c00000，ptxas 的 `FMUL R5, R0, c[0x3][0x0]` 实测）。
  判据：golden `global_cbank` 多一行 + `check_ld_const` + 真机 `u32_const_e2e`
  （`--consts=c_scale:4:4:0x41200000` → 10.0f 平方 = 100.0f = 1120403456）；反向验证：
  bank 3 的字段写 0 → golden + e2e 红（结果 0）。**覆盖率 51 → 52**、`--baseline 52`、
  缺口表 268 → **267 处**；`make check` 64 → **65**。
- **清 ⑥ 的尾巴：`.nv.global`（NOBITS）**（2026-12-22）—— 全局变量按 ptxas 的分法一分为二：
  有初值的 → `.nv.global.init`（PROGBITS），**没初值的 → `.nv.global`（type 8 NOBITS，
  `nobits_size` 只进段头、文件里不占字节）**；`OutSection::nobits_size` +
  `layout_offsets` 不为 NOBITS 推游标；`--globals=name:size:align[:init]` 的**第 4 段给不给**
  就是「有没有初值」（`g_cnt=0` 与 `g_cnt;` 在 ptxas 里也是两份段）。判据：
  `test_cubin_file` 的 `test_global_sections_split` + 真机 `u32_global_e2e` 多一个 `g_zero`
  （无初值，驱动补 0 → 201）；反向验证：`has_init` 写死 false → e2e 得 1 红。**TODO ⑥ 全清**。

- **全局变量区（`c[0x4]`）的 spike 结论**（2026-12-22，`spike/cubin-global/`）——
  TODO ⑥ 的规格量完了（上一次是「试 115 行后回滚」，这次先量后写）。新增 `probe.py`
  （5 个只差一处的变体 → 段表 / 符号表 / `.nv.info` 逐属性 diff，快照 `probe-output.txt`）+
  `run_cubin.py`（ctypes 调 `libcuda` load+launch，可 `--patch bank=/attr1c=/norel/initzero`
  做单变量实验）。**结论**：多 4 个段（`.nv.constant4` 每符号 8 字节地址槽、`.rel.nv.constant4`、
  `.nv.global.init` / `.nv.global`(NOBITS)）+ `OBJECT GLOBAL` 符号；`.rel` **必须有**
  （删掉 → 真机 `cuCtxSynchronize` rc=700）；`.nv.global.init` 的字节生效（清零 → 结果 100→0）；
  `.nv.info.<k>` 的 `0x0a` bank 字段在有全局时是 6，但**驱动不看它**（改成 0/4/7/255 结果一样）；
  SASS 侧 `c[0x4]` 与 `c[0x0]` 同 opcode，差别只在 **w1 bit24..31 = 1**（→ `Insn::const_bank`）。
  实现清单见该 README §7；未验项写在 §8。

- **`lower` 指令缺口登记表 + 扫描脚本**（2026-12-22）—— 新增
  [`docs/instruction-gaps.md`](docs/instruction-gaps.md)（**39 类 / 333 处**，剔掉 hacc 的负向
  测试产物后；含 PTX ISA 9.5 章节号）与 `tests/scripts/lower_gaps.py`。
  脚本扫的是「**全部**不支持形态」：把报错那一行所在的整条语句换成 `bar.sync 0;`（保持行数），
  再跑 `lower`，直到编过 —— 沿途每条报错都记下来并按**根因**归类（`lower_coverage.py` 只看
  第一条）。数字：85 个真产物里 50 能 lower、35 卡住；结构性 9 类（90 处、首错 13）+
  指令级 30 类（243 处、首错 22）；「只差这一类就通」的产物也列了（wmma +3、device call +4、
  `sqrt.rn.f32` +2 …）。
  **顺带发现**：`lower_coverage.py` 的 86 分母里含 1 个**人为破坏**的负向测试产物
  （`ctxas_negative_mnemonic.ptx`，`ld.param.u64` → `lld.param.u64`，永远编不过）→ 真分母 85；
  已进 TODO「待决策」，本轮**没动**分母（`--baseline 50` 不变）。
- **多条诊断的输出顺序与计数钉住了（M0 收尾）**（2026-12-22）—— 新增
  `tests/cases/multi_diag.ptx`（基底 `e2e_cp_async.ptx`，六条规则各注入一处 → **10 条**诊断）
  + `tests/scripts/check_diag_order.sh`（断行号**序列**逐项相等 + 末行 `ctxas: N 个问题`），
  ctest `cli_check_diag_order`。顺序恒为 R1→R2→R3→R5→R4→R6（**按规则、不按行号** ——
  R6 那条的 57 比 R4 的 94 小，所以「改成按行号排序」或「规则顺序被调换」都会红）。
  反向验证两次：R4/R6 对调 → 序列红；汇总行挪到诊断之前 → 末行断言红。`make check`
  62 → **63**。

- **设备调用的 PTX 级内联**（2026-12-21，`spike/call/`）—— `src/codegen/inline_calls.cpp`：
  entry 里每个 `call.uni` 的 callseq 块整块换成 callee 的体（寄存器加 `d<k>` 前缀；
  `ld.param` → `mov`、`st.param [func_retval0]` → `mov` 到调用方 retval 目的地、`ret` 丢掉）。
  外部函数 / 递归 / 有分支的 callee 明确报错。真机 `u32_device_call_e2e`；
  **覆盖率 49 → 50 / 86**（`e2e_device_call` 通了）。

### Added

- **`setp.*.s64`（BoolOp 拼）**（2026-12-21，`spike/isetp64/`）—— ISETP 的 `.EX` 语义没验对，
  改用 PTX ISA §9.7.7.2 的 `setp.CmpOp.BoolOp`：ptxas 实测 **OR = w2 0x400、XOR = 0x800**。
  64 位比较 = `ISETP.EQ.AND`（高字相等）+ 低字无符号 `.AND` + 高字 `.OR`（2~3 条 ISETP，
  临时谓词借 kCarryPred/P6）。真机 `u32_setp_s64_e2e`；**覆盖率 47 → 49 / 86**
  （`e2e_ptr_diff` / `ptr_diff` 通了）。

### Fixed

- **参数偏移算错（`(.u32, .u64)` 里 u64 落到 0x164 而不是 0x168）—— 静默错值（2026-12-20）**。
  根因是**同一件事有两份实现、两套规则**：`codegen/lower.cpp: collect_params`（只在写了
  `.align` 才对）与 `cubin/nv_info.cpp: param_offsets`（按 size 对齐）。ptxas 实测
  （`spike/param-layout/`）的规则是：显式 `.align` 优先；`.b8[N]` 数组默认只到 **4**；
  标量按自身大小（u64 → 8）。现在**唯一实现**在 `include/ctxas/ptx/param_layout.hpp`
  + `src/ptx/param_layout.cpp`，两处都调它。判据：`tests/unit/test_param_layout.cpp`（5 组）
  + `test_lower` 的 `check_param_offsets`（必须见 `0x168`、不得见 `0x164`）+ 反向验证。
  ⚠️ 现成的受害产物：`hacc/build/tests/e2e_byte_perm_funnel.ptx`（`.u64,.u64,.u32,.u64,…`）
  —— 它还卡在 `prmt.b32`，所以这个错**还没在 e2e 上暴露**。

### Fixed

- **`setp.{lt,le,gt,ge}.s32` 以前按无符号（`.U32`）编**（2026-12-21，`spike/isetp64/`）——
  静默错值：`-1 < 0` 判成假。语料里 47 个能 lower 的产物有 10 个含这种比较。
  Insn 加 `isetp_signed` → w2 `| 0x200`、文本不写 `.U32`、parse 两种都认。
  golden `isetp_signed.txt` + 真机 `u32_setp_s32_e2e`。ISETP 的 `.EX` 字段也一并摸清
  （bit8 = 0x100、`.EX` 时 bit4..6 是额外谓词），但**语义没验对** →
  `setp.*.s64` 的 lowering 仍报错（见 `docs/TODO.md`）。

### Added

- **`shr.u64`**（2026-12-21，`spike/shr64/`）—— 低半 `SHF.R.U64 Rd, Ra_lo, imm, Ra_hi`
  （funnel 型，w2 = 0x1200 | rc、byte3 是 Ra）+ 高半 `SHF.R.U32.HI`；位移 32 是搬字
  （SHF 位移量只有 5 位）。golden `shr64.txt` + `check_shr64` + 真机 `u32_shr64_e2e`。
- **`neg.s64`**（= 0 − a；与 `sub.s64` 同形，第一源 RZ）+ 真机 `u32_neg64_e2e`。
- `emit_arith_64` 改**表驱动分派**（add / sub / neg / shr）。

### 未修

- ⚠️ **`setp.{lt,le,gt,ge}.s32` 仍按无符号（.U32）编** —— 10 个能 lower 的产物受影响
  （静默错值）。见 `docs/TODO.md` 顶部。

- **`sub.s64` / `sub.u64`**（2026-12-21，`spike/sub64/`）—— 低半 `IADD3 Rd, P6, Ra, -Rb, RZ`、
  高半 `IADD3.X Rd+1, Ra+1, ~Rb+1, RZ, P6, !PT`；`-` 与 `~` 是同一个 w1 bit31。
  立即数：低半 `0 - imm`、高半 `0xFFFFFFFF`。golden `iadd3_sub.txt` + `check_sub64` + 真机
  `u32_sub64_e2e`。**覆盖率 46 → 47 / 86**（`e2e_pointer_address_space`）。
- **修掉静默错值**：`reg_word1` 没置修饰位 → 寄存器源的 `sub.s32` 编出的是**加法**；
  同时 `-R` / `~R` 前缀进 parse（`emit-text` round-trip 以前对 `-R5` 解析失败）。

- **cvta 四族都折成别名**（2026-12-21，`spike/cvta-fold/`）—— `cvta.shared.u64` /
  `cvta.local.u64` / `cvta.to.local.u64` 与 `cvta.to.global.u64` 一样**不产指令**
  （ptxas 实测），统一走 `is_cvta_alias(head)` + `emit_cvta_alias`。单测
  `check_cvta_shared` + 真机 e2e `u32_cvta_shared_e2e`；覆盖率 46 不变（下一站是 wmma）。

- **`setp.{eq,ne,lt,le,gt,ge}.f32` → FSETP**（2026-12-21，`spike/fsetp/`）—— 修掉一个
  **静默错值**：它原先按整数 ISETP 编（比位模式，`-1.0f > 0.0f` 会成真）。opcode
  reg 0x720b / imm 0x780b；与 ISETP 同一位域，但比较码 4 位、无 0x70 的 U32/S32 尾。
  golden `fsetp.txt` + 真机 e2e `min_fsetp`。
- **`abs.f32` → `LOP3.LUT Rd, Ra, 0x7fffffff, RZ, 0xc0`**（2026-12-21）—— 走已有的
  LOP3 立即数路清符号位（ptxas 用 `FADD |Ra|, -RZ`，语义等价）。
- **覆盖率 45 → 46 / 86（53%）**：`e2e_round_fma` 整条通了。baseline 46，make check 55。

- **`cvt.{rzi,rmi,rpi,rni}.f32.f32` → FRND**（2026-12-21，`spike/frnd/`）—— 覆盖率没变
  （`e2e_round_fma` 还差 `abs.f32` 与 FSETP）。与 F2I 同形（源在 w1），
  `w2 = 0x00201000 | (舍入 << 14)`。golden `frnd.txt` + `check_frnd`。
- **`setp.*.f32` 从「静默错值」改成明确报错**（2026-12-21）—— 它原先按整数 ISETP 编
  （`ISETP.GT.U32`，比位模式：`-1.0f > 0.0f` 会成真）。它是 FSETP（另一个 opcode +
  16 档浮点比较码）。在 FSETP 实现前一律报「要 FSETP，还没做」。

- **`cvt.{rzi,rmi,rpi,rni}.{s32,u32}.f32` → F2I**（2026-12-21，`spike/f2i/`）——
  覆盖率 **43 → 45**（`range_for` / `e2e_range_for`；这两个产物只差这一条）。
  与 I2F 同形（源在 w1、byte3 恒 0）；`w2 = 0x00203000 | (有符号 ? 0x100 : 0) |
  (舍入 << 14)`。四种舍入都做了；文本与 nvdisasm 同形（`F2I.TRUNC.NTZ`）。
  测试：golden `f2i.txt` + `check_cvt_more` + 真机 `u32_f2i_e2e`（3.75f → 3+3+4+4=14）。
  反向验证：舍入位写死 0 → golden 4 行 + e2e 红。
- **`cvt.u64.u32` / `cvt.s64.s32`**（`spike/cvt64/`）—— 覆盖率**没变**（后面还卡
  `sub.s64` / `mul.lo.s64`）。ptxas 走 UR，ctxas 用普通寄存器对（低半 MOV + 高半 0 /
  符号位 `SHF.R.S32.HI 0x1f`）。

- **`prmt.b32` → PRMT + `shf.l|r.wrap.b32` → SHF.L.W.U32.HI / SHF.R.W.U32**（2026-12-21，
  `spike/prmt/` + `spike/shfwrap/`）—— 覆盖率 **41 → 43**（`byte_perm_funnel` 两条通）。
  PRMT：w1 = 选择子（0x7216 reg / 0x7816 imm）、w2 低字节 = 第二个数据字。SHF 的 `.W` 档：
  三源（Ra 低字 / w1 位移量 / w2.low 高字），w2 的 bit11 = `.W`、bit16 = `.HI`（只跟左移走）。
  修掉一个既有隐患：`w0_dst_rz` 把 SHF.R 的 byte3 写死 RZ —— `.W` 档要写低字，
  否则半个数据被抹成 0（真机 e2e 抓到的）。
  测试：golden `prmt.txt` / `shf_wrap.txt` + `check_prmt_shf` + 真机 `u32_prmt_e2e`
  （期望值取 ptxas 自己编同一段 PTX 的结果）。反向验证：`w0_shfr` 的 wrap 分支写死 →
  golden 两行 + e2e 红。

- **`abs.s32` → IABS（`spike/abs/`）+ `selp.b32|u32|f32` → SEL / FSEL（`spike/selp/`）**
  （2026-12-21）—— 覆盖率 **39 → 41**（`e2e_ternary` / `ternary_full` 通）。
  `abs.s32` 与 I2F 同形（源在 w1、w2 恒 0、opcode 0x7213）。`selp` 的**谓词在 w2 的
  bit23..25（取反 bit26）**，与 ISETP 的合并谓词同一个位域；`selp.f32` 是 FSEL（0x7208）。
  SEL 只有一个立即数槽 → a 是立即数时**换位 + 取反**，两个都是立即数时先 `IMAD.MOV.U32`
  把 a 搬进 Rd。测试：golden `sel.txt`、`check_selp`、真机 `u32_selp_e2e`（60）。
  反向验证：`w2_sel` 取反位写死 → golden 三行 + e2e 红。

- **`mul.lo.s32` → `IMAD Rd, Ra, Rb|imm, RZ`（2026-12-21，`spike/mullo/`）** ——
  覆盖率 **38 → 39**（`e2e_make_vectors` 通）。与 `mad.lo.s32` 同一条 IMAD，第三源恒
  RZ；`emit_mul_lo` + `kHeadTable` 一行就够。测试：`check_mul_lo` + golden 一行 +
  真机 `u32_mullo_e2e`（84）。反向验证：`rc_reg` 写错 → 两处红。
  负向用例的宿主从 `mul.lo.s32` 换成 `atom.global.add.u32`。

- **`fma.rn.f32` → `FFMA`（2026-12-20，`spike/ffma/`）** —— 覆盖率 **37 → 38**
  （`e2e_sgemm` 整条通了）。字段与 IMAD 同构：`Rd`=w0.byte2、`Ra`=w0.byte3、`Rb`=w1、
  **`Rc`=w2 低字节**；opcode 寄存器源 `0x7223` / 立即数源 `0x7823`（`0fXXXXXXXX` 的位
  模式原样进 w1）。四件套：`emit_fma`（4 操作数）+ `kHeadTable` 一行 + encode 两行 +
  `parse_ffma` 一行；测试 `test_ffma` / `check_fma` / 真机 `f32_e2e_fma`（10.25）。
  反向验证：`w2_ffma` 的 Rc 错一位 → `test_sass_encode` + `f32_e2e_fma` 红。

### Changed

- **`lower.cpp` 按指令族拆三个 TU（P2，2026-12-20）** —— 2622 行 →
  `lower.cpp` **1520**（骨架：阶段驱动 / 寄存器·谓词分配 / CFG / 公共小工具）
  + `lower_arith.cpp` **364**（算术族）+ `lower_mem.cpp` **504**（访存族），
  外加 `lower_internal.hpp` **369**（`Emitter` 类声明 + 跨 TU 的类型/辅助函数声明）。
  **只搬定义、不改逻辑**：原匿名空间的实体改住 `ctxas::codegen::lower_detail`
  （跨 TU 必须给名字），`lower_entry` 前 `using namespace lower_detail`；
  `CMakeLists.txt` 加两个源文件。`make check` 仍 49/49、零 SKIP。

- **表驱动分派（P1，2026-12-20）** —— 四处 if 链换成表，**加一条指令 = 加一行**，
  不再「先抽函数才能过 CCN 门」：
  `lower.cpp` 的 `emit_other`（`kHeadTable`：前缀 → 成员函数指针）、
  `parse.cpp` 的 `parse_by_table`（I2F/SHF.R/IMNMX）+ `op_from_mnemonic`（助记符 → `Op`）、
  `encode.cpp` 的 `word0_unary` / `word2_unary`（`Op` → w0/w2）。
  顺带删掉 `is_arith` / `emit_arith_special` / `parse_reg_insn` 里的 I2F 分支。
  CCN=10 的函数 20 → 17。⚠️ 表里**顺序即优先级**（`mul.wide.` 在 `mul.` 之前）——
  反向验证：把 `mul.` 提到前面 → `test_lower` + `u32_mulwide_e2e` 红。
  `docs/adding-an-instruction.md` 加「0.5 表驱动分派」一节。
  **第二轮**：`word0_special` / `word1_for` / `word2_of_reg` / `to_string_special` /
  `format_reg_insn` / `arith_op` / `emit_load` / `emit_store` 也表化 —— 「按指令分派」的链
  **全部**换完，CCN=10 的函数 20 → **12**。反向验证：`w1_barsync` 位移 22→21 →
  `test_sass_encode` 的 `bar_sync 0x1` 行红。
- **`lower` 的语句切分复用 `ptx/statement`（2026-12-20）** —— 删掉自己那套按 `;` 切
  （`is_decl` 一起删了）。收益：`{ … }` 的 device-call 块以前被当成**语句头**，报
  「不支持的语句：{」；现在报错指向块里的真指令（3 个产物的首错从 `{` 变成 `st.param`）。
  复用还顺带接上了它处理过的向量操作数逗号 / 标签 / 块花括号。判据：`test_lower` 的
  `check_block_statement` + 反向验证（丢掉 `@%p` 前缀 → 3 条 e2e 红）。
- **`lower_coverage.py` 的分母**：剔掉 13 个没有 `.entry` 的 spike 产物（它们**永远过不了**）
  —— `37/99` → **`37/86（43%）`**；`--baseline` 语义不变（数的是能 lower 的个数）。
- **新增 [`spike/README.md`](spike/README.md)**：31 个探针目录的索引（结论一句话 + 重跑命令）。

- **64 位算术 / 比较 / 存储改成「明确报错」（2026-12-13）** —— 修的是**静默错值**。
  `emit_arith` / `emit_setp` / `emit_st_global` 对 64 位源都只发**一条** 32 位指令
  （`IADD3` / `LOP3` / `SHF` / `ISETP` / `STG.E U32`）→ 高半直接丢：`add.s64 %rd8, %rd3, %rd7`
  编出来只有 `IADD3 R14, R4, R16, RZ`。现在 `has_64bit_type`（`.s64/.u64/.b64/.f64`）
  一律拒绝（「不支持的 64 位算术：add.s64（…）」）。
  **代价如实写：`lower` 覆盖率 13 → 6** —— 掉下去的 7 个本来就是「编得出来但算错」，不是真覆盖。
  真形态已 spike（`spike/add64/`：低半 `IADD3 Rd, Pn, Ra, Rb, RZ` 写进位、高半
  `IADD3.X …, Pn, !PT`），但 `.X` 位域与进位谓词的分配还没做 → 队列里。
  判据：`test_lower` 的 `check_64bit_rejected`（add/sub/and/shl/setp/st 六条）+ 两次反向验证。

### Added

- **`mov.pred %pX, 0|-1|%pY` → ISETP（2026-12-20）** —— `make check` **46 → 48**；
  **`lower` 覆盖率 36 → 37**（+1，`spike/logic_ptr.ptx`）。**SASS 没有谓词搬移指令** →
  三种都编成 ISETP：常量假 `ISETP.NE.U32.AND Px, PT, RZ, RZ, PT`（RZ≠RZ）、常量真
  `ISETP.EQ.…`、**复制 `ISETP.T.U32.AND Px, PT, RZ, RZ, Py`**（cmp=T 恒真 AND
  合并谓词 = Py）。副产物：首次给 ISETP 加了**合并谓词**字段（`Insn::isetp_combine`，
  w2 的 bit23..25，7 = PT — spike/movpred/ 的改字节实测；老 golden 一字不改）。
  `emit_mov_pred`；golden `isetp_combine.txt`（round-trip 验证，注明非 ptxas 产物）；
  e2e `u32_mov_pred_n0_e2e` / `u32_mov_pred_n1_e2e`。三次反向验证都先红后绿。
  ⚠️ 谓词复制**不能**用别名糊：那是条件赋值，别名会把源谓词改掉。

- **`max/min.s32/u32` → `IMNMX[.U32] Rd, Ra, Rb, !PT|PT`（2026-12-20）** ——
  `make check` **44 → 46**；**`lower` 覆盖率 35 → 36**（+1，`tests/e2e_scalar_kernel`）。
  字段（`spike/imnmx/` 实测）：w0 opcode `0x7817`（立即数）/ `0x7217`（寄存器）—— 就是
  `0x7a17` 按源类型清 bit9/bit11（与 IADD3 同一套）；w2 = `0x03800000`
  | **`0x04000000` = max**（`!PT`）| **`0x200` = 有符号**（四种组合都实测）。
  新增 `Op::Imnmx` + `Insn::imnmx_max`；`emit_imnmx`（`max.f32` 等明确报错）+ `parse_imnmx`
  + `format_imnmx`；`word2_special` 的 I2F/SHF.R 两分支抽成 `word2_unary`（压 CCN）。
  golden `imnmx.txt` 五行；e2e `u32_imnmx_max_s32_e2e` / `u32_imnmx_max_u32_e2e`。
  三次反向验证（w2 的 max 位 / lower 忽略 max 标志 / lower 忽略 unsigned）都先红后绿。

- **`shr.s32/u32` → `SHF.R.{S32,U32}.HI Rd, RZ, <位移量>, Rs`（2026-12-20）** ——
  `make check` **42 → 44**；**`lower` 覆盖率 34 → 35**（+1，`tests/e2e_bitwise`）。
  字段（`spike/shr/` 实测）：opcode **`0x7819`**（立即数位移）/ **`0x7219`**（寄存器位移）、
  dst = w0.byte2、**byte3 恒 RZ**（`.HI`）、**被移位的源在 w2 低字节**、位移量在 w1；
  w2 = `0x00011400` | (unsigned ? `0x200` : 0) | 源 —— **与 SHF.L 的布局完全不同**。
  ⚠️ 第一版把 `ShfR` 写成与 `ShfL` 同值（0x7a19），`SHF.L` 的 golden 立刻被认成 `SHF.R`
  → 拆成 `ShfRImm` / `ShfRReg` 两个实测 opcode。`emit_shr`（`shr.u64` 明确报错）+
  `parse_shfr` + `format_shfr`；golden `shf_r.txt`；e2e `u32_shr_u32_e2e` / `u32_shr_s32_e2e`。
  三次反向验证（w2 的 0x200 / lower 忽略 unsigned / 源填进 byte3）都先红后绿。

- **`cvt.rn.f32.s32/u32` → `I2F[.U32] Rd, Rs`（2026-12-20）** —— `make check` **40 → 42**；
  **`lower` 覆盖率 31 → 34**（+3，**真解锁**：`tests/e2e_incrdecr` / `spike_gaps/incrdecr_e2e` /
  `tests/template_device_naming`）。
  字段（`spike/i2f/` 实测）：opcode **`0x7306`**（寄存器源；常量 bank 档 `0x7b06` 不走）、
  dst = w0.byte2、**源在 w1**（**不是** byte3 —— 与 IADD3/SHF 相反）、w0.byte3 恒 0；
  w2 = `0x00201000` | (signed << 10)（有符号 `0x00201400` / 无符号 `0x00201000`；舍入在
  bit 14..15，四种都实测过但 `lower` 只放 `.rn`）。新增 `Op::I2F` + `Insn::cvt_unsigned` +
  `emit_cvt`（别的 cvt 形态明确报错）+ `parse_i2f` / `format_i2f`。
  判据：golden `i2f.txt`（signed/unsigned 两行）+ `test_lower` 的 `check_cvt`
  + 真机 `u32_cvt_s32_e2e`（n=-4 → 0xC0800000）+ `u32_cvt_u32_e2e`（n=3e9 → 0x4F32D05E）
  + 三次反向验证。⚠️ `cvt.sN.sN` / `cvt.rn.fN.fN`（f16）/ `cvt.uN.uN` 是**另外三条指令**，未做。

- **`mad.lo.s32` → `IMAD Rd, Ra, Rb, Rc`（2026-12-19）** —— `make check` **40 → 40**；
  **`lower` 覆盖率 31 → 31**（**阻塞下移**：mad 5 → 0）。
  字段：`Rd`=w0.byte2、`Ra`=w0.byte3、`Rb`=w1、`Rc`=w2 低字节；
  opcode 随 Rb 类型：reg `0x7224`（与 `IMAD.MOV.U32` 同一档）/ imm **`0x7824`**
  （**不能**用 0x7424 —— nvdisasm 报 `imad__RRsI_RRI` undefined：那个 opcode 不接受
  非 RZ 的 Ra/Rc）；w2 还要 **0x200**（signed → nvdisasm 显示 `IMAD`，否则 `IMAD.U32`）。
  新增 `Insn::rc_reg`（Rc）与 `Insn::imad_signed`；`emit_mad` + `Op::ImadImm`（0x7824）。
  判据：golden `imad_signed`（两条：all-reg / imm 乘数，w0..w2 逐字节）+ `check_mad`
  + 反向验证（去掉 0x200 位 → golden 2 断言红）。
  ⚠️ 不做 ptxas 的 `LEA` 强度削减（2 的幂乘数）；`mad … imm, imm`（c 也是立即数）明确报错。

- **`mov` 寄存器源 + 去掉「声明数 256」门槛（2026-12-19）** —— `make check` **40 → 40**；
  **`lower` 覆盖率 31 → 31**（**阻塞下移**：`mov` reg 4 → 0、寄存器超 256 2 → 0）。
  ① `mov.u32 %r1, %r2`（reg-reg）→ **`IMAD.MOV.U32 Rd, RZ, RZ, Rs`**（opcode 0x7224）：
  与立即数版 `ImadMovImm`（0x7424）只差 bit 9，且 **w2 的低字节是源寄存器**；
  `mov.f32` 也进 `emit_mov`（`0f` 前缀的字面量走 `parse_u32`，早就支持）。
  spike：`spike/sass-movreg/README.md`；golden：`tests/golden/sass/imad_mov_reg.txt`。
  ② `record_reg_decl` 原来按**声明数**卡 256 —— 但真正的分配是 `allocate_registers`
  按**生命期**做的（声明数只是上界）：`e2e_sgemm_reg` 声明 306 个、只用 209 个。
  现在不再用声明数当门槛，真放不下时 `allocate_registers` 报「寄存器不够用」。

- **`%SPL` + `st.local` / `ld.local`（2026-12-19）** —— `make check` **39 → 40**；
  **`lower` 覆盖率 31 → 31**（**阻塞下移**：`%SPL` 7 → 0）。
  `%SPL` = **R1**（stack pointer，prologue 已发 `MOV R1, c[0x0][0x28]`）——
  `reg_of` 特判 + `record_reg_decl` 不占寄存器池；
  `mov.u64 %SPL, __local_depot0` → 栈帧分配 `IADD3 R1, R1, -<size>, RZ`
  （size **向上对齐 8**：实测 4→8、12→16、36→40、64→64）；
  `st.local.*` → `STL`（0x7387）/ `ld.local.*` → `LDL`（0x7983）——
  字段布局与 STG/LDG **同构**，只差 opcode、w2 宽度位、**LDL 的 w1.low8 = 0**
  （LDG 是 0x04）。spike 结论：`spike/sass-local/README.md`。
  判据：`test_lower` 的 `check_local_spl` + 真机 `u32_local_e2e`（out[0]=n=42）
  + 反向验证（st.local 偏移写错 → e2e 红；栈帧符号写错 → 单测红）。
  ⚠️ `u32_e2e.py` 加 `CTXAS_E2E_KEEP_PROLOGUE=1`（脚本默认会删 stack pointer 那行，
  local 用例必须留着 —— 删了是野地址）。

- **谓词按生命期复用（2026-12-19）** —— `make check` **39 → 39**；
  **`lower` 覆盖率 31 → 31**（**阻塞下移**）。
  谓词池只有 P0..P5 六个（P6 留给 64 位加法的进位、P7 是 PT），而 LLVM 后端会声明
  `%p<9>` / `%p<25>`（`e2e_int_builtins` 用到 14 个）—— 按「一个 `%p<N>` 占一个
  物理谓词**全程**」装不下。实际产物里谓词**短命**（`setp` 后紧跟 `@%p bra`）。
  现在：`pred_of` 在收集遍把谓词的生命期记进 `ranges_`（key = `"p#<N>"`）+ cfg 的
  use/def 事实；`allocate_preds` 按生命期分配（**优先「声明号 - 1」**，保持老映射）；
  `alloc_pred` 不再在声明阶段报「谓词超过 6 个」。
  **效果：谓词超限 5 → 0**（5 个产物前进到下一层阻塞：`%SPL` / `not.b32`）。
  判据：`test_lower` 的 `check_pred_reuse`（声明 `%p<9>` 用 8 个短命谓词 →
  能 lower，物理谓词号 ≤ P5）+ 反向验证（不复用 → 红）。

- **struct 参数 + 向量加载（2026-12-19）** —— `make check` **38 → 39**；
  **`lower` 覆盖率 28 → 31**（+3）。
  ① **struct 参数**：`.param .align 16 .b8 k_param_0[12]` —— `parse_param_decl`
  认 `.b8 NAME[SIZE]` + 记 `.align N`；`collect_params` 按 align 对齐
  （实测 ptxas：`.align 16` 的 struct 之后是 **0x170**，不是 0x16c）。
  ② **带偏移的 param 读**：`ld.param.u32 %r1, [k_param_0+8]` → `c[0x0][0x168]`。
  ③ **向量加载**：`ld.param.v4.f32 {%f1,%f2,%f3,%f4}, [name]` → **展开成 4 条 MOV**
  （ptxas 实测：`MOV Rd, c[0x0][off+k*4]`，**不需要新指令**）。
  判据：`test_lower` 的 `check_struct_param`（0x160/0x164/0x168 + `!saw_16c`）+
  真机 `u32_struct_param_e2e`（out[0] = d.x+d.y+d.z = 6）+ 反向验证
  （对齐写错 → 两个都红）。
  ⚠️ **反向验证的教训**：第一次注入「对齐写错」时 `test_lower` 仍绿 ——
  因为断言只查 `saw_170`，而 `k_param_1` 的**高半**恰好也是 0x170。
  改成 `CHECK(!saw_16c)`（不该出现的未对齐偏移）才抓到。
  顺带：`u32_e2e.py` 加 `CTXAS_E2E_CONTAINER` / `CTXAS_E2E_STRUCT`（自定义容器 + struct 实参）。

- **`.u32` shared 标量 + 符号名做地址（2026-12-19）** —— `make check` **37 → 38**；
  **`lower` 覆盖率 25 → 28**（+3）。
  hacc 产物里有 `.shared .align 4 .u32 __shared_A_$_0;`（标量，不是 `.b8` 数组）+
  `st.shared.u32 [__shared_A_$_0], %r`（**符号名直接做地址**，不经 `mov.u64`）。
  ptxas 编成 `STS [RZ], R0`（addr_reg = RZ、偏移进 imm）。
  偏移规则与 `.b8` 数组一致（按声明顺序累加，`.u32` 大小 4 —— 实测 s0/s1/s2 → 0/4/8）。
  判据：`test_lower` 的 `check_shared_scalar_sym`（`STS [RZ.64]` + `+0x4`）+
  真机 `u32_shared_sym_e2e`（out[0] = s0 + s1 = 49）+ 反向验证
  （标量大小写错 4→8 → `test_lower` 1 断言红 → 回滚绿）。
  ⚠️ **反向验证的教训**：e2e 抓不到「偏移一致地错」（s1 的写和读都用错偏移 →
  结果仍对）—— 只能靠形态断言（检查 `+0x4`）抓到。

- **谓词按实际使用分配 + 访存地址偏移（2026-12-19）** —— `make check` **37 → 37**；
  **`lower` 覆盖率 25 → 25**（阻塞下移）。
  ① **谓词按实际使用分配**：LLVM 后端批量声明 `%p<9>` / `%p<25>`，实际只用几个。
  **优先老路**（按声明数不超限 → 保持 `%p<N>` → P<N-1> 的映射，行为不变）；
  超限时才按使用压缩。效果：谓词超限 **10 → 5**。
  ② **访存地址偏移**：`st.global.u32 [%rd1+4], %r9` 这种（`%rd1+4` 是一个 token）。
  偏移进 `insn.imm`（编码器存原值，不 <<6）。效果：未声明虚拟寄存器 **5 → 0**。
  判据：`test_lower` 的 `check_pred_by_usage` + `check_mem_offset` +
  反向验证（退回按声明数分配 → `test_lower` 2 断言红 → 回滚绿）。
  ⚠️ **`mad.lo.s32` 调研后放弃**：hacc 是 `mad.lo.s32 d, a, imm, c`（第二源立即数、
  第三源寄存器）。ptxas 按乘数分两路：2 的幂 → `LEA`（新指令）、非 2 的幂 → `IMAD`
  （opcode 0x7624，a=w0.byte3、b=w2.byte0、c=w1；立即数先 materialize 到寄存器）。
  需要 `LEA` + `IMAD` 两种，工作量比预想大 —— IMAD 的实现试过后**回滚了**。

- **`bar.sync`（2026-12-19）** —— `make check` **36 → 37**；
  **`lower` 覆盖率 22 → 25**（+3）。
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

- **shared 访存 + shared 符号地址（2026-12-19）** —— `make check` **35 → 36**；
  **`lower` 覆盖率 22 → 22**（阻塞下移，没新增通过）。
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
  顺带：`emit_stmt` 的 `st.*` 分派抽成 `emit_store`、`word1_for` 的访存分支抽成 `mem_word1`
  （加 STS/LDS 后 CCN 到 11，上限 10）。

- **`%ntid.x` / `%ntid.y`（2026-12-13）** —— `make check` **34 → 35**；
  **`lower` 覆盖率 20 → 22**（+2）。
  **不是 S2R**，是常量 bank 0x0 的读（ptxas 逐个实测：x→`c[0x0][0x0]`、
  y→`c[0x0][0x4]`、z→`c[0x0][0x8]`，**步长 4**）。编码走 `imm_is_const = true`
  （与 `ld.param` 同一条路，编码器无需改）。`%ntid.z` 暂不支持（hacc 产物没出现过）
  → 明确报错，不猜。
  判据：`test_lower` 的 `kNtid`（形态断言找 `c[0x0][0x0]`/`c[0x0][0x4]`）+ 真机
  `u32_ntid_e2e`（block_x=8, block_y=3 → 8+3=11）+ 反向验证（y 的偏移 0x4→0x8
  → 单测与真机**双红** → 回滚绿）。
  `u32_e2e.py` 加可选 `block_x` / `block_y`（第 6/7 个参数，默认 1）——
  1×1 启动下 `%ntid.x` 恒为 1，分不出「读对了」还是「读了个 1」。
  ⚠️ 教训：**偏移要逐个单独测** —— 早先在一个 x/y 同时出现的样本里误读成「步长 8」。

- **`mov.b32` 立即数形态（2026-12-13）** —— `make check` **32 → 34**；
  **`lower` 覆盖率 13 → 20**（+7 个 hacc 产物能编过）。
  `.b32` 是「无符号位模式」，与 `.u32` 语义等价：**ptxas 对两者产出同一串 SASS**
  （实测 `mov.u32 99` 与 `mov.b32 99` 都是同一编码）→ 共用 `emit_load` 的 `emit_mov_imm`
  路径，不另开分支。根因是 `is_load_or_mov` 只认 `mov.u32`（12 个产物卡在
  「不支持的语句：mov.b32」）。
  判据：`test_lower` 的 `kMovB32`（99 / -1 两个立即数）+ 真机 `u32_movb32_e2e`
  （`out[0] = 99`）+ 反向验证（去掉 `mov.b32` → 三条测试全红，报错指向
  `min_movb32.ptx 第 21 行：不支持的语句：mov.b32`，覆盖率掉回 13）。
  **寄存器搬运形态 `mov.b32 %r2, %f1`（跨寄存器类）仍明确报错**，不猜。

- **`lower` 覆盖率量法固化成脚本**（2026-12-13）—— `tests/scripts/lower_coverage.py`
  （ctest `lower_coverage`，`--baseline 20`）。此前 TODO 里那套数字（13/99、头号阻塞分布）
  是**手跑**的 shell 一行，没有脚本或测试盯着 —— 每做一个指令都要重敲一遍，且
  「覆盖率涨没涨 / 有没有回归」无从核对。现在：无 hacc 产物目录时返回 77（ctest SKIP），
  baseline 不符即退出码 1（**故意逼你同步 docs/TODO.md 的数字**）。

- **真 64 位加法 `add.s64` / `add.u64`（2026-12-13）** —— `make check` **31 → 32**；
  **`lower` 覆盖率 6 → 13**（上一轮为了消除静默错值把它改成报错，这轮真做了）。
  一条拆两条：低半 `IADD3 Rd, P6, Ra, Rb, RZ`（进位写进保留谓词）+ 高半
  `IADD3.X Rd+1, Ra+1, Rb+1, RZ, P6, !PT`。
  位域（ptxas 实测 + 改字节让 nvdisasm 判定，`spike/add64/`）：低半
  `w2 = 0x07f1e0ff | (pred << 17)`、`.X` 高半 `w2 = 0x007fe4ff | (pred << 23)`。
  **编号 7 在编码里是 PT（不写进位）** → 进位只能用 P0..P6 ⇒ `kCarryPred = 6`，
  用户谓词上限 8 → **6**（P0..P5）；谓词超限的诊断文案与「通用寄存器超 256」分开写。
  判据：golden `iadd3_carry.txt`（5 行，逐字节对 ptxas）+ `test_lower` 形态断言 +
  真机 `u32_add64_e2e`（`o = buf+4`、加 `-4` → 写 42 到 `buf[0]`；高半错就 700）。
  两条反向验证（低半不写进位 / 高半用错谓词 → 单测与真机双红 → 回滚绿）。
  `u32_e2e.py` 加可选 `o_offset`（分配 16 字节）。

- **`lower` 支持 `mul.wide.s32/u32`（`IMAD.WIDE`）+ 64 位目的偶数对齐（2026-12-13）** ——
  `make check` **30 → 31**；**`lower` 能编过的 hacc 产物 6 → 13**。
  ① 编码（`spike/mul-wide/`，ptxas 直接汇编 PTX 取真字节）：opcode `0x7a25` 走与 `IADD3`
  同一套 bit9（立即数）/bit11（寄存器源）规则，**signed/unsigned 只差 `w2` 的 bit 9**
  （`0x078e02ff` vs `0x078e00ff`）→ 不另立 opcode，signedness 走 `Insn::wide_unsigned`。
  ② **不做融合**：ptxas 会把 `mul.wide` + 后面的 `add.s64` 并成 `IMAD.WIDE …, acc`，
  ctxas 两条各发各的（第三源恒 `RZ`）。
  ③ **真机才暴露的坑**：64 位目的必须**偶数对齐** —— `%rd2` 分到奇数起始的 `R5:R6` 时
  驱动 `sync` 报 **700**；`find_free_run` 现在按宽度对齐（之前没踩到纯属运气）。
  golden `imad_wide.txt` 六行 + `test_lower` 的 `check_mul_wide_lowering`（含偶数对齐断言）
  + 真机 `u32_mulwide_e2e`（`out[0] = low32(n*5)`，n=7 → 35）；两条反向验证（bit9 写反 →
  golden 红；去掉对齐 → 单测 + 真机红）。
  ④ CCN 门限：`word2_of_reg` / `format_reg_insn` 因为多一个 case 顶到 11 → 把 IMAD 家族
  抽成 `imad_word2` / `format_imad`，并把 EXIT/NOP 的 case 提到 `word2_for` / `to_string` 统一接。
  ⑤ **新登记一个 P0 静默错值**（本轮查出来的）：64 位 `add` 只发一条 32 位 `IADD3`（没进位）
  —— 13 个「能 lower」的产物的 7 个含 `add.s64`，即它们**编得出来但地址是错的**。见 TODO。

- **`lower` 支持 `cvta.to.global` + `ld.global`（2026-12-13）** —— `make check` **29 → 30**；
  **`lower` 能编过的 hacc 产物 1 → 6**。
  ① `cvta.to.global.u64` 在 SASS 里**没有指令**（ptxas 实测折掉，`spike/cvta-fold/` 可重跑）——
  参数本来就是 global 地址。所以做成**别名**：一条 Insn 不发，记 `(dst, src)` 进 `CfgFacts::aliases`，
  分配前把源区间扩到覆盖目的、分配后把目的的物理号改成源的（不这么做 = 目的被当独立 vreg
  → 用途读到别的寄存器 → 静默垃圾值）。
  ② `ld.global.u32` / `ld.global.f32` → `LDG.E`（只认**无偏移**两档，hacc 实测形态 56 + 33 次）。
  只认 `cvta.to.global.u64`；`cvta.shared` / `cvta.to.local` 等明确报错不猜。
  判据：`test_lower` 的 `check_cvta_aliased`（地址寄存器在 LDG.E / STG.E 里都必须是装参数那个）
  + 真机 `u32_ldglob_e2e`（`out[0] = out[0] + 1` → **1**，容器先清零）。两条反向验证各一次。
  **新头号阻塞**：`mul.wide.s32/u32` 共 23 个（`IMAD.WIDE`），其次 `mov.u32`（`%ntid`/`%nctaid`）12、
  `mov.b32` 11、`寄存器不够用` 6。**覆盖率这套数字还没有脚本盯着**（已记 TODO）。

- **寄存器分配改按 CFG 活跃性 + 负偏移 BRA 符号扩展（2026-12-13）** —— `make check` **28 → 29**。
  ① **静默错值**：直线区间法看不见回边 —— 循环头读的上界寄存器在直线序里「最后一次出现」
  就在循环头，区间在循环体开头就结束，于是循环体里新起的 vreg 拿到同一个物理号
  → 回边之后比的是被覆盖的值。现在收集遍逐语句记 **def / use** + 分支 / 返回事实，
  逆向数据流求 live-in（`live_in[s] = uses[s] ∪ (⋃ live_in[后继] \ defs[s])`），
  把区间扩到真活跃处，再走同一个线性扫描。判据：新增 `tests/cases/min_loop.ptx`
  （真机 **45**，修之前 **0**，`u32_loop_e2e` + 新脚本 `tests/scripts/u32_e2e.py`）
  与 `test_lower` 的不变量「循环头读的上界寄存器不得在循环体里被写成目的」。
  **过了才发现的两个坑**：把「所有提及」都当 use 会把活跃集一路回溯到函数开头、
  所有区间变 `[0,n-1]`、寄存器复用全没了（`test_lower` 立刻红）→ 必须分清 def/use。
  ② **顺手修掉负偏移 BRA**：`w2` 少低 18 位的符号扩展（负偏移要 `0x3ffff`），
  从前只验过**前向**分支 —— 回边一上真机就 `sync 700`。ptxas 真字节见
  `spike/sass-pred/bra-neg-sample.txt`（`probe_bra_neg.sh` 可重跑），连带订正
  `docs/mb-gaps.md` 里「`0x0383ffff` 是死代码异类」的旧结论（它只是 `imm=-16`）。
  修完普查与改前逐项一致（99 个产物仍是 1 个能 lower，没多出「寄存器不够用」）。
  两条断言各做一次反向验证（注入→红→回滚→绿）。

- **M0 收尾：R4 操作数个数/位宽 + R6 地址空间（2026-12-13）** —— `make check` **22 → 28**。
  R4 的两张表来自 `spike/operand-arity/`（99 个 hacc 产物普查 `arity.txt` + ptxas 位宽 oracle
  `ptxas-width-probe.txt`），**两条预设被实测订正**：① 计划里写的「`bar.red` 三操作数」不成立
  （hacc 既产 3 个也产 2 个，`ia.ptx`）→ 表收「允许集合」：`atom` {3,4}、`bar` {1,2,3}、
  `cp` {0,1,3}、`wmma` {2,4}、`call` {2,3}，其余 35 个单值；② 位宽不能一律等宽
  （hacc 真产 `ld.local.u32 %rd11`）→ **访存只拦「窄了」、算术才要求等宽**
  （ptxas 实测 `ld.global.u32 %rd1` 接受、`ld.global.u64 %r1` 报 `Arguments mismatch`）；
  第一版等宽实现误杀 6 个产物。R6 做两条可证明的：`cp.async.*` 的空间链必须是
  `.shared.global`；`ld/st` 明确写了空间、地址又是段符号（`[__shared_A_$_0]`）时两者必须一致。
  新增 `src/check/operand.cpp` / `src/check/addr_space.cpp`、`ptx/statement` 的
  `instruction_operands`（**顶层逗号**才分隔操作数 —— `{%r1, %r2, %r3, %r4}` 是 1 个操作数）、
  2 个单测 + 4 条 CLI 负例（全部由真实产物改一处）。正例判据：99 个产物 R4/R6 诊断 **0** 条；
  四条断言各做一次反向验证（注入 → 红 → 回滚 → 绿）。
  **踩到的坑**：段声明里是 `.shared`（带点）、指令名里是 `shared`（不带点）—— 只比裸词时
  「声明扫得到、指令名扫不到」，规则是死的而单测与普查全绿。
  同轮清掉 3 处文档漂移：`AGENTS.md` 开头仍写「本仓尚无正式代码，也尚未 git init」、
  `plan.md` 头部仍写「M0 只做完 R1/R2、M1 未开工」、TODO 里那条「ARCHITECTURE.md 的
  Open Decisions 三条已过期」（实际早已划线定案）。

- **M1 接线完成（2026-12-12，改的是 hacc 仓）**：`hacc/tests/CMakeLists.txt` 新增
  `hacc_add_ctxas_test()`，与 `hacc_add_ptxas_test()` 并列 —— 4 条 PTX 兜底
  （`atomic_incdec` / `atomic64` / `cp_async` / `wmma`）各配一份 ctxas 语义校验，
  外加一条负向 `golden_device_ptx_ctxas_negative`。**hacc `make check` 360 → 365。**
  这是本项目「不装 CUDA toolkit 也能拦 PTX 语义缺陷」（plan §3 G1）第一次真正生效：
  此前 ptxas 不在时那 4 条只是 SKIP。
  **三态都验过**：找到 ctxas → 真跑（`OK（426 个 token）`）；清掉
  `-DHACC_CTXAS_EXECUTABLE:STRING=` → 5 条记 **SKIP 而非 FAIL**；把注入改成不改文件 →
  负向测试立刻红（「这道关口是空转的」），恢复后绿。
  本仓侧改动只有 `docs/TODO.md`；接线代码在 `hacc` 仓（同一轮提交）。

- **R5 架构门槛（2026-12-12）**：指令要求的最低 `.target` 高于文件声明的 `.target` 时报错。
  13 条门槛全部用 **ptxas 当 oracle 实测**（`spike/feature-gates/`）：`shf.{l,r}.wrap` 32、
  `atom.global.{max,min}.{u64,s64}` 32、`atom.global.add.f64` 60、`cp.async` 80、
  `activemask`/`vote.sync`/`shfl.sync` 30、`ld.global.nc` 32、`wmma` 70。
  **关键手法**：门槛判定看文件里的 `.target` 而不是 `-arch` ——
  `.target sm_75` + `cp.async` 即使 `-arch=sm_80` 也报「requires .target sm_80」，
  所以固定 `-arch=sm_89` 就能测出 sm_20 起的老架构门槛（CUDA 13.4 的 `-arch` 只支持 ≥75）。
  **两条订正**：① 这是 ptxas 汇编门槛，不是硬件语义门槛 —— `bar.red.*` 与
  `atom.global.inc.u32` 在 ptxas 层**没有**门槛（sm_20 就接受），plan 早期
  「`bar.red` ≥ sm_80」的说法在汇编层不成立；② 同族指令共用一档（已交叉实测），
  所以规则按前缀收，不逐条枚举。
  负例 `tests/cases/gate_too_low.ptx`（真实 `e2e_cp_async.ptx` 把 `.target` 降到 sm_75，5 条）；
  普查 hacc 98 个产物零误报；反向验证：门槛 80→75 → 单测与 CLI 双红，恢复后 22/22。
- **抽出 `ptx/statement`**：把「token 流里哪个位置是指令名」的状态机从 R3 内部提出来，
  R3 与 R5 共用。判据含「向量操作数里的花括号不是块边界」等五条实测修正。

- **R3 未知指令名（2026-12-12）**：语句位置的基础助记符必须在「hacc 产物指令表」里。
  表来自 `spike/instruction-set/`（`collect_mnemonics.py` 扫 98 个真实产物 → 40 个基础助记符，
  快照 `mnemonics.txt`）。**判据：对 hacc 全部 98 个产物普查，「未知指令」诊断 0 条。**
  三个实测把它从「看起来能用」打成「真的能用」：
  ① hacc 的 assert 路径是 `trap; exit;` —— **一行两条指令**，按行统计会漏掉 `exit`；
  ② `call.uni (retval0),` 折行后的 `forward_use,` / `param0` 不是指令；
  ③ 向量操作数 `{%f1, %f2}` 里的 `{` 不是块边界 —— 第一版当成边界，
  **98 个产物里 17 个误报**（每个寄存器都被报成「未知指令 %r1」）。
  负例 `tests/cases/unknown_mnemonic.ptx`（`shl.b32` → `shll.b32`）；
  反向验证：删掉 `exit` → `trap; exit;` 用例红（`got 1, want 0`），恢复后 20/20。

- **许可证：Apache-2.0**（2026-12-09）。不含 LLVM exception —— 本仓不链、不派生 LLVM 代码，
  那条例外在这里没有适用场景（与 `hacc` 的 `Apache-2.0 WITH LLVM-exception` 的差异已写进 README）。
- **工程骨架（2026-12-09）**：CMake + CTest、`.clang-format` / `.clang-tidy`、lizard CCN 门禁、
  pre-commit、Markdown 行宽检查；所有入口收敛到 `make check`。
- **`ctxas check <file.ptx>` 的最小可用实现**：token 流（跨行安全，PTX 的函数名与 `call` 目标都可能换行）
  + 两条规则：
  - **R1**：`.extern .func` 声明了、被 `call` 调用、但没有定义 → 报错（hacc 历史上最贵的一类假绿）；
  - **R2**：`.target` 与 `--arch=` 不一致、或缺少 `.target` → 报错。
- **测试 9 条**：4 个单元（tokenizer / 两条规则 / 版本注入）+ 5 个 CLI 集成。
  正例用 **hacc 真实产物快照**（`tests/cases/hacc_device_call.ptx`），负例为人工注入并在文件头注明期望。

- **S2 第一轮（SASS 编码差分）**（2026-12-09）：探针 `spike/sass-s2/`。用「只改内联 PTX 的一条指令」
  的办法定位字段：opcode = word0 bit 0..15、目标寄存器 = bit 16..23、立即数 = word1、
  常量偏移 `<<6` + bit9 标记、LOP3 的 LUT = bit 72..79、IADD3 取反 = bit 63。
  两个关键发现：**位运算三条 PTX 共用一条 LOP3 编码（只差 LUT）**、**sub 复用 add 的编码（差取反位）**
  —— 枚举量远低于预估。**调度位（word3）未定，是 M-a 的下一步硬门槛。**

- **word3（调度控制字）验证**（2026-12-09）：探针 `spike/word3/`。只改 `.text` 里指定分组的
  4 字节 word3，其余字节不动，三个 kernel（含 104 条真分支）× 六分组 × 两填充值实测：
  **填 `0x000fc000` 全部跑对；填 `0` 会 hang（单条 `EXIT` 改 0 就挂）**。
  → **M-a 不必先实现调度计算**，最大未知量从「要写全序调度器」降为「每类指令填一个常量」。
  附带证据：填固定值后依赖链仍正确，支持 Volta+ 硬件互锁之说。

- **M-a 第一批：SASS 编码器**（2026-12-09）：新增 `src/sass/`（`Insn` 描述 + `encode()`），
  覆盖 7 个编码形态：`IMAD.MOV`(imm/const) / `MOV`(const) / `IADD3` / `LOP3`(LUT 0xc0/0xfc/0x3c) /
  `SHF` / `EXIT`。opcode 与字段位置全部来自实测，不抄社区表。
- **golden 表**（`tests/golden/sass/`，11 条）：由 `spike/sass-golden/gen_golden.py` 从 ptxas
  真实输出冻结，**单测不调 nvcc**（守住「不依赖 CUDA toolkit」的边界）。
- **`test_sass_encode`**：双档断言 —— 前 12 字节逐字节等于 ptxas（形态）+ `to_string()` 复现
  golden 文本（语义）+ word3 等于 `kControlWord`。反向验证做过：改 LOP3 opcode 只让 3 行红且
  指向第 1 字节；改常量移位 6→7 让所有常量行红。

- **M-a 第二批：访存编码**（2026-12-09）：`STG.E`/`LDG.E`（u32；STG 另有 u8）。
  探针 `spike/sass-mem/` 定位字段，**关键发现：`STG` 的数据寄存器在 word1 bit 0..7，
  而 `LDG` 的在 word0 bit 16..23** —— 照语法顺序套会编错且很像对的。另：内存偏移
  存原值（**不 <<6**，与常量 bank 偏移相反）。golden 新增 6 条（共 17 条）。
  反向验证：把 STG 数据寄存器错放 word0 byte2 → 红（`867905…` vs `867900…`）；
  u32/u8 宽度互换 → 红（`0419…` vs `0411…`）。

- **M-a 第三批：`emit-text` + e2e**（2026-12-09）：新增 `src/sass/parse.*`（SASS 文本 → `Insn`，
  测试与工具共用同一实现）、CLI 子命令 `ctxas emit-text <spec> -o <out>`、`Op::Uldc64` / `Op::Nop`
  （golden 共 18 条）。
- **e2e 通过**（`spike/e2e-simple/`）：ctxas 自产的 256 字节 `.text` 塞进真实 cubin 容器，
  驱动 load+launch+sync 成功、`out[0] == 42`。
  过程中发现一条**只给 700 不报错**的硬约束：`[R2.64]` 是 R2:R3 拼的 64 位地址，
  高 32 位要显式 `MOV R3`（只装低半 → 野地址）。golden 与字节比对都发现不了，只能靠 e2e。
  （`ULDC.64 UR4` 原先也被当成必需，**单变量隔离后证伪**：去掉仍跑出 42；保留但不算结论。）
- 反向验证：`STG` 偏移改 `+0x4` → 数值错（实得 0）；`kControlWord = 0` → 挂住（rc=124）；回滚复绿。

- **寄存器源（reg-reg）编码**（2026-12-09）：`src/sass/` 支持第二源为寄存器。
  规则：opcode 的 **bit 11 置位 = word1 是常量/立即数**，清掉即寄存器号（`0x7a19` vs `0x7219`）。
  探针 `spike/sass-regop/`。
- **新增 round-trip 验证**（`spike/sass-regop/verify.py`）：把 ctxas 编出的字节塞进容器、
  交 `nvdisasm` 解码、比对预期文本。用于**拿不到 ptxas 样本**的形态 —— 例如 reg-reg `IADD3`，
  编译器对 `a+b` 一律用 `IMAD.IADD`，没有可比字节。`SHF.L`/`IADD3`/`LOP3` 三条已验证通过。
- `ctxas emit-text` 加 `-v`：逐条打印解析结果与 w0/w1，核对 spec 用。

- **算术语义**（2026-12-09）：`lower` 支持 `add`/`sub`/`and`/`or`/`xor`/`shl`（u32），
  第二源可以是寄存器或立即数。e2e 通过：`out[0] = (x + y) ^ 7`，host 传 20/22 → 45；
  换 100/200 → 299（期望值我一开始算错成 172，实际 300 XOR 7 = 299）。
- **修 `encode` 一处缺陷**：立即数形态与常量 bank 形态原先共用 opcode，实测差 **bit 9**
  （`IADD3 Rd, Ra, 0x55, RZ` = 0x7810 vs 常量 0x7a10）。现在立即数会清 bit 9。
- **e2e 容器签名必须与 PTX 参数列表一致**（两个方向都踩过）：
  容器参数区太小 → 读 `c[0x0][0x168]` 拿到 0，**不报错只是数值错**；
  容器参数区太大 → `cuLaunchKernel` 直接 `CUresult=1`。现已按 PTX 的 `.param` 个数生成容器。

- **寄存器分配改成统一池**（2026-12-09）：原先「64 位从 R2 起、32 位从 R6 起」是两套独立映射，
  `%rd<4>` 一多就占到 R6:R7 而 `%r` 也从 R6 起 —— **撞车且不报错**。现在按声明顺序从同一个池
  分配（64 位占两个连续号），并加了「不相交」的单测。
- **发现借容器的第三种限制**：`.nv.info` 里的 `REG:n` 必须 ≥ 我们实际用的寄存器数，否则驱动报
  `CUresult=715`（非法指令）—— 而编码与反汇编都完全正确。加上此前的「参数区太小→数值错」与
  「参数区太大→CUresult=1」，三种都是借容器的固有限制，M-c 自产容器时要自己写对。

- **寄存器分配：生命期复用（线性扫描）**（2026-12-09）：两遍解析 —— 先收集每个虚拟寄存器的
  `[首次出现, 最后使用]` 区间，按 start 排序做线性扫描，死掉的立即回收。直线代码下这是精确的。
  效果：`min_multi`（5 个中间值）从 R14 压到 **R6**，因此也能进 e2e 了（62 / 328 均通过）。
- 更正上一轮的一个说法：容器 `REG:n` 的**实际阈值不等于 n** —— `REG:4` 时用 R9 能跑过、
  用 R14 才报 715。阈值未测出，别当精确上限用。

- **`ISETP`/谓词字段定位（第一轮）**（2026-12-09）：探针 `spike/sass-pred/`，**未写编码器**。
  已定位：opcode `0x720c`（reg）/`0x780c`（imm）、**谓词编号在 w2 的 bit 17..19**、
  比较码在 w2 的 byte1 bit 4..6（GE `0x60`/GT `0x40`/NE `0x50`）、源类型位与算术类同规则。
  三个坑：① ptxas 会**取反**比较（`setp.lt` → `ISETP.GE` 并交换 selp 取值），所以
  「源码关系→比较码」不是固定映射；② `.reg .pred q` 仍被分到 P0，要两个谓词都活着才看得到差异；
  ③ 两个 selp 写同一输出时后者覆盖前者。
  **控制流建议单独立项**：它要同时动编码 / 寄存器分配（区间法→CFG liveness）/ 容器属性三层。

- **`.nv.info` 格式探查（M-c 前置）**（2026-12-09）：探针 `spike/nv-info/`。
  **`EIATTR_MAXREG_COUNT` 已定位**：attr `0x1b`，`.nv.info.k` 偏移 50 处的 4 字节小端。
  办法是「用 ptxas 当 oracle」—— `nvcc -maxrregcount=16` 只让这一个字节变化（`ff` → `18`=24，
  与 ptxas 的 "adjusting 16 to lower bound of 24" 对得上）。
- **作废一条旧结论**：容器里 MAXREG 本来就是 `0xff`（255，已是上限），所以之前 min_multi 用 R14
  报的 `CUresult=715` **不是 REG 计数导致的** —— 上一轮那个归因是没验证的推测。715 的真因仍未知。
- **`.nv.info` 条目格式**：2026-12-09 时「仍未解开」，**2026-12-10 已解开**（见下）。
  当前事实：全局 `.nv.info` 恒 36 字节（3×12），`.nv.info.k` 每多一个参数 +16 字节（KPARAM）。

- **M-c 容器自产闭环（2026-12-10）**：把 cubin 的每一段都换成自己算的。
  - `writer` 补上 **program header 表**（3 个：`PT_PHDR` + 两个 `PT_LOAD`）与 `sh_entsize`
    （`.symtab` 24 / `.rel.*` 16）；写 0 会让 driver 无法遍历符号表。这是「结构全对却 load 崩」的缺口。
  - `.nv.rel.action`：16 字节里**只有首字节 `0x73`** 有意义（清零照跑、改成 `0x74` 报 200）；
    sm_90 起没有这个段。
  - `.nv.constant0.<k>`：**就是 `0x160 + 参数总大小` 个全零字节**，参数由 driver 在 launch 时填。
  - `.nv.info` 条目切分：4 字节头按 `fmt` 分两种（`0x04` 带 size 数据、`0x03` 值内联）；
    `EIATTR_KPARAM_INFO`（`0x17`）的 12 字节切法逐条对上 → `build_nv_info()` 与 ptxas
    **逐字节相同**（单测 `test_empty_kernel_matches_real_bytes`）；`0x1c`（帧大小）实测
    driver 不校验，统一写 16。
  - `.symtab` / `.strtab` 自产（`--self-symtab`）；两个 `.note.nv.*` 自产（`--sm=N`），
    `--sm=89` 时与 ptxas 逐字节相同；`.note.nv.tkinfo` 的工具名署 `ctxas`（见 `fix` 段）。
  - `rebuild-cubin` 的三种组合固化成 ctest（`rebuild_smoke`），全部走真机 load+launch+sync。

- **控制流（2026-12-10）**：`BRA` 编码（谓词拼在 opcode 高 4 位、word1 = 目标−自身−16）、
  `ISETP` 八种比较码全部实测、`lower` 翻译 `setp` / `@%p bra`、`emit-text` 侧两遍标签回填。
  带 `if` 的 kernel 已上机跑对（`spike/e2e-if/`），含反向验证。

- **S2R（2026-12-10）**：`%tid.x/.y/.z` / `%ctaid.x/.y/.z` → `S2R`，多线程 kernel 能编译并上机跑对。

- **公开 API 与重构（2026-12-10）**：抽出 `include/ctxas/` 作为对外边界；cli 的段转换与
  过滤策略下沉到 `cubin::`（cli 762 → 705 行）；`word2/word3` 的共用常量提到 `instruction.hpp`；
  CPack 打 `.deb`（非 Debian 平台回退 `.tgz`）；新增「加一条 SASS 指令」的检查单文档。

- **f32（2026-12-11）**：`FADD` / `FMUL` 三种源形态（reg / imm / const）+ `ld.param.f32`；
  `.f32` 与 `.u32` 的 `.nv.info` **逐字节相同**（所以 `build_nv_info` 不用改）。
  真机 e2e 通过（`f32_e2e_add` / `f32_e2e_mul`，脚本参数化）。

- **`tkinfo` 署名（2026-12-11）**：`.note.nv.tkinfo` 里的工具名由 `ptxas\0` **同长替换**为
  `ctxas\0`（AGENTS 硬约束 3「如实署名」）；`rebuild_smoke` 的判据改成「把 `ctxas` 换回
  `ptxas` 后逐字节相同」—— 既锁署名，也锁其余字节没漂。版本串仍是模板（未解，登记在 TODO）。

### Notes

- **反向验证**（AGENTS 纪律 ②）：R1 拿掉「跳过紧邻 `.func`」→ 单元与 CLI 双红；
  R2 把架构比较改成恒假 → 同样双红；恢复后全绿。
- 实现过程中 **R1 有真 bug**：第一版把 `.extern .func` 里的 `.func` 在下一轮当成定义，
  于是「只有声明没有定义」的负例被自己的声明洗白 —— 由负例抓出，已修并写进注释。
- **死代码样本不能代表正常编码**：拿「跳到自己」的 `BRA`（`w2=0x0383ffff`）定常量，
  两条真条件分支都是 `0x03800000` —— 已回退。真样本要用循环回边才逼得出来。
- **断言要挑「默认值 ≠ 正确值」的输入**：只用 `%p1`（编号 0）时，「谓词没回传」与
  「正确回传 P0」编出的字节完全一样，反向验证红不了；换成 `%p2` 才有效。
- **注入要让编译通过**：注释掉函数调用会触发 `-Werror=unused-function` 直接编译失败，
  测的其实是旧二进制。2026-12-11 的署名改动又踩一次，最终改成「把替换目标改回原值」。
- **「能跑」不等于「对了」**：`tkinfo` 署名缺失时 4 组 load+launch **照常通过** ——
  driver 从不校验那个工具名串，只能靠形态断言锁。
- **文档漂移一次清了 47 个提交**：2026-12-09 之后的 M-c 全链条、控制流、S2R、f32 全都没进本文件，
  `.nv.info`「仍未解开」的说法也早已过期。今后进度只记 `docs/TODO.md` + 本文件，别抄第三份。

### Fixed

- `.symtab` 的 `sh_info` 重建符号表后没同步（`k` 在下标 11 而段头写 8；driver 不在意但逻辑错）。
- `BRA` 的 `word2`/`word3` 曾照抄 `EXIT`，后用真条件分支重造 golden 并回退错值。
- `rebuild-cubin` 的错误信息丢失（失败时只看到退出码）。
- `encode` 的立即数形态与常量 bank 形态曾共用 opcode（实测差 bit 9）。

### Removed
