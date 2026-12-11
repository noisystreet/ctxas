# `f32`：元数据不用改，只缺 `FADD`（**半成品，编码未测全**）

> **本文是半成品**：只测了 `FADD` 的「常量 bank 作第二源」一种形态。
> 寄存器源、立即数源、`FMUL` / `FFMA` 都还没测。**不要照这个动手写编码器。**

## 已确认的两件事（可以直接用）

### ① `ld.param.f32` 复用 `MOV`

```cuda
extern "C" __global__ void k(float* o, float a, float b) { o[0] = a + b; }
```

```
MOV R5, c[0x0][0x168]              ← ld.param.f32 a
FADD R5, R5, c[0x0][0x16c]         ← a + b（第二源直接是常量 bank）
STG.E [R2.64], R5                  ← 存 float 也是同一条
```

**`ld.param.f32` 不需要新指令** —— `MOV` 本来就不区分浮点/整型。
**`STG.E` 也不需要** —— 宽度都是 `.U32`。

所以 `f32` 的「参数读入 / 结果写出」两头的路已经通了，**只差中间的运算指令**。

### ② `.nv.info` 完全不受影响

见 [../nv-info/README.md](../nv-info/README.md) 第三轮：`.u32` 与 `.f32` 参数的
`.nv.info.k` **逐字节相同**。`build_nv_info()` 一行不用改。

## 已拿到的 FADD 编码（**只有一种形态**）

```
FADD R5, R5, c[0x0][0x16c]     0x05057621 0x00005b00 0x00000000 0x000fca00
```

| 字段 | 观测 |
| --- | --- |
| opcode | `0x7621` |
| dst | word0 byte2（`R5` → `0x00050000`） |
| src1 | word0 byte3（`R5` → `0x05000000`） |
| src2（常量 bank） | word1 = 偏移 `<< 6`（`0x16c` → `0x5b00`） |
| word2 | `0x00000000` |
| word3 | `0x000fca00`（**又是个新值**，不是 `kControlWord`） |

留作对照的 `MOV`：

```
MOV R5, c[0x0][0x168]          0x00057a02 0x00005a00 0x00000f00 0x000fe200
```

## 还没测的（**动手前必须补**）

1. **寄存器源**：`FADD R5, R5, R6` 的 opcode 与 word1（可能像 `IADD3` 那样换 opcode 位）
2. **立即数源**：`FADD R5, R5, 1.0` 怎么编码（浮点立即数可能不是原值，要看 `src2` 是否再编码）
3. **`FMUL` / `FFMA`** 的 opcode（大概率与 `0x7621` 同族，但没验不猜）
4. **`w3 = 0x000fca00` 是否随源变化** —— `FADD` 与 `MOV` 的 w3 不同（`0x000fca00` vs `0x000fe200`），
   可能是延迟标志。**按 `BRA` 的教训，不能拿单条样本定死常量**。

## 下一步

照 [docs/adding-an-instruction.md](../../docs/adding-an-instruction.md) 走：

1. 先把上面 4 项补齐（`probe_field` 或造 4 种 `.cu` 变体）
2. 再改 `Op` / `encode` / `parse` / `lower` 四处
3. golden + 反向验证
4. e2e 跑一个浮点 kernel（`o[0] = a + b`，`a=1.5, b=2.5` 期望 `4.0`）

## 复现

```bash
nvcc -cubin -arch=sm_89 f1.cu -o f1.cubin && nvdisasm -c f1.cubin
# 或直接用库里的一行命令：
python3 ../lib/cubin_tool.py f1.cubin
```
