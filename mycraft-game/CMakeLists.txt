# ============================================================
# mycraft-game：新引擎客户端（mycraft）与单元测试
#
# 旧引擎客户端（game-server / mycraft / mycraft-server / 旧 GLSL）已在
# 0.5.0 删除；这里只保留新引擎的客户端与按模块拆分的 CTest 目标。
# ============================================================

    # ============================================================
    # R7-1：新引擎客户端骨架
    # ============================================================
    # 与 mycraft 并存：老的继续按旧引擎跑，新的按 pass 逐步接上功能，
    # 直到 R7-4 把老入口删掉。这里只链 mc（新引擎聚合目标），
    # 不碰旧引擎的 mc-client / game-server——"新客户端不依赖旧引擎"
    # 这条约束因此是可编译验证的。
    if(MC_ENABLE_IMGUI AND (MC_ENABLE_RHI_GL OR MC_ENABLE_RHI_VK))
        add_executable(mycraft
            ${CMAKE_CURRENT_SOURCE_DIR}/src/clientMain.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/client/MyCraftClient.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/client/Renderer.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/client/Ui.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/client/Input.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/client/Session.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/client/Level.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/client/LocalPlayer.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/client/Replication.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/client/ScreenStack.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/client/FrameProfiler.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/app/AppSettings.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/app/AppOptions.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/app/IconSheet.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/app/WorldStore.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/app/Pigs.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/app/WorldSession.cpp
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
        target_include_directories(mycraft PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        set_target_properties(mycraft PROPERTIES OUTPUT_NAME MyCraftGame)
        # nlohmann_json 用来读写 level.json / settings.json——引擎的数据层把它当
        # PRIVATE 依赖，游戏侧要自己用就得显式链接。
        target_link_libraries(mycraft PRIVATE mc-runtime nlohmann_json::nlohmann_json
                                                 project_options project_sanitizer)
        target_compile_definitions(mycraft PRIVATE MYCRAFT_VERSION="${PROJECT_VERSION}")
        # 25 个 TU，本轮 PCH 收益的主要来源。
        mc_enable_pch(mycraft)

        # 地形着色器：HLSL 源 → DXC → 后端产物，再接进 assets/shaders。
        set(MYCRAFT_NEXT_SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/next_shaders)
        include(${CMAKE_SOURCE_DIR}/mycraft/cmake/MyCraftShaders.cmake)
        mc_add_shaders(mycraft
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
                # ImGui 渲染器固定加载 ui.vert/ui.frag；源码和冒烟测试共用，
                # 但客户端必须自己生成，否则只构建 mycraft 时运行目录缺这两份。
                ${CMAKE_SOURCE_DIR}/mycraft/tests/shaders/ui.vert.hlsl
                ${CMAKE_SOURCE_DIR}/mycraft/tests/shaders/ui.frag.hlsl
            OUTPUT_DIR ${MYCRAFT_NEXT_SHADER_DIR}
        )
        add_custom_command(TARGET mycraft POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${MYCRAFT_NEXT_SHADER_DIR}
                $<TARGET_FILE_DIR:mycraft>/assets/shaders
            COMMENT "Copying client shaders next to mycraft"
        )
        # 其余资产（语言表/方块数据/贴图等）由下方共享的 mc-game-assets 目标
        # 在链接前统一复制；只编 mycraft 或只编 mycraft-server 时同样会触发。
        set_property(TARGET mycraft APPEND PROPERTY LINK_DEPENDS ${mycraft_SHADER_OUTPUTS})
    endif()

# ============================================================
# 世界覆盖层单元测试（doctest + CTest）
# ============================================================
# 只编 TerrainWorld 和它依赖的生成器，不拖旧客户端；数据直接读 mycraft-game/assets。
# 新客户端本身就是我的世界编辑层，方块持久化的契约值得每个改动跑一遍。
if(NOT ANDROID AND MYCRAFT_BUILD_TESTS AND MYCRAFT_BUILD_UNIT_TESTS)
    # 发行版 doctest 只有头文件（见 mycraft/tests/CMakeLists.txt 的同款处理）。
if(NOT TARGET doctest::doctest)
    find_package(doctest CONFIG QUIET)
endif()
if(NOT TARGET doctest::doctest)
    find_path(DOCTEST_INCLUDE_DIR doctest/doctest.h REQUIRED)
    add_library(doctest::doctest INTERFACE IMPORTED)
    set_target_properties(doctest::doctest PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${DOCTEST_INCLUDE_DIR}")
endif()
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
    mc_enable_pch(mc-test-world)
    add_test(NAME world COMMAND mc-test-world)

    add_executable(mc-test-terrain-generation
        tests/terrain_generation_tests.cpp
        src/server/WorldGenerator.cpp
        src/server/DensityFunctionJson.cpp
    )
    target_include_directories(mc-test-terrain-generation PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-terrain-generation PRIVATE
        mc doctest::doctest nlohmann_json::nlohmann_json project_options project_sanitizer
    )
    target_compile_definitions(mc-test-terrain-generation PRIVATE
        MC_GAME_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
    )
    add_test(NAME terrain-generation COMMAND mc-test-terrain-generation)

    add_executable(mc-test-vanilla-density
        tests/vanilla_density_tests.cpp
        src/server/VanillaDensity.cpp
        src/server/VanillaNoise.cpp
        src/server/VanillaNormalNoise.cpp
    )
    target_include_directories(mc-test-vanilla-density PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_SOURCE_DIR}/mycraft/include)
    target_link_libraries(mc-test-vanilla-density PRIVATE doctest::doctest nlohmann_json::nlohmann_json project_options project_sanitizer)
    add_test(NAME vanilla-density COMMAND mc-test-vanilla-density)


    # 世界存档目录枚举：scanWorlds 与 deleteWorld 都依赖它，单独钉一条回归。
    add_executable(mc-test-world-store
        tests/world_store_tests.cpp
        src/app/WorldStore.cpp
    )
    target_include_directories(mc-test-world-store PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-world-store PRIVATE
        mc doctest::doctest nlohmann_json::nlohmann_json project_options project_sanitizer
    )
    add_test(NAME world-store COMMAND mc-test-world-store)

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
    mc_enable_pch(mc-test-entity)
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
    mc_enable_pch(mc-test-pig)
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

    # 客户端输入前端：键位匹配、按住状态、视角累计与命令生成（纯 CPU，不建窗口）。
    add_executable(mc-test-client-input
        tests/client_input_tests.cpp
        src/client/Input.cpp
    )
    target_include_directories(mc-test-client-input PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-client-input PRIVATE
        mc doctest::doctest project_options project_sanitizer
    )
    add_test(NAME client-input COMMAND mc-test-client-input)

    # 客户端会话状态：世界身份、待切换请求与三种落盘策略（用记录回调替代真实落盘，纯 CPU）。
    add_executable(mc-test-client-session
        tests/client_session_tests.cpp
        src/client/Session.cpp
    )
    target_include_directories(mc-test-client-session PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-client-session PRIVATE
        mc doctest::doctest project_options project_sanitizer
    )
    add_test(NAME client-session COMMAND mc-test-client-session)

    # 客户端顶层画面：默认值、四值切换与实例隔离（纯 CPU，不建窗口）。
    add_executable(mc-test-client-screen-stack
        tests/client_screen_stack_tests.cpp
        src/client/ScreenStack.cpp
    )
    target_include_directories(mc-test-client-screen-stack PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-client-screen-stack PRIVATE
        mc doctest::doctest project_options project_sanitizer
    )
    add_test(NAME client-screen-stack COMMAND mc-test-client-screen-stack)

    # 当前世界容器：三个容器的所有权、共同可见性与实例隔离（纯 CPU，不建窗口）。
    add_executable(mc-test-client-level
        tests/client_level_tests.cpp
        src/client/Level.cpp
        src/entity/EntityWorld.cpp
        src/entity/PigWorld.cpp
        src/world/TerrainWorld.cpp
        src/server/WorldGenerator.cpp
        src/server/DensityFunctionJson.cpp
    )
    target_include_directories(mc-test-client-level PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-client-level PRIVATE
        mc doctest::doctest nlohmann_json::nlohmann_json project_options project_sanitizer
    )
    add_test(NAME client-level COMMAND mc-test-client-level)

    # 本地玩家状态与一次性交互意向：默认值、窄访问、意向清理与实例隔离（纯 CPU，不建窗口）。
    add_executable(mc-test-client-local-player
        tests/client_local_player_tests.cpp
        src/client/LocalPlayer.cpp
    )
    target_include_directories(mc-test-client-local-player PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-client-local-player PRIVATE
        mc doctest::doctest project_options project_sanitizer
    )
    add_test(NAME client-local-player COMMAND mc-test-client-local-player)

    # 联机副本与待确认账本：默认值、窄访问、账本读写与实例隔离（纯 CPU，不建窗口）。
    add_executable(mc-test-client-replication
        tests/client_replication_tests.cpp
        src/client/Replication.cpp
    )
    target_include_directories(mc-test-client-replication PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-client-replication PRIVATE
        mc doctest::doctest project_options project_sanitizer
    )
    add_test(NAME client-replication COMMAND mc-test-client-replication)

    # 帧耗时分段统计：窗口、均值/最大值、残窗与非法样本（纯 CPU，不建窗口）。
    add_executable(mc-test-client-frame-profiler
        tests/client_frame_profiler_tests.cpp
        src/client/FrameProfiler.cpp
    )
    target_include_directories(mc-test-client-frame-profiler PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mc-test-client-frame-profiler PRIVATE
        mc doctest::doctest project_options project_sanitizer
    )
    add_test(NAME client-frame-profiler COMMAND mc-test-client-frame-profiler)
endif()

# 专用服务端：桌面端才构建（服务端不建窗口、不渲染，但依赖 SDL 的网络层）。
if(NOT ANDROID)
add_executable(mycraft-server
    ${CMAKE_CURRENT_SOURCE_DIR}/src/serverMain.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app/AppSettings.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app/WorldStore.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/net/NetSession.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/world/TerrainWorld.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/entity/EntityWorld.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/entity/PigWorld.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/server/WorldGenerator.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/server/DensityFunctionJson.cpp
)
target_include_directories(mycraft-server PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
set_target_properties(mycraft-server PROPERTIES OUTPUT_NAME MyCraftGameServer)
target_link_libraries(mycraft-server
    PRIVATE
        mc-runtime
        nlohmann_json::nlohmann_json
        project_options
        project_sanitizer
)
# 9 个 TU（含 TerrainWorld / 生成器），纯 CPU 但每个都带 nlohmann。
mc_enable_pch(mycraft-server)
endif()

# 两个可执行目标各自在 POST_BUILD 复制同一份资产，并行链接时会并发写同一目录。
# 改成唯一的共享目标，在两者链接前只复制一次；运行目录相同时优先跟随 mycraft。
if(TARGET mycraft OR TARGET mycraft-server)
if(TARGET mycraft)
    set(mc_game_assets_dir "$<TARGET_FILE_DIR:mycraft>/assets")
else()
    set(mc_game_assets_dir "$<TARGET_FILE_DIR:mycraft-server>/assets")
endif()
add_custom_target(mc-game-assets
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_CURRENT_SOURCE_DIR}/assets
        ${mc_game_assets_dir}
    COMMENT "Copying game assets to runtime directory"
    VERBATIM
)
if(TARGET mycraft)
    add_dependencies(mycraft mc-game-assets)
endif()
if(TARGET mycraft-server)
    add_dependencies(mycraft-server mc-game-assets)
endif()
endif()