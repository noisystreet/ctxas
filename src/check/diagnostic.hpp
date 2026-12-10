#pragma once

#include <string>

namespace ctxas {

// 一条诊断：行号（1-based；0 表示与具体行无关）+ 中文成因。
// 格式约定见 AGENTS.md：CLI 输出为 `ctxas: <file>:<line>: <message>`。
struct Diagnostic {
    int line = 0;
    std::string message;
};

}  // namespace ctxas
