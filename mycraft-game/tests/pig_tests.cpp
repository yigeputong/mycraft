// PigWorld（猪的 AI 与物理）单元测试。
//
// 钉住的是旧客户端那套可感知行为：出生会落到地上、发呆后自己找目标走、
// 同一个种子行为可复现、走路时动画推进、停下时动画归零。

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <cmath>
#include <vector>

#include <glm/glm.hpp>

#include <MyCraft/data.hpp>

#include "game/entity/PigWorld.h"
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

void step(game::entity::PigWorld& pigs, const game::world::TerrainWorld& world, float seconds) {
    // 固定步数而不是 while (seconds>0)：浮点累减会多跑一次 1e-7 的帧，
    // 最后一帧的 on_ground 会正好被清掉，测试就随机失败。
    const int count = static_cast<int>(std::lround(seconds / 0.05F));
    for (int i = 0; i < count; ++i) {
        pigs.update(0.05F, world);
    }
}

// 猪的包围盒与 PigWorld 内部一致：0.9 见方、0.9 高，position 是脚底中心。
[[nodiscard]] bool overlapsSolid(const game::world::TerrainWorld& world, const glm::vec3& feet) {
    constexpr float kHalf = 0.45F;
    constexpr float kEps = 0.001F;
    const int min_x = static_cast<int>(std::floor(feet.x - kHalf + kEps));
    const int max_x = static_cast<int>(std::floor(feet.x + kHalf - kEps));
    const int min_y = static_cast<int>(std::floor(feet.y + kEps));
    const int max_y = static_cast<int>(std::floor(feet.y + 0.9F - kEps));
    const int min_z = static_cast<int>(std::floor(feet.z - kHalf + kEps));
    const int max_z = static_cast<int>(std::floor(feet.z + kHalf - kEps));
    for (int x = min_x; x <= max_x; ++x) {
        for (int y = min_y; y <= max_y; ++y) {
            for (int z = min_z; z <= max_z; ++z) {
                if (world.isSolid(x, y, z)) {
                    return true;
                }
            }
        }
    }
    return false;
}

}  // namespace

TEST_CASE("spawn 与 clear 的基本契约") {
    game::entity::PigWorld pigs;
    CHECK(pigs.pigs().empty());
    pigs.spawn(glm::vec3(0.0F, 80.0F, 0.0F), 1.0F, 42U);
    REQUIRE(pigs.pigs().size() == 1);
    CHECK(pigs.pigs().front().rng == 42U);
    CHECK(pigs.pigs().front().idle_timer == doctest::Approx(1.0F));
    pigs.clear();
    CHECK(pigs.pigs().empty());
}

TEST_CASE("猪受重力落到地面并停在地表") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);

    const int surface = world.surfaceY(0, 0);
    game::entity::PigWorld pigs;
    pigs.spawn(glm::vec3(0.5F, static_cast<float>(surface) + 4.0F, 0.5F), 100.0F, 1337U);
    step(pigs, world, 3.0F);

    const game::entity::PigWorld::Pig& pig = pigs.pigs().front();
    CHECK(pig.on_ground);
    CHECK(pig.position.y == doctest::Approx(static_cast<float>(surface + 1)));
    // 静止时站着不动，不会被 AI 提前拽走。
    CHECK_FALSE(pig.walking);
}

TEST_CASE("发呆结束后会自己找目标走，且不会穿进方块") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);

    const int surface = world.surfaceY(0, 0);
    game::entity::PigWorld pigs;
    pigs.spawn(glm::vec3(0.5F, static_cast<float>(surface + 1), 0.5F), 0.2F, 1337U);

    const glm::vec3 start = pigs.pigs().front().position;
    float max_distance = 0.0F;
    for (int i = 0; i < 400; ++i) {
        pigs.update(0.05F, world);
        const game::entity::PigWorld::Pig& pig = pigs.pigs().front();
        const glm::vec3 flat = pig.position - start;
        max_distance = std::max(max_distance, glm::length(glm::vec2(flat.x, flat.z)));
        REQUIRE_FALSE(overlapsSolid(world, pig.position));
        // 走路时推进动画，停下就归零（旧 AnimationSystem 的语义）。
        if (pig.walking) {
            CHECK(pig.animation_seconds > 0.0F);
        } else {
            CHECK(pig.animation_seconds == doctest::Approx(0.0F));
        }
    }
    CHECK(max_distance > 0.5F);
}

TEST_CASE("同一个种子与出生点，行为可复现") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world_a;
    game::world::TerrainWorld world_b;
    REQUIRE(world_a.initialize(data, 114514U));
    REQUIRE(world_b.initialize(data, 114514U));
    world_a.ensureAround(0, 0, 1);
    world_b.ensureAround(0, 0, 1);

    const int surface = world_a.surfaceY(0, 0);
    game::entity::PigWorld pigs_a;
    game::entity::PigWorld pigs_b;
    pigs_a.spawn(glm::vec3(0.5F, static_cast<float>(surface + 1), 0.5F), 0.5F, 99U);
    pigs_b.spawn(glm::vec3(0.5F, static_cast<float>(surface + 1), 0.5F), 0.5F, 99U);

    step(pigs_a, world_a, 4.0F);
    step(pigs_b, world_b, 4.0F);

    const game::entity::PigWorld::Pig& a = pigs_a.pigs().front();
    const game::entity::PigWorld::Pig& b = pigs_b.pigs().front();
    CHECK(a.position.x == doctest::Approx(b.position.x));
    CHECK(a.position.y == doctest::Approx(b.position.y));
    CHECK(a.position.z == doctest::Approx(b.position.z));
    CHECK(a.yaw_degrees == doctest::Approx(b.yaw_degrees));
    CHECK(a.animation_seconds == doctest::Approx(b.animation_seconds));
}

TEST_CASE("spawn_on_ground 会把猪放在不重叠的平地上") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);

    const int surface = world.surfaceY(0, 0);
    game::entity::PigWorld pigs;
    // 故意给一个"半身陷进坡里"的落点，应该被绕圈换掉。
    REQUIRE(pigs.spawn_on_ground(world, glm::vec3(0.5F, 0.0F, 0.5F), glm::vec2(0.0F, 0.0F), 1.0F, 1337U));
    REQUIRE(pigs.pigs().size() == 1);
    const game::entity::PigWorld::Pig& pig = pigs.pigs().front();
    CHECK_FALSE(overlapsSolid(world, pig.position));
    CHECK(pig.position.y >= static_cast<float>(surface + 1));
}

TEST_CASE("dt 过大时被截断，不会一步穿过地面") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);

    const int surface = world.surfaceY(0, 0);
    game::entity::PigWorld pigs;
    pigs.spawn(glm::vec3(0.5F, static_cast<float>(surface) + 2.0F, 0.5F), 100.0F, 7U);
    // 一帧给 10 秒：内部截到 0.1 秒，最多下降 0.5 格，不可能穿过一整格地面。
    pigs.update(10.0F, world);
    CHECK(pigs.pigs().front().position.y > static_cast<float>(surface));
}




TEST_CASE("受击：掉血、闪红、击退，三下打死") {
    mc::GameData data = loadGameData();
    game::world::TerrainWorld world;
    REQUIRE(world.initialize(data, 114514U));
    world.ensureAround(0, 0, 1);

    const int surface = world.surfaceY(0, 0);
    game::entity::PigWorld pigs;
    pigs.spawn(glm::vec3(0.5F, static_cast<float>(surface + 1), 0.5F), 100.0F, 42U);

    // 第一下：从东往西打，猪应该被推向西（x 变小）。
    CHECK_FALSE(pigs.hit(0, glm::vec3(-1.0F, 0.0F, 0.0F)));
    CHECK(pigs.pigs()[0].health == 2);
    CHECK(pigs.pigs()[0].flash_seconds > 0.0F);
    const float before_x = pigs.pigs()[0].position.x;
    pigs.update(0.05F, world);
    CHECK(pigs.pigs()[0].position.x < before_x);

    // 闪红计时会衰减。
    const float flash_before = pigs.pigs()[0].flash_seconds;
    pigs.update(0.1F, world);
    CHECK(pigs.pigs()[0].flash_seconds < flash_before);

    // 再两下打死。
    CHECK_FALSE(pigs.hit(0, glm::vec3(1.0F, 0.0F, 0.0F)));
    CHECK(pigs.hit(0, glm::vec3(1.0F, 0.0F, 0.0F)));
    CHECK(pigs.pigs()[0].health == 0);

    // erase 之后场上只剩 0 只；越界下标被静默忽略。
    pigs.erase(0);
    CHECK(pigs.pigs().empty());
    CHECK_FALSE(pigs.hit(5, glm::vec3(1.0F, 0.0F, 0.0F)));
    pigs.erase(5);
}
