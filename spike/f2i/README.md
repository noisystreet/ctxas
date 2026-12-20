# F2I（`cvt.{rzi,rmi,rpi,rni}.{s32,u32}.f32`）：真字节与字段

`cvt.rzi.s32.f32` 是 `lower` 队列里 2 个产物（`range_for` / `e2e_range_for`）的头号阻塞，
而且两个产物**只差这一条**（其余都已支持）→ 做完直接 +2。

## 跑法

```bash
sh probe.sh        # → f2i-sass.txt
```

输出快照：[`f2i-sass.txt`](f2i-sass.txt)（四种舍入 + 寄存器源两档）。

## 字段结论（sm_80 实测）

| 形态 | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `F2I.TRUNC.NTZ R5, R0` | `0x00057305` | `0x00000000` | `0x0020f100` |
| `F2I.FLOOR.NTZ R7, R0` | `0x00077305` | `0x00000000` | `0x00207100` |
| `F2I.CEIL.NTZ R9, R0` | `0x00097305` | `0x00000000` | `0x0020b100` |
| `F2I.NTZ R11, R0`（rni） | `0x000b7305` | `0x00000000` | `0x00203100` |
| `F2I.U32.TRUNC.NTZ R7, R0` | `0x00077305` | `0x00000000` | `0x0020f000` |

- 与 **I2F 同形**：`Rd` = w0.byte2、**源在 w1**（`src2_reg`）、w0.byte3 恒 0。
- `w2 = 0x00203000 | (有符号 ? 0x100 : 0) | (舍入 << 14)`，舍入 **rn=0 / rm=1 / rp=2 / rz=3**
  → rni `0x203100` / rmi `0x207100` / rpi `0x20b100` / rzi `0x20f100`。
- 常量 bank 源（`F2I.TRUNC.NTZ R5, c[0x0][0x168]`）w0 是 `0x00057b05` —— ctxas 不发这一档。

## 坑

源直接从参数读时 ptxas 会折成常量 bank（opcode 变 `0x7b05`）；要看**寄存器源**必须先算一步
（`probe_reg.ptx` 用 `add.f32` 造出 `%f3`）。
