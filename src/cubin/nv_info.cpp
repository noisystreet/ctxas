#include "ctxas/cubin/nv_info.hpp"

#include "ctxas/ptx/param_layout.hpp"

namespace ctxas::cubin {
namespace {

// 参数在 constant bank 0 里的起点（实测三个样本一致）。
constexpr std::uint32_t kParamOffset = 0x160;
// 下面几个是实测常量：跨 16 个内容变体 + 4 个 arch 都不变（见 spike/nv-info/README.md）。
constexpr std::uint32_t kAttrConst3 = 3;             // attr 0x66
constexpr std::uint32_t kAttrConst86 = 0x86;         // attr 0x37
constexpr std::uint32_t kBank = 4;                   // attr 0x0a 的 bank
constexpr std::uint16_t kMaxReg = 0xFF;              // attr 0x1b
constexpr std::uint32_t kFrameSize = 16;             // attr 0x1c（driver 不校验，见 hpp）
constexpr std::uint16_t kParamReservedTag = 0xF000;  // KPARAM 条目 [8..10]，三处都是它

constexpr std::uint8_t kFmtInline = 0x03;  // {03, attr, value:u16}
constexpr std::uint8_t kFmtBlob = 0x04;    // {04, attr, size:u16} + data

void put_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v));
    out.push_back(static_cast<std::uint8_t>(v >> 8));
}

void put_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

// 带 size 的条目：`{04, attr, size}` + data。
void put_blob(std::vector<std::uint8_t>& out, std::uint8_t attr,
              const std::vector<std::uint8_t>& data) {
    out.push_back(kFmtBlob);
    out.push_back(attr);
    put_u16(out, static_cast<std::uint16_t>(data.size()));
    out.insert(out.end(), data.begin(), data.end());
}

// 内联条目：`{03, attr, value}`，没有数据。
void put_inline(std::vector<std::uint8_t>& out, std::uint8_t attr, std::uint16_t value) {
    out.push_back(kFmtInline);
    out.push_back(attr);
    put_u16(out, value);
}

std::vector<std::uint8_t> u32_blob(std::uint32_t v) {
    std::vector<std::uint8_t> b;
    b.reserve(4);
    put_u32(b, v);
    return b;
}

// 每个参数的 offset —— **别在这里再写一份算法**：唯一实现在
// `ctxas/ptx/param_layout.cpp`（`lower` 的 `ld.param` 与这里的 `.nv.info` 共用）。
// 这里只把 `KernelParam{size}` 转成 `ParamSlot`：`align = 0` → 默认按 size 对齐
// （与老行为一致；`--params=8,4,4` 这种 CLI 给的尺寸本来就没有 `.align`）。
std::vector<ptx::ParamSlot> to_slots(const std::vector<KernelParam>& params) {
    std::vector<ptx::ParamSlot> slots;
    slots.reserve(params.size());
    for (const KernelParam& p : params) {
        slots.push_back(ptx::ParamSlot{p.size, 0});
    }
    return slots;
}

// `EIATTR_KPARAM_INFO` 的 12 字节（用 p3 的三条对照出来的实际布局）：
//   [0..4]=0  [4..6]=index  [6..8]=offset  [8..10]=0xf000  [10]=size tag  [11]=0
//
// 注意 `0xf000` 是**两个字节的常量**（`00 f0`），不是把 0xf0 单独放在某一处 ——
// 第一版拆错了位置，逐字节比对立刻发现（got 0x21 want 0x00）。
std::vector<std::uint8_t> kparam_blob(std::uint16_t index, std::uint16_t offset,
                                      std::uint32_t size) {
    std::vector<std::uint8_t> b;
    b.reserve(12);
    put_u32(b, 0);
    put_u16(b, index);
    put_u16(b, offset);
    put_u16(b, kParamReservedTag);
    b.push_back(static_cast<std::uint8_t>(((size / 4) << 4) | 1));
    b.push_back(0);
    return b;
}

}  // namespace

std::uint32_t param_total_size(const std::vector<KernelParam>& params) {
    return ptx::param_total_size(to_slots(params));
}

std::vector<std::uint8_t> build_nv_info(const std::vector<KernelParam>& params) {
    const std::vector<ptx::ParamSlot> slots = to_slots(params);
    const auto offs = ptx::param_offsets(slots);
    const std::uint32_t total = ptx::param_total_size(slots);

    std::vector<std::uint8_t> out;
    out.reserve(64 + params.size() * 16);

    put_blob(out, 0x66, u32_blob(kAttrConst3));
    put_blob(out, 0x37, u32_blob(kAttrConst86));

    // `0x0a`：bank(4) + `size<<16 | offset`。
    {
        std::vector<std::uint8_t> b;
        put_u32(b, kBank);
        put_u32(b, (total << 16) | kParamOffset);
        put_blob(out, 0x0A, b);
    }
    // `0x19`：参数总大小的第二份副本（必须与上面一致）。
    put_inline(out, 0x19, static_cast<std::uint16_t>(total));

    // KPARAM：按 ptxas 惯例**倒序**（index 大的在前）。
    for (std::size_t i = params.size(); i-- > 0;) {
        put_blob(out, 0x17,
                 kparam_blob(static_cast<std::uint16_t>(i), static_cast<std::uint16_t>(offs[i]),
                             params[i].size == 0 ? 4 : params[i].size));
    }

    put_inline(out, 0x1B, kMaxReg);
    put_inline(out, 0x5F, 0);
    put_blob(out, 0x1C, u32_blob(kFrameSize));
    return out;
}

// 模块级 `.nv.info` 的一条：`04 <attr> <size=8> <sym:u32> <value:u32>`。
namespace {
void put_fn_attr(std::vector<std::uint8_t>& out, std::uint8_t attr, std::uint32_t sym,
                 std::uint32_t value) {
    put_blob(out, attr, [](std::uint32_t s, std::uint32_t val) {
        std::vector<std::uint8_t> b;
        put_u32(b, s);
        put_u32(b, val);
        return b;
    }(sym, value));
}
}  // namespace

std::vector<std::uint8_t> build_module_nv_info(std::uint32_t kernel_sym,
                                               const std::vector<std::uint32_t>& callee_syms,
                                               std::uint32_t regcount) {
    std::vector<std::uint8_t> out;
    out.reserve(12 * (3 + callee_syms.size()));
    if (regcount != 0) {
        put_fn_attr(out, 0x2F, kernel_sym, regcount);  // EIATTR_REGCOUNT
    }
    for (const std::uint32_t c : callee_syms) {
        put_fn_attr(out, 0x11, c, 0);  // EIATTR_FRAME_SIZE（callee，各一条）
    }
    put_fn_attr(out, 0x11, kernel_sym, 0);
    put_fn_attr(out, 0x12, kernel_sym, 0);  // EIATTR_MIN_STACK_SIZE
    return out;
}

}  // namespace ctxas::cubin
