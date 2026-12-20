# SHF.R（`shr.s32` / `shr.u32`）：真字节与字段

`shr` 是 `lower` 队列里 `shl`（已做）的右移那一半。样本用 **ptxas 直接汇编 PTX** 拿。

## 跑法

```bash
sh probe.sh        # → shr-sass.txt
```

输出快照：[`shr-sass.txt`](shr-sass.txt)（`probe.ptx` 的 `nvdisasm -c -hex`）。

⚠️ **踩的坑**：第一版探针把六条 `shr` 的结果相加输出 —— ptxas 把它们**融成 `LEA.HI`**
（`LEA.HI R2, R0, R5, RZ, 0x1e` 之类），`SHF.R` 在产物里**根本不出现**。
改成「每条单独 `st.global`」才拿到 4 种（imm / reg 位移 × s32 / u32）的干净样本。

## 字段结论（sm_80 实测）

| 形态 | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `SHF.R.U32.HI R7, RZ, 0x2, R0`（imm 位移） | `0xff077819` | `0x00000002` | `0x00011600` |
| `SHF.R.S32.HI R9, RZ, 0x2, R0` | `0xff097819` | `0x00000002` | `0x00011400` |
| `SHF.R.U32.HI R15, RZ, R5, R0`（reg 位移） | `0xff0f7219` | `0x00000005` | `0x00011600` |
| `SHF.R.S32.HI R5, RZ, R0, R5` | `0xff057219` | `0x00000000` | `0x00011405` |
| `SHF.R.U32.HI R11, RZ, 0x1e, R5` | `0xff0b7819` | `0x0000001e` | `0x00011605` |

读法（**与 SHF.L 的布局完全不同，别照抄 ShfL**）：

- **w0**：opcode = `0x7819`（w1 是**立即数**）/ `0x7219`（w1 是**寄存器**）；这是 SHF.L 的
  `0x7a19` 分别清掉 bit 9 / bit 11 的结果（与 IADD3 同一套规则，但我们直接当两个实测值用）。
  byte2 = 目的 `Rd`；**byte3 恒 `0xff`（RZ）** —— `.HI` 形态的标志。
- **w1**：**位移量** —— 立即数原值（`0x2`）/ 寄存器号（`R5` → `0x5`）。
- **w2**：`0x00011400` 骨架 + `0x200`（**U32**）+ **低字节 = 被移位的源寄存器**
  （`SHF.R.S32.HI R5, RZ, R0, R5` → `0x00011405`）。
  注意：**源在 w2，不在 w0** —— 这是与 SHF.L（源在 w0.byte3）最大的差别。
- w3：调度字（ctxas 统一填 `kControlWord`，不调度）。

## 结论落在哪

- `Op::ShfRImm = 0x7819` / `Op::ShfRReg = 0x7219`（**不能**与 `Op::ShfL = 0x7a19` 共用枚举值：
  第一版写成 `ShfR = 0x7a19`，`SHF.L` 的 golden 立刻被当成 `SHF.R` 而红）、`Insn::src_unsigned`
  （U32 的 0x200）、源寄存器走 `Insn::rc_reg`。
- `src/sass/encode.cpp`：`word0_unary`（byte3 = RZ）、`word2_special`、`format_shfr`。
- `src/sass/parse.cpp`：`parse_shfr`（放 `parse_special` 里 —— `parse_reg_insn` 的 CCN 贴着 10）。
- `src/codegen/lower.cpp`：`emit_shr`（经 `emit_arith_special`）；**`shr.u64` 明确报错**。
- golden：`tests/golden/sass/shf_r.txt`（imm / reg / unsigned 三行）。

## 没做的

- `shr.u64`（64 位）：明确报错（只发 32 位会丢高半 → 静默错值）。
- **左边那半的其它形态**：`SHF.R` 没有 `.W` / `.CLAMP` 之类变体被 hacc 用到，未测。
- `shl` 的 SHF.L 只支持常量 bank 源（既有实现），未改成同一套字段。
