// 全局变量区（`c[0x4]`）的段生成 —— TODO ⑥ 的实现。
//
// 规格来自 `spike/cubin-global/`（ptxas 13.4 实测 + 真机判据）：
//   * `.nv.constant4`      —— 每个全局变量 **8 字节地址槽**（初值全 0），按声明顺序；
//   * `.rel.nv.constant4`  —— 一条 16 字节的 REL：`r_offset`=槽偏移、`r_info`= `sym<<32 | 2`；
//     地址是**驱动在 load 时按重定位填**的（删掉它真机 rc=700），我们自己不填；
//   * `.nv.global.init`    —— 初值字节（我们**只产这一段**：不带初值的也写 0 进去。
//     ptxas 会另开一个 NOBITS 的 `.nv.global`，但我们的 writer 只支持「有字节的段」，
//     而且 `spike/cubin-global/` §8 没验过两者混放 —— 真机判据由 e2e 兜）。
//
// 符号：每个变量一条 `OBJECT GLOBAL`（`st_shndx`= `.nv.global.init`、`st_value`=段内偏移、
// `st_size`=变量大小）。这条在 `writer.cpp: rebuild_symbols()` 里加（它才知道段索引）。
#pragma once

#include <cstdint>
#include <vector>

#include "ctxas/cubin/writer.hpp"  // OutSection / GlobalVar（GlobalVar 定义在 writer.hpp）

namespace ctxas::cubin {

// 一个变量的两个位置：`c[0x4]` 地址槽的字节偏移 + `.nv.global.init` 里的段内偏移。
// **符号的 `st_value` 就是 `data_offset`**（`rebuild_symbols` 用同一个函数，别写两份）。
struct GlobalSlot {
    std::uint32_t cbank_offset = 0;
    std::uint32_t data_offset = 0;
    // 有初值 → 偏移在 `.nv.global.init` 里；没有 → 在 `.nv.global`（NOBITS）里。
    bool initialized = false;
};

// 排布规则（我们自定，ptxas 的实现细节不追）：
//   * `cbank_offset` = `slot * 8`，**按声明顺序**（`spike/cubin-global/` §1）；
//   * `data_offset`  = **各段内**按声明顺序累加、每个变量先按自身 `align` 对齐
//     （有初值的进 `.nv.global.init`、没初值的进 `.nv.global`，两个游标各走各的）。
std::vector<GlobalSlot> layout_globals(const std::vector<GlobalVar>& vars);

// 生成三个段：`.nv.constant4` / `.rel.nv.constant4` / `.nv.global.init`。
// `.rel.nv.constant4` 的**符号下标此时填不了**（symtab 还没生成）—— 先写 0，
// 由 `writer.cpp: rebuild_symbols()` 回填（它知道每个符号的下标）。
std::vector<OutSection> build_global_sections(const std::vector<GlobalVar>& vars);

// `.const` 变量（`ld.const.f32 %f, [c_scale]`）→ **一个**段 `.nv.constant3`（PROGBITS，
// flags 0x2）+ 每个变量一条 `OBJECT GLOBAL` 符号。**没有重定位**（常量按编译期偏移直接读）；
// 排布与全局变量同一套（`layout_globals`：按声明顺序累加、按 align 对齐）。
std::vector<OutSection> build_const_sections(const std::vector<GlobalVar>& vars);

}  // namespace ctxas::cubin
