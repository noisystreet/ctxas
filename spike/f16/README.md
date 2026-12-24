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
