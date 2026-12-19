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
#include <glm/vec3.hpp>
#include <type_traits>
#include <utility>
#include <vector>

#include "game/client/LocalPlayer.h"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

namespace {

using mg::client::LocalPlayer;

static_assert(std::is_same_v<decltype(std::declval<LocalPlayer&>().state()), mg::player::State&>);
static_assert(std::is_same_v<decltype(std::declval<const LocalPlayer&>().state()), const mg::player::State&>);
static_assert(std::is_same_v<decltype(std::declval<LocalPlayer&>().palette()), std::vector<mc::BlockId>&>);
static_assert(std::is_same_v<decltype(std::declval<const LocalPlayer&>().palette()), const std::vector<mc::BlockId>&>);
static_assert(std::is_same_v<decltype(std::declval<const LocalPlayer&>().handSwing()), float>);
static_assert(!std::is_copy_constructible_v<LocalPlayer>);
static_assert(!std::is_copy_assignable_v<LocalPlayer>);
static_assert(!std::is_move_constructible_v<LocalPlayer>);
static_assert(!std::is_move_assignable_v<LocalPlayer>);

bool sameState(const mg::player::State& lhs, const mg::player::State& rhs) {
    return lhs.position.x == rhs.position.x && lhs.position.y == rhs.position.y && lhs.position.z == rhs.position.z &&
           lhs.velocity.x == rhs.velocity.x && lhs.velocity.y == rhs.velocity.y && lhs.velocity.z == rhs.velocity.z &&
           lhs.yaw == rhs.yaw && lhs.pitch == rhs.pitch && lhs.on_ground == rhs.on_ground && lhs.flying == rhs.flying;
}

}  // namespace

TEST_CASE("LocalPlayer：默认态等于默认 State，调色板为空、挥手为 0、意向全关") {
    LocalPlayer player;
    CHECK(sameState(player.state(), mg::player::State{}));
    CHECK(player.palette().empty());
    CHECK(player.handSwing() == 0.0F);
    CHECK_FALSE(player.breakRequested());
    CHECK_FALSE(player.placeRequested());
    CHECK_FALSE(player.dropRequested());
    CHECK_FALSE(player.dropAllRequested());
}

TEST_CASE("LocalPlayer：state 与 palette 的可变写入经同一实例的 const 访问可见") {
    LocalPlayer player;
    const LocalPlayer& view = player;
    CHECK(&view.state() == &player.state());
    CHECK(&view.palette() == &player.palette());

    player.state().position = glm::vec3(1.5F, 64.0F, -2.25F);
    player.state().velocity = glm::vec3(0.25F, -1.0F, 0.5F);
    player.state().yaw = 0.75F;
    player.state().pitch = -0.25F;
    player.state().on_ground = true;
    player.state().flying = true;
    player.palette().push_back(static_cast<mc::BlockId>(1U));
    player.palette().push_back(static_cast<mc::BlockId>(7U));

    CHECK(view.state().position.x == 1.5F);
    CHECK(view.state().position.y == 64.0F);
    CHECK(view.state().position.z == -2.25F);
    CHECK(view.state().velocity.x == 0.25F);
    CHECK(view.state().velocity.y == -1.0F);
    CHECK(view.state().velocity.z == 0.5F);
    CHECK(view.state().yaw == 0.75F);
    CHECK(view.state().pitch == -0.25F);
    CHECK(view.state().on_ground);
    CHECK(view.state().flying);
    REQUIRE(view.palette().size() == 2);
    CHECK(view.palette()[0] == static_cast<mc::BlockId>(1U));
    CHECK(view.palette()[1] == static_cast<mc::BlockId>(7U));

    player.state() = mg::player::State{};
    player.palette().clear();
    CHECK(sameState(view.state(), mg::player::State{}));
    CHECK(view.palette().empty());
}

TEST_CASE("LocalPlayer：挥手幅度可设可读") {
    LocalPlayer player;
    player.setHandSwing(0.25F);
    CHECK(player.handSwing() == 0.25F);
    player.setHandSwing(1.0F);
    CHECK(player.handSwing() == 1.0F);
    player.setHandSwing(0.0F);
    CHECK(player.handSwing() == 0.0F);
}

TEST_CASE("LocalPlayer：break/place/drop 独立设置与清除，drop 同时携带 all 状态") {
    LocalPlayer player;

    player.requestBreak();
    CHECK(player.breakRequested());
    CHECK_FALSE(player.placeRequested());
    CHECK_FALSE(player.dropRequested());
    CHECK_FALSE(player.dropAllRequested());

    player.requestPlace();
    CHECK(player.breakRequested());
    CHECK(player.placeRequested());

    player.requestDrop(false);
    CHECK(player.breakRequested());
    CHECK(player.placeRequested());
    CHECK(player.dropRequested());
    CHECK_FALSE(player.dropAllRequested());

    player.clearBreak();
    CHECK_FALSE(player.breakRequested());
    CHECK(player.placeRequested());
    CHECK(player.dropRequested());
    player.clearBreak();
    CHECK_FALSE(player.breakRequested());
    CHECK(player.placeRequested());
    CHECK(player.dropRequested());

    player.clearPlace();
    CHECK_FALSE(player.breakRequested());
    CHECK_FALSE(player.placeRequested());
    CHECK(player.dropRequested());
    CHECK_FALSE(player.dropAllRequested());
    player.clearPlace();
    CHECK_FALSE(player.breakRequested());
    CHECK_FALSE(player.placeRequested());
    CHECK(player.dropRequested());

    player.clearDrop();
    CHECK_FALSE(player.breakRequested());
    CHECK_FALSE(player.placeRequested());
    CHECK_FALSE(player.dropRequested());
    CHECK_FALSE(player.dropAllRequested());
    player.clearDrop();
    CHECK_FALSE(player.breakRequested());
    CHECK_FALSE(player.placeRequested());
    CHECK_FALSE(player.dropRequested());
    CHECK_FALSE(player.dropAllRequested());
}

TEST_CASE("LocalPlayer：clearDrop 同时清 drop_all，且不影响排队的 break/place") {
    LocalPlayer player;
    player.requestBreak();
    player.requestPlace();
    player.requestDrop(true);
    CHECK(player.breakRequested());
    CHECK(player.placeRequested());
    CHECK(player.dropRequested());
    CHECK(player.dropAllRequested());

    player.clearDrop();
    CHECK_FALSE(player.dropRequested());
    CHECK_FALSE(player.dropAllRequested());
    CHECK(player.breakRequested());
    CHECK(player.placeRequested());

    // 普通丢出重新写入 all=false，不能沿用上一次的整组丢出。
    player.requestDrop(false);
    CHECK(player.dropRequested());
    CHECK_FALSE(player.dropAllRequested());
    player.requestDrop(true);
    CHECK(player.dropRequested());
    CHECK(player.dropAllRequested());

    player.clearRequests();
    CHECK_FALSE(player.breakRequested());
    CHECK_FALSE(player.placeRequested());
    CHECK_FALSE(player.dropRequested());
    CHECK_FALSE(player.dropAllRequested());
    player.clearRequests();
    CHECK_FALSE(player.breakRequested());
    CHECK_FALSE(player.placeRequested());
    CHECK_FALSE(player.dropRequested());
    CHECK_FALSE(player.dropAllRequested());
}

TEST_CASE("LocalPlayer：两个实例的状态、调色板、挥手值与意向互不影响") {
    LocalPlayer first;
    LocalPlayer second;
    CHECK(&first.state() != &second.state());
    CHECK(&first.palette() != &second.palette());

    first.state().position = glm::vec3(4.0F, 70.0F, 6.0F);
    first.state().flying = true;
    first.palette().push_back(static_cast<mc::BlockId>(3U));
    first.setHandSwing(0.5F);
    first.requestBreak();
    first.requestPlace();
    first.requestDrop(true);

    const LocalPlayer& second_view = second;
    CHECK(sameState(second_view.state(), mg::player::State{}));
    CHECK(second_view.palette().empty());
    CHECK(second_view.handSwing() == 0.0F);
    CHECK_FALSE(second_view.breakRequested());
    CHECK_FALSE(second_view.placeRequested());
    CHECK_FALSE(second_view.dropRequested());
    CHECK_FALSE(second_view.dropAllRequested());

    second.requestDrop(false);
    second.setHandSwing(0.0F);
    second.clearBreak();
    CHECK(first.state().position.x == 4.0F);
    CHECK(first.state().flying);
    REQUIRE(first.palette().size() == 1);
    CHECK(first.handSwing() == 0.5F);
    CHECK(first.breakRequested());
    CHECK(first.placeRequested());
    CHECK(first.dropRequested());
    CHECK(first.dropAllRequested());
    CHECK(second.dropRequested());
    CHECK_FALSE(second.dropAllRequested());
}

TEST_CASE("LocalPlayer：不可拷贝或移动") {
    CHECK_FALSE(std::is_copy_constructible_v<LocalPlayer>);
    CHECK_FALSE(std::is_copy_assignable_v<LocalPlayer>);
    CHECK_FALSE(std::is_move_constructible_v<LocalPlayer>);
    CHECK_FALSE(std::is_move_assignable_v<LocalPlayer>);
}
