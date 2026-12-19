/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include <MyCraft/data.hpp>
#include <cstdint>
#include <glm/vec3.hpp>
#include <type_traits>
#include <utility>
#include <vector>

#include "game/client/Level.h"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

namespace {

using mg::client::Level;
using mg::world::TerrainWorld;

static_assert(!std::is_copy_constructible_v<Level>);
static_assert(!std::is_copy_assignable_v<Level>);
static_assert(!std::is_move_constructible_v<Level>);
static_assert(!std::is_move_assignable_v<Level>);
static_assert(std::is_same_v<decltype(std::declval<Level&>().terrain()), mg::world::TerrainWorld&>);
static_assert(std::is_same_v<decltype(std::declval<const Level&>().terrain()), const mg::world::TerrainWorld&>);
static_assert(std::is_same_v<decltype(std::declval<Level&>().items()), mg::entity::EntityWorld&>);
static_assert(std::is_same_v<decltype(std::declval<const Level&>().items()), const mg::entity::EntityWorld&>);
static_assert(std::is_same_v<decltype(std::declval<Level&>().pigs()), mg::entity::PigWorld&>);
static_assert(std::is_same_v<decltype(std::declval<const Level&>().pigs()), const mg::entity::PigWorld&>);

mc::ItemStack makeStack() {
    mc::ItemStack stack;
    stack.type = 1U;
    stack.count = 1;
    return stack;
}

std::vector<TerrainWorld::BlockEdit> oneEdit() {
    return {TerrainWorld::BlockEdit{.x = 1, .y = 2, .z = 3, .id = static_cast<mc::BlockId>(1U)}};
}

}  // namespace

TEST_CASE("Level：默认构造的世界没有生成器，也没有容器条目") {
    Level level;
    CHECK_FALSE(level.terrain().ready());
    CHECK(level.terrain().chunks().empty());
    CHECK(level.terrain().edits().empty());
    CHECK(level.items().items().empty());
    CHECK(level.pigs().pigs().empty());
}

TEST_CASE("Level：terrain 的可变与 const 访问指向同一个容器") {
    Level level;
    const Level& view = level;
    CHECK(&view.terrain() == &level.terrain());
    level.terrain().setEdits(oneEdit());
    CHECK(view.terrain().edits().size() == 1);
    level.terrain().clearEdits();
    CHECK(view.terrain().edits().empty());
}

TEST_CASE("Level：items 的可变与 const 访问指向同一个容器") {
    Level level;
    const Level& view = level;
    CHECK(&view.items() == &level.items());
    const std::uint16_t id = level.items().spawnItem(glm::vec3(0.0F, 64.0F, 0.0F), makeStack());
    REQUIRE(id != 0U);
    REQUIRE(view.items().items().size() == 1);
    CHECK(view.items().items().front().id == id);
    CHECK(view.items().items().front().stack.type == 1U);
    level.items().clear();
    CHECK(view.items().items().empty());
}

TEST_CASE("Level：pigs 的可变与 const 访问指向同一个容器") {
    Level level;
    const Level& view = level;
    CHECK(&view.pigs() == &level.pigs());
    level.pigs().spawn(glm::vec3(0.0F, 64.0F, 0.0F), 2.0F, 1337U);
    REQUIRE(view.pigs().pigs().size() == 1);
    CHECK(view.pigs().pigs().front().position.y == 64.0F);
    level.pigs().clear();
    CHECK(view.pigs().pigs().empty());
}

TEST_CASE("Level：两个实例的地形、掉落物和猪互不影响") {
    Level first;
    Level second;
    first.terrain().setEdits(oneEdit());
    first.items().spawnItem(glm::vec3(0.0F), makeStack());
    first.pigs().spawn(glm::vec3(0.0F), 2.0F, 1337U);

    const Level& other = second;
    CHECK(other.terrain().edits().empty());
    CHECK(other.items().items().empty());
    CHECK(other.pigs().pigs().empty());
    CHECK(&first.terrain() != &second.terrain());
    CHECK(&first.items() != &second.items());
    CHECK(&first.pigs() != &second.pigs());

    second.terrain().setEdits(oneEdit());
    second.items().spawnItem(glm::vec3(4.0F), makeStack());
    second.pigs().spawn(glm::vec3(4.0F), 1.0F, 7U);
    CHECK(first.terrain().edits().size() == 1);
    CHECK(second.terrain().edits().size() == 1);
    CHECK(first.items().items().size() == 1);
    CHECK(second.items().items().size() == 1);
    CHECK(first.pigs().pigs().size() == 1);
    CHECK(second.pigs().pigs().size() == 1);
}

TEST_CASE("Level：所有权容器不可拷贝或移动") {
    CHECK_FALSE(std::is_copy_constructible_v<Level>);
    CHECK_FALSE(std::is_copy_assignable_v<Level>);
    CHECK_FALSE(std::is_move_constructible_v<Level>);
    CHECK_FALSE(std::is_move_assignable_v<Level>);
}
