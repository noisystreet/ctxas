# spike 索引：这里的每个目录都是一条**结论的证据**

> 纪律见 [../AGENTS.md](../AGENTS.md) 验证纪律 ⑦：探针**刻意入库** —— 不是一次性草稿，
> 是能被别人重跑复核的结论。**新增探针时同时写：脚本 + 实测输出快照 + README（结论 / 未验项）**，
> 并在这里补一行。
>
> 读法：想查「某条编码 / 某个行为凭什么这么写」→ 在下表找到目录 → 看它的 README
> （结论）→ 需要复核就重跑它的脚本。

## 指令编码（SASS 字段与真字节）

| 目录 | 结论一句话 | 重跑 |
| --- | --- | --- |
| [`wait-model`](wait-model/README.md) | 控制字 w3 的字段布局（stall bit9..12 / wbar 14..16 / wait 20..25）；谓词 RAW 要 ISETP stall≥4；ptxas 的 load→use 走 **wbar+wait** 屏障 | `python3 fields.py <cubin>` |
| [`lowcost-batch`](lowcost-batch/README.md) | shared 宽度码（u16 0x400/u32 0x800/.64 0xa00）、`LDG.E.CONSTANT`（w2 bit15）、generic `LD.E`（0x7980）、`MEMBAR`/`BPT.TRAP` 的编码；**sqrt.rn.f32 走慢路径** | `sh probe.sh` |
| [`i2f`](i2f/README.md) | `I2F Rd, Rs`：opcode `0x7306`、源在 w1、w2 的 bit10 = 有符号 | `sh probe.sh` |
| [`shr`](shr/README.md) | `SHF.R.*.HI`：opcode `0x7819`/`0x7219`、byte3 恒 RZ、源在 w2 低字节 | `sh probe.sh` |
| [`imnmx`](imnmx/README.md) | `IMNMX`：w2 的 `0x04000000` = max、`0x200` = 有符号；字段与 IADD3 同套 | `sh probe.sh` |
| [`atom`](atom/README.md) | `ATOMG` = 0x79a8（`w2 = 0x081ee1c4 \| op<<23 \| type<<9`）、`CAS` = 0x73a9（w2 低字节是新值）；无立即数槽；generic atom 是重试循环（不做） | `sh probe.sh` |
| [`misc-batch`](misc-batch/README.md) | `POPC` 0x7309 / `BREV` 0x7301 / `FLO.U32` 0x7300（w2 0x000e0000）；`clz` = FLO + `IADD3 Rd,-Rd,0x1f`（**第一源**取负 = w2 bit8）；`neg.s32` = IADD3 三源取负（w1 bit31）；`not.b32` = LOP3 LUT 0x33；**`mul.lo.s64` 是 6 条、不是一条** | `sh probe.sh` |
| [`wmma`](wmma/README.md) | **全落地**：`mma` → `WARPSYNC` + 2 条 `HMMA`；`load/store` 是 lane 展开（4 条 `LD.E` / `.64`） | `cmp_wmma_prod.py` |
| [`cp.async`](cp.async/README.md) | `LDGSTS` 0x7fae（`w0` byte2=共享地址、byte3=global、`w1=偏移<<12`、`w2=0x0b921844+宽度码−(cg?0x20000:0)`）；`LDGDEPBAR` 0x79af；`DEPBAR.LE` 0x791a（`w1=0x8000|N<<6`）| `python3 cmp_cp_async.py` |
| [`f16`](f16/README.md) | `%rs<N>` 16 位：`cvt.rn.f16.f32` → `F2FP` 0x723e；`cvt.f32.f16` → `HADD2.F32` 0x7230；16 位截断 = `LOP3 & 0xffff` | `python3 cmp_half.py` |
| [`movpred`](movpred/README.md) | ISETP 的**合并谓词**在 w2 的 bit23..25（7 = PT）、bit26 取反 → `mov.pred` 三种形态的编法 | `python3 probe.py` |
| [`add64`](add64/README.md) | 64 位加法：低半 `IADD3 Rd, Pn, …` 写进位、高半 `IADD3.X …, Pn, !PT` | `sh probe.sh` |
| [`mul-wide`](mul-wide/README.md) | `mul.wide` → `IMAD.WIDE[.U32]`：signed/unsigned 只差 w2 的 bit 9 | `sh probe.sh` |
| [`sass-bar`](sass-bar/README.md) | `bar.sync N` → `BAR.SYNC.DEFER_BLOCKING`：barrier 号在 w1 bit 22 | `python3 gen_bar.py` |
| [`sass-shared`](sass-shared/README.md) | `STS`/`LDS` 的字段布局（与 STG/LDG 同构，w2 = 0x4800） | `python3 gen_shared.py` |
| [`sass-local`](sass-local/README.md) | `STL`/`LDL` 的字段；`%SPL` **就是 R1**；`EIATTR_FRAME_SIZE` 必须够 | 见 README |
| [`shared-symbol`](shared-symbol/README.md) | `mov.u64 %rd, <shared 符号>` 是**立即数偏移**（按声明顺序累加） | `sh probe.sh` |
| [`sass-mem`](sass-mem/README.md) | `LDG`/`STG` 的字段定位（数据 / 目的 / 偏移各在哪） | `python3 gen_mem.py` |
| [`sass-s2r`](sass-s2r/README.md) | `S2R`：SR 编号在 w2 的 byte1（`SR_TID.X` = 0x21 …） | `python3 gen_s2r.py` |
| [`sass-pred`](sass-pred/README.md) | `ISETP` 六个比较码 / 目标谓词 / 负偏移 BRA 的符号扩展 | 见 README |
| [`mb-branch`](mb-branch/README.md) | `BRA` 的编码：谓词号在 opcode 高 4 位 | 见 README |
| [`sass-regop`](sass-regop/README.md) | 寄存器源（reg-reg）的 opcode bit11 / bit9 规则 | `python3 gen_regop.py` |
| [`sass-movreg`](sass-movreg/README.md) | `mov` 寄存器源 = `IMAD.MOV.U32`，**源在 Rc（w2 低字节）** | 见 README |
| [`sass-fadd`](sass-fadd/README.md) | `FADD`/`FMUL` 的三种形态（const / imm / reg）与 w2 差位 | 见 README |
| [`call`](call/README.md) | device call：`CALL.REL.NOINC` / `RET.REL.NODEC` 的字节 + cubin 形状（callee 在同 `.text.k`，值 0x7944 / 0x7950） | `python3 abi_probe.py` |
| [`cvta-fold`](cvta-fold/README.md) | `cvta.to.global.u64` 在 SASS 里**没有指令**（ptxas 折掉）→ 当别名 | `sh probe.sh` |

## 容器 / 元数据 / 驱动行为

| 目录 | 结论一句话 | 重跑 |
| --- | --- | --- |
| [`cubin-s1`](cubin-s1/README.md) | S1：自打包的 cubin 驱动认不认（**清空 constant0 仍 load 成功，launch 才报 701**） | `python3 s1.py` |
| [`sass-s2`](sass-s2/README.md) | S2：SASS 编码能自己算（差分法），字段布局定位 | `python3 s2_diff.py` |
| [`word3`](word3/README.md) | 控制字能不能填固定值？能 —— `kControlWord`（填 0 会 hang） | `python3 word3.py` |
| [`nv-info`](nv-info/README.md) | `.nv.info` 格式探查（**第一轮，未完成**；后由 `nv_info.cpp` 的实测接上） | 见 README |
| [`cubin-global`](cubin-global/README.md) | 全局变量区（`c[0x4]`）：多 4 个段（`.nv.constant4` / `.rel.nv.constant4` / `.nv.global(.init)`）+ `OBJECT GLOBAL` 符号；**重定位必须有**（删掉真机 700），bank 字段驱动不看 | `python3 probe.py` / `run_cubin.py` |
| [`m-c-minimal`](m-c-minimal/README.md) | M-c：自产容器**最少**要哪些段（可删段清单） | `python3 drop_sections.py` |
| [`ptxas-feasibility`](ptxas-feasibility/README.md) | ptxas 在工具链里的角色 / LLVM 捷径 / cubin 结构（立项材料） | `sh run.sh` |
| [`param-layout`](param-layout/README.md) | 参数偏移规则：标量按自身大小、`.b8[N]` 默认 4、显式 `.align` 优先 | `python3 probe.py` |

## 从 hacc 产物里普查出来的表（规则表的证据来源）

| 目录 | 结论一句话 | 重跑 |
| --- | --- | --- |
| [`instruction-set`](instruction-set/README.md) | hacc 到底产出哪些 PTX 助记符（98 产物 → 40 个基础助记符） | `python3 collect_mnemonics.py` |
| [`operand-arity`](operand-arity/README.md) | R4 的操作数个数 / 位宽表（99 产物普查 + ptxas 位宽 oracle） | `python3 collect_arity.py` |
| [`feature-gates`](feature-gates/README.md) | R5 的架构门槛表（每条指令要求的最低 `.target`，ptxas 当 oracle） | `python3 probe_gates.py` |

## 工具与端到端

| 目录 | 结论一句话 | 重跑 |
| --- | --- | --- |
| [`sass-golden`](sass-golden/README.md) | golden 表生成器（把 ptxas 的真实字节冻进 `tests/golden/sass/`） | `python3 gen_golden.py` |
| [`e2e-simple`](e2e-simple/README.md) | 最早那条端到端：ctxas 的 `.text` 真能跑 | `python3 run_e2e.py` |
| [`e2e-if`](e2e-if/README.md) | 带 `if` 的 kernel 跑到 nvdisasm 能读懂 | 见 README |
| [`lib`](lib/README.md) | 探针脚本的公共小工具（cubin 读写） | —— |

## 没入索引的（不在本目录内）

- `../tests/golden/sass/*.txt`：冻结的字节表（由上面的探针产出）。
- `../docs/TODO.md`：**状态真相**（做到哪、下一步）。
- `../../agent_space/`：跨仓 handoff（非 git 仓，只放指针与实测结论）。
