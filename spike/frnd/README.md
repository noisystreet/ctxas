# FRND（`cvt.{rzi|rmi|rpi|rni}.f32.f32`）：真字节与字段

`cvt.r*i.f32.f32`（f32 → f32 舍入）是 `e2e_round_fma` 的前段阻塞。

## 跑法

```bash
sh probe.sh        # → frnd-sass.txt
```

## 字段结论（sm_80 实测）

| 形态 | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `FRND.TRUNC R5, R0` | `0x00057307` | `0x00000000` | `0x0020d000` |
| `FRND R7, R0`（rni） | `0x00077307` | `0x00000000` | `0x00201000` |
| `FRND.FLOOR R9, R0` | `0x00097307` | `0x00000000` | `0x00205000` |
| `FRND.CEIL R11, R0` | `0x000b7307` | `0x00000000` | `0x00209000` |

- 与 F2I / I2F **同一个形状**：`Rd` = w0.byte2、**源在 w1**（`src2_reg`）、w0.byte3 恒 0。
- `w2 = 0x00201000 | (舍入 << 14)`（rn=0 / rm=1 / rp=2 / rz=3）—— 比 F2I 少「有符号」那一位
  （F2I 是 `0x00203000 | (signed ? 0x100 : 0)`）。
- 文本与 nvdisasm 同形：`FRND.TRUNC` / `.FLOOR` / `.CEIL`，rni 打印成裸 `FRND`。

## 坑

源要**算出来**（`add.f32` 的结果）—— 直接读参数 ptxas 会折成常量 bank，看不到 `0x7307` 那档。
