# ptxas 可行性探针（2026-12-09）

支撑 [`../../docs/plan.md`](../../docs/plan.md) §2 的三条事实。**结论都来自这里的脚本输出，不是推断。**

```bash
sh run.sh                 # 需要 llc-19、nvcc/nvdisasm（CUDA toolkit）、readelf
```

| 文件 | 内容 |
| --- | --- |
| `run.sh` | 一次跑完四项核查：cubin 段结构 / PTX→SASS 膨胀比 / LLVM 能否产 object 或汇编 PTX / 产物类型 |
| `k.cu` | 对照 kernel（线程索引 + 边界判断 + 两次 load + mad） |
| `expected-output.txt` | 本机实测输出快照（sm_89，2026-12-09） |
| `k.ptx` / `k.cubin` / `k.o` / `k.ll` | `run.sh` 的生成物（可随时删除重生；建仓后应进 `.gitignore`） |

## 三条结论

1. **cubin 里是 SASS 二进制 + 版本化元数据**：`.text.k`（SASS）、`.nv.info`、`.nv.info.k`、
   `.nv.callgraph`、`.nv.rel.action`、`.nv.constant0.k`、`.note.nv.{tkinfo,cuinfo}`。
2. **PTX → SASS 有实质膨胀**：17 条 PTX → 32 条 SASS（`S2R`/`IMAD.WIDE`/`ISETP`+`@P0 EXIT`/
   `LDG.E`/`FFMA`/`ULDC.64`/`.reuse` 都是 ptxas 加的）。
3. **LLVM 无捷径**：`llc -filetype=obj` 报「target does not support generation of this file type」；
   `llvm-mc -triple=nvptx64` 报「this target does not support assembly parsing」。

## 还没验的（做 M2 前必须补）

- `S1`：手拼最小 ELF，`cuModuleLoadData` 是否接受 —— 这是「自研 cubin 路线是否成立」的判据。
- `S2`：SASS opcode 数值的稳定来源（`nvdisasm` 只反汇编，不给编码）。
- `S3`：朴素实现相对 `ptxas -O3` 的性能落后倍数。
