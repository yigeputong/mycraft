cmake_minimum_required(VERSION 3.22.1)
project(mycraft VERSION 0.5.0 LANGUAGES C CXX)

# ---- 仓库自带的 CMake 模块 ----
# 必须在任何 find_package 之前挂上：scripts/verify-linux.sh 用 dpkg 解包装 stb，
# 那种前缀里没有 CMake 包配置，find_package(Stb) 只能靠 cmake/FindStb.cmake 找到头。
# Pch.cmake 只定义函数，提前 include 是为了子目录（mycraft/、mycraft-game/）也能用。
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
# 用绝对路径 include：这里只加载一次，不依赖 CMAKE_MODULE_PATH 的搜索语义。
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/Pch.cmake")

# =============================================================================
# 1. 全局配置
# =============================================================================
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# ---- 编译缓存 ----
# 实测 sccache 在增量小步/多配置场景收益不明显，还引入过一次服务端崩溃，
# 默认不再启用；需要时显式传 -DMYCRAFT_COMPILER_LAUNCHER=ccache 之类的启动器。
set(MYCRAFT_COMPILER_LAUNCHER "" CACHE STRING "编译器启动器（留空则不用缓存）")
if(MYCRAFT_COMPILER_LAUNCHER)
    set(CMAKE_CXX_COMPILER_LAUNCHER "${MYCRAFT_COMPILER_LAUNCHER}")
    set(CMAKE_C_COMPILER_LAUNCHER "${MYCRAFT_COMPILER_LAUNCHER}")
    message(STATUS "编译缓存: ${MYCRAFT_COMPILER_LAUNCHER}")
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>")

# ---- 按职责拆分的仓库模块（include 不新建目录作用域）----
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ProjectOptions.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CompilerOptions.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/Sanitizers.cmake")

# ---- 工程目录 ---------------------------------------------------------
# 引擎永远构建；游戏可以用 -DMYCRAFT_BUILD_GAME=OFF 跳过，
# 这就是"在没有图形/SDK 的机器上构建引擎"的入口。
add_subdirectory(mycraft)
if(MYCRAFT_BUILD_GAME)
    add_subdirectory(mycraft-game)
endif()
