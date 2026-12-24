# `cp.async.*` → `LDGSTS` / `LDGDEPBAR` / `DEPBAR`（2026-12-25 实测）

hacc 的真产物 `e2e_cp_async.ptx` 里有 `cp.async.ca.shared.global [d], [s], 16|8|4`、
`cp.async.commit_group`、`cp.async.wait_group 0`。用 ptxas 当 oracle：

```
cp.async.ca.shared.global [%rd7], [%rd8], 16   → LDGSTS.E.128 [R23], [R14.64]
                                               → LDGSTS.E.64  [R9],  [R10.64]
                                               → LDGSTS.E     [R21+0x300], [R12.64]
cp.async.commit_group                          → LDGDEPBAR
cp.async.wait_group N                          → DEPBAR.LE SB0, N
```

## 字段

- **`LDGSTS` 0x7fae**：`w0 = opcode | 共享地址<<16 | global 地址<<24`（**byte2 = 共享**、byte3 = global）；
  `w1 = 共享偏移 << 12`（实测 `LDGSTS.E [R21+0x300], …` → `w1 = 0x00300000`）；
  `w2 = 0x0b921844 + 宽度码`（4→0、8→0x200、16→0x400）`− (cg ? 0x20000 : 0)`（`.cg` → `BYPASS`）。
- **`LDGDEPBAR` 0x79af**：w1/w2 = 0。
- **`DEPBAR.LE SB0, N` 0x791a**：`w1 = 0x8000 | N<<6`（N=0/1/2 → 0x8000/0x8040/0x8080）。

`w2` 的三档实测：`.E` 0x0b921844 / `.E.64` 0x0b921a44 / `.E.128` 0x0b921c44 / `.E.BYPASS.128` 0x0b901c44。

它是**异步**的：写共享内存、不写寄存器 → 不进 scoreboard；等候靠 PTX 里那两条显式指令。

## 真机语义对照（`cmp_cp_async.py`）

同一份 `e2e_cp_async.ptx` 走 ctxas 与 ptxas，输出缓冲 128 字**逐字一致**。
（跑法：`export PATH=/usr/local/cuda/bin:$PATH; python3 cmp_cp_async.py`；
stub 里得带 `.shared` —— 前面 `LDGSTS` 要写它。）

## ⚠️ 顺带订正的一个既有 bug：shared 访存的 `.X4` 缩放

第一次跑真机是 **CUDA 700（非法地址）**，compute-sanitizer 指到 `LDS [Rx.X4]`：

- `spike/sass-shared/` 当年量到的是 ptxas 的 **`[Ra.X4]`** 形态 —— 那档寄存器里放的是
  **字索引**（字节 = R×4），w2 = `0x00004800`（`0x4000` = 缩放位）；
- 而 ctxas 的 lowering 一直往寄存器里放**字节偏移**（`mov.u64 %rd, <shared符号>` 给字节、
  `add.s64` 也是字节）→ 一配就 4 倍化。
- 所以 `min_shared` 这类「偏移恒为 0」的用例永远碰不到（0×4 还是 0），一旦 shared 地址
  由寄存器算出来（本产物 `tid*16`）就越界。

**订正**：`w2_mem_shared` 去掉 `0x4000` → `w2 = 宽度码`（ptxas 的字节寻址档：
`STS [0x8], R0` → 0x800、`STS.64` → 0xa00、`LDS R16, [R9]` → 0x800）。
这条也解释了为什么之前所有共享内存 e2e 都是「偏移 0」的用例。
