/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#pragma once

#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

#include "game/world/TerrainWorld.h"

namespace game::entity {

/**
 * 猪的 AI 与物理。
 *
 * 这是旧客户端 `PigAIComponent` + `PhysicsSystem` + `AnimationSystem` 三块的
 * 合并移植：旧代码走 ECS，新客户端还没有通用实体系统，先把"猪这一种实体"
 * 做扎实，后面再做通用化。行为尽量逐字对齐旧实现：
 *
 * - Idle：站住不动，倒计时结束后在周围 ±10 格里随机找一个"脚下有实体、
 *   身体两格是空"的落点；找不到就再等 1 秒。
 * - Walk：朝目标走（速度 2 格/秒），每帧最多转身 360°/秒；走到 0.5 格内、
 *   走满 8 秒、或连续 0.5 秒没挪动（撞墙/悬崖）就回 Idle。
 * - 物理：-24 重力（终端速度 -50）、逐轴碰撞、撞墙时小跳一格台阶。
 * - 动画：只有速度不为 0 时才推进相位，停下就归零（旧 `AnimationSystem`）。
 */
class PigWorld {
public:
    struct Pig {
        glm::vec3 position{0.0F};  ///< 脚底中心。
        float yaw_degrees = 0.0F;  ///< 弧度制太容易和旧代码对不上，这里用度。
        float vertical_velocity = 0.0F;
        bool on_ground = false;

        // AI 状态。和旧客户端一样只有 Idle/Walk 两态。
        bool walking = false;
        float idle_timer = 2.0F;
        float walk_timer = 0.0F;
        float stuck_timer = 0.0F;
        glm::vec3 target{0.0F};
        std::uint32_t rng = 1337U;

        // 走路动画相位（秒），停下时归零。
        float animation_seconds = 0.0F;

        // 联机 id：host 分配、单调递增；0 = 单机或尚未分配。
        std::uint16_t net_id = 0U;

        // 受击：掉血、闪红、被击退。旧客户端是创造模式没有这一层，这是新加的战斗反馈。
        int health = 3;
        float flash_seconds = 0.0F;
        glm::vec3 knockback{0.0F};
    };

    /** 在脚底位置生成一只猪；idle_seconds 控制第一次发呆多久。 */
    void spawn(glm::vec3 feet_position, float idle_seconds, std::uint32_t rng_state,
               float animation_seconds = 0.0F);

    /**
     * 在 near 附近找一块能站住的地面再生成。
     *
     * 出生点常常在斜坡/树边：直接按 surfaceY 落地会让半个身子卡进台阶里，
     * 既看不见也走不动。这里绕圈找"脚下有实心、AABB 不重叠、且和 player_xz
     * 至少隔 2.5 格（不要糊在镜头上）"的落点。
     *
     * \param player_xz 玩家水平位置，用来避免把猪刷在脸上。
     * \returns 找到并生成返回 true。
     */
    bool spawn_on_ground(const game::world::TerrainWorld& terrain, glm::vec3 near, glm::vec2 player_xz,
                         float idle_seconds, std::uint32_t rng_state, float animation_seconds = 0.0F);

    /** 推进 AI 与物理。dt 会被内部截到 0.1 秒，避免卡帧时穿墙。 */
    void update(float dt, const game::world::TerrainWorld& terrain);

    /**
     * 打一下这只猪。
     *
     * 受伤会闪红、被沿击退方向推开，并打断当前行走目标。血量归零时返回 true，
     * 调用方负责移除实体并生成掉落（掉落内容属于游戏层，PigWorld 不管物品表）。
     *
     * \param index pigs() 里的下标。
     * \param direction 击退方向（只取水平分量；由攻击者指向猪）。
     * \returns 是否被打死。
     */
    bool hit(std::size_t index, glm::vec3 direction);

    /** 移除一只猪（死亡后用）。 */
    void erase(std::size_t index);

    [[nodiscard]] const std::vector<Pig>& pigs() const noexcept { return m_pigs; }

    /// 需要给猪分配联机 id 时用（host 侧）。
    [[nodiscard]] std::vector<Pig>& pigsMutable() noexcept { return m_pigs; }

    void clear() noexcept { m_pigs.clear(); }

    // 与旧 PhysicsSystem 完全一致的常量。
    static constexpr float kHalfWidth = 0.45F;
    static constexpr float kHeight = 0.9F;
    static constexpr float kGravity = -24.0F;
    static constexpr float kMaxFallSpeed = -50.0F;
    static constexpr float kJumpVelocity = 7.0F;
    static constexpr float kJumpClearance = 1.05F;
    static constexpr float kBaseSpeed = 2.0F;
    static constexpr float kTurnSpeedDegrees = 360.0F;
    static constexpr float kIdleSearchRadius = 10.0F;
    static constexpr float kWalkTimeout = 8.0F;
    static constexpr float kStuckTimeout = 0.5F;
    static constexpr float kArriveDistance = 0.5F;

private:
    static bool overlapsSolid(const game::world::TerrainWorld& terrain, const glm::vec3& feet_position);
    static bool find_walk_target(const game::world::TerrainWorld& terrain, const glm::vec3& from,
                                 std::uint32_t& rng, glm::vec3& out_target);
    static float random_float(std::uint32_t& state, float range);

    std::vector<Pig> m_pigs;
};

}  // namespace game::entity
