// ctxas CLI：只做参数解析与诊断输出，规则逻辑全在 ctxas_core（便于单测）。
//
// 用法：
//   ctxas --version
//   ctxas check <file.ptx> [--arch=sm_XY]
//   ctxas emit-text <spec.sass> -o <out.bin>     （SASS 文本 → .text 字节）
//   ctxas lower <file.ptx> [-o <out.sass>] [--labels]      （PTX → SASS 文本；M2 闭环的前端）
//   ctxas patch-cubin <in.cubin> [...]          （改写容器里 .nv.info 的参数布局）
//
// 退出码约定（与 hacc 的诊断脚本口径一致）：
//   0 = 通过；1 = 有诊断（PTX 有问题）；2 = 用法/IO 错误。
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ctxas/check/addr_space.hpp"
#include "ctxas/check/arch.hpp"
#include "ctxas/check/arch_gate.hpp"
#include "ctxas/check/extern_func.hpp"
#include "ctxas/check/mnemonic.hpp"
#include "ctxas/check/operand.hpp"
#include "ctxas/codegen/lower.hpp"
#include "ctxas/cubin/cubin_file.hpp"
#include "ctxas/cubin/globals.hpp"
#include "ctxas/cubin/writer.hpp"
#include "ctxas/ptx/source.hpp"
#include "ctxas/ptx/token.hpp"
#include "ctxas/sass/encode.hpp"
#include "ctxas/sass/instruction.hpp"
#include "ctxas/sass/parse.hpp"
#include "ctxas/support/version.hpp"

namespace {

constexpr const char* kUsage =
    "ctxas —— PTX 工具链（校验 / 将来的 cubin 打包）\n"
    "\n"
    "用法：\n"
    "  ctxas --version\n"
    "  ctxas check <file.ptx> [--arch=sm_XY]\n"
    "  ctxas emit-text <spec.sass> -o <out.bin>\n"
    "  ctxas lower <file.ptx> [-o <out.sass>] [--labels]\n"
    "  ctxas patch-cubin <in.cubin> [-o <out.cubin>] [--param-size=N] [--kernel=NAME]\n"
    "  ctxas rebuild-cubin <in.cubin> -o <out.cubin> [--text FILE] [--keep-debug]\n"
    "      [--self-symtab] [--sm=N] [--params=8,4] [--regcount=N]\n"
    "      [--globals=name:size:align[:init],...] [--funcs=name:offset[:size],...]\n"
    "      [--consts=name:size:align[:init],...]\n"
    "\n"
    "退出码：0 通过 / 1 有诊断 / 2 用法或 IO 错误\n";

int usage_error(const std::string& message) {
    std::fprintf(stderr, "ctxas: %s\n\n", message.c_str());
    std::fputs(kUsage, stderr);
    return 2;
}

// `check` 子命令的选项。
struct CheckOptions {
    std::string path;
    std::string arch;
};

// 解析 `check` 之后的参数；出错时返回 false 并填 error。
bool parse_check_args(int argc, char** argv, CheckOptions& out, std::string* error) {
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        constexpr const char* kArchPrefix = "--arch=";
        if (arg.rfind(kArchPrefix, 0) == 0) {
            out.arch = arg.substr(std::string(kArchPrefix).size());
            continue;
        }
        if (!arg.empty() && arg[0] == '-') {
            *error = "未知选项 " + arg;
            return false;
        }
        if (!out.path.empty()) {
            *error = "只接受一个输入文件（多余的：" + arg + "）";
            return false;
        }
        out.path = arg;
    }
    if (out.path.empty()) {
        *error = "缺少输入文件";
        return false;
    }
    return true;
}

int run_check(const CheckOptions& opts) {
    std::vector<ctxas::SourceLine> lines;
    std::string read_error;
    if (!ctxas::read_lines(opts.path, lines, &read_error)) {
        std::fprintf(stderr, "ctxas: %s\n", read_error.c_str());
        return 2;
    }

    const std::vector<ctxas::Token> tokens = ctxas::tokenize(lines);
    std::vector<ctxas::Diagnostic> diagnostics;
    const auto append = [&diagnostics](std::vector<ctxas::Diagnostic> found) {
        diagnostics.insert(diagnostics.end(), found.begin(), found.end());
    };
    // 规则顺序：R1 → R2 → R3 → R5 → R4 → R6（R4/R6 最后，前面几条的定位更靠前也更基础）。
    append(ctxas::check_extern_funcs(tokens));
    append(ctxas::check_arch(tokens, opts.arch));
    append(ctxas::check_mnemonics(tokens));
    append(ctxas::check_arch_gates(tokens));
    append(ctxas::check_operands(tokens));
    append(ctxas::check_address_spaces(tokens));

    for (const ctxas::Diagnostic& d : diagnostics) {
        std::fprintf(stderr, "ctxas: %s:%d: %s\n", opts.path.c_str(), d.line, d.message.c_str());
    }
    if (!diagnostics.empty()) {
        std::fprintf(stderr, "ctxas: %zu 个问题\n", diagnostics.size());
        return 1;
    }
    std::printf("ctxas: %s OK（%zu 个 token）\n", opts.path.c_str(), tokens.size());
    return 0;
}

// ---------------------------------------------------------------- emit-text

// 把一段 SASS 文本（每行一条，`#` 起注释）编成 `.text` 字节。
//
// 这是 M-a 的 e2e 入口：还没有 PTX 前端时，用它把「人写的 SASS」变成可加载的代码段，
// 再配合真实 cubin 容器，就能验证「我们编出来的字节驱动认不认、跑得对不对」。
struct EmitOptions {
    std::string spec_path;
    std::string out_path;
    bool verbose = false;  // 每条都打一行，核对 spec 时用
};

bool parse_emit_args(int argc, char** argv, EmitOptions& out, std::string* error) {
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-o") {
            if (i + 1 >= argc) {
                *error = "-o 需要跟一个输出路径";
                return false;
            }
            out.out_path = argv[++i];
            continue;
        }
        if (arg == "-v") {
            out.verbose = true;
            continue;
        }
        if (!arg.empty() && arg[0] == '-') {
            *error = "未知选项 " + arg;
            return false;
        }
        if (!out.spec_path.empty()) {
            *error = "只接受一个输入文件（多余的：" + arg + "）";
            return false;
        }
        out.spec_path = arg;
    }
    if (out.spec_path.empty()) {
        *error = "缺少输入文件";
        return false;
    }
    if (out.out_path.empty()) {
        *error = "缺少 -o 输出路径";
        return false;
    }
    return true;
}

bool read_file(const std::string& path, std::string& out, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        *error = "无法打开 " + path;
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

int run_emit_text(const EmitOptions& opts) {
    std::string text;
    std::string error;
    if (!read_file(opts.spec_path, text, &error)) {
        std::fprintf(stderr, "ctxas: %s\n", error.c_str());
        return 2;
    }

    std::vector<ctxas::sass::Insn> insns;
    if (!ctxas::sass::parse_text(text, insns, error)) {
        std::fprintf(stderr, "ctxas: %s: %s\n", opts.spec_path.c_str(), error.c_str());
        return 1;
    }

    // 等待模型：按相邻的「谓词写→读」抬 stall（必须在 encode 之前 —— encode 是逐条的）。
    ctxas::sass::apply_wait_model(insns);
    ctxas::sass::apply_scoreboards(insns);

    std::vector<std::uint8_t> bytes;
    bytes.reserve(insns.size() * ctxas::sass::kInsnSize);
    for (std::size_t i = 0; i < insns.size(); ++i) {
        const ctxas::sass::EncodeResult encoded = ctxas::sass::encode(insns[i]);
        if (!encoded.ok()) {
            // 报第几条 + 那条的渲染形式，用户才定位得到。
            std::fprintf(stderr, "ctxas: %s: 第 %zu 条编码失败（%s）：%s\n", opts.spec_path.c_str(),
                         i + 1, ctxas::sass::to_string(encoded.error),
                         ctxas::sass::to_string(insns[i]).c_str());
            return 1;
        }
        bytes.insert(bytes.end(), encoded.bytes.begin(), encoded.bytes.end());
        if (opts.verbose) {
            std::fprintf(stderr, "  [%02zu] %-40s w0=0x%02x%02x%02x%02x w1=0x%02x%02x%02x%02x\n", i,
                         ctxas::sass::to_string(insns[i]).c_str(), encoded.bytes[3],
                         encoded.bytes[2], encoded.bytes[1], encoded.bytes[0], encoded.bytes[7],
                         encoded.bytes[6], encoded.bytes[5], encoded.bytes[4]);
        }
    }

    std::ofstream out(opts.out_path, std::ios::binary);
    if (!out) {
        std::fprintf(stderr, "ctxas: 无法写入 %s\n", opts.out_path.c_str());
        return 2;
    }
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    std::printf("ctxas: %zu 条指令 → %s（%zu 字节）\n", insns.size(), opts.out_path.c_str(),
                bytes.size());
    return 0;
}

// ---------------------------------------------------------------- lower

// PTX → SASS 文本。输出**文本**而不是字节，是因为：
//   1. 人能看、能 diff（调试编码器时这是最省事的入口）；
//   2. 与 `emit-text` 走同一条路径 —— 前端产文本、后端产字节，两段各自可测。
struct LowerOptions {
    std::string ptx_path;
    std::string out_path;  // 空 = stdout
    // `--labels`：在输出里插 `# label <名字> @0x<偏移>` 注释行（emit-text 会跳过 `#`）。
    // 需要多符号（`rebuild-cubin --funcs=`）时，从这儿拿 callee 的偏移。
    bool labels = false;
};

bool parse_lower_args(int argc, char** argv, LowerOptions& out, std::string* error) {
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--labels") {
            out.labels = true;
            continue;
        }
        if (arg == "-o") {
            if (i + 1 >= argc) {
                *error = "-o 需要跟一个输出路径";
                return false;
            }
            out.out_path = argv[++i];
            continue;
        }
        if (arg == "--labels") {
            out.labels = true;
            continue;
        }
        if (!arg.empty() && arg[0] == '-') {
            *error = "未知选项 " + arg;
            return false;
        }
        if (!out.ptx_path.empty()) {
            *error = "只接受一个输入文件（多余的：" + arg + "）";
            return false;
        }
        out.ptx_path = arg;
    }
    if (out.ptx_path.empty()) {
        *error = "缺少输入文件";
        return false;
    }
    return true;
}

// 把 lower 的结果渲染成文本；`labels` = 在下标处插 `# label <名> @0x<偏移>` 注释行
// （同一下标多个按名字排；`emit-text` 会跳过 `#` 行）。
std::string lower_text(const ctxas::codegen::Lowered& lowered, bool labels) {
    std::map<std::size_t, std::vector<std::string>> by_idx;
    if (labels) {
        for (const auto& [name, idx] : lowered.labels) {
            by_idx[idx].push_back(name);
        }
        for (auto& [idx, names] : by_idx) {
            std::sort(names.begin(), names.end());
        }
    }
    std::string text;
    for (std::size_t i = 0; i < lowered.insns.size(); ++i) {
        if (labels && by_idx.count(i) != 0) {
            for (const std::string& name : by_idx[i]) {
                char buf[64];
                std::snprintf(buf, sizeof buf, "# label %s @0x%zx", name.c_str(), i * 16);
                text += buf;
                text += '\n';
            }
        }
        text += ctxas::sass::to_string(lowered.insns[i]);
        text += '\n';
    }
    return text;
}

int run_lower(const LowerOptions& opts) {
    std::vector<ctxas::SourceLine> lines;
    std::string error;
    if (!ctxas::read_lines(opts.ptx_path, lines, &error)) {
        std::fprintf(stderr, "ctxas: %s\n", error.c_str());
        return 2;
    }
    const std::vector<ctxas::Token> tokens = ctxas::tokenize(lines);
    const ctxas::codegen::Lowered lowered = ctxas::codegen::lower_entry(tokens);
    if (!lowered.ok) {
        std::fprintf(stderr, "ctxas: %s: %s\n", opts.ptx_path.c_str(), lowered.error.c_str());
        return 1;
    }

    const std::string text = lower_text(lowered, opts.labels);
    if (opts.out_path.empty()) {
        std::fputs(text.c_str(), stdout);
        return 0;
    }
    std::ofstream out(opts.out_path, std::ios::binary);
    if (!out) {
        std::fprintf(stderr, "ctxas: 无法写入 %s\n", opts.out_path.c_str());
        return 2;
    }
    out << text;
    std::printf("ctxas: %zu 条指令 → %s\n", lowered.insns.size(), opts.out_path.c_str());
    return 0;
}

// 每个子命令一个入口：解析参数 + 执行。main 只负责分派。
int cmd_check(int argc, char** argv) {
    CheckOptions opts;
    std::string error;
    if (!parse_check_args(argc, argv, opts, &error)) {
        return usage_error(error);
    }
    return run_check(opts);
}

int cmd_emit_text(int argc, char** argv) {
    EmitOptions opts;
    std::string error;
    if (!parse_emit_args(argc, argv, opts, &error)) {
        return usage_error(error);
    }
    return run_emit_text(opts);
}

int cmd_lower(int argc, char** argv) {
    LowerOptions opts;
    std::string error;
    if (!parse_lower_args(argc, argv, opts, &error)) {
        return usage_error(error);
    }
    return run_lower(opts);
}

// ---------------------------------------------------------------- patch-cubin

// 改写 cubin 容器里 `.nv.info.<kernel>` 的参数布局（只动 `EIATTR_PARAM_CBANK` 的 size）。
//
// 为什么是「改」而不是「造」：那个容器我们没法从零生成（`.nv.info` 的条目切分格式
// 还没完全解开，见 `spike/nv-info/README.md`），但**改其中一个字段**是稳的 ——
// `EIATTR_PARAM_CBANK`（attr `0x0a`）的 size 就是参数总大小，靠 empty(8) vs p3(16)
// 两组 cubin 的 diff 交叉验证过。容器里参数区就按这个值布置，改错会直接 715。
//
// 不给 `--param-size` 时只**打印**现状（探针模式），不写文件。
struct PatchCubinOptions {
    std::string in_path;
    std::string out_path;
    std::string kernel;  // 空 = 自动找唯一一个 `.nv.info.<name>`
    std::uint32_t param_size = 0;
    bool has_param_size = false;
};

// 从 `--name=value` 里取值；前缀不匹配返回 nullopt。
std::optional<std::string> option_value(const std::string& arg, std::string_view prefix) {
    if (arg.rfind(prefix, 0) != 0) {
        return std::nullopt;
    }
    return arg.substr(prefix.size());
}

// 必填项校验单独放：`-o` 只在真要写盘时才必需。
bool validate_patch_opts(const PatchCubinOptions& out, std::string* error) {
    if (out.in_path.empty()) {
        *error = "缺少输入 cubin";
        return false;
    }
    if (out.has_param_size && out.out_path.empty()) {
        *error = "给了 --param-size 就必须给 -o（不原地改）";
        return false;
    }
    return true;
}

bool parse_patch_cubin_args(int argc, char** argv, PatchCubinOptions& out, std::string* error) {
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-o") {
            if (i + 1 >= argc) {
                *error = "-o 需要跟一个输出路径";
                return false;
            }
            out.out_path = argv[++i];
            continue;
        }
        if (auto value = option_value(arg, "--param-size=")) {
            try {
                out.param_size = static_cast<std::uint32_t>(std::stoul(*value));
            } catch (const std::exception&) {
                *error = "--param-size 不是合法数字：" + *value;
                return false;
            }
            out.has_param_size = true;
            continue;
        }
        if (auto value = option_value(arg, "--kernel=")) {
            out.kernel = *value;
            continue;
        }
        if (!arg.empty() && arg[0] == '-') {
            *error = "未知选项 " + arg;
            return false;
        }
        if (!out.in_path.empty()) {
            *error = "只接受一个输入文件（多余的：" + arg + "）";
            return false;
        }
        out.in_path = arg;
    }
    return validate_patch_opts(out, error);
}

// 找 `.nv.info.<kernel>`：给了 --kernel 就精确找，否则要求全文件只有一个。
std::optional<ctxas::cubin::Section> locate_kernel_nv_info(
    const std::vector<ctxas::cubin::Section>& all, const std::string& kernel, std::string* error) {
    constexpr std::string_view kPrefix = ".nv.info.";
    std::optional<ctxas::cubin::Section> found;
    for (const auto& sec : all) {
        if (sec.name.rfind(kPrefix, 0) != 0 || sec.name == ".nv.info") {
            continue;
        }
        if (!kernel.empty() && sec.name.substr(kPrefix.size()) != kernel) {
            continue;
        }
        if (found) {
            *error = "有多个 kernel 元数据段，请用 --kernel= 指定（已见 " +
                     std::string(found->name) + " 与 " + std::string(sec.name) + "）";
            return std::nullopt;
        }
        found = sec;
    }
    if (!found) {
        *error = kernel.empty() ? "没找到任何 .nv.info.<kernel> 段" : "没找到 .nv.info." + kernel;
    }
    return found;
}

int run_patch_cubin(const PatchCubinOptions& opts) {
    std::string raw;
    std::string error;
    if (!read_file(opts.in_path, raw, &error)) {
        std::fprintf(stderr, "ctxas: %s\n", error.c_str());
        return 2;
    }
    // 用可变拷贝：patch 要就地改字节。
    std::vector<std::uint8_t> bytes(raw.begin(), raw.end());

    const auto sec = locate_kernel_nv_info(ctxas::cubin::sections(bytes), opts.kernel, &error);
    if (!sec) {
        std::fprintf(stderr, "ctxas: %s: %s\n", opts.in_path.c_str(), error.c_str());
        return 1;
    }
    auto nv =
        std::span<std::uint8_t>(bytes.data() + sec->offset, static_cast<std::size_t>(sec->size));
    const auto before = ctxas::cubin::find_param_cbank(nv);
    if (!before) {
        std::fprintf(stderr, "ctxas: %s: %s 里没定位到 EIATTR_PARAM_CBANK\n", opts.in_path.c_str(),
                     std::string(sec->name).c_str());
        return 1;
    }
    std::printf("ctxas: %s: bank=%u offset=0x%x size=%u 字节\n", std::string(sec->name).c_str(),
                before->bank, before->offset, before->size);

    if (!opts.has_param_size) {
        std::printf("ctxas: 探针模式（未给 --param-size），不写文件\n");
        return 0;
    }
    if (!ctxas::cubin::patch_param_size(nv, opts.param_size)) {
        std::fprintf(stderr, "ctxas: 改写失败（目标 %u 字节超出范围？）\n", opts.param_size);
        return 1;
    }
    std::ofstream out(opts.out_path, std::ios::binary);
    if (!out) {
        std::fprintf(stderr, "ctxas: 无法写入 %s\n", opts.out_path.c_str());
        return 2;
    }
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    std::printf("ctxas: size %u -> %u 字节，已写 %s\n", before->size, opts.param_size,
                opts.out_path.c_str());
    return 0;
}

int cmd_patch_cubin(int argc, char** argv) {
    PatchCubinOptions opts;
    std::string error;
    if (!parse_patch_cubin_args(argc, argv, opts, &error)) {
        return usage_error(error);
    }
    return run_patch_cubin(opts);
}

// ---------------------------------------------------------------- rebuild-cubin

// 用**自己的 writer** 重新组装一个 cubin：段内容抄自输入（可以来自 ptxas），
// 但 ELF 头、段偏移/对齐、名字表、段表全部由 `cubin::build()` 重算。
//
// 这是 M-c「自产容器」的第一步：先证明**布局会写**，再换成自己算 note/symtab。
// 默认丢掉减法实验确认可删的段（debug/callgraph/全局 nv.info），
// `--keep-debug` 保留，用来对照。
struct RebuildOptions {
    std::string in_path;
    std::string out_path;
    std::string text_path;  // 非空则替换 `.text.*` 的内容
    bool keep_debug = false;
    bool self_symtab = false;
    std::uint16_t sm_version = 0;
    // `--regcount=N`：`.text.*` 的 `sh_info` 高字节（`SHI_REGISTERS` / 声明的寄存器数）
    // 写成 N。0 = 不改（默认）。
    std::uint8_t regcount = 0;
    std::vector<ctxas::cubin::KernelParam> params;
    // `--globals=`：全局变量区（`c[0x4]`）。非空时会追加三个段并重建符号表。
    std::vector<ctxas::cubin::GlobalVar> globals;
    // `--consts=`：`.const` 变量（`.nv.constant3`，`ld.const` 读它）。语法同 `--globals`。
    std::vector<ctxas::cubin::GlobalVar> consts;
    // `--funcs=name:offset[:size],...`：`.text.<k>` 里额外的 FUNC 符号（device call 的 callee）。
    std::vector<ctxas::cubin::ExtraFunc> funcs;
};

// 一项 `name:size:align[:init]`（`init` 可省 = 0，支持 0x 前缀）。
bool parse_one_global(const std::string& item, ctxas::cubin::GlobalVar& v, std::string* error) {
    std::vector<std::string> f;
    std::size_t pos = 0;
    while (true) {
        const auto at = item.find(':', pos);
        f.push_back(item.substr(pos, at == std::string::npos ? std::string::npos : at - pos));
        if (at == std::string::npos) {
            break;
        }
        pos = at + 1;
    }
    if (f.size() < 3 || f.size() > 4 || f[0].empty()) {
        *error = "--globals 每项要 name:size:align[:init]，收到：" + item;
        return false;
    }
    try {
        v.name = f[0];
        v.size = static_cast<std::uint32_t>(std::stoul(f[1]));
        v.align = static_cast<std::uint32_t>(std::stoul(f[2]));
        // 给了第 4 段（哪怕是 `0`）= **有初值**（→ `.nv.global.init`）；不给 = 无初值
        // （→ `.nv.global`，NOBITS）。`g_cnt = 0` 与 `g_cnt;` 在 ptxas 里就是两份段。
        v.has_init = f.size() == 4;
        v.init = (v.has_init && !f[3].empty()) ? std::stoull(f[3], nullptr, 0) : 0;
    } catch (const std::exception&) {
        *error = "--globals 的 size / align / init 不是数字：" + item;
        return false;
    }
    return true;
}

// `--funcs=name:offset[:size],...`：`.text.<k>` 里再添 FUNC 符号（device call 的 callee）。
// 例：`--funcs=$k$add2:0x1b0:0x150`（size 省略 → 到段尾）。ptxas 的 callee 符号就是
// `GLOBAL|FUNC|other=0` + 段内偏移（实测 `$k$add2`：value 0x1b0、size 0x150）。
bool apply_rebuild_funcs(const std::string& arg, RebuildOptions& out, std::string* error) {
    const auto v = option_value(arg, "--funcs=");
    if (!v) {
        return false;
    }
    out.funcs.clear();
    std::size_t pos = 0;
    while (pos < v->size()) {
        const auto comma = v->find(',', pos);
        const std::string item =
            v->substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        const auto c1 = item.find(':');
        const auto c2 = c1 == std::string::npos ? std::string::npos : item.find(':', c1 + 1);
        if (c1 == std::string::npos) {
            *error = "--funcs 每项要 name:offset[:size]，收到：" + item;
            return false;
        }
        try {
            ctxas::cubin::ExtraFunc ef;
            ef.name = item.substr(0, c1);
            ef.offset = static_cast<std::uint32_t>(std::stoul(
                item.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - c1 - 1)));
            ef.size = c2 == std::string::npos
                          ? 0
                          : static_cast<std::uint32_t>(std::stoul(item.substr(c2 + 1)));
            out.funcs.push_back(ef);
        } catch (const std::exception&) {
            *error = "--funcs 的 offset / size 不是数字：" + item;
            return false;
        }
        if (comma == std::string::npos) {
            break;
        }
        pos = comma + 1;
    }
    return true;
}

// `--globals=` / `--consts=` 共用：`name:size:align[:init]` 逗号分隔的一串。
// 命中前缀返回 true（`out` 被填好）。
bool apply_rebuild_var_list(const std::string& arg, const char* prefix,
                            std::vector<ctxas::cubin::GlobalVar>& out, std::string* error) {
    const auto v = option_value(arg, prefix);
    if (!v) {
        return false;
    }
    out.clear();
    std::size_t pos = 0;
    while (pos <= v->size() && !v->empty()) {
        const auto comma = v->find(',', pos);
        const auto len = comma == std::string::npos ? std::string::npos : comma - pos;
        ctxas::cubin::GlobalVar gv;
        if (!parse_one_global(v->substr(pos, len), gv, error)) {
            return false;
        }
        out.push_back(std::move(gv));
        if (comma == std::string::npos) {
            break;
        }
        pos = comma + 1;
    }
    return true;
}

// `.text.*` 段的 `sh_info` 高字节改成 `regcount`（0 = 不动）。
void apply_regcount(std::vector<ctxas::cubin::OutSection>& outs, std::uint8_t regcount) {
    if (regcount == 0) {
        return;
    }
    for (auto& s : outs) {
        if (s.name.rfind(".text.", 0) == 0) {
            s.info = (s.info & 0x00FFFFFFu) | (static_cast<std::uint32_t>(regcount) << 24);
        }
    }
}

// 段过滤策略在 cubin::is_droppable_section（注释也搬过去了）。

// 无值开关：`--keep-debug` / `--self-symtab`。命中返回 true。
// 抽出来是为了把 `consume_rebuild_arg` 的分支数压回 ccn 阈值内。
bool apply_rebuild_flag(const std::string& arg, RebuildOptions& out) {
    if (arg == "--keep-debug") {
        out.keep_debug = true;
        return true;
    }
    if (arg == "--self-symtab") {
        out.self_symtab = true;
        return true;
    }
    return false;
}

// `--sm=N`。命中返回 true。
bool apply_rebuild_sm(const std::string& arg, RebuildOptions& out) {
    const auto v = option_value(arg, "--sm=");
    if (!v) {
        return false;
    }
    out.sm_version = static_cast<std::uint16_t>(std::stoul(*v));
    return true;
}

// `--regcount=N`：把 `.text.*` 的 `SHI_REGISTERS`（声明的寄存器数）改成 N。
// **为什么需要**：容器（nvcc 的空 kernel 等）声明的常常很少（实测 0x08），而 ctxas 编出来的
// `.text` 可能用到 R19 —— 超了就是 `CUDA_ERROR_ILLEGAL_INSTRUCTION`（真机 715，
// `hacc_call_forward` 20 个寄存器必炸；≤16 的 probe 侥幸能跑）。
// 段的 `sh_info`（实测 `.text.k` = `0x08000008`）：**高字节 = 寄存器数**，低 24 位照抄。
// ⚠️ N 要**向上取整到 8 的倍数**（硬件的分配粒度）：实测 20 → 仍 715、24 → 通。
bool apply_rebuild_regcount(const std::string& arg, RebuildOptions& out) {
    const auto v = option_value(arg, "--regcount=");
    if (!v) {
        return false;
    }
    out.regcount = static_cast<std::uint8_t>(std::stoul(*v));
    return true;
}

// `--params=8,4,4`：每个 kernel 参数的大小（4 或 8），顺序即声明顺序。
// 给了它就重建 `.nv.info.*` 与 `.nv.constant0.*`。
bool apply_rebuild_params(const std::string& arg, RebuildOptions& out) {
    const auto v = option_value(arg, "--params=");
    if (!v) {
        return false;
    }
    out.params.clear();
    std::size_t pos = 0;
    while (pos < v->size()) {
        const auto comma = v->find(',', pos);
        const auto len = comma == std::string::npos ? std::string::npos : comma - pos;
        out.params.push_back({static_cast<std::uint32_t>(std::stoul(v->substr(pos, len)))});
        if (comma == std::string::npos) {
            break;
        }
        pos = comma + 1;
    }
    return true;
}

// `--keep-debug` / `--self-symtab` / `--sm=` / `--params=` / `--globals=` 全在这里分派。
// （`consume_rebuild_arg` 的 CCN 到 11，把这一串挪出来单独一层。）
bool apply_rebuild_opt(const std::string& arg, RebuildOptions& out, std::string* error) {
    if (apply_rebuild_flag(arg, out) || apply_rebuild_sm(arg, out) ||
        apply_rebuild_params(arg, out) || apply_rebuild_regcount(arg, out)) {
        return true;
    }
    return apply_rebuild_var_list(arg, "--globals=", out.globals, error) ||
           apply_rebuild_var_list(arg, "--consts=", out.consts, error) ||
           apply_rebuild_funcs(arg, out, error);
}

bool is_option(const std::string& arg) {
    return !arg.empty() && arg[0] == '-';
}

// 吃一个参数。返回 false = 有错（错误信息写进 error）。
// 拆出来只为把 `parse_rebuild_args` 的分支数控制在 ccn 阈值内。
bool consume_rebuild_arg(const std::string& arg, int& i, int argc, char** argv, RebuildOptions& out,
                         std::string* error) {
    if (arg == "-o" || arg == "--text") {
        if (i + 1 >= argc) {
            *error = arg + " 需要跟一个路径";
            return false;
        }
        (arg == "-o" ? out.out_path : out.text_path) = argv[++i];
        return true;
    }
    if (apply_rebuild_opt(arg, out, error)) {
        return true;
    }
    if (is_option(arg)) {
        *error = "未知选项 " + arg;
        return false;
    }
    if (!out.in_path.empty()) {
        *error = "只接受一个输入文件（多余的：" + arg + "）";
        return false;
    }
    out.in_path = arg;
    return true;
}

bool parse_rebuild_args(int argc, char** argv, RebuildOptions& out, std::string* error) {
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (!consume_rebuild_arg(arg, i, argc, argv, out, error)) {
            return false;
        }
    }
    if (out.in_path.empty() || out.out_path.empty()) {
        *error = "需要输入 cubin 与 -o 输出路径";
        return false;
    }
    return true;
}

// 用 `--text` 的内容替换 `.text.*` 段。同尺寸是硬要求（这里不做重排版，
// 因为 `.text` 里可能有对自身偏移的引用）—— 尺寸不符就是调用方的错。
bool replace_text(const RebuildOptions& opts, std::vector<ctxas::cubin::OutSection>& outs,
                  std::string* error) {
    if (opts.text_path.empty()) {
        return true;
    }
    std::string t;
    if (!read_file(opts.text_path, t, error)) {
        return false;
    }
    const std::vector<std::uint8_t> text(t.begin(), t.end());
    for (auto& o : outs) {
        if (o.name.rfind(".text.", 0) != 0) {
            continue;
        }
        if (o.data.size() != text.size()) {
            // 尺寸不符算「有诊断」（返回 1）而非 IO 错（返回 2）。
            // 调用方看到 error 非空会当成 IO 错，所以这里**自己打**再清掉 ——
            // 早先只 clear 不打印，用户只看到一行「ctxas:」什么都没有。
            std::fprintf(stderr, "ctxas: 替换 .text 需同尺寸（段 %zu vs 文件 %zu）\n",
                         o.data.size(), text.size());
            error->clear();
            return false;
        }
        o.data = text;
    }
    return true;
}

// 把全局变量区的三个段加进 outs（位置照着 ptxas 的段序：`.rel.nv.constant4` /
// `.nv.constant4` 在 `.nv.constant0.<k>` 之前，`.nv.global.init` 在最后）。
void append_global_sections(std::vector<ctxas::cubin::OutSection>& outs,
                            const std::vector<ctxas::cubin::GlobalVar>& globals) {
    if (globals.empty()) {
        return;
    }
    auto extra = ctxas::cubin::build_global_sections(globals);
    std::size_t at = outs.size();
    for (std::size_t i = 0; i < outs.size(); ++i) {
        if (outs[i].name.rfind(".nv.constant0.", 0) == 0) {
            at = i;
            break;
        }
    }
    for (auto& sec : extra) {
        if (sec.name == ".nv.global.init") {
            outs.push_back(std::move(sec));
        } else {
            outs.insert(outs.begin() + static_cast<std::ptrdiff_t>(at), std::move(sec));
            ++at;
        }
    }
}

// 变量区（全局 / 常量）的段：必须在 build() 之前进 outs（sh_link 的解析发生在传入的列表上）。
void append_var_sections(std::vector<ctxas::cubin::OutSection>& outs, const RebuildOptions& opts) {
    append_global_sections(outs, opts.globals);
    for (auto& sec : ctxas::cubin::build_const_sections(opts.consts)) {
        outs.push_back(std::move(sec));
    }
}

int run_rebuild_cubin(const RebuildOptions& opts) {
    std::string raw_str;
    std::string error;
    if (!read_file(opts.in_path, raw_str, &error)) {
        std::fprintf(stderr, "ctxas: %s\n", error.c_str());
        return 2;
    }
    const std::vector<std::uint8_t> raw(raw_str.begin(), raw_str.end());
    auto sections = ctxas::cubin::sections(raw);
    if (sections.empty()) {
        std::fprintf(stderr, "ctxas: %s：不是可解析的 ELF64 cubin\n", opts.in_path.c_str());
        return 1;
    }

    // ⚠️ 有全局变量时**不能丢**那几个「可丢段」（`.nv.info` / `.debug_frame` /
    // `.nv.callgraph` / `.rel.debug_frame`）—— 实测：丢了 `cuModuleLoadData` 报 **200**
    // （无全局变量时同样丢法是 0）。根因未查清（见 spike/cubin-global/README.md §8），
    // 所以这里先按「不丢」走：多几百字节，能 load 是硬道理。
    const bool keep = opts.keep_debug || !opts.globals.empty() || !opts.consts.empty();
    auto outs = ctxas::cubin::to_out_sections(raw, sections, keep);
    apply_regcount(outs, opts.regcount);
    if (!replace_text(opts, outs, &error)) {
        // error 为空 = 已经自己打印过（尺寸不符那类「有诊断」），别再打一行空的。
        if (!error.empty()) {
            std::fprintf(stderr, "ctxas: %s\n", error.c_str());
        }
        return error.empty() ? 1 : 2;
    }

    ctxas::cubin::Header header;
    header.rebuild_symtab = opts.self_symtab;
    header.sm_version = opts.sm_version;
    header.params = opts.params;
    header.globals = opts.globals;
    header.consts = opts.consts;
    header.funcs = opts.funcs;
    header.regcount = opts.regcount;
    append_var_sections(outs, opts);
    const auto built = ctxas::cubin::build(std::move(outs), header);
    if (!built) {
        std::fprintf(stderr, "ctxas: 组装失败（段名重复或 link 指不到）\n");
        return 1;
    }
    std::ofstream out(opts.out_path, std::ios::binary);
    if (!out) {
        std::fprintf(stderr, "ctxas: 无法写入 %s\n", opts.out_path.c_str());
        return 2;
    }
    out.write(reinterpret_cast<const char*>(built->data()),
              static_cast<std::streamsize>(built->size()));
    std::printf("ctxas: %zu 段 -> %zu 字节，已写 %s\n", sections.size(), built->size(),
                opts.out_path.c_str());
    return 0;
}

int cmd_rebuild_cubin(int argc, char** argv) {
    RebuildOptions opts;
    std::string error;
    if (!parse_rebuild_args(argc, argv, opts, &error)) {
        return usage_error(error);
    }
    return run_rebuild_cubin(opts);
}

// 子命令分派。单独成函数是为了让 `main` 保持「只处理 --version/--help」。
int dispatch(const std::string& command, int argc, char** argv) {
    struct Entry {
        const char* name;
        int (*run)(int, char**);
    };
    static constexpr Entry kEntries[] = {
        {"check", cmd_check},
        {"emit-text", cmd_emit_text},
        {"lower", cmd_lower},
        {"patch-cubin", cmd_patch_cubin},
        {"rebuild-cubin", cmd_rebuild_cubin},
    };
    for (const auto& e : kEntries) {
        if (command == e.name) {
            return e.run(argc, argv);
        }
    }
    return usage_error("未知子命令 " + command);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        return usage_error("缺少子命令");
    }
    const std::string command = argv[1];
    if (command == "--version" || command == "-V") {
        std::printf("ctxas %s\n", ctxas::version_string().c_str());
        return 0;
    }
    if (command == "--help" || command == "-h") {
        std::fputs(kUsage, stdout);
        return 0;
    }
    return dispatch(command, argc, argv);
}
