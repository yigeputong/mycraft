// EntityWorld（掉落物）单元测试。
//
// 这里钉住的是玩家能感知的三件事：挖掉方块会掉东西、东西会落到地面、
// 走近会捡进背包。背包满了不能把地上的物品吞掉——这是最容易被忽略的边界。

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <vector>

#include <glm/glm.hpp>

#include <MyCraft/data.hpp>

#include "game/entity/EntityWorld.h"
#include "game/server/WorldGenerator.h"
#include "game/world/TerrainWorld.h"

namespace {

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

[[nodiscard]] mc::ItemStack stoneStack(const mc::GameData& data, int count) {
    const mc::ItemId item = data.GetItemForBlock(data.Get("mycraft:stone").id);
    REQUIRE(item != mc::NO_ITEM);
    return mc::MakeItemStack(data, item, count);
}

void step(game::entity::EntityWorld& entities, const game::world::TerrainWorld& world, float seconds) {
    constexpr float kStep = 0.05F;
    while (seconds > 0.0F) {
        const float dt = seconds < kStep ? seconds : kStep;
        entities.update(dt, world);
        seconds -= dt;
    }
}

}  // namespace

TEST_CASE("空物品不会生成掉落物") {
    game::entity::EntityWorld entities;
    entities.spawnItem(glm::vec3(0.0F, 80.0F, 0.0F), mc::ItemStack{});
    CHECK(entities.items().empty());
}

TEST_CASE("掉落物受重力落在地面上") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);

    constexpr int kX = 4;
    constexpr int kZ = 4;
    const int surface = world.surfaceY(kX, kZ);
    REQUIRE(surface > 0);

    game::entity::EntityWorld entities;
    entities.spawnItem(glm::vec3(static_cast<float>(kX) + 0.5F, static_cast<float>(surface + 3),
                                 static_cast<float>(kZ) + 0.5F),
                       stoneStack(data, 1));
    REQUIRE(entities.items().size() == 1U);

    step(entities, world, 2.0F);

    const game::entity::DroppedItem& item = entities.items().front();
    // 落在方块顶面：底心 y 应该贴着 surface+1。
    CHECK(item.position.y >= static_cast<float>(surface));
    CHECK(item.position.y <= static_cast<float>(surface + 2));
    CHECK(item.velocity.y == doctest::Approx(0.0F).epsilon(0.1));
}

TEST_CASE("拾取有延迟，延迟后同类型先叠再占新槽") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);

    const int surface = world.surfaceY(0, 0);
    game::entity::EntityWorld entities;
    entities.spawnItem(glm::vec3(0.5F, static_cast<float>(surface + 1), 0.5F), stoneStack(data, 10));

    std::vector<mc::ItemStack> slots(36);
    const glm::vec3 eye{0.5F, static_cast<float>(surface + 1), 0.5F};

    // 刚生成还在拾取延迟里。
    step(entities, world, 0.1F);
    CHECK(entities.pickupInto(eye, slots.data(), slots.size(), data) == 0U);
    CHECK(entities.items().size() == 1U);

    step(entities, world, 0.2F);
    slots[0] = stoneStack(data, 60);
    CHECK(entities.pickupInto(eye, slots.data(), slots.size(), data) == 1U);
    CHECK(entities.items().empty());
    CHECK(slots[0].count == 64);
    CHECK(slots[1].count == 6);
}

TEST_CASE("背包满时物品留在地上而不是被吞掉") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);

    const int surface = world.surfaceY(0, 0);
    game::entity::EntityWorld entities;
    entities.spawnItem(glm::vec3(0.5F, static_cast<float>(surface + 1), 0.5F), stoneStack(data, 5));
    step(entities, world, 0.5F);

    std::vector<mc::ItemStack> slots(36, stoneStack(data, 64));
    const glm::vec3 eye{0.5F, static_cast<float>(surface + 1), 0.5F};
    CHECK(entities.pickupInto(eye, slots.data(), slots.size(), data) == 0U);
    REQUIRE(entities.items().size() == 1U);
    CHECK(entities.items().front().stack.count == 5);
}

TEST_CASE("超出存活时间的掉落物会被清除") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);

    game::entity::EntityWorld entities;
    entities.spawnItem(glm::vec3(0.5F, 80.0F, 0.5F), stoneStack(data, 1));
    // 一次推进整段存活时间：清理由 update() 内的 remove_if 完成。
    entities.update(game::entity::EntityWorld::kDespawnAge + 1.0F, world);
    CHECK(entities.items().empty());
}
