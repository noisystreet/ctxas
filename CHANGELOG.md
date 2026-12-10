# Changelog

格式参考 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，
版本号遵循 [Semantic Versioning](https://semver.org/lang/zh-CN/)。

## [Unreleased]

### Added

- **许可证：Apache-2.0**（2026-12-09）。不含 LLVM exception —— 本仓不链、不派生 LLVM 代码，
  那条例外在这里没有适用场景（与 `hacc` 的 `Apache-2.0 WITH LLVM-exception` 的差异已写进 README）。
- **工程骨架（2026-12-09）**：CMake + CTest、`.clang-format` / `.clang-tidy`、lizard CCN 门禁、
  pre-commit、Markdown 行宽检查；所有入口收敛到 `make check`。
- **`ctxas check <file.ptx>` 的最小可用实现**：token 流（跨行安全，PTX 的函数名与 `call` 目标都可能换行）
  + 两条规则：
  - **R1**：`.extern .func` 声明了、被 `call` 调用、但没有定义 → 报错（hacc 历史上最贵的一类假绿）；
  - **R2**：`.target` 与 `--arch=` 不一致、或缺少 `.target` → 报错。
- **测试 9 条**：4 个单元（tokenizer / 两条规则 / 版本注入）+ 5 个 CLI 集成。
  正例用 **hacc 真实产物快照**（`tests/cases/hacc_device_call.ptx`），负例为人工注入并在文件头注明期望。

- **S2 第一轮（SASS 编码差分）**（2026-12-09）：探针 `spike/sass-s2/`。用「只改内联 PTX 的一条指令」
  的办法定位字段：opcode = word0 bit 0..15、目标寄存器 = bit 16..23、立即数 = word1、
  常量偏移 `<<6` + bit9 标记、LOP3 的 LUT = bit 72..79、IADD3 取反 = bit 63。
  两个关键发现：**位运算三条 PTX 共用一条 LOP3 编码（只差 LUT）**、**sub 复用 add 的编码（差取反位）**
  —— 枚举量远低于预估。**调度位（word3）未定，是 M-a 的下一步硬门槛。**

- **word3（调度控制字）验证**（2026-12-09）：探针 `spike/word3/`。只改 `.text` 里指定分组的
  4 字节 word3，其余字节不动，三个 kernel（含 104 条真分支）× 六分组 × 两填充值实测：
  **填 `0x000fc000` 全部跑对；填 `0` 会 hang（单条 `EXIT` 改 0 就挂）**。
  → **M-a 不必先实现调度计算**，最大未知量从「要写全序调度器」降为「每类指令填一个常量」。
  附带证据：填固定值后依赖链仍正确，支持 Volta+ 硬件互锁之说。

- **M-a 第一批：SASS 编码器**（2026-12-09）：新增 `src/sass/`（`Insn` 描述 + `encode()`），
  覆盖 7 个编码形态：`IMAD.MOV`(imm/const) / `MOV`(const) / `IADD3` / `LOP3`(LUT 0xc0/0xfc/0x3c) /
  `SHF` / `EXIT`。opcode 与字段位置全部来自实测，不抄社区表。
- **golden 表**（`tests/golden/sass/`，11 条）：由 `spike/sass-golden/gen_golden.py` 从 ptxas
  真实输出冻结，**单测不调 nvcc**（守住「不依赖 CUDA toolkit」的边界）。
- **`test_sass_encode`**：双档断言 —— 前 12 字节逐字节等于 ptxas（形态）+ `to_string()` 复现
  golden 文本（语义）+ word3 等于 `kControlWord`。反向验证做过：改 LOP3 opcode 只让 3 行红且
  指向第 1 字节；改常量移位 6→7 让所有常量行红。

- **M-a 第二批：访存编码**（2026-12-09）：`STG.E`/`LDG.E`（u32；STG 另有 u8）。
  探针 `spike/sass-mem/` 定位字段，**关键发现：`STG` 的数据寄存器在 word1 bit 0..7，
  而 `LDG` 的在 word0 bit 16..23** —— 照语法顺序套会编错且很像对的。另：内存偏移
  存原值（**不 <<6**，与常量 bank 偏移相反）。golden 新增 6 条（共 17 条）。
  反向验证：把 STG 数据寄存器错放 word0 byte2 → 红（`867905…` vs `867900…`）；
  u32/u8 宽度互换 → 红（`0419…` vs `0411…`）。

- **M-a 第三批：`emit-text` + e2e**（2026-12-09）：新增 `src/sass/parse.*`（SASS 文本 → `Insn`，
  测试与工具共用同一实现）、CLI 子命令 `ctxas emit-text <spec> -o <out>`、`Op::Uldc64` / `Op::Nop`
  （golden 共 18 条）。
- **e2e 通过**（`spike/e2e-simple/`）：ctxas 自产的 256 字节 `.text` 塞进真实 cubin 容器，
  驱动 load+launch+sync 成功、`out[0] == 42`。
  过程中发现一条**只给 700 不报错**的硬约束：`[R2.64]` 是 R2:R3 拼的 64 位地址，
  高 32 位要显式 `MOV R3`（只装低半 → 野地址）。golden 与字节比对都发现不了，只能靠 e2e。
  （`ULDC.64 UR4` 原先也被当成必需，**单变量隔离后证伪**：去掉仍跑出 42；保留但不算结论。）
- 反向验证：`STG` 偏移改 `+0x4` → 数值错（实得 0）；`kControlWord = 0` → 挂住（rc=124）；回滚复绿。

- **寄存器源（reg-reg）编码**（2026-12-09）：`src/sass/` 支持第二源为寄存器。
  规则：opcode 的 **bit 11 置位 = word1 是常量/立即数**，清掉即寄存器号（`0x7a19` vs `0x7219`）。
  探针 `spike/sass-regop/`。
- **新增 round-trip 验证**（`spike/sass-regop/verify.py`）：把 ctxas 编出的字节塞进容器、
  交 `nvdisasm` 解码、比对预期文本。用于**拿不到 ptxas 样本**的形态 —— 例如 reg-reg `IADD3`，
  编译器对 `a+b` 一律用 `IMAD.IADD`，没有可比字节。`SHF.L`/`IADD3`/`LOP3` 三条已验证通过。
- `ctxas emit-text` 加 `-v`：逐条打印解析结果与 w0/w1，核对 spec 用。

- **算术语义**（2026-12-09）：`lower` 支持 `add`/`sub`/`and`/`or`/`xor`/`shl`（u32），
  第二源可以是寄存器或立即数。e2e 通过：`out[0] = (x + y) ^ 7`，host 传 20/22 → 45；
  换 100/200 → 299（期望值我一开始算错成 172，实际 300 XOR 7 = 299）。
- **修 `encode` 一处缺陷**：立即数形态与常量 bank 形态原先共用 opcode，实测差 **bit 9**
  （`IADD3 Rd, Ra, 0x55, RZ` = 0x7810 vs 常量 0x7a10）。现在立即数会清 bit 9。
- **e2e 容器签名必须与 PTX 参数列表一致**（两个方向都踩过）：
  容器参数区太小 → 读 `c[0x0][0x168]` 拿到 0，**不报错只是数值错**；
  容器参数区太大 → `cuLaunchKernel` 直接 `CUresult=1`。现已按 PTX 的 `.param` 个数生成容器。

- **寄存器分配改成统一池**（2026-12-09）：原先「64 位从 R2 起、32 位从 R6 起」是两套独立映射，
  `%rd<4>` 一多就占到 R6:R7 而 `%r` 也从 R6 起 —— **撞车且不报错**。现在按声明顺序从同一个池
  分配（64 位占两个连续号），并加了「不相交」的单测。
- **发现借容器的第三种限制**：`.nv.info` 里的 `REG:n` 必须 ≥ 我们实际用的寄存器数，否则驱动报
  `CUresult=715`（非法指令）—— 而编码与反汇编都完全正确。加上此前的「参数区太小→数值错」与
  「参数区太大→CUresult=1」，三种都是借容器的固有限制，M-c 自产容器时要自己写对。

- **寄存器分配：生命期复用（线性扫描）**（2026-12-09）：两遍解析 —— 先收集每个虚拟寄存器的
  `[首次出现, 最后使用]` 区间，按 start 排序做线性扫描，死掉的立即回收。直线代码下这是精确的。
  效果：`min_multi`（5 个中间值）从 R14 压到 **R6**，因此也能进 e2e 了（62 / 328 均通过）。
- 更正上一轮的一个说法：容器 `REG:n` 的**实际阈值不等于 n** —— `REG:4` 时用 R9 能跑过、
  用 R14 才报 715。阈值未测出，别当精确上限用。

- **`ISETP`/谓词字段定位（第一轮）**（2026-12-09）：探针 `spike/sass-pred/`，**未写编码器**。
  已定位：opcode `0x720c`（reg）/`0x780c`（imm）、**谓词编号在 w2 的 bit 17..19**、
  比较码在 w2 的 byte1 bit 4..6（GE `0x60`/GT `0x40`/NE `0x50`）、源类型位与算术类同规则。
  三个坑：① ptxas 会**取反**比较（`setp.lt` → `ISETP.GE` 并交换 selp 取值），所以
  「源码关系→比较码」不是固定映射；② `.reg .pred q` 仍被分到 P0，要两个谓词都活着才看得到差异；
  ③ 两个 selp 写同一输出时后者覆盖前者。
  **控制流建议单独立项**：它要同时动编码 / 寄存器分配（区间法→CFG liveness）/ 容器属性三层。

- **`.nv.info` 格式探查（M-c 前置）**（2026-12-09）：探针 `spike/nv-info/`。
  **`EIATTR_MAXREG_COUNT` 已定位**：attr `0x1b`，`.nv.info.k` 偏移 50 处的 4 字节小端。
  办法是「用 ptxas 当 oracle」—— `nvcc -maxrregcount=16` 只让这一个字节变化（`ff` → `18`=24，
  与 ptxas 的 "adjusting 16 to lower bound of 24" 对得上）。
- **作废一条旧结论**：容器里 MAXREG 本来就是 `0xff`（255，已是上限），所以之前 min_multi 用 R14
  报的 `CUresult=715` **不是 REG 计数导致的** —— 上一轮那个归因是没验证的推测。715 的真因仍未知。
- `.nv.info` 的整体条目格式**仍未解开**：4 字节头的两种切分假设都只能对上前两条。
  已确认的事实：全局 `.nv.info` 恒 36 字节（3×12），`.nv.info.k` 每多一个参数 +16 字节（KPARAM）。

### Notes

- **反向验证**（AGENTS 纪律 ②）：R1 拿掉「跳过紧邻 `.func`」→ 单元与 CLI 双红；
  R2 把架构比较改成恒假 → 同样双红；恢复后全绿。
- 实现过程中 **R1 有真 bug**：第一版把 `.extern .func` 里的 `.func` 在下一轮当成定义，
  于是「只有声明没有定义」的负例被自己的声明洗白 —— 由负例抓出，已修并写进注释。

### Fixed

### Removed
