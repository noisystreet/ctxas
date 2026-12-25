// SASS 指令描述（M-a：寄存器型 7 个形态 + 访存 2 个形态）。
//
// 只描述**编码需要的字段**，不描述语义、不做指令选择 —— 那是后续步骤。
// 字段布局的来源：`spike/sass-s2/`（寄存器型差分）、`spike/sass-mem/`（访存差分）、
// `tests/golden/sass/`（实测字节）。
#pragma once

#include <cstdint>
#include <string>

namespace ctxas::sass {

// RZ 在编码里就是 255。这不是"约定的 255"，而是实测出来的：`RZ` 一律编成 0xff。
inline constexpr int kRz = 255;

// 控制字（每条指令的第 4 个 32-bit word）。
//
// 取 `NOP`/`BRA` 的原值，而不是 ptxas 为每条指令算的那串值。
// 依据：`spike/word3/README.md` —— 三个 kernel（含 104 条真分支）× 六分组实测，
// 填这个值全部跑对；填 0 会 hang（单条 `EXIT` 改成 0 就整 kernel 挂）。
// 因此 M-a 不需要实现调度计算，但**必须**用这个非零值。
inline constexpr std::uint32_t kControlWord = 0x000fc000;

// 以下几组是**跨指令共用**或**与默认值不同**的 word2/word3 常量。
// 单条指令独占的修饰字（MOV 的 0x0f00、SHF 的 0x06ff 等）留在 encode.cpp 就地，
// 提出来反而要多跳一层。

// IMAD.MOV 与 LOP3 共用同一个骨架（LOP3 把 LUT 填进 byte1）。
inline constexpr std::uint32_t kImadLop3Word2 = 0x078e00ff;

// EXIT 与 BRA 的 word2 同值。
// **注意**：函数末尾那种「跳到自己」的死代码 BRA 是 0x0383ffff —— 那是异类，
// 别拿它当样本改这个常量（踩过，见 spike/mb-branch 与 docs/mb-branch 的教训）。
inline constexpr std::uint32_t kExitBraWord2 = 0x03800000;

// ISETP 的 word2 骨架与控制字。两个都与其余指令不同：
//   word2 = 0x03f00070 | (cmp << 12) | (dst_pred << 17)
//   word3 = 0x000fe400（不是 kControlWord）
inline constexpr std::uint32_t kIsetpWord2 = 0x03f00070;
inline constexpr std::uint32_t kIsetpWord3 = 0x000fe400;

// 控制字 w3 的字段（Volta+；2026-12 实测定位见 spike/wait-model/）：
//   bit 9..12 = **stall**（发射下一条之前等几拍）、bit 13 = yield、
//   bit 14..16 = 写屏障、bit 17..19 = 读屏障、bit 20..25 = 等待掩码。
// `kControlWord` 0x000fc000 拆开是：stall 0 / yield 0 / wbar 7（无）/ rbar 7（无）；
// `kIsetpWord3` 0x000fe400 则自带 stall=2 + yield=1。
inline constexpr std::uint32_t kStallShift = 9;

// 访存的 word2：宽度标志在 byte1。u32/u8 各一档，未测的宽度不猜。
inline constexpr std::uint32_t kStgWord2U32 = 0x0c101904;
inline constexpr std::uint32_t kStgWord2U8 = 0x0c101104;
inline constexpr std::uint32_t kLdgWord2U32 = 0x0c1e1900;

// opcode 的取值直接来自实测（word0 的 bit 0..15）。
// 注意 `ImadMovConst` 与 `ImadMovImm` 只差 bit 9：这是"源是常量 bank 还是立即数"的标记。
enum class Op : std::uint16_t {
    ImadMovImm = 0x7424,    // IMAD.MOV.U32 Rd, RZ, RZ, <imm>
    ImadMovConst = 0x7624,  // IMAD.MOV.U32 Rd, RZ, RZ, c[0][off]
    // 寄存器源（`mov.u32 %r102, %r1`，2026-12-19 实测 ptxas：
    //   `IMAD.MOV.U32 R0, RZ, RZ, R20` → w0=0xff007224 **w1=0xff** w2=0x078e0014
    // —— 与 ImadMovImm 只差 opcode 的 bit 9（0x7424 → 0x7224）与 w2 的低字节；
    //    **源在 Rc = w2.low8**，w1 是 RZ（第一版把 w1 也写成源，语义等价但字节不符）。
    //    见 spike/sass-movreg/）。
    ImadMovReg = 0x7224,    // IMAD.MOV.U32 Rd, RZ, RZ, Rs
    // 通用 `IMAD Rd, Ra, <imm>, Rc`（`mad.lo.s32` 的立即数乘数形态，2026-12-19 实测：
    //   `IMAD R7, R0, 0x3, R5` → w0=0x00077824 w1=0x3 w2=0x078e0205
    //   `IMAD R5, R0, 0x10, R5` → w0=0x00057824 w1=0x10 w2=0x078e0205
    // —— **不能用 0x7424（ImadMovImm）**：那个 opcode 不接受非 RZ 的 Ra/Rc
    //   （nvdisasm: Opclass imad__RRsI_RRI undefined）。reg 形态与 ImadMovReg 同一个
    //   opcode 0x7224（`IMAD R5, R0, R5, R4` = 0x00057224）。
    ImadImm = 0x7824,       // IMAD Rd, Ra, <imm>, Rc
    MovConst = 0x7a02,      // MOV Rd, c[0][off]
    Iadd3 = 0x7a10,         // IADD3 Rd, Rs, c[0][off], RZ
    Lop3 = 0x7a12,          // LOP3.LUT Rd, Rs, c[0][off], RZ, <lut>, !PT
    ShfL = 0x7a19,          // SHF.L.U32 Rd, Rs, c[0][off], RZ
    // **generic store**（`st.u32 [%rd], %r`，无状态空间）→ `ST.E`：与 STG.E **只差 opcode 1**
    // （0x7985 vs 0x7986），word1/word2 一模一样（w2 都是 0x0c101904）——
    // 2026-12-22 实测 spike/st-generic/（同一段 PTX 里 st.u32 与 st.global.u32 各发一条）。
    StE = 0x7985,           // ST.E[.U8] [Ra.64+off], Rs
    StgE = 0x7986,          // STG.E[.U8] [Ra.64+off], Rs
    // **generic load**（`ld.f32 %f2, [%rd14]`，无状态空间）→ `LD.E Rd, [Ra.64]`：
    // 与 STG/LDG 的「generic 差 1」同一个模式（`LD.E` 0x7980 vs `LDG.E` 0x7981），
    // w2 = 0x0c101900（LDG.E 是 0x0c1e1900 —— 差 byte2 的 0x1e/0x10）。
    // 实测见 spike/lowcost-batch/（e2e_recursion.ptx 的 `ld.s32`）。
    LdE = 0x7980,
    LdgE = 0x7981,          // LDG.E[.U8] Rd, [Ra.64+off]
    // local 空间（`st.local` / `ld.local`，2026-12-19 实测 spike/sass-local/）：
    // 编码与 STG/LDG **不同** —— 数据寄存器在 **w0.byte1**、偏移在 **w0.byte2**、
    // 地址在 **w0.byte3**（STG 的数据在 w1.low8、偏移在 w1.hi24）。
    StlE = 0x7387,          // STL[.64|.U8] [Ra+off], Rs
    LdlE = 0x7983,          // LDL[.64|.U8] Rd, [Ra+off]
    // shared 访存（spike/sass-shared/，改字节让 nvdisasm 判定）：
    //   STS [Ra.X4+off], Rs   0x00007388 0x00000007 0x00004800 0x001fe400
    //   LDS Rd, [Ra.X4+off]   0x00057984 0x00000000 0x00004800 0x000e2800
    // 字段布局与 STG/LDG **同构**：数据寄存器 STS 在 w1.low8（同 STG）、
    // LDS 在 w0.byte2（同 LDG）；地址寄存器 w0.byte3；偏移 w1.hi24（存原值，不 <<6）。
    // w2 是 0x00004800（不是 STG 的 0x0c101904）；w3 是调度字（统一填 kControlWord）。
    StsE = 0x7388,          // STS[.U8] [Ra.64+off], Rs
    LdsE = 0x7984,          // LDS[.U8] Rd, [Ra.64+off]
    Exit = 0x794d,          // EXIT
    // BAR.SYNC.DEFER_BLOCKING（`bar.sync N`，spike/sass-bar/ 实测）：
    //   bar.sync 0  0x0000000000007b1d 0x000fec0000010000
    //   bar.sync 1  0x0040000000007b1d 0x000fec0000010000   ← barrier 编号在 w1 bit 22
    //   bar.sync 2  0x0080000000007b1d 0x000fec0000010000
    // w2 = 0x00010000；w3 是调度字（统一填 kControlWord）。
    BarSync = 0x7b1d,       // BAR.SYNC.DEFER_BLOCKING N
    Uldc64 = 0x7ab9,        // ULDC.64 URn, c[0][off]（global memory descriptor）
    Nop = 0x7918,           // NOP（填充用）
    Bra = 0x0947,
    // device call ABI（2026-12-22 实测，spike/call/）：`CALL.REL.NOINC` 与 `RET.REL.NODEC`。
    //   CALL：w0 = opcode；**w1 = 相对目标**（自身+16+imm，同 BRA）；w2 = 0x03c00000（负偏移补 0x3ffff）。
    //   RET ：w0 = opcode | (返回地址寄存器 << 24)（实测 R2 → 0x02007950）；w1 = 相对**函数头**的
    //         偏移（同一套 pc+16 公式）；w2 = 0x03c00000 | 负偏移 0x3ffff（实测 0x03c3ffff）。
    CallRel = 0x7944,
    RetRel = 0x7950,           // BRA（谓词号 + 取反位在 opcode 高 4 位，见 spike/mb-branch）
    // FADD / FMUL：与 ImadMov 同一套「立即数 vs 常量 bank 差 bit 9」规则。
    // 实测三种形态（spike/sass-fadd），w3 恒为 0x000fca00：
    //   FADD R5, R5, c[0x0][0x16c]  0x05057621 0x00005b00 0x00000000 0x000fca00
    //   FADD R5, R5, 1              0x05057421 0x3f800000 0x00000000 0x000fca00
    //   FMUL R5, R5, c[0x0][0x16c]  0x05057a20 0x00005b00 0x00400000 0x000fca00
    // 立即数就是 IEEE-754 位模式原值（1.0f → 0x3f800000），不做变换。
    // FMUL 的 word2 是 0x00400000，FADD 是 0 —— 未测 FMUL 立即数源，故不设 FmulImm。
    FaddConst = 0x7621,  // FADD Rd, Rs, c[0][off]
    FaddImm = 0x7421,    // FADD Rd, Rs, <float imm>
    FmulConst = 0x7a20,  // FMUL Rd, Rs, c[0][off]
    // 寄存器源统一是 0x72xx —— 与上面三个的差异不是单个固定 bit，所以单独列值。
    // 实测（spike/sass-fadd，`volatile` 逼 ptxas 落地）：
    //   FADD R0, R0, R3   0x00007221 0x00000003 0x00000000 0x004fca00
    //   FMUL R7, R2, R7   0x02077220 0x00000007 0x00400000 0x008fca00
    // word1 就是第二源的寄存器号（与 IADD3 的 src2_reg 同一位置）。
    FaddReg = 0x7221,  // FADD Rd, Rs, Rt
    FmulReg = 0x7220,  // FMUL Rd, Rs, Rt
    // FFMA（`fma.rn.f32 d, a, b, c`，2026-12-20 实测 spike/ffma/）—— 三源乘加：
    //   `FFMA R5, R0, R5, R7`      w0=0x00057223 w1=0x00000005 w2=0x00000007（寄存器源 Rb）
    //   `FFMA R7, R0, 2, R7`       w0=0x00077823 w1=0x40000000 w2=0x00000007（立即数 2.0f）
    // 字段与 IMAD **完全同构**：Rd=w0.byte2、Ra=w0.byte3、Rb=w1、Rc=w2 低字节。
    // 立即数源多 0x600（0x7223 → 0x7823），与 IADD3 的 imm 档同一套。
    // **没有** FADD/FMUL 那个 0x00400000 的 w2 位。
    FfmaReg = 0x7223,  // FFMA Rd, Ra, Rb, Rc
    FfmaImm = 0x7823,  // FFMA Rd, Ra, <float imm>, Rc
    // ISETP：opcode 本身不分比较关系，关系在 word2 的 bit 12..14。
    // 寄存器源 0x720c / 立即数源 0x780c（差 0x600），见 spike/sass-pred。
    // FSETP：`setp.{eq,ne,lt,le,gt,ge}.f32`（2026-12-21 实测 spike/fsetp/）——
    //   `FSETP.GT.AND P0, PT, R0, c[0x0][0x16c], PT` → w0=0x00007a0b w1=0x00005b00
    //                                                  w2=0x03f04000（GT=4）
    //   `FSETP.GE.AND P3 …`   → w2=0x03f66000（GE=6、P3 → 3<<17）
    //   `FSETP.GEU.AND P1 …`  → w2=0x03f2e000（GEU=14）
    //   `FSETP.GT.AND P4, PT, R0, 0f4B000000, PT` → w0=0x0000780b w1=0x4b000000（浮点位模式）
    // **与 ISETP 同一个位域**（目标谓词 bit17..19、合并谓词 bit23..25），只是：
    //   ① 比较码是 **4 位**（bit12..15）；② 没有 ISETP 那个 0x70 的 U32/S32 尾。
    // opcode：reg 0x720b / imm 0x780b / 常量 bank 0x7a0b。
    FsetpReg = 0x720b,
    FsetpImm = 0x780b,
    IsetpReg = 0x720c,
    IsetpImm = 0x780c,
    // S2R：读特殊寄存器（threadIdx / blockIdx …）。dst 在 byte2，SR 编号在 word2 的 byte1。
    // 依据 spike/sass-s2r/：改 w2 byte1 能让 nvdisasm 在 SR_TID.X/.Y/.Z 之间切换。
    S2R = 0x7919,
    // IMAD.WIDE：`mul.wide.s32/u32` 的 64 位乘法（目的成对、两个 32 位源，第三源恒 RZ）。
    // 实测（spike/mul-wide/，语料 ptxas 直接汇编 PTX）：
    //   IMAD.WIDE     R2, R8, 0x4, RZ     0x08027825 0x00000004 0x078e02ff
    //   IMAD.WIDE.U32 R4, R8, 0xc, RZ     0x08047825 0x0000000c 0x078e00ff
    //   IMAD.WIDE     R2, R4, R5, RZ      0x04027225 0x00000005 0x078e02ff
    //   IMAD.WIDE     R6, R8, c[0x0][0x16c], RZ  0x08067a25 0x00005b00 0x078e02ff
    // bit9/bit11 与 IADD3 同一套（常量 bank / 立即数 / 寄存器源），**有符号与无符号
    // 只差 word2 的 bit 9**（0x078e02ff vs 0x078e00ff）—— 所以不另立 opcode。
    ImadWide = 0x7a25,
    // I2F：`cvt.rn.f32.s32` / `cvt.rn.f32.u32`（整数 → f32，2026-12-19 实测 spike/i2f/）：
    //   `I2F R3, R4`     → w0=0x00037306 w1=0x00000004 w2=0x00201400
    //   `I2F.U32 R3, R0` → w0=0x00007306 w1=0x00000000 w2=0x00201000
    //   `I2F R0, c[0x0][0x170]` → w0=0x00007b06 w1=0x00005c00（常量 bank 档，ctxas 暂不发）
    // **源在 w1**（不是 w0.byte3 —— 与 IADD3/SHF 那套相反），w0.byte3 恒 0；dst 在 w0.byte2。
    // w2 = 0x00201000 | (signed << 10) | (round << 14)：有符号多 0x400；
    // 舍入 rn=0 / rm=1 / rp=2 / rz=3（四种都实测过，见 spike/i2f/README.md）。
    // F2I：`cvt.{rzi|rmi|rpi|rni}.{s32,u32}.f32`（2026-12-21 实测 spike/f2i/）：
    //   `F2I.TRUNC.NTZ R5, R0`     → w0=0x00057305 w1=0x00000000 w2=0x0020f100
    //   `F2I.U32.TRUNC.NTZ R7, R0` → w0=0x00077305 w1=0x00000000 w2=0x0020f000
    //   舍入在 w2 的 bit14..15（rn=0 / rm=1 / rp=2 / rz=3）：
    //     rni 0x00203100 / rmi 0x00207100 / rpi 0x0020b100 / rzi 0x0020f100
    //   U32 把 bit8（0x100）清掉（有符号才置）。
    //   常量 bank 源：`F2I.TRUNC.NTZ R5, c[0x0][0x168]` → w0=0x00057b05 w1=0x00005a00
    // 与 I2F **同形**：dst = w0.byte2、**源在 w1**（src2_reg）、w0.byte3 恒 0。
    // FRND：`cvt.{rzi|rmi|rpi|rni}.f32.f32`（2026-12-21 实测 spike/frnd/）——
    //   `FRND.TRUNC R5, R0` → w0=0x00057307 w1=0x00000000 w2=0x0020d000
    //   `FRND.FLOOR` 0x00205000 / `FRND.CEIL` 0x00209000 / `FRND`(rni) 0x00201000
    // 与 F2I **同形**（dst = w0.byte2、源在 w1、byte3 恒 0），w2 = 0x00201000 | (舍入 << 14)。
    FRND = 0x7307,
    F2I = 0x7305,
    I2F = 0x7306,
    // IABS：`abs.s32 d, a`（2026-12-21 实测 spike/abs/）—— 与 I2F 同形：
    //   `IABS R7, R2`  → w0=0x00077213 w1=0x00000002 w2=0x00000000（寄存器源）
    //   `IABS R5, R2`  → w0=0x00057213 w1=0x00000002
    // `IABS R5, c[0x0][0x168]` → w0=0x00057a13 w1=0x00005a00（常量 bank，ctxas 不发）
    // dst = w0.byte2、**源在 w1（src2_reg）**、w0.byte3 恒 0、**w2 恒 0**。
    // 寄存器源 0x7213 / 常量 bank 0x7a13（bit 11）。
    Iabs = 0x7213,
    // SEL / FSEL：`selp.b32|u32` → SEL、`selp.f32` → **FSEL**（2026-12-21 实测 spike/selp/）：
    //   `SEL  R9, R0, R5, P0`        w0=0x00097207 w1=0x00000005 w2=0x00000000
    //   `SEL  R7, R0, R5, !P1`       w2=0x04800000
    //   `SEL  R5, R0, R5, !P2`       w2=0x05000000
    //   `SEL  R9, R11, 0x7, P0`      w0=0x0b097807 w1=0x00000007（立即数源）
    //   `SEL  R5, R11, c[0x0][0x16c], P0` w0=0x0b057a07（常量 bank）
    //   `FSEL R5, R7, c[0x0][0x168], !P0` w0=0x07057a08 w1=0x00005a00 w2=0x04000000
    //   `FSEL R7, R7, 1.5, !P0`      w0=0x07077808 w1=0x3fc00000（浮点位模式）
    // 字段：Rd = w0.byte2、Ra = w0.byte3、Rb = w1、**谓词在 w2 的 bit23..25、取反在 bit26**
    // —— 与 ISETP 的合并谓词同一个位域。opcode：SEL 0x7207 / 0x7807 / 0x7a07，
    // FSEL 0x7208 / 0x7808 / 0x7a08（reg / imm / 常量 bank）。
    // PRMT：`prmt.b32 d, a, b, sel`（2026-12-21 实测 spike/prmt/）：
    //   `PRMT R5, R7, R5, R0`          w0=0x07057216 w1=0x00000005 w2=0x00000000
    //   `PRMT R7, R7, 0x5410, R4`      w0=0x07077816 w1=0x00005410 w2=0x00000004
    //   `PRMT R7, R9, R9, c[0x0][0x16c]` w0=0x09077616 w1=0x00005b00 w2=0x00000009
    // 字段：Rd = w0.byte2、Ra = w0.byte3（第一个数据字）、**w1 = 字节选择子**
    // （寄存器 0x7216 / 立即数 0x7816）、**w2 低字节 = 第二个数据字 b**。
    // ⚠️ ptxas 有时会发 **0x7616**（把 w1 与 w2 低字节**互换**，让常量 bank 能落进 w1）——
    //    见 README 的「两种 opcode」。ctxas 只发 0x7216 / 0x7816 这两档。
    PrmtReg = 0x7216,
    PrmtImm = 0x7816,
    SelReg = 0x7207,
    SelImm = 0x7807,
    FselReg = 0x7208,
    FselImm = 0x7808,
    // IMNMX：`max.s32/u32` / `min.s32/u32`（2026-12-20 实测 spike/imnmx/）：
    //   `IMNMX     R7, R0, R5, !PT` → w0=0x00077217 w1=0x00000005 w2=0x07800200  （max.s32）
    //   `IMNMX     R9, R0, R5, PT`  → w2=0x03800200                              （min.s32）
    //   `IMNMX.U32 R7, R0, R5, !PT` → w2=0x07800000                              （max.u32）
    //   `IMNMX     R11, R0, 0x7, !PT` → w0=0x000b7817 w1=0x00000007              （立即数源）
    // 字段与 IADD3 **同一套**：dst = w0.byte2、Ra = w0.byte3、Rb = w1（立即数 / 寄存器，
    // opcode 的 bit9 / bit11 按源类型清）；w2 = 0x03800000 | (max ? 0x04000000 : 0)
    // | (有符号 ? 0x200 : 0)。
    Imnmx = 0x7a17,
    // SHF.R（`shr.s32` / `shr.u32`，2026-12-20 实测 spike/shr/）：
    //   `SHF.R.U32.HI R7, RZ, 0x2, R0`  → w0=0xff077819 w1=0x00000002 w2=0x00011600
    //   `SHF.R.U32.HI R15, RZ, R5, R0`  → w0=0xff0f7219 w1=0x00000005 w2=0x00011600
    // **与 SHF.L 的布局不同**（别照抄 ShfL）：
    //   dst = w0.byte2、**byte3 恒 RZ(0xff)**（`.HI` 形态）、被移位的源在 **w2 低字节**（rc_reg）、
    //   位移量在 **w1** → 两个 opcode 按「w1 是立即数还是寄存器」分（都是实测值）：
    //   w2 = 0x00011400 | (unsigned ? 0x200 : 0) | <源寄存器>。
    // ⚠️ 不能与 `ShfL`（0x7a19）共用一个枚举值 —— 那样 SHF.L 会被当成 SHF.R（踩过）。
    ShfRImm = 0x7819,  // SHF.R.{S32,U32}.HI Rd, RZ, <imm>, Rs
    ShfRReg = 0x7219,  // SHF.R.{S32,U32}.HI Rd, RZ, Rn, Rs
    // ATOMG / ATOMG.E.CAS（`atom.global.*`，2026-12-24 实测 spike/atom/）：
    //   w0 = opcode | dst<<16 | addr<<24       （dst = 返回的**旧值**）
    //   w1 = 值寄存器（CAS：compare 值）
    //   w2 = 0x081ee1c4 | (op << 23) | (type << 9)          ← 算术/逻辑族
    //        0x001ee100 | (type << 9) | new_reg             ← CAS（新值在 w2 低字节）
    //   op（bit23..26）= ADD0/MIN1/MAX2/INC3/DEC4/AND5/OR6/XOR7/EXCH8；
    //   type（bit9..11）与 src_unsigned 同一套：0=u32·b32、1=s32、2=64 位、3=f32、
    //     5=s64、6=f64（ptxas 实测的 `w2` 逐档见 golden/atomg.txt）。
    // **ATOMG 没有立即数槽** → 立即数先 `MOV` 进寄存器（lower 的 emit_atom 做）。
    Atomg = 0x79a8,
    AtomgCas = 0x73a9,
    // 位操作三兄弟（`popc.b32` / `brev.b32` / `clz.b32` 的 FLO 那一半）—— 2026-12-24 实测：
    //   w0 = opcode | dst<<16（byte3 恒 0）、w1 = 源、w2 = 0（FLO 是 0x000e0000）。
    //   ptxas 的 `POPC R8, R6` / `BREV R7, R1` / `FLO.U32 R6, R1` 逐字节见 golden/bits.txt。
    // ⚠️ `clz.b32` **不是一条指令**：ptxas 发 `FLO.U32 Rd, Rs` + `IADD3 Rd, -Rd, 0x1f, RZ`。
    Popc = 0x7309,
    Brev = 0x7301,
    Flo = 0x7300,
    // `wmma.mma` 落成的 **HMMA.16816.F32**（2026-12-25 实测，spike/wmma/）：
    //   w0 = 0x723c | dst<<16 | Ra<<24、w1 = Rb、w2 = 0x1800 | Rc
    //   **每个操作数是一个 4/2 连号寄存器组的起点**（A 4 个、B 2 个、C/D 4 个）。
    Hmma = 0x723c,
    // `.sync.aligned` 的 `WARPSYNC 0xffffffff`（w1 = 0xffffffff、w2 与 EXIT/BRA 同骨架）。
    Warpsync = 0x7948,
    // `cp.async.*`（2026-12-25 实测，spike/cp.async/）：
    //   `cp.async.ca.shared.global [d], [s], 16` → `LDGSTS.E.128 [Rd], [Rs.64]`
    //     w0 = opcode | Rd<<16 | Rs<<24、w1 = 共享偏移 << 12、
    //     w2 = 0x0b921844 + 宽度码 − (cg ? 0x20000 : 0)（宽度码 4→0、8→0x200、16→0x400）
    //   `cp.async.commit_group` → `LDGDEPBAR`（w1/w2 = 0）
    //   `cp.async.wait_group N` → `DEPBAR.LE SB0, N`（w1 = 0x8000 | N<<6）
    Ldgsts = 0x7fae,
    Ldgdbar = 0x79af,
    Depbar = 0x791a,
    // `cvt.rn.f16.f32` → **`F2FP.F16.F32.PACK_AB Rd, RZ, Ra`**（2026-12-25 实测，spike/f16/）：
    //   w0 = opcode | dst<<16 | 0xff<<24（Ra 恒 RZ）、w1 = 源、w2 = 0xff（Rc 恒 RZ）。
    F2fp = 0x723e,
    // `cvt.f32.f16` → **`HADD2.F32 Rd, -RZ, Ra.H0_H0`**（同上实测）：
    //   w0 = opcode | dst<<16 | 0xff<<24（Ra = -RZ）、w1 = 0x20000000 | 源（.H0_H0）、w2 = 0x4100。
    Hadd2 = 0x7230,
};

// ISETP 的比较码，落在 word2 的 bit 12..14（`code << 12`）。
// 八个值全部由 `spike/sass-pred/probe_cmpcode.py` 实测：改已编译字节再让 nvdisasm 判定。
// 不能靠 nvcc 产物反推 —— ptxas 对比较做 De Morgan，`a < b` 一律编成 `ISETP.GE`。
enum class CmpCode : std::uint8_t {
    F = 0,
    LT = 1,
    EQ = 2,
    LE = 3,
    GT = 4,
    NE = 5,
    GE = 6,
    T = 7,
    // 8..15 是 FSETP 的**无序**那半（4 位码，`setp.neu/ltu/...` 用）。
    // 语料里只有有序的 `setp.{gt,lt}.f32`，所以 ctxas 现在只用到 0..7；
    // NEU 先摆在这（实测 ptxas 对 `setp.eq.f32` 会发 NEU + 取反谓词）。
    NEU = 13,
};

// 访存宽度。u32 / u8 是 STG 测的；U16 来自 shared（`STS.U16`，spike/lowcost-batch/）。
// 未测的宽度不猜，调用方要自己扩。
enum class MemWidth : std::uint8_t {
    U32,
    U8,
    U16,  // `st.shared.b16/u16` / `ld.shared.u16`（宽度码 0x400，与 STS.U16 实测一致）
    U64,  // local 的 `.64`（`STL.64` / `LDL.64`，2026-12-19）；shared 的 `.64` 同一档
};

[[nodiscard]] inline bool is_mem(Op op) {
    return op == Op::StE || op == Op::StgE || op == Op::LdgE || op == Op::StsE ||
           op == Op::LdsE || op == Op::StlE || op == Op::LdlE || op == Op::LdE;
}

// shared 访存的 word2（spike/sass-shared/ 实测）：两条都是 0x00004800。
// 与 STG 的 0x0c101904 / LDG 的 0x0c1e1900 不同 —— 别抄错。
inline constexpr std::uint32_t kSharedWord2 = 0x00004800;

// BAR.SYNC 的 word2（spike/sass-bar/ 实测）：恒 0x00010000。
// barrier 编号在 word1 的 bit 22（`n << 22`）。
inline constexpr std::uint32_t kBarSyncWord2 = 0x00010000;
inline constexpr std::uint32_t kBarSyncShift = 22;

// 没有操作数的指令：编码时只用 opcode，不碰寄存器字段。
[[nodiscard]] inline bool is_branch(Op op) {
    return op == Op::Bra;
}

// 浮点算术（FADD / FMUL）。抽成谓词是给 encode 的 w2 分派 / parse 的寄存器型解析共用：
// 两个地方都要判「这是不是浮点二元算术」。
[[nodiscard]] inline bool is_fp_arith(Op op) {
    return op == Op::FaddConst || op == Op::FaddImm || op == Op::FaddReg ||
           op == Op::FmulConst || op == Op::FmulReg;
}

// FMUL 的 word2 多一个 0x00400000（FADD 是 0）。常量/寄存器形态都一样。
[[nodiscard]] inline bool is_fmul(Op op) {
    return op == Op::FmulConst || op == Op::FmulReg;
}

// FFMA 的两个形态（Rb 是寄存器 / 浮点立即数）。**不能并进 is_fp_arith** ——
// FADD/FMUL 的 w2 是「0 或 0x00400000」，FFMA 的 w2 是 Rc（低字节）。
[[nodiscard]] inline bool is_ffma(Op op) {
    return op == Op::FfmaReg || op == Op::FfmaImm;
}

// 第二源（第三个操作数）是寄存器的指令。解析时用它决定要不要读 ops[2] ——
// `IMAD.MOV.U32 Rd, RZ, RZ, src` 的 src 在 ops[3]，ops[2] 只是占位 RZ。
[[nodiscard]] inline bool has_second_reg_src(Op op) {
    return op == Op::Iadd3 || op == Op::Lop3 || op == Op::ShfL || op == Op::ImadWide ||
           is_fp_arith(op);
}

// FSETP 的两个形态（浮点比较）。与 ISETP 共用 w2 的位域，但 opcode 与比较码宽度不同。
[[nodiscard]] inline bool is_fsetp(Op op) {
    return op == Op::FsetpReg || op == Op::FsetpImm;
}

[[nodiscard]] inline bool is_isetp(Op op) {
    return op == Op::IsetpReg || op == Op::IsetpImm;
}

// SHF.R 的两个变体（位移量是立即数 / 寄存器）。
[[nodiscard]] inline bool is_shfr(Op op) {
    return op == Op::ShfRImm || op == Op::ShfRReg;
}

[[nodiscard]] inline bool has_no_operands(Op op) {
    return op == Op::Exit || op == Op::Nop;
}

// atom 的两个 opcode（算术/逻辑族 + CAS）。字段布局见 encode.cpp 的 w0_atom / w2_atomg。
[[nodiscard]] inline bool is_atomg(Op op) {
    return op == Op::Atomg || op == Op::AtomgCas;
}

// 带「w1 的高 24 位 = 地址偏移」这个字段的指令：访存族 + atom（同一个字段，见 spike/atom/ §7）。
// 抽成谓词是给 `validate_operand` 共用（那条 if 的 CCN 已经贴着 10 的上限）。
[[nodiscard]] inline bool has_mem_offset(Op op) {
    return is_mem(op) || is_atomg(op);
}

// 一条指令的编码输入。字段按"编码上的作用"命名，不按 SASS 语法的操作数顺序。
//
// **访存与寄存器型的字段位置不同**，这是实测出来的、不是笔误：
//   STG.E [Ra], Rs → 数据寄存器 Rs 在 word1 bit 0..7，地址寄存器 Ra 在 word0 bit 24..31
//   LDG.E Rd, [Ra] → 目的寄存器 Rd 在 word0 bit 16..23，地址寄存器 Ra 在 word0 bit 24..31
// 照语法顺序"dst 在 bit16、src 在 bit24"去套 STG 会编错，所以这里显式区分 `dst` 与 `addr_reg`。
struct Insn {
    Op op = Op::Exit;
    int dst = 0;         // 寄存器型：目标；STG：源数据；LDG：目的
    int src_tail = kRz;  // 寄存器型：word0 的 byte3（第二源）
    int addr_reg = 0;    // 访存：地址寄存器（word0 的 byte3）
    // imm 的三种解释，由 op 决定：
    //   寄存器型 + imm_is_const → 常量 bank 的字节偏移（编码时 <<6）
    //   寄存器型 + !imm_is_const → 立即数原值
    //   访存                     → 内存偏移（字节，原值，不 <<6）
    std::uint32_t imm = 0;
    bool imm_is_const = false;
    // 常量 bank 的**文本编号**（`c[0xN]` 里的 N）：0 = `c[0x0]`、4 = `c[0x4]`（全局变量地址槽）。
    // ⚠️ 编码时**不是**直接写进 w1：实测（spike/cubin-global/ §6）`c[0x4]` → w1 bit24..31 = **1**
    // （`c[0x0]` 是 0）。映射在 `encode.cpp: const_bank_field()`。
    std::uint8_t const_bank = 0;
    // 第二源是**寄存器**时的寄存器号（>= 0 生效）；与 imm 互斥。
    // 编码上由 opcode 的 bit 11 标记（`SHF.L.U32` 0x7a19 → 0x7219），
    // 此时 word1 直接放寄存器号而不是偏移/立即数。
    // 依据：spike/sass-regop/ 里 `SHF.L.U32 R5, R0, R5, RZ` = w0=0x00057219 w1=0x5。
    int src2_reg = -1;
    // IMAD 家族的**加数 Rc**（w2 的低字节）。`IMAD Rd, Ra, Rb, Rc` 的字段是：
    //   Rd = w0.byte2、Ra = w0.byte3（src_tail）、Rb = w1（imm/src2_reg）、Rc = w2.low8。
    // `IMAD.MOV.U32 Rd, RZ, RZ, Rs` 就是 Ra=Rb=RZ、**Rc=Rs** 那一档（实测 ptxas）。
    int rc_reg = kRz;
    // IMAD 家族的**有符号位**（w2 的 bit 9 = 0x200）。实测 ptxas：
    //   `mad.lo.s32` → `IMAD R7, R0, 0x3, R5` w2=0x078e0205（有 0x200 → nvdisasm 显示 "IMAD"）
    //   而 `IMAD.MOV.U32 Rd, RZ, RZ, Rs` 的 w2=0x078e00ff（无 0x200）。
    bool imad_signed = false;
    std::uint8_t lut = 0;            // 仅 Lop3：三输入真值表（AND=0xc0 / OR=0xfc / XOR=0x3c）
    bool negate = false;             // 仅 Iadd3：第三源取反（= 减法，不单独占 opcode）
    // 仅 Iadd3.X：第三源**按位非**（64 位减法的**高半**，见 spike/sub64/）。
    // 与 negate **同一个 w1 bit31**（ptxas 实测：`IADD3 Rd, Pn, Ra, -Rb, RZ` 与
    // `IADD3.X Rd, Ra, ~Rb, RZ, Pn, !PT` 的 w1 都只差那一位）—— 位相同，文本不同。
    bool not_b = false;
    // funnel 型 SHF（两个源字都在：w1 的移位量 + rc 的另一个源字）。
    //   ShfRImm：`SHF.R.U64`（64 位右移的**低半**）—— w2 = 0x1200 | rc；
    //     实测 `SHF.R.U64 R13, R13, 0x2, R0` → w0=0x0d0d7819 w1=0x00000002 w2=0x00001200。
    //   ShfL：`SHF.L.U64.HI`（64 位左移的**高半**，`shl.b64`）—— w2 = 0x00010200 | rc；
    //     实测 `SHF.L.U64.HI R3, R4, 0x2, R6` → w0=0x04037819 w1=0x00000002 w2=0x00010206。
    bool shf_u64 = false;
    MemWidth width = MemWidth::U32;  // 仅访存
    /// 仅 LdgE：`ld.global.nc.*` 的只读档（SASS 的 `LDG.E.CONSTANT`）。
    /// 实测（spike/lowcost-batch/）：与普通 LDG.E **同 opcode**（0x7981），
    /// 只差 word2 的 bit15（0x8000）—— 0x0c1e1900 → 0x0c1e9900。
    bool ldg_constant = false;
    /// 控制字里 stall 字段的**额外拍数**（默认 0）。由 `apply_wait_model`（encode.cpp）
    /// 按「相邻的谓词写→读」设 1：ISETP 的基准 stall 是 2，而谓词要 3 拍才可读
    /// （见 spike/wait-model/）。注意：它**不进文本**，所以必须在 encode 之前设好。
    std::uint8_t stall_extra = 0;
    /// 控制字的**写屏障**（bit 14..16，0..5；7 = 不用）与**等待掩码**（bit 20..25）。
    /// 只给「变长延迟」的指令用（访存读）：生产者在 wbar 上挂个号，消费者在 wait_mask
    /// 里等它。由 `apply_scoreboards`（encode.cpp）填；固定延迟的指令不碰这两个字段。
    std::uint8_t wbar = 7;
    std::uint8_t wait_mask = 0;
    // 仅 Bra：谓词号 0..7（7 = 无条件）与取反位。编码时拼进 opcode 的 bit 12..14 / bit 15，
    // 不是独立字段 —— 依据 spike/mb-branch/ 的 11 条 BRA 对照表。
    std::uint8_t pred = 0;
    bool pred_not = false;
    // 仅 ISETP：比较码；`dst` 此时是**目标谓词**编号（0..7），不是寄存器。
    CmpCode cmp = CmpCode::EQ;
    /// 仅 ISETP：**合并谓词**（文本里最后一个操作数）。7 = `PT`（默认 —— 老的 golden 全是它），
    /// 0..6 = `Pn`。位域：w2 的 bit23..25（7 = PT），bit26 = 取反。
    /// 实测见 spike/movpred/（改字节让 nvdisasm 判定）。
    /// 用途：`mov.pred %pX, %pY` 用 `ISETP.T.AND Px, PT, RZ, RZ, Py` 编 —— cmp=T 恒真、
    /// 与合并谓词 AND ⇒ 结果就是 Py（SASS 没有谓词搬移指令）。
    std::uint8_t isetp_combine = 7;
    // ISETP 的 **BoolOp**（PTX `setp.CmpOp.BoolOp` 的那三个）：0 = AND / 1 = OR / 2 = XOR。
    // w2：OR → |0x400、XOR → |0x800（ptxas 实测 `UISETP.GT.OR` = 0x04744670、
    // `.XOR` = 0x04704a70、`.AND` = 0x04724270 —— 差的就是这两个位）。
    // 64 位比较就靠它拼（见 emit_setp_64）。
    std::uint8_t isetp_boolop = 0;
    // ISETP 的**有符号**档（w2 的 bit9 = 0x200）：`setp.*.s32` / 64 位比较的**高半**。
    // 文本上 `.U32` 那个位不写（`ISETP.GT.AND …` 而不是 `ISETP.GT.U32.AND …`）。
    // ⚠️ 以前这里一直当无符号编（10 个产物是错的），2026-12-21 修的。
    bool isetp_signed = false;
    // ISETP 的 **`.EX`** 档（64 位比较的高半）：w2 加 0x100，bit4..6 从 7(PT) 换成
    // 「额外谓词」（= 低半那次比较的结果，见 spike/isetp64/）。
    bool isetp_ex = false;
    std::uint8_t isetp_ex_pred = 7;
    /// 仅 S2R：特殊寄存器编号（0x21 = SR_TID.X，0x25 = SR_CTAID.X …）。
    std::uint8_t sr = 0;
    /// 仅 ImadWide：`mul.wide.u32`（无符号）档。有符号/无符号只差 word2 的 bit 9。
    bool wide_unsigned = false;
    /// 有符号/无符号那一对形态的**共用位**（`cvt.rn.f32.u32` 的 `I2F.U32` 用 w2 的 bit 10
    /// = 0x400；`shr.u32` 的 `SHF.R.U32.HI` 用 w2 的 bit 9 = 0x200）——
    /// 字段名取「语义」不取「哪一位」，位域由各 op 的编码函数自己定。
    bool src_unsigned = false;
    /// 仅 Ldgsts（`cp.async.*`）：拷贝字节数（4 / 8 / 16）与 `.cg` 档（`BYPASS`，绕 L1）。
    std::uint8_t cp_bytes = 4;
    bool cp_bypass = false;
    /// 仅 F2I：舍入模式（0 = rni、1 = rmi、2 = rpi、3 = rzi）→ w2 的 bit14..15。
    std::uint8_t f2i_round = 3;
    /// 仅 SHF：`shf.l.wrap.b32` / `shf.r.wrap.b32`（环绕档，2026-12-21 spike/shfwrap/）。
    /// w2 的 bit11（0x800）= `.W`；走 `.L` 还是 `.R` 由 `shf_left` 定（bit16 = `.HI` 只跟
    /// `shf.l.wrap` 走 —— 实测 `SHF.L.W.U32.HI` 0x10e00 / `SHF.R.W.U32` 0x1e00）。
    bool shf_wrap = false;
    bool shf_left = false;
    /// 仅 Imnmx：`max.*`（w2 的 bit 26 = 0x04000000）—— `false` = `min.*`（SASS 的 `PT` 那一档）。
    bool imnmx_max = false;
    /// 仅 Iadd3：**第一源（Ra，w0.byte3）取负**（w2 的 bit8 = 0x100）——
    /// `clz.b32` 的第二条 `IADD3 Rd, -Rd, 0x1f, RZ`（ptxas 实测 w2 = 0x07ffe1ff）。
    /// 与 `negate`（第三源 Rb 取负，w1 的 bit31）**不是同一位**，别混。
    bool iadd3_neg_a = false;
    /// 仅 Atomg：原子操作码（w2 的 bit23..26）—— 0 ADD / 1 MIN / 2 MAX / 3 INC / 4 DEC /
    /// 5 AND / 6 OR / 7 XOR / 8 EXCH。CAS 是另一个 opcode（`AtomgCas`），不看这个字段。
    std::uint8_t atom_op = 0;
    /// 仅 Atomg / AtomgCas：**类型档**（w2 的 bit9..11）—— 0 = u32·b32、1 = s32、2 = 64 位、
    /// 3 = f32、5 = s64、6 = f64（与 `src_unsigned` 同一个位域，见 spike/atom/）。
    std::uint8_t atom_type = 0;
    /// 仅 Atomg / AtomgCas：**新值寄存器**（w2 的低字节）；compare 值走 `src2_reg`（w1）。
    int atom_new = kRz;
    /// 仅 Iadd3：**进位输出谓词**（64 位加法的低半）。0..7，**7 = 不写进位** —— 那一档
    /// 的 word2 正好回到普通 IADD3 的 0x07ffe0ff（见 encode.cpp 的 iadd3_word2）。
    std::uint8_t carry_out = 7;
    /// 仅 Iadd3：`.X` 高半的**进位输入谓词** 0..7；**-1 = 不是 `.X` 形态**。
    /// 低半 `IADD3 Rd, Pn, Ra, Rb, RZ` + 高半 `IADD3.X Rd+1, …, Pn, !PT` 才是 64 位加，
    /// 位域与小样本见 spike/add64/。
    int carry_in = -1;
};

// 供诊断/单测用的可读形式，例如 `IADD3 R5, R5, c[0x0][0x16c], RZ`。
std::string to_string(const Insn& insn);

}  // namespace ctxas::sass
