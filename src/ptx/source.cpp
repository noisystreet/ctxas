#include "ctxas/ptx/source.hpp"

#include <fstream>
#include <sstream>

namespace ctxas {

std::vector<SourceLine> split_lines(const std::string& text) {
    std::vector<SourceLine> lines;
    std::string current;
    int number = 1;
    for (char c : text) {
        if (c == '\n') {
            lines.push_back({number, current});
            current.clear();
            ++number;
            continue;
        }
        if (c == '\r') {  // CRLF：丢掉 \r，免得诊断里带控制字符
            continue;
        }
        current.push_back(c);
    }
    // 最后一行没有换行符时也要保留（否则 errno 级错误会丢行）。
    if (!current.empty()) {
        lines.push_back({number, current});
    }
    return lines;
}

bool read_lines(const std::string& path, std::vector<SourceLine>& out, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error != nullptr) {
            *error = "无法读取 PTX 文件：" + path;
        }
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    out = split_lines(buffer.str());
    return true;
}

}  // namespace ctxas
