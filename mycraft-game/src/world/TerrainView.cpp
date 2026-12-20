/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/world/TerrainView.h"

#include <MyCraft/asset.hpp>
#include <MyCraft/core.hpp>
#include <MyCraft/platform.hpp>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "game/world/TerrainWorld.h"

namespace mg::world {

namespace {

constexpr mc::Logger log{"terrain"};

/** 图集的方格边长；与旧 `TILE_SIZE` 一致。 */
constexpr int kTileSize = 16;

/**
 * 三条管线共用的 push constant。
 *
 * 顶点只用 `view_projection`，水面片元用 `time.x` 做波纹。两段着色器共用一个
 * ConstantBuffer，所以 C++ 侧的大小必须与 shader 里的布局一致：64 + 16 = 80。
 * 时间项用 vec4 而不是标量，是为了让 std140（GL UBO）与 std430（VK）下的偏移
 * 都落在同一条规则上，不依赖尾随字段的打包方式。
 */
struct PushConstants {
    glm::mat4 view_projection{};
    glm::vec4 time{0.0F};
    glm::vec4 params{0.0F};  // .x = AO 强度，其余留给后续画质项
    glm::vec4 camera{0.0F};  // .xyz = 相机世界坐标，.w = 日照强度 0..1
};
static_assert(sizeof(PushConstants) == 112, "push constant 必须与着色器中的布局一致");

/** 把 tint 名字折成 RGB 系数；与旧 `TextureArray.cpp` 的常量一致。 */
[[nodiscard]] glm::vec3 tintFactorOf(std::string_view tint) {
    if (tint == "grass") {
        return glm::vec3(130.0F, 194.0F, 69.0F);
    }
    if (tint == "foliage") {
        return glm::vec3(100.0F, 178.0F, 22.0F);
    }
    if (tint == "water") {
        return glm::vec3(36.0F, 142.0F, 156.0F);
    }
    return glm::vec3(255.0F, 255.0F, 255.0F);
}

/**
 * 按 tint 乘一遍颜色。
 *
 * 旧实现是"读像素 → 逐点乘"，这里在 `mc::Image` 上做同一件事，省掉一次
 * 手动解码。乘的是 0~255 的系数比，所以除 255。
 */
void applyTint(mc::Image& image, const std::string& tint) {
    const glm::vec3 factor = tintFactorOf(tint) / 255.0F;
    if (factor == glm::vec3(1.0F)) {
        return;
    }
    for (std::size_t index = 0; (index + 3U) < image.rgba.size(); index += 4U) {
        image.rgba[index + 0U] = static_cast<std::byte>(static_cast<float>(image.rgba[index + 0U]) * factor.r);
        image.rgba[index + 1U] = static_cast<std::byte>(static_cast<float>(image.rgba[index + 1U]) * factor.g);
        image.rgba[index + 2U] = static_cast<std::byte>(static_cast<float>(image.rgba[index + 2U]) * factor.b);
    }
}

/**
 * 把一张贴图裁成左上角那一格。
 *
 * 图集要求所有层同尺寸，而资产里有 `water_still.png` 这种 16x512 的动画竖条
 * （32 帧首尾相接）。旧实现直接按 16 字节一行拷前 16 行，等价于"取第一帧"，
 * 这里做同一件事。
 */
[[nodiscard]] mc::Image cropToTile(const mc::Image& source, int size) {
    const auto side = static_cast<std::uint32_t>(size);
    if (source.width == side && source.height == side) {
        return source;
    }

    mc::Image tile;
    tile.width = side;
    tile.height = side;
    tile.rgba.assign(static_cast<std::size_t>(side) * side * 4U, std::byte{0});

    const std::uint32_t copy_width = std::min(source.width, side);
    const std::uint32_t copy_height = std::min(source.height, side);
    for (std::uint32_t row = 0; row < copy_height; ++row) {
        const std::size_t source_offset = (static_cast<std::size_t>(row) * source.width) * 4U;
        const std::size_t target_offset = (static_cast<std::size_t>(row) * side) * 4U;
        std::memcpy(tile.rgba.data() + target_offset, source.rgba.data() + source_offset,
                    static_cast<std::size_t>(copy_width) * 4U);
    }
    return tile;
}

/** 这个区块键在不在 `cull` 的方形范围内；负半径表示不裁剪。 */
[[nodiscard]] bool insideCull(const ViewCull& cull, std::uint64_t key) noexcept {
    if (cull.radius_chunks < 0) {
        return true;
    }
    const int dx = chunkKeyX(key) - cull.center_chunk_x;
    const int dz = chunkKeyZ(key) - cull.center_chunk_z;
    return dx >= -cull.radius_chunks && dx <= cull.radius_chunks && dz >= -cull.radius_chunks &&
           dz <= cull.radius_chunks;
}

}  // namespace

TerrainView::~TerrainView() {
    shutdown();
}

glm::vec3 TerrainView::tintFactor(std::string_view tint) {
    return tintFactorOf(tint);
}

bool TerrainView::rebuildAtlas(mc::IDevice& device, std::uint32_t mipmap_levels, float anisotropy) {
    if (m_atlas_images.empty()) {
        return false;
    }

    // 16×16 的方块图集最多 5 级 mip（16→1）。UI 里 0..4 表示“额外降采样几次”，
    // 到这边换算成级数后再按纹理尺寸夹一次，避免向设备申请不存在的级数。
    std::uint32_t max_levels = 1;
    for (std::uint32_t size = std::max(m_atlas_images.front().width, m_atlas_images.front().height); size > 1;
         size >>= 1U) {
        ++max_levels;
    }
    mipmap_levels = std::clamp(mipmap_levels, 1U, max_levels);
    anisotropy = std::clamp(anisotropy, 1.0F, 16.0F);

    mc::SamplerDesc sampler;
    // 放大永远是硬边（像素风）。缩小在没有 mip、没有各向异性时也用最近邻，
    // 否则远处贴图会闪；开了任意一项就必须线性缩小——GL 的各向异性只作用于
    // 线性过滤，配 Nearest 等于没开。
    sampler.mag_filter = mc::Filter::Nearest;
    sampler.min_filter = (mipmap_levels > 1 || anisotropy > 1.0F) ? mc::Filter::Linear : mc::Filter::Nearest;
    sampler.mipmap_filter = mipmap_levels > 1 ? mc::Filter::Linear : mc::Filter::Nearest;
    sampler.wrap_u = mc::WrapMode::Repeat;
    sampler.wrap_v = mc::WrapMode::Repeat;
    sampler.anisotropy = anisotropy;

    auto atlas = mc::createTextureArray(device, m_atlas_images, mipmap_levels, sampler);
    if (!atlas.has_value()) {
        log.error("图集创建失败：{}", atlas.error().message);
        return false;
    }
    m_atlas = std::move(*atlas);
    m_atlas_mip_levels = mipmap_levels;
    m_atlas_anisotropy = anisotropy;
    return true;
}

bool TerrainView::setAtlasSampling(mc::IDevice& device, std::uint32_t mipmap_levels, float anisotropy) {
    if (!m_atlas.valid() || m_atlas_images.empty()) {
        return false;
    }
    if (mipmap_levels == m_atlas_mip_levels && anisotropy == m_atlas_anisotropy) {
        return true;
    }
    return rebuildAtlas(device, mipmap_levels, anisotropy);
}

void TerrainView::setAoStrength(float strength) noexcept {
    m_ao_strength = std::clamp(strength, 0.0F, 1.0F);
}

bool TerrainView::initialize(mc::IDevice& device, const mc::GameData& data, const TerrainViewSettings& settings) {
    m_device = &device;
    m_layers = std::make_unique<LayerTable>(data);

    // ---- 1. 图集：层号顺序与 LayerTable 一致（都按名字排序） ----
    std::vector<mc::Image> images;
    images.reserve(m_layers->names().size());

    const std::unordered_map<std::string, std::string> tints = data.CollectTileTints();
    for (const std::string& name : m_layers->names()) {
        const std::string path = mc::assetPath("textures/block/" + name + ".png");
        auto loaded = mc::loadImage(path);
        if (!loaded.has_value()) {
            log.error("图集缺少贴图 {}：{}", name, loaded.error().message);
            // 占位，保持层号对齐：一块洋红比"整体错位"好排查。
            mc::Image placeholder;
            placeholder.width = static_cast<std::uint32_t>(kTileSize);
            placeholder.height = static_cast<std::uint32_t>(kTileSize);
            placeholder.rgba.assign(static_cast<std::size_t>(kTileSize) * kTileSize * 4U, std::byte{0xFF});
            images.push_back(std::move(placeholder));
            continue;
        }
        mc::Image image = cropToTile(*loaded, kTileSize);
        const auto tint_it = tints.find(name);
        if (tint_it != tints.end()) {
            applyTint(image, tint_it->second);
        } else if (name == "grass_block_side_overlay") {
            // 灰阶 + alpha 的草沿由材质着色，不在资产里烘死颜色。
            applyTint(image, "grass");
        }
        images.push_back(std::move(image));
    }

    m_atlas_images = std::move(images);
    m_ao_strength = std::clamp(settings.ao_strength, 0.0F, 1.0F);
    if (!rebuildAtlas(device, settings.mipmap_levels, settings.anisotropy)) {
        return false;
    }
    log.info("画质：AO {:.2f}，mip {} 级，各向异性 {:.0f}×", m_ao_strength, m_atlas_mip_levels, m_atlas_anisotropy);

    // ---- 2. 着色器与管线 ----
    const mc::Backend backend = device.backend();
    m_vertex_shader = mc::loadShader(device, backend, "terrain", mc::ShaderStage::Vertex);
    m_fragment_shader = mc::loadShader(device, backend, "terrain", mc::ShaderStage::Fragment);
    if (!m_vertex_shader.valid() || !m_fragment_shader.valid()) {
        log.error("地形着色器加载失败（shaders/terrain.*）");
        return false;
    }

    mc::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_shader = m_vertex_shader.handle();
    pipeline_desc.fragment_shader = m_fragment_shader.handle();
    pipeline_desc.vertex_layout = terrainVertexLayout();
    pipeline_desc.state.depth_stencil.depth_test = true;
    pipeline_desc.state.depth_stencil.depth_write = true;
    pipeline_desc.state.depth_stencil.depth_compare = mc::CompareOp::LessOrEqual;
    pipeline_desc.state.rasterizer.cull_mode = mc::CullMode::Back;
    // 顶点顺序沿用旧实现（按 GL 的 Y 向上、逆时针为正面写的）。引擎现在用
    // Vulkan/D3D 的裁剪空间（Y 向下），同一个三角形在 NDC 里绕序反转，所以
    // 这里仍然声明逆时针为正面——两者相抵，外表面才会被留下。
    // 顶点顺序是"右手系、Y 向上、从外侧看逆时针"写的；引擎的裁剪空间是 Y 向下
    // （Vulkan/D3D 约定），同一个三角形在 NDC 里绕序反转，所以这里按顺时针声明正面。
    pipeline_desc.state.rasterizer.front_face = mc::FrontFace::Clockwise;
    pipeline_desc.color_format = mc::TextureFormat::RGBA8_UNorm;
    pipeline_desc.depth_format = mc::TextureFormat::D32_SFloat;
    pipeline_desc.push_constant_size = static_cast<std::uint32_t>(sizeof(PushConstants));
    pipeline_desc.debug_name = "terrain";

    m_pipeline = device.createPipeline(pipeline_desc);
    if (!m_pipeline.valid()) {
        log.error("地形管线创建失败");
        return false;
    }

    // 十字精灵：同样深度的管线，但两面都要看得见，所以不剔除。
    pipeline_desc.state.rasterizer.cull_mode = mc::CullMode::None;
    pipeline_desc.debug_name = "terrain-sprite";
    m_sprite_pipeline = device.createPipeline(pipeline_desc);
    if (!m_sprite_pipeline.valid()) {
        log.error("地形精灵管线创建失败");
        return false;
    }

    // 水面：不剔除（从水下往上看也要有），开混合，深度照写（水面之间互相遮挡）。
    mc::ShaderRef water_fragment = mc::loadShader(device, backend, "water", mc::ShaderStage::Fragment);
    if (!water_fragment.valid()) {
        log.error("水面片元着色器加载失败");
        return false;
    }
    mc::GraphicsPipelineState water_state = pipeline_desc.state;
    water_state.blend.enabled = true;
    water_state.blend.src_color = mc::BlendFactor::SrcAlpha;
    water_state.blend.dst_color = mc::BlendFactor::OneMinusSrcAlpha;
    mc::PipelineDesc water_desc = pipeline_desc;
    water_desc.fragment_shader = water_fragment.handle();
    water_desc.state = water_state;
    water_desc.debug_name = "terrain-water";
    m_water_pipeline = device.createPipeline(water_desc);
    if (!m_water_pipeline.valid()) {
        log.error("水面管线创建失败");
        return false;
    }

    m_ready = true;
    log.info("地形渲染就绪：图集 {} 层", m_layers->names().size());
    return true;
}

void TerrainView::sync(mc::IDevice& device, const TerrainWorld& world) {
    if (!m_ready || m_layers == nullptr) {
        return;
    }
    const auto& chunks = world.chunks();

    // ---- 1. 丢掉世界里已经没了的区块 ----
    // 被改动过的区块先一并丢掉（下面的第 3 步会把它们重新网格化）：改方块之后
    // 旧网格里的面剔除结果已经不对了，留着只会看到"墙里有个洞但还画着墙"。
    for (const std::uint64_t key : world.dirtyChunks()) {
        if (const auto it = m_chunks.find(key); it != m_chunks.end()) {
            m_vertex_total -= it->second.vertex_count;
            m_chunks.erase(it);
        }
    }
    for (auto it = m_chunks.begin(); it != m_chunks.end();) {
        if (!chunks.contains(it->first)) {
            m_vertex_total -= it->second.vertex_count;
            it = m_chunks.erase(it);
        } else {
            ++it;
        }
    }

    // ---- 2. 新出现的区块：网格化并上传 ----
    const BlockAt at = [&world](int wx, int wy, int wz) -> mc::BlockId { return world.blockAt(wx, wy, wz); };
    for (const auto& [key, chunk] : chunks) {
        if (m_chunks.contains(key)) {
            continue;
        }
        const auto sky = [&world](int wx, int wy, int wz) { return world.skyAt(wx, wy, wz); };
        const auto block_light = [&world](int wx, int wy, int wz) { return world.blockLightAt(wx, wy, wz); };
        ChunkMesh mesh = buildChunkMesh(chunk, world.data(), *m_layers, sky, block_light, at);
        if (mesh.vertices.empty() && mesh.sprite_vertices.empty()) {
            // 空区块（整块空气）也要记一笔，否则每帧都会重新网格化它。
            m_chunks.emplace(key, ChunkGpu{});
            continue;
        }

        ChunkGpu gpu;
        const std::vector<std::byte> vertex_bytes = toVertexBytes(mesh.vertices);
        gpu.vertex_buffer = device.createBuffer(mc::BufferDesc{
            .size = static_cast<std::uint64_t>(vertex_bytes.size()),
            .usage = mc::BufferUsage::Vertex,
            .debug_name = "terrain-vertices",
        });
        const std::vector<std::byte> index_bytes = toIndexBytes(mesh.indices);
        gpu.index_buffer = device.createBuffer(mc::BufferDesc{
            .size = static_cast<std::uint64_t>(index_bytes.size()),
            .usage = mc::BufferUsage::Index,
            .debug_name = "terrain-indices",
        });
        if (!gpu.vertex_buffer.valid() || !gpu.index_buffer.valid()) {
            log.error("区块缓冲创建失败");
            return;
        }
        device.updateBuffer(gpu.vertex_buffer.handle(), 0, vertex_bytes);
        device.updateBuffer(gpu.index_buffer.handle(), 0, index_bytes);

        gpu.index_count = static_cast<std::uint32_t>(mesh.indices.size());
        gpu.vertex_count = static_cast<std::uint32_t>(mesh.vertices.size());
        gpu.bounds_min = mesh.bounds_min;
        gpu.bounds_max = mesh.bounds_max;
        m_vertex_total += mesh.vertices.size();

        // 十字精灵是可选的一套：只有块里长着草/花/火把时才建。
        if (!mesh.sprite_vertices.empty() && !mesh.sprite_indices.empty()) {
            const std::vector<std::byte> sprite_vertex_bytes = toVertexBytes(mesh.sprite_vertices);
            gpu.sprite_vertex_buffer = device.createBuffer(mc::BufferDesc{
                .size = static_cast<std::uint64_t>(sprite_vertex_bytes.size()),
                .usage = mc::BufferUsage::Vertex,
                .debug_name = "terrain-sprite-vertices",
            });
            const std::vector<std::byte> sprite_index_bytes = toIndexBytes(mesh.sprite_indices);
            gpu.sprite_index_buffer = device.createBuffer(mc::BufferDesc{
                .size = static_cast<std::uint64_t>(sprite_index_bytes.size()),
                .usage = mc::BufferUsage::Index,
                .debug_name = "terrain-sprite-indices",
            });
            if (!gpu.sprite_vertex_buffer.valid() || !gpu.sprite_index_buffer.valid()) {
                log.error("区块精灵缓冲创建失败");
                return;
            }
            device.updateBuffer(gpu.sprite_vertex_buffer.handle(), 0, sprite_vertex_bytes);
            device.updateBuffer(gpu.sprite_index_buffer.handle(), 0, sprite_index_bytes);
            gpu.sprite_index_count = static_cast<std::uint32_t>(mesh.sprite_indices.size());
            gpu.sprite_vertex_count = static_cast<std::uint32_t>(mesh.sprite_vertices.size());
            m_vertex_total += mesh.sprite_vertices.size();
        }

        // 水面同理：只有块里有液体才建。
        if (!mesh.water_vertices.empty() && !mesh.water_indices.empty()) {
            const std::vector<std::byte> water_vertex_bytes = toVertexBytes(mesh.water_vertices);
            gpu.water_vertex_buffer = device.createBuffer(mc::BufferDesc{
                .size = static_cast<std::uint64_t>(water_vertex_bytes.size()),
                .usage = mc::BufferUsage::Vertex,
                .debug_name = "terrain-water-vertices",
            });
            const std::vector<std::byte> water_index_bytes = toIndexBytes(mesh.water_indices);
            gpu.water_index_buffer = device.createBuffer(mc::BufferDesc{
                .size = static_cast<std::uint64_t>(water_index_bytes.size()),
                .usage = mc::BufferUsage::Index,
                .debug_name = "terrain-water-indices",
            });
            if (!gpu.water_vertex_buffer.valid() || !gpu.water_index_buffer.valid()) {
                log.error("区块水面缓冲创建失败");
                return;
            }
            device.updateBuffer(gpu.water_vertex_buffer.handle(), 0, water_vertex_bytes);
            device.updateBuffer(gpu.water_index_buffer.handle(), 0, water_index_bytes);
            gpu.water_index_count = static_cast<std::uint32_t>(mesh.water_indices.size());
            gpu.water_vertex_count = static_cast<std::uint32_t>(mesh.water_vertices.size());
            m_vertex_total += mesh.water_vertices.size();
        }

        m_chunks.emplace(key, std::move(gpu));
    }
}

mc::TextureHandle TerrainView::depthTarget(mc::IDevice& device, std::uint32_t width, std::uint32_t height) {
    if (width == 0 || height == 0) {
        return {};
    }
    if (m_depth.valid() && m_depth_width == width && m_depth_height == height) {
        return m_depth.handle();
    }

    m_depth.reset();
    mc::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.array_layers = 1;
    desc.mip_levels = 1;
    desc.format = mc::TextureFormat::D32_SFloat;
    desc.usage = mc::TextureUsage::DepthTarget;
    desc.debug_name = "terrain-depth";
    m_depth = device.createTexture(desc);
    if (!m_depth.valid()) {
        log.error("深度目标创建失败：{}x{}", width, height);
        m_depth_width = 0;
        m_depth_height = 0;
        return {};
    }
    m_depth_width = width;
    m_depth_height = height;
    return m_depth.handle();
}

void TerrainView::addPackets(mc::RenderPass& pass, const glm::mat4& view_projection, float animation_time_seconds,
                             const ViewCull& cull, const glm::vec3& camera_position, float daylight) const {
    if (!m_ready || !m_atlas.valid() || !m_pipeline.valid()) {
        return;
    }

    // 三条管线共用同一份 push constant：矩阵给顶点，时间给水面片元。
    PushConstants push;
    push.view_projection = view_projection;
    push.time.x = animation_time_seconds;
    push.params.x = m_ao_strength;
    push.params.y = 1.0F;  // 世界表面参与距离雾；物品小方块的默认 0 不参与。
    push.camera = glm::vec4(camera_position, daylight);

    // 网格是全量缓存的（数据层备得比看得远），这里只数一下真正要提交的。
    m_visible_chunks = 0;
    for (const auto& [key, chunk] : m_chunks) {
        if (!insideCull(cull, key)) {
            continue;
        }
        if (chunk.index_count != 0 || chunk.sprite_index_count != 0 || chunk.water_index_count != 0) {
            ++m_visible_chunks;
        }
    }

    // 两遍：先所有立方体、再所有精灵。分开是为了让同管线的东西挨在一起——
    // 场景层只会合并相邻且连续的 packet，交错着提交就一次都合并不成。
    for (const auto& [key, chunk] : m_chunks) {
        if (!insideCull(cull, key)) {
            continue;
        }
        if (chunk.index_count != 0) {
            mc::RenderPacket& packet = pass.append();
            packet.pipeline = m_pipeline.handle();
            packet.vertex_buffer = chunk.vertex_buffer.handle();
            packet.index_buffer = chunk.index_buffer.handle();
            packet.index_count = chunk.index_count;
            packet.wide_indices = true;
            packet.texture_count = 1;
            packet.textures[0] = m_atlas.handle();
            packet.push_size = static_cast<std::uint32_t>(sizeof(PushConstants));
            std::memcpy(packet.push_constants, &push, sizeof(PushConstants));
            packet.has_bounds = true;
            packet.bounds_min[0] = chunk.bounds_min.x;
            packet.bounds_min[1] = chunk.bounds_min.y;
            packet.bounds_min[2] = chunk.bounds_min.z;
            packet.bounds_max[0] = chunk.bounds_max.x;
            packet.bounds_max[1] = chunk.bounds_max.y;
            packet.bounds_max[2] = chunk.bounds_max.z;
        }
    }

    for (const auto& [key, chunk] : m_chunks) {
        if (!insideCull(cull, key)) {
            continue;
        }
        if (chunk.sprite_index_count != 0 && m_sprite_pipeline.valid()) {
            mc::RenderPacket& sprite = pass.append();
            sprite.pipeline = m_sprite_pipeline.handle();
            sprite.vertex_buffer = chunk.sprite_vertex_buffer.handle();
            sprite.index_buffer = chunk.sprite_index_buffer.handle();
            sprite.index_count = chunk.sprite_index_count;
            sprite.wide_indices = true;
            sprite.texture_count = 1;
            sprite.textures[0] = m_atlas.handle();
            sprite.push_size = static_cast<std::uint32_t>(sizeof(PushConstants));
            std::memcpy(sprite.push_constants, &push, sizeof(PushConstants));
            sprite.has_bounds = true;
            sprite.bounds_min[0] = chunk.bounds_min.x;
            sprite.bounds_min[1] = chunk.bounds_min.y;
            sprite.bounds_min[2] = chunk.bounds_min.z;
            sprite.bounds_max[0] = chunk.bounds_max.x;
            sprite.bounds_max[1] = chunk.bounds_max.y;
            sprite.bounds_max[2] = chunk.bounds_max.z;
        }
    }

    for (const auto& [key, chunk] : m_chunks) {
        if (!insideCull(cull, key)) {
            continue;
        }
        if (chunk.water_index_count != 0 && m_water_pipeline.valid()) {
            mc::RenderPacket& water = pass.append();
            water.pipeline = m_water_pipeline.handle();
            water.vertex_buffer = chunk.water_vertex_buffer.handle();
            water.index_buffer = chunk.water_index_buffer.handle();
            water.index_count = chunk.water_index_count;
            water.wide_indices = true;
            water.texture_count = 1;
            water.textures[0] = m_atlas.handle();
            water.push_size = static_cast<std::uint32_t>(sizeof(PushConstants));
            std::memcpy(water.push_constants, &push, sizeof(PushConstants));
            water.has_bounds = true;
            water.bounds_min[0] = chunk.bounds_min.x;
            water.bounds_min[1] = chunk.bounds_min.y;
            water.bounds_min[2] = chunk.bounds_min.z;
            water.bounds_max[0] = chunk.bounds_max.x;
            water.bounds_max[1] = chunk.bounds_max.y;
            water.bounds_max[2] = chunk.bounds_max.z;
        }
    }
}

void TerrainView::addItemBoxes(mc::RenderPass& pass, const glm::mat4& view_projection, float animation_time_seconds,
                               std::span<const ItemBox> boxes) {
    if (!m_ready || m_device == nullptr || !m_pipeline.valid() || !m_atlas.valid() || boxes.empty()) {
        return;
    }

    constexpr std::uint32_t kVerticesPerBox = 24;
    constexpr std::uint32_t kIndicesPerBox = 36;
    const std::uint32_t vertex_count = static_cast<std::uint32_t>(boxes.size()) * kVerticesPerBox;
    const std::uint32_t index_count = static_cast<std::uint32_t>(boxes.size()) * kIndicesPerBox;

    // 容量不够就按 2 的幂重建。掉落物通常只有个位数，这个分支很少走到。
    if (vertex_count > m_item_capacity_vertices || index_count > m_item_capacity_indices) {
        std::uint32_t new_vertices = 1024;
        while (new_vertices < vertex_count) {
            new_vertices *= 2;
        }
        std::uint32_t new_indices = 1536;
        while (new_indices < index_count) {
            new_indices *= 2;
        }
        m_item_vertex_buffer.reset();
        m_item_index_buffer.reset();
        m_item_vertex_buffer = m_device->createBuffer(mc::BufferDesc{
            .size = static_cast<std::uint64_t>(new_vertices) * sizeof(TerrainVertex),
            .usage = mc::BufferUsage::Vertex,
            .dynamic = true,
            .debug_name = "dropped-item-vertices",
        });
        m_item_index_buffer = m_device->createBuffer(mc::BufferDesc{
            .size = static_cast<std::uint64_t>(new_indices) * sizeof(std::uint32_t),
            .usage = mc::BufferUsage::Index,
            .dynamic = true,
            .debug_name = "dropped-item-indices",
        });
        if (!m_item_vertex_buffer.valid() || !m_item_index_buffer.valid()) {
            log.error("掉落物缓冲创建失败");
            m_item_capacity_vertices = 0;
            m_item_capacity_indices = 0;
            return;
        }
        m_item_capacity_vertices = new_vertices;
        m_item_capacity_indices = new_indices;
    }

    std::vector<TerrainVertex> vertices;
    std::vector<std::uint32_t> indices;
    vertices.reserve(vertex_count);
    indices.reserve(index_count);

    // 单位立方体（边 1、中心原点）由调用方的模型矩阵摆进世界：掉落物是
    // translate*scale(0.25)，手持方块是相机相对变换（可旋转）。
    constexpr float kHalf = 0.5F;
    // 六个面：法线 + 两个切向。切向决定 uv 的朝向；这里不追求方块纹理完全
    // 对齐——小方块能看出颜色与明暗就够了。
    struct Face {
        glm::vec3 normal;
        glm::vec3 u;
        glm::vec3 v;
    };
    constexpr Face faces[6] = {
        {glm::vec3(0.0F, 1.0F, 0.0F), glm::vec3(1.0F, 0.0F, 0.0F), glm::vec3(0.0F, 0.0F, 1.0F)},
        {glm::vec3(0.0F, -1.0F, 0.0F), glm::vec3(1.0F, 0.0F, 0.0F), glm::vec3(0.0F, 0.0F, 1.0F)},
        {glm::vec3(1.0F, 0.0F, 0.0F), glm::vec3(0.0F, 0.0F, 1.0F), glm::vec3(0.0F, 1.0F, 0.0F)},
        {glm::vec3(-1.0F, 0.0F, 0.0F), glm::vec3(0.0F, 0.0F, 1.0F), glm::vec3(0.0F, 1.0F, 0.0F)},
        {glm::vec3(0.0F, 0.0F, 1.0F), glm::vec3(1.0F, 0.0F, 0.0F), glm::vec3(0.0F, 1.0F, 0.0F)},
        {glm::vec3(0.0F, 0.0F, -1.0F), glm::vec3(1.0F, 0.0F, 0.0F), glm::vec3(0.0F, 1.0F, 0.0F)},
    };

    for (const ItemBox& box : boxes) {
        const glm::mat3 linear(box.transform);
        const auto base = static_cast<std::uint32_t>(vertices.size());
        for (const Face& face : faces) {
            const glm::vec3 offset = face.normal * kHalf;
            const glm::vec3 u = face.u * kHalf;
            const glm::vec3 v = face.v * kHalf;
            const glm::vec3 normal = glm::normalize(linear * face.normal);
            TerrainVertex v0{};
            v0.position = glm::vec3(box.transform * glm::vec4(offset - u - v, 1.0F));
            v0.normal = normal;
            v0.uv = {0.0F, 1.0F};
            TerrainVertex v1{};
            v1.position = glm::vec3(box.transform * glm::vec4(offset + u - v, 1.0F));
            v1.normal = normal;
            v1.uv = {1.0F, 1.0F};
            TerrainVertex v2{};
            v2.position = glm::vec3(box.transform * glm::vec4(offset + u + v, 1.0F));
            v2.normal = normal;
            v2.uv = {1.0F, 0.0F};
            TerrainVertex v3{};
            v3.position = glm::vec3(box.transform * glm::vec4(offset - u + v, 1.0F));
            v3.normal = normal;
            v3.uv = {0.0F, 0.0F};
            for (TerrainVertex* vertex : {&v0, &v1, &v2, &v3}) {
                vertex->layer = static_cast<float>(box.layer);
                vertex->ao = 1.0F;
                vertex->light = box.light;
            }
            vertices.push_back(v0);
            vertices.push_back(v1);
            vertices.push_back(v2);
            vertices.push_back(v3);
        }
        // 每面 (0,1,2)(0,2,3)。精灵管线不剔除，绕序无所谓；仍按逆时针给，
        // 将来若改回不透明管线也不会整块消失。
        for (std::uint32_t face = 0; face < 6; ++face) {
            const std::uint32_t first = base + (face * 4);
            indices.push_back(first + 0);
            indices.push_back(first + 1);
            indices.push_back(first + 2);
            indices.push_back(first + 0);
            indices.push_back(first + 2);
            indices.push_back(first + 3);
        }
    }
    const std::span<const std::byte> vertex_bytes{reinterpret_cast<const std::byte*>(vertices.data()),
                                                  vertices.size() * sizeof(TerrainVertex)};
    const std::span<const std::byte> index_bytes{reinterpret_cast<const std::byte*>(indices.data()),
                                                 indices.size() * sizeof(std::uint32_t)};
    m_device->updateBuffer(m_item_vertex_buffer.handle(), 0, vertex_bytes);
    m_device->updateBuffer(m_item_index_buffer.handle(), 0, index_bytes);

    PushConstants push;
    push.view_projection = view_projection;
    push.time.x = animation_time_seconds;
    push.params.x = m_ao_strength;
    push.camera = glm::vec4(0.0F, 0.0F, 0.0F, 1.0F);  // 物品在模型/相机空间，不套世界距离雾。

    // 用精灵管线（不剔除）：掉落物是自由摆放的小方块，复用不透明管线时
    // 任何一处绕序反了都会让某个面整块消失，不值得为这点性能冒险。
    mc::RenderPacket& packet = pass.append();
    packet.pipeline = m_sprite_pipeline.valid() ? m_sprite_pipeline.handle() : m_pipeline.handle();
    packet.vertex_buffer = m_item_vertex_buffer.handle();
    packet.index_buffer = m_item_index_buffer.handle();
    packet.index_count = index_count;
    packet.wide_indices = true;
    packet.texture_count = 1;
    packet.textures[0] = m_atlas.handle();
    packet.push_size = static_cast<std::uint32_t>(sizeof(PushConstants));
    std::memcpy(packet.push_constants, &push, sizeof(PushConstants));
    packet.has_bounds = false;
}

int TerrainView::tileLayer(const std::string& tile) const {
    return m_layers != nullptr ? m_layers->layer(tile) : -1;
}

void TerrainView::clearChunks() {
    m_chunks.clear();
    m_vertex_total = 0;
    m_visible_chunks = 0;
}

void TerrainView::shutdown() {
    m_chunks.clear();
    m_item_vertex_buffer.reset();
    m_item_index_buffer.reset();
    m_item_capacity_vertices = 0;
    m_item_capacity_indices = 0;
    m_pipeline.reset();
    m_sprite_pipeline.reset();
    m_water_pipeline.reset();
    m_vertex_shader.reset();
    m_fragment_shader.reset();
    m_depth.reset();
    m_atlas.reset();
    m_layers.reset();
    m_depth_width = 0;
    m_depth_height = 0;
    m_vertex_total = 0;
    m_visible_chunks = 0;
    m_device = nullptr;
    m_ready = false;
}

}  // namespace mg::world
