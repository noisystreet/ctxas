# ISETP 的**有符号**档（修好了）与 **`.EX`** 档（还没验对）

## 一、有符号档：w2 bit9 = 0x200（**已实现**，2026-12-21）

`setp.{lt,le,gt,ge}.s32` 以前**一律按无符号（`.U32`）编** —— `format_isetp` 与 w2 都写死
U32。后果：`-1 < 0` 判成假（语料里 47 个能 lower 的产物有 **10 个**含这种比较）。

ptxas 实测（`probe_signed.ptx`）：

```
ISETP.GT.U32.AND P1, PT, R3, R0, PT     → w2 = 0x03f24070     （无符号）
ISETP.GT.AND     P0, PT, R3, R0, PT     → w2 = 0x03f04270     （**有符号**，多 bit9）
```

文本上也不同：有符号**不写** `.U32`。修法：Insn 加 `isetp_signed`；w2 `| 0x200`；
`format_isetp` 按它决定写不写 `.U32`；parse 按助记符里有没有 `.U32` 反推。
判据：golden `isetp_signed.txt` + 真机 `u32_setp_s32_e2e`（n = 0xFFFFFFFF → `-1 < 0`
→ 1；退回无符号会得 0 —— 注入验过）。

## 二、`.EX` 档（64 位比较的高半）：**字段摸清了，语义还没验对**

ptxas 对 `setp.gt.s64`：

```
ISETP.GT.U32.AND P0, PT, Ra_lo, Rb_lo, PT        （低半：**无符号**）
ISETP.GT.AND.EX  P0, PT, Ra_hi, Rb_hi, PT, P0    （高半：**有符号** + `.EX`）
```

字段（nvdisasm 认的对法）：**bit8 = 0x100 = `.EX`**；此时 **w2 的 bit4..6 是「额外谓词」**
（平时是 7 = PT）：`ISETP.GT.AND.EX P0, …` 的 w2 = `0x03f04300`，
带 `UP1` 的 uniform 样本 = `0x0bf26310`（0x10 = bit4 → 谓词 1）。
编码/解析/文本都做了（golden `isetp_signed.txt` 第 3 行是 ptxas 实测），
**但「`结果 = 高字比 OR (高字相等 AND 额外谓词)`」这个语义是错的**：

| 手写 SASS 探针（真机） | 结果 |
| --- | --- |
| 高字**不等**（1 vs 0），extra=false，GT.EX | **true** ✔（就是普通高字比较） |
| 高字**相等**，extra=false，GE.EX | false ✔（ptxas 也靠这个） |
| 高字**相等**，extra=**true**，GE.EX | **false** ✘（按模型该 true） |
| 高字相等，extra=true，LT.EX / GT.EX | false ✘ |
| 把「额外谓词」塞到 combine 槽（bits 23..25）当对照 | false ✘ |

即：**高字相等时不管额外谓词真假，结果都是假** —— 那台机器上额外谓词根本没参与
（至少不在我们以为的位置/极性）。ptxas 的 cubin 用同一串指令在我们的容器里跑是对的
（`n2e` 验过 `setp.lt.s64` 两个方向），所以**它一定靠了某个我们还没认出来的字段**。

下一步该做的：拿 ptxas 的 cubin 做**差分**（改一个位 → 看结果变不变），把 bit4..6 与
bits 23..25 的所有组合扫一遍；或者干脆不用 `.EX`：64 位比较可以用
`sub.s64`（有）＋「符号位/是否零」拼出来（要谓词布尔运算，未做）。

因此 `setp.*.s64` 的 **lowering 暂时退回「明确报错」**（口径：宁可编不过，不要静默错值）。
编码/解析/文本与 golden 行留着 —— 下次接上去只动用 `emit_setp_64`。
