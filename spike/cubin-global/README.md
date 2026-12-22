# cubin 的全局变量区（`c[0x4]`）：spike 结论

> **状态**：2026-12-22 实测（ptxas 13.4 / `-arch=sm_80`；真机部分 sm_89）。
> 目的：把 TODO ⑥「全局符号做地址」卡在**容器层**的那套东西量出来 ——
> 上一次是「试 115 行后回滚」，这次先量清楚再动手。
> 重跑：`python3 probe.py`（段表 / 符号表 / `.nv.info` 差集，快照 `probe-output.txt`）
> + `python3 probe.py --outdir /tmp/cg` 留下 cubin，再
> `python3 run_cubin.py /tmp/cg/g1_u32.cubin [--patch bank=4|initzero|norel]`（真机判据）。

样本：`probe.py` 里的 5 个变体，每个只差一处 —— `noglobal`（对照）/ `g1_u32`（一个带初值的
`.global`）/ `g2_u32_u64`（两个、对齐不同）/ `g_uninit`（不带初值）/ `const_f32`（`.const`）。
附带把 hacc 的真实产物 `hacc/build/spike_atomic/atomic_incdec.ptx`（4 个全局）拿来交叉验证。

## 1. 有全局变量时，cubin 多出 4 个段

| 段 | type | flags | align | 内容 |
| --- | --- | --- | --- | --- |
| `.nv.constant4` | PROGBITS(1) | `0x2` | 8 | **每个全局符号 8 字节的地址槽**，初值全 0；**按声明顺序**排（`g_a`→0x0、`g_b`→0x8） |
| `.rel.nv.constant4` | REL(9) | `0x40` | 8 | entsize 16，`sh_link`=符号表、`sh_info`=`.nv.constant4` 的段索引；每条 = `r_offset`=槽偏移、`r_info` = `sym << 32 \| 2` |
| `.nv.global.init` | PROGBITS | `0x3` | 符号最大 align | **带初值**的全局变量的初值字节（`g1_u32` → `64 00 00 00`） |
| `.nv.global` | **NOBITS(8)** | `0x3` | 同上 | **不带初值**的那些（`g_uninit`）；`atomic_incdec` 是 `.nv.global.init`(4) + `.nv.global`(12) **两个都在** |

`.const` 变量（`ld.const.f32 [c_scale]`）走的是另一条路：`.nv.constant3`（PROGBITS，flags `0x2`，
size=数据大小），**没有重定位** —— 常量是按编译期已知的偏移直接读。

## 2. 符号表：每个全局符号一条 `OBJECT GLOBAL`

- 新段各有一个 SECTION 符号（LOCAL、`st_shndx` = 段索引）—— 与既有段一样；
- 每个全局变量一条 `OBJECT GLOBAL`：`st_shndx` = 所在段（`.nv.global.init` 或 `.nv.global`），
  `st_value` = **段内偏移**（`g_b` → 0、`g_a` → 8），`st_size` = 字节数；
- `.symtab.sh_info`（第一个非 LOCAL 的下标）照旧 = LOCAL 条数 + 1（无全局 8 → 有全局 10）。

## 3. `.nv.info`（模块级）三条属性 = `symtab.sh_info`

`0x2f` / `0x11` / `0x12` 的 payload 从 **8 → 10**，恰好等于 `sh_info`。
⚠️ ctxas 的 rebuild 流程把 `.nv.info` 当 droppable 段（置 SHT_NULL）而现有 e2e 全过 →
**驱动不依赖它**；但「从零生成」时这三条要跟着 `sh_info` 写。

## 4. `.nv.info.<k>` 只变两处，且**驱动都不看**

| 属性 | 无全局 | 有全局 | 真机判据 |
| --- | --- | --- | --- |
| `0x0a`（PARAM_CBANK）的 **bank** 字段 | 4 | **6**（`.const` 是 5；`atomic_incdec` 四个全局是 7） | 把 bank 改成 `0 / 4 / 7 / 255` → **结果一样（100）**，驱动不看这个字段 |
| `0x1c` | 0x50 | 0x90 | 既有结论：ctxas 写死 16，驱动不看 |

→ 实现里**可以继续写 4**，但注释要写明「这是实测的巧合，不是规则」。

## 5. 真机上哪两件事**必须**做

| 处置 | 结果 |
| --- | --- |
| 把 `.rel.nv.constant4` 的 `sh_size` 置 0 | `cuCtxSynchronize` → **rc=700**（非法地址）：c[0x4] 里的地址是**重定位**填的，不是我们填 |
| 把 `.nv.global.init` 的字节清零 | `g1_u32` 的结果 100 → **0**：初值真的生效 |
| 改 bank（0/4/7/255）/ 改 `0x1c` | 无影响（见 §4） |

另一个好消息：**段内偏移与符号顺序是 ptxas 的自由选择**（`g2` 里 `g_b` 在 0、`g_a` 在 8 —— 是按
对齐排的，不是声明序）→ 我们自己定布局就行，只要 `st_value` 与 `.rel` 的槽一致。

## 6. SASS 侧：编码器要加一个 bank 字段

`mov.u64 %rd, g_counter` 编成（`nvdisasm -c global.cubin`）：

```
MOV R2, c[0x4][0x0] ;                     w0=0x00027a02  w1=0x01000000
IMAD.MOV.U32 R3, RZ, RZ, c[0x4][0x4] ;    w0=0xff037624  w1=0x01000100
```

- **opcode 与 `c[0x0]` 那一档相同**（`MOV Rd, c[0x0][0x160]` 也是 `0x7a02`），差别只在
  **w1 的 bank 字节（bit 24..31）：`c[0x4]` = 1，`c[0x0]` = 0**；
- 偏移仍是 `<< 6`（`0x4 << 6 = 0x100` ✓，`0x160 << 6 = 0x5800` ✓）；
- 64 位地址拆两半：低半 `MOV`（`0x7a02`）、高半 `IMAD.MOV.U32`（`0x7624`），**同一个 bank 字节**。

→ `Insn` 需要加 `const_bank`（现在 0 隐含；`word = imm << kConstShift` 那两处各加一位）。

## 7. 据此的实现清单（下一轮）

1. **容器**：`build_globals(symbols)` → `.nv.constant4` + `.rel.nv.constant4` + `.nv.global` / `.nv.global.init`，
   外加 symtab 的 SECTION 符号与 `OBJECT GLOBAL` 符号；
2. **编码**：`Insn::const_bank` + `word1_for` 的两处；
3. **lower**：`mov.u64 %rd, <global 符号>` → 两条（低/高半）；`ld.global [g_sym]` / `st.global [g_sym]`
   （符号直接做地址）走同一条地址装载；
4. **判据**：golden 字节行（`MOV … c[0x4][0x0]` / `c[0x4][0x4]`）+ `test_lower` 形态断言 +
   **真机 e2e**（`out[0] = g_cnt`，初值 100）+ 反向验证（bank 字段写 0 → 形态红）。

## 7.5 落地时（2026-12-22）踩到的三条

1. **`c[0x4]` 是「文本」，w1 里的 bank 字节是 1** —— 别把 `4` 直接写进 w1，也别把 `1` 当文本打。
   `Insn::const_bank` 存**文本的 N**（0 / 4），`encode.cpp: const_bank_field()` 映射成 w1 字节。
2. **有全局变量时不能把那几个「可丢段」丢成 SHT_NULL**（`.nv.info` / `.debug_frame` /
   `.nv.callgraph` / `.rel.debug_frame`）：丢了 `cuModuleLoadData` 报 **200**；**无全局变量时
   同样的丢法照常 load（rc=0）**。逐项试过：单丢一个不行的是 `.nv.callgraph`（占位后 200）、
   四个一起丢也是 200；保留它们（= `--keep-debug`）就 0。**根因未查** → 现在 `--globals` 时
   一律不丢（`main.cpp: keep = opts.keep_debug || !opts.globals.empty()`）。
3. **bank 字段的位域订正（2026-12-22 下午）**：它其实是 w1 的 **bit22..25、值就是 bank 原值**。
   早先记的「bit24..31，`c[0x4]` → 1」只看到了半截（`1<<24 == 4<<22`）。证据：ptxas 的
   `FMUL R5, R0, c[0x3][0x0]` w1 = **0x00c00000** = `3 << 22`（同一条产品 `e2e_const_mem`）。
   `.const` 走 **`.nv.constant3`**（PROGBITS，flags 0x2），**没有重定位**（数据直接在段里，
   `OBJECT GLOBAL` 符号指向它）。
4. **`rebuild-cubin --globals=name:size:align[:init],…`** 是入口（段由 `cubin/globals.cpp` 合成，
   `writer.cpp: rebuild_symbols` 加 `OBJECT GLOBAL` 符号并回填 `.rel.nv.constant4` 的下标）。
   真机判据：`u32_global_e2e`（`out[0] = g_counter + 1` = 101，容器里**没有**全局变量）。

## 8. 未验 / 记在这

- `.nv.global` 与 `.nv.global.init` **同时**存在时，驱动是否按符号 `st_value` 分别分配 —— 只验了
  「两个段都能在 ptxas 产物里共存且能跑」（`atomic_incdec`），**我们自己拼的那份**没跑过。
- `.const`（`.nv.constant3`）只需 4 字节数据 + 符号，**没有重定位** —— 从样本看是这样，未上机验。
- 全局变量**大于一个 32 位槽** / 数组 / 多符号混排下的 `.nv.constant4` 槽顺序规则：样本只覆盖
  1–4 个标量；**「按声明顺序」是我们自己定的**（见 §5 末），不追 ptxas 的实现细节。
- ~~`.nv.global`（NOBITS）那一档没产~~ → **2026-12-22 已做**：有初值的进 `.nv.global.init`、
  没初值的进 `.nv.global`（type 8，`nobits_size`，文件不占字节）；真机验过（`u32_global_e2e`
  里的 `g_zero` 无初值 → 驱动补 0）。
- **符号直接做地址**（`ld.global.u32 %r, [g_cnt]`）还没做（要先生成一条地址再访存）。
- 上面 §7.5 第 2 条（丢段 → 200）的**根因**。
