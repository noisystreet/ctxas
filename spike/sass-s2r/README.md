# `S2R`：读特殊寄存器（threadIdx / blockIdx）

多线程 kernel 的第一步——不读 `threadIdx` 就写不出「每个线程处理一份数据」。
之前 `lower` 完全没有这条指令，所以所有 e2e 都只能按 1×1 启动。

## 编码（实测）

样本来自 `nvcc -cubin` 的产物：

```
S2R R5, SR_TID.X     0x00057919 0x00000000 0x00002100 0x000e2200
S2R R0, SR_CTAID.X   0x00007919 0x00000000 0x00002500 0x000e2400
```

| 字段 | 位置 | 依据 |
| --- | --- | --- |
| opcode | `0x7919` | 两个样本一致 |
| dst 寄存器 | word0 byte2（`dst << 16`） | `R5`→`0x00057919` / `R0`→`0x00007919` |
| SR 编号 | word2 byte1（`sr << 8`） | 见下 |
| word1 | 恒 0 | 无第二源 |
| word3 | 随 SR 变（`0xe2200` vs `0xe2400`） | **调度/延迟字段，不硬编码**，用 `kControlWord` |

### SR 编号怎么定的

和 ISETP 那次一样，**改已编译字节再让 nvdisasm 判定**：把 `S2R R5, SR_TID.X` 的
word2 byte1 依次替换，看反汇编成什么。

```
0x21 -> SR_TID.X      0x22 -> SR_TID.Y      0x23 -> SR_TID.Z
0x25 -> SR_CTAID.X    0x26 -> SR_CTAID.Y    0x27 -> SR_CTAID.Z
0x00 -> SR_LANEID     0x24 -> SR36（未命名）
```

八个值一次测完，不需要逐个造源码样本。

**只把实测过的写进映射表**（`lower.cpp` 的 `special_reg_num` 与 `parse.cpp` 的
`sr_from_name`）。没验的特殊寄存器不做「猜一个编号」——那正是这个项目反复吃过亏的地方。

## GPU 执行验证

`block=(8,1,1)`，kernel 只让 `tid == 5` 的线程写：

```ptx
mov.u32 %r2, %tid.x;
setp.eq.u32 %p1, %r2, 5;
@!%p1 bra L_skip;
st.global.u32 [%rd1], %r1;
L_skip:
```

| 场景 | 结果 |
| --- | --- |
| `block=(8,1,1)`，`x=42` | ✅ 42（tid=5 写了） |
| `grid=(4,1,1)`，`block=(8,1,1)`，`x=42` | ✅ 42（四个 block 各有一个 tid=5） |
| **反向**：`setp.eq` 改成 `tid == 100`（不存在） | ❌ 期望 42，**实得 0** |

反向那条是关键：**没有任何线程满足条件，store 一次没执行，out 保持初始的 0**。
如果 `S2R` 读错（比如恒返回 0），第三条照样会是 0 —— 但**第二条也会失败**
（因为 `tid==5` 永远不成立）。所以这组用例区分得出「真读到了 tid」与「读了个常数」。

## 为什么这个 kernel 形状是这么设计的

最初的念头是 `out[threadIdx.x] = x`（每个线程写自己的槽），但算地址需要
`mul.wide` / `cvt.u64.u32` 这些还没实现的指令。

改成「只有 tid==5 写同一个地址」之后：**结果确定**（只有一次写），
只依赖已经验证过的 `S2R` + `ISETP` + `@p BRA` + `STG`，不需要新指令。

代价是没测「多线程并发写不同地址」——那是下一步（要先有地址算术）。

## 没覆盖的

- **多线程写不同地址**：需要动态地址算术（`mul.wide` / `cvt`），未实现。
- **`threadIdx.y/.z`、`blockIdx.y/.z`**：映射表里有编号，但没上机跑过。
- **`blockDim` / `gridDim`（`%ntid.x` / `%nctaid.x`）**：编号未测。

## 复现

```bash
# 编码差分
cd spike/sass-s2r && python3 gen_s2r.py

# 上机
python3 spike/e2e-simple/run_e2e.py --ptx spike/sass-s2r/mt.ptx \
    --args 42 --expect 42 --block 8 1 1
```
