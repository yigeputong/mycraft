# =============================================================================
# 引擎（v0.5.0）：按模块拆成多个静态库
# =============================================================================


# 为什么拆：静态库的链接单位是 .obj，`createDevice` 的 switch 同时引用两个后端工厂，
# 所以哪怕只想要 OpenGL，Vulkan 的 .obj（连带 VMA）也会被整份拉进来。
# 拆成独立 target 之后，"不链 = 不存在"，不需要在代码里写 #if。
#
# 默认值：所有可选模块 OFF。新消费者什么都不配，得到的就是最小内核 mc-core。
# 本仓库（游戏侧）在根 CMakeLists.txt 里按需打开。
#
# 命名：暂时用 mc- 前缀，避免和仍在服役的旧引擎 mc-core / mc-net / mc-client 撞名；
# 旧引擎删除时统一改回 mc- 前缀（只动 CMake，不动代码）。
# ============================================================
option(MC_ENABLE_WINDOW "MyCraft: 窗口与输入（SDL video）" OFF)
option(MC_ENABLE_IMGUI "MyCraft: ImGui 平台层" OFF)
option(MC_ENABLE_RHI_GL "MyCraft: OpenGL 4.6 后端" OFF)
option(MC_ENABLE_RHI_VK "MyCraft: Vulkan 1.3 后端" OFF)
option(MC_ENABLE_NET "MyCraft: 传输层（SDL3_net）" OFF)

# 引擎层的诊断日志（Logger::debug）只在 Debug / RelWithDebInfo 下参与编译。
# 其余配置里它是空操作，连 std::format 都不会执行——错误本身通过 Expected / Status
# 交给业务层，由业务层决定怎么呈现。
set(MC_DETAIL_LOG_DEFS
    $<$<CONFIG:Debug>:MC_DETAIL_LOGS>
    $<$<CONFIG:RelWithDebInfo>:MC_DETAIL_LOGS>
)
# 必须是**目录级**定义：这个宏决定 Logger::debug() 是否有实体，
# 而 debug() 在头文件里是模板——哪个 TU 看不到它，哪个 TU 里的诊断就整体消失。
# 之前只挂给 mc-core，结果两个 RHI 后端的日志全被编译成了空操作。
add_compile_definitions(${MC_DETAIL_LOG_DEFS})

# ---- 引擎版本：唯一真相在这里 ----
# 版本号只写一次。C++ 侧通过 MYCRAFT_ENGINE_VERSION 宏读取（core.hpp 的
# kEngineVersion），代码里不再出现任何字面量——改版本只动这一处。
# 三段分开定义是为了 Vulkan 的 VK_MAKE_VERSION()，它要的是整数。
set(MYCRAFT_ENGINE_VERSION "0.5.0")
set(MYCRAFT_ENGINE_VERSION_MAJOR 0)
set(MYCRAFT_ENGINE_VERSION_MINOR 5)
set(MYCRAFT_ENGINE_VERSION_PATCH 0)

# ---- mc-core：日志 / 文件 / 平台 / 时钟 / 生命周期（永远存在）----
add_library(mc-core STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/init.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/log.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/file.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/clock.cpp
)

# 平台实现层：只有这些 TU 包含 <windows.h>，业务侧只认 config.hpp。
if(WIN32)
    target_sources(mc-core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/platform_win.cpp)
else()
    target_sources(mc-core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/platform_other.cpp)
endif()
target_include_directories(mc-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mc-core
    PUBLIC SDL3::SDL3
           glm::glm
    PRIVATE project_options project_sanitizer
)
target_compile_definitions(mc-core
    PUBLIC MC_ENABLE_CORE=1
           # 引擎的裁剪空间约定：深度 [0,1]、Y 向下。这个宏必须在 include glm 之前
           # 生效，所以走 PUBLIC 编译定义而不是在某个头里 #define。
           GLM_FORCE_DEPTH_ZERO_TO_ONE=1
           MYCRAFT_ENGINE_VERSION="${MYCRAFT_ENGINE_VERSION}"
           MYCRAFT_ENGINE_VERSION_MAJOR=${MYCRAFT_ENGINE_VERSION_MAJOR}
           MYCRAFT_ENGINE_VERSION_MINOR=${MYCRAFT_ENGINE_VERSION_MINOR}
           MYCRAFT_ENGINE_VERSION_PATCH=${MYCRAFT_ENGINE_VERSION_PATCH}
    PRIVATE ${MC_DETAIL_LOG_DEFS}
)
# 6 个 TU（Windows 上 7 个）：PCH 摊销得过来。
mc_enable_pch(mc-core)

# ---- mc-data：方块 / 物品 / 语言表 ----# 只依赖 core 与 nlohmann/json。解析、校验、诊断全在这里，不碰窗口与图形，
# 所以服务端和 --validate-data 这类纯命令行工具都能直接用。
add_library(mc-data STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/data_loader.cpp)
target_link_libraries(mc-data
    PUBLIC mc-core
    PRIVATE nlohmann_json::nlohmann_json project_options project_sanitizer
)
target_compile_definitions(mc-data PUBLIC MC_ENABLE_DATA=1)

# ---- mc-net：传输层（TCP + 长度前缀分帧）----
# 只搬传输，不含协议：握手、版本号、消息类型都是游戏的语义，留在游戏侧。
if(MC_ENABLE_NET)
    add_library(mc-net STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/net.cpp)
    target_link_libraries(mc-net
        PUBLIC mc-core SDL3_net::SDL3_net
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mc-net PUBLIC MC_ENABLE_NET=1)
endif()

# ---- mc-window：窗口、事件、输入 ----
if(MC_ENABLE_WINDOW)
    add_library(mc-window STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/window.cpp)
    target_link_libraries(mc-window
        PUBLIC mc-core
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mc-window PUBLIC MC_ENABLE_WINDOW=1)
endif()

# ---- mc-imgui：ImGui 平台层（事件 + NewFrame，不含渲染后端）----
if(MC_ENABLE_IMGUI)
    # imgui 由 vcpkg 提供（vcpkg.json 的 ui 特性，带 sdl3-binding）：
    # 平台层后端和 misc/cpp 的 std::string 版 InputText 都编在 imgui.lib 里。
    find_package(imgui CONFIG REQUIRED)
    add_library(mc-imgui STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/imgui.cpp
    )
    target_link_libraries(mc-imgui
        PUBLIC imgui::imgui mc-window
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mc-imgui PUBLIC MC_ENABLE_IMGUI=1)
endif()

# ---- mc-rhi-impl：接口 / 句柄池 / 设备分发（不含具体后端）----
# 这一层是"实现"，不是用户入口。用户入口是下面的聚合目标 mc-rhi。
if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
    add_library(mc-rhi-impl STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/rhi.cpp)
    target_link_libraries(mc-rhi-impl
        PUBLIC mc-window
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mc-rhi-impl PUBLIC MC_ENABLE_RHI=1)
endif()

if(MC_ENABLE_RHI_GL)
    add_library(mc-rhi-gl STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/backend_opengl.cpp)
    target_link_libraries(mc-rhi-gl
        PUBLIC mc-rhi-impl
        PRIVATE glad::glad project_options project_sanitizer
    )
    target_compile_definitions(mc-rhi-gl PUBLIC MC_ENABLE_RHI_GL=1)
endif()

if(MC_ENABLE_RHI_VK)
    add_library(mc-rhi-vk STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/backend_vulkan.cpp
        # VMA 的实现体必须单独占一个 TU（见文件头注释）
        ${CMAKE_CURRENT_SOURCE_DIR}/src/vma_impl.cpp
    )
    target_link_libraries(mc-rhi-vk
        PUBLIC mc-rhi-impl
        PRIVATE
            volk::volk volk::volk_headers
            GPUOpen::VulkanMemoryAllocator
            project_options
            project_sanitizer
    )
    target_compile_definitions(mc-rhi-vk PUBLIC MC_ENABLE_RHI_VK=1)
endif()

# ---- mc-rhi：用户入口，装所有已启用的后端 ----
# 任何时候链 mc-rhi 就能拿到"当前构建里能用的全部后端"，不需要再记得链
# mc-rhi-gl / mc-rhi-vk —— 忘了链就会在链接期报 createOpenGLDevice 未定义，
# 那种错误和"后端没编进来"长得一样，很难查。
# 两个后端 target 本身仍然是公开的：想只拿某一个后端的实现（例如写后端自测）
# 可以直接链 mc-rhi-gl / mc-rhi-vk。
#
# WHOLE_ARCHIVE 是必需的：后端靠静态初始化往注册表里登记，而静态库里没有别处
# 引用的 .obj 在普通链接下会被整个丢掉，登记就不会发生（症状是"后端明明链了，
# createDevice 却说不存在"）。
if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
    add_library(mc-rhi INTERFACE)
    target_link_libraries(mc-rhi INTERFACE mc-rhi-impl)
    if(MC_ENABLE_RHI_GL)
        target_link_libraries(mc-rhi INTERFACE "$<LINK_LIBRARY:WHOLE_ARCHIVE,mc-rhi-gl>")
    endif()
    if(MC_ENABLE_RHI_VK)
        target_link_libraries(mc-rhi INTERFACE "$<LINK_LIBRARY:WHOLE_ARCHIVE,mc-rhi-vk>")
    endif()
endif()

# ---- mc-ui：ImGui 的渲染后端（把 draw data 翻译成场景层 packet）----
# 单独一个 target 而不是塞进 mc-imgui：平台层（事件 + NewFrame）不应该被 RHI 拖下水，
# "只在有图形后端的构建里才存在"这件事由这里的条件决定。
if(MC_ENABLE_IMGUI AND (MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK))
    add_library(mc-ui STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/imgui_renderer.cpp)
    target_link_libraries(mc-ui
        PUBLIC mc-imgui mc-rhi
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mc-ui PUBLIC MC_ENABLE_UI=1)
endif()

# ---- mc-asset：贴图与着色器的加载（PNG -> 数组贴图、按后端挑 SPIR-V 变体）----
if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
    add_library(mc-asset STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/asset.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gltf.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/stb_impl.cpp
    )
    target_link_libraries(mc-asset
        PUBLIC mc-rhi
        # glTF 的 JSON 解析用 nlohmann；它是 PRIVATE——消费方不需要看见这条依赖。
        PRIVATE nlohmann_json::nlohmann_json project_options project_sanitizer
    )
    # stb 只有头文件，port 也只给这段 include 路径（没有 imported target）。
    # PUBLIC：游戏侧（AppOptions.cpp）和 mc-smoke 也在自己的 TU 里 include stb_image_write.h。
    target_include_directories(mc-asset PUBLIC ${Stb_INCLUDE_DIR})
    # 实现集中在这一个 TU，属于第三方代码：只对它关警告，保证 /W4 口径 0 warning。
    if(MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/stb_impl.cpp
            PROPERTIES COMPILE_OPTIONS "/w")
    else()
        set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/stb_impl.cpp
            PROPERTIES COMPILE_OPTIONS "-w")
    endif()
    target_compile_definitions(mc-asset PUBLIC MC_ENABLE_ASSET=1)
    # asset.cpp / gltf.cpp 都要拉 nlohmann + glm，是单 TU 最重的两个之一。
    mc_enable_pch(mc-asset)
endif()

# ---- 聚合目标 ----
# mc：本仓库用的全集（业务层链这一个就够）；mc-headless：无窗口/无图形的最小组合，
# 它同时是一份可编译的断言——core 里一旦混进窗口依赖，它就编不过。
add_library(mc INTERFACE)
target_link_libraries(mc INTERFACE mc-core mc-data)
if(MC_ENABLE_NET)
    target_link_libraries(mc INTERFACE mc-net)
endif()

add_library(mc-headless INTERFACE)
target_link_libraries(mc-headless INTERFACE mc-core mc-data)

if(MC_ENABLE_WINDOW)
    target_link_libraries(mc INTERFACE mc-window)
endif()
if(MC_ENABLE_IMGUI)
    target_link_libraries(mc INTERFACE mc-imgui)
endif()
if(MC_ENABLE_IMGUI AND (MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK))
    target_link_libraries(mc INTERFACE mc-ui)
endif()
if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
    # mc-rhi 已经把两个后端装进去了，这里不用再挨个列。
    target_link_libraries(mc INTERFACE mc-rhi mc-asset)
endif()

# ---- Windows 发布运行时：一个引擎 DLL ----
# 静态模块仍然保留给引擎自测；最终两个可执行文件只链接这个 DLL。
if(WIN32)
    add_library(MyCraft SHARED ${CMAKE_CURRENT_SOURCE_DIR}/src/dll.cpp)
    set(mc_engine_link_targets mc-core mc-data mc-window mc-imgui mc-rhi-impl)
    if(MC_ENABLE_NET)
        list(APPEND mc_engine_link_targets mc-net)
    endif()
    if(MC_ENABLE_RHI_GL)
        list(APPEND mc_engine_link_targets mc-rhi-gl)
    endif()
    if(MC_ENABLE_RHI_VK)
        list(APPEND mc_engine_link_targets mc-rhi-vk)
    endif()
    if(MC_ENABLE_IMGUI AND (MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK))
        list(APPEND mc_engine_link_targets mc-ui)
    endif()
    if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
        list(APPEND mc_engine_link_targets mc-asset)
    endif()
    foreach(_mc_engine_target IN LISTS mc_engine_link_targets)
        target_link_libraries(MyCraft PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,${_mc_engine_target}>")
    endforeach()
    # 游戏层也直接调用 SDL 与 ImGui 的很大一部分 API；它们必须来自同一个 DLL，
    # 不能由 exe 再静态链接第二份状态/堆。
    target_link_libraries(MyCraft PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,SDL3::SDL3>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,imgui::imgui>"
    )
    set(mc_export_archives "")
    foreach(_mc_export_target IN LISTS mc_engine_link_targets)
        list(APPEND mc_export_archives "$<TARGET_FILE:${_mc_export_target}>")
    endforeach()
    list(APPEND mc_export_archives "$<TARGET_FILE:SDL3::SDL3>" "$<TARGET_FILE:SDL3_net::SDL3_net>" "$<TARGET_FILE:imgui::imgui>")
    set(mc_exports_def "${CMAKE_CURRENT_BINARY_DIR}/MyCraft.exports.def")
    add_custom_command(
        OUTPUT "${mc_exports_def}"
        COMMAND "${CMAKE_COMMAND}"
            "-DNM=${CMAKE_NM}"
            "-DARCHIVES=$<JOIN:${mc_export_archives},|>"
            "-DOUTPUT=${mc_exports_def}"
            -P "${PROJECT_SOURCE_DIR}/cmake/GenerateEngineExports.cmake"
        DEPENDS ${mc_engine_link_targets} SDL3::SDL3 SDL3_net::SDL3_net imgui::imgui
            "${PROJECT_SOURCE_DIR}/cmake/GenerateEngineExports.cmake"
        COMMENT "Generating DLL export list from linked archives"
        VERBATIM
    )
    target_sources(MyCraft PRIVATE "${mc_exports_def}")
    target_compile_features(MyCraft PRIVATE cxx_std_23)
    target_link_libraries(MyCraft PRIVATE project_options project_sanitizer)

    add_library(mc-runtime INTERFACE)
    target_link_libraries(mc-runtime INTERFACE MyCraft)
    target_include_directories(mc-runtime INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${Stb_INCLUDE_DIR}
        "$<TARGET_PROPERTY:SDL3::SDL3,INTERFACE_INCLUDE_DIRECTORIES>"
        "$<TARGET_PROPERTY:SDL3_net::SDL3_net,INTERFACE_INCLUDE_DIRECTORIES>"
        "$<TARGET_PROPERTY:imgui::imgui,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    target_compile_definitions(mc-runtime INTERFACE
        MC_ENABLE_CORE=1 MC_ENABLE_DATA=1
        GLM_FORCE_DEPTH_ZERO_TO_ONE=1
        MYCRAFT_ENGINE_VERSION="${MYCRAFT_ENGINE_VERSION}"
        MYCRAFT_ENGINE_VERSION_MAJOR=${MYCRAFT_ENGINE_VERSION_MAJOR}
        MYCRAFT_ENGINE_VERSION_MINOR=${MYCRAFT_ENGINE_VERSION_MINOR}
        MYCRAFT_ENGINE_VERSION_PATCH=${MYCRAFT_ENGINE_VERSION_PATCH}
    )
    if(MC_ENABLE_NET)
        target_compile_definitions(mc-runtime INTERFACE MC_ENABLE_NET=1)
    endif()
    if(MC_ENABLE_WINDOW)
        target_compile_definitions(mc-runtime INTERFACE MC_ENABLE_WINDOW=1)
    endif()
    if(MC_ENABLE_IMGUI)
        target_compile_definitions(mc-runtime INTERFACE MC_ENABLE_IMGUI=1)
    endif()
    if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
        target_compile_definitions(mc-runtime INTERFACE MC_ENABLE_RHI=1)
    endif()
    if(MC_ENABLE_RHI_GL)
        target_compile_definitions(mc-runtime INTERFACE MC_ENABLE_RHI_GL=1)
    endif()
    if(MC_ENABLE_RHI_VK)
        target_compile_definitions(mc-runtime INTERFACE MC_ENABLE_RHI_VK=1)
    endif()
    if(MC_ENABLE_IMGUI AND (MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK))
        target_compile_definitions(mc-runtime INTERFACE MC_ENABLE_UI=1)
    endif()
    if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
        target_compile_definitions(mc-runtime INTERFACE MC_ENABLE_ASSET=1)
    endif()
else()
    add_library(mc-runtime INTERFACE)
    target_link_libraries(mc-runtime INTERFACE mc)
endif()

# ============================================================
# mc-smoke：RHI 冒烟测试（不参与游戏发布，只是"新引擎长什么样"的可运行样本）
# 桌面端才有窗口与 GL 上下文，Android 上不构建。
# ============================================================
if(NOT ANDROID AND MYCRAFT_BUILD_TESTS)
    add_executable(mc-smoke ${CMAKE_CURRENT_SOURCE_DIR}/tests/smoke_rhi.cpp)
    # project_options / project_sanitizer 要和其它可执行文件保持一致，否则冒烟的
    # 编译选项（/W4、/utf-8、优化级别）与 ASan 插桩都会和引擎库不一样。
    target_link_libraries(mc-smoke PRIVATE mc-runtime project_options project_sanitizer)

    # ---- 冒烟测试的着色器：HLSL 源，DXC 出 Vulkan SPIR-V + OpenGL GLSL ----
    # 不用根目录那套给游戏资源目录（assets/shaders）的规则：测试要自己一份放可执行
    # 文件旁边，所以这里指定 OUTPUT_DIR。
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/MyCraftShaders.cmake)
    set(MCE_SMOKE_SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/smoke_shaders)
    mc_add_shaders(mc-smoke
        SOURCES
            tests/shaders/quad.vert.hlsl tests/shaders/quad.frag.hlsl
            tests/shaders/inst.vert.hlsl tests/shaders/inst.frag.hlsl
            tests/shaders/cube.vert.hlsl tests/shaders/cube.frag.hlsl
            tests/shaders/ui.vert.hlsl tests/shaders/ui.frag.hlsl
            tests/shaders/fill.comp.hlsl
        OUTPUT_DIR ${MCE_SMOKE_SHADER_DIR}
    )

    add_custom_command(TARGET mc-smoke POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${MCE_SMOKE_SHADER_DIR}
            $<TARGET_FILE_DIR:mc-smoke>/assets/shaders
        COMMENT "Copying smoke shaders next to mc-smoke"
    )
    # 只改着色器时 mc-smoke 不会重链接，上面的 POST_BUILD 也就不会跑——exe 旁边
    # 会一直是上一次的产物（这次就踩到了：改了 .hlsl，跑的却是旧着色器）。
    # 让链接步骤依赖着色器产物：产物一变就重链接，POST_BUILD 自然跟着跑。
    # 清单来自 mc_add_shaders 的返回值，这样加一个着色器不用再改这里。
    set_property(TARGET mc-smoke APPEND PROPERTY LINK_DEPENDS ${mc-smoke_SHADER_OUTPUTS})
endif()

# ============================================================
# 单元测试：每个模块一个可执行文件（mc-test-<module>），注册到 CTest。
# 这些都是纯 CPU、无窗口的测试，所以 headless 配置（MC_ENABLE_* 全关）也能跑；
# 依赖 mc-asset / mc-rhi 的模块按目标是否存在自动裁剪。
# ============================================================
if(NOT ANDROID AND MYCRAFT_BUILD_TESTS AND MYCRAFT_BUILD_UNIT_TESTS)
    add_subdirectory(tests)
endif()