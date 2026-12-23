# 低成本批次（2026-12）：shared 宽度档 / ld.global.nc / generic ld / mov.f32 / membar / trap / sqrt

`lower` 覆盖率 52 → **56 / 86**（65%）。七个缺口同批做掉，另有两条**明确不做**（下面写原因）。

跑法：`sh probe.sh`（ptxas + nvdisasm 当 oracle）→ 快照 [`lowcost-sass.txt`](lowcost-sass.txt)。
语料是 hacc 的**真实产物**（不是手写样例）。

## 字段结论（sm_80 实测 / 逐字节）

| 形态 | 结论 |
| --- | --- |
| `ld.global.nc.u32/f32` | `LDG.E.CONSTANT Rd, [Ra.64]`：**与 LDG.E 同 opcode（0x7981）**，只差 w2 的 bit15（0x8000）：0x0c1e1900 → **0x0c1e9900** |
| `ld.u32/f32/s32`（generic，无状态空间） | `LD.E Rd, [Ra.64]`：opcode **0x7980**（LDG.E 是 0x7981）、w2 = **0x0c101900**（LDG.E 的 byte2 是 0x1e）。`ld.s32` 的**目的 64 位** → 高半符号扩展（`SHF.R.S32.HI Rd+1, RZ, 0x1f, Rd`，与 `cvt.s64.s32` 同一条） |
| `st.shared.b16/u16` | `STS.U16`：**宽度码在 w2 的低 16 位**：u16 = 0x400、u32 = 0x800、.64 = 0xa00（与 local 同一套）。ctxas 的 w2 再多 0x4000（spike/sass-shared/ 的 0x4800 = 0x4000\|0x800）→ u16 = **0x4400**、u64 = **0x4a00** |
| `ld.shared.v2/v4.f32` | ptxas 发 `LDS.64` / `LDS.128`（w2 = 0xa00 / 0xc00）—— 那要求目的寄存器**连续且对齐**（.128 要 4 个一组），而 ctxas 的分配器只保证 64 位成对 → **展开成 N 条 `LDS`**（偏移 +0/+4/…），与 `ld.param.v4.f32` 展开成 4 条 MOV 同一路子 |
| `mov.f32 %f, 0f00000000` | `-O0` 下 ptxas 发 `MOV Rd, 0x0`（0x7802）与 `MOV Rd, Rs`（0x7202）；ctxas 走已有的 `IMAD.MOV.U32 Rd, RZ, RZ, imm|Rs` 那条路 —— 位模式原值，不做数值转换 |
| `membar.cta/gl/sys` | `MEMBAR.SC.CTA/GPU/SYS`：opcode **0x7992**，w2 = 0 / **0x2000** / **0x3000**（scope 位）。**没做**（见下） |
| `trap;` | `BPT.TRAP 0x1`：w0 = 0x0400795c、w2 = 0x00300000。**没做**（见下） |
| `sqrt.rn.f32` | **不是一条指令**：ptxas 发 `MUFU.RSQ` + 修正 + `CALL ….REL.NOINC __cuda_sm20_sqrt_rn_f32_slowpath`（慢路径库函数）。**不做** |

## 没做的两条，以及为什么

- **`sqrt.rn.f32`（+2 产物）**：ptxas 走**慢路径库函数**（见上表）。用 `MUFU.SQRT` 近似会
  「编得出来但数值错」—— 违反 AGENTS 硬约束 2（不猜）。要做就得连那条修正序列一起实现。
  登记的 +2 里还是 **hacc 的负向诊断产物** `undefined_device_fn*.ptx`（不是真 kernel）。
- **`membar.*`（+1）与 `trap`（+1）**：编码已摸清（见上表），但 e2e 不好写 —— `trap` 一跑就
  非法指令（要新开「期待失败」的 harness 模式）、`membar` 的正确性在单线程 kernel 上不可观测。
  本轮只做有「数值 e2e 判据」的；两条留在 TODO。

## 真机 e2e（数值档）

- `u32_shared_f32_e2e`（`tests/cases/min_shared_f32.ptx`）：`st.shared.f32` / `ld.shared.f32` 往返 → 42
- `u32_shared64_e2e`（`min_shared64.ptx`）：`STS.64` / `LDS.64`（宽度码 0xa00）→ 42
- `u32_generic_ld_e2e`（`min_generic_ld.ptx`）：`LD.E` + `LDG.E.CONSTANT` + `mov.f32` 立即数 → 42

## ⚠️ 顺带抓到的两个坑（都有真机判据）

1. **`setp.eq.s64` 的 EQ 快路是真机错的**：它只发两条 ISETP（`hi 相等` → 低半带合并谓词），
   两条**相邻**时第二条读第一条刚写的 P6 得到「假」→ 比较恒 false（`min_shared64.ptx` 结果 0）。
   中间垫一条 `NOP` 就对。根因未查（我们的控制字恒填 `kControlWord`，不做调度、没有 wait 位）。
   其它关系走 3 条 ISETP 的形态，实测没这个问题 → **只修了 EQ 这一档**。
2. `parse_addr_tok(tok, tok, off)` 把**同一个 string 同时当入参与出参**：
   它先 `reg_tok = tok.substr(0, plus)` 再 `tok.substr(plus+1)` —— 同一对象就变成
   「对 5 字符串 substr(6)」→ `std::out_of_range`（`lower_gaps.py` sweep 到
   `ld.shared.v4.f32 … [%rd58+-8]` 时崩）。已改成各用一个对象。

## 未验项

- `st.shared.u16/b16` 的宽度码来自 ptxas oracle（0x400），**真机没验**（没有 `ld.shared.u16` 可配对读回）。
- `ld.global.nc.v4.*`（hacc 的 `e2e_ldg.ptx` 里有）**没做**（要 v4 展开）。
- `%rs<N>`（16 位寄存器）未登记 → `st.shared.u16 [%rd], %rs1` 仍会在 `reg_of` 报错（级联缺口）。
