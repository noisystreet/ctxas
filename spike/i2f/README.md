# I2F（`cvt.rn.f32.s32` / `cvt.rn.f32.u32`）：真字节与字段

`lower` 的头号指令类阻塞之一 —— `cvt.rn.f32.s32`（3 个产物）+ `cvt.rn.f32.u32`（2 个）。
用 **ptxas 直接汇编 PTX** 拿真字节（不让 nvcc 内联 / CSE 把被测指令折掉）。

## 跑法

```bash
sh probe.sh        # → i2f-sass.txt
```

输出快照：[`i2f-sass.txt`](i2f-sass.txt)（`probe_const.ptx` + `probe_reg.ptx` 的
`nvdisasm -c -hex`）。

## 字段结论（sm_80 实测）

| 形态 | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `I2F R2, R0`（寄存器源，s32） | `0x00027306` | `0x00000000` | `0x00201400` |
| `I2F R3, R4`（寄存器源，源 ≠ R0） | `0x00037306` | `0x00000004` | `0x00201400` |
| `I2F.U32 R3, R0` | `0x00037306` | `0x00000000` | `0x00201000` |
| `I2F R0, c[0x0][0x170]`（常量 bank 源） | `0x00007b06` | `0x00005c00` | `0x00201400` |
| `I2F.U32 R2, c[0x0][0x170]` | `0x00027b06` | `0x00005c00` | `0x00201000` |
| `I2F.RZ R3, c[0x0][0x170]` | `0x00037b06` | `0x00005c00` | `0x0020d400` |
| `I2F.RM R4, c[0x0][0x170]` | `0x00047b06` | `0x00005c00` | `0x00205400` |
| `I2F.RP R0, c[0x0][0x170]` | `0x00007b06` | `0x00005c00` | `0x00209400` |

读法：

- **w0**：低 16 位是 opcode —— **`0x7306` = 寄存器源**、`0x7b06` = 常量 bank 源；
  byte2 = 目的 `Rd`；**byte3 恒 0**。
- **w1**：**操作数在这里** —— 寄存器源的寄存器号（`I2F R3, R4` → `0x00000004`）/
  常量 bank 的偏移 `<<6`（`0x170 << 6 = 0x5c00`）。
  ⚠️ **与 IADD3 / LOP3 / SHF 相反**：那几条的第一源在 w0.byte3，这条在 w1。
  （先踩了一次：`I2F R2, R0` 时源正好是 R0、byte3 与 w1 都是 0，**分不清**；
  才有 `probe_reg.ptx` 里「源 ≠ R0」的那份样本。）
- **w2**：`0x00201000` 骨架：
  - **bit 10（0x400）= 有符号** —— 有符号 `0x00201400`、无符号 `0x00201000`；
  - **bit 14..15 = 舍入**：rn=0、rm=1（`0x4000`）、rp=2（`0x8000`）、rz=3（`0xc000`）。
- w3：调度字（ctxas 统一填 `kControlWord`，不调度）。

## 结论落在哪

- `Op::I2F = 0x7306` + `Insn::cvt_unsigned`（有符号/无符号只差 w2 的 0x400）。
- `src/sass/encode.cpp`：w0 = `opcode | dst << 16`（byte3 恒 0）、w2 按 `cvt_unsigned` 取；
  `word1` 走「第二源是寄存器」那条（`src2_reg`）。
- `src/sass/parse.cpp`：`I2F Rd, Rs` / `I2F.U32 Rd, Rs`（`parse_i2f`）。
- `src/codegen/lower.cpp`：`emit_cvt`（只认 `cvt.rn.f32.s32` / `cvt.rn.f32.u32`）。
- golden：`tests/golden/sass/i2f.txt`（两条：寄存器源，有符号 / 无符号）。

## 没做的（明确不猜）

- **常量 bank 源（`0x7b06`）**：ctxas 不做 `ld.param` → 常量 bank 的折叠，所以不发这一档。
- **`.rm` / `.rp` / `.rz` 舍入**：字段已实测（上表），但 hacc 只产 `.rn` → `lower` 层
  对别的舍入模式**明确报错**（「不支持的 cvt 形态：…」）。要开只差把 lower 的白名单放宽。
- **uniform register 源（`0x7d06`，`I2F R0, UR4`）**：ptxas 在源是「块内常量」时会走这条
  （见 `probe_reg.ptx` 的第一版：源是纯参数相加 → 被折成 `UIADD3` + `I2F R0, UR4`）。
  ctxas 没有 uniform register 路径，**未验**；当前遇不到（hacc 的 cvt 源是逐线程值）。
- **F2I（`cvt.rzi.s32.f32` 等，浮点 → 整数）**：是另一条指令（`F2I`），没测。
