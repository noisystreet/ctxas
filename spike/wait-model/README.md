# 等待模型：控制字 w3 的字段，与「谓词写后 3 拍才能读」

**起因**：`setp.eq.s64` 的 EQ 快路在真机上是错的 —— 两条 ISETP **相邻**时，第二条读
第一条刚写的 P6 得**旧值**（比较恒假 → `min_shared64.ptx` 结果 0）。上一轮临时垫了一条
`NOP` 绕过，根因未知。本轮把它查清。

跑法：`python3 fields.py <cubin> [--show LDS]` → 快照 [`fields-out.txt`](fields-out.txt)
（语料 `../hacc/build/tests/e2e_sgemm_o2.ptx` 的 ptxas 产物，264 条指令）。

## 1. 控制字 w3 的字段布局（Volta+）

| 位 | 字段 | 说明 |
| --- | --- | --- |
| 9..12 | **stall** | 发射下一条之前等几拍 |
| 13 | yield | |
| 14..16 | 写屏障 | 7 = 不用（0..5 是屏障号） |
| 17..19 | 读屏障 | 7 = 不用 |
| 20..25 | **等待掩码** | 6 位，对应 6 个屏障 |
| 26..29 | reuse | |

**怎么定的**（不是猜的）：把 ptxas 的 264 条 w3 按这个切法解一遍，`wbar=7`/`rbar=7` 占绝大多数
（**7 = 不用**，正好对上 `kControlWord` 0x000fc000 拆出来就是「无屏障 + stall 0」）；
`kIsetpWord3` 0x000fe400 拆出来是 **stall=2 + yield=1**；再拿我们已知的两条真机事实核对：
`stall=0` 的 `kControlWord` 能跑对 67 个用例、而 ISETP 的 stall=2 不够。

## 2. ptxas 的 load→use 用**屏障**，不用 stall

`fields-out.txt` 里 `LDS R11, [R13+UR4]` 的 `wait=0x01`，`LDS.64 R8, …` 的 `wbar=1`、
`IADD3 R14, …` 的 `wait=0x01` —— 生产者在 **wbar** 上挂一个屏障号，消费者在 **wait**
掩码里等它。**ctxas 现在没实现屏障**（全仓只有 `kControlWord` 的「不用」）。

## 3. 谓词 RAW 要多少拍（逐位扫描，真机）

法：临时给 `word3_for` 加一个环境变量掩码（OR 进 w3），对 `min_shared64.ptx` 的 e2e
逐位扫 32 个位。

| 掩码 | 结果 |
| --- | --- |
| 基线（stall=0 / ISETP stall=2） | ❌ 0（期望 42） |
| bit 9（+1 拍） | ✅ |
| bit 10（对其他指令 +2 拍；ISETP 本来就有这一位） | ✅ |
| bit 13（yield） | ✅ |
| 其余 29 位 | ❌ |

细化（`CTXAS_STALL=<n>` + 只对某类指令加）：

| 只给谁加 | n=0 | 1 | 2 | 3 | 4+ |
| --- | --- | --- | --- | --- | --- |
| ISETP/FSETP | ❌ | ❌ | ✅ | ✅ | ✅ |
| 其他指令 | ❌ | ✅ | ✅ | ✅ | ❌（**异常，见 §5**） |

结论：**相邻的谓词 RAW，把前一条（ISETP）的 stall 从 2 抬到 4（+2 拍）就稳定通过**
（各配置重复 5 次结果一致）。所以 `apply_wait_model` 取 `kWaitsAfterPred = 2`。

## 4. 实现

- `encode.cpp: apply_wait_model(std::vector<Insn>&)`：扫相邻两条，若前一条**定义**了谓词 P
  （ISETP/FSETP 的 dst，0..6）且后一条**读**它（ISETP 的合并谓词 / `.EX` 额外谓词、
  SEL/FSEL 与 BRA 的谓词），就把前一条的 `stall_extra` 设成 `kWaitsAfterPred`(2)。
- `Insn::stall_extra`（instruction.hpp）→ `word3_for` 把 `stall = 基准 + extra`（封顶 15）。
- **调用点在 `emit-text`**（`run_emit_text`）：`encode` 是逐条的、看不到邻居，而 `lower`
  产的是**文本**（stall 不进文本）—— 所以必须在产出字节那一侧、parse 完之后跑一遍。
- `lower.cpp` 里那个 EQ 快路的 `NOP` 已删（改成注释指向这里）。
- 判据：`u32_shared64_e2e`（真机 42）+ 反向验证（把 `apply_wait_model` 的调用注掉 → 0）。

## 5. 未验 / 异常（别当已解决）

- **load→use 完全是靠运气**：ptxas 用 `wbar` + `wait` 掩码，ctxas 没有。现在的 68 个用例
  都对，但那是 LDS 延迟恰好被别的东西盖住。**要做得补屏障模型**（下一步）。
- 「其他指令 +4 拍反而失败」这个非单调现象没解释（重复 5 次都是 FAIL → 不是噪声）。
  可能说明失败点不是「ISETP 写完要几拍」而是别的时序坑（例如 STS→LDS 同址）。
  记在这，等做屏障模型时一起看。
- 只处理了「相邻」这一种距离（距离 ≥2 时 ISETP 自带的 2 拍实测够用）。
- 没测「谓词被 BRA 读」那一档（`@P0 BRA`）—— 模型里写了，但没单独的真机判据。

## 6. 外部资料（联网查到的，2026-12）

同一个字段布局在社区逆向文档里也有 —— **和我们自己实测的位号逐位一致**，可以互相印证：

- [`lxe/inference-optimization` 的 `sm120-sass-control-code-hazard-model.md`](https://github.com/lxe/inference-optimization/blob/562aff78c221191d871df8601397b7aa915493bdd/techniques/low-level-gpu/sm120-sass-control-code-hazard-model.md)
  （原件存 `agent_space/ctxas-wait-model/hazard-model-lxe.md`）—— 溯源 Jia et al.（Volta/Turing 微基准）、
  Huerta et al.（MICRO'25，Ampere）。
- [`lucialuka/OpenAssembler` 的 `word.py`](https://github.com/lucialuka/OpenAssembler/blob/0ead55e237646331fdbcf2b7aaf432450997acdd/openassembler/isa/word.py)
  —— 位的绝对编号（128-bit 里 `stall=105..108`、`yield=109`、`wbar=110..112`、`rbar=113..115`、
  `wait=116..121`、`reuse=122..125`），换成我们的 w3（= bit 96..127）就是 **9..12 / 13 / 14..16 /
  17..19 / 20..25 / 26..29** —— 与 §1 一致。

**它们解释了本页 §3 的怪现象**，两条要点（第三方在 sm_120 / Ampere 上测的，**本机没复核**）：

1. **固定延迟的管线（ALU / FP / IMAD / ISETP …）硬件不做 RAW 检查**，只靠 stall 计数；
   而 **stall = 0 的语义是「等到一切都就绪」**（basalt 在 sm_120 上实测：128 级相依链
   stall 0 = 36.85 拍/条但**正确**，stall 1–3 = 4.9–5.9 但**错**，stall 4 起才对）。
   → 这就解释了为什么我们全仓用 `kControlWord`（**stall 0**）的 68 个用例一直是对的（慢但**安全**），
   而 `kIsetpWord3` 抄来的 **stall = 2** 是「精确值」：一短就静默错值 —— 正是 EQ 快路那条。
2. **谓词当「守卫」用（`@P0` 前缀）要长得多**：sm_120 上 `ISETP → @P1 IMAD` 要 **13** 拍才稳定
   （1–12 全错），而谓词当**数据**读（`SEL …, P1`）只要 5 拍。**我们的模型只盖了后者**。
   守卫那条在 ctxas 里走 `strip_pred_prefix` → 目前只落到 `bra` / `mem` 的谓词前缀，**没建模**。
3. 另一个约束（`word.py` 的 `control_valid`，nvdisasm sm_80 实测）：**bit 109 = 1（所谓 no-yield）
   时 stall 只能是 1..11**（0 / 12..15 被 nvdisasm 拒）。`kIsetpWord3` 的 bit13 正是 1 ——
   所以 ISETP 不能用 stall 0，「抬到 4」是当前可行的一条路。

> 许可 / 引用：这两份是社区文档，**不 vendor 进代码**（AGENTS 硬约束 6）——
> 位号我们自己已经在 `fields-out.txt` 里测过一遍；这里只作为交叉印证与「下一步该做什么」的线索。

## 7. 本轮续做：守卫谓词 + scoreboard（2026-12）

### 7.1 守卫谓词（`@%p bra`）—— **sm_89 上 stall 2 就够**（和外部资料说的 13 拍不一样）

新用例 `tests/cases/min_bra_guard.ptx`：`setp.eq.s32` → `@%p1 bra` → 两态结果（42 / 0），
e2e 两条判据 `u32_bra_guard_hit_e2e`（n=42→42）、`u32_bra_guard_miss_e2e`（n=1→0）。

量法：把 `kWaitsAfterPred` 依次设 0 / 1 / 2（ISETP 的 stall 2 / 3 / 4）都**通过** →
守卫这一档在 sm_89 上**不需要**额外拍（和「谓词当数据读」要 4 拍不同）。
hacc 的语料里带谓词前缀的**全是 `bra`**（131 条，普查过），所以这一档已覆盖。

> 外部资料在 sm_120 上量到 13 拍（`ISETP → @P1 IMAD`）—— 架构不同 / 用法不同（那是
> 谓词当**执行掩码**），**没在 sm_89 上复现**。我们的模型仍给它 2 拍（`is_branch` 已在
> `pred_uses_of` 里）—— 白给的保守，无害。

### 7.2 scoreboard（屏障）：`wbar` + `wait` 掩码

`encode.cpp: apply_scoreboards(std::vector<Insn>&)`（和 `apply_wait_model` 一样在
`emit-text` 里跑，encode 之前）：

- 只有**变长延迟的读**挂号：`LDG.E` / `LD.E` / `LDS` / `LDL`（64 位宽是成对的号）。
- 每个寄存器算一次「本段里最后一次被读」；屏障盖着的寄存器都过了那次读才释放号；
  6 个都占着时：先给当前指令 `wait_mask = 0x3f`（等全部）再复用 0 号。
- ⚠️ **有回边（负偏移 BRA）就不释放**：线性扫出来的「最后一次被读」看不见循环 ——
  循环里「先用、再装」的寄存器会被提前释放，下一圈的读就没有 wait（`has_backward_branch`）。
- 「可能被读」的寄存器集取**保守超集**（`dst` 也当读 —— 多等只是慢，少算会读旧值）。

实测（`min_shared64.ptx` 的字节）：

```
 7 stall=0 wbar=0 wait=0x00  LDS.64 R4, [RZ.64]
 8 stall=4 wbar=7 wait=0x01  ISETP.EQ.U32.AND P6, PT, R5, R7, PT
```

判据：单测 `test_scoreboards`（`LDS` 挂 wbar=0、消费者 wait 有那一位、且写进了 w3 的
bit14..16 / bit20..25）；反向验证：把 `word3_for` 里合并 wbar/wait 的那段注掉 →
`test_sass_encode` 2 条断言红 → 回滚绿。

⚠️ **没有 e2e 能抓到「缺 scoreboard」** —— 因为其余指令的 `kControlWord` 是 **stall 0**
（= 等到一切都就绪，见 §6），把洞盖住了。所以这条只有**形态判据**（单测），
**没有数值判据**；要让它能被数值抓到，得先把 stall 抬起来（还没做）。

## 8. 固定延迟要多少拍（sm_89 实测，2026-12 续）

两个 TODO 里的问题一起回答：**stall 0 是不是「等到一切都就绪」**，以及**各条管线要几拍**。

**量法**：临时给 `word3_for` 加 `CTXAS_FORCE_STALL=<n>`（把**所有**指令的 stall 顶成 n），
配 `tests/scripts/u32_e2e.py` 跑真机 —— 正确/错误直接看结果。
用例（都在本目录，`dep_*.ptx.txt` —— `.ptx` 被 .gitignore 挡了，所以加 `.txt` 后缀）；n=0 是默认基线：

| 链 | n=0 | 1 | 2 | 3 | 4 | 5+ | 最小 n |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `IADD3` 三连加（`dep_iadd.ptx.txt`） | OK | FAIL | FAIL | FAIL | FAIL | **OK** | **5** |
| `IMAD.MOV` → `IADD3`（`dep_mov.ptx.txt`） | OK | FAIL | FAIL | FAIL | FAIL | **OK** | **5** |
| `FMUL` → `STG`（`dep_fmul2.ptx.txt`） | OK | FAIL | FAIL | FAIL | **OK** | OK | **4** |
| `I2F` → `FMUL` → `STG`（`dep_fmul.ptx.txt`） | OK | FAIL | FAIL | FAIL | FAIL | FAIL（n≤15 全错） | **无解** |

结论：

1. ✅ **`stall 0` 确实是「等到一切都就绪」** —— 所有用例 n=0 都对。这是我们全仓
   `kControlWord` 那层安全网的**本机判据**（此前只有外部资料 sm_120 的说法）。
2. 整数管线（`IADD3` / `IMAD.MOV`）相邻 RAW 要 **stall 5**；`FMUL` 要 **4**。
   （外部 sm_120 说「IMAD/IADD3/FFMA/FADD/FMUL/LOP3/SHF 都 4 拍」—— 口径差 1，
   也可能架构不同；**以本机 5 为准**。）
3. ⚠️ **`I2F` → 消费者的那条链，任何 stall（≤15）都盖不住** —— n=1/2 得 3（读到旧值）、
   n≥5 得 0。**把 `I2F` 当 scoreboard 生产者也没救回来**（假设被推翻，原因未查）。
   说明 `I2F` 这类转换指令不是「固定延迟 + stall」能覆盖的；**要么它要 scoreboard 但
   我们放的位置不对，要么还有别的机制**。在查清之前：凡含 `I2F` 的链都只能靠
   **stall 0**（等一切）兜底 —— 即**不能把这类指令的 stall 抬起来**。

## 9. 把 4/5 拍写进模型（2026-12 续 3）

`apply_wait_model` 现在除了谓词 RAW（4 拍），也管**寄存器 RAW**：

- `register_latency(op)`：**只给量过的族**（§8）——整数管线（`IADD3` / `LOP3` / `SHF` /
  `IMNMX` / `SEL` / `PRMT` / `IMAD.*` / `IABS`）**5 拍**、`FMUL` **4 拍**；
  其余 **0 = 不动**（默认 stall 0 = 等到一切，安全）。
  ⚠️ **`I2F` 不在表里**（§8 第 3 条：任何 stall 都盖不住）。
- 判定：`writes_gpr(a)`（谓词/UR/无操作数/分支/访存读不算）× `scoreboard_uses(b)` 里有
  `a.dst` → 目标总拍数；再减去该 op 的基准 stall（ISETP/FSETP 自带 2，其余 0）= `stall_extra`。
- 判据：单测 `test_wait_model`（相邻整数 RAW → `stall_extra=5`；无依赖的一对 → 0）。

**这次有了数值判据**（上一轮还写着「缺 scoreboard 抓不到」——那是因为 stall 全是 0）：
反向验证把 `IADD3`/`LOP3` 的 5 改成 4 → **3 条真机 e2e 红**
（`u32_device_call_e2e` / `u32_fsetp_e2e` / `u32_mullo_e2e`）+ `test_sass_encode` 红 → 回滚绿。

剩下没覆盖的（下一步）：`FADD`/`FFMA`/`I2F`/`F2I`/`FRND` 的延迟没量 —— 它们现在**不抬 stall**
（= 仍走「等到一切」，安全但慢）；`I2F` 那条还挡着（`spike/wait-model` §8 第 3 条）。

## 10. 浮点族与 cvt 族的拍数（2026-12 续 4）

同 §8 的量法（`CTXAS_FORCE_STALL=<n>` + 真机 e2e；用例 `dep_fadd` / `dep_ffma` /
`dep_f2i` / `dep_frnd` / `dep_i2f`）：

| 链 | 0 | 1-3 | 4+ | 最小 n |
| --- | --- | --- | --- | --- |
| `FADD` → `FADD` | OK | FAIL | **OK** | **4** |
| `FFMA` → `STG` | OK | FAIL | **OK** | **4** |
| `FRND` → `STG` | OK | **OK** | OK | ≤1（**用例不敏感**，见下） |
| `F2I` → `IADD3` | OK | FAIL | **FAIL**（n≤15） | **无解** |
| `I2F` → `STG` | OK | FAIL | **FAIL**（n≤15） | **无解** |

- ✅ `FADD` / `FFMA` 和 `FMUL` 一样是 **4 拍** → 已加进 `register_latency`。
- ⚠️ **`I2F` 和 `F2I` 都是「任何 stall 都盖不住」**（换掉消费者、只留 `I2F → STG`
  也是全错）→ cvt 族不是「固定延迟 + stall」能覆盖的，**不进 `register_latency`**。
  它们仍是 stall 0（等一切）兜底。
- `FRND` → `STG`：n=1 就对 —— **可能是 `STG` 读数据太晚，用例不敏感**（没换成算术消费者
  再量）。所以 `FRND` 的拍数**未知**，也暂不进表。
