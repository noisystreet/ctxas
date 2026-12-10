# S1 探针：我们自己打包的 cubin，驱动认不认？

> 结论：**认**。全 14 段由我们自己重排版后，`cuModuleLoadData` + `cuModuleGetFunction`
> + `cuLaunchKernel` + `cuCtxSynchronize` 全部成功；改 kernel 名、改工具链署名也都接受。
> 因此 M2 的第一道门禁（S1）**通过**，`ctxas` 可以产 cubin。
> **但这只证明「容器能自产」，不证明「指令编码能自产」——那是 S2，仍是主风险。**

复现：`nvcc -cubin -arch=sm_89 empty.cu -o empty.cubin && python3 s1.py`（需要卡 + 驱动）。

## 结果矩阵（2026-12-09，sm_89，空 kernel）

| 变体 | 驱动结果 | 说明 |
| --- | --- | --- |
| A 全 14 段（仅重排版） | ✅ load+launch+sync | **S1 的核心判据**：布局/对齐/程序头我们自己造得出来 |
| E 全段 + kernel 改名 `k`→`k2` | ✅ | 名字来自 `.text.<k>` / `.nv.info.<k>` / symtab，我们理解对了 |
| I tkinfo 里 `ptxas`→`ctxas` | ✅ | 驱动**不校验**工具名串 → 不必伪造 ptxas，可以正当地署名 ctxas |
| H 置空 `.nv.info.k` | ✅ | kernel 属性段对**空 kernel** 不是必需（不代表真 kernel 也不需要） |
| F4 F1'+置空 `.nv.info`（全局） | ✅ | 同上 |
| G 只置空 `.debug_frame` | ✅ | 可空 |
| G 只置空 `.rel.debug_frame` | ✅ | 可空 |
| G 只置空 `.nv.callgraph` | ✅ | 可空 |
| F1' 只留必需（置空 4 段） | ✅ | 最小内容集成立 |
| G 只置空 `.note.nv.tkinfo` | ❌ 200 | **必需**（工具链 note） |
| G 只置空 `.note.nv.cuinfo` | ❌ 200 | **必需** |
| G 只置空 `.nv.rel.action` | ❌ 200 | **必需** |
| F5 置空 `.symtab` 内容 | ❌ 999 | **必需**：`.nv.info` 的 sval 引用符号索引 |
| F3 置空 `.nv.constant0.<k>` | ❌ **launch 701** | load 成功、**启动才炸** —— 只断 load 会漏 |
| B 真删 6 段（重编号） | ❌ 200 | 段表/符号索引耦合，不能随便改编号 |

`CUresult` 语义：`200` = invalid image，`999` = unknown，`701` = 启动期失败（load 已通过）。

## 对 M-c 的直接结论：产物清单

**必需（内容非空）**
`.text.<k>`、`.note.nv.tkinfo`、`.note.nv.cuinfo`、`.nv.rel.action`、`.nv.constant0.<k>`、
`.symtab`（+ `.strtab` / `.shstrtab`）

**可空但段表项要留**
`.nv.info`（全局）、`.nv.info.<k>`、`.nv.callgraph`、`.debug_frame`、`.rel.debug_frame`
—— 对空 kernel 成立；**真 kernel 是否也成立未验**（见下）。

**三条实现要点**
1. `.note.nv.{tkinfo,cuinfo}` 是 ELF NOTE 格式（namesz / descsz / type + `"NVIDIA Corp"` + desc）；
   tkinfo 的 desc 里是**工具链版本串**（本机是 `ptxas` / `Cuda compilation tools, release 13.4`）。
2. `.nv.rel.action` 16 字节，形如 `73 00 00 00 00 00 00 00 00 00 00 11 25 00 05 36`；
   含义未解，按字节复制即可（可作 M-c 的常量）。
3. **符号索引被 `.nv.info` 的 sval 引用**，所以 symtab 不能随意重排；我们重编号时必须同步改
   `sh_link` / `sh_info` / `st_shndx`（`s1.py` 的 `renumber()` 已实测可用）。

## 还没验的（M2 继续前必须补）

- **真 kernel**（带参数 / 有 shared / 多个 kernel）：参数布局在 `.nv.constant0` 里，
  `.nv.info.k` 的寄存器数可能就必需了；本探针只覆盖空 kernel。
- **S2（主风险）**：`.text` 里的 SASS 字节现在是**从 nvcc 产物复制**的。自己生成编码需要
  opcode 表（`nvdisasm` 不给数值），没解决前 M-a 无从谈起。
- **S3**：朴素实现的性能落后倍数。
- `.nv.rel.action` 与 `.note.nv.cuinfo` 的字段语义（现在只会照抄）。
- 驱动对 `tkinfo` 里**版本号**是否校验（只验了工具名串可改）。

## 文件

| 文件 | 作用 |
| --- | --- |
| `s1.py` | ELF 解析 + 重打包 + 段子集矩阵 + ctypes 调驱动（`cuModuleLoadData`/`Launch`/`Sync`） |
| `empty.cu` | 空 kernel 源 |
| `s1-results.txt` | 本机实测输出快照 |
| `empty.cubin` / `s1_*.cubin` | 生成物（可删可重生） |
