# `st.param` 不是独立的一步：它属于 **device call ABI**

`st.param.bN` 现在是头号阻塞（4 个产物），但探针（`sh probe.sh` →
[`call-sass.txt`](call-sass.txt)）说清楚了一件事：**它没法单独做**。

## 探针在测什么

`probe.ptx` 是最小的 device call：`.func add2(a, b)` + `.entry k(o, n)` 里

```
{ // callseq 0
  .param .b32 param0;  st.param.b32 [param0+0], %r1;
  .param .b32 param1;  st.param.b32 [param1+0], 1;
  .param .b32 retval0;
  call.uni (retval0), add2, (param0, param1);
  ld.param.b32 %r2, [retval0+0];
}
```

## ptxas (sm_80) 输出（要点）

```
/*0010*/ MOV R2, 0x40 ;                       <- 返回地址（call 之后那条）
/*0030*/ CALL.REL.NOINC `($k$add2) ;           <- **真 CALL**，不是内联
/*0060*/ STG.E [R2.64], R5 ;                   <- 返回值在 **R5**（callee 写到那）
/*0080*/ ULDC UR4, c[0x0][0x168] ;             <- callee 读**调用者的 param 窗口**
/*00a0*/ UIADD3 UR4, UR4, 0x1, URZ ;
/*00b0*/ MOV R5, UR4 ;                         <- 写回返回值
/*00c0*/ RET.REL.NODEC R2 `(k) ;               <- 用 R2 里的返回地址
```

- **`st.param` 没有自己的指令**：参数落在 **param bank**（`c[0x0][…]`）里，
  callee 的 `ld.param` 读的就是同一格。
- `call.uni` → `CALL.REL.NOINC`，`ret`（在 `.func` 里）→ `RET.REL.NODEC R2 (k)`，
  返回地址在 **R2**。
- 所以「只做 `st.param`」做不到 —— 它要跟 `call.uni` / callee 的 `ld.param` /
  callee 的 `ret` **一起**才有意义，那是 **device call ABI** 这一整件。

## 4 个被堵产物的出路不一样

| 产物 | callee | 能不能靠**内联**绕过去 |
| --- | --- | --- |
| `e2e_device_call.ptx` | `add2` / `scale3` / `forward_use`（都是直线算术） | ✅ 能 |
| `vprintf_ok.ptx` | `vprintf`（外部，没有 body） | ❌ 没 body 可内联 |
| `e2e_recursion.ptx` | 自己递归 | ❌ 递归 |
| `shapes.ptx`（spike_rec） | 递归 | ❌ 递归 |

## 两条路

1. **PTX 级内联**（不改 ABI）：把非递归 `.func` 的 body 抄进调用点（改寄存器号 / 参数
   用 `st.param` 的值 / `ret` 变直落 / `st.param [func_retval0]` → 目标寄存器）。
   → **只救 `e2e_device_call`（+1）**，递归与外部调用救不了。
2. **真 device call ABI**：`CALL.REL.NOINC` + param bank 槽位 + 返回地址寄存器 +
   `RET.REL.NODEC` + cubin 里多个函数。→ 4 个都能救，但是所有剩余项里**最大的一件**
   （要新 op、要 `.nv.info`/函数符号、要容器能跑多 `.text`）。

结论：**先别从 `st.param` 下手**。等这两条里挑一条开工时，这份 README 就是起点。

## 2026-12-21：走了第 ① 条（PTX 级内联）

`src/codegen/inline_calls.cpp`：**token 流预处理**（lower 的两遍扫描都读它）。
entry body 里每个 `call.uni` 所在的 callseq 块 `{ … }` **整块换掉**：

```
{  .param .b32 param0;  st.param.b32 [param0+0], %r1;   ← 记 param0 → %r1
   .param .b32 retval0;
   call.uni (retval0), add2, (param0, param1);           ← callee 的 .func 体抄进来
   ld.param.b32 %r2, [retval0+0]; }                     ← 返回值的落地寄存器
```
→ callee 的 `.reg`（寄存器加前缀 `d<k>` 防撞）+ 每条语句：
`ld.param.<t> %dst, [形参]` → `mov.b32 %dst', <实参>`；
`st.param.b32 [func_retval0], %src` → `mov.b32 <调用方 retval 目的地>, %src'`；
`ret` 丢掉；其余原样抄 + 改寄存器名。

- 只看 **entry 的 body**（`.func` 的体里也有 callseq，如 `user` 调 `forward_use` —— 不动）。
- 限制（都**明确报错**）：callee 要有 `.func` 定义（外部函数 `vprintf` 不行）、
  callee 里不能有 `call.uni` / `bra` / 标签（递归 `e2e_recursion`、`shapes` 不行）。
- 坑：`[param0+0]` 里 `+` 两边没空格 → lexer 把 `param0+0` 并成**一个 token**，
  名字要 `base_name()` 取 `+` 之前那截；`call.uni (r), add2, ( a )` 名字后面**还有个逗号**。
- 判据：真机 `u32_device_call_e2e`（`add2(a, b)` 抄进调用点 → out = n + 7 = 42）；
  反向验证（所有形参都绑第 1 个实参）→ 真机 70 ≠ 42 红 → 回滚绿。
- **覆盖率 49 → 50 / 86**：`e2e_device_call` 通了（17 条指令）。
  同批另外 3 个（`vprintf_ok` / `vprintf_args` 外部、`e2e_recursion` 递归）仍报错。
- 第 ② 条（真 device call ABI）**没做** —— 还是剩余项里最大的一件。

## 2026-12-22：要真做第 ② 条（device call ABI）时量到的**字节级**事实

重跑：`python3 abi_probe.py`（快照 `abi_probe-output.txt`）。针 = `probe.ptx`（`add2` + `k`）。

**cubin 的形状（比预想省事）**：

- **只有一个 `.text.k`**（384 字节）—— callee 的体**就放在同一个段里**（从 0x80 起，
  `k` 的 `EXIT` 在 0x70）。**没有** `.text.add2`，也**没有** `.rel.text.*`。
- 符号表里多一条 **`$k$add2`**：`STT_FUNC`/`GLOBAL`、`shndx=`.text.k`、`value=0x80`（段内偏移）、
  `st_size=0x100`。名字带 **`$k$` 前缀**（= `<entry 名>$<func 名>`）。
- `nvdisasm` 里的 `($k$add2)` / `(k)` 就是在指这两个符号。

**指令编码（四个 word 都打出来了）**：

| 位置 | 文本 | w0 | w1 | w2 | w3 |
| --- | --- | --- | --- | --- | --- |
| 0x10 | `MOV R2, 0x40`（**返回地址**） | 0x00027802 | 0x00000040 | 0x00000f00 | 0x000fe200 |
| 0x30 | `CALL.REL.NOINC ($k$add2)` | 0x00007944 | 0x00000040 | 0x03c00000 | 0x000fea00 |
| 0xc0 | `RET.REL.NODEC R2 (k)` | 0x02007950 | 0xffffff30 | 0x03c3ffff | 0x000fec00 |

- **CALL**：opcode `0x7944`；**w1 = 相对目标** —— `0x30 + 0x10 + 0x40 = 0x80` =
  callee 入口（与 BRA 的「自身 + 16 + imm」同一套）；w2 = `0x03c00000`（NOINC 那组标志）。
- **RET**：opcode `0x7950`；**w0.byte3 = 返回地址寄存器号**（`0x02` = R2）；
  **w1 = 相对「函数头」的偏移**（`0xc0 + 0x10 + (-0xd0) = 0x0` = `k`）；w2 = `0x03c3ffff`。
- **返回地址是个绝对 in-text 偏移**（`MOV R2, 0x40` = call 的下一条），由调用方自己装；
  `RET` 用它跳回。所以 `resolve_branches` 那套相对/绝对重定位要再来一遍（CALL 的相对偏移、
  `MOV` 的立即数、`RET` 的 w1 都依赖各段的最终 pc）。
- 参数：仍走 **param bank**（callee 读 `c[0x0][0x168]`）；**`st.param` 一条指令都没发**
  （参数由调用方与 callee 约定好槽位后**直接读那格**——ptxas 这里是把它折进 ULDC 了）。
  返回值 ptxas 放 **R5**（`MOV R5, UR4`）—— 这套约定（返回值寄存器 / UR 路径）**没验全**。

**据此的实现清单（下一轮，按依赖顺序）**：

1. `Op::CallRel`（0x7944，w2 固定 `0x03c00000`）与 `Op::RetRel`（0x7950，w2 `0x03c3ffff`）
   —— `encode/parse/format` + golden 两行（真字节就上表）。
2. `lower`：`.func` 的体**不要**只当 entry —— 现在的 `locate_entry` 只认 `.entry`。
   要能「把 callee 的体也编出来，接到 `.text` 尾部」，并把 CALL 的相对偏移/最终 pc 解析到
   符号 `$k$<name>` 上（类似 `resolve_branches` 的二遍定位）。
3. `cubin`：给 callee 加一条 `STT_FUNC GLOBAL` 符号（`value` = 段内偏移、`size`、`shndx=.text.k`）
   —— `writer.cpp` 现在只按 `.text.<k>` 造符号（一条 / 段），要能一条段里**多个**符号。
4. 参数/返回值约定（param bank 槽位、返回寄存器）—— **最没底的一块**：语料里 `e2e_recursion`
   与 `shapes` 是**递归**（`vprintf` 是外部符号，还要 `nvcc` 那边有定义）。
   → 建议先拿「**非递归、单参数、单返回值**」的最小 PTX 打通（`add2` 那型），再碰递归。
5. 判据：golden（CALL/RET 真字节）+ 真机 e2e（call 后算对）+ 反向验证。

### 补测：`ptxas --opt-level=0` 才露出**传参约定**（-O2 把它折掉了）

上面那份是 **-O2**：`st.param` 一条都没发（参数直接读调用方的 param bank 槽）—— 那是**优化**，
不是约定。**-O0**（`ptxas -arch=sm_80 --opt-level=0 probe.ptx`，快照 `abi_o0-sass.txt`）才看得出
真正的调用约定：

| 项 | -O0 的实证 |
| --- | --- |
| 形参 | **普通寄存器**：`add2_param_0` → **R0**、`add2_param_1` → **R2**（步长 2） |
| 返回值 | **R0**（callee 末尾 `IADD3 R0, R0, R2, RZ` 就是写 R0） |
| 返回地址 | 调用方 `MOV R3, 0x120`（**绝对 in-text 偏移** = CALL 的下一条）→ **R3**；callee `MOV R2, R3` 再 `RET.REL.NODEC R2` |
| CALL 目标 | `w1 = 0x90`：`0x110 + 0x10 + 0x90 = 0x1b0` = callee 入口（与 -O2 同一条「相对」公式） |

**→ 这条对我们有利**：返回地址是谁、形参/返回值放哪个寄存器，**完全是我们自己的约定**
（CALL 自己不写寄存器；-O2 那一套「param bank」只是它把 MOV 折掉了）。
所以最小实现可以自定一套与 `-O0` 一致的：**形参 R0/R2、返回值 R0、返回地址 R3**，
在 lower 侧给这几个位置绑**固定物理寄存器**的 vreg（`RegInfo.base` 固定，别让分配器改）。

**钉死物理号（2026-12-22 已做）**：`%pin<K>` → **R<K-1>**（`lower.cpp: fixed_phys`，
与 `%SPL` → R1 同一处特判）；收集遍记 `LiveRange::pinned`（`record_live_range` 带 pinned 参数），
分配器 `reserve_pinned()` **先把固定号占掉**再扫其余 vreg（`%pin3`=R2 就是 `kFirstReg` 起会发的
第一个号 → 不预占就会被别的 vreg 抢走）。
判据：`test_lower` 的 `check_pinned_reg`（① `%pin3` 落在 `IADD3 R2, …`；② 别的 vreg 不碰 R2）。
反向验证：注释掉 `reserve_pinned` 那一行 → ② 那条断言红（`ld.param` 抢到了 R2）→ 回滚绿。
⚠️ 第一版只断了①（`%pin1`→R0），注入「不预占」照样绿 —— R0 本来就不在分配池里（`kFirstReg=2`），
所以判据要挑**池内的号**（R2/R3）才咬得住。

**编码已落地（2026-12-22）**：`Op::CallRel`(0x7944) / `Op::RetRel`(0x7950)—— encode/parse/format
全通，golden `tests/golden/sass/call_ret.txt` 两行逐字节对 ptxas（只有 w3 换成 ctxas 的
kControlWord）。文本形态是我们自己定的（数字偏移，不带 `($k$add2)` 那种符号）：
`CALL.REL.NOINC <imm>` / `RET.REL.NODEC R<n>, <imm>`。
⚠️ 坑：新助记符得加进 `parse.cpp` 的 `is_control_mnemonic`，不然 `parse_insn_body` 不会走
`parse_control`，直接「解析失败」。
