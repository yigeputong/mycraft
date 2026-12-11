cmake_minimum_required(VERSION 3.22.1)
project(mycraft VERSION 0.5.0 LANGUAGES C CXX)
# =============================================================================
# 1. 全局配置
# =============================================================================
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# ---- 编译缓存 ----
# sccache 走内容寻址缓存，同一份源码 + 同一套参数第二次编译直接命中。
# 显式关闭：-DMYCRAFT_USE_SCCACHE=OFF；换成别的工具：-DMYCRAFT_COMPILER_LAUNCHER=ccache。
# 找不到时静默跳过——缓存是加速项，不该让构建失败。
option(MYCRAFT_USE_SCCACHE "用 sccache 加速编译（找到才启用）" ON)
set(MYCRAFT_COMPILER_LAUNCHER "" CACHE STRING "编译器启动器（留空则由 MYCRAFT_USE_SCCACHE 决定）")
if(MYCRAFT_COMPILER_LAUNCHER)
    set(CMAKE_CXX_COMPILER_LAUNCHER "${MYCRAFT_COMPILER_LAUNCHER}")
    set(CMAKE_C_COMPILER_LAUNCHER "${MYCRAFT_COMPILER_LAUNCHER}")
    message(STATUS "编译缓存: ${MYCRAFT_COMPILER_LAUNCHER}")
elseif(MYCRAFT_USE_SCCACHE)
    find_program(MYCRAFT_SCCACHE sccache)
    if(MYCRAFT_SCCACHE)
        set(CMAKE_CXX_COMPILER_LAUNCHER "${MYCRAFT_SCCACHE}")
        set(CMAKE_C_COMPILER_LAUNCHER "${MYCRAFT_SCCACHE}")
        message(STATUS "编译缓存: ${MYCRAFT_SCCACHE}")
    else()
        message(STATUS "编译缓存: 未找到 sccache，按普通方式构建")
    endif()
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
option(MYCRAFT_BUILD_GAME "构建游戏与服务端（mycraft-next；旧客户端另见 MYCRAFT_BUILD_LEGACY_CLIENT）" ON)
# 旧引擎客户端（Game.cpp/client/、mc-client、game-server、mycraft-server、旧 GLSL 着色器）
# 是 R7 遗留。0.5.0 起默认关闭：它需要的 assimp 只服务于旧客户端的 glTF 加载，
# 打开它会让任何构建都被 assimp 编译拖住。要对照/移植旧功能时再 -D 打开。
option(MYCRAFT_BUILD_LEGACY_CLIENT "构建旧引擎客户端（R7 遗留，需要 assimp）" OFF)
option(MYCRAFT_BUILD_TESTS "构建 RHI 冒烟测试" ON)
option(MYCRAFT_BUILD_UNIT_TESTS "构建按模块拆分的单元测试（CTest）" ON)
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
# ---- 图形：只有开了 RHI 才找 ------------------------------------------
if(MYCRAFT_GRAPHICS)
    # 贴图解码（PNG -> 2D 数组）
    find_package(SDL3_image CONFIG REQUIRED)
endif()
if(MC_ENABLE_RHI_GL OR MYCRAFT_BUILD_LEGACY_CLIENT)
    find_package(glad CONFIG REQUIRED)
endif()
if(MC_ENABLE_RHI_VK OR MYCRAFT_BUILD_LEGACY_CLIENT)
    find_package(volk                      CONFIG REQUIRED)
    # 只依赖 vulkan-headers，不依赖 vulkan-loader：加载器由 volk 在运行期自己找
    # （vulkan-1.dll / libvulkan.so）。所以这里 QUIET，拿不到就完全不链 Vulkan::Vulkan。
    find_package(Vulkan QUIET)
    find_package(VulkanMemoryAllocator     CONFIG REQUIRED)
endif()
# Vulkan 加载器只用于链接（volk 运行期也会自己 dlopen）。没装 loader 时留空，
# 下游用 ${MYCRAFT_VULKAN_LOADER} 而不是硬写 Vulkan::Vulkan。
if(TARGET Vulkan::Vulkan)
    set(MYCRAFT_VULKAN_LOADER Vulkan::Vulkan)
else()
    set(MYCRAFT_VULKAN_LOADER "")
    message(STATUS "未找到 Vulkan 加载器：只链 volk，运行期由 volk 动态加载 vulkan-1.dll")
endif()
# ---- 网络：引擎的传输层与旧引擎的 mc-net 都用 SDL3_net ------------------
# 拆成独立 feature 之后，headless 构建（关掉 MC_ENABLE_NET）不会拉它。
if(MC_ENABLE_NET OR MYCRAFT_BUILD_LEGACY_CLIENT)
    find_package(SDL3_net CONFIG REQUIRED)
endif()
# ---- 旧引擎：只有要构建旧客户端才找 -----------------------------------
# R7 把游戏迁到新引擎之后，这几行连同 mycraft/CMakeLists.txt 里的旧引擎目标一起删。
# 新客户端只需要 mc（新引擎）：它的程序化实体不读任何模型文件，不需要 assimp。
if(MYCRAFT_BUILD_LEGACY_CLIENT)
    find_package(assimp   CONFIG REQUIRED)
endif()
# =============================================================================
# 3. 核心开发选项
# =============================================================================
add_library(project_options INTERFACE)
target_compile_features(project_options INTERFACE cxx_std_23)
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
            # clang-cl 原生支持 /O3 和 ThinLTO，用 -clang: 透传以保证生效
            $<$<CONFIG:Release>: /O3 /Ob3 /Oi /Oy -clang:-flto=thin -clang:-fno-math-errno>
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
# =============================================================================
# 5. Shader 编译逻辑（游戏侧遗留的 GLSL 管线）
# =============================================================================
# 引擎自己的着色器已经改用 HLSL + DXC（见 mycraft/cmake/MyCraftShaders.cmake），
# 不再需要 glslc。这里剩下的是游戏侧还没迁移的 12 个 GLSL 源，属于 R7 的收尾工作。
# 所以 glslc 缺失时只警告：引擎、冒烟测试、纯数据工具都不受影响。
find_program(GLSLC_EXECUTABLE glslc HINTS "$ENV{PATH}")
if(GLSLC_EXECUTABLE)
    message(STATUS "glslc: ${GLSLC_EXECUTABLE}")
else()
    message(WARNING
        "没找到 glslc：游戏侧那批 GLSL 着色器不会被编译。"
        "引擎自身用 DXC 出 SPIR-V/GLSL，不受影响；要跑游戏请装 Vulkan SDK 并把 Bin 加进 PATH。")
endif()
if(NOT GLSLC_EXECUTABLE)
    # 给一个空实现：目标照样存在，下游的 add_dependencies 不会因为找不到目标而报错。
    function(add_glsl_shader TARGET NAME)
        add_custom_target(${TARGET})
    endfunction()
else()
    function(add_glsl_shader TARGET NAME)
    # assets 位于 mycraft/ 业务层子目录，使用 PROJECT_SOURCE_DIR 显式定位，
    # 不依赖调用点的 CMAKE_CURRENT_SOURCE_DIR（原写法过于隐式）
    set(SRC_DIR ${PROJECT_SOURCE_DIR}/mycraft-game/assets/shaders/src)
    set(OUT_DIR ${PROJECT_SOURCE_DIR}/mycraft-game/assets/shaders/build/${NAME})
    file(MAKE_DIRECTORY ${OUT_DIR})
    set(VERT_GLSL ${SRC_DIR}/${NAME}.vert)
    set(FRAG_GLSL ${SRC_DIR}/${NAME}.frag)
    set(VERT_VK   ${OUT_DIR}/vert.vk.spv)
    set(FRAG_VK   ${OUT_DIR}/frag.vk.spv)
    set(VERT_GL   ${OUT_DIR}/vert.gl.spv)
    set(FRAG_GL   ${OUT_DIR}/frag.gl.spv)
    add_custom_command(OUTPUT ${VERT_VK} COMMAND ${GLSLC_EXECUTABLE} --target-env=vulkan1.2 ${VERT_GLSL} -o ${VERT_VK} DEPENDS ${VERT_GLSL} VERBATIM COMMENT "VK vert: ${NAME}")
    add_custom_command(OUTPUT ${FRAG_VK} COMMAND ${GLSLC_EXECUTABLE} --target-env=vulkan1.2 ${FRAG_GLSL} -o ${FRAG_VK} DEPENDS ${FRAG_GLSL} VERBATIM COMMENT "VK frag: ${NAME}")
    add_custom_command(OUTPUT ${VERT_GL} COMMAND ${GLSLC_EXECUTABLE} -DUSE_OPENGL --target-env=opengl4.5 ${VERT_GLSL} -o ${VERT_GL} DEPENDS ${VERT_GLSL} VERBATIM COMMENT "GL vert: ${NAME}")
    add_custom_command(OUTPUT ${FRAG_GL} COMMAND ${GLSLC_EXECUTABLE} -DUSE_OPENGL --target-env=opengl4.5 ${FRAG_GLSL} -o ${FRAG_GL} DEPENDS ${FRAG_GLSL} VERBATIM COMMENT "GL frag: ${NAME}")
    add_custom_target(${TARGET} DEPENDS ${VERT_VK} ${FRAG_VK} ${VERT_GL} ${FRAG_GL})
endfunction()
endif()
# ---- 工程目录 ---------------------------------------------------------
# 引擎永远构建；游戏依赖旧引擎与 assimp，可以用 -DMYCRAFT_BUILD_GAME=OFF 跳过，
# 这就是"在没有图形/SDK 的机器上构建引擎"的入口。
add_subdirectory(mycraft)
if(MYCRAFT_BUILD_GAME)
    add_subdirectory(mycraft-game)
endif()
