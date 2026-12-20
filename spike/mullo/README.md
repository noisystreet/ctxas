# `mul.lo.s32` → `IMAD Rd, Ra, Rb|imm, RZ`：真字节

`mul.lo.s32` 是 `lower` 队列里 2 个产物的头号阻塞（`e2e_make_vectors` / `e2e_sgemm_o2`）。
样本用 **ptxas 直接汇编 PTX** 拿（与 `spike/imnmx/`、`spike/ffma/` 同一套做法）。

## 跑法

```bash
sh probe.sh        # → mullo-sass.txt
```

输出快照：[`mullo-sass.txt`](mullo-sass.txt)。

## 结论（sm_80 实测）

| 形态 | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `IMAD R7, R5, 0x7, RZ`（`mul.lo.s32 %r, %r, 7`） | `0x05077824` | `0x00000007` | `0x078e02ff` |
| `IMAD R5, R5, c[0x0][0x16c], RZ`（乘数是参数 → 常量 bank） | `0x05057a24` | `0x00005b00` | `0x078e02ff` |

**`mul.lo.s32` 与 `mad.lo.s32` 是同一条 IMAD**，只是第三源恒 `RZ`（w2 低字节 = `0xff`）。
字段、opcode（reg 0x7224 / imm 0x7824）、w2 的 `0x200`（signed）全与 mad 相同 ——
所以 lower 侧不需要新 opcode，只要 `rc_reg = kRz`。

## 踩到的坑

三条乘法**必须取不同操作数**：全写 `%r1 * 5` 会被 ptxas CSE 成一条（第一版探针只剩一条 IMAD）。

## 没做的

- `mul.lo.u32`：语料里没出现，没实测 → lower 层报「不支持的 mul 形态」。
- 常量 bank 形态（`c[0x0][off]` 当乘数）：ctxas 的 lower 把参数先搬进寄存器，走的是寄存器源那条。
