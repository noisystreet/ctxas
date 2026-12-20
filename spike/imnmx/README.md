# IMNMX（`max.s32/u32` / `min.s32/u32`）：真字节与字段

`max.s32` 是 `lower` 队列里 `max.s32`（2 个产物）的阻塞。样本用 **ptxas 直接汇编 PTX** 拿。

## 跑法

```bash
sh probe.sh        # → imnmx-sass.txt
```

输出快照：[`imnmx-sass.txt`](imnmx-sass.txt)（`probe_mixed.ptx` + `probe_signs.ptx`）。

## 字段结论（sm_80 实测）

| 形态 | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `IMNMX R11, R0, 0x7, !PT`（max.s32，立即数源） | `0x000b7817` | `0x00000007` | `0x07800200` |
| `IMNMX R7, R0, R5, !PT`（max.s32，寄存器源） | `0x00077217` | `0x00000005` | `0x07800200` |
| `IMNMX R9, R0, R5, PT`（min.s32） | `0x00097217` | `0x00000005` | `0x03800200` |
| `IMNMX.U32 R7, R0, R5, !PT`（max.u32） | `0x00077217` | `0x00000005` | `0x07800000` |
| `IMNMX.U32 R9, R0, R5, PT`（min.u32） | `0x00097217` | `0x00000005` | `0x03800000` |

读法（**与 IADD3 同一套**，不难）：

- **w0**：opcode `0x7817`（w1 是**立即数**）/ `0x7217`（w1 是**寄存器**）——
  就是 `0x7a17` 按源类型清 bit9 / bit11；byte2 = 目的 `Rd`、byte3 = `Ra`。
- **w1**：第二源 `Rb` —— 立即数原值 / 寄存器号。
- **w2**：`0x03800000` 骨架 + **`0x04000000` = max**（`!PT`）+ **`0x200` = 有符号**。
  → max.s32 `0x07800200`、min.s32 `0x03800200`、max.u32 `0x07800000`、min.u32 `0x03800000`。
- w3：调度字（ctxas 统一填 `kControlWord`，不调度）。

## 两个实测细节

- ptxas 会**交换 max 的操作数**：`max.s32 %r6, %r4, 0` 编成 `IMNMX R5, RZ, R0, !PT`
  （把常量放 Ra 位置）。ctxas **不学它** —— 发 `IMNMX Rd, Ra, 0x0, !PT`，语义等价
  （我们从来不追求与 ptxas 的选择一致，只看语义 + 单条编码一致）。
- `max.s32` 与 `min.s32` 的**唯一差别**是 w2 的 `0x04000000`；有符号/无符号只差 `0x200`。
  两个位都在 w2 —— 所以形态断言（`to_string` 的 `!PT` / `PT` / `.U32` 三样）与字节断言都要有。

## 结论落在哪

- `Op::Imnmx = 0x7a17` + `Insn::imnmx_max` + 既有的 `Insn::src_unsigned`（0x200）。
- `src/sass/encode.cpp`：`apply_src_type_bits` 的 typed_src 列表加 `Imnmx`
  （立即数 / 寄存器源自动得 0x7817 / 0x7217）、`word2_unary`（w2）、`format_imnmx`。
- `src/sass/parse.cpp`：`parse_imnmx`（挂 `parse_special`）。
- `src/codegen/lower.cpp`：`emit_imnmx`（经 `emit_arith_special`；`max.f32` 等明确报错）。
- golden：`tests/golden/sass/imnmx.txt`（五行：四组合 + 立即数源）。

## 没做的

- `max.f32` / `min.f32`（浮点的 `FMNMX` 是**另一条指令**，hacc 没产，未测）。
- 64 位 max/min（`max.s64`）—— hacc 没产；遇到会走 `has_64bit_type` 之外的路径报错。
