# e2e：ctxas 编出来的 `.text` 真的能跑吗？

> **结论：能。** `ctxas emit-text` 生成的 256 字节塞进真实 cubin 容器，驱动 load + launch + sync
> 成功，`out[0] == 42` 数值精确。
> 这是 M-a 的验收线 —— golden 只证明「字节与 ptxas 一致」，这里证明「这些字节能执行」。

复现：`python3 run_e2e.py`（需要 nvcc + 一张有卡的机器；`ctxas` 默认取 `../../build/ctxas`）。

## 边界（刻意划清）

| 谁做的 | 什么 |
| --- | --- |
| **ptxas**（借用） | cubin 容器：ELF 头 / 段表 / `.nv.info` / `.note.nv.*` / `.symtab` — 那是 M-c 的活 |
| **ctxas**（我们） | `.text` 的每一个字节，含固定的 `word3 = 0x000fc000` |

我们编的序列**必须与容器 `.text` 同尺寸**（用 `NOP` 补齐），所以只需覆盖、不必重排版。
这一限制是刻意的：先把「指令编码对不对」验清楚，再去做「容器布局」，别把两件事混在一起。

## 我们写的 SASS（7 条 + 9 条 NOP）

```
IMAD.MOV.U32 R1, RZ, RZ, c[0x0][0x28]
IMAD.MOV.U32 R5, RZ, RZ, 0x2a       # 42
MOV R2, c[0x0][0x160]               # kernel 参数 out（低 32 位）
ULDC.64 UR4, c[0x0][0x118]          # global memory descriptor
MOV R3, c[0x0][0x164]               # 地址高 32 位
STG.E [R2.64], R5
EXIT
NOP × 9
```

## 两次失败教出来的两条硬约束

第一版只有前 5 条（没有 `ULDC`、没有 `MOV R3`）→ **`CUresult=700`（illegal address）**：
load 成功、launch 成功，sync 才炸。补上后才通过。

1. **`[Ra.64]` 需要 `ULDC.64 UR4, c[0x0][0x118]`** —— 那是 global memory descriptor。
   缺了它，寻址会打到野地址。ptxas 在每个访存 kernel 里都会插这一条，很容易被当成"样板代码"忽略。
2. **`MOV Rx, c[0x0][0x160]` 只装了地址的低 32 位** —— `[R2.64]` 是 **R2:R3** 拼成的 64 位，
   必须再有 `MOV R3, c[0x0][0x164]`。漏了它，R3 是垃圾值 → 同样是野地址。

这两条都是「不报错、只给 700」的形态，所以**必须靠 e2e 才能发现** —— 字节比对和 golden 都看不出来。

## 反向验证（e2e 断言本身是否有效）

| 注入 | 结果 |
| --- | --- |
| `STG.E [R2.64+0x4], R5`（写到 out[1]） | ✅ ❌ 数值错：期望 42，实得 0 |
| `kControlWord` 改成 `0` | ✅ 挂住（`timeout` 45s 杀，rc=124）—— 与 [`../word3/`](../word3/README.md) 的结论一致 |
| 回滚 | ✅ 数值正确（42） |

第一条证明「数值断言不是空转」，第二条证明「word3 那个固定值不是随便填的」。

## 还没覆盖的

- 只验了一条极短 kernel（7 条指令、无分支、无循环）—— 分支/循环的真实代码还要再验；
- 访存只测了 `STG.E`（u32）。`LDG` 的编码有了，但没在 e2e 里跑过；
- 容器是借的。真正自产容器是 M-c，且要按 S1 的三条硬约束来。
