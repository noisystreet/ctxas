# `f32`：元数据不用改，只缺浮点运算指令

> **未实现**：编码值已测齐（三种形态），但 `word3` 还有一处对不上账，
> 见「卡点」。**在解开之前不要动手写编码器。**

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

## 三种形态的实测编码

| 形态 | w0 | w1 | w2 | w3 |
| --- | --- | --- | --- | --- |
| `FADD Rd, Rs, c[0][off]` | `0x7621`+dst+src | `off << 6` | `0x00000000` | `0x000fca00` |
| `FADD Rd, Rs, <imm>` | `0x7421`+dst+src | **IEEE 位模式原值** | `0x00000000` | `0x000fca00` |
| `FMUL Rd, Rs, c[0][off]` | `0x7a20`+dst+src | `off << 6` | `0x00400000` | `0x000fca00` |

逐字样本：

```
FADD R5, R5, c[0x0][0x16c]   0x05057621 0x00005b00 0x00000000 0x000fca00
FADD R5, R5, 1               0x05057421 0x3f800000 0x00000000 0x000fca00
FMUL R5, R5, c[0x0][0x16c]   0x05057a20 0x00005b00 0x00400000 0x000fca00
```

三条独立样本的 w3 **全是 `0x000fca00`** —— 不是单条样本定常量（对比 `BRA` 那次的坑）。

几条直接能用的规律：

- **常量源 / 立即数源 = opcode 差 `0x200`**（bit 9），与 `ImadMovImm`/`ImadMovConst` 同一套规则，
  `encode.cpp` 里已有 `kConstBankBit` 可以直接复用。
- **浮点立即数就是 IEEE-754 位模式原值**（`1.0f` → `0x3f800000`），不做任何变换。
- **`FMUL` 的 w2 是 `0x00400000`**，`FADD` 是 `0x0`。

## 还差的两项（**动手前要补**）

1. **`FMUL` 立即数源**：没测。bit 9 那套规则大概率照搬，但没验就不设 `FmulImm`。
2. **`FFMA`**：`f_r`（`a*b` 再 `a+t`）被 ptxas 融合成了 `FFMA R5, R5, R0, c[0x0][0x168]`，
   要测它得构造 ptxas 融不掉的情况。**暂时不需要** —— `f32` 的加减乘不强制走 FFMA。

## 卡点：word2 / word3 的对账（**解了一半**）

### word2：已解决，代码是对的

`tests/golden/sass/iadd3_reg.txt` 的期望字节：

```
IADD3 R5, R5, c[0x0][0x16c], RZ   10 7a 05 05 | 00 5b 00 00 | ff e0 ff 07 | 00 ca 0f 00
                                   w0=0x05057a10  w1=0x00005b00  w2=0x07ffe0ff  w3=0x000fca00
```

`w2 = 0x07ffe0ff`，与 `word2_of_reg()` 里 `case Op::Iadd3` 的返回值**完全一致**。
**本文早先记的 `0x000fe200` 是错位的**（那不是 IADD3 的 w2）。这条不用改代码。

### word3：**新发现的矛盾，未解决**

```
golden 期望 w3 = 0x000fca00
代码 kControlWord = 0x000fc000        （include/ctxas/sass/instruction.hpp:22）
                    差 0x0a00 —— bit 9..11
```

`word3_for()` 只有两个分支（`is_isetp` → `kIsetpWord3`，否则 → `kControlWord`），
`Iadd3` 走后者，按理该编出 `0x000fc000`。但 golden 认 `0x000fca00` 且测试是绿的
—— **说明中间还有一层没读到的处理**（可能是 `encode()` 之后有 OR 控制位的后处理，
也可能 `kControlWord` 在别处被改）。

**这一条是 `FADD` 能否直接复用 `kControlWord` 的前提**：
spike 三条样本的 w3 都指向 `0x000fca00`，与 `IADD3` 一致，所以大概率跟着同一条路径走。
但**必须先把 `0x0a00` 的来源找出来**，否则编出来的字节能解码、却过不了 golden。

## 下一步（顺序不能乱）

1. **找到 `0x0a00` 从哪来** —— 搜 `0x0a00` / `0xca00`，或看 `encode()` 之后
   还有没有别的改写（bytes 拼装 / writer 层）
2. 解开后，照本页三种形态加 `FaddConst` / `FaddImm` / `FmulConst`
3. `FMUL` 只需额外一个 `w2 = 0x00400000`
4. golden + 反向验证 + e2e

## 复现

```bash
cd /tmp/nvi
printf 'extern "C" __global__ void k(float* o, float a, float b) { o[0] = a + b; }\n' > f_c.cu
nvcc -cubin -arch=sm_89 f_c.cu -o f_c.cubin && nvdisasm -c f_c.cubin
# 或直接用库里的一行命令：
python3 <repo>/ctxas/spike/lib/cubin_tool.py f_c.cubin
```
