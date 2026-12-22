# spike/call-params —— 形参 >2 时放哪（ptxas -O0，sm_89，2026-12-22）

`p4.ptx`：`.func f(.param .b32 ×4)` + 一个 branch（保证走不到内联），entry 调 `f(1,2,3,4)`。

ptxas -O0 给的（**注意这是 ptxas 自己挑的，不是固定 ABI**）：

```
0090 MOV R0, 0x1 ; 00a0 MOV R2, 0x2 ; 00b0 MOV R3, 0x3 ; 00c0 MOV R4, 0x4
00f0 MOV R5, 0x110          ← 返回地址也占了一个普通寄存器（R5）
0100 CALL.REL.NOINC ($k$f)
```

callee 开头就是 `MOV R0,R0 / R2,R2 / R3,R3 / R4,R4`（各形参），返回前 `MOV R2, R5`。

**结论**：SASS 里 device call 的参数**没有**固定寄存器 ABI —— `.func` 与调用方在同一个模块，
ptxas 自己分配号（这次是 R0、R2、R3、R4，跟 `-O0` 的分配顺序有关，别当契约）。
所以 ctxas 沿用**自己的一套**（两边都是它编的，自洽就行）：

* **形参 k → R(2k)**：k=0→R0、k=1→R2、k=2→R4、k=3→R6 …（**跳过 R1（SPL）与 R3（返回地址）**）
* 返回值 → **R0**；返回地址 → **R3**（`retaddr.abi %pin4`）
* 真机验证：`p4.ptx` 端到端 **✅ 10**（1+2+3+4），见 `run_e2e.py --ptx spike/call-params/p4.ptx
  --args=1 --expect 10 --min-insn 40`。

限制：ABI 侧形参只做 `.b32`、≤8 个（`.b64` 形参 / 9 个以上 → 明确报错）。
