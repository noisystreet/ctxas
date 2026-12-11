#include "ctxas/support/version.hpp"

// 未定义时（例如脱离 CMake 直接编译单文件）退化成占位串，保证总能构建。
#ifndef CTXAS_VERSION_STRING
#define CTXAS_VERSION_STRING "0.0.0-unknown"
#endif

namespace ctxas {

std::string version_string() {
    return CTXAS_VERSION_STRING;
}

}  // namespace ctxas
