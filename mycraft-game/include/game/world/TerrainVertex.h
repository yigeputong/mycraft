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
 * # CategoryTerrainVertex
 *
 * 地形顶点与它的布局。
 *
 * 这里刻意只依赖 glm 与 `MyCraft/rhi.hpp`：旧的 `game/client/RenderTypes.h`
 * 末尾包含了 `MyCraft/service/IRenderService.hpp`，任何包含它的文件都会被
 * 拖回旧引擎，于是新客户端永远链不上地形。R7-4 删掉旧引擎之后，这两份顶点
 * 定义会合成一份。
 *
 * 字段顺序与着色器里的 location 一一对应：
 *
 * | location | 字段       | 格式 |
 * |----------|------------|------|
 * | 0        | `position` | vec3 |
 * | 1        | `normal`   | vec3 |
 * | 2        | `uv`       | vec2 |
 * | 3        | `layer`    | float（图集层号） |
 * | 4        | `ao`       | float |
 * | 5        | `light`    | vec4 |
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include <MyCraft/rhi.hpp>

namespace game::world {

/**
 * 一个地形顶点。56 字节，可以直接整块拷给 GPU。
 */
struct TerrainVertex {
    glm::vec3 position{0.0F, 0.0F, 0.0F};        /**< 世界坐标。 */
    glm::vec3 normal{0.0F, 1.0F, 0.0F};          /**< 面法线。 */
    glm::vec2 uv{0.0F, 0.0F};                    /**< 贴图坐标，0~1。 */
    float layer = 0.0F;                          /**< 图集层号。 */
    float ao = 1.0F;                             /**< 环境光遮蔽，1 表示不受遮挡。 */
    glm::vec4 light{1.0F, 0.0F, 0.0F, 0.0F};     /**< 预留：天空光 / 方块光。 */
};

/**
 * \returns 地形顶点的布局，供 `PipelineDesc::vertex_layout` 使用。
 */
[[nodiscard]] inline mc::VertexLayout terrainVertexLayout() {
    static_assert(sizeof(TerrainVertex) == 56, "TerrainVertex 必须保持 56 字节");

    mc::VertexLayout layout;
    layout.stride = static_cast<std::uint32_t>(sizeof(TerrainVertex));
    layout.attributes = {
        mc::VertexAttribute{.location = 0,
                            .format = mc::VertexFormat::Vec3,
                            .offset = static_cast<std::uint32_t>(offsetof(TerrainVertex, position))},
        mc::VertexAttribute{.location = 1,
                            .format = mc::VertexFormat::Vec3,
                            .offset = static_cast<std::uint32_t>(offsetof(TerrainVertex, normal))},
        mc::VertexAttribute{.location = 2,
                            .format = mc::VertexFormat::Vec2,
                            .offset = static_cast<std::uint32_t>(offsetof(TerrainVertex, uv))},
        mc::VertexAttribute{.location = 3,
                            .format = mc::VertexFormat::Float,
                            .offset = static_cast<std::uint32_t>(offsetof(TerrainVertex, layer))},
        mc::VertexAttribute{.location = 4,
                            .format = mc::VertexFormat::Float,
                            .offset = static_cast<std::uint32_t>(offsetof(TerrainVertex, ao))},
        mc::VertexAttribute{.location = 5,
                            .format = mc::VertexFormat::Vec4,
                            .offset = static_cast<std::uint32_t>(offsetof(TerrainVertex, light))},
    };
    return layout;
}

/**
 * 把顶点数组摊成一串字节。
 *
 * \param vertices 顶点。
 * \returns 字节视图，可以直接喂给 `IDevice::updateBuffer`。
 */
[[nodiscard]] inline std::vector<std::byte> toVertexBytes(std::span<const TerrainVertex> vertices) {
    const auto* first = reinterpret_cast<const std::byte*>(vertices.data());
    return std::vector<std::byte>(first, first + (vertices.size() * sizeof(TerrainVertex)));
}

/**
 * 把索引数组摊成一串字节。
 *
 * \param indices 32 位索引。
 * \returns 字节视图。
 */
[[nodiscard]] inline std::vector<std::byte> toIndexBytes(std::span<const std::uint32_t> indices) {
    const auto* first = reinterpret_cast<const std::byte*>(indices.data());
    return std::vector<std::byte>(first, first + (indices.size() * sizeof(std::uint32_t)));
}

}  // namespace game::world
