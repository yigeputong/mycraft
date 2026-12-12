/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/world/PlayerRenderer.h"

#include <MyCraft/asset.hpp>
#include <MyCraft/core.hpp>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cstring>

namespace game::world {

namespace {

// 皮肤加载/管线失败只需要警告：远端玩家不画也不该让主循环停摆。
const mc::Logger log{"player"};

/** 与 `model.vert.hlsl` 一致的 push constant：两个 mat4 + tint。 */
struct PushConstants {
    glm::mat4 view_projection{1.0F};
    glm::mat4 model{1.0F};
    glm::vec4 tint{1.0F};
};

static_assert(sizeof(PushConstants) == 144U);

mc::TextureRef createSkinTexture(mc::IDevice& device, std::uint32_t width, std::uint32_t height,
                                 std::span<const std::byte> pixels) {
    mc::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.array_layers = 1;
    desc.mip_levels = 1;
    desc.format = mc::TextureFormat::RGBA8_UNorm;
    desc.usage = mc::TextureUsage::Sampled;
    // 方块游戏保持一致：最近邻，拉近也不糊。
    desc.sampler.min_filter = mc::Filter::Nearest;
    desc.sampler.mag_filter = mc::Filter::Nearest;
    desc.sampler.wrap_u = mc::WrapMode::ClampToEdge;
    desc.sampler.wrap_v = mc::WrapMode::ClampToEdge;
    desc.debug_name = "player-skin";
    mc::TextureRef texture = device.createTexture(desc);
    if (!texture.valid()) {
        return {};
    }
    device.updateTexture(texture.handle(), 0, 0, pixels);
    return texture;
}

}  // namespace

bool PlayerRenderer::initialize(mc::IDevice& device, const std::string& texture_path) {
    const PlayerMeshData mesh = buildPlayerMesh();
    if (mesh.vertices.empty() || mesh.indices.empty()) {
        return false;
    }

    auto image = mc::loadImage(texture_path);
    if (!image) {
        log.warn("player  : 读取皮肤失败（{}），远端玩家不渲染", mc::errorText(image.error()));
        return false;
    }
    m_skin = createSkinTexture(device, image->width, image->height,
                               std::span<const std::byte>(image->rgba.data(), image->rgba.size()));
    if (!m_skin.valid()) {
        log.warn("player  : 创建皮肤纹理失败");
        return false;
    }

    mc::BufferDesc vertex_desc;
    vertex_desc.size = mesh.vertices.size() * sizeof(TerrainVertex);
    vertex_desc.usage = mc::BufferUsage::Vertex;
    vertex_desc.debug_name = "player-mesh-vertices";
    m_vertex_buffer = device.createBuffer(vertex_desc);
    if (!m_vertex_buffer.valid()) {
        return false;
    }
    device.updateBuffer(m_vertex_buffer.handle(), 0,
                        std::span<const std::byte>(reinterpret_cast<const std::byte*>(mesh.vertices.data()),
                                                   vertex_desc.size));

    mc::BufferDesc index_desc;
    index_desc.size = mesh.indices.size() * sizeof(std::uint32_t);
    index_desc.usage = mc::BufferUsage::Index;
    index_desc.debug_name = "player-mesh-indices";
    m_index_buffer = device.createBuffer(index_desc);
    if (!m_index_buffer.valid()) {
        return false;
    }
    device.updateBuffer(m_index_buffer.handle(), 0,
                        std::span<const std::byte>(reinterpret_cast<const std::byte*>(mesh.indices.data()),
                                                   index_desc.size));
    m_vertex_count = static_cast<std::uint32_t>(mesh.vertices.size());
    m_index_count = static_cast<std::uint32_t>(mesh.indices.size());

    m_vertex_shader = mc::loadShader(device, device.info().backend, "model", mc::ShaderStage::Vertex);
    m_fragment_shader = mc::loadShader(device, device.info().backend, "model", mc::ShaderStage::Fragment);
    if (!m_vertex_shader.valid() || !m_fragment_shader.valid()) {
        log.warn("player  : 加载模型着色器失败");
        return false;
    }

    mc::PipelineDesc desc;
    desc.vertex_shader = m_vertex_shader.handle();
    desc.fragment_shader = m_fragment_shader.handle();
    desc.vertex_layout = terrainVertexLayout();
    desc.push_constant_size = sizeof(PushConstants);
    desc.debug_name = "player-pipeline";
    desc.state.rasterizer.cull_mode = mc::CullMode::Back;
    desc.state.depth_stencil.depth_test = true;
    desc.state.depth_stencil.depth_write = true;
    m_pipeline = device.createPipeline(desc);
    if (!m_pipeline.valid()) {
        log.warn("player  : 创建玩家管线失败");
        return false;
    }
    return true;
}

void PlayerRenderer::shutdown() {
    m_pipeline.reset();
    m_vertex_shader.reset();
    m_fragment_shader.reset();
    m_skin.reset();
    m_vertex_buffer.reset();
    m_index_buffer.reset();
    m_vertex_count = 0U;
    m_index_count = 0U;
}

void PlayerRenderer::addPlayers(mc::RenderPass& pass, const glm::mat4& view_projection,
                                std::span<const game::net::RemotePlayerState> players,
                                std::uint16_t local_id) {
    if (!ready() || players.empty()) {
        return;
    }
    for (const game::net::RemotePlayerState& player : players) {
        if (player.id == local_id) {
            continue;
        }
        PushConstants push;
        push.view_projection = view_projection;
        push.tint = glm::vec4(1.0F);
        // 皮肤正面是 +Z，玩家 yaw=0 面朝 -Z，所以补 180°。
        push.model = glm::translate(glm::mat4(1.0F), glm::vec3(player.x, player.y, player.z)) *
                     glm::rotate(glm::mat4(1.0F), glm::radians(180.0F + player.yaw_degrees),
                                 glm::vec3(0.0F, 1.0F, 0.0F));

        mc::RenderPacket& packet = pass.append();
        packet.pipeline = m_pipeline.handle();
        packet.vertex_buffer = m_vertex_buffer.handle();
        packet.index_buffer = m_index_buffer.handle();
        packet.index_count = m_index_count;
        packet.wide_indices = true;
        packet.texture_count = 1U;
        packet.textures[0] = m_skin.handle();
        packet.push_size = sizeof(PushConstants);
        std::memcpy(packet.push_constants, &push, sizeof(PushConstants));
        packet.has_bounds = false;
    }
}

}  // namespace game::world
