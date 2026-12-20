# FFMA（`fma.rn.f32`）：真字节与字段

`fma.rn.f32` 是 `lower` 队列里 3 个产物的头号阻塞（`e2e_sgemm` 等）。样本用 **ptxas
直接汇编 PTX** 拿（与 `spike/imnmx/` 同一套做法）。

## 跑法

```bash
sh probe.sh        # → ffma-sass.txt
```

输出快照：[`ffma-sass.txt`](ffma-sass.txt)（`probe.ptx` 两条形态）。

## 字段结论（sm_80 实测）

| 形态 | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `FFMA R5, R0, R5, R7`（Rb 是寄存器） | `0x00057223` | `0x00000005` | `0x00000007` |
| `FFMA R7, R0, 2, R7`（Rb 是立即数 `0x40000000`） | `0x00077823` | `0x40000000` | `0x00000007` |

- **w0**：opcode 寄存器源 `0x7223` / 立即数源 `0x7823`（差 `0x600` —— 与 IADD3 的
  imm 档同一套）。byte2 = `Rd`、byte3 = `Ra`。
- **w1** = `Rb` —— 寄存器号，或浮点立即数的 **IEEE-754 位模式原值**
  （`0f40000000` = 2.0f，不换算）。
- **w2** = **`Rc`（低字节）**。**没有** FADD / FMUL 那个 `0x00400000` 位。
- 整条与 `IMAD Rd, Ra, Rb, Rc` **完全同构**（Rd=w0.byte2、Ra=w0.byte3、Rb=w1、
  Rc=w2 低字节）—— 所以 encode 侧「w2 = rc_reg」是复用 `rc_reg` 字段，不是新造。
- w3：调度字（ctxas 统一填 `kControlWord`，不调度）。

## 没做的（明确报错，不猜）

- 舍入模式：只实测 `fma.rn.f32`。`fma.rm/rp/rz.f32` 没测 → lower 层报
  「不支持的 fma 形态」。
- 常量 bank 形态（`fma.rn.f32 d, a, c[0x0][off], c`）没实测 → 不支持。
