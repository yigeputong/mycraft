/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

/**
 * # CategoryPlayerMesh
 *
 * 玩家皮肤盒体：头、身、双臂、双腿，各是一个带纹理的盒子。
 *
 * 顶点是 `TerrainVertex`（56 字节），UV 直接取自 64×64 皮肤图集的像素矩形，
 * 与旧客户端 `Game.cpp` 的 `BuildPlayerMesh()` 逐项一致——旧客户端的玩家外观
 * 就是这个盒子组合，这里只是把数据准备逻辑独立出来方便测试。
 */

#pragma once

#include <cstdint>
#include <vector>

#include "game/world/TerrainVertex.h"

namespace game::world {

/** 一个盒子的顶点（24 个）与索引（36 个，32 位）。 */
struct PlayerMeshData {
    std::vector<TerrainVertex> vertices;
    std::vector<std::uint32_t> indices;
};

/**
 * 生成玩家盒体网格（模型空间：脚底中心为原点，正前方是 +Z）。
 *
 * 旧皮肤图集的正面在 +Z 面；渲染时按 `translate(脚底) * rotateY(yaw + 180°)`
 * 摆放，让角色朝向与视线方向一致。
 */
PlayerMeshData buildPlayerMesh();

}  // namespace game::world
