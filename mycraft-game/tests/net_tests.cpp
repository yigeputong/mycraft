/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

/**
 * # CategoryProtocol
 *
 * 协议编解码的单元测试：只依赖 Protocol.h，不碰网络。
 */

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "game/net/Protocol.h"

#include <span>
#include <string>
#include <vector>

using game::net::BlockEditRequest;
using game::net::EditAction;
using game::net::MessageType;
using game::net::RemotePlayerState;

namespace {

std::span<const std::byte> payload(const std::vector<std::byte>& bytes) {
    // 跳过 1 字节类型头。
    return std::span<const std::byte>(bytes).subspan(1U);
}

}  // namespace

TEST_CASE("client hello 往返，名字可被截断到上限") {
    auto bytes = game::net::encodeClientHello("yigeputong");
    REQUIRE(bytes.size() > 1U);
    CHECK(bytes.front() == static_cast<std::byte>(MessageType::ClientHello));

    auto hello = game::net::decodeClientHello(payload(bytes));
    REQUIRE(hello.has_value());
    CHECK(hello->version == game::net::kProtocolVersion);
    CHECK(hello->name == "yigeputong");

    const std::string long_name(game::net::kMaxPlayerNameBytes + 10U, 'x');
    auto clipped = game::net::decodeClientHello(payload(game::net::encodeClientHello(long_name)));
    REQUIRE(clipped.has_value());
    CHECK(clipped->name.size() == game::net::kMaxPlayerNameBytes);
}

TEST_CASE("server welcome 往返") {
    auto bytes = game::net::encodeServerWelcome(114514U, 3U, 8.5F, 137.0F, 8.5F);
    auto welcome = game::net::decodeServerWelcome(payload(bytes));
    REQUIRE(welcome.has_value());
    CHECK(welcome->version == game::net::kProtocolVersion);
    CHECK(welcome->seed == 114514U);
    CHECK(welcome->player_id == 3U);
    CHECK(welcome->spawn_x == doctest::Approx(8.5F));
    CHECK(welcome->spawn_y == doctest::Approx(137.0F));
}

TEST_CASE("截断的消息解码失败而不是崩溃") {
    auto bytes = game::net::encodeServerWelcome(1U, 2U, 0.0F, 0.0F, 0.0F);
    for (std::size_t cut = 0U; cut < payload(bytes).size(); ++cut) {
        auto full = std::span<const std::byte>(bytes).subspan(1U);
        auto shorted = full.first(cut);
        CHECK_FALSE(game::net::decodeServerWelcome(shorted).has_value());
    }
}

TEST_CASE("player state 往返") {
    RemotePlayerState state;
    state.id = 7U;
    state.x = 12.25F;
    state.y = 99.5F;
    state.z = -3.0F;
    state.yaw_degrees = 181.5F;
    state.pitch_degrees = -12.0F;
    state.flags = game::net::kStateFlagFlying | game::net::kStateFlagWalking;

    auto bytes = game::net::encodePlayerState(state);
    auto decoded = game::net::decodePlayerState(payload(bytes));
    REQUIRE(decoded.has_value());
    CHECK(decoded->id == 7U);
    CHECK(decoded->x == doctest::Approx(12.25F));
    CHECK(decoded->yaw_degrees == doctest::Approx(181.5F));
    CHECK(decoded->flags == state.flags);
}

TEST_CASE("block edit 与请求往返") {
    auto edit = game::net::decodeBlockEdit(payload(game::net::encodeBlockEdit(-5, 60, 7, 1234U)));
    REQUIRE(edit.has_value());
    CHECK(edit->x == -5);
    CHECK(edit->y == 60);
    CHECK(edit->block == 1234U);

    auto request = game::net::decodeBlockEditRequest(
        payload(game::net::encodeBlockEditRequest(EditAction::Place, 1, 2, 3, 4U)));
    REQUIRE(request.has_value());
    CHECK(request->action == EditAction::Place);
    CHECK(request->y == 2);
    CHECK(request->block == 4U);
}

TEST_CASE("block edit request 的非法动作被拒绝") {
    std::vector<std::byte> bytes = game::net::encodeBlockEditRequest(EditAction::Break, 0, 0, 0, 1U);
    bytes[1] = static_cast<std::byte>(99U);  // 把 action 改坏
    CHECK_FALSE(game::net::decodeBlockEditRequest(payload(bytes)).has_value());
}

TEST_CASE("掉落物消息往返") {
    auto spawn = game::net::decodeItemSpawn(
        payload(game::net::encodeItemSpawn(9U, 1.5F, 70.25F, -3.0F, 42U, 3U)));
    REQUIRE(spawn.has_value());
    CHECK(spawn->id == 9U);
    CHECK(spawn->y == doctest::Approx(70.25F));
    CHECK(spawn->type == 42U);
    CHECK(spawn->count == 3U);

    auto despawn = game::net::decodeItemDespawn(payload(game::net::encodeItemDespawn(11U)));
    REQUIRE(despawn.has_value());
    CHECK(*despawn == 11U);

    auto pickup = game::net::decodeItemPickupRequest(
        payload(game::net::encodeItemPickupRequest(12U)));
    REQUIRE(pickup.has_value());
    CHECK(pickup->id == 12U);

    auto taken = game::net::decodeItemTaken(payload(game::net::encodeItemTaken(13U, 7U, 2U)));
    REQUIRE(taken.has_value());
    CHECK(taken->id == 13U);
    CHECK(taken->type == 7U);
    CHECK(taken->count == 2U);

    auto drop = game::net::decodeItemDropRequest(
        payload(game::net::encodeItemDropRequest(1.0F, 2.0F, 3.0F, 0.0F, 1.5F, 0.0F, 5U, 4U)));
    REQUIRE(drop.has_value());
    CHECK(drop->z == doctest::Approx(3.0F));
    CHECK(drop->count == 4U);
}

TEST_CASE("掉落物消息截断/非法时安全失败") {
    const auto spawn = game::net::encodeItemSpawn(1U, 0.0F, 0.0F, 0.0F, 1U, 1U);
    const std::span<const std::byte> body(spawn);
    for (std::size_t length = 0; length + 1U < spawn.size(); ++length) {
        CHECK_FALSE(game::net::decodeItemSpawn(body.subspan(1U, length)).has_value());
    }

    std::vector<std::byte> drop =
        game::net::encodeItemDropRequest(0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1U, 0U);
    CHECK_FALSE(game::net::decodeItemDropRequest(payload(drop)).has_value());  // 数量 0 非法
}

TEST_CASE("猪同步消息往返") {
    const auto payload = [](const std::vector<std::byte>& message) {
        return std::span<const std::byte>(message).subspan(1U);
    };

    auto spawn = game::net::decodePigSpawn(payload(game::net::encodePigSpawn(3U, 1.5F, 70.25F, -3.0F, 45.5F)));
    REQUIRE(spawn.has_value());
    CHECK(spawn->id == 3U);
    CHECK(spawn->y == doctest::Approx(70.25F));
    CHECK(spawn->yaw_degrees == doctest::Approx(45.5F));

    auto state = game::net::decodePigState(payload(game::net::encodePigState(4U, -1.0F, 72.0F, 8.0F, 180.0F)));
    REQUIRE(state.has_value());
    CHECK(state->id == 4U);
    CHECK(state->z == doctest::Approx(8.0F));

    auto despawn = game::net::decodePigDespawn(payload(game::net::encodePigDespawn(5U)));
    REQUIRE(despawn.has_value());
    CHECK(*despawn == 5U);
}

TEST_CASE("猪同步消息截断时安全失败") {
    const auto spawn = game::net::encodePigSpawn(1U, 0.0F, 0.0F, 0.0F, 0.0F);
    const std::span<const std::byte> body(spawn);
    for (std::size_t length = 0; length + 1U < spawn.size(); ++length) {
        CHECK_FALSE(game::net::decodePigSpawn(body.subspan(1U, length)).has_value());
    }
}