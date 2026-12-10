# M-c 第一步：自产容器到底必需哪些段

**结论：9 个段就能 load + launch + sync 跑通。** ptxas 产的是 14 个，多出来的 5 个
（`.debug_frame` / `.rel.debug_frame` / `.nv.callgraph` / 全局 `.nv.info` / 空段）都可以清零成
`SHT_NULL` 而不影响执行。

## 方法：为什么先做减法

直接写生成器等于一次赌十几个未知（段类型、flags、`sh_link`、`.note.nv.*` 的内容…），
失败了不知道错在哪个。减法每次只少一样，driver 报的第一个错就是答案。

实现上**不改文件布局**：把目标段的 `sh_type` 置 0（`SHT_NULL`）、`size`/`offset`/`link`/`info` 清零，
内容原样留着。这样所有段的索引都不变，`sh_link` 不用重算 —— 实验只有一个变量。

## 结果（sm_89，empty kernel，CUDA 13.4）

单删一个段的判定：

| 段 | 可删？ | driver 反应 |
| --- | --- | --- |
| `.debug_frame` | ✅ | 全通过 |
| `.rel.debug_frame` | ✅ | 全通过 |
| `.nv.callgraph` | ✅ | 全通过 |
| `.nv.info`（全局那个） | ✅ | 全通过 |
| `.nv.rel.action` | ❌ | `CUresult=200`（INVALID_SOURCE） |
| `.note.nv.cuinfo` | ❌ | `CUresult=200` |
| `.note.nv.tkinfo` | ❌ | `CUresult=200` |
| `.symtab` | ❌ | `CUresult=200` |
| `.strtab` | ❌ | `CUresult=2` |

## 最小必需段集（9 个）

| Nr | 名称 | type | flags | 说明 |
| --- | --- | --- | --- | --- |
| 1 | `.shstrtab` | `3` STRTAB | — | 段名表，ELF 结构必需 |
| 2 | `.strtab` | `3` STRTAB | — | 符号名表 |
| 3 | `.symtab` | `2` SYMTAB | — | 符号表（driver 靠它找 kernel 名） |
| 4 | `.note.nv.tkinfo` | `7` NOTE | `0x2000000` | **含 `-arch sm_89 -m 64`，必须按目标改** |
| 5 | `.note.nv.cuinfo` | `7` NOTE | `0x1000000` | **含 sm 版本 `0x59` = 89** |
| 6 | `.nv.rel.action` | `0x7000000B` | — | 16 字节固定标志，含义未解 |
| 7 | `.nv.info.k` | `0x70000000` | `0x40` | kernel 元数据（参数布局、MAXREG…） |
| 8 | `.nv.constant0.k` | `1` PROGBITS | `0x42` | 参数区，actor 从 `c[0x0][0x160]` 起 |
| 9 | `.text.k` | `1` PROGBITS | `0x6` | 代码，`align=128`，`sh_info=0x4000008` |

## 三个 note 段的实际内容（要自产就得会写）

```
.note.nv.tkinfo (164 字节)
  0c 00 00 00 8c 00 00 00 d0 07 00 00   ← ELF note 头：namesz=12, descsz=140, type=0x7d0
  "NVIDIA Corp\0"
  ... "ptxas\0" "Cuda compilation tools, release 13.4, V13.4.92\0"
      "Build cuda_13.4.r13.4/compiler.38855100_0\0" "-arch sm_89 -m 64 \0"

.note.nv.cuinfo (32 字节)
  0c 00 00 00 08 00 00 00 e8 03 00 00   ← namesz=12, descsz=8, type=0x3e8
  "NVIDIA Corp\0"
  02 00 59 00 86 00 00 00              ← 0x59=89(sm)，0x86=134（与 .nv.info 的 0x37 同值）

.nv.rel.action (16 字节)
  73 00 00 00 00 00 00 00 00 00 00 11 25 00 05 36
```

**两条要记住的**：

1. `.note.nv.cuinfo` 尾部的 u16 **就是 sm 版本**：`0x50`(80) / `0x56`(86) / `0x59`(89) / `0x5a`(90)，
   四个 arch 实测确认。自产时必须按目标写对。
2. `.note.nv.tkinfo` 里直接写着 `-arch sm_89`，同样必须按目标改。

**一条被推翻的猜测**（记下来免得下次再猜）：`.note.nv.cuinfo` 里的 `0x86` 和 `.nv.info`
的 attr `0x37` 值相同（都 134），我一度以为 `0x37` 就是 arch 编码。跨 4 个 arch 实测 ——
`cuinfo` 的 sm 字段变（`0x50`→`0x5a`）而 **`0x37` 恒为 `0x86`**，所以两者只是**恰好同值**。
`0x37` 的真实含义仍未解，但「同 arch 族下恒定」对自产够用。

## 下一步

1. ~~验 `0x37` 是否随 arch 变~~ —— 已验：不变（见上）。
2. 写 `src/cubin/writer`：从「9 个段」构造 ELF64 cubin，先做到「内容抄自模板、布局自己算」，
   再逐步换成自己算的 note。
3. 最后一步才是「连模板都不用」—— 那是 M-c 真正的完成线。


---

## 第二轮：自己写 writer 的进展（未完成）

`src/cubin/writer.cpp` + `ctxas rebuild-cubin` 已经能产出**结构上正确**的 ELF64 cubin：
段表、`sh_link`、`sh_info`、`e_ident`（OSABI=0x41 / ABIVERSION=8）全部与原文件逐字段一致，
13 个段内容**逐字节相同**。

**但 driver 仍然拒绝**（`cuModuleLoadData` 内部浮点异常）。已排除：

| 假设 | 结果 |
| --- | --- |
| 段内容不一致 | ❌ 13 段全字节相同，只有 `.shstrtab` 顺序不同 |
| 段表 link/info 错 | ❌ 与原文件完全一致（含索引对齐） |
| 缺尾部 168 字节 | ❌ 补上照样崩 |
| `e_ident` / `e_flags` | ❌ 已对齐 |

### 布局敏感度实验（这一轮真正学到的）

把**原文件整体后移**（内容一字不改，只加 padding + 调整 `sh_offset`/`shoff`）：

| 后移量 | 结果 |
| --- | --- |
| 0 | ✅ 全通过 |
| 64 | ✅ 全通过 |
| 256 | ❌ `GetFunction` 失败（`CUresult=500`，load 本身成功了） |

**两个结论**：

1. driver 对布局**不是完全敏感**（64 字节可以），但**有隐含约束**（256 就找不到 kernel）。
2. 500 而不是 200 —— 说明 load 过了、**是「找不到 kernel」**，即符号/元数据里的某个偏移
   依赖布局。最可疑的是 `.nv.rel.action` 与 `.debug_frame`/`.rel.debug_frame` 里的绝对偏移：
   重排后它们仍指向旧位置。

### 下一步（按优先级）

1. **二分定位**：对我自己的 rebuild 产物，只把「可删的 4 段」清零（保持其余偏移与原文件一致），
   看是否通过 —— 这能判断到底是「删段」还是「挪偏移」导致的。
2. 若确认是偏移：`.rel.debug_frame` / `.debug_frame` 里的偏移要按新布局重算，
   或干脆默认删掉它们（减法实验已证明可删）。
3. 最后才是「不复刻 ptxas 布局」—— 那需要先搞清 256 字节那条边界到底是什么。

**教训**："结构对了就能跑" 这个直觉在 cubin 上不成立。driver 对布局有未文档化的约束，
必须用「只改一个维度」的实验去逼近，不能靠字段推断。

---

## 第三轮：找到缺失的一环 —— **program header 表**

用 writer 重建的 cubin 与原文件 `cmp` 后**只剩 7 个字节不同**：

```
偏移  原值  重建
0x22   0x13  0      ← e_phoff 的第 3 字节
0x36   0x38  0      ← e_phentsize = 56
0x38   0x03  0      ← e_phnum = 3
...（另有 4 处，都在 program header 里）
```

**原文件有 3 个 program header**（`PT_LOAD` 一类），`e_phoff` 指向段表之后的 168 字节 ——
正好是 `3 × 56 = 168`。我之前一直把它当成"尾部垃圾"，其实那是 **program header table**。

这也解释了第二轮的两个实验：

- 整体后移 64 字节仍能跑：段偏移变了，但 **program header 描述的内容没被破坏**（它只描述
  哪段映射到哪，偏移是相对的）。
- 后移 256 字节就 `CUresult=500`：program header 里的 `p_offset` 对不上了。

### 结论

`writer` 缺的不是"某个神秘字节"，而是**整个 program header 表**。要补的是：

1. `Header` 加 `e_phoff` / `e_phentsize` / `e_phnum`；
2. 按段生成 `PT_LOAD`（至少覆盖 `.text` 与 `.nv.constant0`，flags 要含 `R|X`）；
3. 表放在段表**之后**（`0xB00` 那个位置）。

### 这轮没做完的部分

手工把 `e_phoff`/`e_phentsize`/`e_phnum` 与末尾 168 字节抄回重建文件**仍然崩** ——
说明那 168 字节里的 `p_offset` 必须与新布局**自洽**，不能照抄。所以下一步是「自己算 phdr」，
而不是「抄 phdr」。

**教训（第二次同类）**：`cmp` 只剩 7 字节差异时，不要假设「差异小 = 差异无关紧要」。
ELF 头的 `e_phnum` 一个字段就能让整个文件从「能跑」变成「driver 崩」。

---

## 第四轮：**跑通了**

补上两处之后，自己算出来的 cubin 被 driver 接受并执行：

| 模式 | 段数 | 文件大小 | 结果 |
| --- | --- | --- | --- |
| `--keep-debug`（全保留） | 15（含空段） | 2856 | ✅ load + launch + sync |
| 默认（4 段占位） | 15 | 2728 | ✅ load + launch + sync |

**注意大小都不等于 ptxas 的 2984** —— 布局是 writer 自己按 align 顺排算出来的，
不是复刻。这才是 M-c 真正想要的东西。

### 补的两处

1. **program header 表**（3 个）：`PT_PHDR` 覆盖自己、`PT_LOAD` 覆盖「常量区 + 代码」
   （从第一个 `.nv.constant0.*`/`.text.*` 到段表起点）、`PT_LOAD` 再覆盖 phdr 表。
2. **`sh_entsize`**：`.symtab` 是 24、`.rel.*` 是 16。写 0 会让 driver 无法遍历符号表。

### 一个反直觉的坑：不能真删段

`--keep-debug` 之外的模式本来想「真删」那 4 个可删段，结果 `CUresult=999`。
原因：**`.symtab` 里每个符号的 `st_shndx` 是段索引**，删段会让它们全部失效。

正确做法是 `drop_sections.py` 那套：**占位成 `SHT_NULL`**（`type=0`、`data` 空），
段索引不变。这也解释了为什么第一轮的减法实验能通过 —— 它本来就是「清零不删」。

### 还剩什么

- `.note.nv.tkinfo` 里仍写着 `-arch sm_89`（抄自模板）—— 自产时要按目标 arch 改；
- `.nv.rel.action` 的 16 字节含义仍未解，目前照抄；
- `.symtab` / `.strtab` 仍是抄的，没自己生成。

**但「布局自产」这条线已经通了**：段表、偏移、对齐、名字表、phdr 全部自己算。

---

## 第五轮：符号表也自己生成了

`ctxas rebuild-cubin --self-symtab` 用 `build_symtab()` 重新生成 `.symtab` / `.strtab`，
两种模式都通过真机验证：

| 模式 | 大小 | 结果 |
| --- | --- | --- |
| `--keep-debug --self-symtab` | 2856 | ✅ load + launch + sync |
| `--self-symtab` | 2728 | ✅ load + launch + sync |

生成的符号表是 **12 条**（null + 10 个段符号 + `k`），比 ptxas 的 9 条多 ——
我们给每个非 `shstrtab/strtab/symtab` 的段都产一个 `STT_SECTION`，
ptxas 只给部分段产。多出来的符号不影响加载。

### ~~一个已知瑕疵：`sh_info` 写错了~~（已修）

> **已修复**：加了一段同步 —— `maybe_rebuild_symbols()` 之后用 `all[i].info` 覆盖
> `all_infos[i]`。现在生成 12 条符号时 `sh_info=11`，与 `k` 的下标一致。

原本生成的 `.symtab` 里 `k` 在下标 **11**，但段头的 `sh_info` 写的是 **8**（应为 11）。

原因：`infos` 数组是在 `resolve_refs()` 里从**原始段**算出来的，而
`rebuild_symbols()` 之后才改 `all[i].info` —— 两边没同步。

**driver 没在意**（两种模式都跑通），说明它不靠 `sh_info` 找 kernel，
靠的是 `st_info & 0xF == STT_FUNC` 的那些符号。但这是**逻辑错误**，必须修。

修法（已想清楚，没来得及改）：在 `maybe_rebuild_symbols()` 之后，把
`all_infos` 里 `.symtab` 那一项用 `all[i].info` 覆盖一次。
同时把 `all_links/all_infos` 的构建抽成 `merge_refs()`，否则 `build()` 的 CCN 超标。

### 教训

这一轮我用 Python 脚本改 C++，连续两次因为「`make fmt` 重排了原文 → 字符串 assert 失败 →
整个脚本在 `write()` 之前抛出」而导致**改动静默丢失**。表现是「脚本报 ok 但代码没变」。

后来靠 `grep` 确认才发现。**改完必须用 grep/编译验证改动真的落盘了**，
不能只看脚本的 print。

---

## 第六轮：note 也自产了（arch 可换）

`rebuild-cubin --sm=N` 用 `note` 模块重新生成两个 `.note.nv.*` 段。

### 最强的一条验证

`--sm=89` 时，生成的 note 与 ptxas 产物**逐字节相同**：

```
.note.nv.cuinfo: 原 32 字节 / 重建 32 字节  ✓ 逐字节相同
.note.nv.tkinfo: 原 164 字节 / 重建 164 字节  ✓ 逐字节相同
```

这不是「差不多」——是逐字节。说明 cuinfo 的格式完全解对了，tkinfo 的 arch 替换也没破坏别的字节。

### 换 arch 真的生效

`--sm=80`：

```
.note.nv.tkinfo: arch 串 = b'-arch sm_80 -m 64 '
.note.nv.cuinfo: sm 字段 = 0x50 (80)
load -> ✅ load + launch + sync 全通过
```

（sm_80 的 cubin 在 sm_89 卡上向后兼容，所以能跑。）

### 三种组合都通过

| 参数 | 大小 | 结果 |
| --- | --- | --- |
| （默认，4 段占位） | 2728 | ✅ |
| `--keep-debug` | 2856 | ✅ |
| `--keep-debug --self-symtab --sm=89` | 2856 | ✅ |

### 剩下的

只有 `.nv.rel.action` 那 16 字节仍是照抄的（含义未解）。其余全部自产：
ELF 头、段表、偏移、对齐、`.shstrtab`、`.symtab`/`.strtab`、两个 `.note.nv.*`、program header。

---

## 第七轮：`.nv.rel.action` 解开了 —— 最后一个纯未知

### 实验（单变量，逐项改）

| 改动 | 结果 |
| --- | --- |
| 整段 16 字节清零 | ✅ load + launch + sync 通过 |
| 只把首字节 `0x73` 改成 `0x74` | ❌ `CUresult=200` |
| 只把最后 4 字节清零 | ✅ 通过 |

**结论：16 字节里只有首字节 `0x73` 有意义，其余 15 字节随便。**

### 跨 arch

| arch | 内容 |
| --- | --- |
| sm_80 / sm_86 / sm_89 | `73000000000000000000001125000536` —— **完全相同** |
| sm_90 | **根本没有这个段** |

所以它既与 kernel 无关，也与 arch（80/86/89）无关；sm_90 起换了新 ABI 不再需要。

### 落地

`build_rel_action()` 返回 `{0x73, 0, 0, ...}`（16 字节），接入 `--sm=N` 流程。

验证：生成的段是 `73000000000000000000000000000000`（后 12 字节与 ptxas 不同），
**仍然 load + launch + sync 通过** —— 这正好反过来印证了「只有首字节重要」。

### M-c 的账还清了

| 部件 | 状态 |
| --- | --- |
| ELF 头 / 段表 / 偏移 / 对齐 | ✅ 自产 |
| program header（3 个） | ✅ 自产 |
| `.shstrtab` | ✅ 自产 |
| `.symtab` / `.strtab` | ✅ 自产 |
| `.note.nv.cuinfo` | ✅ 自产（逐字节对齐 ptxas） |
| `.note.nv.tkinfo` | 🟡 模板 + arch 替换（版本串仍抄） |
| `.nv.rel.action` | ✅ 自产（常量 `0x73`） |
| `.nv.info` / `.nv.constant0` | 🟡 内容从模板来，但 `patch-cubin` 能改参数大小 |

**不再有任何「含义未知、只能照抄」的字节。** 剩下的 tkinfo 版本串是「选择不猜」，
不是「猜不出来」。

---

## 第八轮：`.nv.constant0` 是零缓冲，`.nv.info` 的条目切分也解开了

### `.nv.constant0.<kernel>` = 全零

实测两个样本：

| 样本 | 参数 | 大小 | 非零字节数 |
| --- | --- | --- | --- |
| empty | `u64`（8 字节） | 360 = 0x168 = **0x160 + 8** | **0** |
| p3 | `u64+u32+u32`（16） | 368 = 0x170 = **0x160 + 16** | **0** |

**就是 `0x160 + 参数总大小` 个全零字节** —— 参数由 driver 在 launch 时填，
编译器不需要预置任何东西。`build_constant0(param_size)` 一行就够。

### `.nv.info.<kernel>` 的条目切分（之前一直有歧义，这次解开了）

**条目头恒为 4 字节，但 `fmt` 决定后两个字节是什么意思**：

| fmt | 头 | 含义 |
| --- | --- | --- |
| `0x04` | `04 <attr> <size:u16>` | 后面跟 `size` 字节数据 |
| `0x03` | `03 <attr> <value:u16>` | **没有数据**，值就内联在这两字节里 |

逐条验证（empty kernel 的 64 字节）：

```
04 66 04 00 | 03 00 00 00          fmt=4 attr=0x66 size=4  -> 8 字节 ✓
04 37 04 00 | 86 00 00 00          fmt=4 attr=0x37 size=4  -> 8 字节 ✓
04 0a 08 00 | 04 00 00 00 60 01 08 00   fmt=4 attr=0x0a size=8 -> 12 字节 ✓
03 19 08 00                        fmt=3 attr=0x19 value=8 -> 4 字节 ✓
04 17 0c 00 | <12 字节>            fmt=4 attr=0x17 size=12 -> 16 字节 ✓
03 1b ff 00                        fmt=3 attr=0x1b value=255 ✓
03 5f 00 00                        fmt=3 attr=0x5f value=0 ✓
04 1c 04 00 | 10 00 00 00          fmt=4 attr=0x1c size=4 -> 8 字节 ✓
```

合计 8+8+12+4+16+4+4+8 = **64** ✓ 完全对上。

### `EIATTR_KPARAM_INFO`（attr `0x17`）的 12 字节

用 p3 的三条对照（`o:u64@0`、`a:u32@8`、`b:u32@0xc`）：

```
00 00 00 00 | 02 00 | 0c 00 | 00 f0 11 00   index=2 offset=0xc
00 00 00 00 | 01 00 | 08 00 | 00 f0 11 00   index=1 offset=8
00 00 00 00 | 00 00 | 00 00 | 00 f0 21 00   index=0 offset=0
```

- `[4..6]` = **index**（u16）
- `[6..8]` = **offset**（u16）
- `[8]` = size 编码：`0x11` 对应 4 字节、`0x21` 对应 8 字节 → **`((size/4) << 4) | 1`**
- `[9]` = `0xf0`（三处都是，疑似常量）
- `[10..12]` = 0

三条对得干干净净。

### 尚未做的

还没写 `build_nv_info()` —— 上面这些规则够了，但 `0x1c`（frame size）在
非空 kernel 下会变（base 16 / local 912 / bigtext 3184），需要先弄清它跟什么相关，
否则生成的 `.nv.info` 只对空 kernel 成立。下一轮做。

---

## 第九轮：`build_nv_info()` 出来了，与 ptxas 逐字节相同

### 先做了 `0x1c` 的实验

之前不敢写生成器，因为 `0x1c` 在非空 kernel 下会变（base 16 / local 912 / bigtext 3184）。
先测它到底有没有约束：

| 样本 | 0x1c 改成 0 | 16 | 64 | 912 | 4096 |
| --- | --- | --- | --- | --- | --- |
| empty（原值 16） | ✅ | ✅ | ✅ | ✅ | ✅ |
| local（原值 912） | ✅ | ✅ | ✅ | ✅ | ✅ |

**2 个样本 × 5 个值，全部通过 —— driver 根本不校验 `0x1c`。** 所以统一写 16。

（它大概记的是栈帧大小；对我们这种不用栈的 kernel 本来就无关。）

### 生成器

`build_nv_info(params)` 按第八轮的条目规则拼 8 条固定 + N 条 KPARAM。

**最硬的一条验证**：`build_nv_info({{8}})` 与 ptxas 给 empty kernel 产的 64 字节**逐字节相同**
（单测 `test_empty_kernel_matches_real_bytes`）。

### 一个被我拆错又抓回来的地方

`EIATTR_KPARAM_INFO` 的 12 字节，第一版我写成：

```
[8] = size tag, [9] = 0xf0
```

实际是：

```
[8..10] = 0xf000（两个字节的常量）,  [10] = size tag,  [11] = 0
```

逐字节比对立刻报 `got 0x21 want 0x00` —— 这种「差一个字节位置」的错，
结构测试完全发现不了，只有拿真字节比才会露。

### 现在的账

| 部件 | 状态 |
| --- | --- |
| `.nv.info.<kernel>` | ✅ 自产（逐字节对齐 ptxas） |
| `.nv.constant0.<kernel>` | ✅ 自产（零缓冲） |
| 其余（ELF 头、段表、phdr、shstrtab、symtab、note、rel.action） | ✅ 自产 |

**只剩 `.note.nv.tkinfo` 里的 ptxas 版本串是照抄的**（含义未解、选择不猜）。
