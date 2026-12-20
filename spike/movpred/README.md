# `mov.pred` 怎么编：ISETP 的**合并谓词**字段

`mov.pred` 是 `lower` 队列里最后一个「结构性」阻塞（4 个产物；`spike/logic_ptr.ptx` 是做完
就能过的那一个）。PTX 里三种形态都要支持：

```ptx
mov.pred %p2, 0;      // 常量假
mov.pred %p9, -1;     // 常量真
mov.pred %p24, %p23;  // 谓词复制（LLVM 的 select/phi 降级产物）
```

## 结论

**SASS 没有谓词搬移指令** → 三种都编成 ISETP（RZ 与 RZ 比，结果只由 cmp 码 / 合并谓词定）：

| PTX | SASS | 为什么 |
| --- | --- | --- |
| `mov.pred %pX, 0` | `ISETP.NE.U32.AND Px, PT, RZ, RZ, PT` | `RZ ≠ RZ` ⇒ 假 |
| `mov.pred %pX, -1` | `ISETP.EQ.U32.AND Px, PT, RZ, RZ, PT` | `RZ == RZ` ⇒ 真 |
| `mov.pred %pX, %pY` | `ISETP.T.U32.AND Px, PT, RZ, RZ, Py` | **cmp = T（恒真）AND 合并谓词 = Py** ⇒ 结果 = Py |

第三行是关键：ISETP 的第 5 个操作数是**合并谓词**（`.AND` 模式下与比较结果相与）。
把它设成 `Py`、比较码设成 `T`（恒真），整条就成了「谓词复制」。

## 字段在哪：改字节实测

**位域：w2 的 bit23..25（7 = PT）、bit26 = 取反**。

做法见 [`probe.py`](probe.py)：ptxas 汇编一个只含 1 条 ISETP 的 kernel，逐个翻转该指令
w2 的每一位，看 nvdisasm 念出来的文本怎么变。输出快照：[`movpred-probe.txt`](movpred-probe.txt)。

```
bit 23 → ISETP.LE.AND P0, PT, RZ, c[0x0][0x168], P6 ;   ← 合并谓词
bit 24 → … P5 ;   bit 25 → … P3 ;   bit 26 → … !PT ;    ← 取反
bit 17..19 → 目标谓词 P1/P2/P4                          ← 既有结论（spike/sass-pred 的）
bit 12..14 → 比较码（EQ/LT/T…）                          ← 既有结论
bit 9  → `.U32`（有符号在 w2 上是 0x200 —— 我们的骨架 0x03f00070 是 U32 档）
bit 10/11 → `.AND` / `.OR` / `.XOR`
```

ctxas 原来的 ISETP 骨架 `kIsetpWord2 = 0x03f00070` 里 bit23..25 **本来就是 7（PT）** ——
所以加了合并谓词字段之后，所有老 golden 一字不改。

## round-trip（这三条不是 ptxas 产物）

`probe.py` 的后半段把我们要发的三条字（w0=0xff00720c、w1=0xff、w2 见上表、w3=kIsetpWord3）
塞回真 cubin 让 nvdisasm 念，读回来的文本与预期逐字相同：

```
常量假 ISETP.NE: w2=0x03f05070 → ISETP.NE.U32.AND P0, PT, RZ, RZ, PT ;
常量真 ISETP.EQ: w2=0x03f02070 → ISETP.EQ.U32.AND P0, PT, RZ, RZ, PT ;
复制   ISETP.T : w2=0x00f07070 → ISETP.T.U32.AND P0, PT, RZ, RZ, P1 ;
```

golden 表 `tests/golden/sass/isetp_combine.txt` 存的就是这三行（**注明不是 ptxas 产物**，
是 round-trip 验证 —— 与 `IADD3 reg` 那一档的先例一致）。

## 结论落在哪

- `Insn::isetp_combine`（默认 7 = PT）：`src/sass/encode.cpp` 的 ISETP w2 分支用它换
  bit23..25；`format_isetp` 打印 `PT` / `Pn`；`parse_isetp_ops` 接受第 5 个操作数为 `Pn`。
- `src/codegen/lower.cpp`：`emit_mov_pred`（三种形态三条 ISETP）+ `emit_other` 分派。
- e2e：`min_mov_pred.ptx`（n=0 → 1011、n=1 → 11），容器 `mov_pred_cont.cu`
  （本用例 17 条指令 > 默认容器的 16 条槽）。

## 没做的 / 注意

- **带谓词的 `mov.pred`**（`@%p mov.pred …`）明确报错 —— hacc 的 131 条谓词前缀全是 `bra`，
  但真遇到不该静默丢前缀。
- `mov.pred %pX, %pY` **不能**用「别名（同一个物理谓词）」糊过去：实测里
  `mov.pred %p8, 0; @%p5 bra L; mov.pred %p8, %p1;` 是**条件**赋值 —— 别名会让 `%p1`
  被那条「置假」改掉（`spike/logic_ptr.ptx` 里 `%p1` 后面还要用）。
- 谓词池仍只有 6 个（P0..P5）。`mov.pred` 的 ISETP 会占一个「定义点」，
  但谓词号沿用 `%pX` 原来的分配 —— 不会因此变多。
