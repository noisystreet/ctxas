# `shr.u64`：低半是 **funnel 型** `SHF.R.U64`，高半是 `SHF.R.U32.HI`

**已实现**（2026-12-21）：`emit_shr_64`（`spike/` 里的表格与字节如下）。
同轮还把 `neg.s64`（= 0 − a，与 `sub.s64` 同形）做了。

## 跑法

```bash
sh probe.sh ../../../hacc/build/tests/e2e_ptr_diff.ptx   # → shr64.sass.txt
```

## ptxas (sm_80) 的形态

```
SHF.R.U64    R13, R13, 0x2, R0        ; 低半：byte3 = Ra（低字）、w2 低字节 = Rc（**高字**）
SHF.R.U32.HI R?, RZ,   0x2, Rhi      ; 高半：`.HI` 档 byte3 恒 RZ
USHF.R.U64   UR6, UR8, 0x3, UR9      ; （uniform 数据通路同形）
```

- 低半 `SHF.R.U64 Rd, Ra_lo, imm, Ra_hi` —— **funnel**：两个源字都进（`a` 在 byte3、
  `Rc` 在 w2 低字节）。
  w2 = **0x1200 | rc**（0x1000 右移、0x200 无符号；**没有** `.HI` 的 0x10000 也**没有** 0x400 底）。
- 高半 `SHF.R.U32.HI Rd+1, RZ, imm, Ra_hi` —— 就是原来 `shr.u32` 那条（byte3 恒 RZ）。
- ⚠️ **SHF 的位移量只有 5 位**（& 31）→ **`imm == 32` 不能喂 SHF**（会当 0）。
  位移 32 = 搬字：低半 `IMAD.MOV.U32 Rd, RZ, RZ, Ra_hi`、高半 `… Rd+1, RZ, RZ, RZ`。
  位移 0 = 低/高各自搬字。> 32 一律报错（语料里没有）。
- 语料里的位移量只有 **1 / 2 / 32**。

## 判据

- golden `tests/golden/sass/shr64.txt`（`SHF.R.U64 R13, R13, 0x2, R0`）。
- 单测 `check_shr64`（位移 2 → `SHF.R.U64` + `.HI`；**不能**出现 `0x20` 的 SHF；位移 32 → 搬字）。
- 真机 `u32_shr64_e2e`：n = 0x40000001 → x = n·16 = 0x4_00000010 → `>>2` = 0x1_00000004，
  `>>32` = 1，和 → 低字 5 = out[0]。
  低半缺了高字（funnel 的 Rc 没进）会是 0x1000000，不是 5。
- 反向验证见下（`w0_shfr` 把 byte3 写死 RZ 时 golden 立刻红：got `19780dff…` vs want `19780d0d…`）。

## `neg.s64`

`0 - a` = 与 `sub.s64` 同形（第一源 RZ）：`IADD3 Rd, P6, RZ, -Ra_lo, RZ` +
`IADD3.X Rd+1, RZ, ~Ra_hi, RZ, P6, !PT`。真机 `u32_neg64_e2e`（n = 5 → 0xFFFFFFFB）。

## ⚠️ 同轮发现的另一个问题（**没修**）

`setp.{lt,le,gt,ge}.s32` **一直按无符号（`.U32`）编**：`format_isetp` 与 `w2` 都写死了 U32 形式
（w2 少 bit9）。语料里 47 个能 lower 的产物中 **10 个**含这种比较（`e2e_sgemm`、
`e2e_loop_control`、`e2e_ternary`、`byte_perm_funnel` …）→ **静默错值**（负数比较会反）。
ptxas 对 `setp.lt.s32` 发的是 `ISETP.GE.AND`（signed，bit9=0x200，码还反过来配谓词取反）。
修法：Insn 加 `isetp_signed`，w2 `| 0x200`、文本去掉 `.U32`、parse 认两种。
