# 64 位加法（`add.s64`）的 SASS 形态：低半写进位、高半用进位

**已实现**（2026-12-13）：`emit_arith_64` 把 `add.s64` / `add.u64` 拆成两条，
进位写进**保留谓词 P6**（`kCarryPred`）。

## 跑法

```bash
sh probe.sh        # → add64.sass.txt
```

## 结论（ptxas 13.x / sm_80 实测）

```
/*0050*/  IADD3   R0, P0, R0, c[0x0][0x160], RZ ;        0x00005800_00007a10  0x001fc800_07f1e0ff
/*0060*/  IADD3   R4, P1, R0, c[0x0][0x168], RZ ;        0x00005a00_00047a10  0x000fe200_07f3e0ff
/*0070*/  IMAD.X  R0, RZ, RZ, c[0x0][0x164], P0 ;        （高半用 MOV 融进去了）
/*0080*/  IADD3.X R5, R0, c[0x0][0x16c], RZ, P1, !PT ;   0x00005b00_00057a10  0x000fca00_00ffe4ff
```

- 低半：`IADD3 Rd, Pn, Ra, Rb, RZ` —— **多了一个 `Pn`（进位输出）**，在 dst 之后。
- 高半：`IADD3.X Rd+1, Ra+1, Rb+1, RZ, Pn, !PT` —— **同一个 opcode `0x7a10`**；
  `.X` 与进位输入都在 word2 里，尾部多 `Pn, !PT`。

## 位域（都已逐值验过）

| 形态 | word2 | 依据 |
| --- | --- | --- |
| 低半（进位输出 Pn） | `0x07f1e0ff \| (pred << 17)` | ptxas 样本：P0→`0x07f1e0ff`、P1→`0x07f3e0ff`、P2→`0x07f5e0ff` |
| 高半 `.X`（进位输入 Pn） | `0x007fe4ff \| (pred << 23)` | P0→`0x007fe4ff`、P1→`0x00ffe4ff`；再用「改字节让 nvdisasm 判定」扫 0..7 |

**编号 7 是 `PT`（= 不写进位）**：所以低半公式在 pred=7 时正好回到普通 IADD3 的
`0x07ffe0ff`（与既有 golden `iadd3_reg.txt` 一致）—— 这也是「7 不能当进位谓词用」的原因。
⇒ `kCarryPred = 6`，**用户谓词上限从 8 降到 6（P0..P5）**；谓词超限的诊断与
「通用寄存器超 256」分开写（前者现在是 10 个产物卡住的原因）。

## 判据

- golden：`tests/golden/sass/iadd3_carry.txt` 五行（低半三行 + `.X` 两行），逐字节对 ptxas。
- 单测：`test_lower` 的 `check_add64`（出两条、高半目的 = 低半 + 1、都用 P6）。
- 真机：`u32_add64_e2e`（`o = buf+4`、`n = -4`（0xFFFFFFFC）→ `mul.wide.s32` 造 64 位的 -4 →
  `add.s64` 得 `buf` → 写 42 到 `buf[0]`）。高半错 → 地址飞出 4GB → `sync 700`，不会静默错值。
- 反向验证：低半不写进位 / 高半用错谓词 → 单测与真机双红；回滚绿。

## 仍**没做**的 64 位形态（现在都是明确报错）

`sub.s64` / `setp.*.s64` / `st.global.f64` / `and.b64` / `shl.b64` / `shr.u64` / `mul.lo.s64` …
—— 口径是「宁可编不过，不要静默错值」。`sub.s64` 大概可以照抄加法（借位 = 取反 + 进位）；
`setp` 的 64 位比较还没看过。
