#pragma once

#include <string>
#include <vector>

namespace ctxas {

// 源文件的一行（行号 1-based）。保留行结构是为了**诊断能指到行**；
// 语法分析不按行做（PTX 的函数名与 call 目标都可能跨行，见 ptx/token.hpp）。
struct SourceLine {
    int number = 0;
    std::string text;
};

// 把整段文本切成行（单测与真读文件走同一条路径，避免「测的不是跑的那份」）。
std::vector<SourceLine> split_lines(const std::string& text);

// 读文件为行；失败时填 error 并返回 false。
bool read_lines(const std::string& path, std::vector<SourceLine>& out, std::string* error);

}  // namespace ctxas
