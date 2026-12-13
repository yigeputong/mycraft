/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/world/PlayerMesh.h"

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace game::world {

namespace {

// 与旧客户端 Game.cpp:43-83 相同的面顺序：右、左、上、下、前、后。
constexpr int kFaceIndices[6][4] = {
    {1, 5, 6, 2}, {3, 7, 4, 0}, {7, 6, 5, 4}, {0, 1, 2, 3}, {3, 2, 6, 7}, {0, 4, 5, 1},
};
constexpr float kFaceNormals[6][3] = {
    {1.0F, 0.0F, 0.0F},  {-1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F},
    {0.0F, -1.0F, 0.0F}, {0.0F, 0.0F, 1.0F},  {0.0F, 0.0F, -1.0F},
};

/** 皮肤图集边长（像素）。 */
constexpr float kAtlasSize = 64.0F;

/**
 * 追加一个盒子。
 *
 * \param rect 六面 UV 矩形，每个是 (u, v, w, h)，单位是像素。
 */
void appendBox(PlayerMeshData& mesh, const glm::vec3& center, const glm::vec3& size,
               const glm::vec4 rect[6]) {
    const glm::vec3 half = size * 0.5F;
    const float xs[2] = {center.x - half.x, center.x + half.x};
    const float ys[2] = {center.y - half.y, center.y + half.y};
    const float zs[2] = {center.z - half.z, center.z + half.z};
    // 顺序与旧代码一致：0..7 是 (x,y,z) 的二进制组合（x 最快，y 次之）。
    const glm::vec3 corners[8] = {
        {xs[0], ys[0], zs[0]}, {xs[1], ys[0], zs[0]}, {xs[1], ys[1], zs[0]}, {xs[0], ys[1], zs[0]},
        {xs[0], ys[0], zs[1]}, {xs[1], ys[0], zs[1]}, {xs[1], ys[1], zs[1]}, {xs[0], ys[1], zs[1]},
    };

    const std::uint32_t base = static_cast<std::uint32_t>(mesh.vertices.size());
    for (int face = 0; face < 6; ++face) {
        const glm::vec4& r = rect[face];
        // 面上的四个角，顺序与旧代码的 face 表一致。
        const int* order = kFaceIndices[face];
        const float u0 = r.x / kAtlasSize;
        const float v0 = r.y / kAtlasSize;
        const float u1 = (r.x + r.z) / kAtlasSize;
        const float v1 = (r.y + r.w) / kAtlasSize;

        TerrainVertex vtx[4];
        for (int i = 0; i < 4; ++i) {
            vtx[i].position = corners[order[i]];
            vtx[i].normal = glm::vec3(kFaceNormals[face][0], kFaceNormals[face][1], kFaceNormals[face][2]);
            vtx[i].layer = 0.0F;
            vtx[i].ao = 1.0F;
            vtx[i].light = glm::vec4(1.0F, 0.0F, 0.0F, 0.0F);
        }
        // 每个面的 uv 起点与展开方向按面的朝向：旧代码用像素矩形直接铺满一面。
        vtx[0].uv = {u0, v0};
        vtx[1].uv = {u1, v0};
        vtx[2].uv = {u1, v1};
        vtx[3].uv = {u0, v1};

        mesh.vertices.insert(mesh.vertices.end(), vtx, vtx + 4);
        const std::uint32_t v = base + static_cast<std::uint32_t>(face * 4);
        mesh.indices.insert(mesh.indices.end(), {v, v + 1, v + 2, v + 2, v + 3, v});
    }
}

}  // namespace

PlayerMeshData buildPlayerMesh() {
    PlayerMeshData mesh;
    mesh.vertices.reserve(static_cast<std::size_t>(6U) * 24U);
    mesh.indices.reserve(static_cast<std::size_t>(6U) * 36U);

    // 头。rect 顺序 = 面顺序：右(+X)/左(-X)/上(+Y)/下(-Y)/前(+Z)/后(-Z)。
    {
        const glm::vec4 rect[6] = {
            {0.0F, 8.0F, 8.0F, 8.0F},   {16.0F, 8.0F, 8.0F, 8.0F}, {8.0F, 0.0F, 8.0F, 8.0F},
            {16.0F, 0.0F, 8.0F, 8.0F},  {8.0F, 8.0F, 8.0F, 8.0F},  {24.0F, 8.0F, 8.0F, 8.0F},
        };
        appendBox(mesh, glm::vec3(0.0F, 1.55F, 0.0F), glm::vec3(0.5F), rect);
    }
    // 身体。
    {
        const glm::vec4 rect[6] = {
            {16.0F, 20.0F, 4.0F, 12.0F}, {28.0F, 20.0F, 4.0F, 12.0F}, {20.0F, 16.0F, 8.0F, 4.0F},
            {28.0F, 16.0F, 8.0F, 4.0F},  {20.0F, 20.0F, 8.0F, 12.0F}, {32.0F, 20.0F, 8.0F, 12.0F},
        };
        appendBox(mesh, glm::vec3(0.0F, 1.05F, 0.0F), glm::vec3(0.5F, 0.5F, 0.25F), rect);
    }
    // 双臂。
    {
        const glm::vec4 rect[6] = {
            {40.0F, 20.0F, 4.0F, 12.0F}, {48.0F, 20.0F, 4.0F, 12.0F}, {44.0F, 16.0F, 4.0F, 4.0F},
            {48.0F, 16.0F, 4.0F, 4.0F},  {44.0F, 20.0F, 4.0F, 12.0F}, {52.0F, 20.0F, 4.0F, 12.0F},
        };
        appendBox(mesh, glm::vec3(0.375F, 0.75F, 0.0F), glm::vec3(0.25F, 0.5F, 0.25F), rect);
        appendBox(mesh, glm::vec3(-0.375F, 0.75F, 0.0F), glm::vec3(0.25F, 0.5F, 0.25F), rect);
    }
    // 双腿。
    {
        const glm::vec4 rect[6] = {
            {0.0F, 20.0F, 4.0F, 12.0F},  {8.0F, 20.0F, 4.0F, 12.0F}, {4.0F, 16.0F, 4.0F, 4.0F},
            {8.0F, 16.0F, 4.0F, 4.0F},   {4.0F, 20.0F, 4.0F, 12.0F}, {12.0F, 20.0F, 4.0F, 12.0F},
        };
        appendBox(mesh, glm::vec3(0.125F, 0.4F, 0.0F), glm::vec3(0.25F, 0.8F, 0.25F), rect);
        appendBox(mesh, glm::vec3(-0.125F, 0.4F, 0.0F), glm::vec3(0.25F, 0.8F, 0.25F), rect);
    }
    return mesh;
}

}  // namespace game::world
