#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "game/client/Replication.h"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

namespace {

using mg::client::RemotePigView;
using mg::client::RemotePlayerView;
using mg::client::Replication;

static_assert(!std::is_copy_constructible_v<Replication>);
static_assert(!std::is_copy_assignable_v<Replication>);
static_assert(!std::is_move_constructible_v<Replication>);
static_assert(!std::is_move_assignable_v<Replication>);

}  // namespace

TEST_CASE("Replication：13 项状态默认值与常量一致") {
    Replication replication;
    const Replication& view = replication;
    CHECK(view.connectedSeed() == 0U);
    CHECK(view.connectedSpawn().x == 8.5F);
    CHECK(view.connectedSpawn().y == 0.0F);
    CHECK(view.connectedSpawn().z == 8.5F);
    CHECK(view.localPlayerId() == 0U);
    CHECK(view.remotePlayers().empty());
    CHECK(view.remotePlayerViews().empty());
    CHECK(view.playerNames().empty());
    CHECK(view.remotePigs().empty());
    CHECK(view.announcedPigs().empty());
    CHECK(view.pigStateTimer() == 0.0F);
    CHECK(view.netStateTimer() == 0.0F);
    CHECK(view.pendingEdits().empty());
    CHECK(view.pendingPickups().empty());
    // nextPigId 默认为 1：第一次分配返回 1。
    CHECK(replication.allocatePigId() == 1U);
}

TEST_CASE("Replication：身份 setter 后 getter 与 const 访问可见") {
    Replication replication;
    replication.setConnectedSeed(0x12345678U);
    replication.setConnectedSpawn(glm::vec3(-3.5F, 64.25F, 19.0F));
    replication.setLocalPlayerId(4321U);
    const Replication& view = replication;
    CHECK(view.connectedSeed() == 0x12345678U);
    CHECK(view.connectedSpawn().x == -3.5F);
    CHECK(view.connectedSpawn().y == 64.25F);
    CHECK(view.connectedSpawn().z == 19.0F);
    CHECK(view.localPlayerId() == 4321U);

    // 再次写入覆盖旧身份，读取同一实例立刻看到新值。
    replication.setConnectedSeed(0U);
    replication.setConnectedSpawn(glm::vec3(1.0F, 2.0F, 3.0F));
    replication.setLocalPlayerId(0U);
    CHECK(view.connectedSeed() == 0U);
    CHECK(view.connectedSpawn().x == 1.0F);
    CHECK(view.connectedSpawn().y == 2.0F);
    CHECK(view.connectedSpawn().z == 3.0F);
    CHECK(view.localPlayerId() == 0U);
}

TEST_CASE("Replication：所有容器经可变访问器写入后由同一实例的 const 访问可见") {
    Replication replication;
    const Replication& view = replication;

    // 远端玩家状态：插入、改写、erase、clear。
    mg::net::RemotePlayerState first_player;
    first_player.id = 7U;
    first_player.x = 1.5F;
    first_player.y = 64.0F;
    first_player.z = -2.0F;
    first_player.yaw_degrees = 15.0F;
    first_player.pitch_degrees = -5.0F;
    first_player.flags = 3U;
    replication.remotePlayers()[7U] = first_player;
    CHECK(view.remotePlayers().at(7U).x == 1.5F);
    CHECK(view.remotePlayers().at(7U).y == 64.0F);
    CHECK(view.remotePlayers().at(7U).z == -2.0F);
    CHECK(view.remotePlayers().at(7U).yaw_degrees == 15.0F);
    CHECK(view.remotePlayers().at(7U).pitch_degrees == -5.0F);
    CHECK(view.remotePlayers().at(7U).flags == 3U);
    replication.remotePlayers()[7U].x = -4.25F;
    CHECK(view.remotePlayers().at(7U).x == -4.25F);
    replication.remotePlayers()[8U] = first_player;
    replication.remotePlayers()[8U].id = 8U;
    CHECK(view.remotePlayers().size() == 2U);
    CHECK(view.remotePlayers().contains(8U));
    CHECK(replication.remotePlayers().erase(7U) == 1U);
    CHECK_FALSE(view.remotePlayers().contains(7U));
    CHECK(view.remotePlayers().contains(8U));
    replication.remotePlayers().clear();
    CHECK(view.remotePlayers().empty());

    // 远端玩家视图：插入、改写、erase、clear。
    RemotePlayerView first_view;
    first_view.has_position = true;
    first_view.from = glm::vec3(2.0F, 64.0F, 3.0F);
    first_view.to = glm::vec3(4.0F, 65.0F, 6.0F);
    first_view.from_yaw = 10.0F;
    first_view.to_yaw = 20.0F;
    first_view.t = 0.25F;
    replication.remotePlayerViews()[3U] = first_view;
    CHECK(view.remotePlayerViews().at(3U).has_position);
    CHECK(view.remotePlayerViews().at(3U).from.x == 2.0F);
    CHECK(view.remotePlayerViews().at(3U).to.z == 6.0F);
    CHECK(view.remotePlayerViews().at(3U).from_yaw == 10.0F);
    CHECK(view.remotePlayerViews().at(3U).to_yaw == 20.0F);
    CHECK(view.remotePlayerViews().at(3U).t == 0.25F);
    replication.remotePlayerViews()[3U].t = 0.75F;
    CHECK(view.remotePlayerViews().at(3U).t == 0.75F);
    replication.remotePlayerViews()[4U] = RemotePlayerView{};
    CHECK(view.remotePlayerViews().size() == 2U);
    CHECK(view.remotePlayerViews().contains(4U));
    CHECK(replication.remotePlayerViews().erase(3U) == 1U);
    CHECK_FALSE(view.remotePlayerViews().contains(3U));
    CHECK(view.remotePlayerViews().contains(4U));
    replication.remotePlayerViews().clear();
    CHECK(view.remotePlayerViews().empty());

    // 玩家名字表：插入、改写、erase、clear。
    replication.playerNames()[1U] = "alice";
    CHECK(view.playerNames().at(1U) == "alice");
    replication.playerNames()[1U] = "bob";
    CHECK(view.playerNames().at(1U) == "bob");
    replication.playerNames()[2U] = "carol";
    CHECK(view.playerNames().size() == 2U);
    CHECK(view.playerNames().contains(2U));
    CHECK(replication.playerNames().erase(1U) == 1U);
    CHECK_FALSE(view.playerNames().contains(1U));
    CHECK(view.playerNames().contains(2U));
    replication.playerNames().clear();
    CHECK(view.playerNames().empty());

    // 远端猪：插入、改写、erase、clear。
    RemotePigView first_pig;
    first_pig.position = glm::vec3(5.0F, 66.0F, -1.0F);
    first_pig.yaw_degrees = 45.0F;
    first_pig.animation_seconds = 0.5F;
    replication.remotePigs()[5U] = first_pig;
    CHECK(view.remotePigs().at(5U).position.y == 66.0F);
    CHECK(view.remotePigs().at(5U).yaw_degrees == 45.0F);
    CHECK(view.remotePigs().at(5U).animation_seconds == 0.5F);
    replication.remotePigs()[5U].yaw_degrees = 90.0F;
    replication.remotePigs()[5U].animation_seconds = 1.25F;
    CHECK(view.remotePigs().at(5U).yaw_degrees == 90.0F);
    CHECK(view.remotePigs().at(5U).animation_seconds == 1.25F);
    replication.remotePigs()[6U] = RemotePigView{};
    CHECK(view.remotePigs().size() == 2U);
    CHECK(view.remotePigs().contains(6U));
    CHECK(replication.remotePigs().erase(5U) == 1U);
    CHECK_FALSE(view.remotePigs().contains(5U));
    CHECK(view.remotePigs().contains(6U));
    replication.remotePigs().clear();
    CHECK(view.remotePigs().empty());

    // 已广播的猪 id：插入、erase、clear。
    replication.announcedPigs().insert(10U);
    replication.announcedPigs().insert(20U);
    CHECK(view.announcedPigs().contains(10U));
    CHECK(view.announcedPigs().contains(20U));
    CHECK(replication.announcedPigs().erase(10U) == 1U);
    CHECK_FALSE(view.announcedPigs().contains(10U));
    CHECK(view.announcedPigs().contains(20U));
    replication.announcedPigs().insert(30U);
    CHECK(view.announcedPigs().size() == 2U);
    replication.announcedPigs().clear();
    CHECK(view.announcedPigs().empty());

    // 待确认方块改动：插入、改写、erase、clear。
    mg::net::BlockEdit first_edit;
    first_edit.x = 1;
    first_edit.y = 2;
    first_edit.z = 3;
    first_edit.block = 4U;
    mg::net::BlockEdit second_edit;
    second_edit.x = 10;
    second_edit.y = 20;
    second_edit.z = 30;
    second_edit.block = 40U;
    replication.pendingEdits().push_back(first_edit);
    replication.pendingEdits().push_back(second_edit);
    REQUIRE(view.pendingEdits().size() == 2U);
    CHECK(view.pendingEdits()[0].x == 1);
    CHECK(view.pendingEdits()[0].block == 4U);
    CHECK(view.pendingEdits()[1].z == 30);
    replication.pendingEdits().front().block = 44U;
    CHECK(view.pendingEdits().front().block == 44U);
    replication.pendingEdits().erase(replication.pendingEdits().begin());
    REQUIRE(view.pendingEdits().size() == 1U);
    CHECK(view.pendingEdits().front().x == 10);
    CHECK(view.pendingEdits().front().block == 40U);
    replication.pendingEdits().clear();
    CHECK(view.pendingEdits().empty());

    // 待确认拾取：插入、erase、clear。
    replication.pendingPickups().insert(11U);
    replication.pendingPickups().insert(22U);
    CHECK(view.pendingPickups().contains(11U));
    CHECK(view.pendingPickups().contains(22U));
    CHECK(replication.pendingPickups().erase(11U) == 1U);
    CHECK_FALSE(view.pendingPickups().contains(11U));
    CHECK(view.pendingPickups().contains(22U));
    replication.pendingPickups().insert(33U);
    CHECK(view.pendingPickups().size() == 2U);
    replication.pendingPickups().clear();
    CHECK(view.pendingPickups().empty());
}

TEST_CASE("Replication：allocatePigId 从 1 递增且不改变其它状态") {
    Replication replication;
    replication.setConnectedSeed(77U);
    replication.setConnectedSpawn(glm::vec3(1.5F, 2.5F, 3.5F));
    replication.setLocalPlayerId(5U);
    mg::net::RemotePlayerState player;
    player.id = 5U;
    player.x = 9.0F;
    replication.remotePlayers()[5U] = player;
    RemotePlayerView player_view;
    player_view.has_position = true;
    player_view.t = 0.25F;
    replication.remotePlayerViews()[5U] = player_view;
    replication.playerNames()[5U] = "pig-fan";
    RemotePigView pig;
    pig.yaw_degrees = 30.0F;
    replication.remotePigs()[9U] = pig;
    replication.announcedPigs().insert(9U);
    replication.setPigStateTimer(0.05F);
    replication.setNetStateTimer(0.25F);
    mg::net::BlockEdit edit;
    edit.x = 123;
    edit.block = 7U;
    replication.pendingEdits().push_back(edit);
    replication.pendingPickups().insert(9U);

    CHECK(replication.allocatePigId() == 1U);
    CHECK(replication.allocatePigId() == 2U);
    CHECK(replication.allocatePigId() == 3U);

    CHECK(replication.connectedSeed() == 77U);
    CHECK(replication.connectedSpawn().x == 1.5F);
    CHECK(replication.connectedSpawn().y == 2.5F);
    CHECK(replication.connectedSpawn().z == 3.5F);
    CHECK(replication.localPlayerId() == 5U);
    REQUIRE(replication.remotePlayers().size() == 1U);
    CHECK(replication.remotePlayers().at(5U).x == 9.0F);
    REQUIRE(replication.remotePlayerViews().size() == 1U);
    CHECK(replication.remotePlayerViews().at(5U).has_position);
    CHECK(replication.remotePlayerViews().at(5U).t == 0.25F);
    CHECK(replication.playerNames().at(5U) == "pig-fan");
    CHECK(replication.remotePigs().at(9U).yaw_degrees == 30.0F);
    CHECK(replication.announcedPigs().contains(9U));
    CHECK(replication.pendingEdits().at(0).x == 123);
    CHECK(replication.pendingPickups().contains(9U));
    CHECK(replication.pigStateTimer() == 0.05F);
    CHECK(replication.netStateTimer() == 0.25F);
}

TEST_CASE("Replication：两个计时器可设可读，初始为 0，互不干扰") {
    Replication replication;
    CHECK(replication.pigStateTimer() == 0.0F);
    CHECK(replication.netStateTimer() == 0.0F);
    replication.setPigStateTimer(0.125F);
    CHECK(replication.pigStateTimer() == 0.125F);
    CHECK(replication.netStateTimer() == 0.0F);
    replication.setNetStateTimer(1.5F);
    CHECK(replication.pigStateTimer() == 0.125F);
    CHECK(replication.netStateTimer() == 1.5F);
    replication.setPigStateTimer(0.0F);
    CHECK(replication.pigStateTimer() == 0.0F);
    CHECK(replication.netStateTimer() == 1.5F);
    replication.setNetStateTimer(0.0F);
    CHECK(replication.netStateTimer() == 0.0F);
}

TEST_CASE("Replication：两个实例的身份、副本、账本、猪 id 与计时器互不影响") {
    Replication first;
    Replication second;
    const Replication& second_view = second;
    first.setConnectedSeed(11U);
    first.setConnectedSpawn(glm::vec3(9.0F, 10.0F, 11.0F));
    first.setLocalPlayerId(12U);
    mg::net::RemotePlayerState player;
    player.id = 1U;
    first.remotePlayers()[1U] = player;
    RemotePlayerView player_view;
    player_view.has_position = true;
    first.remotePlayerViews()[1U] = player_view;
    first.playerNames()[1U] = "first";
    first.remotePigs()[2U] = RemotePigView{};
    first.announcedPigs().insert(2U);
    mg::net::BlockEdit edit;
    edit.x = 99;
    first.pendingEdits().push_back(edit);
    first.pendingPickups().insert(2U);
    first.setPigStateTimer(0.25F);
    first.setNetStateTimer(0.5F);
    CHECK(first.allocatePigId() == 1U);
    CHECK(first.allocatePigId() == 2U);

    CHECK(second_view.connectedSeed() == 0U);
    CHECK(second_view.connectedSpawn().x == 8.5F);
    CHECK(second_view.connectedSpawn().y == 0.0F);
    CHECK(second_view.connectedSpawn().z == 8.5F);
    CHECK(second_view.localPlayerId() == 0U);
    CHECK(second_view.remotePlayers().empty());
    CHECK(second_view.remotePlayerViews().empty());
    CHECK(second_view.playerNames().empty());
    CHECK(second_view.remotePigs().empty());
    CHECK(second_view.announcedPigs().empty());
    CHECK(second_view.pendingEdits().empty());
    CHECK(second_view.pendingPickups().empty());
    CHECK(second_view.pigStateTimer() == 0.0F);
    CHECK(second_view.netStateTimer() == 0.0F);
    CHECK(second.allocatePigId() == 1U);

    // 改第二个不能回头改到第一个。
    second.setConnectedSeed(22U);
    second.remotePlayers()[3U] = player;
    second.playerNames()[3U] = "second";
    second.setPigStateTimer(0.75F);
    CHECK(first.connectedSeed() == 11U);
    CHECK(second.connectedSeed() == 22U);
    CHECK(first.remotePlayers().contains(1U));
    CHECK_FALSE(first.remotePlayers().contains(3U));
    CHECK(first.playerNames().at(1U) == "first");
    CHECK(second.playerNames().at(3U) == "second");
    CHECK(second.remotePigs().empty());
    CHECK(second.announcedPigs().empty());
    CHECK(second.pendingPickups().empty());
    CHECK(first.pigStateTimer() == 0.25F);
    CHECK(second.pigStateTimer() == 0.75F);
    CHECK(first.netStateTimer() == 0.5F);
    CHECK(second.netStateTimer() == 0.0F);
}

TEST_CASE("Replication：不可拷贝或移动") {
    CHECK_FALSE(std::is_copy_constructible_v<Replication>);
    CHECK_FALSE(std::is_copy_assignable_v<Replication>);
    CHECK_FALSE(std::is_move_constructible_v<Replication>);
    CHECK_FALSE(std::is_move_assignable_v<Replication>);
}
