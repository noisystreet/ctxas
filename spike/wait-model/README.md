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
