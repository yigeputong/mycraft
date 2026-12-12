/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/entity/EntityWorld.h"

#include <algorithm>
#include <cmath>
#include <span>

#include <glm/geometric.hpp>

#include <MyCraft/core.hpp>

#include "game/world/TerrainWorld.h"

namespace game::entity {
namespace {

/**
 * 物品的 AABB 是否与任何实心方块重叠。
 *
 * 逐格遍历而不是只查中心一格：0.25 见方的物品刚好能卡在两个方块之间，
 * 只查中心会让它悬空。
 */
bool overlapsSolid(const game::world::TerrainWorld& terrain, const glm::vec3& position) {
    const float min_x = position.x - EntityWorld::kHalfExtent;
    const float min_y = position.y;
    const float min_z = position.z - EntityWorld::kHalfExtent;
    const float max_x = position.x + EntityWorld::kHalfExtent;
    const float max_y = position.y + (EntityWorld::kHalfExtent * 2.0F);
    const float max_z = position.z + EntityWorld::kHalfExtent;

    const int first_x = static_cast<int>(std::floor(min_x));
    const int last_x = static_cast<int>(std::floor(max_x));
    const int first_y = static_cast<int>(std::floor(min_y));
    const int last_y = static_cast<int>(std::floor(max_y));
    const int first_z = static_cast<int>(std::floor(min_z));
    const int last_z = static_cast<int>(std::floor(max_z));

    for (int x = first_x; x <= last_x; ++x) {
        for (int y = first_y; y <= last_y; ++y) {
            for (int z = first_z; z <= last_z; ++z) {
                if (terrain.isSolid(x, y, z)) {
                    return true;
                }
            }
        }
    }
    return false;
}

/**
 * 沿单轴移动并做碰撞。
 *
 * 先整步移动，重叠时退回并清掉该轴速度。步长小于 0.25 时不会穿过一格，
 * 对掉落物够用（玩家移动用的是另一套逐格推进）。
 */
void moveAxis(DroppedItem& item, int axis, float delta, const game::world::TerrainWorld& terrain) {
    if (delta == 0.0F) {
        return;
    }
    item.position[axis] += delta;
    if (!overlapsSolid(terrain, item.position)) {
        return;
    }
    item.position[axis] -= delta;
    if (axis == 1 && delta < 0.0F) {
        item.on_ground = true;
    }
    item.velocity[axis] = 0.0F;
}

/**
 * 把一堆物品塞进背包：先叠到同类型的未满槽，再找空槽。
 *
 * \returns 装不下的剩余数量（0 表示全部装下）。
 */
int insertStack(const mc::ItemStack& stack, std::span<mc::ItemStack> bag, const mc::GameData& data) {
    const mc::ItemId type = stack.type;
    const int max_stack = std::max(1, data.GetItem(type).maxStackSize);
    int remaining = stack.count;

    // 两遍扫是为了不浪费空间：背包里先有 63 和 1 两堆时，优先补满 63。
    for (auto& slot : bag) {
        if (slot.type != type || slot.count <= 0) {
            continue;
        }
        const int room = max_stack - slot.count;
        if (room <= 0) {
            continue;
        }
        const int moved = std::min(room, remaining);
        slot.count += moved;
        remaining -= moved;
        if (remaining <= 0) {
            return 0;
        }
    }
    for (auto& slot : bag) {
        if (!slot.isEmpty()) {
            continue;
        }
        slot.type = type;
        slot.count = remaining;
        return 0;
    }
    return remaining;
}

}  // namespace

std::uint16_t EntityWorld::spawnItem(const glm::vec3& position, const mc::ItemStack& stack,
                                     const glm::vec3& velocity) {
    if (stack.isEmpty()) {
        return 0U;
    }
    DroppedItem item;
    item.id = m_next_id++;
    item.position = position + glm::vec3(0.0F, 0.05F, 0.0F);
    item.velocity = velocity;
    item.stack = stack;
    item.stack.count = std::clamp(item.stack.count, 1, 64);
    m_items.push_back(item);
    return item.id;
}

std::uint16_t EntityWorld::spawnItemWithId(std::uint16_t id, const glm::vec3& position,
                                           const mc::ItemStack& stack) {
    if (id == 0U || stack.isEmpty() || findItem(id) != nullptr) {
        return 0U;
    }
    DroppedItem item;
    item.id = id;
    item.position = position + glm::vec3(0.0F, 0.05F, 0.0F);
    item.stack = stack;
    item.stack.count = std::clamp(item.stack.count, 1, 64);
    m_items.push_back(item);
    if (static_cast<std::uint32_t>(id) + 1U > m_next_id) {
        m_next_id = static_cast<std::uint16_t>(id + 1U);
    }
    return id;
}

const DroppedItem* EntityWorld::findItem(std::uint16_t id) const noexcept {
    for (const auto& item : m_items) {
        if (item.id == id) {
            return &item;
        }
    }
    return nullptr;
}

bool EntityWorld::removeItem(std::uint16_t id) noexcept {
    for (auto it = m_items.begin(); it != m_items.end(); ++it) {
        if (it->id == id) {
            m_items.erase(it);
            return true;
        }
    }
    return false;
}

bool EntityWorld::giveItem(std::uint16_t id, mc::ItemStack* slots, std::size_t slot_count,
                           const mc::GameData& data) {
    if (slots == nullptr || slot_count == 0) {
        return false;
    }
    for (auto it = m_items.begin(); it != m_items.end(); ++it) {
        if (it->id != id || it->stack.isEmpty()) {
            continue;
        }
        const std::span<mc::ItemStack> bag{slots, slot_count};
        if (insertStack(it->stack, bag, data) > 0) {
            return false;  // 背包满：留着实体，别吞掉。
        }
        m_items.erase(it);
        return true;
    }
    return false;
}

void EntityWorld::update(float dt, const game::world::TerrainWorld& terrain) {
    for (auto& item : m_items) {
        item.age += dt;
        // 空气阻力很弱：主要是让被方块挤出来的物品横向速度尽快停下。
        item.velocity.x *= 0.98F;
        item.velocity.z *= 0.98F;
        item.velocity.y = std::max(item.velocity.y + (kGravity * dt), kMaxFallSpeed);
        item.on_ground = false;

        moveAxis(item, 1, item.velocity.y * dt, terrain);
        if (item.on_ground) {
            // 落地后摩擦：避免在地面上无限滑行。
            item.velocity.x *= 0.6F;
            item.velocity.z *= 0.6F;
        }
        moveAxis(item, 0, item.velocity.x * dt, terrain);
        moveAxis(item, 2, item.velocity.z * dt, terrain);
    }

    m_items.erase(std::remove_if(m_items.begin(), m_items.end(),
                                 [](const DroppedItem& item) { return item.age > kDespawnAge; }),
                  m_items.end());
}

std::size_t EntityWorld::pickupInto(const glm::vec3& eye, mc::ItemStack* slots, std::size_t slot_count,
                                    const mc::GameData& data) {
    if (slots == nullptr || slot_count == 0) {
        return 0;
    }

    const std::span<mc::ItemStack> bag{slots, slot_count};
    std::size_t picked = 0;
    auto it = m_items.begin();
    while (it != m_items.end()) {
        DroppedItem& item = *it;
        if (item.age < kPickupDelay || item.stack.isEmpty()) {
            ++it;
            continue;
        }
        if (glm::length(item.position - eye) > kPickupRadius) {
            ++it;
            continue;
        }

        const int remaining = insertStack(item.stack, bag, data);

        if (remaining > 0) {
            // 背包满了：把没装下的数量留在地上，不要整件吞掉。
            item.stack.count = remaining;
            ++it;
            continue;
        }

        ++picked;
        it = m_items.erase(it);
    }
    return picked;
}

}  // namespace game::entity
