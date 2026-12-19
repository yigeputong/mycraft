/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include <cstdint>
#include <optional>

#include "game/client/ClientInput.h"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

namespace {

using mg::client::ClientInput;
using mg::client::InputCommand;
using Kind = InputCommand::Kind;

// 与 GameApp 一样由外层解析默认表/用户覆盖后写入；输入层本身不认识动作名常量。
void bindDefaults(ClientInput& input) {
    input.setBinding("MoveForward", mc::Key::W);
    input.setBinding("MoveBack", mc::Key::S);
    input.setBinding("MoveLeft", mc::Key::A);
    input.setBinding("MoveRight", mc::Key::D);
    input.setBinding("Jump", mc::Key::J);
    input.setBinding("Sneak", mc::Key::C);
    input.setBinding("Sprint", mc::Key::V);
    input.setBinding("ToggleFly", mc::Key::G);
    input.setBinding("OpenBackpack", mc::Key::B);
    input.setBinding("Drop", mc::Key::Q);
}

}  // namespace

TEST_CASE("ClientInput：默认绑定可查，重绑后旧键失效新键生效") {
    ClientInput input;
    bindDefaults(input);
    CHECK(input.keyFor("MoveForward") == mc::Key::W);
    CHECK(input.keyFor("NotAnAction") == mc::Key::Unknown);

    CHECK_FALSE(input.onKey(mc::Key::W, true, false, false).has_value());
    input.updatePlayerInput(false, false);
    CHECK(input.playerInput().forward);
    CHECK_FALSE(input.onKey(mc::Key::W, false, false, false).has_value());
    input.updatePlayerInput(false, false);
    CHECK_FALSE(input.playerInput().forward);

    input.setBinding("MoveForward", mc::Key::Up);
    CHECK(input.keyFor("MoveForward") == mc::Key::Up);
    CHECK_FALSE(input.onKey(mc::Key::W, true, false, false).has_value());
    input.updatePlayerInput(false, false);
    CHECK_FALSE(input.playerInput().forward);

    CHECK_FALSE(input.onKey(mc::Key::Up, true, false, false).has_value());
    input.updatePlayerInput(false, false);
    CHECK(input.playerInput().forward);
    CHECK_FALSE(input.onKey(mc::Key::Up, false, false, false).has_value());
    input.updatePlayerInput(false, false);
    CHECK_FALSE(input.playerInput().forward);
}

TEST_CASE("ClientInput：七个按住键按下置位、松开清除且只影响对应快照字段") {
    struct HeldCase {
        const char* action;
        mc::Key key;
        bool mg::player::Input::* field;
    };
    const HeldCase cases[] = {
        {"MoveForward", mc::Key::W, &mg::player::Input::forward}, {"MoveBack", mc::Key::S, &mg::player::Input::back},
        {"MoveLeft", mc::Key::A, &mg::player::Input::left},       {"MoveRight", mc::Key::D, &mg::player::Input::right},
        {"Jump", mc::Key::J, &mg::player::Input::jump},           {"Sneak", mc::Key::C, &mg::player::Input::crouch},
        {"Sprint", mc::Key::V, &mg::player::Input::sprint},
    };
    for (const HeldCase& held : cases) {
        ClientInput input;
        bindDefaults(input);
        const auto press = input.onKey(held.key, true, false, false);
        CHECK_FALSE(press.has_value());
        input.updatePlayerInput(false, false);
        CHECK(input.playerInput().*(held.field));
        const int active = static_cast<int>(input.playerInput().forward) + static_cast<int>(input.playerInput().back) +
                           static_cast<int>(input.playerInput().left) + static_cast<int>(input.playerInput().right) +
                           static_cast<int>(input.playerInput().jump) + static_cast<int>(input.playerInput().crouch) +
                           static_cast<int>(input.playerInput().sprint);
        CHECK(active == 1);

        const auto release = input.onKey(held.key, false, false, false);
        CHECK_FALSE(release.has_value());
        input.updatePlayerInput(false, false);
        CHECK_FALSE(input.playerInput().*(held.field));
    }
}

TEST_CASE("ClientInput：walk_override 只加前进，地面 Shift 疾跑、飞行 Shift 下降且不疾跑") {
    ClientInput input;
    bindDefaults(input);
    input.updatePlayerInput(true, false);
    CHECK(input.playerInput().forward);
    CHECK_FALSE(input.playerInput().back);
    CHECK_FALSE(input.playerInput().left);
    CHECK_FALSE(input.playerInput().right);
    input.updatePlayerInput(false, false);
    CHECK_FALSE(input.playerInput().forward);

    CHECK_FALSE(input.onKey(mc::Key::V, true, false, false).has_value());
    input.updatePlayerInput(false, false);
    CHECK(input.playerInput().sprint);
    CHECK_FALSE(input.playerInput().crouch);
    input.updatePlayerInput(false, true);
    CHECK_FALSE(input.playerInput().sprint);
    CHECK(input.playerInput().crouch);
    input.updatePlayerInput(true, true);
    CHECK(input.playerInput().forward);

    CHECK_FALSE(input.onKey(mc::Key::V, false, false, false).has_value());
    CHECK_FALSE(input.onKey(mc::Key::C, true, false, false).has_value());
    input.updatePlayerInput(false, true);
    CHECK(input.playerInput().crouch);
    CHECK_FALSE(input.playerInput().sprint);
    CHECK_FALSE(input.onKey(mc::Key::C, false, false, false).has_value());
    input.updatePlayerInput(false, true);
    CHECK_FALSE(input.playerInput().crouch);
    CHECK_FALSE(input.playerInput().sprint);
}

TEST_CASE("ClientInput：look 累计进快照，clearLook 只清视角不动按住状态") {
    ClientInput input;
    bindDefaults(input);
    CHECK_FALSE(input.onKey(mc::Key::W, true, false, false).has_value());
    input.addLook(3.5F, -2.25F);
    input.addLook(-1.0F, 0.25F);
    input.updatePlayerInput(false, false);
    CHECK(input.playerInput().look_dx == doctest::Approx(2.5F));
    CHECK(input.playerInput().look_dy == doctest::Approx(-2.0F));
    CHECK(input.playerInput().forward);

    input.clearLook();
    CHECK(input.playerInput().look_dx == doctest::Approx(0.0F));
    CHECK(input.playerInput().look_dy == doctest::Approx(0.0F));
    CHECK(input.playerInput().forward);
    input.updatePlayerInput(false, false);
    CHECK(input.playerInput().look_dx == doctest::Approx(0.0F));
    CHECK(input.playerInput().look_dy == doctest::Approx(0.0F));
    CHECK(input.playerInput().forward);

    input.addLook(4.0F, 5.0F);
    input.updatePlayerInput(false, false);
    CHECK(input.playerInput().look_dx == doctest::Approx(4.0F));
    CHECK(input.playerInput().look_dy == doctest::Approx(5.0F));
    CHECK(input.playerInput().forward);
    input.addLook(1.0F, 1.0F);
    input.updatePlayerInput(false, false);
    CHECK(input.playerInput().look_dx == doctest::Approx(5.0F));
    CHECK(input.playerInput().look_dy == doctest::Approx(6.0F));
    CHECK_FALSE(input.onKey(mc::Key::W, false, false, false).has_value());
    input.updatePlayerInput(false, false);
    CHECK_FALSE(input.playerInput().forward);
    CHECK(input.playerInput().look_dx == doctest::Approx(5.0F));
    CHECK(input.playerInput().look_dy == doctest::Approx(6.0F));
}

TEST_CASE("ClientInput：可绑定动作只在按下时产一次对应命令，松开不产命令") {
    struct CommandCase {
        const char* action;
        mc::Key key;
        Kind kind;
    };
    const CommandCase cases[] = {
        {"ToggleFly", mc::Key::G, Kind::ToggleFly},
        {"OpenBackpack", mc::Key::B, Kind::ToggleInventory},
        {"Drop", mc::Key::Q, Kind::Drop},
    };
    for (const CommandCase& item : cases) {
        ClientInput input;
        bindDefaults(input);
        const auto press = input.onKey(item.key, true, false, false);
        REQUIRE(press.has_value());
        CHECK(press->kind == item.kind);
        CHECK_FALSE(input.onKey(item.key, false, false, false).has_value());
    }
    ClientInput input;
    bindDefaults(input);
    CHECK_FALSE(input.onKey(mc::Key::F, true, false, false).has_value());
    CHECK_FALSE(input.onKey(mc::Key::Unknown, true, false, false).has_value());
    CHECK_FALSE(input.onKey(mc::Key::Unknown, false, false, false).has_value());
}

TEST_CASE("ClientInput：Drop 的 drop_all 取 shift 或 ctrl，松开与无修饰键组合不误置") {
    ClientInput input;
    bindDefaults(input);
    struct ModifierCase {
        bool shift;
        bool ctrl;
        bool expected;
    };
    const ModifierCase cases[] = {
        {false, false, false},
        {true, false, true},
        {false, true, true},
        {true, true, true},
    };
    for (const ModifierCase& item : cases) {
        const auto press = input.onKey(mc::Key::Q, true, item.shift, item.ctrl);
        REQUIRE(press.has_value());
        CHECK(press->kind == Kind::Drop);
        CHECK(press->drop_all == item.expected);
        CHECK_FALSE(input.onKey(mc::Key::Q, false, item.shift, item.ctrl).has_value());
    }
    const auto plain_toggle = input.onKey(mc::Key::G, true, true, true);
    REQUIRE(plain_toggle.has_value());
    CHECK(plain_toggle->kind == Kind::ToggleFly);
    CHECK_FALSE(plain_toggle->drop_all);
}

TEST_CASE("ClientInput：Num1..Num9 固定键只在按下时产 SelectHotbar，索引 0..8") {
    ClientInput input;
    bindDefaults(input);
    for (std::uint16_t i = 0U; i < 9U; ++i) {
        const mc::Key key = static_cast<mc::Key>(static_cast<std::uint16_t>(mc::Key::Num1) + i);
        const auto press = input.onKey(key, true, false, false);
        REQUIRE(press.has_value());
        CHECK(press->kind == Kind::SelectHotbar);
        CHECK(press->hotbar_index == static_cast<std::uint8_t>(i));
        CHECK_FALSE(input.onKey(key, false, false, false).has_value());
    }
}

TEST_CASE("ClientInput：Escape、Tab、F3、F11 是固定命令键且仅按下触发") {
    ClientInput input;
    bindDefaults(input);
    struct FixedCase {
        mc::Key key;
        Kind kind;
    };
    const FixedCase cases[] = {
        {mc::Key::Escape, Kind::Escape},
        {mc::Key::Tab, Kind::TogglePlayerList},
        {mc::Key::F3, Kind::ToggleDebug},
        {mc::Key::F11, Kind::ToggleFullscreen},
    };
    for (const FixedCase& item : cases) {
        const auto press = input.onKey(item.key, true, true, true);
        REQUIRE(press.has_value());
        CHECK(press->kind == item.kind);
        CHECK_FALSE(input.onKey(item.key, false, true, true).has_value());
    }
}

TEST_CASE("ClientInput：滚轮上滚 -1、下滚 +1、零不产命令") {
    ClientInput input;
    const auto up = input.onWheel(0.25F);
    REQUIRE(up.has_value());
    CHECK(up->kind == Kind::HotbarStep);
    CHECK(up->hotbar_step == -1);
    const auto down = input.onWheel(-0.25F);
    REQUIRE(down.has_value());
    CHECK(down->kind == Kind::HotbarStep);
    CHECK(down->hotbar_step == 1);
    CHECK_FALSE(input.onWheel(0.0F).has_value());
}

TEST_CASE("ClientInput：鼠标左键按下 Break、右键按下 Place，松开与中键不产命令") {
    ClientInput input;
    const auto left = input.onMouseButton(mc::MouseButton::Left, true);
    REQUIRE(left.has_value());
    CHECK(left->kind == Kind::Break);
    CHECK_FALSE(input.onMouseButton(mc::MouseButton::Left, false).has_value());

    const auto right = input.onMouseButton(mc::MouseButton::Right, true);
    REQUIRE(right.has_value());
    CHECK(right->kind == Kind::Place);
    CHECK_FALSE(input.onMouseButton(mc::MouseButton::Right, false).has_value());

    CHECK_FALSE(input.onMouseButton(mc::MouseButton::Middle, true).has_value());
    CHECK_FALSE(input.onMouseButton(mc::MouseButton::Middle, false).has_value());
    CHECK_FALSE(input.onMouseButton(mc::MouseButton::X1, true).has_value());
}

TEST_CASE("ClientInput：重复绑定时只走匹配顺序里的第一个动作") {
    ClientInput movement_wins;
    bindDefaults(movement_wins);
    movement_wins.setBinding("ToggleFly", mc::Key::W);
    movement_wins.setBinding("OpenBackpack", mc::Key::W);
    CHECK_FALSE(movement_wins.onKey(mc::Key::W, true, false, false).has_value());
    movement_wins.updatePlayerInput(false, true);
    CHECK(movement_wins.playerInput().forward);
    CHECK_FALSE(movement_wins.onKey(mc::Key::W, false, false, false).has_value());
    movement_wins.updatePlayerInput(false, true);
    CHECK_FALSE(movement_wins.playerInput().forward);

    ClientInput early_command_wins;
    bindDefaults(early_command_wins);
    early_command_wins.setBinding("OpenBackpack", mc::Key::G);
    const auto command = early_command_wins.onKey(mc::Key::G, true, false, false);
    REQUIRE(command.has_value());
    CHECK(command->kind == Kind::ToggleFly);

    ClientInput binding_before_number;
    bindDefaults(binding_before_number);
    binding_before_number.setBinding("OpenBackpack", mc::Key::Num1);
    const auto number = binding_before_number.onKey(mc::Key::Num1, true, false, false);
    REQUIRE(number.has_value());
    CHECK(number->kind == Kind::ToggleInventory);
}
