/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/world/ModelRenderer.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <utility>

#include "MyCraft/asset.hpp"
#include "game/world/TerrainVertex.h"

namespace game::world {
namespace {

// push constant 上限见 scene.hpp 的 kMaxPushConstantBytes（已放宽到 160 字节）：
// view_projection + model + tint 共 144 字节，tint 用来做受击闪红之类的整体着色。
struct PushConstants {
    glm::mat4 view_projection{1.0F};
    glm::mat4 model{1.0F};
    glm::vec4 tint{1.0F};
};
static_assert(sizeof(PushConstants) == 144, "模型 push constant 必须是 144 字节");

using NodeWorld = std::pair<int, glm::mat4>;

void collectNodes(const mc::GltfModel& model, int node_index, const glm::mat4& parent, std::vector<NodeWorld>& out) {
    if (node_index < 0 || node_index >= static_cast<int>(model.nodes.size())) {
        return;
    }
    const mc::GltfNode& node = model.nodes[static_cast<std::size_t>(node_index)];
    const glm::mat4 world = parent * node.local;
    out.emplace_back(node_index, world);
    for (const int child : node.children) {
        collectNodes(model, child, world, out);
    }
}

mc::TextureRef createTexture(mc::IDevice& device, std::uint32_t width, std::uint32_t height,
                             std::span<const std::byte> pixels) {
    mc::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.array_layers = 1;
    desc.mip_levels = 1;
    desc.format = mc::TextureFormat::RGBA8_UNorm;
    desc.usage = mc::TextureUsage::Sampled;
    // 方块游戏保持像素感：模型贴图与图集一样用最近邻，否则摄像机拉近后是糊的。
    desc.sampler.min_filter = mc::Filter::Nearest;
    desc.sampler.mag_filter = mc::Filter::Nearest;
    desc.sampler.wrap_u = mc::WrapMode::ClampToEdge;
    desc.sampler.wrap_v = mc::WrapMode::ClampToEdge;
    desc.debug_name = "model-texture";
    mc::TextureRef texture = device.createTexture(desc);
    if (!texture.valid()) {
        return {};
    }
    device.updateTexture(texture.handle(), 0, 0, pixels);
    return texture;
}

mc::TextureRef createWhiteTexture(mc::IDevice& device) {
    const std::array<std::byte, 4> white = {std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}};
    return createTexture(device, 1, 1, std::span<const std::byte>(white));
}

mc::Expected<mc::TextureRef> loadTextureFile(mc::IDevice& device, const std::string& path) {
    const auto image = mc::loadImage(path);
    if (!image.has_value()) {
        return mc::failAs<mc::TextureRef>("贴图加载失败: " + path);
    }
    mc::TextureRef texture = createTexture(device, image->width, image->height,
                                           std::span<const std::byte>(image->rgba.data(), image->rgba.size()));
    if (!texture.valid()) {
        return mc::failAs<mc::TextureRef>("贴图上传失败: " + path);
    }
    return std::move(texture);
}

}  // namespace

bool ModelRenderer::initialize(mc::IDevice& device, const mc::GltfModel& model, const std::string& texture_path) {
    m_ready = false;
    if (!model.valid()) {
        return false;
    }

    const mc::Backend backend = device.backend();
    m_vertex_shader = mc::loadShader(device, backend, "model", mc::ShaderStage::Vertex);
    m_fragment_shader = mc::loadShader(device, backend, "model", mc::ShaderStage::Fragment);
    if (!m_vertex_shader.valid() || !m_fragment_shader.valid()) {
        m_vertex_shader.reset();
        m_fragment_shader.reset();
        return false;
    }

    mc::PipelineDesc desc;
    desc.vertex_shader = m_vertex_shader.handle();
    desc.fragment_shader = m_fragment_shader.handle();
    desc.vertex_layout = terrainVertexLayout();
    desc.state.depth_stencil.depth_test = true;
    desc.state.depth_stencil.depth_write = true;
    desc.state.depth_stencil.depth_compare = mc::CompareOp::LessOrEqual;
    // glTF 的三角形按右手系、从外侧看逆时针为正面；引擎裁剪空间 Y 向下，
    // 绕序反转，所以这里按顺时针声明正面（与地形一致）。
    desc.state.rasterizer.cull_mode = mc::CullMode::Back;
    desc.state.rasterizer.front_face = mc::FrontFace::Clockwise;
    desc.color_format = mc::TextureFormat::RGBA8_UNorm;
    desc.depth_format = mc::TextureFormat::D32_SFloat;
    desc.push_constant_size = static_cast<std::uint32_t>(sizeof(PushConstants));
    desc.debug_name = "model";

    m_pipeline = device.createPipeline(desc);
    if (!m_pipeline.valid()) {
        m_vertex_shader.reset();
        m_fragment_shader.reset();
        return false;
    }

    if (!texture_path.empty()) {
        auto texture = loadTextureFile(device, texture_path);
        if (texture.has_value()) {
            m_default_texture = std::move(*texture);
        } else {
            m_default_texture = createWhiteTexture(device);
        }
    } else {
        m_default_texture = createWhiteTexture(device);
    }

    for (const mc::GltfTexture& texture : model.textures) {
        if (texture.image < 0 || texture.image >= static_cast<int>(model.images.size())) {
            m_textures.push_back({});
            continue;
        }
        const mc::GltfImage& image = model.images[static_cast<std::size_t>(texture.image)];
        m_textures.push_back(createTexture(device, image.width, image.height,
                                           std::span<const std::byte>(image.rgba.data(), image.rgba.size())));
    }

    // 从场景根节点往下算世界矩阵，mesh 就挂在节点上；没有场景时退化为
    // 每个带 mesh 的节点用自身的局部矩阵。
    std::vector<NodeWorld> node_worlds;
    if (const mc::GltfScene* scene = model.active_scene()) {
        for (const int root : scene->roots) {
            collectNodes(model, root, glm::mat4(1.0F), node_worlds);
        }
    }
    if (node_worlds.empty()) {
        for (const mc::GltfNode& node : model.nodes) {
            if (node.mesh >= 0) {
                node_worlds.emplace_back(static_cast<int>(&node - model.nodes.data()), node.local);
            }
        }
    }

    // 节点父表与"父先于子"的顺序，动画时按这个顺序合成逐帧世界矩阵。
    m_node_parent.assign(model.nodes.size(), -1);
    for (std::size_t i = 0; i < model.nodes.size(); ++i) {
        for (const int child : model.nodes[i].children) {
            if (child >= 0 && child < static_cast<int>(model.nodes.size())) {
                m_node_parent[static_cast<std::size_t>(child)] = static_cast<int>(i);
            }
        }
    }
    m_node_order.clear();
    m_node_order.reserve(model.nodes.size());
    {
        std::vector<bool> emitted(model.nodes.size(), false);
        bool progress = true;
        while (m_node_order.size() < model.nodes.size() && progress) {
            progress = false;
            for (std::size_t i = 0; i < model.nodes.size(); ++i) {
                if (emitted[i]) {
                    continue;
                }
                const int parent = m_node_parent[i];
                if (parent < 0 || emitted[static_cast<std::size_t>(parent)]) {
                    emitted[i] = true;
                    m_node_order.push_back(static_cast<int>(i));
                    progress = true;
                }
            }
        }
        // 数据里有环（非法）时也把剩余节点排进去，避免越界或丢失。
        for (std::size_t i = 0; i < model.nodes.size(); ++i) {
            if (!emitted[i]) {
                m_node_order.push_back(static_cast<int>(i));
            }
        }
    }
    m_node_worlds.assign(model.nodes.size(), glm::mat4(1.0F));

    std::vector<TerrainVertex> vertices;
    for (const NodeWorld& entry : node_worlds) {
        if (entry.first < 0 || entry.first >= static_cast<int>(model.nodes.size())) {
            continue;
        }
        const mc::GltfNode& node = model.nodes[static_cast<std::size_t>(entry.first)];
        if (node.mesh < 0 || node.mesh >= static_cast<int>(model.meshes.size())) {
            continue;
        }
        const mc::GltfMesh& mesh = model.meshes[static_cast<std::size_t>(node.mesh)];
        for (const mc::GltfPrimitive& primitive : mesh.primitives) {
            vertices.clear();
            vertices.reserve(primitive.positions.size());
            for (std::size_t i = 0; i < primitive.positions.size(); ++i) {
                TerrainVertex vertex;
                vertex.position = primitive.positions[i];
                vertex.normal = i < primitive.normals.size() ? primitive.normals[i] : glm::vec3(0.0F, 1.0F, 0.0F);
                vertex.uv = i < primitive.uvs.size() ? primitive.uvs[i] : glm::vec2(0.0F, 0.0F);
                vertex.layer = 0.0F;
                vertex.ao = 1.0F;
                vertex.light = glm::vec4(1.0F, 0.0F, 0.0F, 0.0F);
                vertices.push_back(vertex);
            }

            PrimitiveGpu gpu;
            gpu.node_world = entry.second;
            gpu.node = entry.first;
            gpu.texture = m_default_texture.handle();
            if (primitive.material >= 0 && primitive.material < static_cast<int>(model.materials.size())) {
                const mc::GltfMaterial& material = model.materials[static_cast<std::size_t>(primitive.material)];
                if (material.base_color_texture >= 0 &&
                    material.base_color_texture < static_cast<int>(m_textures.size()) &&
                    m_textures[static_cast<std::size_t>(material.base_color_texture)].valid()) {
                    gpu.texture = m_textures[static_cast<std::size_t>(material.base_color_texture)].handle();
                }
            }

            if (vertices.empty() || primitive.indices.empty()) {
                continue;
            }

            const auto vertex_bytes = toVertexBytes(std::span<const TerrainVertex>(vertices));
            mc::BufferDesc vertex_desc;
            vertex_desc.size = static_cast<std::uint64_t>(vertex_bytes.size());
            vertex_desc.usage = mc::BufferUsage::Vertex;
            vertex_desc.debug_name = "model-vertices";
            gpu.vertex_buffer = device.createBuffer(vertex_desc);
            if (!gpu.vertex_buffer.valid()) {
                continue;
            }
            device.updateBuffer(gpu.vertex_buffer.handle(), 0, std::span<const std::byte>(vertex_bytes));

            const auto index_bytes = toIndexBytes(std::span<const std::uint32_t>(primitive.indices));
            mc::BufferDesc index_desc;
            index_desc.size = static_cast<std::uint64_t>(index_bytes.size());
            index_desc.usage = mc::BufferUsage::Index;
            index_desc.debug_name = "model-indices";
            gpu.index_buffer = device.createBuffer(index_desc);
            if (!gpu.index_buffer.valid()) {
                gpu.vertex_buffer.reset();
                continue;
            }
            device.updateBuffer(gpu.index_buffer.handle(), 0, std::span<const std::byte>(index_bytes));

            gpu.index_count = static_cast<std::uint32_t>(primitive.indices.size());
            m_primitives.push_back(std::move(gpu));
        }
    }

    m_ready = !m_primitives.empty();
    return m_ready;
}

void ModelRenderer::addInstances(mc::RenderPass& pass,
                                 const glm::mat4& view_projection,
                                 std::span<const glm::mat4> transforms,
                                 glm::vec4 tint) const {
    if (!m_ready || transforms.empty()) {
        return;
    }

    for (const glm::mat4& transform : transforms) {
        for (const PrimitiveGpu& primitive : m_primitives) {
            mc::RenderPacket& packet = pass.append();
            packet.pipeline = m_pipeline.handle();
            packet.vertex_buffer = primitive.vertex_buffer.handle();
            packet.index_buffer = primitive.index_buffer.handle();
            packet.index_count = primitive.index_count;
            packet.first_index = 0;
            packet.base_vertex = 0;
            packet.instance_count = 1;
            packet.first_instance = 0;
            packet.wide_indices = true;
            packet.texture_count = 1;
            packet.textures[0] = primitive.texture;

            PushConstants constants;
            constants.view_projection = view_projection;
            constants.model = transform * primitive.node_world;
            constants.tint = tint;
            static_assert(sizeof(constants) <= sizeof(packet.push_constants));
            std::memcpy(packet.push_constants, &constants, sizeof(constants));
            packet.push_size = static_cast<std::uint32_t>(sizeof(constants));
        }
    }
}

void ModelRenderer::addAnimatedInstances(mc::RenderPass& pass,
                                         const glm::mat4& view_projection,
                                         std::span<const glm::mat4> transforms,
                                         std::span<const glm::mat4> node_locals,
                                         glm::vec4 tint) const {
    if (!m_ready || transforms.empty() || node_locals.size() != m_node_worlds.size()) {
        return;
    }

    for (const int node_index : m_node_order) {
        if (node_index < 0 || node_index >= static_cast<int>(m_node_worlds.size())) {
            continue;
        }
        const auto index = static_cast<std::size_t>(node_index);
        const int parent = m_node_parent[index];
        const glm::mat4 parent_world = parent < 0 ? glm::mat4(1.0F)
                                                  : m_node_worlds[static_cast<std::size_t>(parent)];
        m_node_worlds[index] = parent_world * node_locals[index];
    }

    for (const glm::mat4& transform : transforms) {
        for (const PrimitiveGpu& primitive : m_primitives) {
            const glm::mat4 node_world =
                primitive.node >= 0 && primitive.node < static_cast<int>(m_node_worlds.size())
                    ? m_node_worlds[static_cast<std::size_t>(primitive.node)]
                    : primitive.node_world;
            mc::RenderPacket& packet = pass.append();
            packet.pipeline = m_pipeline.handle();
            packet.vertex_buffer = primitive.vertex_buffer.handle();
            packet.index_buffer = primitive.index_buffer.handle();
            packet.index_count = primitive.index_count;
            packet.first_index = 0;
            packet.base_vertex = 0;
            packet.instance_count = 1;
            packet.first_instance = 0;
            packet.wide_indices = true;
            packet.texture_count = 1;
            packet.textures[0] = primitive.texture;

            PushConstants constants;
            constants.view_projection = view_projection;
            constants.model = transform * node_world;
            constants.tint = tint;
            static_assert(sizeof(constants) <= sizeof(packet.push_constants));
            std::memcpy(packet.push_constants, &constants, sizeof(constants));
            packet.push_size = static_cast<std::uint32_t>(sizeof(constants));
        }
    }
}

void ModelRenderer::shutdown() {
    m_primitives.clear();
    m_textures.clear();
    m_default_texture.reset();
    m_pipeline.reset();
    m_fragment_shader.reset();
    m_vertex_shader.reset();
    m_ready = false;
}

}  // namespace game::world
