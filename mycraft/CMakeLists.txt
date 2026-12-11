# ============================================================
# mc-ecs：实体存储（纯头文件，不依赖任何其它引擎目标）
# 只提供 ECSEntityId 与 ECSEntityStore<EntityT> 模板，不认识任何组件。
# ============================================================
# ============================================================
# 旧引擎（R7 删除）：只有构建游戏时才存在。
# 它要 assimp / glm / glad / SDL3_image / SDL3_net，把它们全挂在游戏开关下面，
# 引擎自己（mce-*）才能在没有任何图形 SDK 的机器上构建。
# ============================================================
if(MYCRAFT_BUILD_LEGACY_CLIENT)
add_library(mc-ecs INTERFACE)
target_include_directories(mc-ecs INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

# ============================================================
# mc-core：日志 / 平台 / 配置
# ============================================================
add_library(mc-core STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tool/Log.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tool/Platform.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tool/FileTool.cpp
)
target_link_libraries(mc-core 
    PUBLIC SDL3::SDL3
    PRIVATE project_options project_sanitizer
)
target_include_directories(mc-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

# 桌面端：iconv 曾经是"SDL3 的底层依赖"的防御性链接，但 SDL3 端口自身并不依赖它，
# 引擎源码也没有任何 iconv 调用。0.5.0 起不再强制找 libiconv，免得为了一个符号都
# 用不到的库去构建整个 GNU libiconv；系统里恰好有就链上，没有也不影响。
if(NOT ANDROID)
    find_package(Iconv QUIET)
    if(Iconv_FOUND)
        target_link_libraries(mc-core PUBLIC Iconv::Iconv)
    endif()
endif()

# Android 端：NDK bionic 不提供标准 iconv 符号
# SDL3 预编译库若依赖系统 iconv 会链接失败，此处的定义仅影响用户侧头文件，
# 真正的图标问题需通过 minSdk 或 vcpkg overlay 在更高层处理
if(ANDROID)
    target_compile_definitions(mc-core PUBLIC SDL_ICONV=1)
endif()

# ============================================================
# mc-net：网络（依赖 core）
# ============================================================
add_library(mc-net STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tool/NetworkChannel.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tool/NetworkServer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tool/MemoryTransport.cpp
)
target_link_libraries(mc-net
    PUBLIC mc-core SDL3_net::SDL3_net
    PRIVATE project_options project_sanitizer
)
target_include_directories(mc-net PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

# =============================================================
# mc-client：窗口 / 输入 / 渲染 / ImGui
# =============================================================
add_library(mc-client STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine.cpp
    
    # Tool
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tool/Window.cpp
    
    # Service
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/WindowService.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/AssetService.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/InputService.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/OpenGLRenderService.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/VulkanRenderService.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/service/VMAImpl.cpp
    
    # Client (渲染大脑)
    ${CMAKE_CURRENT_SOURCE_DIR}/src/client/SceneRenderer.cpp
    
    # ImGui
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui_draw.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui_tables.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui_widgets.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends/imgui_impl_sdl3.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends/imgui_impl_opengl3.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends/imgui_impl_vulkan.cpp
)
target_link_libraries(mc-client
    PUBLIC
        mc-core
        mc-net
        SDL3::SDL3
        $<IF:$<TARGET_EXISTS:SDL3_image::SDL3_image-shared>,SDL3_image::SDL3_image-shared,SDL3_image::SDL3_image-static>
        glad::glad
        glm::glm
        volk::volk
        ${MYCRAFT_VULKAN_LOADER}
        GPUOpen::VulkanMemoryAllocator
    PRIVATE
        assimp::assimp
        nlohmann_json::nlohmann_json
        project_options
        project_sanitizer
)

# 专门针对 Android 的 ImGui 渲染后端与 OpenGL ES 链接
if(ANDROID)
    # 强制 ImGui 走 OpenGL ES 3.0 渲染路径
    target_compile_definitions(mc-client PRIVATE
        IMGUI_IMPL_OPENGL_ES3
        GL_GLEXT_PROTOTYPES
    )
    # GLES 3.0 核心符号（glGenSamplers / glBindSampler / glBindVertexArray 等）
    # 由 libGLESv3.so 导出，而非 libGLESv2.so
    target_link_libraries(mc-client PRIVATE GLESv3)
endif()

target_include_directories(mc-client PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends
)

# ASan 运行时拷贝
if(DEFINED ASAN_DLL_FILE AND NOT ANDROID)
    add_custom_command(TARGET mc-client POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ASAN_DLL_FILE}"
            "$<TARGET_FILE_DIR:mc-client>/"
        COMMENT "Copying ASan runtime DLL to mc-client"
    )
endif()
endif()

# ============================================================
# 新引擎（v0.5.0 重写）：按模块拆成多个静态库
#
# 为什么拆：静态库的链接单位是 .obj，`createDevice` 的 switch 同时引用两个后端工厂，
# 所以哪怕只想要 OpenGL，Vulkan 的 .obj（连带 volk/VMA）也会被整份拉进来。
# 拆成独立 target 之后，"不链 = 不存在"，不需要在代码里写 #if。
#
# 默认值：所有可选模块 OFF。新消费者什么都不配，得到的就是最小内核 mce-core。
# 本仓库（游戏侧）在根 CMakeLists.txt 里按需打开。
#
# 命名：暂时用 mce- 前缀，避免和仍在服役的旧引擎 mc-core / mc-net / mc-client 撞名；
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
# 之前只挂给 mce-core，结果两个 RHI 后端的日志全被编译成了空操作。
add_compile_definitions(${MC_DETAIL_LOG_DEFS})

# ---- 引擎版本：唯一真相在这里 ----
# 版本号只写一次。C++ 侧通过 MYCRAFT_ENGINE_VERSION 宏读取（core.hpp 的
# kEngineVersion），代码里不再出现任何字面量——改版本只动这一处。
# 三段分开定义是为了 Vulkan 的 VK_MAKE_VERSION()，它要的是整数。
set(MYCRAFT_ENGINE_VERSION "0.5.0")
set(MYCRAFT_ENGINE_VERSION_MAJOR 0)
set(MYCRAFT_ENGINE_VERSION_MINOR 5)
set(MYCRAFT_ENGINE_VERSION_PATCH 0)

# ---- mce-core：日志 / 文件 / 平台 / 时钟 / 生命周期（永远存在）----
add_library(mce-core STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/init.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/log.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/file.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/clock.cpp
)
target_include_directories(mce-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mce-core
    PUBLIC SDL3::SDL3
           glm::glm
    PRIVATE project_options project_sanitizer
)
target_compile_definitions(mce-core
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

# ---- mce-data：方块 / 物品 / 语言表 ----# 只依赖 core 与 nlohmann/json。解析、校验、诊断全在这里，不碰窗口与图形，
# 所以服务端和 --validate-data 这类纯命令行工具都能直接用。
add_library(mce-data STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/data_loader.cpp)
target_link_libraries(mce-data
    PUBLIC mce-core
    PRIVATE nlohmann_json::nlohmann_json project_options project_sanitizer
)
target_compile_definitions(mce-data PUBLIC MC_ENABLE_DATA=1)

# ---- mce-net：传输层（TCP + 长度前缀分帧）----
# 只搬传输，不含协议：握手、版本号、消息类型都是游戏的语义，留在游戏侧。
if(MC_ENABLE_NET)
    add_library(mce-net STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/net.cpp)
    target_link_libraries(mce-net
        PUBLIC mce-core SDL3_net::SDL3_net
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mce-net PUBLIC MC_ENABLE_NET=1)
endif()

# ---- mce-window：窗口、事件、输入 ----
if(MC_ENABLE_WINDOW)
    add_library(mce-window STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/window.cpp)
    target_link_libraries(mce-window
        PUBLIC mce-core
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mce-window PUBLIC MC_ENABLE_WINDOW=1)
endif()

# ---- mce-imgui：ImGui 平台层（事件 + NewFrame，不含渲染后端）----
if(MC_ENABLE_IMGUI)
    add_library(mce-imgui STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/imgui.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui_draw.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui_tables.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui_widgets.cpp
        # std::string 版的 InputText：UI 里不再有 char[128]，输入框全靠它。
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/misc/cpp/imgui_stdlib.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends/imgui_impl_sdl3.cpp
    )
    target_include_directories(mce-imgui PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/misc/cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends
    )
    target_link_libraries(mce-imgui
        PUBLIC mce-window
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mce-imgui PUBLIC MC_ENABLE_IMGUI=1)
endif()

# ---- mce-rhi-impl：接口 / 句柄池 / 设备分发（不含具体后端）----
# 这一层是"实现"，不是用户入口。用户入口是下面的聚合目标 mce-rhi。
if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
    add_library(mce-rhi-impl STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/rhi.cpp)
    target_link_libraries(mce-rhi-impl
        PUBLIC mce-window
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mce-rhi-impl PUBLIC MC_ENABLE_RHI=1)
endif()

if(MC_ENABLE_RHI_GL)
    add_library(mce-rhi-gl STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/backend_opengl.cpp)
    target_link_libraries(mce-rhi-gl
        PUBLIC mce-rhi-impl
        PRIVATE glad::glad project_options project_sanitizer
    )
    target_compile_definitions(mce-rhi-gl PUBLIC MC_ENABLE_RHI_GL=1)
endif()

if(MC_ENABLE_RHI_VK)
    add_library(mce-rhi-vk STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/backend_vulkan.cpp
        # VMA 的实现体必须单独占一个 TU（见文件头注释）
        ${CMAKE_CURRENT_SOURCE_DIR}/src/vma_impl.cpp
    )
    target_link_libraries(mce-rhi-vk
        PUBLIC mce-rhi-impl
        PRIVATE
            volk::volk
            ${MYCRAFT_VULKAN_LOADER}
            GPUOpen::VulkanMemoryAllocator
            project_options
            project_sanitizer
    )
    target_compile_definitions(mce-rhi-vk PUBLIC MC_ENABLE_RHI_VK=1)
endif()

# ---- mce-rhi：用户入口，装所有已启用的后端 ----
# 任何时候链 mce-rhi 就能拿到"当前构建里能用的全部后端"，不需要再记得链
# mce-rhi-gl / mce-rhi-vk —— 忘了链就会在链接期报 createOpenGLDevice 未定义，
# 那种错误和"后端没编进来"长得一样，很难查。
# 两个后端 target 本身仍然是公开的：想只拿某一个后端的实现（例如写后端自测）
# 可以直接链 mce-rhi-gl / mce-rhi-vk。
#
# WHOLE_ARCHIVE 是必需的：后端靠静态初始化往注册表里登记，而静态库里没有别处
# 引用的 .obj 在普通链接下会被整个丢掉，登记就不会发生（症状是"后端明明链了，
# createDevice 却说不存在"）。
if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
    add_library(mce-rhi INTERFACE)
    target_link_libraries(mce-rhi INTERFACE mce-rhi-impl)
    if(MC_ENABLE_RHI_GL)
        target_link_libraries(mce-rhi INTERFACE "$<LINK_LIBRARY:WHOLE_ARCHIVE,mce-rhi-gl>")
    endif()
    if(MC_ENABLE_RHI_VK)
        target_link_libraries(mce-rhi INTERFACE "$<LINK_LIBRARY:WHOLE_ARCHIVE,mce-rhi-vk>")
    endif()
endif()

# ---- mce-ui：ImGui 的渲染后端（把 draw data 翻译成场景层 packet）----
# 单独一个 target 而不是塞进 mce-imgui：平台层（事件 + NewFrame）不应该被 RHI 拖下水，
# "只在有图形后端的构建里才存在"这件事由这里的条件决定。
if(MC_ENABLE_IMGUI AND (MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK))
    add_library(mce-ui STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/imgui_renderer.cpp)
    target_link_libraries(mce-ui
        PUBLIC mce-imgui mce-rhi
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mce-ui PUBLIC MC_ENABLE_UI=1)
endif()

# ---- mce-asset：贴图与着色器的加载（PNG -> 数组贴图、按后端挑 SPIR-V 变体）----
if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
    add_library(mce-asset STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/asset.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gltf.cpp
    )
    target_link_libraries(mce-asset
        PUBLIC mce-rhi SDL3_image::SDL3_image
        # glTF 的 JSON 解析用 nlohmann；它是 PRIVATE——消费方不需要看见这条依赖。
        PRIVATE nlohmann_json::nlohmann_json project_options project_sanitizer
    )
    target_compile_definitions(mce-asset PUBLIC MC_ENABLE_ASSET=1)
endif()

# ---- 聚合目标 ----
# mc：本仓库用的全集（业务层链这一个就够）；mc-headless：无窗口/无图形的最小组合，
# 它同时是一份可编译的断言——core 里一旦混进窗口依赖，它就编不过。
add_library(mc INTERFACE)
target_link_libraries(mc INTERFACE mce-core mce-data)
if(MC_ENABLE_NET)
    target_link_libraries(mc INTERFACE mce-net)
endif()

add_library(mc-headless INTERFACE)
target_link_libraries(mc-headless INTERFACE mce-core mce-data)

if(MC_ENABLE_WINDOW)
    target_link_libraries(mc INTERFACE mce-window)
endif()
if(MC_ENABLE_IMGUI)
    target_link_libraries(mc INTERFACE mce-imgui)
endif()
if(MC_ENABLE_IMGUI AND (MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK))
    target_link_libraries(mc INTERFACE mce-ui)
endif()
if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
    # mce-rhi 已经把两个后端装进去了，这里不用再挨个列。
    target_link_libraries(mc INTERFACE mce-rhi mce-asset)
endif()

# ============================================================
# mc-smoke：RHI 冒烟测试（不参与游戏发布，只是"新引擎长什么样"的可运行样本）
# 桌面端才有窗口与 GL 上下文，Android 上不构建。
# ============================================================
if(NOT ANDROID AND MYCRAFT_BUILD_TESTS)
    add_executable(mc-smoke ${CMAKE_CURRENT_SOURCE_DIR}/tests/smoke_rhi.cpp)
    # project_options / project_sanitizer 要和其它可执行文件保持一致，否则冒烟的
    # 编译选项（/W4、/utf-8、优化级别）与 ASan 插桩都会和引擎库不一样。
    target_link_libraries(mc-smoke PRIVATE mc project_options project_sanitizer)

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
# 依赖 mce-asset / mce-rhi 的模块按目标是否存在自动裁剪。
# ============================================================
if(NOT ANDROID AND MYCRAFT_BUILD_TESTS AND MYCRAFT_BUILD_UNIT_TESTS)
    add_subdirectory(tests)
endif()
