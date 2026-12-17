# M-b 能力盘点：`ctxas lower` 现在到哪、下一步做什么

> **这是 2026-12-12 的盘点快照**（基线 `9ea19c3`）。之后三项缺口都已推进：① 的控制流、
> ② 的 `setp`、③ 的 f32 全部落地。**现状与后续待办以 [TODO.md](TODO.md) 为准**；
> 本文保留当时的判断与踩坑记录，别再当「当前进度」读。

日期：2026-12-12。基线 `9ea19c3`。

## 盘点方法

造三类「比现有用例复杂一点」的 PTX，跑 `ctxas lower`，看它掉在哪：

| 用例 | 内容 | 结果 |
| --- | --- | --- |
| `fp32.ptx` | `mul.f32` / `add.f32` / `st.global.f32` | ❌ `不支持的参数类型（参数 p1）` |
| `branch.ptx` | `setp.eq.u32` + `@%p1 bra L1` | ❌ `不支持的语句：setp.eq.u32` |
| `loop.ptx` | `L1:` 标签 + `bra L1` | ❌ `不支持的语句：L1:` |

## 三个缺口

### ① 标签 + 分支（`L1:` / `bra`）

**价值最高**：没有它，任何带 `if` / `for` 的 kernel 都编译不了。现有的 5 个用例全是直线代码。

### 状态：编码已完成，剩下的是结构改造

`spike/mb-branch/` 把编码全测出来了，并且已经落进 `src/sass/`：

```
Op::Bra = 0x0947            Insn 加 pred(0..7) + pred_not
word0 = base | (pred<<12) | (pred_not ? 0x8000 : 0)
word1 = 目标 - 自身 - 16     （有符号字节偏移）
word2 = 0x03800000           （与 EXIT 同值）
```

单测覆盖 5 种谓词 + 负偏移，`make check` 全绿。

**`emit-text` 侧已经做完**（`parse.hpp` / `parse.cpp`）：认标签、认 `BRA <标签>`、
认谓词前缀 `@P0` / `@!P0`，`parse_text` 改两遍算偏移。单测覆盖前向 / 后向 / 谓词三种。

**`lower.cpp` 也接上了**：认 `L1:`（tokenizer 把冒号一起切成一个 token）、
`bra` / `bra.uni` → `Op::Bra`，偏移由 `resolve_branches()` 在全部指令发完后统一回填。
`to_string(Bra)` 输出 `BRA <有符号偏移>`。

现在 ① 已经能跑通「PTX 带标签 → SASS 带 BRA」，单测 + 反向验证据过。
**还差**：`setp` + `@P BRA`（②），没有它 `bra` 只能无条件跳，写不出真正的 `if`。

### 设计：偏移的「谁算」定在 `emit-text` 侧

最直接的想法是 `lower` 自己算偏移。但那样要改 `Emitter` 的产出方式
（现在是边解析边往 `std::string` 里追加文本，没有「先出全部指令、再回填」的阶段）。

**换个切法**：让 `lower` 只输出**标签名**，偏移留给 `emit-text` 算 ——

```
lower 输出:       .L_x_0:
                  BRA .L_x_0
emit-text 解析:   第一遍收标签 -> 指令索引
                  第二遍遇到 BRA .L_x_N 时算 (label_idx - cur_idx) * 16 - 16
```

这样两处改动都小：

| 文件 | 改动 |
| --- | --- |
| `src/codegen/lower.cpp` | 识别 `L1:` 行（输出 `.L_x_N:`）；`bra L1` → `BRA .L_x_N` |
| `src/sass/parse.hpp` | `ParseResult` 加 `std::string branch_target` |
| `src/sass/parse.cpp` | `parse_insn` 认 `BRA <非数字>`；`parse_text` 改两遍 |

**为什么偏移放 `emit-text` 而不是 `lower`**：
- `lower` 输出的是**文本**，文本里出现的指令条数不一定等于 PTX 语句数
  （一条 PTX 可能展开成多条 SASS，比如 `shl` → `SHF.L`），所以 `lower` 侧算偏移
  也得先攒完所有指令 —— 那才是真正的两遍改造，改动更大；
- `emit-text` 的输入**就是**指令序列，一行一条，索引天然可得，两遍几乎是白送。

**风险**：`parse_text` 的 CCN 会涨（两遍 + 标签查表），需要拆成
`collect_labels()` + `resolve_branches()` 两个函数。

### ② `setp`（谓词设置）

**编码已落地**（`Op::IsetpReg` = 0x720c / `Op::IsetpImm` = 0x780c、`CmpCode` 八值）。

| 字段 | 位置 |
| --- | --- |
| 第一源 Ra | word0 的 byte3（bit 24..31） |
| 第二源 | word1（寄存器号或立即数） |
| 比较码 | word2 的 bit 12..14（`code << 12`） |
| 目标谓词 | word2 的 bit 17..19（`pred << 17`） |
| word2 骨架 | `0x03f00070` |
| 控制字 | `0x000fe400`（**不同于**其余指令的 `kControlWord`） |

**比较码八个值全部实测**：`F=0 LT=1 EQ=2 LE=3 GT=4 NE=5 GE=6 T=7`。

验证办法值得记一笔：**不能从 nvcc 产物反推**。ptxas 对比较做 De Morgan，
`a < b` 一律编成 `ISETP.GE` 并把用它的地方（selp 两臂 / bra 方向）一起翻过来，
所以产物里根本看不到 LT/LE/EQ。改成只动已编译字节、让 nvdisasm 判定之后才测到
（`spike/sass-pred/probe_cmpcode.py`）。

**`lower` 侧也接上了**：

- `.reg .pred %p<N>` 走**独立的谓词池**（P0..P7，不参与通用寄存器分配），按声明顺序编号；
- `setp.<rel>.u32 %p, a, b` → `ISETP.<rel>.U32.AND Pn, PT, Ra, Rb, PT`；
- `@%p bra L` / `@!%p bra L` → `@Pn BRA` / `@!Pn BRA`。

现在 `if` 能编译成真正的条件跳转了。单测 + 反向验证据过。

**golden 接线已完成**：`parse_isetp` + `parse_control` 让 `parse_insn` 认得
`ISETP.<rel>.U32.AND Pn, PT, Ra, Rb, PT`，6 张 `isetp_*` 表已进
`test_sass_encode` 的双档断言（前 12 字节 + 语义文本）。

golden 一接上就抓到两件事：

1. **BRA 的 word2 一度被改错**：`272e07f` 拿「跳到自己」的死代码 BRA（`w2=0x0383ffff`）
   当样本改了常量，而两条**真**条件分支（`@!P0 BRA +0x220` / `@!P1 BRA +0x120`）
   都是 `0x03800000`。已回退。
   > **2026-12-13 订正**：`0x0383ffff` 不是「死代码异类」—— 它是**负偏移的符号扩展**
   > （偏移高位在 w2 的低 18 位：正偏移 0、负偏移 `0x3ffff`）。那条「跳到自己」只是
   > `imm=-16`。回边（真代码）实测同样 `0x0383ffff`，见 `spike/sass-pred/README.md` 的订正节。
   > 当时「死代码样本不能代表正常编码」这句话对**别的**字段仍成立，但在这里恰好反了。
   `word3` 则确实随调度变（真分支 `0x000fea00` / 死代码 `0x000fc000`），
   所以这一层继续用 `kControlWord` 简化值，不做对照。
2. **word3 那条断言原是自证**（「等于我们自己的 kControlWord」）。
   但这一层本来就不做调度，word3 是简化值，不该对照 ptxas ——
   改成按 op 对照「我们声明过的值」，既不冒充 golden，也不许悄悄漂。

**测试上的一个坑**：第一版用例只用了 `%p1`（编号 0），而 P0 的编码恰好是 0 ——
「谓词没回传」和「正确回传 P0」编出来一模一样，反向验证红不了。
改成 `%p2`（编号 1）之后才真的能验。**断言要挑「默认值不等于正确值」的输入。**

**另外两张表**（`isetp_imm` / `bra_cond`）也已接上：

- `isetp_imm`：立即数源（`ISETP.GE.U32.AND P1, PT, R2, 0x3, PT`），走通用循环。
  它的 `w0 = 0x0200780c` —— `0x780c` 是 imm 源 opcode，高字节是 `src1(R2) << 24`。
- `bra_cond`：真条件分支。文本是 `@!P0 BRA \`(.L_x_0)`，偏移要靠上下文算、单条 parse
  恢复不出，所以**不进通用循环**，用 `test_bra_cond_golden()` 单独测（imm 从 golden 的
  word1 反读，只比前 12 字节）。表里有三行：正偏移两行 + **负偏移（回边）一行**
  （`@P0 BRA -112`，`w2=0x0383ffff` —— 见上面的订正）。
  反向验证过：把 word2 的符号扩展去掉，`test_sass_encode` 与真机 `u32_loop_e2e` 双双红。

**死代码样本**：造 `bra_cond` 时先用的是 `@p bra` 的 inline PTX，ptxas 把它优化成了
`@P0 IMAD.MOV`（谓词化加法），只剩函数末尾一条「跳到自己」的 BRA。那条的
`w2=0x0383ffff` / `w3=0x000fc000` —— **w2 其实与回边一致**（它就是 `imm=-16`），
`w3` 才是调度差异。真样本要用循环（`for` 的回边）才逼得出来。


### ③ `f32` 参数与浮点运算（✅ 已完成 2026-12-11）

**当时的现状**：参数类型只认 `.u64` / `.u32`；浮点运算（`FMUL` / `FADD` / `FFMA`）完全没碰。

**已确认（spike，2026-12-11）**：`.f32` 与 `.u32` 参数的 `.nv.info` **逐字节相同**。

```
u32: k(float* o, unsigned int a)  -> .nv.info.k 80B  031bff00... 041c0400 60000000
f32: k(float* o, float a)         -> .nv.info.k 80B  031bff00... 041c0400 60000000
```

KPARAM 的 size tag 不区分浮点/整型，都按 4 字节算。**所以 `build_nv_info` 不用改**，
`f32` 与 `u32` 走同一条路径。

**落地情况（2026-12-11）**：`ld.param.f32`（复用 `MOV` 常量 bank）、`FADD` / `FMUL` 三种源形态
（reg / imm / const）都已进 `src/sass/`，golden 双档 + 真机 e2e（`f32_e2e_add` / `f32_e2e_mul`）
+ 反向验证齐备。**仍缺** `FFMA`、`mul.f32` 的立即数源（`refine_fp_op` 会明确报错、不静默）。

复现：`spike/nv-info/dump_params.py`（改 `.cu` 的参数类型即可）。

## 建议顺序（历史记录：四条都已执行完）

1. ~~① 的 spike~~（BRA 编码 + 分支距离差分）→ 2026-12-10
2. ~~① 的实现~~（两遍结构 + BRA 编码）→ 2026-12-10
3. ~~② 的 spike + 实现~~（ISETP 编码 + 谓词寄存器字段）→ 2026-12-10
4. ~~③ 的 spike + 实现~~（`f32` 参数元数据 + FADD/FMUL）→ 2026-12-11

**下一步不在本文** —— 见 [TODO.md](TODO.md) 的「指令（`lower`）」一节：`ld.global` 最靠前。

## 一个提醒

现有的 5 个 e2e 用例全是 `ld.param` → 整数运算 → `st.global` 的直线代码。
**不要因为「5 个都过」就以为 lower 接近完成** —— 控制流和浮点这两大块是零覆盖。
这次盘点就是为了把这件事说清楚。
