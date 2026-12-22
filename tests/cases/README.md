# 测试用例（PTX）

两条纪律（见 `../AGENTS.md` 验证纪律 ③）：

1. **正例必须是 hacc 的真实产物快照**，不许手写「理想 PTX」——手写样例测的是我们的想象。
2. **负例只能是人工注入**——真实产物里不会带缺陷（否则就是 hacc 的 bug 了）。
   每个负例文件头都写明「注入的是什么缺陷、期望几条诊断、指向哪一行」。

| 文件 | 来源 | 用途 |
| --- | --- | --- |
| `hacc_device_call.ptx` | **hacc 真实产物**：`hacc/build/tests/e2e_device_call.ptx`（`md5 8ef4e68…`，逐字节相同） | 正例：`call.uni` 目标都有定义 → 不得误报；`--arch=sm_89` 时用它当 R2 负例 |
| `extern_undefined.ptx` | 人工注入 | R1 负例：`.extern .func` 未定义却被调用 |
| `unknown_mnemonic.ptx` | 人工注入（基底同上） | R3 负例：`shl.b32` → `shll.b32`，期望 1 条「未知指令 shll」 |
| `gate_too_low.ptx` | 人工注入（基底 `hacc/build/tests/e2e_cp_async.ptx`） | R5 负例：`.target sm_80` → `sm_75`，期望 5 条「需要 .target sm_80 或更高」 |
| `multi_diag.ptx` | 人工注入（基底同上） | **输出顺序口径**：六条规则各注入一处 → 10 条诊断，顺序恒为 R1→R2→R3→R5→R4→R6（判据 `../scripts/check_diag_order.sh`，期望行号序列写在 `tests/CMakeLists.txt`） |

## `min_*.ptx`：手写的最小 kernel（**不是**校验规则的正例）

`min_store42` / `min_add` / `min_add_f32` / `min_mul_f32` / `min_multi` / `min_loop`
是给 **codegen（`lower`）与真机 e2e** 用的最小 kernel —— **手写**，不是 hacc 产物。

为什么允许这几份手写：`lower` 那一层目前只认得一小撮指令，hacc 的真实产物基本都过不了
（99 个里 1 个能 lower），没法拿产物当 lowering 的最小用例。纪律 ③ 防的是「拿理想 PTX
冒充校验规则的正例」，与此不冲突 —— 但**校验规则（R1–R6）的正例仍然只收真实产物**。

| 文件 | 用途 |
| --- | --- |
| `min_store42.ptx` | 最小可跑 kernel（存 42） |
| `min_add.ptx` / `min_add_f32.ptx` / `min_mul_f32.ptx` | 算术语义（`f32_e2e.py` 用后两个） |
| `min_multi.ptx` | 64 位与 32 位虚拟寄存器共用同一个池，不许撞车 |
| `min_loop.ptx` | **累加循环**（`sum 0..n-1`，n=10 → 45）：循环回边上的寄存器分配 + 负偏移 BRA。`u32_e2e.py` 真机跑，`test_lower` 另有不变量断言 |
| `min_add64.ptx` | **64 位地址加法**（`out[-1] = 42`，`o=buf+4` 加 -4）：`add.s64` → 低半 `IADD3 …, P6, …, RZ` + 高半 `IADD3.X …, P6, !PT`。`u32_e2e.py` 真机跑（第 5 个参数 `o_offset=4`） |
| `min_mulwide.ptx` | **64 位乘法**（`out[0] = low32(n*5)` → 35）：`mul.wide.s32` → `IMAD.WIDE`，顺带钉住「64 位目的偶数对齐」 |
| `min_ldglob.ptx` | **读输入再存回**（`out[0] = out[0] + 1` → 1）：`cvta.to.global.u64` 不产指令（别名）+ `ld.global.u32` → `LDG.E`。`u32_e2e.py` 真机跑 |
| `min_cvt_s32.ptx` | **整数 → f32**（`cvt.rn.f32.s32` → `I2F Rd, Rs`）：n = 4294967292（= -4）→ `-4.0f` = `0xC0800000`。**取负数是故意的** —— 正数在 s32/u32 下结果一样，分不出符号位 |
| `min_cvt_u32.ptx` | **无符号整数 → f32**（`cvt.rn.f32.u32` → `I2F.U32 Rd, Rs`）：n = 3000000000（> 2^31）→ `0x4F32D05E`；少了 w2 的 0x400 就变负 |
| `min_shr_u32.ptx` | **逻辑右移**（`shr.u32` → `SHF.R.U32.HI Rd, RZ, 0x2, Rs`）：n = 0xFFFFFFF0 → `0x3FFFFFFC` = 1073741820；按算术右移编就变成 0xFFFFFFFC |
| `min_shr_s32.ptx` | **算术右移**（`shr.s32` → `SHF.R.S32.HI`）：n = 0xFFFFFFF0（= -16）→ -4 → 4294967292 |
| `min_imnmx_max_s32.ptx` | **有符号 max**（`max.s32 %r, %r, 7` → `IMNMX …, 0x7, !PT`）：n = -4 → 7；按无符号编会得 4294967292、按 min 编会得 -4 |
| `min_imnmx_max_u32.ptx` | **无符号 max**（`max.u32` → `IMNMX.U32`）：n = 4294967292 → 4294967292；按有符号编会得 7 |
| `min_global.ptx` | **全局变量做地址**（`c[0x4]`）：`out[0] = g_counter·2 + g_zero + 1` = 201（mov 形态 + 符号直接做地址两条路都读；`g_zero` 无初值 → `.nv.global` NOBITS）。`u32_e2e.py` 真机跑（`CTXAS_E2E_GLOBALS=g_counter:4:4:100`）；全局区是 `rebuild-cubin --globals` 现场生成的 |
| `min_const.ptx` | **`.const` 变量**（`ld.const.f32 %f1, [c_scale]` → `MOV R, c[0x3][0]`）：`out[0] = bits(c_scale²)` = 100.0f = 1120403456。`u32_e2e.py` 真机跑（`CTXAS_E2E_CONSTS=c_scale:4:4:0x41200000`）；`.nv.constant3` 由 `--consts` 现场生成、**无重定位** |
| `min_mov_pred.ptx` | **三种 `mov.pred`**（常量假 / 常量真 / 谓词复制）→ 三条 ISETP：n=0 → 1011、n=1 → 11。容器用 `mov_pred_cont.cu`（本用例 17 条 > 默认容器 16 槽） |

## 刷新正例的方法

```bash
cd ../hacc
make build            # 需要 EDG + LLVM
# 重新生成后拷回，并在本表更新 md5
md5sum build/tests/e2e_device_call.ptx
cp build/tests/e2e_device_call.ptx ../ctxas/tests/cases/hacc_device_call.ptx
```

> 拷过来之后**不要手改**：一旦手改，它就既不是「真实产物」也不是「明确标注的注入」，
> 是最难排查的那一类测试资产。
