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

#include <glm/geometric.hpp>

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <algorithm>

using namespace game;

TEST_CASE("玩家盒体：6 个盒子、每个 24 顶点 36 索引") {
    const world::PlayerMeshData mesh = world::buildPlayerMesh();
    CHECK(mesh.vertices.size() == 6U * 24U);
    CHECK(mesh.indices.size() == 6U * 36U);
}

TEST_CASE("玩家盒体：索引都在范围内") {
    const world::PlayerMeshData mesh = world::buildPlayerMesh();
    const auto max_index = *std::max_element(mesh.indices.begin(), mesh.indices.end());
    CHECK(max_index < mesh.vertices.size());
}

TEST_CASE("玩家盒体：UV 全在皮肤图集内") {
    const world::PlayerMeshData mesh = world::buildPlayerMesh();
    for (const world::TerrainVertex& vertex : mesh.vertices) {
        CHECK(vertex.uv.x >= 0.0F);
        CHECK(vertex.uv.x <= 1.0F);
        CHECK(vertex.uv.y >= 0.0F);
        CHECK(vertex.uv.y <= 1.0F);
        CHECK(vertex.layer == doctest::Approx(0.0F));  // 皮肤不是图集层
    }
}

TEST_CASE("玩家盒体：法线是单位向量，模型高 1.8、脚底在 0") {
    const world::PlayerMeshData mesh = world::buildPlayerMesh();
    float min_y = 1e9F;
    float max_y = -1e9F;
    for (const world::TerrainVertex& vertex : mesh.vertices) {
        CHECK(glm::length(vertex.normal) == doctest::Approx(1.0F));
        min_y = std::min(min_y, vertex.position.y);
        max_y = std::max(max_y, vertex.position.y);
    }
    CHECK(min_y == doctest::Approx(0.0F));
    CHECK(max_y == doctest::Approx(1.8F));
}
