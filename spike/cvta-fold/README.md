# `cvta.to.global.u64` 折掉了：SASS 里**没有**这条指令

`lower` 要支持 `cvta.to.global.u64`（hacc 产物里 172 次，是 `lower` 的头号阻塞：
63/86 个真 kernel 的第一条错误就是它）。但「它该编成什么」不能猜 —— 用 ptxas 当 oracle。

## 跑法

```bash
sh probe.sh          # 默认语料 ../../../hacc/build/tests/e2e_tid_kernel.ptx
```

输出快照：[`tid_kernel.sass.txt`](tid_kernel.sass.txt)。

## 结论：**不产指令**

语料（`e2e_tid_kernel.ptx`，hacc 真实产物）里这三行：

```
18:  ld.param.u64      %rd1, [tid_kernel_param_0];
19:  cvta.to.global.u64 %rd2, %rd1;
24:  st.global.u32     [%rd2], %r3;
```

ptxas (13.x, sm_80) 编出来：

```
/*0000*/  IMAD.MOV.U32 R1, RZ, RZ, c[0x0][0x28] ;
/*0010*/  S2UR UR4, SR_CTAID.X ;
/*0020*/  S2R R5, SR_TID.X ;
/*0030*/  MOV R2, c[0x0][0x160] ;                 <- %rd1 的低半
/*0040*/  IMAD.MOV.U32 R3, RZ, RZ, c[0x0][0x164]; <- %rd1 的高半
...
/*0080*/  STG.E [R2.64], R5 ;                     <- %rd2 直接用 R2（没有单独的 cvta）
```

**没有为 cvta 生成任何一条指令**，`%rd2` 就是 `%rd1`（参数本来就是 global 地址）。
所以 ctxas 侧的实现是「**别名**」：`emit_cvta_global` 一条 Insn 都不发，只把 `(dst, src)`
记进 `CfgFacts::aliases`；分配前把 src 的区间扩到覆盖 dst，分配后把 dst 的号改成 src 的
（`widen_cvta_aliases` / `bind_cvta_aliases`）。

不这么做会怎样：dst 被当成独立 vreg 分配 → 它的用途读到另一个寄存器 → **静默垃圾值**。
判据是 `test_lower` 的 `check_cvta_aliased`（地址寄存器在 `LDG.E` / `STG.E` 里都必须是装参数的
那一个）+ 真机 `u32_ldglob_e2e`（`out[0] = out[0] + 1` → 1）。

## 未验项

- 只验了「**参数来的** generic 指针」这一种来源。`cvta.to.global` 作用在
  shared/local 地址上是不是也折掉，没测（hacc 目前不产这种形态）。
- 其它 `cvta.*` 形态（`cvta.shared.u64` 21 次、`cvta.to.local.u64`、`cvta.local.u64`）
  **未实现**：`emit_load` 里明确报「不支持的 cvta 形态」，不猜。
