# 职责：project_options 接口目标、C++23/Threads、各编译器/配置选项、架构基线。
# =============================================================================
# 3. 核心开发选项
# =============================================================================
add_library(project_options INTERFACE)
target_compile_features(project_options INTERFACE cxx_std_23)
target_link_libraries(project_options INTERFACE Threads::Threads)

# Linux 上的"静态第三方库"三元组要求业务目标也静态链接 C++ 运行时，
# 否则 exe 仍会依赖构建机的 libstdc++.so.6。
if(UNIX AND NOT APPLE AND NOT ANDROID)
    target_link_options(project_options INTERFACE -static-libstdc++ -static-libgcc)
endif()
# INTERFACE 库的属性必须带 INTERFACE_ 前缀才能向链接方传播
set_target_properties(project_options PROPERTIES INTERFACE_CXX_EXTENSIONS OFF)
target_compile_definitions(project_options INTERFACE
    GLM_FORCE_DEPTH_ZERO_TO_ONE
    VULKAN_HPP_NO_STRUCT_CONSTRUCTORS
    $<$<CONFIG:Debug>:MYCRAFT_DEBUG>
)
# =============================================================================
# 3.1 编译器特定选项 (警告与诊断)
# =============================================================================
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    # ---- 纯 MSVC ----
    target_compile_options(project_options INTERFACE 
        /utf-8 /W4 /WX- /permissive- /MP
    )
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # ★ 核心修复：使用前端变体来区分 clang-cl 和纯 clang
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        # ---- clang-cl (仅限 Windows) ----
        target_compile_options(project_options INTERFACE 
            /utf-8 /W4 /WX- /permissive-
            -clang:-fdiagnostics-format=clang
            -fcolor-diagnostics
            -fansi-escape-codes
        )
    else()
        # ---- 纯 clang (Android NDK / Linux / macOS) ----
        target_compile_options(project_options INTERFACE 
            -Wall -Wextra -Wpedantic -Wshadow
            -fdiagnostics-color=always
        )
    endif()
else()
    # ---- GCC / 其他 ----
    target_compile_options(project_options INTERFACE 
        -Wall -Wextra -Wpedantic -Wshadow
        -fdiagnostics-color=always
    )
endif()
# =============================================================================
# 3.2 针对不同构建配置的极致优化
# =============================================================================
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    # ---- 纯 MSVC ----
    target_compile_options(project_options INTERFACE
        # RelWithDebInfo: O2 + 函数级优化 + 激进内联 + 优化局部变量
        $<$<CONFIG:RelWithDebInfo>: /O2 /Ob3 /Oi /Oy /Zi>
        # Release: O2 + 全程序优化(/GL) + 快速浮点(/fp:fast)
        $<$<CONFIG:Release>: /O2 /Ob3 /Oi /Oy /GL /fp:fast>
    )
    target_link_options(project_options INTERFACE
        # Release: LTCG(链接时代码生成) + 消除未引用函数/合并相同函数
        $<$<CONFIG:Release>: /LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO>
    )
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        # ---- clang-cl (Windows) ----
        target_compile_options(project_options INTERFACE
            $<$<CONFIG:RelWithDebInfo>: /O2 /Ob3 /Oi /Oy /Zi>
            # CMake 已经在 Release 里给了 /O2，再叠 /O3 会被 clang-cl 判成未使用参数。
            $<$<CONFIG:Release>: /Ob3 /Oi /Oy -clang:-flto=thin -clang:-fno-math-errno>
        )
        target_link_options(project_options INTERFACE
            $<$<CONFIG:Release>: -clang:-flto=thin /OPT:REF /OPT:ICF /INCREMENTAL:NO>
        )
    else()
        # ---- 纯 Clang (Linux/macOS/Android) ----
        target_compile_options(project_options INTERFACE
            $<$<CONFIG:RelWithDebInfo>: -O2 -g -DNDEBUG>
            # -ffunction-sections -fdata-sections 为链接器剔除无用代码做准备
            $<$<CONFIG:Release>: -O3 -flto=thin -fno-math-errno -ffunction-sections -fdata-sections -DNDEBUG>
        )
        target_link_options(project_options INTERFACE
            # -Wl,--gc-sections 剔除无用段
            $<$<CONFIG:Release>: -flto=thin -Wl,--gc-sections>
        )
    endif()
else()
    # ---- GCC ----
    target_compile_options(project_options INTERFACE
        $<$<CONFIG:RelWithDebInfo>: -O2 -g -DNDEBUG>
        $<$<CONFIG:Release>: -O3 -flto=auto -fno-math-errno -ffunction-sections -fdata-sections -DNDEBUG>
    )
    target_link_options(project_options INTERFACE
        $<$<CONFIG:Release>: -flto=auto -Wl,--gc-sections>
    )
endif()
# =============================================================================
# 3.5 架构基线（SIMD 自动向量化）
# =============================================================================
include(CheckCXXCompilerFlag)
set(MYCRAFT_ARCH_BASELINE "auto" CACHE STRING
    "架构基线: auto / x86-64-v2 / armv8.2-a / off")
set_property(CACHE MYCRAFT_ARCH_BASELINE PROPERTY STRINGS auto x86-64-v2 armv8.2-a off)
if(NOT MYCRAFT_ARCH_BASELINE STREQUAL "off")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64|i[3-6]86")
        # ---------- x86-64 ----------
        if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
            # 纯 MSVC：x64 下 SSE2 默认已开启，不额外指定基线。
        elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
            # clang-cl：通过 -clang: 前缀把原生 -march 透传给底层 clang
            target_compile_options(project_options INTERFACE -clang:-march=x86-64-v2)
        else()
            # GCC / 原生 Clang (Linux/macOS x86_64)：先探测支持再启用
            check_cxx_compiler_flag("-march=x86-64-v2" HAS_MARCH_X86_64_V2)
            if(HAS_MARCH_X86_64_V2)
                target_compile_options(project_options INTERFACE -march=x86-64-v2)
            else()
                message(WARNING "编译器不支持 -march=x86-64-v2，回退到默认基线")
            endif()
        endif()
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64|arm64-v8a")
        # ---------- ARM64 ----------
        if(APPLE)
            # Apple Silicon：使用 -mcpu 拿到微架构级调度优化。
            target_compile_options(project_options INTERFACE -mcpu=apple-m1)
        else()
            # Android / Linux ARM64：armv8.2-a 为安全基线。
            check_cxx_compiler_flag("-march=armv8.2-a" HAS_MARCH_ARMV8_2_A)
            if(HAS_MARCH_ARMV8_2_A)
                target_compile_options(project_options INTERFACE -march=armv8.2-a)
            else()
                message(WARNING "编译器不支持 -march=armv8.2-a，回退到默认基线")
            endif()
        endif()
    else()
        message(STATUS "未识别的目标架构 ${CMAKE_SYSTEM_PROCESSOR}，跳过架构基线配置")
    endif()
endif()
