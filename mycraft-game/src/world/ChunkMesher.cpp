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

namespace mg::world {

namespace {

// 六个面的四个角，围绕中心 (±0.5)。顺序与旧实现一致。
constexpr std::array<std::array<std::array<float, 3>, 4>, 6> kFaceOffsets = {{
    {{{0.5F, -0.5F, -0.5F}, {0.5F, 0.5F, -0.5F}, {0.5F, 0.5F, 0.5F}, {0.5F, -0.5F, 0.5F}}},      // +X
    {{{-0.5F, -0.5F, 0.5F}, {-0.5F, 0.5F, 0.5F}, {-0.5F, 0.5F, -0.5F}, {-0.5F, -0.5F, -0.5F}}},  // -X
    {{{-0.5F, 0.5F, 0.5F}, {0.5F, 0.5F, 0.5F}, {0.5F, 0.5F, -0.5F}, {-0.5F, 0.5F, -0.5F}}},      // +Y
    {{{-0.5F, -0.5F, -0.5F}, {0.5F, -0.5F, -0.5F}, {0.5F, -0.5F, 0.5F}, {-0.5F, -0.5F, 0.5F}}},  // -Y
    {{{0.5F, -0.5F, 0.5F}, {0.5F, 0.5F, 0.5F}, {-0.5F, 0.5F, 0.5F}, {-0.5F, -0.5F, 0.5F}}},      // +Z
    {{{-0.5F, -0.5F, -0.5F}, {-0.5F, 0.5F, -0.5F}, {0.5F, 0.5F, -0.5F}, {0.5F, -0.5F, -0.5F}}},  // -Z
}};

constexpr std::array<std::array<int, 3>, 6> kFaceNormals = {{
    {1, 0, 0},
    {-1, 0, 0},
    {0, 1, 0},
    {0, -1, 0},
    {0, 0, 1},
    {0, 0, -1},
}};

constexpr std::array<std::array<float, 2>, 4> kFaceUVs = {{
    {0.0F, 0.0F},
    {0.0F, 1.0F},
    {1.0F, 1.0F},
    {1.0F, 0.0F},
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

/**
 * 往网格里追加一个十字精灵（两片互相垂直的四边形）。
 *
 * 位置的取法与立方体不同：精灵占满整格，只往内缩 `kSpriteInset`，缩这一点是为了
 * 不和相邻方块共面打架（同平面处深度值相同，谁先画谁赢，会出现闪烁）。
 *
 * 法线固定朝上：精灵没有厚度，按真实朝向打光会一面亮一面黑，MC 也是这么处理的。
 *
 * \param mesh 目标网格。
 * \param world_x 方块世界坐标 X。
 * \param world_y 方块世界坐标 Y。块内局部层号。
 * \param world_z 方块世界坐标 Z。
 * \param layer 图集层号。
 */
void appendSprite(ChunkMesh& mesh, int world_x, int world_y, int world_z, int layer) {
    constexpr float kSpriteInset = 0.001F;

    const float x0 = static_cast<float>(world_x) + kSpriteInset;
    const float x1 = static_cast<float>(world_x + 1) - kSpriteInset;
    const float y0 = static_cast<float>(world_y);
    const float y1 = static_cast<float>(world_y + 1);
    const float z0 = static_cast<float>(world_z) + kSpriteInset;
    const float z1 = static_cast<float>(world_z + 1) - kSpriteInset;

    // 两片四边形沿两条对角线交叉：左下→右上、右下→左上。
    const std::array<std::array<glm::vec3, 4>, 2> quads{{
        {{{x0, y0, z0}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z0}}},
        {{{x1, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x1, y1, z0}}},
    }};
    // 与立方体面同一套 UV 方向：图集第 0 行是视觉顶行，所以 v 从 1 走到 0。
    const std::array<glm::vec2, 4> uvs{{{0.0F, 1.0F}, {1.0F, 1.0F}, {1.0F, 0.0F}, {0.0F, 0.0F}}};

    for (const std::array<glm::vec3, 4>& quad : quads) {
        const auto base_vertex = static_cast<std::uint32_t>(mesh.sprite_vertices.size());
        for (std::size_t corner = 0; corner < quad.size(); ++corner) {
            TerrainVertex vertex;
            vertex.position = quad[corner];
            vertex.normal = glm::vec3(0.0F, 1.0F, 0.0F);
            vertex.uv = uvs[corner];
            vertex.layer = static_cast<float>(layer);
            vertex.ao = 1.0F;
            vertex.light = glm::vec4(1.0F, 0.0F, 0.0F, 0.0F);
            mesh.sprite_vertices.push_back(vertex);
        }
        mesh.sprite_indices.insert(mesh.sprite_indices.end(), {base_vertex + 0U, base_vertex + 1U, base_vertex + 2U,
                                                               base_vertex + 2U, base_vertex + 3U, base_vertex + 0U});
    }
}

/**
 * 追加一个液体方块的可见面。
 *
 * 两条与普通方块不同的规则：
 *
 * - 水面比整格低一点（0.875），看起来才像液体而不是一块玻璃；侧面上边缘跟着下沉。
 * - 水与水之间不画内部面，否则水下会看到一层层横着的面。
 */
void appendLiquid(ChunkMesh& mesh, const mc::GameData& data, const LayerTable& layers, const BlockAt& at, int world_x,
                  int world_y, int world_z, const mc::BlockRender& render) {
    constexpr float kSurfaceOffset = 0.875F;

    std::array<bool, 6> visible{};
    for (int face = 0; face < 6; ++face) {
        const mc::BlockId neighbour =
            at(world_x + kFaceNormals[face][0], world_y + kFaceNormals[face][1], world_z + kFaceNormals[face][2]);
        if (neighbour == mc::AIR_ID) {
            visible[face] = true;
            continue;
        }
        const mc::BlockRender& neighbour_render = data.Get(neighbour).render;
        visible[face] = neighbour_render.isLiquid ? false : !neighbour_render.isOpaque;
    }

    for (int face = 0; face < 6; ++face) {
        if (!visible[face]) {
            continue;
        }

        const std::string& tile = faceTile(render, face);
        int layer = tile.empty() ? 0 : layers.layer(tile);
        if (layer < 0) {
            layer = 0;
        }

        const auto base_vertex = static_cast<std::uint32_t>(mesh.water_vertices.size());
        const glm::vec3 normal(static_cast<float>(kFaceNormals[face][0]), static_cast<float>(kFaceNormals[face][1]),
                               static_cast<float>(kFaceNormals[face][2]));

        for (int corner = 0; corner < 4; ++corner) {
            const float offset_x = kFaceOffsets[face][corner][0];
            const float offset_y = kFaceOffsets[face][corner][1];
            const float offset_z = kFaceOffsets[face][corner][2];

            TerrainVertex vertex;
            vertex.position =
                glm::vec3(static_cast<float>(world_x) + offset_x + 0.5F, static_cast<float>(world_y) + offset_y + 0.5F,
                          static_cast<float>(world_z) + offset_z + 0.5F);
            // 顶面以及侧面靠上的两个角压到 0.875，水面才不会和方块顶齐平。
            if (offset_y > 0.0F) {
                vertex.position.y = static_cast<float>(world_y) + kSurfaceOffset;
            }
            vertex.normal = normal;
            vertex.uv = glm::vec2(kFaceUVs[corner][0], 1.0F - kFaceUVs[corner][1]);
            vertex.layer = static_cast<float>(layer);
            vertex.ao = 1.0F;
            vertex.light = glm::vec4(1.0F, 0.0F, 0.0F, 0.0F);
            mesh.water_vertices.push_back(vertex);
        }

        mesh.water_indices.insert(mesh.water_indices.end(), {base_vertex + 0U, base_vertex + 1U, base_vertex + 2U,
                                                             base_vertex + 2U, base_vertex + 3U, base_vertex + 0U});
    }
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
    // 覆盖层不单独出现在方块 JSON 的 tint 表里；固定登记一次，让共享层号顺序一致。
    if (std::find(m_names.begin(), m_names.end(), "grass_block_side_overlay") == m_names.end()) {
        m_names.emplace_back("grass_block_side_overlay");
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

/**
 * 这个方块会不会挡住环境光。
 *
 * 透明的（玻璃不算，它 isOpaque 是 false）与空气都不挡。
 *
 * \param at 取方块的回调。
 * \param data 方块数据。
 * \param wx 世界坐标 X。
 * \param wy 世界坐标 Y。
 * \param wz 世界坐标 Z。
 * \returns 挡住返回 true。
 */
[[nodiscard]] bool blocksSky(const BlockAt& at, const mc::GameData& data, int wx, int wy, int wz) {
    if (wy < 0 || wy >= CHUNK_SIZE_Y) {
        return false;
    }
    const mc::BlockId id = at(wx, wy, wz);
    if (id == mc::AIR_ID) {
        return false;
    }
    return data.Get(id).render.isOpaque;
}

/**
 * 算一个顶点的环境光遮蔽。
 *
 * MC 的经典做法：取该顶点所在的那个角，朝面的法线外侧看三个邻居——两个沿切向的
 * 边邻居和一个对角线邻居。两边都被挡时角上完全没光（0），否则按挡了几个给 1/3 到 1。
 *
 * \param at 取方块的回调。
 * \param data 方块数据。
 * \param world_x 方块世界坐标 X。
 * \param world_y 方块世界坐标 Y。
 * \param world_z 方块世界坐标 Z。
 * \param face 面号（0..5，见 kFaceNormals）。
 * \param corner 角号（0..3，见 kFaceOffsets）。
 * \returns 0..1 的遮蔽系数，1 表示全亮。
 */
[[nodiscard]] float cornerOcclusion(const BlockAt& at, const mc::GameData& data, int world_x, int world_y, int world_z,
                                    int face, int corner) {
    const int axis = (kFaceNormals[face][0] != 0) ? 0 : ((kFaceNormals[face][1] != 0) ? 1 : 2);
    const int axis_p = (axis + 1) % 3;
    const int axis_q = (axis + 2) % 3;

    // 面外侧那一格是起点，再沿两个切向各走一格，得到边邻居与对角邻居。
    std::array<int, 3> base{{0, 0, 0}};
    base[static_cast<std::size_t>(axis)] = kFaceNormals[face][axis];

    const int dir_p = (kFaceOffsets[face][corner][static_cast<std::size_t>(axis_p)] > 0.0F) ? 1 : -1;
    const int dir_q = (kFaceOffsets[face][corner][static_cast<std::size_t>(axis_q)] > 0.0F) ? 1 : -1;

    std::array<int, 3> side_p = base;
    side_p[static_cast<std::size_t>(axis_p)] += dir_p;
    std::array<int, 3> side_q = base;
    side_q[static_cast<std::size_t>(axis_q)] += dir_q;
    std::array<int, 3> diag = side_p;
    diag[static_cast<std::size_t>(axis_q)] += dir_q;

    const auto occluded = [&](const std::array<int, 3>& offset) {
        return blocksSky(at, data, world_x + offset[0], world_y + offset[1], world_z + offset[2]);
    };

    const bool side_1 = occluded(side_p);
    const bool side_2 = occluded(side_q);
    const int corner_blocked = occluded(diag) ? 1 : 0;
    if (side_1 && side_2) {
        return 0.0F;
    }
    const int level = 3 - ((side_1 ? 1 : 0) + (side_2 ? 1 : 0) + corner_blocked);
    return static_cast<float>(level) / 3.0F;
}
/**
 * 一个顶点取到的天光（0..1）。
 *
 * 取面外那层的 2×2 四点平均：只取正对的那一格会让光照一格一个台阶，平均之后
 * 明暗过渡落在顶点上，插值出来是连续的。
 *
 * \param sky 天光查询。
 * \param world_x 方块世界坐标 X。
 * \param world_y 方块世界坐标 Y。
 * \param world_z 方块世界坐标 Z。
 * \param face 面号（0..5）。
 * \param corner 角号（0..3）。
 * \returns 0..1。
 */
[[nodiscard]] float cornerSky(const SkyAt& sky, int world_x, int world_y, int world_z, int face, int corner) {
    const int axis = (kFaceNormals[face][0] != 0) ? 0 : ((kFaceNormals[face][1] != 0) ? 1 : 2);
    const int axis_p = (axis + 1) % 3;
    const int axis_q = (axis + 2) % 3;

    std::array<int, 3> base{{0, 0, 0}};
    base[static_cast<std::size_t>(axis)] = kFaceNormals[face][axis];
    const int dir_p = (kFaceOffsets[face][corner][static_cast<std::size_t>(axis_p)] > 0.0F) ? 1 : -1;
    const int dir_q = (kFaceOffsets[face][corner][static_cast<std::size_t>(axis_q)] > 0.0F) ? 1 : -1;

    int sum = 0;
    for (int step_p = 0; step_p <= 1; ++step_p) {
        for (int step_q = 0; step_q <= 1; ++step_q) {
            std::array<int, 3> cell = base;
            cell[static_cast<std::size_t>(axis_p)] += step_p * dir_p;
            cell[static_cast<std::size_t>(axis_q)] += step_q * dir_q;
            sum += sky(world_x + cell[0], world_y + cell[1], world_z + cell[2]);
        }
    }
    return static_cast<float>(sum) / (4.0F * 15.0F);
}
ChunkMesh buildChunkMesh(const Chunk& chunk, const mc::GameData& data, const LayerTable& layers, const SkyAt& sky,
                         const SkyAt& block_light, const BlockAt& at) {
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
                const int world_x = base_x + lx;
                const int world_z = base_z + lz;

                // 十字草/花/火把：无厚度的精灵，走 sprite 那一套顶点。
                if (def.render.isCross) {
                    const std::string& tile = def.render.ForSide().tile;
                    int sprite_layer = tile.empty() ? 0 : layers.layer(tile);
                    if (sprite_layer < 0) {
                        sprite_layer = 0;
                    }
                    appendSprite(mesh, world_x, ly, world_z, sprite_layer);
                    continue;
                }

                // 液体单独走一套几何：顶面下沉一格内高度，且水与水之间不画内部面。
                if (def.render.isLiquid) {
                    appendLiquid(mesh, data, layers, at, world_x, ly, world_z, def.render);
                    continue;
                }

                // 哪几面看得见：邻居不透明就挡住。
                std::array<bool, 6> visible{};
                for (int face = 0; face < 6; ++face) {
                    const mc::BlockId neighbour = at(world_x + kFaceNormals[face][0], ly + kFaceNormals[face][1],
                                                     world_z + kFaceNormals[face][2]);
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
                    int overlay_layer = -1;
                    if (face != 2 && face != 3 && tile == "grass_block_side") {
                        overlay_layer = layers.layer("grass_block_side_overlay");
                    }

                    const auto base_vertex = static_cast<std::uint32_t>(mesh.vertices.size());
                    const glm::vec3 normal(static_cast<float>(kFaceNormals[face][0]),
                                           static_cast<float>(kFaceNormals[face][1]),
                                           static_cast<float>(kFaceNormals[face][2]));

                    std::array<float, 4> corner_ao{};
                    for (int corner = 0; corner < 4; ++corner) {
                        corner_ao[static_cast<std::size_t>(corner)] =
                            cornerOcclusion(at, data, world_x, ly, world_z, face, corner);

                        TerrainVertex vertex;
                        vertex.position = glm::vec3(static_cast<float>(world_x) + kFaceOffsets[face][corner][0] + 0.5F,
                                                    static_cast<float>(ly) + kFaceOffsets[face][corner][1] + 0.5F,
                                                    static_cast<float>(world_z) + kFaceOffsets[face][corner][2] + 0.5F);
                        vertex.normal = normal;
                        // 图集第 0 行是视觉顶行，所以 v 要翻。
                        vertex.uv = glm::vec2(kFaceUVs[corner][0], 1.0F - kFaceUVs[corner][1]);
                        vertex.layer = static_cast<float>(layer);
                        vertex.ao = corner_ao[static_cast<std::size_t>(corner)];
                        // light.z 复用为覆盖层号+1（0 表示无覆盖层），不扩大顶点布局。
                        vertex.light =
                            glm::vec4(cornerSky(sky, world_x, ly, world_z, face, corner),
                                      cornerSky(block_light, world_x, ly, world_z, face, corner),
                                      overlay_layer >= 0 ? static_cast<float>(overlay_layer + 1) : 0.0F, 0.0F);
                        mesh.vertices.push_back(vertex);
                    }

                    // 四个角的遮蔽值不一样时，沿哪条对角线切开会形成不同的明暗走向。
                    // 选"两个大值同侧"的那条，避免出现明显的三角面片感。
                    if (corner_ao[0] + corner_ao[2] > corner_ao[1] + corner_ao[3]) {
                        mesh.indices.insert(mesh.indices.end(), {base_vertex + 1U, base_vertex + 2U, base_vertex + 3U,
                                                                 base_vertex + 3U, base_vertex + 0U, base_vertex + 1U});
                    } else {
                        mesh.indices.insert(mesh.indices.end(), {base_vertex + 0U, base_vertex + 1U, base_vertex + 2U,
                                                                 base_vertex + 2U, base_vertex + 3U, base_vertex + 0U});
                    }
                }
            }
        }
    }

    return mesh;
}

}  // namespace mg::world
