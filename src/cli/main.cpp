// ctxas CLI：只做参数解析与诊断输出，规则逻辑全在 ctxas_core（便于单测）。
//
// 用法：
//   ctxas --version
//   ctxas check <file.ptx> [--arch=sm_XY]
//
// 退出码约定（与 hacc 的诊断脚本口径一致）：
//   0 = 通过；1 = 有诊断（PTX 有问题）；2 = 用法/IO 错误。
#include <cstdio>
#include <string>
#include <vector>

#include "check/arch.hpp"
#include "check/extern_func.hpp"
#include "ptx/source.hpp"
#include "ptx/token.hpp"
#include "support/version.hpp"

namespace {

constexpr const char* kUsage =
    "ctxas —— PTX 工具链（校验 / 将来的 cubin 打包）\n"
    "\n"
    "用法：\n"
    "  ctxas --version\n"
    "  ctxas check <file.ptx> [--arch=sm_XY]\n"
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
    if (command != "check") {
        return usage_error("未知子命令 " + command);
    }

    CheckOptions opts;
    std::string error;
    if (!parse_check_args(argc, argv, opts, &error)) {
        return usage_error(error);
    }
    return run_check(opts);
}
