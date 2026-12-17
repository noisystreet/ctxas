# `mul.wide.s32/u32` → `IMAD.WIDE[.U32]`：真字节与字段

`lower` 的第二个头号阻塞（23 个产物）是 `mul.wide.*`。这里用 **ptxas 直接汇编 PTX**
拿真字节（不是走 nvcc：那会被它把 `mul.wide` 与后面的 `add.s64` 融成 `IMAD.WIDE …, acc`）。

## 跑法

```bash
sh probe.sh        # → mul-wide.sass.txt
```

输出快照：[`mul-wide.sass.txt`](mul-wide.sass.txt)。

## 字段结论（sm_80 实测）

| 形态 | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `IMAD.WIDE R2, R8, 0x4, RZ`（s32 + 立即数） | `0x08027825` | `0x00000004` | `0x078e02ff` |
| `IMAD.WIDE.U32 R4, R8, 0xc, RZ`（u32 + 立即数） | `0x08047825` | `0x0000000c` | `0x078e00ff` |
| `IMAD.WIDE R2, R4, R5, RZ`（s32 + 寄存器） | `0x04027225` | `0x00000005` | `0x078e02ff` |
| `IMAD.WIDE.U32 R4, R5, R4, RZ`（u32 + 寄存器） | `0x05047225` | `0x00000004` | `0x078e00ff` |
| `IMAD.WIDE R6, R8, c[0x0][0x16c], RZ`（常量 bank） | `0x08067a25` | `0x00005b00` | `0x078e02ff` |
| `IMAD.WIDE.U32 R8, R8, c[0x0][0x16c], RZ` | `0x08087a25` | `0x00005b00` | `0x078e00ff` |

读法：

- **w0**：低 16 位是 opcode `0x7a25`（常量 bank 档）；`bit9` 清掉 = 立即数（`0x7825`），
  `bit11` 清掉 = 寄存器源（`0x7225`）—— 与 `IADD3`/`LOP3`/`SHF` **同一套**规则。
  byte2 = 目的 `Rd`，byte3 = 第一源 `Ra`。
- **w1**：立即数原值 / 常量偏移 `<<6`（`0x16c << 6 = 0x5b00`）/ 第二源寄存器的号。
- **w2**：`0x078e00ff` 是骨架（与 `IMAD.MOV` 同）；**有符号档多一个 `bit9`** → `0x078e02ff`。
  byte0 = 第三源 `Rc`（这里是 `RZ` = `0xff`）。
- **w3**：调度字，ctxas 用 `kControlWord` 简化（不参与 golden 对照）。
- 目的 `Rd` 是 **64 位成对寄存器**（`R2` 就是 `R2:R3`）—— 见下面「对齐」。

> `mul.wide` 的两源都是 32 位、目的是 64 位；`mul.wide.s32` / `mul.wide.u32` 的差别
> **只在 w2 的 bit9**，所以 encoder 只有一个 `Op::ImadWide`，signedness 走 `Insn::wide_unsigned`。

## 踩到的坑：**64 位目的必须偶数对齐**

`min_mulwide.ptx` 第一次上真机 `sync` 报 **700**：分配器把 64 位的 `%rd2` 分到了
**奇数起始**的 `R5:R6`（`IMAD.WIDE R5, R4, 0x5, RZ`）。改成偶数起（`R6:R7`）立刻跑对
（`out[0] = 35`）。已在 `find_free_run` 里加「宽寄存器按宽度对齐」的约束 ——
之前没踩到纯属运气：先分配的 `%rd` 恰好都落在偶数起。

## 判据

- golden：`tests/golden/sass/imad_wide.txt` 六行（上表），逐字节对上 ptxas。
- 单测：`test_lower` 的 `check_mul_wide_lowering`（出 `IMAD.WIDE` 且**目的偶数号**）。
- 真机：`u32_mulwide_e2e`（`out[0] = low32(n*5)`，n=7 → 35）。
- 反向验证：把 w2 的 bit9 判反过来 → `test_sass_encode` 红；去掉偶数对齐 →
  `test_lower` + `u32_mulwide_e2e` 红（都回滚到绿）。

## 已知边界

- **不做融合**：ptxas 会把 `mul.wide` + 后面的 `add.s64` 并成 `IMAD.WIDE …, acc`；
  ctxas 两条各发各的（语义相同，多一条指令）。
- `mul.wide` 的第三个源恒 `RZ`（没有「带累加」的形态）。
- 我方的 64 位 `add.s64` 目前只算低半（**已登记的缺口**）—— 所以 `mul.wide` 之后接
  `add.s64` 的地址计算还不能算「对的」，等 `add.s64` 补齐。
