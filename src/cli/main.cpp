// ctxas CLI：只做参数解析与诊断输出，规则逻辑全在 ctxas_core（便于单测）。
//
// 用法：
//   ctxas --version
//   ctxas check <file.ptx> [--arch=sm_XY]
//   ctxas emit-text <spec.sass> -o <out.bin>     （SASS 文本 → .text 字节）
//   ctxas lower <file.ptx> [-o <out.sass>]      （PTX → SASS 文本；M2 闭环的前端）
//
// 退出码约定（与 hacc 的诊断脚本口径一致）：
//   0 = 通过；1 = 有诊断（PTX 有问题）；2 = 用法/IO 错误。
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "check/arch.hpp"
#include "check/extern_func.hpp"
#include "codegen/lower.hpp"
#include "ptx/source.hpp"
#include "ptx/token.hpp"
#include "sass/encode.hpp"
#include "sass/instruction.hpp"
#include "sass/parse.hpp"
#include "support/version.hpp"

namespace {

constexpr const char* kUsage =
    "ctxas —— PTX 工具链（校验 / 将来的 cubin 打包）\n"
    "\n"
    "用法：\n"
    "  ctxas --version\n"
    "  ctxas check <file.ptx> [--arch=sm_XY]\n"
    "  ctxas emit-text <spec.sass> -o <out.bin>\n"
    "  ctxas lower <file.ptx> [-o <out.sass>]\n"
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
    std::vector<ctxas::Diagnostic> diagnostics = ctxas::check_extern_funcs(tokens);
    for (const ctxas::Diagnostic& d : ctxas::check_arch(tokens, opts.arch)) {
        diagnostics.push_back(d);
    }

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
};

bool parse_lower_args(int argc, char** argv, LowerOptions& out, std::string* error) {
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

    std::string text;
    for (const ctxas::sass::Insn& insn : lowered.insns) {
        text += ctxas::sass::to_string(insn);
        text += '\n';
    }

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
    if (command == "check") {
        return cmd_check(argc, argv);
    }
    if (command == "emit-text") {
        return cmd_emit_text(argc, argv);
    }
    if (command == "lower") {
        return cmd_lower(argc, argv);
    }
    return usage_error("未知子命令 " + command);
}
