# `atom.*`（PTX 原子）→ ATOMG：真字节与字段

`atom.*` 是 `lower` 队列里**处数最多**的一类：**4 个产物 / 56 处 / 首错 4**
（首错与 `wmma` 并列第一，但 `wmma` 只有 32 处）。这四个产物是
`tests/e2e_atomic_incdec`、`tests/e2e_atomics`、`tests/e2e_atomic64`、
`spike_atomic/atomic_incdec`，语料全是 **`.global`** 空间（见 §5）。

数字与「没有 `.sem` / `.scope` 修饰」都能复核：

```bash
python3 tests/scripts/lower_gaps.py build/ctxas --exclude 'ctxas_negative_*'   # 4 / 56 / 4
grep -rhoE '^[[:space:]]*atom\.[a-z0-9_.]+' ../hacc/build --include='*.ptx' | sort -u
grep -rlE '^[[:space:]]*atom\.' ../hacc/build --include='*.ptx'   # 4 个带 .entry，3 个没有（spike）
```

## 跑法

```bash
sh probe.sh              # → atom-sass.txt（ptxas -O0 + nvdisasm）
python3 probe_flip.py    # → flip.txt（改字节，定 w2 低位字节 / w1 高位）
```

输出快照：[`atom-sass.txt`](atom-sass.txt)（三份探针逐条 ATOM/RED 的 w0..w3 + 字段解读）、
[`flip.txt`](flip.txt)（逐位翻转的 nvdisasm 结果）。

⚠️ **必须 `ptxas --opt-level=0`**：默认（-O3）会把普通的 `atom.global.add.u32` 折成
**warp 聚合**（`VOTE.ANY` / `POPC` / `SHFL` / 条件重试一长串），看不到单条 ATOMG。
`-O0` 才是「一条 PTX atom = 一条 SASS」。

三份探针：

| 文件 | 内容 |
| --- | --- |
| `probe_ops32.ptx` | 32 位族：add / inc / dec / exch / and / or / xor / min / max / cas / add.f32（**结果全部 `st.global` 回去** —— 不用就会被折成 RED） |
| `probe_ops64.ptx` | 64 位族：add.u64 / exch.b64 / and·or·xor.b64 / min·max .s64/.u64 / cas.b64 / add.f64 |
| `probe_generic.ptx` | generic 空间（**没有 `.global`**）+ 结果没人用的形态 |

## 字段结论（sm_80 实测）

### 1. 算术/逻辑族：一条 `ATOMG`，opcode **`0x79a8`**

```text
w0 = 0x79a8 | (dst << 16) | (addr_reg << 24)
w1 = 值寄存器（w1.low8）
w2 = 0x081ee1c4 | (op << 23) | (type << 9)        # op 4 位、type 3 位
w3 = 调度字（ctxas 恒填 kControlWord）
```

- `dst` = 旧值返回的寄存器（**PTX 的 `atom.*` 总有目标寄存器**，所以 ctxas 一律发 ATOMG，
  不需要 RED —— 见 §4）；
- `addr_reg` = 地址寄存器（nvdisasm 显示成 `[Ra.64]`）；
- `w2` 的位 17..19 = 目的谓词（实测恒 **7 = PT**，`0x081ee1c4` 里已含）；低位字节恒 `0xc4`。

**op（w2 的 bit23..26）**

| op | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 助记符 | ADD | MIN | MAX | INC | DEC | AND | OR | XOR | EXCH |

`atom.inc.u32 d, [a], b` / `atom.dec.u32 …` 的第三操作数 `b` 就是**值寄存器**（界 / 步长都在
同一槽），与 add 同形 —— 不需要额外字段。

**type（w2 的 bit9..11）** —— 与既有 `src_unsigned`（`0x200`）**同一套**：

| type | 0 | 1 | 2 | 3 | 5 | 6 |
| --- | --- | --- | --- | --- | --- | --- |
| 含义 | u32 / b32 | s32 | 64 位（u64 / b64） | f32 | s64 | f64 |

样例行（`atom-sass.txt` 可复核）：

| PTX | SASS | w2 |
| --- | --- | --- |
| `atom.global.add.u32 %r1,[%rd1],1` | `ATOMG.E.ADD.STRONG.GPU PT, R15, [R4.64], R15` | `0x081ee1c4` |
| `atom.global.inc.u32 %r4,[%rd1+8],100000` | `ATOMG.E.INC.…` | `0x099ee1c4` |
| `atom.global.min.s32 %r11,[%rd1+36],-5` | `ATOMG.E.MIN.S32.…` | `0x089ee3c4` |
| `atom.global.max.u32 %r14,[%rd1+48],7` | `ATOMG.E.MAX.…` | `0x091ee1c4` |
| `atom.global.add.f32 %f1,[%rd1+52],0f3FC00000` | `ATOMG.E.ADD.F32.FTZ.RN.…` | `0x081ee7c4` |
| `atom.global.add.u64 %rd4,[%rd1+8],%rd2` | `ATOMG.E.ADD.64.…` | `0x081ee5c4` |
| `atom.global.min.s64 %rd9,[%rd1+48],-1` | `ATOMG.E.MIN.S64.…` | `0x089eebc4` |
| `atom.global.add.f64 %fd1,…` | `ATOMG.E.ADD.F64.RN.…` | `0x081eedc4` |

### 2. `cas`：**另一个 opcode `0x73a9`**，且参数槽不同

```text
w0 = 0x73a9 | (dst << 16) | (addr_reg << 24)
w1 = compare 值寄存器
w2 = 0x001ee100 | (type << 9) | new_value_reg   # 新值在 w2 的**低字节**
```

| PTX | SASS | w2 |
| --- | --- | --- |
| `atom.global.cas.b32 %r16,[%rd1+60],%r1,%r2` | `ATOMG.E.CAS.STRONG.GPU PT, R19, [R16], R14, R15` | `0x001ee10f` |
| `atom.global.cas.b64 %rd14,[%rd1+88],%rd2,%rd3` | `ATOMG.E.CAS.64.… PT, R4, [R10], R4, R6` | `0x001ee506` |

（nvdisasm 把 CAS 印成 `ATOMG.E.CAS.STRONG.GPU PT, R19, [R16], R14, R15` —— 没有 `.64` 后缀、
地址也不带 `.64`。这个渲染由哪个位决定**没找到**（翻 `w2` 低位字节不动它，见 §7）；
不影响实现：照抄 ptxas 的整套字节，文本格式自定。）

### 3. **没有立即数槽** → 立即数要先 `MOV` 进一个寄存器

`-O0` 里 `atom.global.add.u32 %r2,[%rd1],1` 前面有一条 `MOV R15, 0x1`，然后
`ATOMG … PT, R15, [R4.64], R15`。ctxas 侧照做（已有的 `emit_mov_imm` 就能用）。
`cas` 的两个立即数（`atom.global.cas.b32 %r9,[%rd11],0,42`）同样各要一条 MOV。

### 4. 结果没人用 → ptxas 折成 `RED`（opcode `0x798e`）—— **我们不学**

`RED.E.ADD/AND/…` 没有 dst 字段，op 编号也是另一套
（ADD=8 / MIN=9 / MAX=10 / AND=13 / OR=14 / XOR=15，w2 低位 `0x84`）。
PTX 的 `atom.*` 语法上一定有目标寄存器，所以 ctxas **一律发 ATOMG**（结果没人用也照发），
不实现 RED。若将来要做 `red.*` 指令再回来补这张表。

### 5. generic 空间（**没有 `.global`**）**不是一条指令**

`atom.add.u64`（无 `.global`）在 ptxas 里是 `ATOM.E.ADD.64 … P0`（opcode **`0x798a`**，
谓词字段写 0 而不是 PT）+ `PLOP3` / `BSSY` / 条件分支的**重试循环**；generic 的 `inc/dec`
还出现 `ATOMS.CAST.SPIN.64`（`0x738d`）。因为 generic 指针可能落在 shared 上，
`ATOMG` 用不了。

**结论：generic 的 `atom.*` 明确报错（子集外），不做。**
证据：hacc 里出 generic atom 的只有 `build/spike_atomic/rmw.ptx`、
`spike_atomic/nvvm_generic.ptx`、`spike_atomic64/p.ptx` —— **三个都没有 `.entry`**，
本来就不在 `lower_coverage` 的分母里（86 / 真分母 85），所以「报错」不损失覆盖率。

### 6. 其它实测细节

- hacc 产物里的 `atom.global.*` **没有** `.sem`（relaxed/acquire/release）与 `.scope`
  （cta/gpu/sys）修饰 → 支持默认形态（SASS 里是 `.STRONG.GPU`）即可，其它一律报错。
- `-O0` 的 w3 恒 `0x000fc000`（stall 0、无屏障）= ctxas 的 `kControlWord`。ATOMG 的**返回值
  是变长延迟**，ctxas 现有 `stall 0 = 等到一切都就绪` 的安全网刚好盖住；但严格讲这条应当
  进 `apply_scoreboards`（`wbar` + wait 掩码）—— **本轮没测**（见未验项）。
- `tests/e2e_atomics.ptx` 里有一处操作数 **`temp` 不带 `%` 前缀**（`.reg .s32 temp;` 声明在
  块作用域里）：`atom.global.add.u32 %r13, [%rd18], temp;` → lower 侧要认这种名字，
  别按「必须以 `%` 开头」一刀切。
- 64 位形态的 dst / 地址 / 值都是**寄存器对**（`ATOMG.E.ADD.64 PT, R6, [R6.64], R2`：
  R6:R7 目的、R6:R7 地址、R2:R3 值）。仓库既有教训：64 位目的**必须偶数对齐**
  （`find_free_run` 已按宽度对齐）。

### 7. 改字节验证（[`flip.txt`](flip.txt)：逐位翻转 + nvdisasm 判定）

- **`w2` 低位字节 `0xc4`**：bit6（`0x40`）**必须为 1**（翻掉 → nvdisasm 报非法编码）；
  bit7（`0x80`）= **UR 偏移标志**（翻上 → 文本变 `[R4.64+UR4]`）；bit0..5 翻了文本不变
  （含义未定）→ 实现里**照抄 `0xc4`**。
- **`w1` 的高 24 位（bit8..31）= 地址偏移**（原值；bit31 是符号：`+-0x800000`）：
  翻 bit8 → `[R4.64+0x1]`、翻 bit12 → `+0x10` …
  → **实现可选**：`atom … [%rd+4]` 可以把偏移塞进 `w1` 高位（像 STS/STG 那样走
  `insn.imm`），省掉一条 IADD3。**但 ptxas -O0 自己走的是 IADD3**
  （`probe_ops32.ptx` 里的 `[%rd1+4]` 前就有一条 `IADD3`），这条路**没在真机验过**
  → **实现就是走这条路**：`u32_atom_off_e2e` 在真机验过（ptxas -O0 自己走 IADD3 算地址；
  我们直接用它，省一条 IADD3）。
- 翻 `w2` 低位字节**改不掉** nvdisasm 印的 `.64` 后缀（见 §2 末）—— 那个位没找到。

## 结论落在哪（**2026-12-24 已落地**）

- `Op::Atomg = 0x79a8` / `Op::AtomgCas = 0x73a9`；`Insn` 加了 `atom_op`（4 位）、
  `atom_type`（3 位）、`atom_new`（CAS 的新值）；`is_atomg()` / `has_mem_offset()` 两个谓词。
- `src/sass/encode.cpp`：`w0_atom`（`opcode | dst<<16 | addr<<24`）、`w1_atom`
  （`值 | 偏移<<8`）、`w2_atomg`（`0x081ee1c4 | op<<23 | type<<9`；CAS 走
  `0x001ee100 | type<<9 | new`）、`format_atomg`；`validate_regs` 也查 `atom_new`。
- `src/sass/parse.cpp`：`parse_atomg`（拆成 `split_dots` / `atom_op_code` / `atom_type_code` /
  `fill_atom_head` / `fill_atom_operands` 五个小函数 —— 一版写下来 CCN 26）。
- `src/codegen/lower_mem.cpp`：`emit_atom` + `atom_head` / `atom_op_of` / `atom_type_of` /
  `atom_bits` / `atom_fields` / `atom_operand` / `synth_reg`（立即数的合成临时寄存器）；
  `lower.cpp` 的 `kHeadTable` 加 `{"atom.", &Emitter::emit_atom}`、`needs_global_desc`
  也认 `atom.global`。
- **判据**：golden `tests/golden/sass/atomg.txt`（29 行 ptxas -O0 实测 + 1 行**自定约定**的
  偏移行）+ `test_lower: check_atom`（含一条负向：generic `atom.add.u64` 必须报错）+
  真机 e2e **`u32_atom_e2e`**(21) / **`u32_atom_off_e2e`**(1) / **`u32_atom_cas_e2e`**(94)。
- **反向验证两次**：① 丢掉 `w1_atom` 的偏移项 → `u32_atom_off_e2e` **红**（回滚绿）；
  ② `w2_atomg` 的 `op << 23` 改 `<< 22` → golden **19 条形态断言红**（回滚绿）。
- **`w1` 高位偏移这条路真机通过了**（`u32_atom_off_e2e`）—— 比 ptxas -O0 少一条 IADD3。
- **覆盖率 56 → 58**（`e2e_atomic_incdec` / `spike_atomic/atomic_incdec` 通了）；
  `e2e_atomics` 还差 `neg.s32` + **裸名字寄存器 `temp`**（`reg_of` 的 `split_vreg` 要求 `%`）。
- **负向用例宿主换人**：`test_lower` 那条「不支持的语句」原拿 `atom.global.add.u32` 当宿主，
  已迁到 **`membar.gl`**（刻意不做）。

### 落地前的预期（留档）

把 4 个产物里的 `atom.*` 替换成 `bar.sync 0;` 再跑 `ctxas lower` 得到的预期：

| 产物 | 替换后 | 结论 |
| --- | --- | --- |
| `tests/e2e_atomic_incdec.ptx` | rc=0 | **atom 一条就通** → +1 |
| `spike_atomic/atomic_incdec.ptx` | rc=0 | **atom 一条就通** → +1 |
| `tests/e2e_atomics.ptx` | 只剩 `neg.s32`（第 77 行，1 处） | 再补 `neg.s32` → +1 |
| `tests/e2e_atomic64.ptx` | 12 × `ld.global.u64` + 1 × `ld.global.f64` + 3 × `st.global.f64` | **不是 atom 的事**：要先有 64 位 ld/st |

实测与预期一致：`atom.*` 落地 **56 → 58/86**。

## 未验项

- ATOMG 的 **scoreboard / 等待**（返回值是变长延迟）：只有 `stall 0` 兜底，没单独量。
- `atom.shared.*`（`ATOMS.*`）形态 —— hacc 目前不产，未测。
- RED 的完整字段（op 编号测了 ADD/MIN/MAX/AND/OR/XOR 六种，`red.*` 不在语料里）。
- `.sem` / `.scope` 变体的编码差异（语料里没有 → 直接报错，不做）。
- `w2` 低位字节的 bit0..5 含义未定（翻转不改变 nvdisasm 文本）；`.64` 后缀那个位也没找到。
- `w1` 高位当偏移用（§7）**真机已验**（`u32_atom_off_e2e`）。
- 多 warp / 多 block 竞争下的正确性（真机 e2e 是单线程读写，若要做并发断言得另设计）。
