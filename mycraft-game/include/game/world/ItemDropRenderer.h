/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>

namespace game::world {

/**
 * 纯物品（没有方块贴图的掉落物）的小方块渲染。
 *
 * 方块物品走 `TerrainView::addItemBoxes`（用方块图集），但猪排/木棍这类物品
 * 在物品表里没有 placeBlock，图集里也没有对应的 tile。这里用一个 1×1 白贴图
 * 的立方体 + 每件物品的 tint 颜色来画，保证掉落物在视觉上一定看得见。
 */
class ItemDropRenderer {
public:
    /** 编译模型管线并建好立方体与白贴图。 */
    bool initialize(mc::IDevice& device);

    /**
     * 追加绘制包。
     *
     * \param drops 每件物品的世界坐标（底心）、tint 颜色与边长。
     */
    void addDrops(mc::RenderPass& pass,
                  const glm::mat4& view_projection,
                  std::span<const glm::vec3> positions,
                  std::span<const glm::vec4> tints,
                  float size);

    [[nodiscard]] bool ready() const noexcept { return m_ready; }

    void shutdown();

private:
    mc::ShaderRef m_vertex_shader;
    mc::ShaderRef m_fragment_shader;
    mc::PipelineRef m_pipeline;
    mc::TextureRef m_white_texture;
    mc::BufferRef m_vertex_buffer;
    mc::BufferRef m_index_buffer;
    std::uint32_t m_index_count = 0;
    bool m_ready = false;
};

}  // namespace game::world
