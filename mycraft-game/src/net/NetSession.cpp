/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/net/NetSession.h"

#include <MyCraft/core.hpp>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>

#include "game/net/Protocol.h"

namespace game::net {

namespace {

// 会话层日志，和 app 的心跳分开一个模块名。
const mc::Logger g_log{"net"};

bool isType(std::span<const std::byte> payload, MessageType type) {
    return !payload.empty() && payload.front() == static_cast<std::byte>(type);
}

}  // namespace

// ---------------------------------------------------------------------------
// NetServer
// ---------------------------------------------------------------------------

Status NetServer::start(std::string_view bind_host, std::uint16_t port, std::uint32_t seed, std::string_view host_name,
                        float spawn_x, float spawn_y, float spawn_z) {
    m_host_name = std::string(host_name);
    auto listener = mc::NetListener::open(bind_host, port);
    if (!listener) {
        return fail(std::format("监听失败（端口 {}）：{}", port, mc::errorText(listener.error())));
    }
    m_listener = std::move(*listener);
    m_seed = seed;
    m_spawn_x = spawn_x;
    m_spawn_y = spawn_y;
    m_spawn_z = spawn_z;
    m_peers.clear();
    m_next_id = 1U;
    return ok();
}

void NetServer::close() noexcept {
    m_peers.clear();
    m_listener.close();
}

std::uint16_t NetServer::allocateId() {
    const std::uint16_t id = m_next_id;
    ++m_next_id;
    if (m_next_id == 0U) {
        m_next_id = 1U;
    }
    return id;
}

void NetServer::sendWelcome(Peer& peer) {
    // 先把房主自己报给新客户端：否则客户端的在线名单里只有玩家、看不到主机。
    if (!m_host_name.empty()) {
        if (!peer.channel.send(encodePlayerJoined(0U, m_host_name))) {
            g_log.debug("net     : 房主信息发送失败");
        }
    }
    const auto welcome = encodeServerWelcome(m_seed, peer.id, m_spawn_x, m_spawn_y, m_spawn_z);
    if (!peer.channel.send(welcome)) {
        peer.channel.close();
        return;
    }
    // 把已有的名字告诉新来的，方便它显示"谁在线"。
    for (const Peer& other : m_peers) {
        if (other.id != peer.id && other.hello_done) {
            if (!peer.channel.send(encodePlayerJoined(other.id, other.name))) {
                g_log.debug("net     : 在线名单发送失败");
            }
        }
    }
}

void NetServer::dropPeer(std::size_t index, ServerEvents& events) {
    const std::uint16_t id = m_peers[index].id;
    m_peers.erase(m_peers.begin() + static_cast<std::ptrdiff_t>(index));
    events.left.push_back(id);
    const auto left = encodePlayerLeft(id);
    broadcast(left);
}

void NetServer::broadcast(std::span<const std::byte> payload) {
    broadcastExcept(payload, 0U);
}

void NetServer::broadcastExcept(std::span<const std::byte> payload, std::uint16_t except_id) {
    for (Peer& peer : m_peers) {
        if (!peer.hello_done || peer.id == except_id) {
            continue;
        }
        if (!peer.channel.send(payload)) {
            peer.channel.close();
        }
    }
}

bool NetServer::sendTo(std::uint16_t id, std::span<const std::byte> payload) {
    for (Peer& peer : m_peers) {
        if (peer.hello_done && peer.id == id) {
            return peer.channel.send(payload).has_value();
        }
    }
    return false;
}

void NetServer::pump(float dt, ServerEvents& events) {
    if (!m_listener.valid()) {
        return;
    }

    // 1. 接受新连接（最多 kMaxPeers 个）。
    while (m_peers.size() < kMaxPeers) {
        mc::NetChannel channel;
        const mc::NetPoll poll = m_listener.accept(channel, std::chrono::milliseconds{0});
        if (poll != mc::NetPoll::Message) {
            break;
        }
        Peer peer;
        peer.id = allocateId();
        peer.channel = std::move(channel);
        m_peers.push_back(std::move(peer));
    }

    // 2. 读消息。
    for (std::size_t i = 0; i < m_peers.size();) {
        Peer& peer = m_peers[i];
        mc::NetPoll poll = peer.channel.receive(m_inbox, std::chrono::milliseconds{0});
        if (poll == mc::NetPoll::Closed) {
            if (peer.hello_done) {
                g_log.info("net     : 客户端 {}（{}）断开", peer.id, peer.name);
            }
            dropPeer(i, events);
            continue;
        }
        if (poll == mc::NetPoll::Empty) {
            peer.idle_seconds += dt;
            if (!peer.hello_done) {
                peer.pending_seconds += dt;
                if (peer.pending_seconds > 5.0F) {
                    dropPeer(i, events);
                    continue;
                }
            } else if (peer.idle_seconds > kPeerTimeout) {
                dropPeer(i, events);
                continue;
            }
            ++i;
            continue;
        }

        // 收到消息：先复位空闲计时。
        peer.idle_seconds = 0.0F;
        const std::span<const std::byte> payload(m_inbox);
        if (!peer.hello_done) {
            if (!isType(payload, MessageType::ClientHello)) {
                dropPeer(i, events);  // 未握手先发别的一律当协议错误
                continue;
            }
            auto hello = decodeClientHello(payload.subspan(1U));
            if (!hello) {
                if (!peer.channel.send(encodeServerReject("hello 格式错误"))) {
                    g_log.debug("net     : 拒绝消息发送失败");
                }
                dropPeer(i, events);
                continue;
            }
            if (hello->version != kProtocolVersion) {
                if (!peer.channel.send(encodeServerReject("协议版本不一致"))) {
                    g_log.debug("net     : 拒绝消息发送失败");
                }
                dropPeer(i, events);
                continue;
            }
            peer.name = hello->name.empty() ? "player" : hello->name;
            peer.hello_done = true;
            sendWelcome(peer);
            events.joined.push_back(PlayerJoined{peer.id, peer.name});
            const auto joined = encodePlayerJoined(peer.id, peer.name);
            broadcast(joined);
            g_log.info("net     : 客户端 {}（{}）加入", peer.id, peer.name);
            ++i;
            continue;
        }

        const auto type = static_cast<MessageType>(static_cast<std::uint8_t>(payload.front()));
        switch (type) {
            case MessageType::PlayerState: {
                auto state = decodePlayerState(payload.subspan(1U));
                if (state) {
                    peer.position = glm::vec3(state->x, state->y, state->z);
                    peer.has_position = true;
                    events.states.push_back(*state);
                    // 转发给其它客户端：它们要看到这个人的移动。
                    const auto bytes = encodePlayerState(*state);
                    broadcastExcept(bytes, peer.id);
                }
                break;
            }
            case MessageType::BlockEditRequest: {
                auto request = decodeBlockEditRequest(payload.subspan(1U));
                if (request) {
                    request->player_id = peer.id;
                    events.edits.push_back(*request);
                    g_log.debug("net     : 客户端 {} 请求改方块 ({},{},{}) -> {}", peer.id, request->x, request->y,
                                request->z, request->block);
                }
                break;
            }
            case MessageType::ItemPickupRequest: {
                auto request = decodeItemPickupRequest(payload.subspan(1U));
                if (request) {
                    request->player_id = peer.id;
                    events.item_requests.push_back(*request);
                }
                break;
            }
            case MessageType::ItemDropRequest: {
                auto request = decodeItemDropRequest(payload.subspan(1U));
                if (request) {
                    request->player_id = peer.id;
                    events.item_drops.push_back(*request);
                }
                break;
            }
            default:
                // 未知类型：忽略，便于以后加消息不打断老客户端。
                break;
        }
        ++i;
    }
}

// ---------------------------------------------------------------------------
// NetClient
// ---------------------------------------------------------------------------

Expected<ServerWelcome> NetClient::connect(std::string_view host, std::uint16_t port, std::string_view name,
                                           float timeout_seconds) {
    auto channel = mc::NetChannel::connect(host, port, std::chrono::milliseconds{5000});
    if (!channel) {
        return failAs<ServerWelcome>(std::format("连接 {}:{} 失败：{}", host, port, mc::errorText(channel.error())));
    }
    m_channel = std::move(*channel);
    m_player_id = 0U;
    m_seed = 0U;

    const auto hello = encodeClientHello(name);
    if (!m_channel.send(hello)) {
        return failAs<ServerWelcome>("发送 hello 失败");
    }

    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds{static_cast<int>(std::clamp(timeout_seconds, 0.5F, 30.0F) * 1000.0F)};
    while (std::chrono::steady_clock::now() < deadline) {
        std::vector<std::byte> inbox;
        const mc::NetPoll poll = m_channel.receive(inbox, std::chrono::milliseconds{50});
        if (poll == mc::NetPoll::Closed) {
            m_channel.close();
            return failAs<ServerWelcome>("握手期间连接被关闭");
        }
        if (poll != mc::NetPoll::Message || inbox.empty()) {
            continue;
        }
        const std::span<const std::byte> payload(inbox);
        if (isType(payload, MessageType::ServerReject)) {
            auto reason = decodeServerReject(payload.subspan(1U));
            m_channel.close();
            return failAs<ServerWelcome>(std::format("服务器拒绝连接：{}", reason ? *reason : std::string("原因未知")));
        }
        if (isType(payload, MessageType::ServerWelcome)) {
            auto welcome = decodeServerWelcome(payload.subspan(1U));
            if (!welcome) {
                m_channel.close();
                return failAs<ServerWelcome>("welcome 解码失败");
            }
            if (welcome->version != kProtocolVersion) {
                m_channel.close();
                return failAs<ServerWelcome>(
                    std::format("协议版本不一致（服务器 {} / 本地 {}）", welcome->version, kProtocolVersion));
            }
            m_player_id = welcome->player_id;
            m_seed = welcome->seed;
            return *welcome;
        }
        // 握手完成前会先收到服务器发来的在线玩家名单；攒下来交给 pump()，
        // 否则客户端要等下一次有人加入才知道服务器里还有谁。
        if (isType(payload, MessageType::PlayerJoined)) {
            if (auto joined = decodePlayerJoined(payload.subspan(1U))) {
                m_pending_joined.push_back(*joined);
            }
        }
    }
    m_channel.close();
    return failAs<ServerWelcome>("等待 Welcome 超时");
}

void NetClient::close() noexcept {
    m_channel.close();
}

void NetClient::sendState(const RemotePlayerState& state) {
    if (!m_channel.valid()) {
        return;
    }
    const auto bytes = encodePlayerState(state);
    if (!m_channel.send(bytes)) {
        m_channel.close();
    }
}

void NetClient::requestEdit(EditAction action, std::int32_t x, std::int32_t y, std::int32_t z, std::uint16_t block) {
    if (!m_channel.valid()) {
        return;
    }
    const auto bytes = encodeBlockEditRequest(action, x, y, z, block);
    if (!m_channel.send(bytes)) {
        m_channel.close();
    }
}

void NetClient::requestPickup(std::uint16_t item_id) {
    if (!m_channel.valid()) {
        return;
    }
    const auto bytes = encodeItemPickupRequest(item_id);
    if (!m_channel.send(bytes)) {
        m_channel.close();
    }
}

void NetClient::requestDrop(float x, float y, float z, float vx, float vy, float vz, std::uint16_t type,
                            std::uint16_t count) {
    if (!m_channel.valid()) {
        return;
    }
    const auto bytes = encodeItemDropRequest(x, y, z, vx, vy, vz, type, count);
    if (!m_channel.send(bytes)) {
        m_channel.close();
    }
}

void NetClient::pump(ClientEvents& events) {
    if (!m_channel.valid()) {
        return;
    }
    // 先把握手期间攒下的在线名单交给调用方（它们早于任何实时事件）。
    if (!m_pending_joined.empty()) {
        events.joined.insert(events.joined.end(), m_pending_joined.begin(), m_pending_joined.end());
        m_pending_joined.clear();
    }
    for (;;) {
        const mc::NetPoll poll = m_channel.receive(m_inbox, std::chrono::milliseconds{0});
        if (poll == mc::NetPoll::Closed) {
            events.closed = true;
            m_channel.close();
            return;
        }
        if (poll != mc::NetPoll::Message || m_inbox.empty()) {
            return;
        }
        const std::span<const std::byte> payload(m_inbox);
        if (payload.size() < 1U) {
            continue;
        }
        const auto type = static_cast<MessageType>(static_cast<std::uint8_t>(payload.front()));
        switch (type) {
            case MessageType::PlayerJoined:
                if (auto joined = decodePlayerJoined(payload.subspan(1U))) {
                    events.joined.push_back(*joined);
                }
                break;
            case MessageType::PlayerLeft:
                if (auto id = decodePlayerLeft(payload.subspan(1U))) {
                    events.left.push_back(*id);
                }
                break;
            case MessageType::PlayerState:
                if (auto state = decodePlayerState(payload.subspan(1U))) {
                    events.states.push_back(*state);
                }
                break;
            case MessageType::BlockEdit:
                if (auto edit = decodeBlockEdit(payload.subspan(1U))) {
                    events.edits.push_back(*edit);
                }
                break;
            case MessageType::ItemSpawn:
                if (auto spawn = decodeItemSpawn(payload.subspan(1U))) {
                    events.item_spawns.push_back(*spawn);
                }
                break;
            case MessageType::ItemDespawn:
                if (auto id = decodeItemDespawn(payload.subspan(1U))) {
                    events.item_despawns.push_back(*id);
                }
                break;
            case MessageType::ItemTaken:
                if (auto taken = decodeItemTaken(payload.subspan(1U))) {
                    events.item_taken.push_back(*taken);
                }
                break;
            case MessageType::PigSpawn:
                if (auto spawn = decodePigSpawn(payload.subspan(1U))) {
                    events.pig_spawns.push_back(*spawn);
                }
                break;
            case MessageType::PigDespawn:
                if (auto id = decodePigDespawn(payload.subspan(1U))) {
                    events.pig_despawns.push_back(*id);
                }
                break;
            case MessageType::PigState:
                if (auto state = decodePigState(payload.subspan(1U))) {
                    events.pig_states.push_back(*state);
                }
                break;
            default:
                break;
        }
    }
}

}  // namespace game::net
