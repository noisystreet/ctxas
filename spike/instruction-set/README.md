# 指令表：hacc 到底产出哪些 PTX 助记符

R3（未知指令名）的白名单**只能**从这里来 —— 凭记忆列一份，就是把 hacc 的正常产物误杀。

## 跑法

```bash
python3 collect_mnemonics.py ../hacc/build        # 语料 = hacc 全部产物
```

输出快照：[`mnemonics.txt`](mnemonics.txt)（98 个 `.ptx` → **40 种基础助记符**）。

## 结论

40 种基础助记符（按出现次数排序见快照）。**只管基础名**：`ld.global.nc.f32` 的 base 是 `ld`。

## 三个必须记住的实测（都是自己踩出来的）

1. **按 `;` 切语句，不能按行**。hacc 的 assert 失败路径是 `trap; exit;` —— 一行两条指令。
   第一版按行统计，于是 `exit` 根本不在表里；拿它当白名单去普查，真产物
   `e2e_assert_fail.ptx` 立刻被判「未知指令 exit」。
2. **跨行实参不是指令**。`call.uni (retval0),` 折行后是 `forward_use,` / `(` / `param0`；
   第一版把它们统计成了 `param0`、`rec_sum`、`setv` 这样的「指令」。
3. **向量操作数里的 `{` 不是块边界**。`st.shared.v4.f32 [%rd1], {%f1, %f2, %f3, %f4};`
   —— 检查器第一版把 `{` 当语句边界，随后每个寄存器都被当成指令名，
   **98 个产物里 17 个误报**。

## 判据：普查零误报

```bash
for f in $(find ../hacc/build -name '*.ptx' | sort); do
  ./build/ctxas check "$f" 2>&1 | grep '未知指令'
done
```

实测：`files=98 with_unknown=0`。

## 已知边界

- 白名单只覆盖**基础助记符**。修饰符链拼错（`ld.globle`）抓不到 —— 组合开放、无可核对表。
  这类错在 hacc 侧几乎都是「内建名写错」，会退化成 `.extern .func`，由 R1 接住。
- 语料是**当前** hacc 产物。hacc 新增能力产出新助记符时白名单必须同步扩：
  重跑本脚本 → 更新 `src/check/mnemonic.cpp` 的 `kMnemonics` → 普查确认零误报。
- 普查用的是 `hacc/build/` 里的产物（随 hacc 构建刷新）。语料变了要重新冻结 `mnemonics.txt`。
