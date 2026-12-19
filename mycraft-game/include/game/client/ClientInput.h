// 客户端输入前端：只把原始键鼠事件翻译成命令和玩家输入快照，不直接改业务状态。
#pragma once

#include <MyCraft/window.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "game/player/Player.h"

namespace mg::client {

// 一条输入命令只描述玩家想做什么；切换飞行、开背包、关闭菜单等副作用由调用方执行。
struct InputCommand {
    enum class Kind : std::uint8_t {
        ToggleFly,
        ToggleInventory,
        Drop,
        SelectHotbar,
        HotbarStep,
        Escape,
        TogglePlayerList,
        ToggleDebug,
        ToggleFullscreen,
        Break,
        Place,
    };

    Kind kind = Kind::Escape;
    bool drop_all = false;
    std::uint8_t hotbar_index = 0U;
    int hotbar_step = 0;
};

class ClientInput {
public:
    ClientInput() = default;
    ~ClientInput() = default;

    ClientInput(const ClientInput&) = delete;
    ClientInput& operator=(const ClientInput&) = delete;

    // 只替换一个动作的绑定；动作名与键位字符串的解析由调用方负责。
    void setBinding(std::string_view action, mc::Key key);
    // 未绑定的动作返回 Unknown，供启动日志与按键匹配共用同一份表。
    [[nodiscard]] mc::Key keyFor(std::string_view action) const;

    // 移动键维护按住状态，其余可绑定动作只在按下时产命令。
    [[nodiscard]] std::optional<InputCommand> onKey(mc::Key key, bool down, bool shift, bool ctrl);
    [[nodiscard]] std::optional<InputCommand> onWheel(float wheel_y) const;
    [[nodiscard]] std::optional<InputCommand> onMouseButton(mc::MouseButton button, bool pressed) const;

    void addLook(float dx, float dy);
    // 按住状态跨帧保留，所以每帧都要按当前状态和累计视角重建整份快照。
    void updatePlayerInput(bool walk_override, bool flying);
    // 只丢弃本帧累计的鼠标位移，不能顺带清掉仍按住的移动键。
    void clearLook();
    [[nodiscard]] const mg::player::Input& playerInput() const noexcept { return m_player_input; }

private:
    std::unordered_map<std::string, mc::Key> m_bindings;
    bool m_forward = false;
    bool m_back = false;
    bool m_left = false;
    bool m_right = false;
    bool m_jump = false;
    bool m_sneak = false;
    bool m_sprint = false;
    float m_look_dx = 0.0F;
    float m_look_dy = 0.0F;
    mg::player::Input m_player_input;
};

}  // namespace mg::client
