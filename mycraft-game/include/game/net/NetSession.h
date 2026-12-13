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
 * # CategoryNetSession
 *
 * 联机会话的两个端点，建立在 `mc::NetListener`/`mc::NetChannel` 之上。
 *
 * 线程模型：全部在主线程里轮询（`pump()` 传入 0ms 超时），不建线程。局域网
 * 规模下这样最简单，也避免和引擎"单线程渲染 + 主循环"冲突。
 *
 * 权威性：开服的那一端（host）是权威。客户端改方块只发请求，收到 `BlockEdit`
 * 回显才真正写世界；host 自己改完直接本地写、再广播。
 */

#pragma once

#include <MyCraft/core.hpp>
#include <MyCraft/net.hpp>
#include <cstddef>
#include <cstdint>
#include <glm/vec3.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "game/net/Protocol.h"

namespace game::net {

// 引擎的状态/错误类型在 mc 命名空间；会话层直接复用。
using mc::Expected;
using mc::fail;
using mc::failAs;
using mc::ok;
using mc::Status;

/** 服务端最多同时维护的连接数。 */
inline constexpr std::size_t kMaxPeers = 16U;

/** 客户端状态包发送间隔（秒）。 */
inline constexpr float kStateSendInterval = 0.05F;

/** 服务端多久没收到客户端任何消息就判定掉线（秒）。 */
inline constexpr float kPeerTimeout = 10.0F;

/** 服务端要通知给 host 的事件。 */
struct ServerEvents {
    std::vector<PlayerJoined> joined;              ///< 新客户端完成 Hello。
    std::vector<std::uint16_t> left;               ///< 断开（主动/超时）。
    std::vector<RemotePlayerState> states;         ///< 客户端发来的最新状态（已剔除发送者）。
    std::vector<BlockEditRequest> edits;           ///< 客户端请求改方块（host 应用后自行广播）。
    std::vector<ItemPickupRequest> item_requests;  ///< 客户端请求拾取掉落物。
    std::vector<ItemDropRequest> item_drops;       ///< 客户端请求丢出物品。
};

/**
 * 服务端：监听 + 管理连接。
 *
 * 不拥有世界，方块请求只是转交给 host（也就是本进程的游戏逻辑）；host 应用
 * 之后通过 `broadcast()` 把权威结果发给所有客户端。
 */
class NetServer {
public:
    NetServer() noexcept = default;
    ~NetServer() = default;

    NetServer(const NetServer&) = delete;
    NetServer& operator=(const NetServer&) = delete;

    /**
     * 开始监听。
     *
     * \param bind_host 绑定地址；默认 `"0.0.0.0"`。
     * \param port 端口。
     * \param seed 世界种子（Welcome 里下发）。
     * \param spawn_x spawn_y spawn_z 出生点（Welcome 里下发）。
     * \returns 失败时带原因（端口被占用等）。
     */
    Status start(std::string_view bind_host, std::uint16_t port, std::uint32_t seed, std::string_view host_name,
                 float spawn_x, float spawn_y, float spawn_z);

    /** 停止监听并断开所有客户端。 */
    void close() noexcept;

    [[nodiscard]] bool running() const noexcept { return m_listener.valid(); }
    [[nodiscard]] std::size_t peerCount() const noexcept { return m_peers.size(); }

    /**
     * 接受新连接、读消息、处理超时。
     *
     * \param dt 上一帧到这一帧的秒数，用于超时与 pending hello 计时。
     * \param events 出参：本帧要交给 host 的事件（调用方先 clear）。
     */
    void pump(float dt, ServerEvents& events);

    /** 把一条消息发给所有已完成握手的客户端。 */
    void broadcast(std::span<const std::byte> payload);

    /** 把一条消息发给除 except_id 之外的所有客户端（except_id=0 表示全部）。 */
    void broadcastExcept(std::span<const std::byte> payload, std::uint16_t except_id);

    /** 只发给指定客户端（用于给刚加入的人补方块改动快照）。找不到返回 false。 */
    bool sendTo(std::uint16_t id, std::span<const std::byte> payload);

private:
    struct Peer {
        std::uint16_t id = 0U;
        mc::NetChannel channel;
        std::string name;
        bool hello_done = false;
        float pending_seconds = 0.0F;
        float idle_seconds = 0.0F;
        glm::vec3 position{0.0F};
        bool has_position = false;
    };

    std::uint16_t allocateId();
    void sendWelcome(Peer& peer);
    void dropPeer(std::size_t index, ServerEvents& events);

    mc::NetListener m_listener;
    std::vector<Peer> m_peers;
    std::vector<std::byte> m_inbox;
    std::string m_host_name;  // 房主自己的名字：客户端名单里要能看到它
    std::uint32_t m_seed = 0U;
    float m_spawn_x = 0.0F;
    float m_spawn_y = 0.0F;
    float m_spawn_z = 0.0F;
    std::uint16_t m_next_id = 1U;  ///< 0 永远留给 host 自己。
};

/** 客户端要交给游戏逻辑的事件。 */
struct ClientEvents {
    std::vector<PlayerJoined> joined;
    std::vector<std::uint16_t> left;
    std::vector<RemotePlayerState> states;
    std::vector<BlockEdit> edits;
    std::vector<ItemSpawn> item_spawns;        ///< 服务端下发的掉落物（镜像）。
    std::vector<std::uint16_t> item_despawns;  ///< 超时消失。
    std::vector<ItemTaken> item_taken;         ///< 已被拾取（发起点入包）。
    std::vector<PigSpawn> pig_spawns;          ///< 服务端下发的猪（镜像）。
    std::vector<std::uint16_t> pig_despawns;   ///< 猪被击杀/移除。
    std::vector<PigState> pig_states;          ///< 猪的位置/朝向（10Hz）。
    bool closed = false;
};

/**
 * 客户端：一条连接 + 握手 + 事件泵。
 *
 * `connect()` 内部完成 Hello/Welcome 握手，返回服务端下发的世界种子。
 */
class NetClient {
public:
    NetClient() noexcept = default;
    ~NetClient() = default;

    NetClient(const NetClient&) = delete;
    NetClient& operator=(const NetClient&) = delete;

    /**
     * 连接并握手。
     *
     * \param host 主机名或点分地址。
     * \param port 端口。
     * \param name 玩家名（UTF-8，最多 64 字节）。
     * \param timeout 整个握手的最长等待。
     * \returns 成功时返回握手结果（种子/自己的 id/出生点）。
     */
    Expected<ServerWelcome> connect(std::string_view host, std::uint16_t port, std::string_view name,
                                    float timeout_seconds = 5.0F);

    void close() noexcept;
    [[nodiscard]] bool connected() const noexcept { return m_channel.valid(); }
    [[nodiscard]] std::uint16_t playerId() const noexcept { return m_player_id; }
    [[nodiscard]] std::uint32_t seed() const noexcept { return m_seed; }

    /** 发一条玩家状态。 */
    void sendState(const RemotePlayerState& state);

    /** 请求改一格方块（等 host 回显后才生效）。 */
    void requestEdit(EditAction action, std::int32_t x, std::int32_t y, std::int32_t z, std::uint16_t block);

    /** 请求拾取某件掉落物（服务端校验后发 ItemTaken）。 */
    void requestPickup(std::uint16_t item_id);

    /** 请求丢出一件物品（host 生成实体并广播，客户端等回显）。 */
    void requestDrop(float x, float y, float z, float vx, float vy, float vz, std::uint16_t type, std::uint16_t count);

    /** 非阻塞读消息。 */
    void pump(ClientEvents& events);

private:
    mc::NetChannel m_channel;
    std::vector<std::byte> m_inbox;
    std::uint16_t m_player_id = 0U;
    std::string m_host_name;  // 房主自己的名字：客户端名单里要能看到它
    std::uint32_t m_seed = 0U;
    // 握手期间先于 Welcome 到达的 PlayerJoined（服务器会把在线玩家名字先发过来），
    // 不能丢，否则客户端不知道已经在服务器里的是谁。
    std::vector<PlayerJoined> m_pending_joined;
};

}  // namespace game::net
