# 操作数个数与位宽：R4 规则表的证据来源

R4（`docs/rules.md`）的两张表都不能凭记忆写 —— 计划里原写的「`bar.red` 三操作数」就被
这里的普查当场打掉（hacc 既产 3 个操作数的也产 2 个操作数的）。

## 跑法

```bash
python3 collect_arity.py ../../../hacc/build      # 语料 = hacc 全部产物 → arity.txt
sh probe_width.sh                                 # ptxas 位宽口径的 oracle → ptxas-width-probe.txt
```

输出快照（都已入库）：[`arity.txt`](arity.txt)、[`ptxas-width-probe.txt`](ptxas-width-probe.txt)。

## 结论一：按基础助记符收「允许的个数集合」

99 个产物、195 个不同的**全名**。聚到基础助记符（40 个，与 R3 的 `kMnemonics` 同一组）后，
个数分布只有 4 个全名不唯一：

| 全名 | 实测个数 |
| --- | --- |
| `bar.red.and.pred` / `bar.red.or.pred` / `bar.red.popc.u32` | **2 或 3**（`ia.ptx` 是 2 个，`e2e_sync_red.ptx` 是 3 个） |
| `call.uni` | 2（无返回值）或 3（有返回值） |

因此表写成「位掩码集合」而不是固定数字：`atom` {3,4}、`bar` {1,2,3}、`cp` {0,1,3}、
`wmma` {2,4}、`call` {2,3}，其余 35 个都是单值。

## 结论二：位宽要分「访存」和「算术」两档（ptxas 当 oracle）

hacc 的真实产物里就有 `ld.local.u32 %rd11, [%rd7];`（**宽**寄存器装 32 位读）、
`ld.local.u8 %rs2, ...`（`.b16` 装 u8）。所以「寄存器必须等宽」会把 **6 个产物误杀**
（`e2e_int_builtins` / `e2e_compound` / `e2e_recursion` / `e2e_wmma_half` / `spike_rec/shapes` /
`spike_printf/vprintf_args`），第一版实现就是这么翻的车。

逐条问 ptxas（`probe_width.sh`，输出见 `ptxas-width-probe.txt`）：

| 形态 | ptxas 13 / sm_80 |
| --- | --- |
| `ld.global.u32 %rd1, [%rd0];`（宽） | **接受** |
| `st.global.u8 [%rd0], %rd1;`（宽） | **接受** |
| `ld.global.u64 %r1, [%rd0];`（窄） | 拒绝 `Arguments mismatch for instruction 'ld'` |
| `st.global.u64 [%rd0], %r1;`（窄） | 拒绝 `Arguments mismatch for instruction 'st'` |
| `add.u64 %r1, %rd0, 1;`（窄） | 拒绝 `Arguments mismatch for instruction 'add'` |
| `add.u32 %rd1, %rd0, 1;`（**宽**） | 拒绝 `Arguments mismatch for instruction 'add'` |

**判据**：访存（`ld`/`st`）只拦「窄了」；算术要求等宽（宽窄都拦）。
`mul.wide.*` 的目的位宽是源的两倍，整条跳过。位宽只看能用 `.reg` 声明**证明**的寄存器 ——
未声明（`%tid.x` 这类特殊寄存器）/ 同名键声明冲突 / `.pred` 一律放行。

## 判据：普查零误报

```bash
for f in $(find ../hacc/build -name '*.ptx' | sort); do
  ./build/ctxas check "$f" 2>&1 | grep -E '操作数个数|位寄存器'
done      # 实测：99 个产物、0 条 R4 诊断
```

## 已知边界

- 表按**基础助记符**收，全名之间的差别（`atom.global.cas` 是 4 个、其余 atom 是 3 个）不区分
  —— 取并集，宁可少报不误杀。
- 表外助记符放行：hacc 新增指令形态时**重跑普查**再改 `src/check/operand.cpp` 的 `kArity`。
- 位宽白名单里没有 `cvt`（两个后缀：先目的后源）、`wmma`（向量组操作数）、
  `call`/`cp`/`bar`/`vote` —— 这些的位宽口径没验过，不猜。
- 语料是**当前** hacc 产物；hacc 产物变了要重冻结 `arity.txt` 与 `ptxas-width-probe.txt`。
