# 第 1 步小件批：`neg.s32` / `not.b32` / `popc` / `clz` / `brev`（+ `mul.lo.s64` 的坏消息）

`lower` 缺口表里这几条都是「单条指令 / 形态」的小件，一起量的。语料形态来自 hacc 真产物
（`e2e_int_builtins.ptx` 的 `not.b32` / `popc.b32` / `clz.b32` / `brev.b32`，
`e2e_atomics.ptx` 的 `neg.s32 temp, %r12`）。

## 跑法

```bash
sh probe.sh        # → misc-sass.txt（ptxas --opt-level=0 -arch=sm_80）
```

⚠️ 用 `--opt-level=0`：-O3 会把参数放进 uniform register（`UIMAD` / `ULDC`），
看不到「一条普通寄存器指令」的形态。

## 结论（sm_80 实测）

### 1. `popc.b32` → `POPC`、`brev.b32` → `BREV`、`clz.b32` 的第一条 → `FLO.U32`

三者同形：**w0 = opcode | dst<<16（byte3 恒 0）、w1 = 源（寄存器）、w2 = 0**
（`FLO.U32` 的 w2 是 **0x000e0000**）。

| SASS | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `POPC R8, R6` | `0x00087309` | `0x00000006` | `0x00000000` |
| `BREV R7, R1` | `0x00077301` | `0x00000001` | `0x00000000` |
| `FLO.U32 R6, R1` | `0x00067300` | `0x00000001` | `0x000e0000` |

### 2. `clz.b32` **不是一条指令** —— `FLO.U32` + `IADD3 Rd, -Rd, 0x1f, RZ`

`clz = 31 − flo`。第二条的「**第一源取负**」是 **w2 的 bit8（0x100）**：

| SASS | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `IADD3 R6, -R6, 0x1f, RZ` | `0x06067810` | `0x0000001f` | `0x07ffe1ff` |

⚠️ 与 `sub.s64` 的「**第三源取负**（w1 的 bit31）」**不是同一位**（见下条）。
实现：`Insn::iadd3_neg_a`（encode 的 `iadd3_word2` 加 0x100；文本 `-Ra`；parse 认 `-Ra`）。

### 3. `neg.s32` → `IADD3 Rd, RZ, -Rs, RZ`（**复用现有编码**）

| SASS | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `IADD3 R12, RZ, -R1, RZ` | `0xff0c7210` | `0x80000001` | `0x07ffe0ff` |

w1 的 bit31 = 第三源取负（与 `sub` 的 `-Rb` 同一位）。→ 就是已有的 `Iadd3` + `negate`。

### 4. `not.b32` → `LOP3.LUT Rd, RZ, Rs, RZ, 0x33, !PT`（**复用现有编码**）

| SASS | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `LOP3.LUT R9, RZ, R1, RZ, 0x33, !PT` | `0xff097212` | `0x00000001` | `0x078e33ff` |

**LUT = 0x33** 就是按位非（Ra = RZ）。→ 就是已有的 `Lop3` + `lut = 0x33`。

### 5. 坏消息：`mul.lo.s64` **是一串指令**（本轮不做）

ptxas -O0 把 `mul.lo.s64 %rd3, %rd1, %rd2` 展开成 **3 条 `IMAD.WIDE.U32`（含 `.X` 带进位）
+ `IADD3` / `IADD3.X`**（大约 6 条，见 `misc-sass.txt` 的 `IMAD.WIDE.U32 …` 段）。
- 它不是「加一条指令」就能做的事 —— 要一套 64 位乘法的展开（lo×lo、hi×lo、lo×hi 三项相加，
  还要进位谓词 P0/P1）。
- **本轮没做**；`rec_check.ptx`（唯一只差它的产物）继续卡着。

## 结论落在哪（**2026-12-24 已落地**）

- `Op::Popc = 0x7309` / `Op::Brev = 0x7301` / `Op::Flo = 0x7300`（都在 `instruction.hpp`）。
- encode：`w0_dst_only` 覆盖三个（dst 在 byte2、byte3 恒 0）；`w2_zero`（popc/brev）/
  **`w2_flo`**（0x000e0000）；`format_bitop`（`POPC Rd, Rs` / `BREV Rd, Rs` / `FLO.U32 Rd, Rs`）。
- parse：`parse_unary_w1`（dst, src → `src2_reg`），`parse_by_table` 里加了 3 个前缀。
- lower：`emit_bitop`（`popc.b32` / `brev.b32` / `clz.b32`；clz 发两条）；
  `emit_unary_logic`（`neg.s32` → Iadd3+negate、`not.b32` → Lop3+lut 0x33）。
- 另加 **裸名字寄存器**：块作用域 `.reg .s32 temp;` —— `parse_reg_decl` 认了裸名、
  `Emitter::vreg_key` 让 `reg_of` 认「**声明过**的裸名」，没声明的照旧报
  「不是合法的虚拟寄存器」。`e2e_atomics.ptx` 的 `temp` 就是它。
  ⚠️ **key 加了 `@` 前缀**（`parse_bare_reg_decl` / `vreg_key` 两处一致）：`%temp1` 的 key
  本来就是 `temp`（`split_vreg` 剥掉 `%` 与编号）→ 不加前缀 `temp#1` 会与它撞进同一张
  `regs_` / `ranges_`（静默错值）。
- ⚠️ **组合形态要拒**：`iadd3_neg_a`（§2 的 w2 bit8）只在**普通** IADD3 上量过字节；
  与进位形态（`carry_in` / `carry_out`）**合起来**没量过，而 `iadd3_word2` 的 `.X` 分支
  不看它 → 会静默丢一位。已在 `validate` 里拒：`EncodeError::BadOperandCombo`
  （`test_sass_encode: test_neg_a_combo_rejected`）。
- 判据：golden `tests/golden/sass/bits.txt`（6 行 ptxas -O0 实测）+ `test_lower: check_bits`
  （形态断言 + 裸名字寄存器）+ 真机 `u32_bits_e2e`（n=10 → 148）。
- **反向验证两次**：① 去掉 `iadd3_neg_a` 的 0x100 → golden `IADD3 R6, -R6, 0x1f, RZ` 红 **+**
  `u32_bits_e2e` 红（154 ≠ 148）；② `w2_flo` 写 0 → golden 的 `FLO.U32` 行红
  （**e2e 抓不到** —— 数值照对，所以这条只能靠 golden）。
- 覆盖率 **58 → 60**（`e2e_int_builtins`、`e2e_atomics` 通了）。

## 未验项

- `mul.lo.s64`（要 64 位乘法的展开，见 §5）—— 没做。
- `not.pred`：hacc 里也有（`e2e_warp_shfl` 等），**没做**（没量过 SASS 形态）。
- `POPC/BREV/FLO` 的 w2 是否还有别的位（只验了上面那组取值）。`FLO` 只有 `.U32` 这一形态。
- `IADD3` 的「第一源取负 + 进位」组合**没量过**（现在编码器直接拒，见「结论落在哪」）。
