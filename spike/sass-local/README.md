# local 空间（`%SPL` / `st.local` / `ld.local`）的字段定位

> **结论**：`STL` / `LDL` 的字段布局与 `STG` / `LDG` **同构**（数据 w1.low8 /
> 目的 w0.byte2、偏移 w1.hi24、地址 w0.byte3），只有 **opcode**、**w2 的宽度位**
> 和 **w1.low8 的 0x04** 不同。另外 `%SPL` 就是 **R1**（stack pointer）。
>
> ⚠️ 中途踩的坑：把 nvdisasm 的 64 位 hex 当成了 `w0`，得出「数据在 w0.byte1」的
> 错误结论。真实切分是 `hex64 → w0 = 低 32 位`（例：`0x0000180801001387`
> → w0 = `0x01001387`、w1 = `0x00001808`）。

## 样本（ptxas -arch=sm_80，16 字节/条）

| 指令 | w0 | w1 | w2 | w3（控制） |
| --- | --- | --- | --- | --- |
| `STL [R1], R0` | `0x01007387` | `0x00000000` | `0x00100800` | `0x000fe600` |
| `STL [R1+0x18], R8` | `0x01001387` | `0x00001808` | `0x00100800` | `0x0001e800` |
| `STL.64 [R1], R2` | `0x01007387` | `0x00000002` | `0x00100a00` | `0x000fe800` |
| `STL.U8 [R1+0x14], R4` | `0x01007387` | `0x00001404` | `0x00100000` | `0x0001e800` |
| `LDL R4, [R1]` | `0x01047983` | `0x00000000` | `0x00100800` | `0x000ea800` |
| `LDL R6, [R1+0xc]` | `0x01067983` | `0x00000c00` | `0x00100800` | `0x000f2800` |
| `LDL.U8 R5, [R1+0x14]` | `0x01057983` | `0x00001400` | `0x00100000` | `0x000ea800` |

## 字段

| 字段 | 值 |
| --- | --- |
| opcode（w0 bit 0..15） | `STL` `0x7387`；`LDL` `0x7983` |
| 地址寄存器 | w0 bit 24..31（与 STG/LDG 同） |
| 数据寄存器（store） | **w1 bit 0..7**（与 STG 同） |
| 目的寄存器（load） | **w0 bit 16..23**（与 LDG 同） |
| 内存偏移 | w1 bit 8..31（24 位，**存原值**） |
| w1.low8（load，未用） | **`LDL` 恒 `0x00`**（`LDG` 是 `0x04`，差这一位 nvdisasm 会认错） |
| w2 | `0x00100800`（u32）/ `0x00100a00`（`.64`）/ `0x00100000`（`.U8`） |
| w3 | 控制字（ctxas 统一填 `kControlWord`，不调度） |

## `%SPL` / 栈帧

- `%SPL` **就是 R1**：kernel 开头 `IMAD.MOV.U32 R1, RZ, RZ, c[0x0][0x28]`（stack pointer）
  —— ctxas 的 prologue 本来就在发这条。
- `mov.u64 %SPL, __local_depot0` → **栈帧分配** `IADD3 R1, R1, -<size>, RZ`
  （**负数立即数**；size = local 段总大小，**向上对齐 8**）。
  实测：4→`-0x8`、8→`-0x8`、12→`-0x10`、16→`-0x10`、36→`-0x28`、40→`-0x28`、64→`-0x40`。
- `add.u64 %rd, %SPL, 0` → ptxas 折成「地址 = R1」（不额外发指令）；ctxas 走 `emit_arith_64`
  的两条 IADD3（低半 `IADD3 R6, P6, R1, 0, RZ`、高半 `IADD3.X R7, R2, ...` —— 高半是垃圾但没人读）。
- `.nv.info` 必须有 **EIATTR_FRAME_SIZE ≥ 我们减掉的大小**，否则 `c[0x0][0x28]` 没被
  置成有效栈指针 → `STL` 打野地址（e2e 报「sync 失败（非法地址/越界）」）。
  e2e 的做法：容器 kernel 用 `volatile unsigned buf[4]` + 动态索引逼 nvcc 产出
  local（FRAME_SIZE 0x10），与 PTX 的 `[16]` 对齐。

## 复现

```bash
# 容器（nvcc 产 local 用法）
nvcc -cubin -arch=sm_89 tests/cases/local_cont.cu -o /tmp/loc.cubin
nvdisasm -c -hex /tmp/loc.cubin | grep -E 'STL|LDL' -A1
```

e2e：`u32_local_e2e`（`tests/cases/min_local.ptx` + `local_cont.cu` +
`CTXAS_E2E_KEEP_PROLOGUE=1`）。⚠️ `u32_e2e.py` 默认会删掉 `IMAD.MOV.U32 R1, ...`
（stack pointer）那一行 —— local 用例**必须留着**（删了就是野地址）。
