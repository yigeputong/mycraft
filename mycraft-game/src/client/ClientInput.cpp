// 键位匹配顺序与原输入分支一致，早匹配的动作会截断后面的动作。
#include "game/client/ClientInput.h"

#include <cstddef>

namespace mg::client {

void ClientInput::setBinding(std::string_view action, mc::Key key) {
    m_bindings[std::string(action)] = key;
}

mc::Key ClientInput::keyFor(std::string_view action) const {
    const auto it = m_bindings.find(std::string(action));
    return it != m_bindings.end() ? it->second : mc::Key::Unknown;
}

std::optional<InputCommand> ClientInput::onKey(mc::Key key, bool down, bool shift, bool ctrl) {
    if (key == mc::Key::Unknown) {
        return std::nullopt;
    }

    if (key == keyFor("MoveForward")) {
        m_forward = down;
        return std::nullopt;
    }
    if (key == keyFor("MoveBack")) {
        m_back = down;
        return std::nullopt;
    }
    if (key == keyFor("MoveLeft")) {
        m_left = down;
        return std::nullopt;
    }
    if (key == keyFor("MoveRight")) {
        m_right = down;
        return std::nullopt;
    }
    if (key == keyFor("Jump")) {
        m_jump = down;
        return std::nullopt;
    }
    if (key == keyFor("Sneak")) {
        m_sneak = down;
        return std::nullopt;
    }
    if (key == keyFor("Sprint")) {
        m_sprint = down;
        return std::nullopt;
    }

    if (key == keyFor("ToggleFly")) {
        if (!down) {
            return std::nullopt;
        }
        return InputCommand{.kind = InputCommand::Kind::ToggleFly};
    }
    if (key == keyFor("OpenBackpack")) {
        if (!down) {
            return std::nullopt;
        }
        return InputCommand{.kind = InputCommand::Kind::ToggleInventory};
    }
    if (key == keyFor("Drop")) {
        if (!down) {
            return std::nullopt;
        }
        return InputCommand{.kind = InputCommand::Kind::Drop, .drop_all = shift || ctrl};
    }

    switch (key) {
        case mc::Key::Num1:
        case mc::Key::Num2:
        case mc::Key::Num3:
        case mc::Key::Num4:
        case mc::Key::Num5:
        case mc::Key::Num6:
        case mc::Key::Num7:
        case mc::Key::Num8:
        case mc::Key::Num9:
            if (!down) {
                return std::nullopt;
            }
            return InputCommand{.kind = InputCommand::Kind::SelectHotbar,
                                .hotbar_index = static_cast<std::uint8_t>(static_cast<std::size_t>(key) -
                                                                          static_cast<std::size_t>(mc::Key::Num1))};
        case mc::Key::Escape:
            return down ? std::optional<InputCommand>{InputCommand{.kind = InputCommand::Kind::Escape}} : std::nullopt;
        case mc::Key::Tab:
            return down ? std::optional<InputCommand>{InputCommand{.kind = InputCommand::Kind::TogglePlayerList}}
                        : std::nullopt;
        case mc::Key::F3:
            return down ? std::optional<InputCommand>{InputCommand{.kind = InputCommand::Kind::ToggleDebug}}
                        : std::nullopt;
        case mc::Key::F11:
            return down ? std::optional<InputCommand>{InputCommand{.kind = InputCommand::Kind::ToggleFullscreen}}
                        : std::nullopt;
        default:
            return std::nullopt;
    }
}

std::optional<InputCommand> ClientInput::onWheel(float wheel_y) const {
    if (wheel_y > 0.0F) {
        return InputCommand{.kind = InputCommand::Kind::HotbarStep, .hotbar_step = -1};
    }
    if (wheel_y < 0.0F) {
        return InputCommand{.kind = InputCommand::Kind::HotbarStep, .hotbar_step = 1};
    }
    return std::nullopt;
}

std::optional<InputCommand> ClientInput::onMouseButton(mc::MouseButton button, bool pressed) const {
    if (!pressed) {
        return std::nullopt;
    }
    if (button == mc::MouseButton::Left) {
        return InputCommand{.kind = InputCommand::Kind::Break};
    }
    if (button == mc::MouseButton::Right) {
        return InputCommand{.kind = InputCommand::Kind::Place};
    }
    return std::nullopt;
}

void ClientInput::addLook(float dx, float dy) {
    m_look_dx += dx;
    m_look_dy += dy;
}

void ClientInput::updatePlayerInput(bool walk_override, bool flying) {
    m_player_input.forward = m_forward || walk_override;
    m_player_input.back = m_back;
    m_player_input.left = m_left;
    m_player_input.right = m_right;
    m_player_input.jump = m_jump;
    // 飞行时 Shift 是下降；地面上的 Shift 仍然是疾跑。
    m_player_input.crouch = m_sneak || (flying && m_sprint);
    m_player_input.sprint = m_sprint && !flying;
    m_player_input.look_dx = m_look_dx;
    m_player_input.look_dy = m_look_dy;
}

void ClientInput::clearLook() {
    m_look_dx = 0.0F;
    m_look_dy = 0.0F;
    // playerInput() 是对外快照，立刻与累计值一致，而不是等下一帧再刷新。
    m_player_input.look_dx = 0.0F;
    m_player_input.look_dy = 0.0F;
}

}  // namespace mg::client
