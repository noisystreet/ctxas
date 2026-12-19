# `mov.u64 %rd, <shared 符号>`：shared 变量地址在 SASS 里是**立即数偏移**

`lower` 的头号阻塞是 `mov.u64 <符号地址>`（18 个 hacc 产物）。其中 8 个是 shared 符号
（`__shared_sdata` / `__shared_s16` / `__shared_sa` …）。「它该编成什么」不能猜 ——
用 ptxas 当 oracle。

## 跑法

```bash
sh probe.sh          # 5 个样本，ptxas -arch=sm_80 + nvdisasm
```

## 结论（实测，sm_80）

### 1. shared 变量地址 = **段内偏移的立即数**，不是寄存器值

```
mov.u64 %rd2, sdata;  st.shared.u32 [%rd2], %r1
→  STS [RZ], R0          （单个变量，偏移 0）
```

### 2. 多个变量按**声明顺序**累加大小（含对齐）

| 样本 | 声明 | SASS |
| --- | --- | --- |
| two | `a[512]`、`b[256]` | `STS [RZ]` → a=0；`STS [0x200]` → b=**0x200**(512) |
| three | `s16[512]`、`s8[256]`、`s4[128]` | 0 / **0x200** / **0x300** |

→ **偏移 = 前面所有变量按对齐累加后的大小**。

⚠️ **文档没规定这个**（PTX ISA 9.5 只说「address is an offset in the state space」，
第 2185 行）—— 排布顺序是 ptxas 实现细节。**所以必须实测，不能凭文档**。

### 3. 地址被算术使用时，偏移直接折进立即数

```
mov.u64 %rd2, sdata;  add.s64 %rd3, %rd2, 8;  st.shared.u32 [%rd3], %r1
→  STS [0x8], R0
```

→ **`mov` + `add` 的链可以整体折成一条带偏移的 `STS`**。

### 4. 动态 shared（`.extern .shared`）走 **uniform register**，不是立即数

```
.extern .shared .align 4 .b8 s_dyn[];
mov.u64 %rd2, s_dyn;  add.s64 %rd3, %rd2, %rd1;  st.shared.u32 [%rd3], %r1
→  ULDC UR4, c[0x0][0x160]
   STS [UR4], R0
```

→ 动态 shared 的基址在**参数区**（`c[0x0][0x160]`，即第 1 个参数），用 `ULDC` 装进
uniform register。**这条路径 ctxas 现在没有**（`Op::Uldc64` 有，但 `STS [UR]` 没有）。

## 对 ctxas 的启示

| 形态 | 数量 | 可行性 |
| --- | --- | --- |
| `mov.u64 %rd, __shared_*`（静态） | 7 | ✅ 可做：算偏移 → `IMAD.MOV.U32` 立即数 |
| `mov.u64 %rd, s_dyn`（动态） | 1 | ❌ 需 `ULDC` + `STS [UR]`，另开一条 |

**但注意**：`mov.u64` 在 hacc 产物里**从不单独出现** —— 后面总跟 `add.s64` / `st.shared` /
`cvta.shared`。而 `st.shared` / `ld.shared` / `cvta.shared` **ctxas 都还不支持**。
所以：

> **做完 `mov.u64 <shared 符号>` 不会让任何一个产物通过** —— 下一个阻塞立刻是
> `st.shared` / `add.s64` / `cvta.shared`。

（实测：把 18 个产物的 `mov.u64` 临时改成 `mov.u32` 后，**没有一个能过** —— 每个都立刻
卡在下一个阻塞，见 `docs/TODO.md` 的「`mov.u64` 不是独立收益」那条。）

## 未验项

- 架构差异（sm_89 / sm_100 的 shared 偏移规则是否相同）—— 只测了 sm_80
- 变量**对齐**对偏移的影响（样本 3 三个变量都是 16 对齐，没测不同对齐的组合）
- 动态 shared 的 `ULDC` 偏移是否恒为 `0x160`（取决于参数布局）
