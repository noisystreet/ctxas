# IABS（`abs.s32`）：真字节与字段

`abs.s32` 是 `lower` 队列里 2 个产物的头号阻塞（`e2e_ternary` / `ternary_full`）。
样本用 **ptxas 直接汇编 PTX** 拿。

## 跑法

```bash
sh probe.sh        # → abs-sass.txt
```

输出快照：[`abs-sass.txt`](abs-sass.txt)。

## 字段结论（sm_80 实测）

| 形态 | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `IABS R7, R2`（寄存器源） | `0x00077213` | `0x00000002` | `0x00000000` |
| `IABS R5, c[0x0][0x168]`（常量 bank） | `0x00057a13` | `0x00005a00` | `0x00000000` |

- **与 I2F 同形**：dst = w0.byte2、**源在 w1**（`src2_reg`）、w0.byte3 恒 0、**w2 恒 0**。
- opcode：寄存器源 `0x7213` / 常量 bank `0x7a13`（bit 11）。
- w3：调度字（ctxas 统一填 `kControlWord`）。

## 踩到的坑

**源寄存器必须是 0 以外才定得住字段**：第一版只拍到 `IABS R7, R0` —— byte3 与 w1.low
都是 0，分不清「源在 w1」还是「源在 byte3」。`probe_reg.ptx` 造出 `IABS R7, R2`
（w1=2、byte3=0）才把字段钉死。

## 没做的

- `abs.f32`：SASS 没有 IABS 形态（走别的路），没实测 → lower 层报错不猜。
