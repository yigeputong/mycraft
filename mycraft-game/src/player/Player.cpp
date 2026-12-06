/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/player/Player.h"

#include <algorithm>
#include <cmath>

#include "game/world/TerrainWorld.h"

namespace game::player {

namespace {

constexpr float kGravity = 32.0F;      // m/s^2，比现实大，手感更像 MC
constexpr float kJumpSpeed = 9.0F;     // 起跳初速度，约 1.25 格高
constexpr float kWalkSpeed = 4.317F;   // m/s
constexpr float kSprintSpeed = 5.612F;
constexpr float kFlySpeed = 12.0F;
constexpr float kLookSensitivity = 0.0025F;
constexpr float kMaxPitch = 1.5533F;   // 89 度
/** 判定"贴着地面"用的余量：玩家脚底正好落在整数 y 时不至于抖动。 */
constexpr float kGroundEpsilon = 0.001F;

/** 玩家方盒与实心方块是否相交。`feet` 是脚底中心。 */
[[nodiscard]] bool overlapsSolid(const world::TerrainWorld& world, const glm::vec3& feet) {
    constexpr float half_width = kPlayerWidth * 0.5F;
    const int min_x = static_cast<int>(std::floor(feet.x - half_width));
    const int max_x = static_cast<int>(std::floor(feet.x + half_width - kGroundEpsilon));
    const int min_y = static_cast<int>(std::floor(feet.y + kGroundEpsilon));
    const int max_y = static_cast<int>(std::floor(feet.y + kPlayerHeight - kGroundEpsilon));
    const int min_z = static_cast<int>(std::floor(feet.z - half_width));
    const int max_z = static_cast<int>(std::floor(feet.z + half_width - kGroundEpsilon));

    for (int y = min_y; y <= max_y; ++y) {
        for (int z = min_z; z <= max_z; ++z) {
            for (int x = min_x; x <= max_x; ++x) {
                if (world.isSolid(x, y, z)) {
                    return true;
                }
            }
        }
    }
    return false;
}

/**
 * 沿一个轴推进，撞上了就停在原地并把该轴速度清零。
 *
 * 逐轴推进是这类方盒碰撞的常见做法：一次只改一个分量，撞墙时另外两个轴
 * 还能继续滑动，贴着墙走的感觉才对。
 */
void moveAxis(const world::TerrainWorld& world, glm::vec3& position, glm::vec3& velocity, int axis, float amount,
              bool& grounded) {
    if (amount == 0.0F) {
        return;
    }
    const glm::vec3 before = position;
    position[axis] += amount;
    if (!overlapsSolid(world, position)) {
        return;
    }

    // 撞上了：退回，并尽量贴到接触面上（避免留下肉眼可见的缝隙）。
    position = before;
    if (axis == 1) {
        if (amount < 0.0F) {
            grounded = true;
        }
        velocity.y = 0.0F;
    } else {
        velocity[axis] = 0.0F;
    }
}

}  // namespace

glm::vec3 forward(const State& state) {
    const float cos_pitch = std::cos(state.pitch);
    return glm::vec3(-std::sin(state.yaw) * cos_pitch, std::sin(state.pitch), -std::cos(state.yaw) * cos_pitch);
}

glm::vec3 eye(const State& state) { return state.position + glm::vec3(0.0F, kEyeHeight, 0.0F); }

void update(State& state, const Input& input, float dt, const world::TerrainWorld& world) {
    if (dt <= 0.0F) {
        return;
    }

    // ---- 1. 视角 ----
    state.yaw -= input.look_dx * kLookSensitivity;
    state.pitch -= input.look_dy * kLookSensitivity;
    state.pitch = std::clamp(state.pitch, -kMaxPitch, kMaxPitch);

    // ---- 2. 期望的水平速度 ----
    const float sin_yaw = std::sin(state.yaw);
    const float cos_yaw = std::cos(state.yaw);
    const glm::vec3 forward_dir{-sin_yaw, 0.0F, -cos_yaw};
    const glm::vec3 right_dir{cos_yaw, 0.0F, -sin_yaw};

    glm::vec3 wish{0.0F};
    if (input.forward) {
        wish += forward_dir;
    }
    if (input.back) {
        wish -= forward_dir;
    }
    if (input.right) {
        wish += right_dir;
    }
    if (input.left) {
        wish -= right_dir;
    }

    const bool moving = glm::dot(wish, wish) > 0.0F;
    if (moving) {
        wish = glm::normalize(wish);
    }

    const float speed = state.flying ? kFlySpeed : (input.sprint ? kSprintSpeed : kWalkSpeed);
    state.velocity.x = wish.x * speed;
    state.velocity.z = wish.z * speed;

    // ---- 3. 竖直方向 ----
    if (state.flying) {
        float vertical = 0.0F;
        if (input.jump) {
            vertical += 1.0F;
        }
        if (input.crouch) {
            vertical -= 1.0F;
        }
        state.velocity.y = vertical * kFlySpeed;
        state.on_ground = false;
    } else {
        if (input.jump && state.on_ground) {
            state.velocity.y = kJumpSpeed;
            state.on_ground = false;
        }
        state.velocity.y -= kGravity * dt;
    }

    // ---- 4. 逐轴推进 ----
    bool grounded = false;
    moveAxis(world, state.position, state.velocity, 1, state.velocity.y * dt, grounded);
    moveAxis(world, state.position, state.velocity, 0, state.velocity.x * dt, grounded);
    moveAxis(world, state.position, state.velocity, 2, state.velocity.z * dt, grounded);

    state.on_ground = grounded && !state.flying;
    if (state.on_ground) {
        state.velocity.y = 0.0F;
    }
}

bool overlapsBlock(const State& state, const glm::ivec3& block) {
    constexpr float half_width = kPlayerWidth * 0.5F;
    const glm::vec3 feet = state.position;

    // 方块占 [block, block+1)，玩家方盒占 [feet-half, feet+half] × [feet.y, feet.y+height]。
    const float box_min_x = static_cast<float>(block.x);
    const float box_max_x = box_min_x + 1.0F;
    const float box_min_y = static_cast<float>(block.y);
    const float box_max_y = box_min_y + 1.0F;
    const float box_min_z = static_cast<float>(block.z);
    const float box_max_z = box_min_z + 1.0F;

    const bool overlap_x = (feet.x + half_width) > box_min_x && (feet.x - half_width) < box_max_x;
    const bool overlap_y = (feet.y + kPlayerHeight) > box_min_y && feet.y < box_max_y;
    const bool overlap_z = (feet.z + half_width) > box_min_z && (feet.z - half_width) < box_max_z;
    return overlap_x && overlap_y && overlap_z;
}

}  // namespace game::player
