# 加一条 SASS 指令：改哪里、怎么验

> 这份文档来自实际加 `BRA` / `ISETP` / `S2R` 三轮的经验。**漏掉任一步都会留下
> 半成品**——最常见的是「能 lower 但 emit-text 读不回」和「测试全绿但没在测」。

## 0. 先定编码，别猜

`nvdisasm` 只反汇编、不给 opcode 数值，所以编码**必须实测**。两条路：

**（a）造源码样本差分** —— 适合 ptxas 会正常发射的指令：

```bash
nvcc -cubin -arch=sm_89 k.cu -o k.cubin && nvdisasm -c k.cubin
```

**（b）改已编译字节让 nvdisasm 判定** —— 适合 ptxas 不发射、或想一次测多个变体的
指令（`ISETP` 的六个比较码、`S2R` 的八个 SR 编号都是这么来的）：

```
抠出已知指令的 16 字节 -> 改怀疑的字段 -> 重新喂 nvdisasm -> 看它判成什么
```

**关键是问对问题**：ptxas 产物回答「它选择发射哪条指令」，`nvdisasm` 回答
「这 16 字节解码成哪条指令」。**只有后者能确定编码**。

样本放进 `spike/<名字>/`，复现脚本一起入库。

## 0.5 表驱动分派：**加指令 = 加一行**

2026-12-20 起，四处分派已经从 if 链换成了**表**（原来那几串 if 的 CCN 都顶着 10，
每加一条指令都先得抽函数）。新加指令时**只要在表里加一行**，不必再动分派函数：

| 分派 | 在哪 | 表的形态 |
| --- | --- | --- |
| `lower`：助记符前缀 → 发射函数 | `lower.cpp: Emitter::emit_other` 的 `kHeadTable` | `{前缀, 成员函数指针}`，**顺序即优先级** |
| `parse`：助记符前缀 → 解析函数 | `parse.cpp: parse_by_table` 的 `kTable` | `{前缀, ParseResult(*)(mnemonic, operands)}` |
| `parse`：助记符 → `Op` | `parse.cpp: op_from_mnemonic` 的 `kTable` | `{前缀, 是否要求整体相等, Op}` |
| `encode`：`Op` → **w2** | `encode.cpp: word2_for` 的 `kTable` | `{Op, uint32_t(*)(const Insn&)}`，**49 个 Op 全覆盖**（2026-12 合并：原 `word2_of_reg` / `word2_unary` / `word2_special` / `word2_of_mem` 四张） |
| `encode`：`Op` → w0 / w1 | `encode.cpp: word0_special` / `word1_for` 的 `kTable` + 通用路径 | 同上（**还没并**，见 TODO） |
| `encode`：`Op` → 文本 | `encode.cpp: to_string_special` / `format_reg_insn` 的 `kTable` | `{Op, std::string(*)(const Insn&)}` |
| `lower`：`ld.*` / `st.*` 前缀 → 函数 | `lower_mem.cpp: emit_load` / `emit_store` 的 `kTable` | `{前缀, 成员函数指针}` |
| `lower`：算术助记符 → op/参数 | `lower_arith.cpp: arith_op` 的 `kTable` | `{前缀, 是否 .f32, Op, lut, negate}` |

⚠️ **表里的顺序是优先级**：`mul.wide.` 必须排在 `mul.` 之前。写反了不会编译报错 ——
反向验证时实测过：把 `mul.` 提到前面 → `mul.wide.s32` 被当成普通 `mul.`，
`test_lower` 与 `u32_mulwide_e2e` 一起红。

到 2026-12-20 第二轮，**所有「按指令分派」的链都换完了**（CCN=10 的函数 20 → 12，
剩下的 12 个是 CLI 参数解析 / cubin writer / `reg_of` / `pred_of` / `emit_ld_param` 这类
**不是**按指令分派的）。例外：`emit_load` 里的 `cvta.` 仍在表外 —— 它的报错文案是
覆盖率统计的分类键（「不支持的 cvta 形态」），进表会改文案。




## 1. `include/ctxas/sass/instruction.hpp`

```cpp
enum class Op : std::uint16_t {
    ...
    YourInsn = 0xXXXX,   // 注释写清依据（spike 目录 + 哪张表）
};

struct Insn {
    ...
    // 新指令需要的字段。**注释必须写明它落在哪个 word 的哪个 bit**，
    // 以及为什么这么做（实测依据）。三个月后没人记得 0x3f26070 是什么意思。
    std::uint8_t your_field = 0;
};
```

如果新指令属于某一类（像 `is_isetp`），加个谓词函数。

## 2. `src/sass/encode.cpp`

四个地方：

| 函数 | 要不要改 |
| --- | --- |
| `word0_for` | dst/第一源在这里 |
| `word1_for` | 第二源（寄存器号或立即数）；无源就返回 0 |
| `word2_for` / `word2_of_reg` | 修饰域 |
| `word3_for` | 控制字。**默认 `kControlWord`**，只有实测不同才单列 |
| `to_string` | 不加就不能 `lower` 出文本 |

**CCN 陷阱**：`word2_of_reg` 的 switch 已经 17 个 case，接近阈值（10 是按函数算的，
但 case 多了会超）。新加的**不要塞进那个 switch**，开 `word2_for` 顶层分支：

```cpp
if (insn.op == Op::YourInsn) {
    return ...;
}
```

**常量放哪**：如果是全指令共用的控制字，提到 `instruction.hpp` 命名常量；
如果只这一条指令用，就地写 + 注释出处。

## 3. `src/sass/parse.cpp`

**这一步最容易漏**。`lower` 输出文本 → `emit-text` 要读回来，不写 `parse` 就报
「第 N 行解析失败」。加：

```cpp
ParseResult parse_yourinsn(const std::vector<std::string>& ops) { ... }
```

并在 `parse_insn_body` 里加一条分派。**注意 CCN**：如果已经接近阈值，把
「同类指令」合并进一个入口（`parse_control` 就是这么来的）。

**验证**：`ctxas lower x.ptx -o x.sass && ctxas emit-text x.sass -o x.bin` 要能跑通。

## 4. `src/codegen/lower*.cpp`（按族选文件）

2026-12-20 起 lower 是**三个 TU**（同属 `ctxas::codegen::lower_detail`，声明在
`lower_internal.hpp`）：

| 文件 | 放什么 | 行数 |
| --- | --- | --- |
| `lower.cpp` | 骨架：阶段驱动 / 寄存器·谓词分配 / CFG 活跃性 / 公共小工具；`mov` `cvt` `setp` `bra` `ntid` `cvta` | 1520 |
| `lower_arith.cpp` | 算术族：`arith_op` `emit_arith(_64)` `emit_mul_wide` `emit_mad` `emit_shr` `emit_imnmx` | 364 |
| `lower_mem.cpp` | 访存族：`ld.*` `st.*` `ld.param` `bar.sync` `emit_load` `emit_store` | 504 |

新助记符先认族、再挑文件；跨族都要用的东西（常量/结构/辅助函数）放到
`lower_internal.hpp` 的声明里、定义仍在原文件。

让 `lower` 认对应的 PTX 语法：

- 新助记符 → 在 `emit_stmt` 里加分支（注意 CCN，必要时抽 `emit_xxx` 函数）
- PTX 的特殊名字（`%tid.x` 这类）→ 加映射表。**只列实测过的编号**，没验的不猜

## 5. golden 表

两种写法，按情况选：

**（a）进通用循环** —— 如果 `to_string` 的输出能被 `parse_insn` 完整还原：

```bash
# spike/<name>/gen_golden.py 生成 tests/golden/sass/<name>.txt
# 然后把名字加进 test_sass_encode.cpp 的 kGoldenFiles[]
```

**（b）单独测试** —— 如果文本里有**依赖上下文的量**（比如 `BRA `(.L_x_0)` 的偏移
要靠标签算）。参考 `test_bra_cond_golden()`：imm 从 golden 的 hex 反读，只比前 12 字节。

**制表符陷阱**：生成脚本里写 `f.write(f"{text}\t{hex}\n")` 时，如果用 heredoc
`<<'EOF'` 写 python 源码，`\t` 可能是**字面两个字符**。生成完用 `cat -A` 看一眼，
数据行结尾应该是 `^I` 而不是 `\t`。

## 6. 反向验证（**不能跳**）

改一处**真正破坏语义**的地方，确认测试变红，且**报错指向你预期的位置**：

| 指令 | 注入什么 | 期望 |
| --- | --- | --- |
| ISETP | `cmp << 12` → `<< 13` | 形态档报出 `7010f003` vs `7020f003` |
| BRA | word2 改回错值 | `bra_cond` 三条断言红 |
| 谓词 | `insn.pred = pred` → `7` | `@P1 BRA` 变 `BRA` |
| S2R | `sr` 写死 0 | 多线程 e2e 实得 0 |

**注意**：注入要让**编译通过**（否则测的是旧二进制）。比如把参数改常量会触发
`-Werror=unused-parameter`，得配 `(void)param;`。

**还有一层**：如果指令用于 GPU 执行，**加一个反向的 kernel**（像 `setp.eq` 改成
不可能成立的值），确认 e2e 真的在测那条路径。

## 7. 收尾

- [ ] `make check` 全绿（先 `make fmt`）
- [ ] `CHANGELOG.md` / `docs/mb-gaps.md` 当轮更新
- [ ] spike 的结论写进 README（**不是只留脚本**）
- [ ] 如果涉及多线程 / 新地址空间，补一条 e2e

## 一张速查表

| 步骤 | 文件 | 漏了会怎样 |
| --- | --- | --- |
| 编码 | `instruction.hpp` + `encode.cpp` | 编不出来 |
| 解码 | `parse.cpp` | `emit-text` 报「解析失败」 |
| 翻译 | `lower.cpp` | `lower` 报「不支持的语句」 |
| 断言 | `tests/golden/` + 测试代码 | 改了编码没人发现（像 BRA 的 word2） |
| 反向 | —— | 测试是自证的，全绿但没在测 |
