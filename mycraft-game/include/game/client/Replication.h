// 联机副本与待确认账本：只负责持有联机状态与窄访问，不承担同步、插值或游戏规则。
#pragma once

#include <cstdint>
#include <glm/vec3.hpp>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "game/client/RemoteView.h"
#include "game/net/Protocol.h"

namespace mg::client {

// 每个客户端实例只持有一份联机状态；调用方经访问器读写，不能替换或复制容器。
class Replication {
public:
    using RemotePlayers = std::unordered_map<std::uint16_t, mg::net::RemotePlayerState>;
    using RemotePlayerViews = std::unordered_map<std::uint16_t, RemotePlayerView>;
    using PlayerNames = std::unordered_map<std::uint16_t, std::string>;
    using RemotePigs = std::unordered_map<std::uint16_t, RemotePigView>;
    using PigIds = std::unordered_set<std::uint16_t>;
    using PendingEdits = std::vector<mg::net::BlockEdit>;
    using PendingPickups = std::unordered_set<std::uint16_t>;

    Replication() noexcept;
    ~Replication();

    Replication(const Replication&) = delete;
    Replication& operator=(const Replication&) = delete;
    Replication(Replication&&) = delete;
    Replication& operator=(Replication&&) = delete;

    // 连接身份：种子、出生点与本地玩家 id。
    [[nodiscard]] std::uint32_t connectedSeed() const noexcept;
    void setConnectedSeed(std::uint32_t seed) noexcept;
    [[nodiscard]] const glm::vec3& connectedSpawn() const noexcept;
    void setConnectedSpawn(const glm::vec3& spawn) noexcept;
    [[nodiscard]] std::uint16_t localPlayerId() const noexcept;
    void setLocalPlayerId(std::uint16_t id) noexcept;

    // 服务器镜像副本：状态、渲染插值视图、名字、猪、已广播的猪 id。
    [[nodiscard]] RemotePlayers& remotePlayers() noexcept;
    [[nodiscard]] const RemotePlayers& remotePlayers() const noexcept;
    [[nodiscard]] RemotePlayerViews& remotePlayerViews() noexcept;
    [[nodiscard]] const RemotePlayerViews& remotePlayerViews() const noexcept;
    [[nodiscard]] PlayerNames& playerNames() noexcept;
    [[nodiscard]] const PlayerNames& playerNames() const noexcept;
    [[nodiscard]] RemotePigs& remotePigs() noexcept;
    [[nodiscard]] const RemotePigs& remotePigs() const noexcept;
    [[nodiscard]] PigIds& announcedPigs() noexcept;
    [[nodiscard]] const PigIds& announcedPigs() const noexcept;
    // 返回当前猪 id 再自增；回绕语义与旧的无符号计数一致。
    [[nodiscard]] std::uint16_t allocatePigId() noexcept;

    [[nodiscard]] float pigStateTimer() const noexcept;
    void setPigStateTimer(float seconds) noexcept;
    [[nodiscard]] float netStateTimer() const noexcept;
    void setNetStateTimer(float seconds) noexcept;

    // 待确认账本：未落地的方块改动与已请求但尚未确认的拾取。
    [[nodiscard]] PendingEdits& pendingEdits() noexcept;
    [[nodiscard]] const PendingEdits& pendingEdits() const noexcept;
    [[nodiscard]] PendingPickups& pendingPickups() noexcept;
    [[nodiscard]] const PendingPickups& pendingPickups() const noexcept;

private:
    std::uint32_t m_seed = 0U;
    glm::vec3 m_spawn{8.5F, 0.0F, 8.5F};
    std::uint16_t m_player_id = 0U;
    RemotePlayers m_players;
    RemotePlayerViews m_views;
    PlayerNames m_names;
    RemotePigs m_pigs;
    PigIds m_announced;
    std::uint16_t m_pig_id_counter = 1U;
    float m_pig_timer = 0.0F;
    float m_net_timer = 0.0F;
    PendingEdits m_edit_ledger;
    PendingPickups m_pickup_ledger;
};

}  // namespace mg::client
