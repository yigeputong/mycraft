// 猪的交互：受击结算与出生点生成。
#pragma once

#include <MyCraft/data.hpp>
#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "game/entity/EntityWorld.h"
#include "game/entity/PigWorld.h"
#include "game/world/TerrainWorld.h"

namespace game::net {
class NetServer;
}  // namespace game::net

namespace game::app {

// 结算一次攻击：掉血、闪红/击退；死亡时生成猪排掉落、广播并移除。
// 返回是否击杀。
bool damagePig(game::entity::PigWorld& pigs, game::entity::EntityWorld& items, const mc::GameData& data,
               game::net::NetServer* server, std::unordered_set<std::uint16_t>& announced, std::size_t index,
               const glm::vec3& direction);

// 在出生点附近生成 3 只猪；联机客户端不生成（AI 只在 host 上跑）。
void spawnPigs(game::entity::PigWorld& pigs, game::world::TerrainWorld& terrain, bool net_connected,
               std::uint32_t world_seed, float animation_base, const glm::vec3& spawn_center);

}  // namespace game::app
