# 寄存器源（reg-reg）的编码定位

> **结论：`opcode` 的 bit 11 = 1 表示「word1 是常量 bank / 立即数」，清掉它才是寄存器源。**
> `SHF.L.U32 Rd, Ra, Rb, RZ` 的编码 = `w0 = 0x7219 | dst<<16 | Ra<<24`、`w1 = Rb`。
>
> 另有一条**验证手段**上的收获：`IADD3` 的 reg-reg 形态**拿不到 ptxas 样本**
> （编译器对 `a + b` 一律用 `IMAD.IADD`），改用「**我们的字节 → nvdisasm 解码 → 比对预期**」
> 的 round-trip 验证，比 golden 更贴近语义。

复现：`python3 gen_regop.py`（采样）、`python3 verify.py`（round-trip 验证）。

## 已确定的规则

| 项 | 值 | 依据 |
| --- | --- | --- |
| bit 11 = 1 | word1 是**常量 bank 偏移或立即数** | 常量形态 `SHF.L.U32 Rd, Ra, c[..], RZ` = `0x7a19` |
| bit 11 = 0 | word1 是**寄存器号** | `SHF.L.U32 R5, R0, R5, RZ` = `0x7219` |
| word0 byte3 | 恒为**第一源寄存器** | 同上，`R0` → byte3 = 0x00 |
| word1（寄存器源时） | 直接放寄存器号（**不 <<6**） | `w1 = 0x00000005` = R5 |

`IADD3` / `LOP3` 的寄存器形态按同一规则推定（`0x7210` / `0x7212`），
并用 round-trip 验证通过 —— 见下。

## 验证方式：round-trip（`verify.py`）

```
我们的 SASS 文本 → ctxas emit-text → 字节 → 塞进 cubin 容器 → nvdisasm -c → 比对文本
```

| 指令 | 结果 |
| --- | --- |
| `SHF.L.U32 R5, R0, R5, RZ` | ✅ 且与 ptxas 实测字节完全一致 |
| `IADD3 R5, R0, R6, RZ` | ✅（推定的 `0x7210`，nvdisasm 认） |
| `LOP3.LUT R5, R0, R6, RZ, 0xc0, !PT` | ✅（推定的 `0x7212`） |

**为什么需要这一层**：golden 断言的语义是「我们编的字节 == ptxas 编的字节」，
它要求先拿到 ptxas 的样例。而 `IADD3` 的 reg-reg 形态在这种小 kernel 里根本不出现在
ptxas 输出中（被 `IMAD.IADD` 顶掉），所以只能反过来解码验证。
两者互补：前者证明「和参考实现一致」，后者证明「解码器理解我们的字节」。

## 采样时踩的三个坑

1. **`out[0] = a + b` 不会产生 `IADD3`** —— 编译器用 `IMAD.IADD Rd, Ra, 0x1, Rb`
   （IMAD 的三源形态）。所以「reg-reg 加法 = IADD3」这个直觉是错的。
2. **只用参数算的值会进 uniform register** —— `IADD3 R5, R0, UR4, RZ`：各线程值相同的表达式
   被 ptxas 放进 URn 走 uniform datapath。必须让 `threadIdx` 参与，才测得到普通寄存器形态。
3. **C 写法会被优化成别的形状** —— 要先各自算一步（`a = x*3 + tid`），再用 inline asm
   锁住 `%1`/`%2` 的操作数寄存器，否则测不到想要的形态。

## 还没做的

- **`SHF.R.U32.HI`（右移）**：与 `SHF.L` **共用 opcode 0x7a19**，靠 word2 区分
  （常量形态 w2 = `0x00011605` vs 左移的 `0x000006ff`），且操作数顺序不同
  （`SHF.R.U32.HI Rd, RZ, shift, Ra`）。要做得单独定位。
- **`ISETP` / `BRA`（比较与分支）**：谓词与跳转目标字段都没定位，是「控制流」那一块的前置。
- **`IMAD` 的完整形态**：三源布局（dst/byte3/w1/w2 byte0）看着已能读出，但 opcode 的
  bit 10（`0x7824` vs `0x7424`）含义未定，没敢用。
