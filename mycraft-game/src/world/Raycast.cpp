/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/world/Raycast.h"

#include <cmath>
#include <limits>

#include "game/world/TerrainWorld.h"

namespace game::world {
namespace {

constexpr float kInfinity = std::numeric_limits<float>::infinity();

/**
 * 从 origin 出发，走到该轴下一个整数边界的参数 t。
 *
 * 方向分量为 0 时永远不会跨过这条轴，返回 +inf。
 */
float boundaryT(float origin, int cell, int step, float dir) {
    if (dir == 0.0F) {
        return kInfinity;
    }
    const float edge = (step > 0) ? static_cast<float>(cell + 1) : static_cast<float>(cell);
    return (edge - origin) / dir;
}

}  // namespace

RayHit raycastBlocks(const TerrainWorld& world, const glm::vec3& origin, const glm::vec3& direction,
                     float max_distance) {
    RayHit result;

    const float length = glm::length(direction);
    if (length < 1e-6F || max_distance <= 0.0F) {
        return result;
    }
    const glm::vec3 dir = direction / length;

    glm::ivec3 cell{static_cast<int>(std::floor(origin.x)), static_cast<int>(std::floor(origin.y)),
                    static_cast<int>(std::floor(origin.z))};
    const glm::ivec3 step{dir.x < 0.0F ? -1 : 1, dir.y < 0.0F ? -1 : 1, dir.z < 0.0F ? -1 : 1};

    // 每跨一格需要的 t。
    const glm::vec3 t_delta{dir.x == 0.0F ? kInfinity : std::abs(1.0F / dir.x),
                            dir.y == 0.0F ? kInfinity : std::abs(1.0F / dir.y),
                            dir.z == 0.0F ? kInfinity : std::abs(1.0F / dir.z)};

    // 到下一次跨过各轴边界的 t。
    glm::vec3 t_max{boundaryT(origin.x, cell.x, step.x, dir.x),
                    boundaryT(origin.y, cell.y, step.y, dir.y),
                    boundaryT(origin.z, cell.z, step.z, dir.z)};

    // 起点已经在方块里（卡在墙里）：按"朝上"处理，至少还能放方块。
    if (world.isSolid(cell.x, cell.y, cell.z)) {
        result.hit = true;
        result.block = cell;
        result.normal = glm::ivec3(0, 1, 0);
        return result;
    }

    // 上限只是兜底：正常 6 格的射线走不到 512 步。
    for (int guard = 0; guard < 512; ++guard) {
        // 选最先跨过的轴。
        glm::ivec3 normal{0};
        if (t_max.x <= t_max.y && t_max.x <= t_max.z) {
            if (t_max.x > max_distance) {
                break;
            }
            cell.x += step.x;
            t_max.x += t_delta.x;
            normal.x = -step.x;
        } else if (t_max.y <= t_max.z) {
            if (t_max.y > max_distance) {
                break;
            }
            cell.y += step.y;
            t_max.y += t_delta.y;
            normal.y = -step.y;
        } else {
            if (t_max.z > max_distance) {
                break;
            }
            cell.z += step.z;
            t_max.z += t_delta.z;
            normal.z = -step.z;
        }

        // 竖直方向出了世界（y 只单向变化），继续走也没意义。
        if (cell.y < 0 || cell.y >= CHUNK_SIZE_Y) {
            break;
        }

        if (world.isSolid(cell.x, cell.y, cell.z)) {
            result.hit = true;
            result.block = cell;
            result.normal = normal;
            return result;
        }
    }
    return result;
}

}  // namespace game::world
