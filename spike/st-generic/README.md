# spike/st-generic —— `st.u32`（**generic** store，无状态空间）→ `ST.E`

结论（2026-12-22，sm_89 / ptxas 13.4 -O0）：

同一条 PTX 里放 `st.u32 [%rd1], %r1;` 与 `st.global.u32 [%rd1], %r1;`，ptxas 给：

| PTX | SASS | w0 | w1 | w2 |
| --- | --- | --- | --- | --- |
| `st.u32` | `ST.E [R2.64], R0` | `0x02007985` | `0x00000000` | `0x0c101904` |
| `st.global.u32` | `STG.E [R2.64], R0` | `0x02007986` | `0x00000000` | `0x0c101904` |

**只差 opcode 1**（0x7985 vs 0x7986）；word1（数据寄存器在 low8、偏移在 hi24）与
word2（0x0c101904）完全相同。所以 `Op::StE = 0x7985` 直接复用 STG 的字段布局。

hacc 的 `setv(int* p, int idx, int v)` 里 `p[idx] = v` 就是这个形态（指针来自
`ld.param.u64`，没有 `cvta`）—— 落这个之前 `ctxas lower` 报「不支持的存储：st.u32」。

复现：`ptxas -arch=sm_89 -O0 t.ptx -o t.cubin && nvdisasm -c t.cubin | grep -E 'ST\.|STG'`
（注：`.version 7.0` 不支持 `.target sm_89`，PTX 头里写 `.target sm_80` 即可）。
