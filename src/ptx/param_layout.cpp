#include "ctxas/ptx/param_layout.hpp"

namespace ctxas::ptx {
namespace {

std::uint32_t round_up(std::uint32_t v, std::uint32_t align) {
    if (align <= 1) {
        return v;
    }
    const std::uint32_t rem = v % align;
    return rem == 0 ? v : v + (align - rem);
}

// `size == 0` 按 4 算 —— 与 cubin 侧的老口径一致（参数大小未知时按 4 字节槽位）。
std::uint32_t size_of(const ParamSlot& p) {
    return p.size == 0 ? 4 : p.size;
}

// 默认对齐 = 自身大小（标量）。
std::uint32_t align_of(const ParamSlot& p) {
    return p.align == 0 ? size_of(p) : p.align;
}

}  // namespace

std::vector<std::uint32_t> param_offsets(const std::vector<ParamSlot>& params) {
    std::vector<std::uint32_t> offs(params.size(), 0);
    std::uint32_t cur = 0;
    for (std::size_t i = 0; i < params.size(); ++i) {
        cur = round_up(cur, align_of(params[i]));
        offs[i] = cur;
        cur += size_of(params[i]);
    }
    return offs;
}

std::uint32_t param_total_size(const std::vector<ParamSlot>& params) {
    const std::vector<std::uint32_t> offs = param_offsets(params);
    std::uint32_t total = 0;
    for (std::size_t i = 0; i < params.size(); ++i) {
        total = offs[i] + size_of(params[i]);
    }
    return total;
}

}  // namespace ctxas::ptx
