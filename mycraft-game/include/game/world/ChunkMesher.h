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
 * # CategoryChunkMesher
 *
 * 把一块体素数据变成三角形。
 *
 * 这一版只做**面剔除**：六面里，邻居是不透明方块的那一面不生成。AO、光照、
 * 十字草、液体高度、LOD 都还没接——那些在旧引擎里有四千多行实现，先让画面
 * 出来，再一档一档往回调。
 *
 * 面顺序与顶点顺序沿用旧实现（`MeshManager.cpp` 与 `MeshBuilderUtils.cpp`）：
 * 0=+X 1=-X 2=+Y 3=-Y 4=+Z 5=-Z，每个面四个角，索引 (0,1,2)(2,3,0)。
 */

#pragma once

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include <MyCraft/data.hpp>

#include "game/core/World.h"
#include "game/world/TerrainVertex.h"

namespace game::world {

/**
 * 贴图名到图集层号的映射。
 *
 * 层号顺序必须与图集生成顺序一致——两边都按**贴图名排序**，这是唯一约定。
 * 旧客户端把这条规则藏在 `TextureArray.cpp` 的 `std::sort(names.begin(), ...)`
 * 里，现在它被提到构造函数的注释上。
 */
class LayerTable {
public:
    /**
     * \param data 方块数据。构造时按贴图名排序，建立"名字 → 层号"。
     */
    explicit LayerTable(const mc::GameData& data);

    /**
     * \param tile 贴图名（不带路径与扩展名）。
     * \returns 层号；名字不存在返回 -1。
     */
    [[nodiscard]] int layer(const std::string& tile) const;

    /** \returns 按层号排好的贴图名，用于按顺序装图集。 */
    [[nodiscard]] const std::vector<std::string>& names() const noexcept { return m_names; }

private:
    std::vector<std::string> m_names;
    std::unordered_map<std::string, int> m_lookup;
};

/**
 * 一块区块的网格数据。
 *
 * 分成两套：立方体面走不透明管线（背面剔除），十字精灵走另一条管线（不剔除、
 * 片元里做 alpha 裁剪）。分开的原因是剔除规则不同，混在一条管线里总有一半是错的。
 */
struct ChunkMesh {
    std::vector<TerrainVertex> vertices;        /**< 立方体面的顶点。 */
    std::vector<std::uint32_t> indices;         /**< 立方体面的 32 位索引。 */
    std::vector<TerrainVertex> sprite_vertices; /**< 十字精灵的顶点。 */
    std::vector<std::uint32_t> sprite_indices;  /**< 十字精灵的 32 位索引。 */
    std::vector<TerrainVertex> water_vertices;  /**< 液体表面的顶点。 */
    std::vector<std::uint32_t> water_indices;   /**< 液体表面的 32 位索引。 */
    glm::vec3 bounds_min{0.0F};                 /**< 世界空间包围盒下界。 */
    glm::vec3 bounds_max{0.0F};                 /**< 世界空间包围盒上界。 */
};

/**
 * 按世界坐标取方块。
 *
 * 跨区块的面剔除需要问邻居，而邻居可能在另一块 `Chunk` 里，所以这里收一个
 * 回调而不是收 `Chunk&`。实现方通常是区块网格的查表。
 */
using BlockAt = std::function<mc::BlockId(int world_x, int world_y, int world_z)>;

/** 天光查询：返回 0..15。 */
using SkyAt = std::function<int(int world_x, int world_y, int world_z)>;

/**
 * 生成一块区块的网格。
 *
 * \param chunk 方块数据。
 * \param data 方块定义（取贴图名与不透明度）。
 * \param layers 图集层表。
 * \param at 世界坐标取方块；越界应返回 `mc::AIR_ID`。
 * \returns 网格；空的表示这块没有可见面。
 */
[[nodiscard]] ChunkMesh buildChunkMesh(const Chunk& chunk, const mc::GameData& data, const LayerTable& layers,
                                const SkyAt& sky, const SkyAt& block_light,
                                       const BlockAt& at);

}  // namespace game::world
