# `%rs<N>` 16 位寄存器与 f16 转换（2026-12-25 实测）

`e2e_half_convert` / `e2e_gemm_f16` / `e2e_sgemm_reg` 卡在「16 位寄存器 + f16」。用 ptxas 当 oracle
（`probe.ptx` … `probe6.ptx`，`-arch=sm_89`）：

| PTX | SASS |
| --- | --- |
| `cvt.rn.f16.f32 %rs1, %f1` | `F2FP.F16.F32.PACK_AB Rd, RZ, Ra`（0x723e）|
| `cvt.f32.f16 %f2, %rs1` | `HADD2.F32 Rd, -RZ, Ra.H0_H0`（0x7230）|
| `cvt.u16.u32` / `cvt.u32.u16` | `LOP3.LUT Rd, Ra, 0xffff, RZ, 0xc0`（按位与）|
| `cvt.u32.u64` | 取低字（`IMAD.MOV.U32`）|
| `selp.u16` | `SEL`（同 u32 —— 16 位的值在低半）|
| `st.local.b16` / `ld.local.b16` | `STL.U16` / `LDL.U16`（w2 宽度码 0x400）|
| `st.shared.b16` | `STS.U16`（本来就有：`shared_width_of` 早支持 `.b16`）|

## 字段

- **`F2FP` 0x723e**：`w0 = opcode | dst<<16 | 0xff<<24`（Ra 槽恒 RZ）、`w1` = 源、`w2` = Rc（低字节，恒 RZ=0xff）。
  ptxas 对 `cvt.rn.f16.f32` 还有一条 `F2F.F16.F32`（0x7304）的走法（同为 dst=byte2、源在 w1、
  `w2 = 0x00200800`）—— 语义相同，ctxas 只发 F2FP。
- **`HADD2.F32` 0x7230**：`w0 = opcode | dst<<16 | 0xff<<24`（Ra = **-RZ**）、`w1 = 0x20000000 | 源`（`.H0_H0`）、
  `w2 = 0x00004100`。
- `cvt.f32.f16` 读的是源寄存器的 **H0（低半）** —— 这就是「16 位值放 32 位槽低半」约定的来由。

## 16 位寄存器怎么放

SASS 没有 16 位寄存器：`%rs<N>` 值放 32 位槽的**低半**，分配按 1 槽走（`bits_of_type` 返回 16 →
`width = (bits == 64) ? 2 : 1` 仍是 1）。所以第一步只是让 `bits_of_type` 认 `.b16/.u16/.s16/.f16`
（之前返回 0 → 声明被忽略 → 「未声明的虚拟寄存器」）。

## 真机对比（`cmp_half.py`）

`e2e_half_convert.ptx`（f32 → f16 → f32）走 ctxas 与 ptxas，32 个 lane 的输出**逐字一致**。
（stub 得带 `.local`；`--regcount=64`。）

## 剩下的

`shl.b64`（`e2e_wmma_half`）与 `ld.local.s8`（`e2e_compound`）还没做。

## 2026-12-25 下半：`shl.b64` + 两个真 bug（`cvta.shared`、`ld.local.s32`）

覆盖率 **68 → 69 / 86**（`e2e_wmma_half` 能 lower 了）。三件事：

### ① `shl.b64 d, a, imm`（`probe7.ptx`）

| 位移量 | SASS |
| --- | --- |
| `1..31` | `SHF.L.U32 Rd, a_lo, N, RZ` + **`SHF.L.U64.HI Rd+1, a_lo, N, a_hi`** |
| `0` | 两个 `IMAD.MOV.U32`（搬字）|
| `32` | `(lo, hi) = (0, a_lo)`；`33..63` → `hi = SHF.L.U32 a_lo, N-32` |

`SHF.L.U64.HI` 与 `SHF.L.U32` **同 opcode 0x7819**，只差 w2：
`0x00010200 | Rc`（`SHF.L.U64.HI R7, R4, 0x2, R5` → 0x00010205）vs `0x000006ff`（Rc=RZ）。

### ② `cvta.shared.u64` **不是别名**（真 bug，真机 700 抓到）

`cvta.shared.u64 d, s` = **shared 偏移 → generic 地址**：`d = c[0x0][0x18] + s`
（ptxas 用 `ULDC.64 UR4, c[0x0][0x18]` + `LEA`）。我们发
`MOV Rd, c[0x0][0x18]` + `MOV Rd+1, c[0x0][0x1c]` + `IADD3`/`IADD3.X`。

以前当成 d = s（和 `cvta.to.global`/`cvta.local` 一类）—— 只有后面接 `ld.shared`/`st.shared`
才碰巧对（那是**类型不符**的 PTX）；`wmma.load.*` 这类 **generic** 访存就会拿 0xc 当地址 →
compute-sanitizer:「Invalid __global__ read at 0xc」。`e2e_wmma_half` / `e2e_gemm_f16` /
`e2e_wmma_align_ok` 都有这个形态。

`tests/cases/min_cvta_shared.ptx` 同步重写（旧用例的 PTX 本身类型不符）——
现在断言「generic 地址 != shared 偏移」（窗口基址非 0）→ 42。

### ③ `ld.local.s32 %rdN, [..]` 要补高半

LLVM 会把 `int` 落进 64 位寄存器（`ld.local.s32 %rd13`）。我们只发 `LDL`，高半是垃圾 →
`setp.gt.s64` 乱跳 → 越界写。补一条 `SHF.R.S32.HI Rd+1, RZ, 0x1f, Rd`（同 `ld.s32` generic）。

### ✅ `e2e_wmma_half` 真机对照**一致**（4 个 stage 全跑完）

`cmp_wmma_half.py`：同一份 `e2e_wmma_half.ptx` 走 ctxas 与 ptxas，输出 256 字逐字一致
（out[0..3] = `-1.0, 9.0, -1.0, 4.0`，239 个非零）。

**根因是 `parse_by_table` 里漏了 `{"SHF.L.U64", parse_shfl_u64}`**：管线是
`lower → SASS 文本 → emit-text（parse → encode）→ .text 字节`，文本里的 `SHF.L.U64.HI`
被当普通 `SHF.L` 解析回去（w2 从 `0x00010206` 变 `0x000006ff`，Rc 槽丢成 RZ）→
高半算错 → 循环下标越界 → `STG.E` 地址越界。**是 golden 的字节档断言抓到的**
（文本档 `has_text` 看不到 —— lower 直接填 `Insn.shf_u64`，不走 parse）。

**harness 注意**（不是 compiler 的 bug）：`rebuild-cubin` 会丢 `.nv.shared.*`（SHT_NOBITS）→
驱动看到 static shared = 0 → generic 访 shared 就 out of bounds（700）。`cmp_wmma_half.py` 因此
改成**原地换 `.text` 字节** + 补 `sh_info` 高字节 regcount（stub 只用 10 个寄存器，不改就
跑 R96 → 715）+ 补 `.nv.info` 的 EIATTR_REGCOUNT(0x2F)。
