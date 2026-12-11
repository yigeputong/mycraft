// 昼夜循环的纯 CPU 公式测试：着色器里用的是同一套公式，这里锁行为。
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <cmath>

#include <glm/glm.hpp>

#include "game/world/Sky.h"

namespace {

constexpr float kEpsilon = 1.0e-4F;

}  // namespace

TEST_CASE("sunDirection：6 点在东，12 点在头顶，18 点在西") {
    const glm::vec3 sunrise = game::world::sunDirection(6.0F);
    CHECK(sunrise.x == doctest::Approx(0.958F).epsilon(kEpsilon));
    CHECK(sunrise.y == doctest::Approx(0.0F).epsilon(kEpsilon));

    const glm::vec3 noon = game::world::sunDirection(12.0F);
    CHECK(noon.x == doctest::Approx(0.0F).epsilon(kEpsilon));
    CHECK(noon.y == doctest::Approx(0.958F).epsilon(kEpsilon));

    const glm::vec3 sunset = game::world::sunDirection(18.0F);
    CHECK(sunset.x == doctest::Approx(-0.958F).epsilon(kEpsilon));
    CHECK(sunset.y == doctest::Approx(0.0F).epsilon(kEpsilon));
}

TEST_CASE("sunDirection：午夜太阳在地平线以下") {
    const glm::vec3 midnight = game::world::sunDirection(0.0F);
    CHECK(midnight.y == doctest::Approx(-0.958F).epsilon(kEpsilon));
}

TEST_CASE("dayFactor：正午 1、午夜 0") {
    CHECK(game::world::dayFactor(12.0F) == doctest::Approx(1.0F));
    CHECK(game::world::dayFactor(0.0F) == doctest::Approx(0.0F));
    CHECK(game::world::dayFactor(8.0F) > 0.9F);
}

TEST_CASE("twilightFactor：日出日落时最大") {
    CHECK(game::world::twilightFactor(6.0F) == doctest::Approx(1.0F));
    CHECK(game::world::twilightFactor(18.0F) == doctest::Approx(1.0F));
    CHECK(game::world::twilightFactor(12.0F) == doctest::Approx(0.0F));
}

TEST_CASE("advanceTimeOfDay：一天 300 秒循环，跨 24 回绕") {
    // 半个游戏日 = 12 小时。
    CHECK(game::world::advanceTimeOfDay(0.0F, game::world::kDayLengthSeconds * 0.5F) == doctest::Approx(12.0F));
    // 跨过午夜回到清晨。
    CHECK(game::world::advanceTimeOfDay(23.0F, game::world::kDayLengthSeconds * 0.25F) == doctest::Approx(5.0F));
    // 整圈回到原点。
    CHECK(game::world::advanceTimeOfDay(8.0F, game::world::kDayLengthSeconds) == doctest::Approx(8.0F));
}
