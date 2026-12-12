/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

/**
 * # CategoryEntityWorld
 *
 * 世界里的实体（目前只有掉落物）。
 *
 * 和区块一样，实体是**游戏的**概念：重力手感、拾取半径、存活时间都是玩法数值，
 * 不属于引擎。这里只依赖 `mc` 的数学与数据定义，渲染通过 `TerrainView` 的
 * 动态方块接口完成（见 `ItemBox`），不引入第二条管线。
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

#include <MyCraft/data.hpp>

namespace game::world {
class TerrainWorld;
}  // namespace game::world

namespace game::entity {

/**
 * 一枚掉在地上的物品。
 *
 * `position` 是物品的**底心**：落在方块顶面时 y 等于方块顶面的 y。渲染时用
 * 一个 0.25 见方的小方块表示，底心对齐这个点，视觉上像"贴着地面"。
 *
 * `id` 由本地统一分配；联机时只有 host 的这个值会被广播出去，客户端镜像时
 * 用的是服务端下发的 id。
 */
struct DroppedItem {
    std::uint16_t id = 0U;      /**< 联机同步用的稳定 id（host 权威）。 */
    glm::vec3 position{0.0F};   /**< 底心，世界坐标。 */
    glm::vec3 velocity{0.0F};   /**< 当前速度（米/秒）。 */
    mc::ItemStack stack{};      /**< 物品（type+count）。 */
    float age = 0.0F;           /**< 已存活秒数。 */
    bool on_ground = false;     /**< 是否已经落到地面（只用于避免重复落地音效，当前未用）。 */
};

/**
 * 实体容器：掉落物的生成、重力、碰撞与拾取。
 *
 * 每个玩家 AABB 的拾取由调用方每帧调用 `pickupInto` 完成——实体自己不持有背包，
 * 这样单人/多人的背包来源可以不同，测试也好造。
 */
class EntityWorld {
public:
    /** 重力加速度（米/秒²）。比现实大，落地更快，手感接近旧客户端。 */
    static constexpr float kGravity = -26.0F;
    /** 最大下落速度，防止穿模。 */
    static constexpr float kMaxFallSpeed = -40.0F;
    /** 拾取半径（以玩家眼睛为中心）。 */
    // 站在地上物品正上方时，眼睛到物品中心正好 1.62 格，所以半径必须比它大。
    static constexpr float kPickupRadius = 1.8F;
    /** 生成后多久才能被拾取，避免刚挖掉就瞬间吸走、看不到掉落。 */
    static constexpr float kPickupDelay = 0.25F;
    /** 存活时间上限，超过就清除。 */
    static constexpr float kDespawnAge = 300.0F;
    /** 碰撞用半边长（以底心为基准向四周扩展）。 */
    static constexpr float kHalfExtent = 0.125F;

    /**
     * \param position 物品底心（世界坐标）。
     * \param stack 物品；空物品会被忽略。
     * \param velocity 初始速度（米/秒）；丢出物品时用玩家朝向，默认是向上弹一下。
     * \returns 新物品的 id；空物品返回 0。
     */
    std::uint16_t spawnItem(const glm::vec3& position, const mc::ItemStack& stack,
                            const glm::vec3& velocity = glm::vec3(0.0F, 1.2F, 0.0F));

    /**
     * 客户端镜像服务端下发的掉落物：id 由服务端指定，不播初始速度。
     *
     * \returns 新 id；重复 id 或空物品返回 0。
     */
    std::uint16_t spawnItemWithId(std::uint16_t id, const glm::vec3& position,
                                  const mc::ItemStack& stack);

    /** \returns id 对应的物品；不存在返回 nullptr。 */
    [[nodiscard]] const DroppedItem* findItem(std::uint16_t id) const noexcept;

    /** \returns 是否真的删掉了。 */
    bool removeItem(std::uint16_t id) noexcept;

    /**
     * 把 id 对应的物品按堆叠规则塞进背包并删除实体（服务端确认拾取后用）。
     *
     * \returns 是否找到并完成拾取；背包满时保留实体并返回 false。
     */
    bool giveItem(std::uint16_t id, mc::ItemStack* slots, std::size_t slot_count,
                  const mc::GameData& data);

    /**
     * 推进一帧：重力、逐轴碰撞、存活时间。
     *
     * \param dt 帧时长（秒）；调用方应已截断到 0.1 以内。
     * \param terrain 碰撞与"地面高度"来源。
     */
    void update(float dt, const game::world::TerrainWorld& terrain);

    /**
     * \param eye 玩家眼睛位置（世界坐标）。
     * \param slots 背包槽位（含快捷栏），原地修改。
     * \param slot_count 槽位数。
     * \param data 物品定义（取最大堆叠数）。
     * \returns 本帧实际拾取的物品件数。
     */
    std::size_t pickupInto(const glm::vec3& eye, mc::ItemStack* slots, std::size_t slot_count,
                           const mc::GameData& data);

    /** \returns 当前全部掉落物。 */
    [[nodiscard]] const std::vector<DroppedItem>& items() const noexcept { return m_items; }

    /** 清空全部掉落物。换世界时用。 */
    void clear() noexcept {
        m_items.clear();
        m_next_id = 1U;
    }

private:
    std::vector<DroppedItem> m_items;
    std::uint16_t m_next_id = 1U;
};

}  // namespace game::entity
