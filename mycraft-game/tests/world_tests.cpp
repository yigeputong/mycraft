// TerrainWorld 的覆盖层（方块改动持久化）单元测试。
//
// 这里的契约是存档层直接依赖的：改过的格子必须在 reset + 重新 initialize 之后
// 还能还原，而且同一格反复挖放只占一个条目——否则世界文件会随每次点击膨胀。

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <chrono>
#include <thread>

#include <MyCraft/data.hpp>

#include "game/core/World.h"
#include "game/server/WorldGenerator.h"
#include "game/world/TerrainWorld.h"

namespace {

// 每个用例各建一份数据层：DataLoader 只读资产，开销小，用例之间互不影响。
[[nodiscard]] mc::GameData loadGameData() {
    mc::GameData data;
    const std::vector<mc::Diagnostic> diagnostics = mc::DataLoader::Load(MC_GAME_ASSETS_DIR, data);
    for (const mc::Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.severity == mc::Severity::Error) {
            FAIL("data load failed: " << diagnostic.message);
        }
    }
    REQUIRE(data.IsLoaded());
    return data;
}

}  // namespace

TEST_CASE("world 异步生成最终补齐同样的区块") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.setAsyncGeneration(true);
    world.ensureAround(0, 0, 1);
    // 生成在后台线程，主线程按帧并入：最多等 5 秒。
    for (int i = 0; i < 5000 && world.chunks().size() < 9U; ++i) {
        world.pumpGeneration(2);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    world.pumpGeneration(2);
    CHECK(world.chunks().size() == 9U);
    CHECK(world.lastLightChange().size() < 1000U);  // 没有额外的同步生成发生
    world.setAsyncGeneration(false);
    world.reset();
    CHECK(world.chunks().empty());
}

TEST_CASE("world 生成后按半径补齐区块") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);
    CHECK(world.chunks().size() == 9U);
    world.reset();
    CHECK(world.chunks().empty());
}

TEST_CASE("方块改动在 reset 与重新 initialize 之后仍能还原") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);

    constexpr int kX = 3;
    constexpr int kZ = 5;
    const int surface = world.surfaceY(kX, kZ);
    REQUIRE(surface > 0);
    const mc::BlockId original = world.blockAt(kX, surface, kZ);
    REQUIRE(original != mc::AIR_ID);

    REQUIRE(world.setBlock(kX, surface, kZ, mc::AIR_ID));
    CHECK(world.blockAt(kX, surface, kZ) == mc::AIR_ID);
    REQUIRE(world.edits().size() == 1U);
    CHECK(world.revision() == 1U);

    // 模拟"退出再进"：覆盖层是唯一留下来的东西。
    const std::vector<game::world::TerrainWorld::BlockEdit> saved = world.edits();
    world.reset();
    CHECK(world.edits().empty());
    CHECK(world.revision() == 0U);

    REQUIRE(world.initialize(data, 114514U));
    world.setEdits(saved);
    world.ensureAround(0, 0, 1);
    CHECK(world.blockAt(kX, surface, kZ) == mc::AIR_ID);
    CHECK(world.edits().size() == 1U);
}

TEST_CASE("同一格反复挖放只占一个覆盖条目") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);

    constexpr int kX = -7;
    constexpr int kZ = 2;
    const int surface = world.surfaceY(kX, kZ);
    REQUIRE(surface > 0);
    const mc::BlockId original = world.blockAt(kX, surface, kZ);

    REQUIRE(world.setBlock(kX, surface, kZ, mc::AIR_ID));
    REQUIRE(world.setBlock(kX, surface, kZ, original));
    CHECK(world.edits().size() == 1U);
    CHECK(world.revision() == 2U);
    CHECK(world.blockAt(kX, surface, kZ) == original);
}

TEST_CASE("区块被 trim 掉再补回来时重新套用覆盖层") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 0);

    constexpr int kX = 2;
    constexpr int kZ = 2;
    const int surface = world.surfaceY(kX, kZ);
    REQUIRE(surface > 0);
    REQUIRE(world.setBlock(kX, surface, kZ, mc::AIR_ID));

    // 走远：把中心块扔掉，再回到原点重新生成。
    const std::vector<std::uint64_t> removed = world.trim(16, 16, 0);
    CHECK(removed.size() == 1U);
    world.ensureAround(0, 0, 0);
    CHECK(world.blockAt(kX, surface, kZ) == mc::AIR_ID);
}

TEST_CASE("setEdits 丢弃越界坐标与不存在的方块 id") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));

    std::vector<game::world::TerrainWorld::BlockEdit> edits;
    edits.push_back(game::world::TerrainWorld::BlockEdit{0, -1, 0, mc::AIR_ID});
    edits.push_back(game::world::TerrainWorld::BlockEdit{0, game::CHUNK_SIZE_Y, 0, mc::AIR_ID});
    edits.push_back(
        game::world::TerrainWorld::BlockEdit{0, 100, 0, static_cast<mc::BlockId>(data.Count() + 5U)});
    world.setEdits(edits);
    CHECK(world.edits().empty());
}
