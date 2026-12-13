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
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app/AppSettings.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app/AppOptions.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app/GameRun.cpp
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
        # nlohmann_json 用来读写 level.json / settings.json——引擎的数据层把它当
        # PRIVATE 依赖，游戏侧要自己用就得显式链接。
        target_link_libraries(mycraft PRIVATE mc nlohmann_json::nlohmann_json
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
            OUTPUT_DIR ${MYCRAFT_NEXT_SHADER_DIR}
        )
        add_custom_command(TARGET mycraft POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${MYCRAFT_NEXT_SHADER_DIR}
                $<TARGET_FILE_DIR:mycraft>/assets/shaders
            COMMENT "Copying client shaders next to mycraft"
        )
        # 语言表/方块数据/贴图也必须跟着走：只编 mycraft 时（copy_assets 挂在
        # 旧 mycraft 目标上）玩家会看到原始 key 与缺失的方块定义。
        add_custom_command(TARGET mycraft POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${CMAKE_CURRENT_SOURCE_DIR}/assets
                $<TARGET_FILE_DIR:mycraft>/assets
            COMMENT "Copying game assets next to mycraft"
        )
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
target_link_libraries(mycraft-server
    PRIVATE
        mc
        nlohmann_json::nlohmann_json
        project_options
        project_sanitizer
)
# 9 个 TU（含 TerrainWorld / 生成器），纯 CPU 但每个都带 nlohmann。
mc_enable_pch(mycraft-server)
endif()
add_custom_command(TARGET mycraft-server POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_CURRENT_SOURCE_DIR}/assets
        $<TARGET_FILE_DIR:mycraft-server>/assets
    COMMENT "Copying game assets next to mycraft-server"
)
