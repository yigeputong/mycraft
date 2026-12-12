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
 * # CategoryPlayer
 *
 * 玩家状态与移动：一个 0.6 x 1.8 的方盒，逐轴推进 + AABB 碰撞。
 *
 * 这一版没有服务端，物理跑在客户端上。等网络层接上之后，这个类会退化成
 * "本地预测 + 服务端校正"，所以 `update()` 只改 `State`，不碰任何渲染或输入。
 */

#pragma once

#include <glm/glm.hpp>

namespace game::world {
class TerrainWorld;
}

namespace game::player {

/** 玩家方盒宽度（米）。 */
inline constexpr float kPlayerWidth = 0.6F;
/** 玩家方盒高度（米）。 */
inline constexpr float kPlayerHeight = 1.8F;
/** 眼睛相对脚底的高度（米）。 */
inline constexpr float kEyeHeight = 1.62F;

/** 一帧的输入意图。 */
struct Input {
    bool forward = false;
    bool back = false;
    bool left = false;
    bool right = false;
    bool jump = false;   /**< 按住上升/跳跃。 */
    bool crouch = false; /**< 按住下降（飞行时）。 */
    bool sprint = false;
    float look_dx = 0.0F; /**< 这一帧鼠标的水平位移（像素）。 */
    float look_dy = 0.0F;
};

/** 玩家状态。`position` 是脚底中心。 */
struct State {
    glm::vec3 position{0.0F};
    glm::vec3 velocity{0.0F};
    float yaw = 0.0F;   /**< 弧度，0 = 朝 -Z。 */
    float pitch = 0.0F; /**< 弧度，正值抬头。 */
    bool on_ground = false;
    bool flying = false;
};

/** \returns 视线方向（单位向量）。 */
[[nodiscard]] glm::vec3 forward(const State& state);

/** \returns 眼睛位置。 */
[[nodiscard]] glm::vec3 eye(const State& state);

/**
 * 推进一帧。
 *
 * \param state 玩家状态，就地更新。
 * \param input 本帧输入。
 * \param dt 帧时长（秒）；调用方应该做上限截断，否则卡顿一帧会把人埋进地里。
 * \param world 地形查询；只读。
 */
void update(State& state, const Input& input, float dt, const world::TerrainWorld& world);

/**
 * 这个格子会不会和玩家方盒重叠。
 *
 * 放置方块之前必须问一句，否则可以把自己封在墙里、或者放在脚下把自己顶起来。
 *
 * \param state 玩家状态。
 * \param block 方块坐标（整数格）。
 * \returns true = 有重叠，不能放。
 */
[[nodiscard]] bool overlapsBlock(const State& state, const glm::ivec3& block);

}  // namespace game::player
