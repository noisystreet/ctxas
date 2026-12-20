# kernel 参数偏移：实测规则（`ptx/param_layout` 的依据）

## 为什么测这个

参数偏移以前有**两份实现、两套规则**：

| 位置 | 规则 |
| --- | --- |
| `codegen/lower.cpp: collect_params` | 起 0x160；**只在写了 `.align N` 才对**（默认 `align = 1` = 不对齐） |
| `cubin/nv_info.cpp: param_offsets` | 起 0；按**参数自身大小**对齐 |

于是 `(.u32, .u64)` 这种次序上两边给出不同答案：lower 把 `u64` 放 **0x164**，
nv_info 放 **0x168**。谁对只有 ptxas 能判 —— 实测是 **0x168**。
仓里已经有这种产物：`hacc/build/tests/e2e_byte_perm_funnel.ptx`
（`.u64, .u64, .u32, .u64, .u64, .u32, .u32, .u32`）—— 现在它卡在 `prmt.b32`，
所以这个错**还没在 e2e 上暴露**，属于「编得出来但算错」那一类。

## 跑法

```bash
python3 probe.py        # → param-layout.txt
```

输出快照：[`param-layout.txt`](param-layout.txt)。

## 结论

| 签名 | 实测 `c[0x0][...]` | 读法 |
| --- | --- | --- |
| `.u32 a, .u64 b, .u32 c` | `0x160, 0x168, 0x16c, 0x170` | **u64 按 8 对齐**（不是 0x164） |
| `.u64 a, .u32 b, .u32 c` | `0x160, 0x164, 0x168, 0x16c` | 老的 `nv_info` 规则在这条上是对的 |
| `.u32 a, .align 16 .b8 s[12], .u32 b` | `0x160, 0x170, 0x17c` | 显式 `.align` 优先（u32 之后跳到 0x170） |
| `.u32 a, .b8 s[8], .u32 b` | `0x160, 0x164, 0x16c` | `.b8[N]` **默认只到 4 对齐**（不是按 size） |
| `.u32 a, .b8 s[12], .u32 b` | `0x160, 0x164, 0x170` | 同上（`0x164+12 = 0x170`） |
| `.u32 a, .b8 s[3], .u32 b` | `0x160, 0x164, 0x168` | 同上（`0x164+3 → 4 对齐到 0x168`） |

**统一后的规则**（`ctxas/ptx/param_layout.cpp` 是唯一实现）：

```
每个参数按自己的对齐落位：
  * 显式 `.align N`（N>1）→ 用它；
  * `.b8[N]` 数组（struct）→ 默认 4；
  * 标量 → 自身大小（u64 → 8）。
起点 = 0x160（这里只算相对偏移，从 0 起）。
```

## 复现时的坑

- 参数**没人用**时 ptxas 会把 `ld.param` 折掉 → 探针里每个参数都 `st.global` 存一下
  （第一版就没匹配到任何 `c[0x0][...]`）。
- `.b8 s[N]` 的 param 名在声明里带 `[N]`，取名字要 `split("[")[0]`
  （写成 `[s[12]+0]` 会被 ptxas 判语法错）。
- `c[0x0][0x118]` 是全局内存描述符（`ULDC.64`），不是参数 —— 统计时剔掉。

## 落到哪

- 新增 `include/ctxas/ptx/param_layout.hpp` + `src/ptx/param_layout.cpp`（`ParamSlot{size, align}`）。
- `lower.cpp: collect_params` 改用 `ptx::param_offsets`（`Param.is_array` 用来给 `.b8[N]`
  默认对齐 4）。
- `cubin/nv_info.cpp` 改用同一个函数（`KernelParam{size}` → `ParamSlot{size, 0}`）。
- 断言：`tests/unit/test_param_layout.cpp`（5 组）+ `test_lower` 的 `check_param_offsets`
  （`(.u32,.u64,.u32)` 必须出现 `0x168`、**不得**出现 `0x164`）。
