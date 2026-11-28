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
# mc：v0.5.0 重写的新引擎静态库
# 与旧的 mc-core / mc-net / mc-client 并存，逐模块替换，切换完成后整体删除旧目标。
# 当前包含 R1（error/log/file/platform/clock/init）与 R2（window/input/imgui 平台层）。
# ============================================================
add_library(mc STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/init.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/log.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/file.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/clock.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/window.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/imgui.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/rhi.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend_opengl.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backend_vulkan.cpp
    # VMA 的实现体必须单独占一个 TU（见文件头注释）
    ${CMAKE_CURRENT_SOURCE_DIR}/src/vma_impl.cpp

    # ImGui 平台层（R2 只需要核心 + SDL3 后端）
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui_draw.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui_tables.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/imgui_widgets.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends/imgui_impl_sdl3.cpp
)

target_include_directories(mc PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/imgui/backends
)

target_link_libraries(mc
    PUBLIC SDL3::SDL3
    PRIVATE
        glad::glad
        volk::volk
        Vulkan::Vulkan
        GPUOpen::VulkanMemoryAllocator
        project_options
        project_sanitizer
)

# ============================================================
# mc-smoke：RHI 冒烟测试（不参与游戏发布，只是"新引擎长什么样"的可运行样本）
# 桌面端才有窗口与 GL 上下文，Android 上不构建。
# ============================================================
if(NOT ANDROID)
    add_executable(mc-smoke ${CMAKE_CURRENT_SOURCE_DIR}/tests/smoke_rhi.cpp)
    target_link_libraries(mc-smoke PRIVATE mc)
endif()