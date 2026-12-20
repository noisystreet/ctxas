# `cvt.u64.u32` / `cvt.s64.s32`（32 → 64 位）

两个产物（`rec_check` / `ptr_diff` + `e2e_ptr_diff`）的头号阻塞。**这轮做完没涨覆盖率** ——
它们后面还卡着 `mul.lo.s64` / `sub.s64`（见 `docs/TODO.md`）。先把 cvt 记在这。

## 跑法

```bash
sh probe.sh        # → cvt64-sass.txt
```

## 结论（sm_80 实测）

- **ptxas 走 uniform 通路**：`cvt.s64.s32` → `USHF.R.S32.HI UR4, URZ, 0x1f, UR4`（高位 = 符号位）；
  `cvt.u64.u32` 的高位是 `HFMA2.MMA R3, -RZ, RZ, 0, 0`（造 0 的惯用手法）。
  ctxas **没有** uniform 数据通路 → 用普通寄存器对，语义一样：
  - 低半：`IMAD.MOV.U32 Rd, RZ, RZ, Rs`
  - 高半：`cvt.u64.u32` → `IMAD.MOV.U32 Rd+1, RZ, RZ, RZ`；
          `cvt.s64.s32` → `SHF.R.S32.HI Rd+1, RZ, 0x1f, Rs`（就是现有 `shr.s32` 的形态）
- 与 `add.s64` 一样：**目的是一对寄存器**（`dst` 与 `dst+1`，见 `emit_arith_64`）。
