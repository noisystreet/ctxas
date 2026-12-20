# FSETP（`setp.{eq,ne,lt,le,gt,ge}.f32`）：位域、比较码、opcode

浮点比较是 **FSETP**，不是 ISETP —— 以前把它按整数编（`ISETP.GT.U32` 比**位模式**，
`-1.0f > 0.0f` 会成真）是**静默错值**（2026-12-21 修掉）。

## 跑法

```bash
sh probe.sh        # → fsetp-sass.txt
```

## 字段结论（sm_80 实测）

| 形态 | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `FSETP.GT.AND P0, PT, R0, R3, PT` | `0x0000720b` | `0x00000003` | `0x03f04000` |
| `FSETP.NE.AND P1, PT, R0, R3, PT` | `0x0000720b` | `0x00000003` | `0x03f25000` |
| `FSETP.GT.AND P4, PT, R0, 0x4b000000, PT` | `0x0000780b` | `0x4b000000` | `0x03f84000` |
| `FSETP.GE.AND P3, PT, R0, c[0x0][0x16c], PT` | `0x00007a0b` | `0x00005b00` | `0x03f66000` |
| `FSETP.GEU.AND P1, PT, R0, c[0x0][0x16c], PT` | `0x00007a0b` | `0x00005b00` | `0x03f2e000` |

- opcode：reg **0x720b** / imm **0x780b** / 常量 bank **0x7a0b**。
- **与 ISETP 同一位域**：目标谓词 `dst << 17`、合并谓词 `<< 23`、`w0.byte3` = Ra。
- 差别两处：① 比较码是 **4 位**（bit12..15）；② **没有** ISETP 那个 `0x70` 的 U32/S32 尾
  （骨架 `0x03f00000`，ISETP 是 `0x03f00070`）。
- 比较码（nvdisasm 名字 → 值）：`GT 4` / `NE 5` / `GE 6` / `GTU 12` / `NEU 13` / `GEU 14`；
  0..7 与 ISETP 那套相同（F,LT,EQ,LE,GT,NE,GE,T），8..15 是**无序**档。

## 语义（PTX ↔ SASS）

- PTX 的 `setp.{eq,ne,lt,le,gt,ge}.f32` 是**有序**比较（NaN → 假）→ 直接对上 0..7，
  ctxas **原样用同一个码**，不取反谓词。
- ptxas 有时会反过来用：`setp.eq.f32` → `FSETP.NEU` + 用的时候取反谓词；`setp.lt.f32` → `GEU`。
  两种写法语义一样，别拿 ptxas 发的是哪个码当结论。
- `setp.neu.f32`（无序）语料里没有 → ctxas 不认。

## 坑

谓词必须**用掉**（`selp`），否则 ptxas 把 `setp` 整条删掉，探针输出是空的（第一版就空了）。
