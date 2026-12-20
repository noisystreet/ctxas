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
