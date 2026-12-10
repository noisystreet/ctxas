# golden 表生成器：把 ptxas 的真实字节冻结进仓库

`gen_golden.py` 用 nvcc + nvdisasm 编出若干条 SASS 指令，导出「文本 ↔ 16 字节」对，
写到 `tests/golden/sass/*.txt`。单测（`tests/unit/test_sass_encode.cpp`）只读这张表。

## 为什么需要这一步

顶层 `CMakeLists.txt` 写着「不依赖 CUDA toolkit」—— 单测不能现场调 nvcc。
所以真实字节必须**冻结**成数据文件入库，这与 hacc 的 golden 是同一条路子。

代价要讲清楚：golden 是某个 ptxas 版本在某架构上的输出。换 ptxas 版本后字节可能变，
届时重跑本脚本即可（`git diff` 会显示变了哪些指令，本身就是有价值的信号）。

## 用法

```sh
python3 gen_golden.py     # 需要 nvcc + nvdisasm；只在更新 golden 时跑
```

生成物（当前 11 条，sm_89 / CUDA 13.x）：

| 文件 | 指令形态 |
| --- | --- |
| `imad_mov_imm.txt` | `IMAD.MOV.U32 Rd, RZ, RZ, 0x1234`（立即数 0x1234） |
| `imad_mov_imm_small.txt` | 同上，立即数 `0x7`（小值走同一编码） |
| `imad_mov_const.txt` | `IMAD.MOV.U32 Rd, RZ, RZ, c[0x0][0x28]` / `c[0x0][0x16c]` |
| `mov_const.txt` | `MOV Rd, c[0x0][0x160]` / `c[0x0][0x164]`（另一种搬常量形态） |
| `iadd3_reg.txt` | `IADD3 Rd, Rs, c[0x0][0x16c], RZ` |
| `lop3_and.txt` / `lop3_or.txt` / `lop3_xor.txt` | 同 opcode，LUT 分别是 `0xc0` / `0xfc` / `0x3c` |
| `shf_l.txt` | `SHF.L.U32 Rd, Rs, c[0x0][0x16c], RZ` |

## 两个踩过的坑（写在这里免得重犯）

1. **不要用启发式挑样本。** 第一版写的是「跳过前几条参数装载指令，取第一条」——
   结果 `iadd3`/`lop3`/`shf` 三个变体全抓到了 `IMAD.MOV.U32 R5, RZ, RZ, c[0x0][0x168]`（参数装载），
   生成了一张「6 个变体都是同一条指令」的假 golden 表。现在每类都显式写期望助记符。
2. **助记符要前缀匹配。** nvdisasm 输出 `LOP3.LUT` / `SHF.L.U32`，用 `==` 匹配 `LOP3` 会找不到。

## 与 word3 的关系（重要）

ptxas 为每条指令算出的 word3 各不相同（`0x000fe200` / `0x000fe400` / `0x000fca00` …）。
ctxas 不做调度，统一填 `0x000fc000`（依据见 [`../word3/README.md`](../word3/README.md)）。
所以单测的比较口径是：

- **前 12 字节**：必须与 ptxas 逐字节一致（形态档）；
- **word3**：必须等于 `kControlWord`（我们的声明，不是 ptxas 的值）；
- **`to_string()` 渲染的文本**：必须复现 golden 行（语义档，防止 dst/src 编反还能自洽）。

这三条一起，才能既证明「字节对」又证明「理解对」。
