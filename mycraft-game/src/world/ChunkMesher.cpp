/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/world/ChunkMesher.h"

#include <algorithm>
#include <array>

namespace game::world {

namespace {

// 六个面的四个角，围绕中心 (±0.5)。顺序与旧实现一致。
constexpr std::array<std::array<std::array<float, 3>, 4>, 6> kFaceOffsets = {{
    {{{0.5F, -0.5F, -0.5F}, {0.5F, 0.5F, -0.5F}, {0.5F, 0.5F, 0.5F}, {0.5F, -0.5F, 0.5F}}},   // +X
    {{{-0.5F, -0.5F, 0.5F}, {-0.5F, 0.5F, 0.5F}, {-0.5F, 0.5F, -0.5F}, {-0.5F, -0.5F, -0.5F}}},  // -X
    {{{-0.5F, 0.5F, 0.5F}, {0.5F, 0.5F, 0.5F}, {0.5F, 0.5F, -0.5F}, {-0.5F, 0.5F, -0.5F}}},     // +Y
    {{{-0.5F, -0.5F, -0.5F}, {0.5F, -0.5F, -0.5F}, {0.5F, -0.5F, 0.5F}, {-0.5F, -0.5F, 0.5F}}},  // -Y
    {{{0.5F, -0.5F, 0.5F}, {0.5F, 0.5F, 0.5F}, {-0.5F, 0.5F, 0.5F}, {-0.5F, -0.5F, 0.5F}}},     // +Z
    {{{-0.5F, -0.5F, -0.5F}, {-0.5F, 0.5F, -0.5F}, {0.5F, 0.5F, -0.5F}, {0.5F, -0.5F, -0.5F}}},  // -Z
}};

constexpr std::array<std::array<int, 3>, 6> kFaceNormals = {{
    {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
}};

constexpr std::array<std::array<float, 2>, 4> kFaceUVs = {{
    {0.0F, 0.0F}, {0.0F, 1.0F}, {1.0F, 1.0F}, {1.0F, 0.0F},
}};

/**
 * 取某个面该用哪张贴图。
 *
 * \param render 方块渲染定义。
 * \param face 面号。
 * \returns 贴图名。
 */
[[nodiscard]] const std::string& faceTile(const mc::BlockRender& render, int face) {
    if (face == 2) {
        return render.ForTop().tile;
    }
    if (face == 3) {
        return render.ForBottom().tile;
    }
    return render.ForSide().tile;
}

}  // namespace

LayerTable::LayerTable(const mc::GameData& data) {
    // 图集与层号必须同序：两边都按名字排序，名字是唯一键。
    const std::unordered_map<std::string, std::string> tints = data.CollectTileTints();
    m_names.reserve(tints.size());
    for (const auto& [name, tint] : tints) {
        static_cast<void>(tint);
        m_names.push_back(name);
    }
    std::sort(m_names.begin(), m_names.end());

    m_lookup.reserve(m_names.size());
    for (std::size_t index = 0; index < m_names.size(); ++index) {
        m_lookup.emplace(m_names[index], static_cast<int>(index));
    }
}

int LayerTable::layer(const std::string& tile) const {
    const auto it = m_lookup.find(tile);
    return it == m_lookup.end() ? -1 : it->second;
}

ChunkMesh buildChunkMesh(const Chunk& chunk, const mc::GameData& data, const LayerTable& layers, const BlockAt& at) {
    ChunkMesh mesh;

    const int base_x = chunk.chunk_x * CHUNK_SIZE_X;
    const int base_z = chunk.chunk_z * CHUNK_SIZE_Z;

    mesh.bounds_min = glm::vec3(static_cast<float>(base_x), 0.0F, static_cast<float>(base_z));
    mesh.bounds_max = glm::vec3(static_cast<float>(base_x + CHUNK_SIZE_X), static_cast<float>(CHUNK_SIZE_Y),
                                static_cast<float>(base_z + CHUNK_SIZE_Z));

    for (int ly = 0; ly < CHUNK_SIZE_Y; ++ly) {
        for (int lz = 0; lz < CHUNK_SIZE_Z; ++lz) {
            for (int lx = 0; lx < CHUNK_SIZE_X; ++lx) {
                const mc::BlockId id = chunk.blocks[ChunkIndex(lx, ly, lz)];
                if (id == mc::AIR_ID) {
                    continue;
                }

                const mc::BlockDefinition& def = data.Get(id);
                // 十字草/花/火把是无厚度的精灵，这一版先跳过——按立方体画出来
                // 就是草皮上散落的黑方块。旧实现有 AppendSprite/AppendTorch 两套
                // 专用四边形，等 R7-4 把渲染链补齐时再接。
                if (def.render.isCross) {
                    continue;
                }
                const int world_x = base_x + lx;
                const int world_z = base_z + lz;

                // 哪几面看得见：邻居不透明就挡住。
                std::array<bool, 6> visible{};
                for (int face = 0; face < 6; ++face) {
                    const mc::BlockId neighbour =
                        at(world_x + kFaceNormals[face][0], ly + kFaceNormals[face][1], world_z + kFaceNormals[face][2]);
                    if (neighbour == mc::AIR_ID) {
                        visible[face] = true;
                        continue;
                    }
                    const mc::BlockRender& neighbour_render = data.Get(neighbour).render;
                    visible[face] = !neighbour_render.isOpaque;
                }

                for (int face = 0; face < 6; ++face) {
                    if (!visible[face]) {
                        continue;
                    }

                    const std::string& tile = faceTile(def.render, face);
                    int layer = tile.empty() ? 0 : layers.layer(tile);
                    if (layer < 0) {
                        layer = 0;
                    }

                    const auto base_vertex = static_cast<std::uint32_t>(mesh.vertices.size());
                    const glm::vec3 normal(static_cast<float>(kFaceNormals[face][0]),
                                           static_cast<float>(kFaceNormals[face][1]),
                                           static_cast<float>(kFaceNormals[face][2]));

                    for (int corner = 0; corner < 4; ++corner) {
                        TerrainVertex vertex;
                        vertex.position = glm::vec3(static_cast<float>(world_x) + kFaceOffsets[face][corner][0] + 0.5F,
                                                    static_cast<float>(ly) + kFaceOffsets[face][corner][1] + 0.5F,
                                                    static_cast<float>(world_z) + kFaceOffsets[face][corner][2] + 0.5F);
                        vertex.normal = normal;
                        // 图集第 0 行是视觉顶行，所以 v 要翻。
                        vertex.uv = glm::vec2(kFaceUVs[corner][0], 1.0F - kFaceUVs[corner][1]);
                        vertex.layer = static_cast<float>(layer);
                        vertex.ao = 1.0F;
                        vertex.light = glm::vec4(1.0F, 0.0F, 0.0F, 0.0F);
                        mesh.vertices.push_back(vertex);
                    }

                    mesh.indices.insert(mesh.indices.end(),
                                        {base_vertex + 0U, base_vertex + 1U, base_vertex + 2U, base_vertex + 2U,
                                         base_vertex + 3U, base_vertex + 0U});
                }
            }
        }
    }

    return mesh;
}

}  // namespace game::world
