# SHF 的 `.W`（环绕）档：`shf.l.wrap.b32` / `shf.r.wrap.b32`

`shf.l|r.wrap.b32` 是 `byte_perm_funnel` / `e2e_byte_perm_funnel` 的后段阻塞
（与 `prmt.b32` 在同一条链上，见 `spike/prmt/`）。

## 跑法

```bash
sh probe.sh        # → shfwrap-sass.txt
```

输出快照：[`shfwrap-sass.txt`](shfwrap-sass.txt)。

## 字段结论（sm_80 实测）

| 形态 | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `SHF.L.W.U32.HI R9, R6, 0x7, R11` | `0x06097819` | `0x00000007` | `0x00010e0b` |
| `SHF.R.W.U32 R11, R8, 0x7, R11` | `0x080b7819` | `0x00000007` | `0x00001e0b` |
| `SHF.L.W.U32.HI R5, R0, c[0x0][0x170], R11` | `0x00057a19` | `0x00005c00` | `0x00010e0b` |

- `Rd` = w0.byte2、**`Ra` = w0.byte3 = 低数据字（PTX 的 a）**、`w1` = 位移量、
  **w2 低字节 = 高数据字（PTX 的 b）**。
- w2 的位域（和 `shr.*` 那条 SHF.R 同一套骨架）：
  `0x400 | 0x200(无符号) | 0x800(.W) | (左移 ? 0x10000(.HI) : 0x1000(.R)) | b`
  → `SHF.L.W.U32.HI` `0x10e00`、`SHF.R.W.U32` `0x1e00`
  （旧的两档对得上：`SHF.R.S32.HI` `0x11400`、`SHF.R.U32.HI` `0x11600`）。
- **`.HI` 在 `.W` 档里只跟左移走**。

## 三条实测教训（都在 GPU 上验过）

1. **`shr.*` 的布局不能照抄**：那边只有一个数据字（在 w2 低字节）、w0.byte3 恒 **RZ**。
   `.W` 档是三源，byte3 是低数据字 —— 编码器里 `w0_dst_rz` 一律写 RZ 会把那半个数据
   抹成 0（第一个 bug，e2e 上表现为「少了一半」）。
2. **两个方向同一条约定**：`shf.l` 与 `shf.r` 都是 {b 高、a 低}
   （`.l` 取左移的高半、`.r` 取右移的低半）—— **没有**「.r 反过来」那回事。
   我按直觉先换过位，e2e 立刻红。
3. **oracle 要挑 ptxas 不折的写法**：位移量 4 这种小常量，ptxas 会把 SHF 换成 `LEA.HI`；
   要拿 ptxas 当真值对照就得用位移量 7 或寄存器（`min_prmt.ptx` 用的是 7）。
