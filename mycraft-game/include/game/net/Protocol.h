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
 * `mycraft-next` 的联机协议：每条消息 = 1 字节类型 + 小端字段。
 *
 * 这里只做"结构 <-> 字节"的编解码，不碰套接字、不关心谁发给谁。传输层用
 * `mc::NetChannel`（它自带 4 字节大端长度前缀分帧），所以这里不需要再帧化。
 *
 * 设计取舍：
 * - 全部小端、没有结构体内存布局依赖，跨编译器/平台都稳定；
 * - 字符串用 u16 长度前缀，上限 64 字节（玩家名够用）；
 * - 解码一律返回 `Expected<T>`，截断/类型错/版本不符都变成错误而不是崩；
 * - 版本号放在 Hello/Welcome 里而不是帧头——以后加字段只改消息体。
 *
 * \since This header is available since MyCraft 0.5.0.
 */

#pragma once

#include <MyCraft/core.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace game::net {

// 引擎的错误类型在 mc 命名空间；协议解析直接复用。
using mc::Expected;
using mc::failAs;

/** 协议版本。任何不兼容的字段变化都要 +1。 */
inline constexpr std::uint16_t kProtocolVersion = 1U;

/** 玩家名长度上限（UTF-8 字节）。 */
inline constexpr std::size_t kMaxPlayerNameBytes = 64U;

/** 单条消息类型。 */
enum class MessageType : std::uint8_t {
    ClientHello = 0x01U,      ///< 客户端 → 服务端：版本 + 名字。
    ServerWelcome = 0x02U,    ///< 服务端 → 客户端：版本 + 种子 + 自己的 id + 出生点。
    ServerReject = 0x03U,     ///< 服务端 → 客户端：拒绝原因（版本不符/满员）。
    PlayerJoined = 0x04U,     ///< 服务端 → 客户端：新玩家加入。
    PlayerLeft = 0x05U,       ///< 服务端 → 客户端：玩家离开。
    PlayerState = 0x06U,      ///< 双向：玩家位置/朝向。
    BlockEdit = 0x07U,        ///< 服务端 → 客户端：某格方块被改（权威结果）。
    BlockEditRequest = 0x08U, ///< 客户端 → 服务端：请求改一格。
    ItemSpawn = 0x09U,        ///< 服务端 → 客户端：某件掉落物出现（带权威 id）。
    ItemDespawn = 0x0AU,      ///< 服务端 → 客户端：某件掉落物消失（超时）。
    ItemPickupRequest = 0x0BU,///< 客户端 → 服务端：请求拾取某件掉落物。
    ItemTaken = 0x0CU,        ///< 服务端 → 客户端：某件掉落物已被拾取（发起点入包）。
    ItemDropRequest = 0x0DU,  ///< 客户端 → 服务端：请求丢出一件物品（host 生成并分配 id）。
    PigSpawn = 0x0EU,         ///< 服务端 → 客户端：一只猪出现（带权威 id）。
    PigDespawn = 0x0FU,       ///< 服务端 → 客户端：一只猪消失（被击杀）。
    PigState = 0x10U,         ///< 服务端 → 客户端：猪的位置/朝向（10Hz）。
};

/** PlayerState 的位标志。 */
inline constexpr std::uint8_t kStateFlagFlying = 1U << 0U;
/** PlayerState 的位标志：本地玩家在走（用于远端动画）。 */
inline constexpr std::uint8_t kStateFlagWalking = 1U << 1U;

/** 方块改动的动作（请求里用）。 */
enum class EditAction : std::uint8_t {
    Break = 0U,
    Place = 1U,
};

/** 网络上的玩家状态。position 是脚底中心。 */
struct RemotePlayerState {
    std::uint16_t id = 0U;
    float x = 0.0F;
    float y = 0.0F;
    float z = 0.0F;
    float yaw_degrees = 0.0F;
    float pitch_degrees = 0.0F;
    std::uint8_t flags = 0U;
};

// ---------------------------------------------------------------------------
// 编码
// ---------------------------------------------------------------------------

/** 追加一个小端整数/浮点。 */
inline void appendU8(std::vector<std::byte>& out, std::uint8_t value) {
    out.push_back(static_cast<std::byte>(value));
}

inline void appendU16(std::vector<std::byte>& out, std::uint16_t value) {
    out.push_back(static_cast<std::byte>(value & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
}

inline void appendU32(std::vector<std::byte>& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::byte>((value >> (8U * static_cast<unsigned>(i))) & 0xFFU));
    }
}

inline void appendI32(std::vector<std::byte>& out, std::int32_t value) {
    appendU32(out, static_cast<std::uint32_t>(value));
}

inline void appendF32(std::vector<std::byte>& out, float value) {
    std::uint32_t bits = 0U;
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    appendU32(out, bits);
}

inline void appendString(std::vector<std::byte>& out, std::string_view text) {
    const std::size_t length = std::min(text.size(), kMaxPlayerNameBytes);
    appendU16(out, static_cast<std::uint16_t>(length));
    out.insert(out.end(), reinterpret_cast<const std::byte*>(text.data()),
               reinterpret_cast<const std::byte*>(text.data()) + length);
}

/** 每条消息都以 1 字节类型开头。 */
inline void appendHeader(std::vector<std::byte>& out, MessageType type) {
    appendU8(out, static_cast<std::uint8_t>(type));
}

// ---------------------------------------------------------------------------
// 解码
// ---------------------------------------------------------------------------

/** 一个只读游标，越界就返回 false。 */
class Reader {
public:
    explicit Reader(std::span<const std::byte> data) : m_data(data) {}

    [[nodiscard]] bool empty() const noexcept { return m_offset >= m_data.size(); }
    [[nodiscard]] std::size_t remaining() const noexcept { return m_data.size() - m_offset; }

    bool readU8(std::uint8_t& out) {
        if (remaining() < 1U) {
            return false;
        }
        out = static_cast<std::uint8_t>(m_data[m_offset++]);
        return true;
    }

    bool readU16(std::uint16_t& out) {
        if (remaining() < 2U) {
            return false;
        }
        out = static_cast<std::uint16_t>(static_cast<std::uint8_t>(m_data[m_offset]) |
                                         (static_cast<std::uint16_t>(static_cast<std::uint8_t>(m_data[m_offset + 1])) << 8U));
        m_offset += 2U;
        return true;
    }

    bool readU32(std::uint32_t& out) {
        if (remaining() < 4U) {
            return false;
        }
        out = 0U;
        for (int i = 0; i < 4; ++i) {
            out |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(m_data[m_offset + static_cast<std::size_t>(i)]))
                   << (8U * static_cast<unsigned>(i));
        }
        m_offset += 4U;
        return true;
    }

    bool readI32(std::int32_t& out) {
        std::uint32_t bits = 0U;
        if (!readU32(bits)) {
            return false;
        }
        out = static_cast<std::int32_t>(bits);
        return true;
    }

    bool readF32(float& out) {
        std::uint32_t bits = 0U;
        if (!readU32(bits)) {
            return false;
        }
        std::memcpy(&out, &bits, sizeof(bits));
        return true;
    }

    bool readString(std::string& out, std::size_t max_bytes = kMaxPlayerNameBytes) {
        std::uint16_t length = 0U;
        if (!readU16(length)) {
            return false;
        }
        if (length > max_bytes || remaining() < length) {
            return false;
        }
        out.assign(reinterpret_cast<const char*>(m_data.data() + m_offset), length);
        m_offset += length;
        return true;
    }

private:
    std::span<const std::byte> m_data;
    std::size_t m_offset = 0U;
};

// ---------------------------------------------------------------------------
// 具体消息
// ---------------------------------------------------------------------------

inline std::vector<std::byte> encodeClientHello(std::string_view name) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::ClientHello);
    appendU16(out, kProtocolVersion);
    appendString(out, name);
    return out;
}

struct ClientHello {
    std::uint16_t version = 0U;
    std::string name;
};

inline Expected<ClientHello> decodeClientHello(std::span<const std::byte> payload) {
    Reader reader(payload);
    ClientHello hello;
    if (!reader.readU16(hello.version) || !reader.readString(hello.name)) {
        return failAs<ClientHello>("client hello 截断或名字超长");
    }
    return hello;
}

inline std::vector<std::byte> encodeServerWelcome(std::uint32_t seed, std::uint16_t player_id,
                                                  float spawn_x, float spawn_y, float spawn_z) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::ServerWelcome);
    appendU16(out, kProtocolVersion);
    appendU32(out, seed);
    appendU16(out, player_id);
    appendF32(out, spawn_x);
    appendF32(out, spawn_y);
    appendF32(out, spawn_z);
    return out;
}

struct ServerWelcome {
    std::uint16_t version = 0U;
    std::uint32_t seed = 0U;
    std::uint16_t player_id = 0U;
    float spawn_x = 0.0F;
    float spawn_y = 0.0F;
    float spawn_z = 0.0F;
};

inline Expected<ServerWelcome> decodeServerWelcome(std::span<const std::byte> payload) {
    Reader reader(payload);
    ServerWelcome welcome;
    if (!reader.readU16(welcome.version) || !reader.readU32(welcome.seed) ||
        !reader.readU16(welcome.player_id) || !reader.readF32(welcome.spawn_x) ||
        !reader.readF32(welcome.spawn_y) || !reader.readF32(welcome.spawn_z)) {
        return failAs<ServerWelcome>("server welcome 截断");
    }
    return welcome;
}

inline std::vector<std::byte> encodeServerReject(std::string_view reason) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::ServerReject);
    appendString(out, reason);
    return out;
}

inline Expected<std::string> decodeServerReject(std::span<const std::byte> payload) {
    Reader reader(payload);
    std::string reason;
    if (!reader.readString(reason, 256U)) {
        return failAs<std::string>("server reject 截断");
    }
    return reason;
}

inline std::vector<std::byte> encodePlayerJoined(std::uint16_t id, std::string_view name) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::PlayerJoined);
    appendU16(out, id);
    appendString(out, name);
    return out;
}

struct PlayerJoined {
    std::uint16_t id = 0U;
    std::string name;
};

inline Expected<PlayerJoined> decodePlayerJoined(std::span<const std::byte> payload) {
    Reader reader(payload);
    PlayerJoined joined;
    if (!reader.readU16(joined.id) || !reader.readString(joined.name)) {
        return failAs<PlayerJoined>("player joined 截断");
    }
    return joined;
}

inline std::vector<std::byte> encodePlayerLeft(std::uint16_t id) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::PlayerLeft);
    appendU16(out, id);
    return out;
}

inline Expected<std::uint16_t> decodePlayerLeft(std::span<const std::byte> payload) {
    Reader reader(payload);
    std::uint16_t id = 0U;
    if (!reader.readU16(id)) {
        return failAs<std::uint16_t>("player left 截断");
    }
    return id;
}

inline std::vector<std::byte> encodePlayerState(const RemotePlayerState& state) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::PlayerState);
    appendU16(out, state.id);
    appendF32(out, state.x);
    appendF32(out, state.y);
    appendF32(out, state.z);
    appendF32(out, state.yaw_degrees);
    appendF32(out, state.pitch_degrees);
    appendU8(out, state.flags);
    return out;
}

inline Expected<RemotePlayerState> decodePlayerState(std::span<const std::byte> payload) {
    Reader reader(payload);
    RemotePlayerState state;
    if (!reader.readU16(state.id) || !reader.readF32(state.x) || !reader.readF32(state.y) ||
        !reader.readF32(state.z) || !reader.readF32(state.yaw_degrees) ||
        !reader.readF32(state.pitch_degrees) || !reader.readU8(state.flags)) {
        return failAs<RemotePlayerState>("player state 截断");
    }
    return state;
}

inline std::vector<std::byte> encodeBlockEdit(std::int32_t x, std::int32_t y, std::int32_t z,
                                              std::uint16_t block) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::BlockEdit);
    appendI32(out, x);
    appendI32(out, y);
    appendI32(out, z);
    appendU16(out, block);
    return out;
}

struct BlockEdit {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t z = 0;
    std::uint16_t block = 0U;
};

inline Expected<BlockEdit> decodeBlockEdit(std::span<const std::byte> payload) {
    Reader reader(payload);
    BlockEdit edit;
    if (!reader.readI32(edit.x) || !reader.readI32(edit.y) || !reader.readI32(edit.z) ||
        !reader.readU16(edit.block)) {
        return failAs<BlockEdit>("block edit 截断");
    }
    return edit;
}

inline std::vector<std::byte> encodeBlockEditRequest(EditAction action, std::int32_t x, std::int32_t y,
                                                     std::int32_t z, std::uint16_t block) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::BlockEditRequest);
    appendU8(out, static_cast<std::uint8_t>(action));
    appendI32(out, x);
    appendI32(out, y);
    appendI32(out, z);
    appendU16(out, block);
    return out;
}

struct BlockEditRequest {
    EditAction action = EditAction::Break;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t z = 0;
    std::uint16_t block = 0U;
    /// 发起者 id：不参与序列化，服务端按连接补齐，供 host 做距离校验。
    std::uint16_t player_id = 0U;
};

inline Expected<BlockEditRequest> decodeBlockEditRequest(std::span<const std::byte> payload) {
    Reader reader(payload);
    std::uint8_t action = 0U;
    BlockEditRequest request;
    if (!reader.readU8(action) || !reader.readI32(request.x) || !reader.readI32(request.y) ||
        !reader.readI32(request.z) || !reader.readU16(request.block)) {
        return failAs<BlockEditRequest>("block edit request 截断");
    }
    if (action > static_cast<std::uint8_t>(EditAction::Place)) {
        return failAs<BlockEditRequest>("block edit request 动作非法");
    }
    request.action = static_cast<EditAction>(action);
    return request;
}

// ---------------------------------------------------------------------------
// 掉落物同步：host 是权威，客户端只镜像。id 由 host 的 EntityWorld 分配。
// ---------------------------------------------------------------------------

inline std::vector<std::byte> encodeItemSpawn(std::uint16_t id, float x, float y, float z,
                                              std::uint16_t type, std::uint16_t count) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::ItemSpawn);
    appendU16(out, id);
    appendF32(out, x);
    appendF32(out, y);
    appendF32(out, z);
    appendU16(out, type);
    appendU16(out, count);
    return out;
}

struct ItemSpawn {
    std::uint16_t id = 0U;
    float x = 0.0F;
    float y = 0.0F;
    float z = 0.0F;
    std::uint16_t type = 0U;
    std::uint16_t count = 0U;
};

inline Expected<ItemSpawn> decodeItemSpawn(std::span<const std::byte> payload) {
    Reader reader(payload);
    ItemSpawn spawn;
    if (!reader.readU16(spawn.id) || !reader.readF32(spawn.x) || !reader.readF32(spawn.y) ||
        !reader.readF32(spawn.z) || !reader.readU16(spawn.type) || !reader.readU16(spawn.count)) {
        return failAs<ItemSpawn>("item spawn 截断");
    }
    return spawn;
}

inline std::vector<std::byte> encodeItemDespawn(std::uint16_t id) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::ItemDespawn);
    appendU16(out, id);
    return out;
}

inline Expected<std::uint16_t> decodeItemDespawn(std::span<const std::byte> payload) {
    Reader reader(payload);
    std::uint16_t id = 0U;
    if (!reader.readU16(id)) {
        return failAs<std::uint16_t>("item despawn 截断");
    }
    return id;
}

inline std::vector<std::byte> encodeItemPickupRequest(std::uint16_t id) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::ItemPickupRequest);
    appendU16(out, id);
    return out;
}

struct ItemPickupRequest {
    std::uint16_t id = 0U;
    /// 发起者 id：不参与序列化，服务端按连接补齐。
    std::uint16_t player_id = 0U;
};

inline Expected<ItemPickupRequest> decodeItemPickupRequest(std::span<const std::byte> payload) {
    Reader reader(payload);
    ItemPickupRequest request;
    if (!reader.readU16(request.id)) {
        return failAs<ItemPickupRequest>("item pickup request 截断");
    }
    return request;
}

inline std::vector<std::byte> encodeItemTaken(std::uint16_t id, std::uint16_t type,
                                              std::uint16_t count) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::ItemTaken);
    appendU16(out, id);
    appendU16(out, type);
    appendU16(out, count);
    return out;
}

struct ItemTaken {
    std::uint16_t id = 0U;
    std::uint16_t type = 0U;
    std::uint16_t count = 0U;
};

inline Expected<ItemTaken> decodeItemTaken(std::span<const std::byte> payload) {
    Reader reader(payload);
    ItemTaken taken;
    if (!reader.readU16(taken.id) || !reader.readU16(taken.type) || !reader.readU16(taken.count)) {
        return failAs<ItemTaken>("item taken 截断");
    }
    return taken;
}

inline std::vector<std::byte> encodeItemDropRequest(float x, float y, float z, float vx, float vy,
                                                    float vz, std::uint16_t type, std::uint16_t count) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::ItemDropRequest);
    appendF32(out, x);
    appendF32(out, y);
    appendF32(out, z);
    appendF32(out, vx);
    appendF32(out, vy);
    appendF32(out, vz);
    appendU16(out, type);
    appendU16(out, count);
    return out;
}

struct ItemDropRequest {
    float x = 0.0F;
    float y = 0.0F;
    float z = 0.0F;
    float vx = 0.0F;
    float vy = 1.2F;
    float vz = 0.0F;
    std::uint16_t type = 0U;
    std::uint16_t count = 1U;
    /// 发起者 id：不参与序列化，服务端按连接补齐。
    std::uint16_t player_id = 0U;
};

inline Expected<ItemDropRequest> decodeItemDropRequest(std::span<const std::byte> payload) {
    Reader reader(payload);
    ItemDropRequest request;
    if (!reader.readF32(request.x) || !reader.readF32(request.y) || !reader.readF32(request.z) ||
        !reader.readF32(request.vx) || !reader.readF32(request.vy) || !reader.readF32(request.vz) ||
        !reader.readU16(request.type) || !reader.readU16(request.count)) {
        return failAs<ItemDropRequest>("item drop request 截断");
    }
    if (request.count == 0U) {
        return failAs<ItemDropRequest>("item drop request 数量为 0");
    }
    return request;
}

// ---------------------------------------------------------------------------
// 猪（实体同步）
//
// 猪只在 host 上跑 AI，客户端按 10Hz 的 PigState 插值显示；id 由 host 分配，
// 和掉落物一样不复用。协议里只带位置和朝向，血量/受击闪红属于表现层，暂不同步。
// ---------------------------------------------------------------------------

inline std::vector<std::byte> encodePigSpawn(std::uint16_t id, float x, float y, float z, float yaw_degrees) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::PigSpawn);
    appendU16(out, id);
    appendF32(out, x);
    appendF32(out, y);
    appendF32(out, z);
    appendF32(out, yaw_degrees);
    return out;
}

struct PigSpawn {
    std::uint16_t id = 0U;
    float x = 0.0F;
    float y = 0.0F;
    float z = 0.0F;
    float yaw_degrees = 0.0F;
};

inline Expected<PigSpawn> decodePigSpawn(std::span<const std::byte> payload) {
    Reader reader(payload);
    PigSpawn spawn;
    if (!reader.readU16(spawn.id) || !reader.readF32(spawn.x) || !reader.readF32(spawn.y) ||
        !reader.readF32(spawn.z) || !reader.readF32(spawn.yaw_degrees)) {
        return failAs<PigSpawn>("pig spawn 截断");
    }
    return spawn;
}

inline std::vector<std::byte> encodePigDespawn(std::uint16_t id) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::PigDespawn);
    appendU16(out, id);
    return out;
}

inline Expected<std::uint16_t> decodePigDespawn(std::span<const std::byte> payload) {
    Reader reader(payload);
    std::uint16_t id = 0U;
    if (!reader.readU16(id)) {
        return failAs<std::uint16_t>("pig despawn 截断");
    }
    return id;
}

inline std::vector<std::byte> encodePigState(std::uint16_t id, float x, float y, float z, float yaw_degrees) {
    std::vector<std::byte> out;
    appendHeader(out, MessageType::PigState);
    appendU16(out, id);
    appendF32(out, x);
    appendF32(out, y);
    appendF32(out, z);
    appendF32(out, yaw_degrees);
    return out;
}

struct PigState {
    std::uint16_t id = 0U;
    float x = 0.0F;
    float y = 0.0F;
    float z = 0.0F;
    float yaw_degrees = 0.0F;
};

inline Expected<PigState> decodePigState(std::span<const std::byte> payload) {
    Reader reader(payload);
    PigState state;
    if (!reader.readU16(state.id) || !reader.readF32(state.x) || !reader.readF32(state.y) ||
        !reader.readF32(state.z) || !reader.readF32(state.yaw_degrees)) {
        return failAs<PigState>("pig state 截断");
    }
    return state;
}

}  // namespace game::net
