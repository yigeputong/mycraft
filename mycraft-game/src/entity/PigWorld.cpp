/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/entity/PigWorld.h"

#include <algorithm>
#include <cmath>

namespace game::entity {
namespace {

constexpr float kEpsilon = 0.001F;
constexpr float kMaxStep = 0.1F;
constexpr float kHitFlashSeconds = 0.35F;
constexpr float kHitKnockback = 4.0F;
constexpr float kKnockbackFriction = 6.0F;

float wrap_degrees(float degrees) {
    while (degrees > 180.0F) {
        degrees -= 360.0F;
    }
    while (degrees < -180.0F) {
        degrees += 360.0F;
    }
    return degrees;
}

}  // namespace

float PigWorld::random_float(std::uint32_t& state, float range) {
    // 与旧客户端 detail::RandomFloat 完全相同：xorshift32 后归一化再映射到 ±range。
    std::uint32_t x = state;
    x ^= x << 13U;
    x ^= x >> 17U;
    x ^= x << 5U;
    state = x;
    const float normalized = static_cast<float>(x) / 4294967296.0F;
    return (normalized * 2.0F - 1.0F) * range;
}

bool PigWorld::overlapsSolid(const game::world::TerrainWorld& terrain, const glm::vec3& feet_position) {
    const int min_x = static_cast<int>(std::floor(feet_position.x - kHalfWidth + kEpsilon));
    const int max_x = static_cast<int>(std::floor(feet_position.x + kHalfWidth - kEpsilon));
    const int min_y = static_cast<int>(std::floor(feet_position.y + kEpsilon));
    const int max_y = static_cast<int>(std::floor(feet_position.y + kHeight - kEpsilon));
    const int min_z = static_cast<int>(std::floor(feet_position.z - kHalfWidth + kEpsilon));
    const int max_z = static_cast<int>(std::floor(feet_position.z + kHalfWidth - kEpsilon));
    for (int x = min_x; x <= max_x; ++x) {
        for (int y = min_y; y <= max_y; ++y) {
            for (int z = min_z; z <= max_z; ++z) {
                if (terrain.isSolid(x, y, z)) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool PigWorld::find_walk_target(const game::world::TerrainWorld& terrain, const glm::vec3& from,
                                std::uint32_t& rng, glm::vec3& out_target) {
    // 旧实现最多试 10 次：脚下必须实、身体两格必须空，否则换一个点。
    for (int attempt = 0; attempt < 10; ++attempt) {
        const float dx = random_float(rng, kIdleSearchRadius);
        const float dz = random_float(rng, kIdleSearchRadius);
        const glm::vec3 candidate = from + glm::vec3(dx, 0.0F, dz);
        const int bx = static_cast<int>(std::floor(candidate.x));
        const int by = static_cast<int>(std::floor(candidate.y));
        const int bz = static_cast<int>(std::floor(candidate.z));
        if (terrain.isSolid(bx, by - 1, bz) && !terrain.isSolid(bx, by, bz) &&
            !terrain.isSolid(bx, by + 1, bz)) {
            out_target = candidate;
            return true;
        }
    }
    return false;
}

void PigWorld::spawn(glm::vec3 feet_position, float idle_seconds, std::uint32_t rng_state,
                     float animation_seconds) {
    Pig pig;
    pig.position = feet_position;
    pig.yaw_degrees = 0.0F;
    pig.idle_timer = idle_seconds;
    pig.rng = rng_state;
    pig.animation_seconds = animation_seconds;
    m_pigs.push_back(pig);
}

bool PigWorld::spawn_on_ground(const game::world::TerrainWorld& terrain, glm::vec3 near,
                               glm::vec2 player_xz, float idle_seconds, std::uint32_t rng_state,
                               float animation_seconds) {
    // near.y<=0 时用 near 那一列的地表作为高度参照；否则把 near.y 当作参照脚底。
    int near_feet = 0;
    if (near.y > 0.5F) {
        near_feet = static_cast<int>(std::lround(near.y));
    } else {
        const int near_ground = terrain.surfaceY(static_cast<int>(std::floor(near.x)),
                                                 static_cast<int>(std::floor(near.z)));
        near_feet = near_ground + 1;
    }

    for (int attempt = 0; attempt < 16; ++attempt) {
        glm::vec3 candidate = near;
        if (attempt > 0) {
            candidate.x = near.x + random_float(rng_state, 3.0F);
            candidate.z = near.z + random_float(rng_state, 3.0F);
        }
        const int bx = static_cast<int>(std::floor(candidate.x));
        const int bz = static_cast<int>(std::floor(candidate.z));
        // 离玩家太近会糊在镜头上，直接跳过。
        if (glm::length(glm::vec2(candidate.x, candidate.z) - player_xz) < 2.5F) {
            continue;
        }
        const int ground = terrain.surfaceY(bx, bz);
        if (ground <= 0) {
            continue;
        }
        // 与参照脚底差 2 格以上的地方可能是悬崖/坑，猪落下去会掉出玩家视野。
        if (std::abs((ground + 1) - near_feet) > 2) {
            continue;
        }
        glm::vec3 feet(candidate.x, static_cast<float>(ground) + 1.0F, candidate.z);
        if (overlapsSolid(terrain, feet)) {
            continue;
        }
        spawn(feet, idle_seconds, rng_state, animation_seconds);
        return true;
    }

    // 兜底：放在给定位置那一列的真实地表上（不要悬空，否则会掉下悬崖）。
    const int fallback_ground = terrain.surfaceY(static_cast<int>(std::floor(near.x)),
                                                 static_cast<int>(std::floor(near.z)));
    spawn(glm::vec3(near.x, static_cast<float>(fallback_ground + 1), near.z), idle_seconds,
          rng_state, animation_seconds);
    return fallback_ground > 0;
}

void PigWorld::update(float dt, const game::world::TerrainWorld& terrain) {
    dt = std::min(dt, kMaxStep);
    if (dt <= 0.0F) {
        return;
    }

    for (Pig& pig : m_pigs) {
        if (pig.flash_seconds > 0.0F) {
            pig.flash_seconds = std::max(0.0F, pig.flash_seconds - dt);
        }

        glm::vec3 move_dir(0.0F);
        float speed = 0.0F;

        if (!pig.walking) {
            pig.idle_timer -= dt;
            if (pig.idle_timer <= 0.0F) {
                glm::vec3 target;
                if (find_walk_target(terrain, pig.position, pig.rng, target)) {
                    pig.target = target;
                    pig.walking = true;
                    pig.walk_timer = kWalkTimeout;
                    pig.stuck_timer = 0.0F;
                } else {
                    pig.idle_timer = 1.0F;
                }
            }
        }

        // 注意：刚选到目标的这一帧也要走。旧实现 if/else 二选一，会让"开始走路"
        // 的第一帧速度仍为 0，动画与位移都晚一帧。
        if (pig.walking) {
            glm::vec3 to_target = pig.target - pig.position;
            to_target.y = 0.0F;
            const float distance = glm::length(to_target);
            pig.walk_timer -= dt;

            if (distance < kArriveDistance || pig.walk_timer <= 0.0F || pig.stuck_timer > kStuckTimeout) {
                pig.walking = false;
                pig.idle_timer = 1.0F + random_float(pig.rng, 3.0F);
                pig.stuck_timer = 0.0F;
            } else if (distance > 0.0001F) {
                move_dir = to_target / distance;
                speed = kBaseSpeed;

                // 转身有上限，视觉上不会瞬间掉头。
                const float target_yaw = glm::degrees(std::atan2(move_dir.x, move_dir.z));
                const float diff = wrap_degrees(target_yaw - pig.yaw_degrees);
                const float max_turn = kTurnSpeedDegrees * dt;
                pig.yaw_degrees = wrap_degrees(pig.yaw_degrees +
                                               std::clamp(diff, -max_turn, max_turn));
            }
        }

        // ---- 物理（与旧 PhysicsSystem 同参数）----
        glm::vec3 displacement(0.0F);
        displacement.x = move_dir.x * speed * dt;
        displacement.z = move_dir.z * speed * dt;

        // 受击击退：叠加一段快速衰减的水平位移，撞墙时碰撞逻辑会把它吃掉。
        displacement.x += pig.knockback.x * dt;
        displacement.z += pig.knockback.z * dt;
        pig.knockback *= std::max(0.0F, 1.0F - kKnockbackFriction * dt);
        if (glm::length(pig.knockback) < 0.2F) {
            pig.knockback = glm::vec3(0.0F);
        }

        pig.vertical_velocity += kGravity * dt;
        pig.vertical_velocity = std::max(pig.vertical_velocity, kMaxFallSpeed);
        displacement.y = pig.vertical_velocity * dt;

        const glm::vec3 start = pig.position;
        glm::vec3 next = start;
        bool hit_horizontal = false;

        next.x = start.x + displacement.x;
        if (overlapsSolid(terrain, next)) {
            next.x = start.x;
            hit_horizontal = true;
        }
        next.z = start.z + displacement.z;
        if (overlapsSolid(terrain, next)) {
            next.z = start.z;
            hit_horizontal = true;
        }

        // 撞墙小跳：旧客户端用它翻一格台阶。这里只起跳、不强行推回撞墙位置，
        // 下一帧高过台阶就能走上去（旧写法把位置推回去反而会原地卡死）。
        if (hit_horizontal && pig.on_ground) {
            glm::vec3 jump_test = next;
            jump_test.y += kJumpClearance;
            if (!overlapsSolid(terrain, jump_test)) {
                pig.vertical_velocity = kJumpVelocity;
                pig.on_ground = false;
            }
        }

        pig.on_ground = false;
        next.y = start.y + displacement.y;
        if (overlapsSolid(terrain, next)) {
            if (displacement.y < 0.0F) {
                pig.on_ground = true;
                next.y = std::ceil(next.y - kEpsilon);
                pig.vertical_velocity = 0.0F;
            } else if (displacement.y > 0.0F) {
                next.y = start.y;
                pig.vertical_velocity = 0.0F;
            }
        }

        // 卡死检测：想走但实际没挪动，累计到 0.5 秒就放弃这次目标。
        if (speed > 0.01F) {
            const float moved = (next.x - start.x) * (next.x - start.x) +
                                (next.z - start.z) * (next.z - start.z);
            if (moved < 1e-6F) {
                pig.stuck_timer += dt;
            } else {
                pig.stuck_timer = 0.0F;
            }
        }

        pig.position = next;
        pig.animation_seconds = speed > 0.01F ? pig.animation_seconds + dt : 0.0F;
    }
}

bool PigWorld::hit(std::size_t index, glm::vec3 direction) {
    if (index >= m_pigs.size()) {
        return false;
    }
    Pig& pig = m_pigs[index];
    pig.health -= 1;
    pig.flash_seconds = kHitFlashSeconds;

    direction.y = 0.0F;
    if (glm::length(direction) > 0.0001F) {
        pig.knockback = glm::normalize(direction) * kHitKnockback;
    }

    // 被打断：放弃当前目标，短暂站定后再自己决定去哪。
    pig.walking = false;
    pig.idle_timer = 0.6F;
    pig.stuck_timer = 0.0F;
    return pig.health <= 0;
}

void PigWorld::erase(std::size_t index) {
    if (index < m_pigs.size()) {
        m_pigs.erase(m_pigs.begin() + static_cast<std::ptrdiff_t>(index));
    }
}

}  // namespace game::entity
