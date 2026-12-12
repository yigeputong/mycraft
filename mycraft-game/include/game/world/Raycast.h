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
 * # CategoryRaycast
 *
 * 从相机往世界里打一条射线，找第一个实心方块。
 *
 * 挖掉方块需要"我正对着哪一格"，放方块还需要那一格的面朝向——所以返回的不只是
 * 坐标，还有进入这一格时穿过的是哪个面（法线指向外侧，放置位置 = 命中格 + 法线）。
 *
 * 走的是 Amanatides & Woo 的体素步进：逐格前进、每次只跨一个轴，所以不会漏格，
 * 也不会像小球采样那样把薄墙漏掉。
 */

#pragma once

#include <glm/glm.hpp>

namespace game::world {

class TerrainWorld;

/** 射线命中的结果。 */
struct RayHit {
    bool hit = false;       /**< 是否命中方块。 */
    glm::ivec3 block{0};    /**< 命中的方块坐标（世界坐标，整数格）。 */
    glm::ivec3 normal{0};   /**< 命中面的法线，指向方块外侧；放置位置 = block + normal。 */
};

/**
 * 从 `origin` 沿 `direction` 找第一个实心方块。
 *
 * \param world 要查询的世界；未加载的区块按空气处理。
 * \param origin 起点，一般是相机位置（眼睛）。
 * \param direction 方向，不需要归一化（内部会归一化）。
 * \param max_distance 最远距离，单位是格；超出这个距离视为没打中。
 * \returns 命中结果；没打中时 `hit == false`。
 */
[[nodiscard]] RayHit raycastBlocks(const TerrainWorld& world, const glm::vec3& origin,
                                   const glm::vec3& direction, float max_distance);

}  // namespace game::world
