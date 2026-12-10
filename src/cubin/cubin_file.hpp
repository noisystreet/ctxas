// cubin 的最小可写视图：定位 ELF 段、改写 `.nv.info` 里的参数布局。
//
// **只做「定位-改写」，不做「从零生成」** —— 理由见 `spike/nv-info/README.md`：
// `.nv.info` 的整体条目切分规则还没完全解开（4 字节头的两种假设只能对上前两条），
// 但 `EIATTR_PARAM_CBANK`（attr `0x0a`）的位置是稳定的：
//   * 语义来自本地文档 `deepbooks/.../03_fatbinary.rst`（"EIATTR_PARAM_CBANK 0x4 0x1c0160"）；
//   * 字节位置靠 empty / p3 两组 cubin 的 `size` 字段（8 → 16）diff 出来，
//     且该条目在 `.nv.info.k` 里恒在偏移 16（前两条各 8 字节）。
//
// 这条路径比「重建整段」结实得多：只改 4 个字节，其余字节（包括还没认出来的
// `0x66` / `0x37` / `0x5f` / `0x19`）原样保留。
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace ctxas::cubin {

// ELF64 里的一个段。`name` 指向文件字节内部，不拥有内存 —— 调用方须保证
// 传入 `sections()` 的那个 buffer 比 `Section` 活得久。
struct Section {
    std::string_view name;
    std::uint32_t type = 0;
    std::uint64_t flags = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::uint32_t link = 0;  // 原值：段索引（不是名字）
    std::uint32_t info = 0;
    std::uint64_t align = 0;
    std::uint64_t entsize = 0;  // sh_entsize：`.symtab` 是 24、`.rel.*` 是 16，丢了 driver 会崩
};

// 解析 ELF64 section header table。非 ELF64 / 头部自相矛盾时返回空 vector。
// 不校验段类型与内容 —— 本模块只负责「找到段在哪」。
std::vector<Section> sections(std::span<const std::uint8_t> file);

// 在给定文件里按名字找段；找不到返回 nullopt。
std::optional<Section> find_section(std::span<const std::uint8_t> file, std::string_view name);

// `EIATTR_PARAM_CBANK` 描述的参数布局（全部取自 `.nv.info.<kernel>` 那一条）。
struct ParamCbank {
    std::uint32_t bank = 0;        // 参数所在的 constant bank（sm_89 上是 4）
    std::uint32_t offset = 0;      // 参数在 bank 里的起始偏移（sm_89 上是 0x160）
    std::uint32_t size = 0;        // **参数总大小（字节）** —— 本模块唯一改写的东西
    std::size_t entry_offset = 0;  // 整条（4 字节头 + 8 字节数据）在 blob 里的偏移
};

// 在 `.nv.info.<kernel>` 的内容里定位 `EIATTR_PARAM_CBANK`。
//
// 用「字节模式 + 二次校验」而不是整段解析：要求头是 `{0x04, 0x0a, 0x08, 0x00}`
// 且数据里的 offset 字段等于 `c[0x0][0x160]`。两个条件都命中的才算，
// 避免在别的字节序列上误命中。
//
// 找不到 / 找到多条（歧义）都返回 nullopt —— 宁可让调用方失败，
// 也不猜一个可能改错的偏移。
std::optional<ParamCbank> find_param_cbank(std::span<const std::uint8_t> nv_info);

// 把参数总大小改成 `new_size`。
//
// `.nv.info` 里这个值存了**两份**（`EIATTR_PARAM_CBANK` 的高 16 位 + `0x19` 的内联 u16），
// 本函数同时改写两处；任一处定位失败就整体返回 false、不改任何字节。
// 只改一份会让驱动读到自相矛盾的参数布局 —— 这类不一致比直接失败更难查。
// 失败（找不到条目 / 越界 / `new_size` 超出 16 位）返回 false 且**不改任何字节**。
bool patch_param_size(std::span<std::uint8_t> nv_info, std::uint32_t new_size);

// 生成 `.nv.constant0.<kernel>` 的内容。
//
// 实测（sm_89 / CUDA 13.4）：它是 `0x160 + 参数总大小` 个**全零**字节 ——
// 参数由 driver 在 launch 时按 `.nv.info` 的声明填进去，cubin 里不需要预置。
//   empty kernel（1 个 u64 参数）-> 0x168 = 360 字节，非零字节数 0
//   p3（u64+u32+u32）            -> 0x170 = 368 字节，非零字节数 0
std::vector<std::uint8_t> build_constant0(std::uint32_t param_size);

}  // namespace ctxas::cubin
