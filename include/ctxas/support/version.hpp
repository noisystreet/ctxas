#pragma once

#include <string>

namespace ctxas {

// 版本串（形如 "0.1.0"）。由 CMake 注入 CTXAS_VERSION_STRING。
std::string version_string();

}  // namespace ctxas
