// 本地玩家的状态与一次性交互意向：只负责持有和窄访问，不承担移动、交互或渲染规则。
#pragma once

#include <MyCraft/data.hpp>
#include <vector>

#include "game/player/Player.h"

namespace mg::client {

// 一次本地玩家状态只属于一个客户端实例；调用方借用 State/palette，不能替换。
class LocalPlayer {
public:
    LocalPlayer() = default;
    ~LocalPlayer() = default;

    LocalPlayer(const LocalPlayer&) = delete;
    LocalPlayer& operator=(const LocalPlayer&) = delete;
    LocalPlayer(LocalPlayer&&) = delete;
    LocalPlayer& operator=(LocalPlayer&&) = delete;

    [[nodiscard]] mg::player::State& state() noexcept;
    [[nodiscard]] const mg::player::State& state() const noexcept;
    [[nodiscard]] std::vector<mc::BlockId>& palette() noexcept;
    [[nodiscard]] const std::vector<mc::BlockId>& palette() const noexcept;

    [[nodiscard]] float handSwing() const noexcept;
    void setHandSwing(float swing) noexcept;

    [[nodiscard]] bool breakRequested() const noexcept;
    void requestBreak() noexcept;
    void clearBreak() noexcept;

    [[nodiscard]] bool placeRequested() const noexcept;
    void requestPlace() noexcept;
    void clearPlace() noexcept;

    [[nodiscard]] bool dropRequested() const noexcept;
    [[nodiscard]] bool dropAllRequested() const noexcept;
    // all = true 丢整组；普通丢出也重新写入 drop_all，避免沿用上一次的意向。
    void requestDrop(bool all) noexcept;
    // drop 与 drop_all 是同一个意向的开关与数量，必须一起清掉。
    void clearDrop() noexcept;

    // 暂停或开背包时丢弃所有尚未处理的交互意向。重复调用无副作用。
    void clearRequests() noexcept;

private:
    mg::player::State m_player_state;
    std::vector<mc::BlockId> m_block_palette;
    float m_swing = 0.0F;
    bool m_pending_break = false;
    bool m_pending_place = false;
    bool m_pending_drop = false;
    bool m_pending_drop_all = false;
};

}  // namespace mg::client
