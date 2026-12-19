#include "game/app/Pigs.h"

#include <MyCraft/core.hpp>

#include "game/net/NetSession.h"
#include "game/net/Protocol.h"

namespace mg::app {

namespace {
const mc::Logger g_log{"app"};
}  // namespace

bool damagePig(mg::entity::PigWorld& pigs, mg::entity::EntityWorld& items, const mc::GameData& data,
               mg::net::NetServer* server, std::unordered_set<std::uint16_t>& announced, std::size_t index,
               const glm::vec3& direction) {
    if (index >= pigs.pigs().size()) {
        return false;
    }
    const glm::vec3 center = pigs.pigs()[index].position + glm::vec3(0.0F, 0.45F, 0.0F);
    const std::uint16_t net_id = pigs.pigs()[index].net_id;
    const bool died = pigs.hit(index, direction);
    if (died) {
        const mc::ItemDefinition* pork = data.FindItem("mycraft:porkchop");
        if (pork != nullptr) {
            const mc::ItemStack stack = mc::MakeItemStack(data, pork->id, 1);
            const std::uint16_t id = items.spawnItem(center, stack);
            if (server && server->running() && id != 0U) {
                server->broadcast(mg::net::encodeItemSpawn(id, center.x, center.y, center.z, stack.type,
                                                             static_cast<std::uint16_t>(stack.count)));
            }
            g_log.info("猪被击杀：掉落 {}（场上 {} 件掉落物）", data.DisplayNameForItem(pork->id),
                       items.items().size());
        } else {
            g_log.info("猪被击杀（物品表里没有 mycraft:porkchop）");
        }
        pigs.erase(index);
        if (server && server->running() && net_id != 0U) {
            announced.erase(net_id);
            server->broadcast(mg::net::encodePigDespawn(net_id));
        }
    } else {
        g_log.info("猪受击：剩 {} 血，闪红 {:.2f}s", pigs.pigs()[index].health, pigs.pigs()[index].flash_seconds);
    }
    return died;
}

void spawnPigs(mg::entity::PigWorld& pigs, mg::world::TerrainWorld& terrain, bool net_connected,
               std::uint32_t world_seed, float animation_base, const glm::vec3& spawn_center) {
    pigs.clear();
    // 联机客户端不生成本地猪：AI 只在 host 上跑，客户端靠 PigSpawn 镜像。
    if (net_connected) {
        return;
    }
    for (int i = 0; i < 3; ++i) {
        const glm::vec3 near(spawn_center.x + static_cast<float>(i * 2 - 2), spawn_center.y, spawn_center.z - 3.0F);
        pigs.spawn_on_ground(terrain, near, glm::vec2(spawn_center.x, spawn_center.z),
                             1.0F + static_cast<float>(i) * 0.5F,
                             world_seed + static_cast<std::uint32_t>(i + 1) * 1337U, animation_base);
    }
    g_log.info("pig     : 生成 {}/3 只（出生点附近）", pigs.pigs().size());
}

}  // namespace mg::app