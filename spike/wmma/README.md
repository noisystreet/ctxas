# `wmma.*`：**不是一条指令** —— 三个形态各自的落地方式（2026-12-24 实测）

`wmma` 是缺口表里「只差它 → +3」的头号项（**7 产物 / 32 处 / 首错 4**）。
本轮**只做探针**（没写实现）：结论是它比「加一条指令」大得多，得单独一轮。

## 跑法

```bash
sh probe.sh        # → wmma-sass.txt
```

## 结论

### 1. `wmma.mma` → **两条 `HMMA.16816.F32`**（不是一条）

`wmma.mma.sync.aligned.row.col.m16n16k16.f32.f32 {d0..d7}, {a0..a7}, {b0..b7}, {c0..c7}`
（hacc 的 `e2e_wmma.ptx`）落在 **2 条** HMMA 上：

| SASS | w0 | w1 | w2 |
| --- | --- | --- | --- |
| `HMMA.16816.F32 R8, R12, R20, R8` | `0x0c08723c` | `0x00000014` | `0x00001808` |
| `HMMA.16816.F32 R4, R12, R16, R4` | `0x0c04723c` | `0x00000010` | `0x00001804` |

字段很好读：**w0 = opcode 0x723c | dst<<16 | Ra<<24、w1 = Rb、w2 = 0x1800 | Rc**
（w2 的 0x1800 是 `.16816.F32` 的形态位；Rc 在低字节）。
每个操作数都是**连续的 4 个寄存器**（`R8` = R8..R11 …）—— 这是最硬的一条约束（见 §4）。

⚠️ **未解**：8 个寄存器一组（`{a0..a7}` 等）怎样分成两条 HMMA 的 4 寄存器组，
**本轮没把它钉死**。两次 HMMA 的 `Ra` 都是 `R12`（同一个组）→ 说明 A 的 8 个寄存器里
有 4 个是「重复」的（PTX 的 wmma f16 fragment 布局本来就带重复），但**哪 4 个**没验出来。
（用 ptxas -O0 试过一版 `p_mma3.ptx`：32 个源头寄存器各自从内存读、8 个 D 全写回，
两条 HMMA 才都保住了；但 ptxas 的寄存器分配不可控，从 SASS 反推映射没走通。）

### 2. `wmma.load` / `wmma.store` **不是 LDSM** —— 是**按 lane 展开**的普通访存

- `--opt-level=0` 与默认 `-O3` **都没有 `LDSM` / `STSM`**（`probe.sh` 的 ③ 是整份指令直方图）。
- `wmma.load.a ... .row.m16n16k16.f16 {r1..r8}, [%rd]` 展开成**一串 lane 相关的地址计算 +
  4 条 `LD.E`**（f32 的 `wmma.load.c` 是 4 条 `LD.E.64`）；`wmma.store.d` 是 4 条 `ST.E.64`。
- `-O3` 的形态（`wmma-sass.txt` ②）：`S2R SR_LANEID` → `LOP3 (lane & 3)` →
  `SHF.R (lane >> 2)` → `IMAD.WIDE (lane>>2)*8 + (lane&3)` → `LEA/LEA.HI.X` 加到参数指针上 →
  4 条 `LD.E`（偏移 `+0 / +0x10 / +0x100 / +0x110`）。**f16 A 的 8 个寄存器只用了 4 个**
  （另 4 个是重复，同 §1 的疑点）。
- 也就是说 `wmma.load/store` 要**自己复现这套 lane 地址数学**（row/col × f16/f32 各一套），
  而且它依赖 `SR_LANEID`（ctxas 有 `S2R`）与 `LEA`（**ctxas 还没有 `LEA`**）。

### 3. `.sync.aligned` → 前面有一条 `WARPSYNC 0xffffffff`

`WARPSYNC 0xffffffff`（w0 低半 `0x7948`、w1 = `0xffffffff`、w2 = `0x03800000` 骨架）——
`sass` 侧是新的 opcode；`ptxas -O0` 在**每个** wmma 语句前都发一条。

### 4. 三处**结构性**前置（都不在本轮范围）

1. **分配器要能给「4 个连续且对齐」的寄存器组**（HMMA 的每个操作数）。现在只保证
   64 位成对（`find_free_run(width=2)`）；4 连号要 `width=4` + 4 对齐。
2. **PTX 侧的向量操作数**：`wmma` 的实参是 `{%r1, %r2, …}`（8 个寄存器一组），
   而 mma 那条**还跨 4 行**（`{…},\n {…},\n …`）。ctxas 的 `statement` 切分与
   `instruction_operands` 能不能直接吃（`{...}` 里的逗号不算分隔符，R4 的注释说可以）
   —— **没测**。
3. **`LEA` / `LEA.HI.X`**（load/store 展开要用）：ctxas 现在没有这条指令（`LEA R10, P1, R2,
   c[0x0][0x168], 0x2`，也是 4 操作数 + 谓词）。

## 结论落在哪（**下一轮实现清单**）

按依赖排（先做不依赖 lane 数学的）：

1. `wmma.mma` → 2× `HMMA.16816.F32`：`Op::Hmma = 0x723c`、w2 = `0x1800 | Rc`、
   `format_hmma` / `parse_hmma`；**分配器 4 连号组** + lower 的向量操作数解析。
   → 先把 §1 那个「8 组怎么分两组 4」的映射**用 e2e 钉死**（造 16×16×16 的已知矩阵，与
   手算比对 —— 或与 ptxas 的产物逐字节比）。
2. `WARPSYNC`（每语句一条，w1 = 0xffffffff）。
3. `wmma.load/store` 的 lane 展开（4 类 layout × f16/f32）+ 补 `LEA`/`LEA.HI.X`。
   → 这一步才是「真的把 3 个产物做通」。

## 未验项

- **fragment → HMMA 操作数组**的映射（§1 末尾）—— 最大的未知，必须先定。
- `wmma.load/store` 的 4 类 layout（a.row / b.col / c.row / d.row）各自的确切偏移与
  `LD.E` 宽度（f16 4 条 `LD.E` / f32 4 条 `LD.E.64`：这里只看了 e2e_wmma 这一份）。
- `wmma.load.a` 的 f16 为什么只发 4 条 `LD.E`（8 个寄存器）→ 与 §1 的重复布局同源，未验。
- `wmma.mma` 的其它数据类型（`.f16.f16` 累加等）—— hacc 只产 `.f32.f32`。
- `LDSM/STSM` 这条路：**ptxas 自己都不发**，所以本轮不打算走（真要做，得先说明它为什么
  能替代 ptxas 的展开）。

## 2026-12-25：映射钉死了 + `wmma.mma` 已落地

**8 个寄存器怎么分成两组 4**（上一轮的「最大未知」）已用 `p_map.ptx` 的 -O0 寄存器流读出：

| 片段 | 用途 |
| --- | --- |
| A（8 个）| **只用 a0..a3**（HMMA 的 Ra 是同一个 4 连号组；a4..a7 是重复值，ptxas 也把它们 DCE）|
| B（8 个）| 第一条用 **b0,b1**、第二条用 **b2,b3**（2 连号组）|
| C/D（8 个）| 第一条 c0..c3 → d0..d3、第二条 c4..c7 → d4..d7（4 连号组）|

→ 所以一条 `wmma.mma` = `WARPSYNC 0xffffffff` + `HMMA d0,a0,b0,c0` + `HMMA d4,a0,b2,c4`。

**语义核对（真机）**：`cmp_sem.py` 把同一份 PTX（`wmma_sem.ptx`：24 个 `mov.u32` 喂片段，
`%tid.x` 选每线程 8 字的输出槽）分别走 ctxas 与 ptxas --opt-level=0，两个 cubin 在 `sm_89`
上跑出来的 **32 线程 × 8 字 = 256 字逐字相同**（`一致`）。这是这套映射的**数值断言**。
（跑法：`export PATH=/usr/local/cuda/bin:$PATH; python3 cmp_sem.py`；容器是一份 64 次
`#pragma unroll` 的算术链，只为把 `.text.k` 撑到 208 条给 `rebuild-cubin --text` 腾地方。）

**落地了的**（本轮代码）：

- `Op::Hmma = 0x723c` / `Op::Warpsync = 0x7948` 的编解码 + `tests/golden/sass/wmma.txt`（5 行）；
- `src/codegen/lower_wmma.cpp`：`wmma.mma…m16n16k16.f32.f32` → WARPSYNC + 2 条 HMMA；
- **分配器的「组」**（`groups_` / `reserve_groups`）：HMMA 的操作数要**连号 + 对齐**段，
  先整段占号（保守：整段从函数头占到尾，不做时间复用）；
- `tests/unit/test_lower.cpp::check_wmma`：两条 HMMA 的组号 4 对齐 / A 两条共组 / B、C 分组；
- `make check` 74/74 不降。

**还没做**（下一轮，也是「3 个产物真做通」的那一步）：

- `wmma.load` / `wmma.store` 的 **lane 展开**（4 类 layout × f16/f32）+ `LEA` / `LEA.HI.X`；
- 因此覆盖率**没动**（仍 60/86）—— 产物卡在 `wmma.load.a` 上，不在 mma。

## 2026-12-25 下半：`wmma.load` / `wmma.store` 落地（覆盖率 60 → 63 / 86）

探针：`ld_a.ptx` / `ld_b.ptx` / `ld_c.ptx` / `st_d.ptx`（各一条 wmma 访存语句，ptxas
`-arch=sm_89`）。三种形态统一成「**lane 地址 + 4 个子块**」：

```
addr = base + ((lane>>2)*8 + (lane&3)) * stride        # f16 stride=4、f32 stride=8
  S2R SR_LANEID → LOP3 (&3) → SHF.R (>>2) → IMAD (×8 + 另一支) → IMAD.WIDE.U32 (×stride + base)
```

| 形态 | 4 个子块的偏移 | 指令 |
| --- | --- | --- |
| `a.row f16` | 0 / 0x100 / 0x10 / 0x110 | 4 × `LD.E`，**后 4 个寄存器 = 前 4 个的重复** |
| `b.col f16` | 0 / 0x10 / 0x100 / 0x110 | 4 × `LD.E`（同样重复） |
| `c.row f32` | 0 / 0x200 / 0x20 / 0x220 | 4 × `LD.E.64`（成对） |
| `d.row f32` | 同 c | 4 × `ST.E.64`（成对） |

**与 ptxas 不同的地方（语义等价，不改判定）**：ptxas 用 `LEA` / `LEA.HI.X` 把偏移加到
参数指针上；我们换成 **`IMAD.WIDE.U32`（第三源 Rc = base 那对寄存器）** —— 少两条指令，
而且不用新造 `LEA` 编码。代价：`IMAD.WIDE` 得支持非 RZ 的 Rc（w2 低字节，实测 0x078e0002）。

**新增的编码**（`tests/golden/sass/wmma.txt` 后 10 行，字节对 ptxas -hex）：

- `LD.E.64` w2 = 0x0c101b00（u32 的 0x0c101900 | 0x200）、`ST.E.64` w2 = 0x0c101b04；
- `IMAD.WIDE.U32 Rd, Ra, imm, Rc`：Rc 在 w2 低字节；
- `S2R Rd, SR_LANEID`（SR 编号 0）+ lower 的 `%laneid` 表项。

**分配器**：`note_group` 做了**合并/去重** —— f32 的成对 2 连号（`c0,c1` 之类）会先被
`wmma.load.c` 记下，随后 HMMA 的 4 连号组把它们吞掉；不合并就会两个组各自占号、互相踩。

**真机语义对照**（`cmp_wmma_prod.py`）：hacc 的**真产物** `e2e_wmma.ptx`（load a/b/c + mma +
store d，4 个 u64 参数）走 ctxas 与 ptxas，16×16 的 D（256 字）**逐字一致**。
（`rebuild-cubin` 要求 `.text` 同尺寸 → 用一个 80 条 `add` 的 stub、`ptxas --opt-level=0` 撑到
112 条，`--regcount=64`。）
