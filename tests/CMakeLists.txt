# 测试入口。三层：
#   unit/   纯逻辑（tokenizer / 规则），不需要 GPU，也不需要 CUDA toolkit
#   cases/  PTX 用例（正例 = hacc 真实产物快照；负例 = 人工注入）
#   scripts/ CLI 断言脚本（退出码 + 输出正则，两条都要过）

function(ctxas_add_unit_test name)
    add_executable(${name} unit/${name}.cpp)
    target_link_libraries(${name} PRIVATE ctxas_core ctxas_warnings)
    target_include_directories(${name} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${PROJECT_SOURCE_DIR}/include")
    add_test(NAME ${name} COMMAND ${name})
endfunction()

ctxas_add_unit_test(test_version)
ctxas_add_unit_test(test_tokenize)
ctxas_add_unit_test(test_check_extern)
ctxas_add_unit_test(test_check_arch)
ctxas_add_unit_test(test_check_mnemonic)
ctxas_add_unit_test(test_arch_gate)
ctxas_add_unit_test(test_check_operand)
ctxas_add_unit_test(test_check_addr_space)
ctxas_add_unit_test(test_sass_encode)
ctxas_add_unit_test(test_lower)
ctxas_add_unit_test(test_cubin_file)
ctxas_add_unit_test(test_symtab)
ctxas_add_unit_test(test_note)
ctxas_add_unit_test(test_nv_info)
ctxas_add_unit_test(test_param_layout)
# golden 表是 ptxas 实测字节的冻结快照，由 spike/sass-golden/gen_golden.py 生成；
# 单测只读它，不调 nvcc/nvdisasm（顶层 CMakeLists 的边界）。
target_compile_definitions(test_sass_encode PRIVATE
    CTXAS_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden/sass")

# ---- CLI 集成 ----
set(CTXAS_CASES "${CMAKE_CURRENT_SOURCE_DIR}/cases")
set(CTXAS_CLI_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_cli_diag.sh")
set(CTXAS_CLI_ORDER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_diag_order.sh")

add_test(NAME cli_version COMMAND ctxas --version)
set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "ctxas 0\\.1\\.")

# 正例：真实 hacc 产物，call 目标都有定义 → 必须 0 退出码、且不误报。
add_test(NAME cli_check_ok COMMAND ctxas check "${CTXAS_CASES}/hacc_device_call.ptx")
set_tests_properties(cli_check_ok PROPERTIES PASS_REGULAR_EXPRESSION "OK")

# R1 负例：诊断必须出现，且带符号名（只断退出码会漏掉「报错但说错了原因」）。
add_test(NAME cli_check_extern_undefined
    COMMAND sh "${CTXAS_CLI_SCRIPT}" "$<TARGET_FILE:ctxas>" 1
            "只有声明、没有定义.*sqrtx"
            check "${CTXAS_CASES}/extern_undefined.ptx")

# R2 负例：真实产物是 sm_80，期望 sm_89 → 必须报不一致。
add_test(NAME cli_check_arch_mismatch
    COMMAND sh "${CTXAS_CLI_SCRIPT}" "$<TARGET_FILE:ctxas>" 1
            "sm_80.*与 --arch=sm_89 不一致"
            check "${CTXAS_CASES}/hacc_device_call.ptx" --arch=sm_89)

# R3 负例：真实产物里把 `shl.b32` 改成 `shll.b32`，必须报未知指令。
add_test(NAME cli_check_unknown_mnemonic
    COMMAND sh "${CTXAS_CLI_SCRIPT}" "$<TARGET_FILE:ctxas>" 1
            "未知指令 shll"
            check "${CTXAS_CASES}/unknown_mnemonic.ptx")

# R5 负例：真实产物（含 cp.async）把 `.target` 从 sm_80 降到 sm_75，必须报门槛不足。
add_test(NAME cli_check_arch_gate
    COMMAND sh "${CTXAS_CLI_SCRIPT}" "$<TARGET_FILE:ctxas>" 1
            "需要 .target sm_80 或更高"
            check "${CTXAS_CASES}/gate_too_low.ptx")

# 用法错误必须走 2（而不是与「PTX 有问题」的 1 混在一起）。
add_test(NAME cli_usage_error
    COMMAND sh "${CTXAS_CLI_SCRIPT}" "$<TARGET_FILE:ctxas>" 2 "缺少子命令")

# R4 负例 1：真实产物删掉一个操作数（`add.s32 %r3, %r1, %r2;` → `%r1;`）。
add_test(NAME cli_check_operand_count
    COMMAND sh "${CTXAS_CLI_SCRIPT}" "$<TARGET_FILE:ctxas>" 1
            "操作数个数应为 3 个，实际 2 个"
            check "${CTXAS_CASES}/bad_operand_count.ptx")

# R4 负例 2：真实产物把 64 位指令的一个操作数换成 32 位寄存器。
add_test(NAME cli_check_operand_width
    COMMAND sh "${CTXAS_CLI_SCRIPT}" "$<TARGET_FILE:ctxas>" 1
            "add\\.s64 需要 64 位寄存器，而 %r2 声明为 32 位"
            check "${CTXAS_CASES}/bad_operand_width.ptx")

# R6 负例 1：真实产物把 `cp.async.ca.shared.global` 的空间链写反（3 处）。
add_test(NAME cli_check_cp_async_space
    COMMAND sh "${CTXAS_CLI_SCRIPT}" "$<TARGET_FILE:ctxas>" 1
            "cp\\.async 的地址空间必须是 \\.shared\\.global"
            check "${CTXAS_CASES}/bad_cp_async_space.ptx")

# R6 负例 2：真实产物把 `ld.shared.u32 … [__shared_A_$_0]` 改成 `ld.global`。
add_test(NAME cli_check_ld_space
    COMMAND sh "${CTXAS_CLI_SCRIPT}" "$<TARGET_FILE:ctxas>" 1
            "ld\\.global\\.u32 用的是 \\.global 地址空间，而 __shared_A_.+ 声明在 \\.shared 段"
            check "${CTXAS_CASES}/bad_ld_space.ptx")

# 多条诊断时的**输出顺序与计数**（M0 最后一条口径）：`multi_diag.ptx` 一次命中六条规则，
# 顺序恒为 R1→R2→R3→R5→R4→R6 —— **不是按行号排的**（R6 那条的 57 比 R4 的 94 小），
# 所以「改成按行号排序」或「规则顺序被调换」都会被这条抓红。
# 第 3 个参数是期望的**行号序列**（改 multi_diag.ptx 就必须同步改它，这是故意的）。
add_test(NAME cli_check_diag_order
    COMMAND sh "${CTXAS_CLI_ORDER_SCRIPT}" "$<TARGET_FILE:ctxas>"
            "${CTXAS_CASES}/multi_diag.ptx"
            "105 20 52 57 65 72 74 77 94 57"
            --arch=sm_89)

# 循环的数值端到端：循环体里的寄存器复用 + **负偏移 BRA** 都要在真机上对。
# `min_loop.ptx` 出 45（sum 0..9）。修「区间法回收仍活着的 vreg」之前是 0。
add_test(NAME u32_loop_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_loop.ptx" 10 45)
set_tests_properties(u32_loop_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# cvta.to.global 折叠 + ld.global.u32 → LDG.E：out[0] = out[0] + 1（容器先把 out 清零 → 期望 1）。
add_test(NAME u32_ldglob_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_ldglob.ptx" 0 1)
set_tests_properties(u32_ldglob_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# 全局变量（`c[0x4]`）：`out[0] = g_counter + g_counter + 1` = 201 —— 两条路都读一遍
# （`mov.u64 %rd, g_counter` 与「符号直接做地址」`ld.global.u32 %r, [g_counter]`）。
# 初值 100 由 --globals 写进 `.nv.global.init`；容器里没有全局变量 —— 全局变量区是
# rebuild-cubin 现场生成的。
add_test(NAME u32_global_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_global.ptx" 0 201)
# 容器用 `mov_pred_cont.cu`（同签名，只是体内指令更多）：本用例 18 条 > 默认容器的 16 槽。
set_tests_properties(u32_global_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300
    ENVIRONMENT "CTXAS_E2E_GLOBALS=g_counter:4:4:100,g_zero:4:4;CTXAS_E2E_CONTAINER=${CTXAS_CASES}/mov_pred_cont.cu")

# `.const` 变量（`c[0x3]`）：`out[0] = bits(c_scale * c_scale)`，初值 10.0f → 100.0f
# = 0x42C80000 = 1120403456。`.nv.constant3` 由 `--consts=` 现场生成（**没有重定位**）。
add_test(NAME u32_const_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_const.ptx" 0 1120403456)
set_tests_properties(u32_const_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300
    ENVIRONMENT "CTXAS_E2E_CONSTS=c_scale:4:4:0x41200000")

# `atom.global.*` → ATOMG（2026-12-24，spike/atom/）。三条各自钉一件事：
#   u32_atom_e2e     —— `inc` 的立即数操作数（先 MOV）+ 返回**旧值**：out[0] = n + (n+1) = 21
#   u32_atom_off_e2e —— 地址偏移走 w1 高 24 位（`[%rd1+4]`）；偏移丢了会得 10 而不是 1
#   u32_atom_cas_e2e —— CAS 是另一个 opcode（w1=compare、w2 低字节=新值）：命中 + 不命中 = n+84 = 94
add_test(NAME u32_atom_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_atom.ptx" 10 21)
set_tests_properties(u32_atom_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
add_test(NAME u32_atom_off_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_atom_off.ptx" 10 1)
set_tests_properties(u32_atom_off_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
add_test(NAME u32_atom_cas_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_atom_cas.ptx" 10 94)
set_tests_properties(u32_atom_cas_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# 位操作小件（2026-12-24，spike/misc-batch/）：not / popc / clz / brev / neg.s32 全在这条里。
# n=10 → out[0] = popc(~n)=30 + clz(n)=28 + (brev(n)>>24)=80 + neg(neg(n))=10 = **148**。
add_test(NAME u32_bits_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_bits.ptx" 10 148)
# 本用例 17 条 > 默认容器的 16 槽 → 用 mov_pred_cont.cu（同签名、体更长）。
set_tests_properties(u32_bits_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300
    ENVIRONMENT "CTXAS_E2E_CONTAINER=${CTXAS_CASES}/mov_pred_cont.cu")

# 64 位乘法（mul.wide.s32 → IMAD.WIDE）：out[0] = low32(n * 5)，n=7 → 35。
# 顺带钉住「64 位目的必须偶数对齐」—— 奇数起始的 R5:R6 实测 sync 700。
# 守卫谓词（`@%p bra`）：ISETP 写谓词 → 紧接着的 BRA 读它当守卫。
# 真机实测（sm_89）：这一档 **stall 2 就够**（与「谓词当数据读」不同 —— 那要 4）。
# 判据两态：n=42 → 42（跳）、n=1 → 0（不跳）。
add_test(NAME u32_bra_guard_hit_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_bra_guard.ptx" 42 42)
set_tests_properties(u32_bra_guard_hit_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

add_test(NAME u32_bra_guard_miss_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_bra_guard.ptx" 1 0)
set_tests_properties(u32_bra_guard_miss_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

add_test(NAME u32_mulwide_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_mulwide.ptx" 7 35)
set_tests_properties(u32_mulwide_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# 低成本批次（2026-12）：shared 的 f32 档 → 真机 out[0] == n（42）。
add_test(NAME u32_shared_f32_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_shared_f32.ptx" 42 42)
set_tests_properties(u32_shared_f32_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# shared 的 `.64` 档（STS.64 / LDS.64，宽度码 0xa00）：n=7 → 比回原值 → 42。
add_test(NAME u32_shared64_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_shared64.ptx" 7 42)
set_tests_properties(u32_shared64_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# generic `ld.u32`（LD.E）+ `ld.global.nc.u32`（LDG.E.CONSTANT）+ mov.f32 立即数：
# 缓冲初始为 0 → 两条读都读到 0 → out[0] = n = 42。
add_test(NAME u32_generic_ld_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_generic_ld.ptx" 42 42)
set_tests_properties(u32_generic_ld_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# 64 位加（add.s64 → 低半 IADD3 写进位 + 高半 IADD3.X 用进位）：
# o = buf+4、n = -4（0xFFFFFFFC）→ 和是 buf → 写 42 到 buf[0]。高半算错就飞到 4GB 外（sync 700）。
add_test(NAME u32_add64_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_add64.ptx" 4294967292 42 4)
set_tests_properties(u32_add64_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# lower 覆盖率：把 hacc 产物喂 `ctxas lower`，断言「能 lower 的个数」不低于基线。
# 这套数字此前是手跑的（docs/TODO.md 记着「没有脚本或测试盯着」）—— 现在有脚本了。
# 无 hacc 产物目录时脚本返回 77 → ctest 记 SKIP（不阻塞无 hacc 的环境）。
# 新指令落地后**同步改这里的基线**，否则这条会红 —— 这是故意的：逼你更新 TODO 的数字。
add_test(NAME lower_coverage
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/lower_coverage.py"
            $<TARGET_FILE:ctxas> --baseline 69)
set_tests_properties(lower_coverage PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# mov.b32 立即数形态（与 mov.u32 同路径）：out[0] = 99。
# 此前 `is_load_or_mov` 只认 mov.u32 → 12 个 hacc 产物卡在「不支持的语句：mov.b32」。
add_test(NAME u32_movb32_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_movb32.ptx" 0 99)
set_tests_properties(u32_movb32_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# %ntid.x + %ntid.y：常量 bank 0x0 的读（不是 S2R）。偏移 x=0x0 / y=0x4（步长 4，逐个实测）。
# **block_x=8, block_y=3** —— 1×1 启动下 %ntid.x 恒为 1，分不出「读对了」还是「读了个 1」。
# 期望 8+3=11。
add_test(NAME u32_ntid_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_ntid.ptx" 0 11 0 8 3)
set_tests_properties(u32_ntid_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# shared 访存 + shared 符号地址：out[0] = 42（存进 shared 再读回来）。
# 覆盖 mov.u64 <shared符号>（立即数偏移）+ STS + LDS 三条。
add_test(NAME u32_shared_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_shared.ptx" 0 42)
set_tests_properties(u32_shared_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# `cp.async`（LDGSTS / LDGDEPBAR / DEPBAR）：out[0] = n（global → cp.async → shared → 读回）。
add_test(NAME u32_cp_async_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_cp_async.ptx" 42 42)
set_tests_properties(u32_cp_async_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# local 空间（`%SPL` + `st.local`/`ld.local`）：out[0] = n = 42。
# 覆盖 `.local .align 4 .b8 __local_depot0[16]` + `mov.u64 %SPL, __local_depot0`
# （栈帧分配 `IADD3 R1, R1, -0x10, RZ`）+ `st.local.u32` → STL + `ld.local.u32` → LDL。
# 容器：`tests/cases/local_cont.cu`（同签名，但 kernel 里有 local 用法 ——
# `.nv.info` 的 FRAME_SIZE 16 与 PTX 的 [16] 对上）。
# ⚠️ 还要 `CTXAS_E2E_KEEP_PROLOGUE=1` —— 脚本默认会删 `IMAD.MOV.U32 R1, ...`
# （stack pointer），local 用例必须留着它。
add_test(NAME u32_local_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_local.ptx" 42 42)
set_tests_properties(u32_local_e2e PROPERTIES
    ENVIRONMENT "CTXAS_E2E_CONTAINER=${CTXAS_CASES}/local_cont.cu;CTXAS_E2E_KEEP_PROLOGUE=1"
    SKIP_RETURN_CODE 77 TIMEOUT 300)

# `cvta.shared.u64` 是 **shared 偏移 → generic 地址**（`d = c[0x0][0x18] + s`，不是别名 —— 2026-12-25 订正）。
# 判据：generic 地址 != shared 偏移（窗口基址非 0）→ out[0] = n = 42。
add_test(NAME u32_cvta_shared_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_cvta_shared.ptx" 0 42)
set_tests_properties(u32_cvta_shared_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# struct 参数 + 向量加载：`out[0] = d.x + d.y + d.z = 6`。
# 覆盖 `.param .align 4 .b8 k_param_0[12]`（struct 参数）+ `ld.param.u32 [k_param_0+8]`
# （带偏移的 param 读）+ `ld.param.v2.u32 {%r2,%r3}, [k_param_0]`（向量加载）。
# 容器换成 `tests/cases/struct_cont.cu`（`k(dim3v d, unsigned long long o)`）——
# 用 `CTXAS_E2E_CONTAINER` 指定；实参也换成 struct（`CTXAS_E2E_STRUCT=1`）。
add_test(NAME u32_struct_param_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_struct_param.ptx" 0 6)
set_tests_properties(u32_struct_param_e2e PROPERTIES
    ENVIRONMENT "CTXAS_E2E_CONTAINER=${CTXAS_CASES}/struct_cont.cu;CTXAS_E2E_STRUCT=1"
    SKIP_RETURN_CODE 77 TIMEOUT 300)

# `.u32` shared 标量 + 符号名做地址：out[0] = s0 + s1 = 42 + 7 = 49。
# 覆盖 `.shared .u32 s0/s1;` + `st.shared.u32 [s0], %r`（STS [RZ.64]）+ LDS。
# 用 s0+s1 是为了让 s1 的偏移（4）也影响结果 —— 标量大小写错会被真机抓到。
add_test(NAME u32_shared_sym_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_shared_sym.ptx" 0 49)
set_tests_properties(u32_shared_sym_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# bar.sync：shared 存 + BAR.SYNC.DEFER_BLOCKING + 读回 → out[0] = 42。
add_test(NAME u32_bar_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_bar.ptx" 0 42)
set_tests_properties(u32_bar_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# cvt.rn.f32.s32 → I2F（整数 → f32，2026-12-19）：out[0] = float(n) 的位模式。
# n = 4294967292（-4 的补码）→ -4.0f = 0xC0800000（3229614080）。
# **用负数是故意的**：正数在 s32/u32 两种解释下结果一样，分不出符号位编对没编对。
add_test(NAME u32_cvt_s32_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_cvt_s32.ptx" 4294967292 3229614080)
set_tests_properties(u32_cvt_s32_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# cvt.rn.f32.u32 → I2F.U32：n = 3000000000（> 2^31）→ 3e9 → 0x4F32D05E（1328730206）。
# 少了 w2 的 0x400（按有符号编）→ n 变负 → 符号位为 1 → 这条立刻红。
add_test(NAME u32_cvt_u32_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_cvt_u32.ptx" 3000000000 1328730206)
set_tests_properties(u32_cvt_u32_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# shr.u32 → SHF.R.U32.HI（逻辑右移）：n = 0xFFFFFFF0 → 0x3FFFFFFC = 1073741820。
# 若按算术右移编（少了 w2 的 0x200）→ 0xFFFFFFFC 立刻红。
add_test(NAME u32_shr_u32_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_shr_u32.ptx" 4294967280 1073741820)
set_tests_properties(u32_shr_u32_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# shr.s32 → SHF.R.S32.HI（**算术**右移）：n = 0xFFFFFFF0（= -16）→ -4 → 4294967292。
add_test(NAME u32_shr_s32_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_shr_s32.ptx" 4294967280 4294967292)
set_tests_properties(u32_shr_s32_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# max.s32 → IMNMX Rd, Ra, 0x7, !PT：n = 4294967292（= -4）→ 有符号 max(-4, 7) = 7。
# 无符号编法会得 4294967292、min 会得 -4 → 都能被这一条抓到。
add_test(NAME u32_imnmx_max_s32_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_imnmx_max_s32.ptx" 4294967292 7)
set_tests_properties(u32_imnmx_max_s32_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# max.u32 → IMNMX.U32：同一个 n，无符号 max = 4294967292（有符号编法会得 7）。
add_test(NAME u32_imnmx_max_u32_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_imnmx_max_u32.ptx" 4294967292 4294967292)
set_tests_properties(u32_imnmx_max_u32_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# mov.pred 的三种形态 → 三条 ISETP：n=0 → 1011（假谓词不跳 + 真谓词跳 + 复制为假）、
# n=1 → 11（复制的源谓词为真）。任一条编错，两个值都会变。
add_test(NAME u32_mov_pred_n0_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_mov_pred.ptx" 0 1011)
set_tests_properties(u32_mov_pred_n0_e2e PROPERTIES
    ENVIRONMENT "CTXAS_E2E_CONTAINER=${CTXAS_CASES}/mov_pred_cont.cu"
    SKIP_RETURN_CODE 77 TIMEOUT 300)

add_test(NAME u32_mov_pred_n1_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_mov_pred.ptx" 1 11)
set_tests_properties(u32_mov_pred_n1_e2e PROPERTIES
    ENVIRONMENT "CTXAS_E2E_CONTAINER=${CTXAS_CASES}/mov_pred_cont.cu"
    SKIP_RETURN_CODE 77 TIMEOUT 300)

# rebuild-cubin 的三种组合回归（自己组装的 cubin 必须能被 driver 接受）。
# 缺 nvcc / 无卡时脚本返回 77，ctest 记 SKIP。
add_test(NAME rebuild_smoke
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/rebuild_smoke.py" $<TARGET_FILE:ctxas>)
set_tests_properties(rebuild_smoke PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# 浮点端到端：ctxas lower 出的 SASS 真跑 GPU，核对数值。
# 这是**唯一**让 ctxas 自产指令在显卡上执行并校验结果的用例组。
add_test(NAME f32_e2e_add
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/f32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_add_f32.ptx" 4.0)
set_tests_properties(f32_e2e_add PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

add_test(NAME f32_e2e_mul
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/f32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_mul_f32.ptx" 3.75)
set_tests_properties(f32_e2e_mul PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# 浮点乘加（`fma.rn.f32`）：out[0] = fma(y, 2.0f, fma(x, y, x)) = 10.25。
# 两条 fma 各覆盖一个形态 —— Rb 是寄存器（opcode 0x7223）/ 是浮点立即数（0x7823）；
# 任一条编错（或 Rc 没落在 w2 低字节）数值都会变。
# 设备调用**内联**：`add2(a, b)` 抄进调用点 → out[0] = n + 7 = 42（n = 35）。
# 判据：实参替对（st.param → ld.param 的 mov）＋ 返回值切到调用方的目的地。
add_test(NAME u32_device_call_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_device_call.ptx" 35 42)
set_tests_properties(u32_device_call_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# `setp.*.s64`（BoolOp 拼：EQ/AND + 低字无符号 + 高字 `.OR`）：x = 2、y = 5（高字都 0）
# → `x < y` 真 → out[0] = 1。高字相等时全靠「低字比较 AND 高字相等」那一步。
add_test(NAME u32_setp_s64_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_setp_s64.ptx" 5 1)
set_tests_properties(u32_setp_s64_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# `setp.*.s32` **有符号**：n = 0xFFFFFFFF（-1）→ `-1 < 0` 真 → out[0] = 1。
# （按无符号编是假 = 0 —— 这就是 2026-12-21 修掉的那个静默错值。）
add_test(NAME u32_setp_s32_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_setp_s32.ptx" 4294967295 1)
set_tests_properties(u32_setp_s32_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# `shr.u64`（低半 `SHF.R.U64` funnel + 高半 `.HI`；位移 32 是搬字）：out[0] = 5。
add_test(NAME u32_shr64_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_shr64.ptx" 1073741825 5)
set_tests_properties(u32_shr64_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# `neg.s64`（0 - a）：n = 5 → 低字 0xFFFFFFFB = 4294967291。
add_test(NAME u32_neg64_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_neg64.ptx" 5 4294967291)
set_tests_properties(u32_neg64_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# `sub.s64`（低半 `-Rb` / 高半 `~Rb`）：(o + 8) - 8 == o → out[0] = 42。
# 高半写错（用 `-Rb` 或丢进位）→ 地址差 4GB，飞出去。
add_test(NAME u32_sub64_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_sub64.ptx" 8 42)
set_tests_properties(u32_sub64_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# `setp.*.f32` → FSETP + `abs.f32` → LOP3：out[0] = 0 + 0x3F800000 = 1065353216
# （n = 0xBF800000 = -1.0f）。整数比较会算成「大于 0」→ 1065353217，数值立刻不一样。
add_test(NAME u32_fsetp_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_fsetp.ptx" 3212836864 1065353216)
set_tests_properties(u32_fsetp_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# `cvt.*.f32` → F2I：out[0] = 3 + 3 + 4 + 4 = 14（n = 3.75f 的位模式 0x40700000）。
# 四种舍入各一条 —— 舍入位（w2 的 bit14..15）写错数值就变。
add_test(NAME u32_f2i_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_f2i.ptx" 1081344000 14)
set_tests_properties(u32_f2i_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# `prmt.b32` + `shf.l|r.wrap.b32`：out[0] = 0x67895678 + 0xa2b3c489 + 0x122468ac = 476152749
# （n = 0x12345678、m = n + 0x11111111 —— **两个数据字必须不同**，否则换位错误看不出来）。
# 期望值 = ptxas 自己编同一段 PTX 跑出来的数。
add_test(NAME u32_prmt_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_prmt.ptx" 305419896 476152749)
set_tests_properties(u32_prmt_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# `selp.*`：out[0] = 10 + 10 + 40 = 60（n=10）—— SEL / 立即数换位取反 / 两个立即数。
add_test(NAME u32_selp_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_selp.ptx" 10 60)
set_tests_properties(u32_selp_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# `mul.lo.s32`：out[0] = n*7 + (n+1)*n = 84（n=6）—— 立即数源 / 寄存器源两条 IMAD。
add_test(NAME u32_mullo_e2e
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/u32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_mullo.ptx" 6 84)
set_tests_properties(u32_mullo_e2e PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

add_test(NAME f32_e2e_fma
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/f32_e2e.py"
            $<TARGET_FILE:ctxas> "${CTXAS_CASES}/min_fma_f32.ptx" 10.25)
set_tests_properties(f32_e2e_fma PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
