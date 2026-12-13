/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/world/ItemDropRenderer.h"

#include <array>
#include <cstring>

#include <glm/gtc/matrix_transform.hpp>

#include <MyCraft/asset.hpp>
#include <MyCraft/core.hpp>

#include "game/world/TerrainVertex.h"

namespace game::world {
namespace {

const mc::Logger log{"itemdrop"};

struct PushConstants {
    glm::mat4 view_projection{1.0F};
    glm::mat4 model{1.0F};
    glm::vec4 tint{1.0F};
};
static_assert(sizeof(PushConstants) == 144);

struct Face {
    glm::vec3 normal;
    glm::vec3 corners[4];
};

// 单位立方体（-0.5..0.5），每面两个三角形；UV 直接 0..1，靠白贴图上色。
constexpr Face kFaces[6] = {
    {{1.0F, 0.0F, 0.0F}, {{0.5F, -0.5F, -0.5F}, {0.5F, -0.5F, 0.5F}, {0.5F, 0.5F, 0.5F}, {0.5F, 0.5F, -0.5F}}},
    {{-1.0F, 0.0F, 0.0F}, {{-0.5F, -0.5F, 0.5F}, {-0.5F, -0.5F, -0.5F}, {-0.5F, 0.5F, -0.5F}, {-0.5F, 0.5F, 0.5F}}},
    {{0.0F, 1.0F, 0.0F}, {{-0.5F, 0.5F, -0.5F}, {0.5F, 0.5F, -0.5F}, {0.5F, 0.5F, 0.5F}, {-0.5F, 0.5F, 0.5F}}},
    {{0.0F, -1.0F, 0.0F}, {{-0.5F, -0.5F, 0.5F}, {0.5F, -0.5F, 0.5F}, {0.5F, -0.5F, -0.5F}, {-0.5F, -0.5F, -0.5F}}},
    {{0.0F, 0.0F, 1.0F}, {{-0.5F, -0.5F, 0.5F}, {-0.5F, 0.5F, 0.5F}, {0.5F, 0.5F, 0.5F}, {0.5F, -0.5F, 0.5F}}},
    {{0.0F, 0.0F, -1.0F}, {{0.5F, -0.5F, -0.5F}, {0.5F, 0.5F, -0.5F}, {-0.5F, 0.5F, -0.5F}, {-0.5F, -0.5F, -0.5F}}},
};

constexpr glm::vec2 kFaceUvs[4] = {{0.0F, 1.0F}, {1.0F, 1.0F}, {1.0F, 0.0F}, {0.0F, 0.0F}};

}  // namespace

bool ItemDropRenderer::initialize(mc::IDevice& device) {
    const mc::Backend backend = device.info().backend;
    m_vertex_shader = mc::loadShader(device, backend, "model", mc::ShaderStage::Vertex);
    m_fragment_shader = mc::loadShader(device, backend, "model", mc::ShaderStage::Fragment);
    if (!m_vertex_shader.valid() || !m_fragment_shader.valid()) {
        log.error("模型着色器加载失败，掉落物不渲染");
        return false;
    }

    mc::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_shader = m_vertex_shader.handle();
    pipeline_desc.fragment_shader = m_fragment_shader.handle();
    pipeline_desc.vertex_layout = terrainVertexLayout();
    pipeline_desc.state.rasterizer.cull_mode = mc::CullMode::Back;
    pipeline_desc.state.depth_stencil.depth_test = true;
    pipeline_desc.state.depth_stencil.depth_write = true;
    pipeline_desc.color_format = mc::TextureFormat::RGBA8_UNorm;
    pipeline_desc.depth_format = mc::TextureFormat::D32_SFloat;
    pipeline_desc.push_constant_size = sizeof(PushConstants);
    pipeline_desc.debug_name = "item-drop";
    m_pipeline = device.createPipeline(pipeline_desc);
    if (!m_pipeline.valid()) {
        log.error("掉落物管线创建失败");
        return false;
    }

    // 1×1 白贴图：颜色全部靠 tint。
    const std::array<std::byte, 4> white{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
    mc::TextureDesc texture_desc;
    texture_desc.width = 1;
    texture_desc.height = 1;
    texture_desc.array_layers = 1;
    texture_desc.mip_levels = 1;
    texture_desc.format = mc::TextureFormat::RGBA8_UNorm;
    texture_desc.usage = mc::TextureUsage::Sampled;
    texture_desc.sampler.min_filter = mc::Filter::Nearest;
    texture_desc.sampler.mag_filter = mc::Filter::Nearest;
    texture_desc.debug_name = "item-drop-white";
    m_white_texture = device.createTexture(texture_desc);
    if (!m_white_texture.valid()) {
        log.error("掉落物白贴图创建失败");
        return false;
    }
    device.updateTexture(m_white_texture.handle(), 0, 0, white);

    std::array<TerrainVertex, 24> vertices{};
    std::array<std::uint32_t, 36> indices{};
    for (int face = 0; face < 6; ++face) {
        for (int corner = 0; corner < 4; ++corner) {
            TerrainVertex& vertex = vertices[static_cast<std::size_t>(face) * 4U + static_cast<std::size_t>(corner)];
            vertex.position = kFaces[face].corners[corner];
            vertex.normal = kFaces[face].normal;
            vertex.uv = kFaceUvs[corner];
            vertex.layer = 0.0F;
            vertex.ao = 1.0F;
            vertex.light = glm::vec4(1.0F, 0.0F, 0.0F, 0.0F);
        }
        const std::uint32_t base = static_cast<std::uint32_t>(face * 4);
        const std::size_t index_base = static_cast<std::size_t>(face) * 6U;
        indices[index_base + 0] = base + 0;
        indices[index_base + 1] = base + 1;
        indices[index_base + 2] = base + 2;
        indices[index_base + 3] = base + 0;
        indices[index_base + 4] = base + 2;
        indices[index_base + 5] = base + 3;
    }

    mc::BufferDesc vertex_desc;
    vertex_desc.size = vertices.size() * sizeof(TerrainVertex);
    vertex_desc.usage = mc::BufferUsage::Vertex;
    vertex_desc.debug_name = "item-drop-vertices";
    m_vertex_buffer = device.createBuffer(vertex_desc);
    if (!m_vertex_buffer.valid()) {
        return false;
    }
    device.updateBuffer(m_vertex_buffer.handle(), 0, std::as_bytes(std::span(vertices)));

    mc::BufferDesc index_desc;
    index_desc.size = indices.size() * sizeof(std::uint32_t);
    index_desc.usage = mc::BufferUsage::Index;
    index_desc.debug_name = "item-drop-indices";
    m_index_buffer = device.createBuffer(index_desc);
    if (!m_index_buffer.valid()) {
        return false;
    }
    device.updateBuffer(m_index_buffer.handle(), 0, std::as_bytes(std::span(indices)));
    m_index_count = static_cast<std::uint32_t>(indices.size());

    m_ready = true;
    return true;
}

void ItemDropRenderer::addDrops(mc::RenderPass& pass,
                                const glm::mat4& view_projection,
                                std::span<const glm::vec3> positions,
                                std::span<const glm::vec4> tints,
                                float size) {
    if (!m_ready || positions.size() != tints.size()) {
        return;
    }
    for (std::size_t i = 0; i < positions.size(); ++i) {
        mc::RenderPacket& packet = pass.append();
        packet.pipeline = m_pipeline.handle();
        packet.vertex_buffer = m_vertex_buffer.handle();
        packet.index_buffer = m_index_buffer.handle();
        packet.index_count = m_index_count;
        packet.wide_indices = true;
        packet.texture_count = 1;
        packet.textures[0] = m_white_texture.handle();

        PushConstants push;
        push.view_projection = view_projection;
        push.model = glm::translate(glm::mat4(1.0F), positions[i]) *
                     glm::scale(glm::mat4(1.0F), glm::vec3(size));
        push.tint = tints[i];
        packet.push_size = sizeof(PushConstants);
        std::memcpy(packet.push_constants, &push, sizeof(PushConstants));
        packet.has_bounds = false;
    }
}

void ItemDropRenderer::shutdown() {
    m_index_buffer.reset();
    m_vertex_buffer.reset();
    m_white_texture.reset();
    m_pipeline.reset();
    m_fragment_shader.reset();
    m_vertex_shader.reset();
    m_ready = false;
}

}  // namespace game::world
