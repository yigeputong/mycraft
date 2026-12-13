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
# =============================================================================
# 2. 模块开关与依赖查找
#
# 顺序很重要：先声明"要哪些模块"，再决定"找哪些包"。
# 引擎必须能在没有 Vulkan SDK / GPU 驱动的机器上构建（服务端、数据校验工具），
# 所以图形相关的 find_package 全部挂在开关下面。
# =============================================================================
# ---- 本仓库（游戏侧）要用的模块 --------------------------------------
# 引擎自己的默认值是"全关"（见 mycraft/CMakeLists.txt 的 option），这里只是本仓库
# 这个消费者的声明。不带 FORCE，所以 `-DMC_ENABLE_IMGUI=OFF` 依然有效。
option(MC_ENABLE_WINDOW "MyCraft: 窗口与输入（SDL video）" ON)
option(MC_ENABLE_IMGUI "MyCraft: ImGui 平台层" ON)
option(MC_ENABLE_RHI_GL "MyCraft: OpenGL 4.6 后端" ON)
option(MC_ENABLE_RHI_VK "MyCraft: Vulkan 1.3 后端" ON)
option(MC_ENABLE_NET    "MyCraft: 传输层（SDL3_net）" ON)
option(MYCRAFT_BUILD_GAME "构建游戏客户端（mycraft）与单元测试" ON)
option(MYCRAFT_BUILD_TESTS "构建 RHI 冒烟测试" ON)
option(MYCRAFT_BUILD_UNIT_TESTS "构建按模块拆分的单元测试（CTest）" ON)
option(MC_ENABLE_EXCEPTIONS "允许 C++ 异常（默认关闭：引擎用 std::expected 报错）" OFF)
option(MC_ENABLE_RTTI "允许 RTTI（默认关闭：不用 dynamic_cast/typeid）" OFF)
if(NOT MC_ENABLE_EXCEPTIONS)
    # clang-cl 的驱动层不认 -fno-exceptions，要写 /EHs-c-；只看编译器 ID 会把两者搞混。
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        add_compile_options(/EHs-c-)
    else()
        add_compile_options(-fno-exceptions)
    endif()
    add_compile_definitions(_HAS_EXCEPTIONS=0)
    add_compile_definitions(JSON_NOEXCEPTION)
    add_compile_definitions(DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)
endif()
if(NOT MC_ENABLE_RTTI)
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        add_compile_options(/GR-)
    else()
        add_compile_options(-fno-rtti)
    endif()
endif()
if(MYCRAFT_BUILD_UNIT_TESTS)
    # 让 ctest 的入口落在顶层：tests/ 子目录里 add_test 会自动注册上来。
    enable_testing()
endif()
set(MYCRAFT_GRAPHICS OFF)
if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
    set(MYCRAFT_GRAPHICS ON)
endif()
# ---- 内核：任何构建都需要 ---------------------------------------------
# SDL3 只用到它的 IO / 平台 / 计时，不碰 window 之外的东西，所以带窗口的机器和
# 纯命令行机器都能满足；nlohmann_json 是数据层的头文件库。
find_package(SDL3                 CONFIG REQUIRED)
find_package(nlohmann_json        CONFIG REQUIRED)
find_package(glm                 CONFIG REQUIRED)  # 数学是引擎内核依赖，不受开关影响
find_package(Threads             REQUIRED)         # 区块生成线程/日志线程：Linux 上要显式 -pthread
# ---- 图形：只有开了 RHI 才找 ------------------------------------------
if(MYCRAFT_GRAPHICS)
    # 贴图编解码（PNG/JPEG -> 2D 数组、RGBA -> PNG）。stb 只有头文件、没有
    # imported target，只能拿 ${Stb_INCLUDE_DIR} 加 include 目录。查找逻辑在
    # cmake/FindStb.cmake（vcpkg 与 dpkg 两种前缀布局共用一份）。
    find_package(Stb REQUIRED)
endif()
if(MC_ENABLE_RHI_GL)
    find_package(glad CONFIG REQUIRED)
endif()
if(MC_ENABLE_RHI_VK)
    # Vulkan 后端直接链接 loader 符号（vulkan-1 / libvulkan），下面会 REQUIRED。
    find_package(Vulkan REQUIRED)
    if(WIN32)
        # 延迟加载：exe 不在启动时强依赖 vulkan-1.dll，运行到 Vulkan 初始化时
        # 才 LoadLibrary；机器上没装 Vulkan runtime 时按"不支持 Vulkan"降级。
        add_link_options("/DELAYLOAD:vulkan-1.dll")
        add_link_options("delayimp.lib")
    endif()
    find_package(VulkanMemoryAllocator     CONFIG REQUIRED)
endif()
# Vulkan 加载器只用于链接（volk 运行期也会自己 dlopen）。没装 loader 时留空，
# 下游用 ${MYCRAFT_VULKAN_LOADER} 而不是硬写 Vulkan::Vulkan。
if(TARGET Vulkan::Vulkan)
    set(MYCRAFT_VULKAN_LOADER Vulkan::Vulkan)
else()
    # Vulkan 后端直接链接 loader 符号，没有 loader 就编不过；提前给出明确报错。
    set(MYCRAFT_VULKAN_LOADER "")
    if(MC_ENABLE_RHI_VK)
        message(FATAL_ERROR "找不到 Vulkan loader：请安装 Vulkan SDK（VULKAN_SDK）或 vulkan-loader")
    endif()
endif()
# ---- 网络：传输层（SDL3_net）----------------------------------------
# 拆成独立 feature 之后，headless 构建（关掉 MC_ENABLE_NET）不会拉它。
if(MC_ENABLE_NET)
    find_package(SDL3_net CONFIG REQUIRED)
endif()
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
    IMGUI_IMPL_VULKAN_USE_VOLK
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
# =============================================================================
# 4. Sanitizer 配置
# =============================================================================
set(SANITIZER "" CACHE STRING "启用 Sanitizer: address, undefined, thread, address+undefined")
add_library(project_sanitizer INTERFACE)
if (SANITIZER)
    message(STATUS "Sanitizer enabled: ${SANITIZER}")
    if (SANITIZER AND MSVC)
        target_compile_definitions(project_sanitizer INTERFACE
            _DISABLE_VECTOR_ANNOTATION _DISABLE_STRING_ANNOTATION _DISABLE_OPTIONAL_ANNOTATION)
    endif()
    # 统一用前端变体判断
    if (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        if (SANITIZER STREQUAL "address")
            target_compile_options(project_sanitizer INTERFACE -fsanitize=address -g /Oy-)
            target_link_options(project_sanitizer INTERFACE /wholearchive:clang_rt.asan_dynamic_runtime_thunk-x86_64.lib)
            target_link_libraries(project_sanitizer INTERFACE clang_rt.asan_dynamic-x86_64.lib)
            
            get_filename_component(LLVM_BIN_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
            file(GLOB ASAN_DLL_PATH "${LLVM_BIN_DIR}/../lib/clang/*/lib/windows/clang_rt.asan_dynamic-x86_64.dll")
            if (ASAN_DLL_PATH)
                list(GET ASAN_DLL_PATH 0 ASAN_DLL)
                set(ASAN_DLL_FILE "${ASAN_DLL}" CACHE INTERNAL "ASan DLL Path")
            endif()
        endif()
    elseif (MSVC)
        if (SANITIZER STREQUAL "address")
            target_compile_options(project_sanitizer INTERFACE /fsanitize=address /Oy-)
            target_link_options(project_sanitizer INTERFACE /INCREMENTAL:NO)
        endif()
    elseif (CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        if (SANITIZER STREQUAL "thread")
            target_compile_options(project_sanitizer INTERFACE -fsanitize=thread -g -fno-omit-frame-pointer)
            target_link_options(project_sanitizer INTERFACE -fsanitize=thread)
        elseif (SANITIZER STREQUAL "address+undefined")
            target_compile_options(project_sanitizer INTERFACE -fsanitize=address,undefined -fno-sanitize-recover=all -g -fno-omit-frame-pointer)
            target_link_options(project_sanitizer INTERFACE -fsanitize=address,undefined)
        elseif (SANITIZER STREQUAL "address")
            target_compile_options(project_sanitizer INTERFACE -fsanitize=address -g -fno-omit-frame-pointer)
            target_link_options(project_sanitizer INTERFACE -fsanitize=address)
        endif()
    endif()
endif()

# ---- 工程目录 ---------------------------------------------------------
# 引擎永远构建；游戏可以用 -DMYCRAFT_BUILD_GAME=OFF 跳过，
# 这就是"在没有图形/SDK 的机器上构建引擎"的入口。
add_subdirectory(mycraft)
if(MYCRAFT_BUILD_GAME)
    add_subdirectory(mycraft-game)
endif()