# ============================================================
# 旧引擎客户端相关目标（game-server / mycraft / mycraft-server / 旧 GLSL）
# 只在 MYCRAFT_BUILD_LEGACY_CLIENT=ON 时构建。新客户端 mycraft-next 不依赖它们。
# ============================================================
if(MYCRAFT_BUILD_LEGACY_CLIENT)
# ============================================================
# game-server 静态库 (桌面和安卓都需要)
# ============================================================
add_library(game-server STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/server.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/server/WorldGenerator.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/server/WorldSave.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/server/DensityFunctionJson.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core/LightEngine.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tool/SelfTest.cpp
)
target_include_directories(game-server PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(game-server 
    PUBLIC mc-core mc-net mc-ecs mce-data
    PRIVATE nlohmann_json::nlohmann_json project_options project_sanitizer
)

# ============================================================
# 客户端
# ============================================================
# ★ 把要编译的源文件提出来
set(CLIENT_SRCS
    ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Game.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/client/MeshManager.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/client/TextureArray.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/client/ClientWorld.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/client/ClientUI.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/client/LODManager.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/client/MeshBuilderUtils.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/client/ModelLoader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/client/RenderSystem.cpp
)
endif()  # MYCRAFT_BUILD_LEGACY_CLIENT（game-server 与旧客户端源）

# ============================================================
# 客户端（旧 mycraft 只在 MYCRAFT_BUILD_LEGACY_CLIENT=ON 时构建）
# ============================================================
if(ANDROID)
    if(MYCRAFT_BUILD_LEGACY_CLIENT)
        # Android 平台：编译成动态库，名字叫 main
        add_library(main SHARED ${CLIENT_SRCS})
        target_include_directories(main PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        
        # 安卓下没有 SDL3::SDL3main 这个 Target，直接链接 SDL3::SDL3 即可。
        # 安卓的入口点是通过 Java 层的 SDLActivity 调用 JNI 处理的。
        target_link_libraries(main PRIVATE 
            game-server mc-client project_options project_sanitizer 
            SDL3::SDL3 GLESv3
        )
        target_compile_definitions(main PRIVATE MYCRAFT_VERSION="${PROJECT_VERSION}")
    endif()
else()
    # 桌面平台：旧客户端保持原样编译成 exe
    if(MYCRAFT_BUILD_LEGACY_CLIENT)
        add_executable(mycraft ${CLIENT_SRCS})
        target_include_directories(mycraft PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(mycraft PRIVATE game-server mc-client mce-data project_options project_sanitizer)
        target_compile_definitions(mycraft PRIVATE MYCRAFT_VERSION="${PROJECT_VERSION}")

        # 桌面端的 ASan 运行时拷贝
        if(DEFINED ASAN_DLL_FILE)
            add_custom_command(TARGET mycraft POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${ASAN_DLL_FILE}"
                    "$<TARGET_FILE_DIR:mycraft>/"
                COMMENT "Copying ASan runtime DLL to mycraft"
            )
        endif()
    endif()

    # ============================================================
    # R7-1：新引擎客户端骨架
    # ============================================================
    # 与 mycraft 并存：老的继续按旧引擎跑，新的按 pass 逐步接上功能，
    # 直到 R7-4 把老入口删掉。这里只链 mc（新引擎聚合目标），
    # 不碰旧引擎的 mc-client / game-server——"新客户端不依赖旧引擎"
    # 这条约束因此是可编译验证的。
    if(MC_ENABLE_IMGUI AND (MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK))
        add_executable(mycraft-next
            ${CMAKE_CURRENT_SOURCE_DIR}/src/app.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/Ui.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/entity/EntityWorld.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/entity/PigWorld.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/world/ChunkMesher.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/world/TerrainView.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/world/TerrainWorld.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/world/Sky.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/world/SkyRenderer.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/world/ModelRenderer.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/world/PlayerMesh.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/world/PlayerRenderer.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/world/LodRenderer.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/world/ItemDropRenderer.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/net/NetSession.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/world/Raycast.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/player/Player.cpp
            # 地形生成器：只依赖 mc + 数据层，已经不再碰旧引擎的日志与渲染。
            ${CMAKE_CURRENT_SOURCE_DIR}/src/server/WorldGenerator.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/server/DensityFunctionJson.cpp
        )
        target_include_directories(mycraft-next PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        # nlohmann_json 用来读写 level.json / settings.json——引擎的数据层把它当
        # PRIVATE 依赖，游戏侧要自己用就得显式链接。
        target_link_libraries(mycraft-next PRIVATE mc nlohmann_json::nlohmann_json
                                                 project_options project_sanitizer)
        target_compile_definitions(mycraft-next PRIVATE MYCRAFT_VERSION="${PROJECT_VERSION}")

        # 地形着色器：HLSL 源 → DXC → 后端产物，再接进 assets/shaders。
        set(MYCRAFT_NEXT_SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/next_shaders)
        include(${CMAKE_SOURCE_DIR}/mycraft/cmake/MyCraftShaders.cmake)
        mc_add_shaders(mycraft-next
            SOURCES
                shaders/terrain.vert.hlsl
                shaders/terrain.frag.hlsl
    shaders/water.frag.hlsl
    shaders/sky.vert.hlsl
    shaders/sky.frag.hlsl
    shaders/model.vert.hlsl
    shaders/model.frag.hlsl
    shaders/lod.vert.hlsl
    shaders/lod.frag.hlsl
            OUTPUT_DIR ${MYCRAFT_NEXT_SHADER_DIR}
        )
        add_custom_command(TARGET mycraft-next POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${MYCRAFT_NEXT_SHADER_DIR}
                $<TARGET_FILE_DIR:mycraft-next>/assets/shaders
            COMMENT "Copying next-client shaders next to mycraft-next"
        )
        # 语言表/方块数据/贴图也必须跟着走：只编 mycraft-next 时（copy_assets 挂在
        # 旧 mycraft 目标上）玩家会看到原始 key 与缺失的方块定义。
        add_custom_command(TARGET mycraft-next POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${CMAKE_CURRENT_SOURCE_DIR}/assets
                $<TARGET_FILE_DIR:mycraft-next>/assets
            COMMENT "Copying game assets next to mycraft-next"
        )
        set_property(TARGET mycraft-next APPEND PROPERTY LINK_DEPENDS ${mycraft-next_SHADER_OUTPUTS})
    endif()

    # 桌面端专用的独立服务端（旧引擎服务端）
    if(MYCRAFT_BUILD_LEGACY_CLIENT)
    add_executable(mycraft-server ${CMAKE_CURRENT_SOURCE_DIR}/src/serverMain.cpp)
    target_include_directories(mycraft-server PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mycraft-server PRIVATE game-server project_options project_sanitizer)
    # CRT 链接：必须随配置切换。
    # 项目与 vcpkg 都用动态 CRT（CMAKE_MSVC_RUNTIME_LIBRARY = MultiThreaded$<$<CONFIG:Debug>:Debug>DLL），
    # 即 Debug = /MDd、Release = /MD。若在这里写死 release 的 ucrt.lib / msvcrt.lib，
    # Debug 配置引用 _malloc_dbg / _free_dbg / _calloc_dbg / _CrtDbgReport（ucrtbased.dll）时会全部未定义。
    target_link_libraries(mycraft-server PRIVATE
        "$<$<CONFIG:Debug>:ucrtd.lib;msvcrtd.lib>"
        "$<$<NOT:$<CONFIG:Debug>>:ucrt.lib;msvcrt.lib>"
        oldnames.lib
    )
    endif()
endif()

# ============================================================
# Shader 编译（旧客户端专用）
# ============================================================
if(MYCRAFT_BUILD_LEGACY_CLIENT)
add_glsl_shader(shader_mesh   mesh)
add_glsl_shader(shader_sky    sky)
add_glsl_shader(shader_post   post)
add_glsl_shader(shader_entity entity)
add_glsl_shader(shader_water  water)

# 如果是安卓，main 依赖 shader；如果是桌面，mycraft 依赖 shader
if(ANDROID)
    add_dependencies(main shader_mesh shader_sky shader_post shader_entity shader_water)
else()
    add_dependencies(mycraft shader_mesh shader_sky shader_post shader_entity shader_water)
    
    # assets 位于 mycraft/ 业务层目录，用 PROJECT_SOURCE_DIR 显式定位
    # 桌面端的 assets 同步（Android 不需要，因为 Gradle 会自动打进 apk）
    add_custom_target(copy_assets ALL
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${PROJECT_SOURCE_DIR}/mycraft-game/assets
            $<TARGET_FILE_DIR:mycraft>/assets
        COMMENT "Copying assets to output directory"
    )
    add_dependencies(copy_assets mycraft)
endif()
endif()  # MYCRAFT_BUILD_LEGACY_CLIENT（旧 GLSL 着色器与 copy_assets）

# ============================================================
# 世界覆盖层单元测试（doctest + CTest）
# ============================================================
# 只编 TerrainWorld 和它依赖的生成器，不拖旧客户端；数据直接读 mycraft-game/assets。
# 新客户端本身就是我的世界编辑层，方块持久化的契约值得每个改动跑一遍。
if(NOT ANDROID AND MYCRAFT_BUILD_TESTS AND MYCRAFT_BUILD_UNIT_TESTS)
    find_package(doctest CONFIG REQUIRED)
    add_executable(mc-test-world
        tests/world_tests.cpp
        src/world/TerrainWorld.cpp
        src/server/WorldGenerator.cpp
        src/server/DensityFunctionJson.cpp
    )
    target_include_directories(mc-test-world PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-world PRIVATE
        mc doctest::doctest nlohmann_json::nlohmann_json project_options project_sanitizer
    )
    target_compile_definitions(mc-test-world PRIVATE
        MC_GAME_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
    )
    add_test(NAME world COMMAND mc-test-world)

    # 实体层：掉落物的物理与拾取。只依赖 TerrainWorld 的方块查询，不碰 GPU。
    add_executable(mc-test-entity
        tests/entity_tests.cpp
        src/entity/EntityWorld.cpp
        src/world/TerrainWorld.cpp
        src/server/WorldGenerator.cpp
        src/server/DensityFunctionJson.cpp
    )
    target_include_directories(mc-test-entity PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-entity PRIVATE
        mc doctest::doctest nlohmann_json::nlohmann_json project_options project_sanitizer
    )
    target_compile_definitions(mc-test-entity PRIVATE
        MC_GAME_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
    )
    add_test(NAME entity COMMAND mc-test-entity)

    # 天空：昼夜循环的纯 CPU 公式（与着色器同源，不碰 GPU）。
    add_executable(mc-test-sky
        tests/sky_tests.cpp
        src/world/Sky.cpp
    )
    target_include_directories(mc-test-sky PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-sky PRIVATE
        mc doctest::doctest project_options project_sanitizer
    )
    add_test(NAME sky COMMAND mc-test-sky)

    # 猪：AI 状态机 + 重力/碰撞，纯 CPU，只依赖 TerrainWorld 的方块查询。
    add_executable(mc-test-pig
        tests/pig_tests.cpp
        src/entity/PigWorld.cpp
        src/world/TerrainWorld.cpp
        src/server/WorldGenerator.cpp
        src/server/DensityFunctionJson.cpp
    )
    target_include_directories(mc-test-pig PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-pig PRIVATE
        mc doctest::doctest nlohmann_json::nlohmann_json project_options project_sanitizer
    )
    target_compile_definitions(mc-test-pig PRIVATE
        MC_GAME_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
    )
    add_test(NAME pig COMMAND mc-test-pig)

    # 玩家盒体：皮肤 UV 与模型尺寸（纯 CPU）。
    add_executable(mc-test-player
        tests/player_tests.cpp
        src/world/PlayerMesh.cpp
    )
    target_include_directories(mc-test-player PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-player PRIVATE
        mc doctest::doctest project_options project_sanitizer
    )
    add_test(NAME player COMMAND mc-test-player)

    # 联机协议：编解码往返 + 截断输入必须安全拒绝（不碰 socket）。
    add_executable(mc-test-net
        tests/net_tests.cpp
    )
    target_include_directories(mc-test-net PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-net PRIVATE
        mc doctest::doctest project_options project_sanitizer
    )
    add_test(NAME net COMMAND mc-test-net)

    # LOD 规划：环带/单元宽度/负坐标枚举（纯 CPU，不需要设备）。
    add_executable(mc-test-lod
        tests/lod_tests.cpp
    )
    target_include_directories(mc-test-lod PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-lod PRIVATE
        doctest::doctest project_options project_sanitizer
    )
    add_test(NAME lod COMMAND mc-test-lod)
endif()
