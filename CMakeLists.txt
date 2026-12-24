# ctxas —— PTX 工具链（PTX 校验 → cubin），对标 ptxas 在工具链里的位置。
#
# 设计边界（见 AGENTS.md Hard Constraints）：
#   * 只吃文本 PTX；**不链 EDG、不链 LLVM、不链 coolrt**。
#   * 不依赖 CUDA toolkit：本文件里的构建目标都不需要 nvcc/nvdisasm/ptxas。
cmake_minimum_required(VERSION 3.15)

project(ctxas
    VERSION 0.1.0
    DESCRIPTION "PTX toolchain: validate PTX and (M2) assemble it into cubin"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# 告警即错误：新仓从第一天就按这个口径写，后面才不会积重难返。
add_library(ctxas_warnings INTERFACE)
target_compile_options(ctxas_warnings INTERFACE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra;-Werror>)

# 核心库：纯逻辑，不碰 IO 之外的系统调用，便于单测。
add_library(ctxas_core STATIC
    src/support/version.cpp
    src/ptx/source.cpp
    src/ptx/token.cpp
    src/ptx/statement.cpp
    src/ptx/param_layout.cpp
    src/check/extern_func.cpp
    src/check/arch.cpp
    src/check/mnemonic.cpp
    src/check/arch_gate.cpp
    src/check/operand.cpp
    src/check/addr_space.cpp
    src/sass/encode.cpp
    src/sass/parse.cpp
    src/codegen/lower.cpp
    src/codegen/lower_arith.cpp
    src/codegen/inline_calls.cpp
    src/codegen/device_call_abi.cpp
    src/codegen/lower_mem.cpp
    src/codegen/lower_wmma.cpp
    src/codegen/lower_cpasync.cpp
    src/cubin/cubin_file.cpp
    src/cubin/elf_layout.cpp
    src/cubin/writer.cpp
    src/cubin/symtab.cpp
    src/cubin/note.cpp
    src/cubin/nv_info.cpp
    src/cubin/globals.cpp)
# include/ 是公开 API，src/ 是内部实现（private：消费方看不到 .cpp 的内部头）。
target_include_directories(ctxas_core
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(ctxas_core PRIVATE CTXAS_VERSION_STRING="${PROJECT_VERSION}")
target_link_libraries(ctxas_core PRIVATE ctxas_warnings)

# CLI：只做参数解析与诊断输出，不含规则逻辑。
add_executable(ctxas src/cli/main.cpp)
target_link_libraries(ctxas PRIVATE ctxas_core ctxas_warnings)

include(GNUInstallDirs)

# 只装 CLI —— ctxas_core 是 static lib，不对外发布（消费方目前只有本仓 cli 与测试）。
install(TARGETS ctxas RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

# ---- 打包 ----------------------------------------------------------------
#
# `make package` 出一份 .deb。**只管装二进制**：本项目是学习性质的工具，
# 不做 systemd 单元 / 配置文件 / 头文件分发。
#
# 生成器按平台择一：Debian 系出 DEB，其余回退 TGZ（CPack 的默认），
# 这样在非 Debian 机器上 `make package` 不会硬失败。
set(CPACK_PACKAGE_NAME "ctxas")
set(CPACK_PACKAGE_VENDOR "noisystreet")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "PTX toolchain: validate / lower / repack cubin (learning project, not production-grade)")
set(CPACK_PACKAGE_CONTACT "noisystreet <noisystreet@users.noreply.github.com>")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")

set(CPACK_DEBIAN_PACKAGE_MAINTAINER "noisystreet <noisystreet@users.noreply.github.com>")
set(CPACK_DEBIAN_PACKAGE_SECTION "devel")
# 自动算动态库依赖（libstdc++ 之类），别手写死了版本。
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)

if(EXISTS "/usr/bin/dpkg-deb")
    set(CPACK_GENERATOR "DEB")
else()
    set(CPACK_GENERATOR "TGZ")
endif()

include(CPack)
