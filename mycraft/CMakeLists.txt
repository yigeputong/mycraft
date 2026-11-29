# ============================================================
# mc-ecs：实体存储（纯头文件，不依赖任何其它引擎目标）
# 只提供 EntityId 与 EntityStore<EntityT> 模板，不认识任何组件。
# ============================================================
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

# 桌面端：iconv 是 SDL3 的底层依赖，在引擎层消化
# 通过 PUBLIC 传播给所有使用方（mc-net / mc-client / game-server / mycraft），业务层无需感知
if(NOT ANDROID)
    find_package(Iconv REQUIRED)
    target_link_libraries(mc-core PUBLIC Iconv::Iconv)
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
        Vulkan::Vulkan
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
    PRIVATE project_options project_sanitizer
)
target_compile_definitions(mce-core
    PUBLIC MC_ENABLE_CORE=1
    PRIVATE ${MC_DETAIL_LOG_DEFS}
)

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
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends/imgui_impl_sdl3.cpp
    )
    target_include_directories(mce-imgui PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends
    )
    target_link_libraries(mce-imgui
        PUBLIC mce-window
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mce-imgui PUBLIC MC_ENABLE_IMGUI=1)
endif()

# ---- mce-rhi：接口 / 句柄池 / 设备分发（不含具体后端）----
if(MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK)
    add_library(mce-rhi STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/rhi.cpp)
    target_link_libraries(mce-rhi
        PUBLIC mce-window
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mce-rhi PUBLIC MC_ENABLE_RHI=1)

    # 这两个宏必须也加到 mce-rhi 上：rhi.cpp 的分发表要用它们决定编进哪个 case。
    # 只挂在后端 target 上不行——后端是 mce-rhi 的消费者，不是它的依赖。
    if(MC_ENABLE_RHI_GL)
        target_compile_definitions(mce-rhi PUBLIC MC_ENABLE_RHI_GL=1)
    endif()
    if(MC_ENABLE_RHI_VK)
        target_compile_definitions(mce-rhi PUBLIC MC_ENABLE_RHI_VK=1)
    endif()
endif()

if(MC_ENABLE_RHI_GL)
    add_library(mce-rhi-gl STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/backend_opengl.cpp)
    target_link_libraries(mce-rhi-gl
        PUBLIC mce-rhi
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
        PUBLIC mce-rhi
        PRIVATE
            volk::volk
            Vulkan::Vulkan
            GPUOpen::VulkanMemoryAllocator
            project_options
            project_sanitizer
    )
    target_compile_definitions(mce-rhi-vk PUBLIC MC_ENABLE_RHI_VK=1)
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
    add_library(mce-asset STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/asset.cpp)
    target_link_libraries(mce-asset
        PUBLIC mce-rhi SDL3_image::SDL3_image
        PRIVATE project_options project_sanitizer
    )
    target_compile_definitions(mce-asset PUBLIC MC_ENABLE_ASSET=1)
endif()

# ---- 聚合目标 ----
# mc：本仓库用的全集（业务层链这一个就够）；mc-headless：无窗口/无图形的最小组合，
# 它同时是一份可编译的断言——core 里一旦混进窗口依赖，它就编不过。
add_library(mc INTERFACE)
target_link_libraries(mc INTERFACE mce-core)

add_library(mc-headless INTERFACE)
target_link_libraries(mc-headless INTERFACE mce-core)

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
    target_link_libraries(mc INTERFACE mce-rhi mce-asset)
endif()
if(MC_ENABLE_RHI_GL)
    target_link_libraries(mc INTERFACE mce-rhi-gl)
endif()
if(MC_ENABLE_RHI_VK)
    target_link_libraries(mc INTERFACE mce-rhi-vk)
endif()

# ============================================================
# mc-smoke：RHI 冒烟测试（不参与游戏发布，只是"新引擎长什么样"的可运行样本）
# 桌面端才有窗口与 GL 上下文，Android 上不构建。
# ============================================================
if(NOT ANDROID)
    add_executable(mc-smoke ${CMAKE_CURRENT_SOURCE_DIR}/tests/smoke_rhi.cpp)
    target_link_libraries(mc-smoke PRIVATE mc)

    # ---- 冒烟测试的着色器：同一份源码，出 Vulkan / OpenGL 两套 SPIR-V ----
    # 不用根目录的 add_glsl_shader()：那个是给游戏资源目录（assets/shaders）用的，
    # 产物位置和游戏绑定，测试要自己一份放可执行文件旁边。
    if(GLSLC_EXECUTABLE)
        set(MCE_SMOKE_SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/smoke_shaders)
        set(MCE_SMOKE_SHADER_OUTPUTS "")

        foreach(SHADER quad.vert quad.frag inst.vert inst.frag cube.vert cube.frag ui.vert ui.frag)
            set(SHADER_SRC ${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/${SHADER})
            foreach(VARIANT vk gl)
                if(VARIANT STREQUAL "vk")
                    set(GLSLC_FLAGS --target-env=vulkan1.2)
                else()
                    set(GLSLC_FLAGS --target-env=opengl4.5 -DUSE_OPENGL)
                endif()
                set(SHADER_OUT ${MCE_SMOKE_SHADER_DIR}/${SHADER}.${VARIANT}.spv)
                add_custom_command(
                    OUTPUT ${SHADER_OUT}
                    COMMAND ${CMAKE_COMMAND} -E make_directory ${MCE_SMOKE_SHADER_DIR}
                    COMMAND ${GLSLC_EXECUTABLE} ${GLSLC_FLAGS} ${SHADER_SRC} -o ${SHADER_OUT}
                    DEPENDS ${SHADER_SRC}
                    COMMENT "glslc ${SHADER} -> ${VARIANT}.spv"
                    VERBATIM
                )
                list(APPEND MCE_SMOKE_SHADER_OUTPUTS ${SHADER_OUT})
            endforeach()
        endforeach()

        add_custom_target(mc-smoke-shaders DEPENDS ${MCE_SMOKE_SHADER_OUTPUTS})
        add_dependencies(mc-smoke mc-smoke-shaders)
        add_custom_command(TARGET mc-smoke POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${MCE_SMOKE_SHADER_DIR}
                $<TARGET_FILE_DIR:mc-smoke>/assets/shaders
            COMMENT "Copying smoke shaders next to mc-smoke"
        )
    else()
        message(WARNING "glslc 未找到：mc-smoke 加载不到着色器，绘制用例会被跳过")
    endif()
endif()