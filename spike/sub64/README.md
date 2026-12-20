# 64 位减法 `sub.s64`：低半 `-Rb`、高半 `~Rb`（**同一个位**）

**已实现**（2026-12-21）：`emit_sub_64` 把 `sub.s64` / `sub.u64` 拆成两条，
与 `add.s64` **共用**进位谓词 P6（`kCarryPred`）。

## 跑法

```bash
sh probe.sh                       # 只看 uniform 数据通路那两对 UIADD3
sh probe.sh ../../../hacc/build/tests/e2e_ptr_diff.ptx   # 加看真 artifact 的 IADD3
```

输出快照：[`sub64.sass.txt`](sub64.sass.txt)。

## ptxas (sm_80) 的形态

```
IADD3   R15, P1, RZ, -c[0x0][0x180], RZ      ; 低半：第三源**取反**（= 借位）
IADD3.X R17, RZ,     ~R11, RZ, P1, !PT       ; 高半：第三源**按位非**
UIADD3 UR4, UP1, UR4, -0x64, URZ             ; 立即数形态：常数在编译期就取负
UIADD3.X UR5, UR5, -0x1, URZ, UP1, !UPT      ; 高半的立即数 = ~(imm 的高半 = 0) = -1
```

- 低半 `IADD3 Rd, Pn, Ra, -Rb, RZ`：`-Rb` → w1 的 bit31（`kNegateBit`）。
- 高半 `IADD3.X Rd, Ra, ~Rb, RZ, Pn, !PT`：`~Rb` → **同一个** w1 bit31！
  两条只差「有没有 .X / 进位」，**没有**另一个位。
  （实测：把它写成 `-Rb` 或 `~Rb`，字节一样；文本照 nvdisasm 写 `~`。）
- 立即数：ptxas 不在指令里放「取负」位，而是**编译期**把常数换成负值：
  低半 `-0x64`（= `0 - imm`）、高半 `-0x1`（= `~0`）。ctxas 照做：
  `lo.imm = 0 - imm`、`hi.imm = 0xFFFFFFFF`。
  ⚠️ 高半写 `~imm`（= 0xFFFFFF9C）是**错的** —— 立即数的高半是 0，它的按位非是 0xFFFFFFFF。

## 顺带修掉的一个静默错值

`reg_word1` 里没有加修饰位 → 以前 **寄存器源**的 `sub.s32` 编出来是 `IADD3 d, a, b, RZ`
（= 加法）。现在 `reg_word1` 也置 bit31。parsers 侧 `-R` / `~R` 前缀（`strip_source_modifier`）
两边（`find_source` 与 `parse_second_source`）都认，`emit-text` round-trip 也通了
（`lower` 早就能打出 `-R5`，但 `emit-text` 之前解析不了）。

## 判据

- golden：`tests/golden/sass/iadd3_sub.txt`（两行，ptxas 实测）。
- 单测：`test_lower` 的 `check_sub64`（低半有 `-R`、高半有 `~R`、都写 P6、目的成对）。
- 真机：`u32_sub64_e2e` —— `(o + 8) - 8 == o` → `out[0] = 42`。
- 反向验证：`lo.negate = false` → 单测 `saw_lo` 红 + 真机 `sync 失败（非法地址/越界）` → 回滚绿。
  （注意：`not_b` ↔ `negate` 的互换**不是**有效注入 —— 两者是同一个位，字节一样。）

## 覆盖率

46 → **47 / 86**：`e2e_pointer_address_space` 通了。同批另外两个（`e2e_ptr_diff` /
`ptr_diff`）下一站是 `shr.u64`（64 位右移要 SHF 的 funnel 型，还没做）。
