# 寄存器源的 `mov`（`mov.u32 %r102, %r1` / `mov.f32 %f92, %f77`）的编码

> **结论**：ptxas 把「寄存器 → 寄存器」的 mov 编成 **`IMAD.MOV.U32 Rd, RZ, RZ, Rs`**，
> opcode **0x7224** —— 与立即数版 `ImadMovImm`（0x7424）只差 **bit 9**，
> 且 **w2 的低字节是源寄存器号**（立即数版那里是 0xff = RZ）。

## 样本（e2e_gemm_f16.ptx 的真实产物，ptxas -arch=sm_80）

```
/*0090*/ IMAD.MOV.U32 R0, RZ, RZ, R20 ;   /* 0x000000ffff007224 */
                                          /* 0x006fe200078e0014 */
/*00b0*/ IMAD.MOV.U32 R3, RZ, RZ, 0x4 ;   /* 0x00000004ff037424 */
                                          /* 0x000fe200078e00ff */
```

| 字段 | 寄存器源（`ImadMovReg`） | 立即数源（`ImadMovImm`） |
| --- | --- | --- |
| opcode（w0 bit 0..15） | `0x7224` | `0x7424` |
| w0 byte2（dst） | `Rd` | `Rd` |
| w0 byte3 | `0xff`（RZ, Ra） | `0xff`（RZ, Ra） |
| w1（Rb） | **`0xff`（RZ）** | 立即数（`0x4`） |
| w2 低字节（Rc） | **源寄存器号**（R20 → `0x14`） | `0xff`（RZ） |
| w2 其余 | `0x078e0200` | `0x078e00ff` |
| w3 | 调度字（ctxas 统一 `kControlWord`） | 同 |

⚠️ **`IMAD Rd, Ra, Rb, Rc` 的字段**（`mad.lo.s32` 的真实产物也验证过）：
`Rd` = w0.byte2、`Ra` = w0.byte3、`Rb` = w1、`Rc` = **w2 的低字节**。
`IMAD.MOV.U32 Rd, RZ, RZ, Rs` 就是 `Ra = Rb = RZ`、**`Rc = Rs`** 的那一档
（nvdisasm 在 Ra/Rb 都是 RZ 时打印成 `IMAD.MOV.U32`）。
**第一版把源同时写进 w1 与 w2.low8** —— 语义碰巧等价（`0*Rs + Rs`），但字节与 ptxas
不一致（golden 抓出来了）。

## 浮点字面量

`mov.f32 %f1, 0f3F800000` → `IMAD.MOV.U32 R5, RZ, RZ, 0x3f800000`
（`0f` 前缀 + IEEE-754 位模式，**原值**写进 w1；ctxas 的 `parse_u32` 早就认这个前缀）。

## 语义档（SASS 文本）

`IMAD.MOV.U32 Rd, RZ, RZ, Rs` —— `format_imad` 用 `src_of()`：`src2_reg >= 0` 时输出寄存器名，
所以与立即数版共用同一条格式化分支（`src_of` 见 encode.cpp）。

## 解析（emit-text）注意

`IMAD.MOV.U32 Rd, RZ, RZ, Rs` 的 **src 在 ops[3]**（ops[1]/ops[2] 都是占位 RZ）——
`find_source` 里 `has_second_reg_src` 那条路用的是 ops[2]，套不上（会把 RZ 当源）。
所以在 `find_source` 里对 `ImadMovImm` 单独看 ops[3]，命中就转成 `ImadMovReg`。

## 复现

```bash
# 语料里真实出现（e2e_gemm_f16 / e2e_wmma_half / spike）
grep -n 'mov.u32' hacc/build/tests/e2e_gemm_f16.ptx | head
ptxas -arch=sm_80 hacc/build/tests/e2e_gemm_f16.ptx -o /tmp/g.cubin
nvdisasm -c -hex /tmp/g.cubin | grep -A1 'IMAD.MOV.U32 R0, RZ, RZ, R20'
```
