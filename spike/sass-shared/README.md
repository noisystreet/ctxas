# STS / LDS 的字段定位（shared 访存）

`lower` 的下一个阻塞是 `st.shared` / `ld.shared`（3 个 hacc 产物卡在 `st.shared.u32`）。
「它该编成什么」不能猜 —— 用 nvcc 当 oracle，改字节让 nvdisasm 判定。

## 跑法

```bash
python3 gen_shared.py          # nvcc 产 cubin → nvdisasm 打印 STS/LDS
```

## 结论（实测，sm_89）

两条指令的字段布局与 `STG`/`LDG` **完全同构**（`spike/sass-mem/` 的结论直接适用）：

| 字段 | `STS [Ra.X4+off], Rs` | `LDS Rd, [Ra.X4+off]` |
| --- | --- | --- |
| opcode（w0 bit 0..15） | **`0x7388`** | **`0x7984`** |
| 数据寄存器 | **w1 bit 0..7** = Rs | **w0 bit 16..23** = Rd |
| 地址寄存器 | w0 bit 24..31 = Ra | 同 |
| 内存偏移 | **w1 bit 8..31**（存原值，**不 `<<6`**） | 同 |
| w2 | `0x00004800` | `0x00004800` |
| w3 | `0x001fe400` | `0x000e2800` |

**与 STG/LDG 的差异**：opcode 不同（`0x7388` / `0x7984` vs `0x7986` / `0x7981`）、
w2 是 `0x00004800`（不是 `0x0c101904`）、w3 不同。
**数据寄存器位置与 STG/LDG 的差异模式一致**：STS 在 w1.low8（同 STG），LDS 在 w0.byte2（同 LDG）。

## 证据（改字节 → nvdisasm 判定）

```
LDS R5, [R0.X4]    w0=0x00057984  w1=0x00000000  w2=0x00004800  w3=0x000e2800
  w0.byte2=0x09 → LDS R9, [R0.X4]          ← dst 在 w0 bit16..23
  w1.low8=0x09  → LDS R5, [R0.X4]          ← 不变（LDS 不用这个字段）
  w1.hi24=0x40  → LDS R5, [R0.X4+0x40]     ← 偏移在 w1 bit8..31

STS [R0.X4], R7    w0=0x00007388  w1=0x00000007  w2=0x00004800  w3=0x001fe400
  w0.byte2=0x09 → STS [R0.X4], R7          ← 不变（STS 不用这个字段）
  w1.low8=0x09  → STS [R0.X4], R9          ← 数据寄存器在 w1 bit0..7
  w1.hi24=0x40  → STS [R0.X4+0x40], R7     ← 偏移在 w1 bit8..31
```

## 地址形态：`[Ra.X4+off]`

nvcc 产出的地址是 **`R0.X4`**（寄存器 × 4，因为 `s[t]` 是 `unsigned` 数组，
索引已乘 4）。这是 SASS 的**索引寻址**形态 —— ctxas 现在的 `STG`/`LDG` 只支持
`[Ra.64+off]`（无 `.X4`）。

⚠️ **hacc 产物里的 `st.shared.u32` 地址形态**要看实际语料（见下）。

## 未验项

- `[Ra.X4]` 索引寻址的编码（ctxas 现在只支持 `[Ra.64]`）—— 若 hacc 产物用 `[Ra.64]` 则不需要
- 宽度档（u8 / u16 / u64）—— 只测了 u32
- `ld.shared` 的 `LDS` 是否还有别的变体（LDS.U8 等）
