# 端到端：带 `if` 的 kernel 从 PTX 到可被 nvdisasm 读懂的 cubin

**结论：通了。** PTX → `lower` → `emit-text` → `rebuild-cubin` → nvdisasm 能正确反汇编，
包括条件分支的两个标签目标。

复现步骤见文末。

## 输入

`k.ptx`（手写，不是 `nvcc -ptx` 的产品 —— 后者会把 `if` 优化成无分支的 `selp`）：

```ptx
setp.gt.u32 %p1, %r1, 10;
@%p1 bra L_then;
add.u32 %r2, %r1, 2;
bra.uni L_end;
L_then:
add.u32 %r2, %r1, 1;
L_end:
st.global.u32 [%rd1], %r2;
```

## 我们产的 cubin（`ours.sass`）

```
/*0000*/  IMAD.MOV.U32 R1, RZ, RZ, c[0x0][0x28]
/*0010*/  ULDC.64 UR4, c[0x0][0x118]
/*0020*/  MOV R2, c[0x0][0x160]
/*0030*/  MOV R3, c[0x0][0x164]
/*0040*/  IMAD.MOV.U32 R4, RZ, RZ, c[0x0][0x168]
/*0050*/  ISETP.GT.U32.AND P0, PT, R4, 0xa, PT ;
/*0060*/  @P0 BRA `(.L_x_0)
/*0070*/  IADD3 R5, R4, 0x2, RZ
/*0080*/  BRA `(.L_x_1)
/*0090*/  IADD3 R5, R4, 0x1, RZ
/*00a0*/  STG.E [R2.64], R5
/*00b0*/  EXIT
```

## ptxas 的（`ptxas.sass`）

```
/*0050*/  UIADD3 UR4, UR5, 0x1, URZ
/*0060*/  @!UP0 UIADD3 UR4, UR5, 0x2, URZ     ← 谓词化，没有分支
```

**两者语义等价，形态不同**：ptxas 用 uniform 寄存器 + 谓词化运算把分支消掉了，
我们直译成真分支。

## 关键证据

`ours.sass` 里的 `.L_x_0` / `.L_x_1` **不是我们写进去的文本** ——
`lower` 输出的是数值偏移（`@P0 BRA 32` / `BRA 16`），标签是 **nvdisasm 自己
从偏移算出来的**：

- `@P0 BRA` @0x60，偏移 +32 → 目标 0x60+32+16 = 0x90 ✓（then 分支的 `IADD3 ... 0x1`）
- `BRA` @0x80，偏移 +16 → 目标 0x80+16+16 = 0xa0 ✓（`STG`）

也就是说：**别人（nvdisasm）按 ISA 规则把我们算的偏移解释成了正确的跳转目标。**

## 复现

```bash
cd /tmp/e2e
# 1) 我们的链路
ctxas lower k.ptx -o k.sass
# 补 12 条 NOP 对齐（见下）
ctxas emit-text k.sass -o k.bin
# 2) 拿 ptxas 的 cubin 当 ELF 模板
nvcc -cubin -arch=sm_89 k.cu -o k_base.cubin
# 3) 换掉 .text
ctxas rebuild-cubin k_base.cubin -o k_ours.cubin --text k.bin
# 4) 验证
nvdisasm -c k_ours.cubin
```

## 两个卡点

### ① `rebuild-cubin` 要求 `.text` **同尺寸**

模板是 ptxas 产的（24 条 = 384 字节），我们只有 12 条（192 字节）。CLI 直接拒绝。

这里的处理是**补 12 条 NOP 凑到 384 字节**。这是权宜之计 —— 真正的做法要么是让
`rebuild-cubin` 支持改 `.text` 尺寸（要同步修 ELF 的 section header 与偏移），
要么是我们自己从零打 cubin。**目前两者都没做**，所以这次端到端严格说是
「前 12 条是我们的，后 12 条是填充」。

### ② `rebuild-cubin` 的错误信息丢过一次

尺寸不符时 `replace_text` 先 `error->clear()` 再返回，调用方看到空 error 又打印一行
「ctxas: 」，用户端什么都看不到。已修（先自己 `fprintf` 再清）。

## 没覆盖的

- **执行验证**：没在 GPU 上跑过。现在的证据只到「nvdisasm 读得懂」，不到「行为对」。
- **整个 cubin 的字节级对照**：我们和 ptxas 的指令序列本来就不同（真分支 vs 谓词化），
  逐字节比不对。能比的是「同一段 PTX 的语义」，那需要执行。
