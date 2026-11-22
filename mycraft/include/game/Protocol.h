#pragma once
#include <cstdint>
#include <glm/glm.hpp>
#include <string>

namespace game::net {

// 协议版本：客户端与服务端的报文布局必须一致。
// 任何字段的增删改都要 +1。版本不匹配时服务端会发 ServerDisconnect 说明原因，
// 并把该连接加入拒绝名单，不再处理它的任何消息。
constexpr uint16_t PROTOCOL_VERSION = 1;

enum class MessageType : uint8_t {
    // 客户端 → 服务端
    PlayerInput,
    ChunkRequest,
    ClientHello,  // [u16 version][u8 nameLen][name bytes]

    // 服务端 → 客户端
    PlayerId,
    WorldState,
    ChunkData,      // | 4bype cx | 4byte cy | 4096byte data |
    BlockChange,    // | 4bype bx | 4bype by | 4bype bz | 2bype blockId |
    EntitySpawn,    // [u32 id][vec3 pos][u16 itemId]  itemId 是物品 id，不是方块 id
    EntityDestroy,  // [u32 id][u8 reason] reason: 0=超时消失 1=被捡走
    EntityUpdate,
    ServerInfo,        // [u32 seed][vec3 spawn]
    ClickContainer,    // C -> S: 点击格子
    InventoryUpdate,   // S -> C: 全量同步背包
    SetSlot,           // S -> C: 单格同步 (可选，先用全量)
    ServerDisconnect,  // S -> C: [u8 reasonLen][reason bytes]，之后客户端应主动断开
};

struct PlayerInput {
    glm::vec3 moveDir{0.0f};  // 世界方向（已归一化）
    glm::vec2 look{0.0f};     // yaw/pitch（弧度，用于服务端逻辑）
    bool jump = false;
    bool dig = false;    // 挖
    bool place = false;  // 放
    // 客户端提议放置的物品 id（ItemId）。服务端自己解析成 placeBlock 再校验，
    // 所以客户端报什么数字都无法凭空造出方块。
    uint16_t placeItem = 0;
    bool fly = false;
};

struct PlayerState {
    uint32_t id = 0;
    std::string name;
    glm::vec3 position{0.0f};
    float yaw = 0.0f;
    float pitch = 0.0f;
};

[[maybe_unused]] constexpr float PLAYER_MOVE_SPEED = 8.0f;

}  // namespace game::net