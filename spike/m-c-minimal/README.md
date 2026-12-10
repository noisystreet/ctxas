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
