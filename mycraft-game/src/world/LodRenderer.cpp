#include "game/world/LodRenderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include <MyCraft/asset.hpp>
#include <MyCraft/core.hpp>

namespace game::world {
namespace {

constexpr int kBuildBudgetPerFrame = 8;   // 每帧最多建几个单元，避免首帧长卡
constexpr std::size_t kCompactionThreshold = 2000;
constexpr int kSkirtDepth = 20;
constexpr int kSkirtFloor = -10;
constexpr std::size_t kInitialVertexBytes = 1U << 20U;  // 1 MiB
constexpr std::size_t kInitialIndexBytes = 1U << 20U;

const mc::Logger log{"lod"};

/** 与地形共用：64 字节 view_projection + 16 字节时间。 */
struct PushConstants {
    glm::mat4 view_projection{};
    glm::vec4 time{0.0F};
};
static_assert(sizeof(PushConstants) == 80, "LOD push constant 与 shader 布局必须一致");

}  // namespace

LodRenderer::~LodRenderer() { shutdown(); }

bool LodRenderer::initialize(mc::IDevice& device, const mc::GameData& data, std::uint32_t seed,
                             mc::TextureHandle atlas) {
    shutdown();
    m_device = &device;
    m_atlas = atlas;
    m_layers = std::make_unique<LayerTable>(data);

    m_generator = std::make_unique<game::server::TerrainGenerator>(seed, data);

    const mc::Backend backend = device.backend();
    m_vertex_shader = mc::loadShader(device, backend, "lod", mc::ShaderStage::Vertex);
    m_fragment_shader = mc::loadShader(device, backend, "lod", mc::ShaderStage::Fragment);
    if (!m_vertex_shader.valid() || !m_fragment_shader.valid()) {
        log.error("LOD 着色器加载失败（shaders/lod.*）");
        return false;
    }

    mc::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_shader = m_vertex_shader.handle();
    pipeline_desc.fragment_shader = m_fragment_shader.handle();
    pipeline_desc.vertex_layout = terrainVertexLayout();
    pipeline_desc.state.depth_stencil.depth_test = true;
    pipeline_desc.state.depth_stencil.depth_write = true;
    pipeline_desc.state.depth_stencil.depth_compare = mc::CompareOp::LessOrEqual;
    // 远景单元是程序化拼的四边形，绕序不统一：不剔除最稳。
    pipeline_desc.state.rasterizer.cull_mode = mc::CullMode::None;
    pipeline_desc.color_format = mc::TextureFormat::RGBA8_UNorm;
    pipeline_desc.depth_format = mc::TextureFormat::D32_SFloat;
    pipeline_desc.push_constant_size = static_cast<std::uint32_t>(sizeof(PushConstants));
    pipeline_desc.debug_name = "lod";

    m_pipeline = device.createPipeline(pipeline_desc);
    if (!m_pipeline.valid()) {
        log.error("LOD 管线创建失败");
        return false;
    }

    m_ready = true;
    return true;
}

void LodRenderer::shutdown() {
    m_vertex_buffer.reset();
    m_index_buffer.reset();
    m_vertex_shader.reset();
    m_fragment_shader.reset();
    m_pipeline.reset();
    m_vertex_capacity_bytes = 0;
    m_index_capacity_bytes = 0;
    m_generator.reset();
    m_layers.reset();
    m_device = nullptr;
    m_ready = false;
    m_has_camera = false;
    m_last_render_distance = -1;
    m_last_lod_distance = -1;
    resetCpuGeometry();
}

void LodRenderer::clear() {
    resetCpuGeometry();
    m_has_camera = false;
    m_last_render_distance = -1;
    m_last_lod_distance = -1;
}

void LodRenderer::resetCpuGeometry() {
    m_vertices.clear();
    m_indices.clear();
    m_units.clear();
    m_unit_lookup.clear();
    m_wanted.clear();
    m_pending.clear();
    m_queue.clear();
    m_uploaded_vertices = 0;
    m_uploaded_indices = 0;
    m_garbage_units = 0;
}

void LodRenderer::update(mc::IDevice& device, const glm::vec3& camera_position, int render_distance,
                         int lod_distance) {
    if (!m_ready) {
        return;
    }
    const int player_chunk_x = lodFloorDiv(static_cast<int>(std::floor(camera_position.x)), 16);
    const int player_chunk_z = lodFloorDiv(static_cast<int>(std::floor(camera_position.z)), 16);

    if (!m_has_camera || player_chunk_x != m_last_player_chunk_x || player_chunk_z != m_last_player_chunk_z ||
        render_distance != m_last_render_distance || lod_distance != m_last_lod_distance) {
        m_has_camera = true;
        m_last_player_chunk_x = player_chunk_x;
        m_last_player_chunk_z = player_chunk_z;
        m_last_render_distance = render_distance;
        m_last_lod_distance = lod_distance;
        refreshWanted(player_chunk_x, player_chunk_z, render_distance, lod_distance);
    }

    buildPending(device);
    uploadGeometry(device);
}

void LodRenderer::refreshWanted(int player_chunk_x, int player_chunk_z, int render_distance, int lod_distance) {
    const std::vector<LodUnitKey> wanted = lodWantedUnits(render_distance, lod_distance, player_chunk_x, player_chunk_z);

    m_wanted.clear();
    m_wanted.reserve(wanted.size());
    m_queue.clear();
    m_pending.clear();

    for (const LodUnitKey& key : wanted) {
        m_wanted.insert(key);
        if (m_unit_lookup.count(key) || m_pending.count(key)) {
            continue;
        }
        const int width = lodUnitChunkWidth(key.level);
        const int center_x = key.unit_x * width + width / 2;
        const int center_z = key.unit_z * width + width / 2;
        const int dx = center_x - player_chunk_x;
        const int dz = center_z - player_chunk_z;
        m_pending.insert(key);
        m_queue.emplace_back(key, dx * dx + dz * dz);
    }

    // 不需要的单元标记失效，避免继续画旧位置的远景。
    for (Unit& unit : m_units) {
        if (!unit.active) {
            continue;
        }
        if (m_wanted.count(unit.key) == 0) {
            unit.active = false;
            m_unit_lookup.erase(unit.key);
            ++m_garbage_units;
        }
    }

    // 垃圾太多时整体重建 CPU 数据，等价于旧实现的 >3000 全量重建。
    if (m_garbage_units > kCompactionThreshold) {
        const std::size_t wanted_count = m_wanted.size();
        m_vertices.clear();
        m_indices.clear();
        m_units.clear();
        m_unit_lookup.clear();
        m_uploaded_vertices = 0;
        m_uploaded_indices = 0;
        m_garbage_units = 0;
        m_queue.clear();
        m_pending.clear();
        m_units.reserve(wanted_count);
        for (const LodUnitKey& key : m_wanted) {
            const int width = lodUnitChunkWidth(key.level);
            const int center_x = key.unit_x * width + width / 2;
            const int center_z = key.unit_z * width + width / 2;
            const int dx = center_x - player_chunk_x;
            const int dz = center_z - player_chunk_z;
            m_pending.insert(key);
            m_queue.emplace_back(key, dx * dx + dz * dz);
        }
    }

    // 由远到近排序，用 pop_back 取最近的，省得 pop_front 搬数组。
    std::sort(m_queue.begin(), m_queue.end(),
              [](const std::pair<LodUnitKey, int>& a, const std::pair<LodUnitKey, int>& b) {
                  return a.second > b.second;
              });
}

void LodRenderer::buildPending(mc::IDevice& device) {
    static_cast<void>(device);
    int built = 0;
    while (!m_queue.empty() && built < kBuildBudgetPerFrame) {
        const LodUnitKey key = m_queue.back().first;
        m_queue.pop_back();
        m_pending.erase(key);
        if (!m_wanted.count(key) || m_unit_lookup.count(key)) {
            continue;
        }

        std::vector<TerrainVertex> vertices;
        std::vector<std::uint32_t> indices;
        glm::vec3 bounds_min{0.0F};
        glm::vec3 bounds_max{0.0F};
        buildUnitGeometry(key, vertices, indices, bounds_min, bounds_max);
        if (vertices.empty() || indices.empty()) {
            continue;
        }

        const auto base_vertex = static_cast<std::uint32_t>(m_vertices.size());
        for (std::uint32_t& index : indices) {
            index += base_vertex;
        }
        Unit unit;
        unit.key = key;
        unit.first_index = static_cast<std::uint32_t>(m_indices.size());
        unit.index_count = static_cast<std::uint32_t>(indices.size());
        unit.bounds_min = bounds_min;
        unit.bounds_max = bounds_max;
        unit.active = true;

        m_vertices.insert(m_vertices.end(), vertices.begin(), vertices.end());
        m_indices.insert(m_indices.end(), indices.begin(), indices.end());
        m_unit_lookup.emplace(key, m_units.size());
        m_units.push_back(unit);
        ++built;
    }
}

void LodRenderer::uploadGeometry(mc::IDevice& device) {
    if (m_vertices.empty() || m_indices.empty()) {
        return;
    }
    const std::size_t vertex_bytes = m_vertices.size() * sizeof(TerrainVertex);
    const std::size_t index_bytes = m_indices.size() * sizeof(std::uint32_t);

    if (!m_vertex_buffer.valid() || m_vertex_capacity_bytes < vertex_bytes) {
        std::size_t capacity = std::max(kInitialVertexBytes, vertex_bytes * 2);
        mc::BufferDesc desc;
        desc.size = capacity;
        desc.usage = mc::BufferUsage::Vertex;
        desc.dynamic = true;
        desc.debug_name = "lod-vbo";
        m_vertex_buffer = device.createBuffer(desc);
        if (!m_vertex_buffer.valid()) {
            log.error("LOD 顶点缓冲创建失败");
            return;
        }
        m_vertex_capacity_bytes = capacity;
        m_uploaded_vertices = 0;
    }
    if (!m_index_buffer.valid() || m_index_capacity_bytes < index_bytes) {
        std::size_t capacity = std::max(kInitialIndexBytes, index_bytes * 2);
        mc::BufferDesc desc;
        desc.size = capacity;
        desc.usage = mc::BufferUsage::Index;
        desc.dynamic = true;
        desc.debug_name = "lod-ibo";
        m_index_buffer = device.createBuffer(desc);
        if (!m_index_buffer.valid()) {
            log.error("LOD 索引缓冲创建失败");
            return;
        }
        m_index_capacity_bytes = capacity;
        m_uploaded_indices = 0;
    }

    if (m_uploaded_vertices < m_vertices.size()) {
        const std::size_t offset = m_uploaded_vertices * sizeof(TerrainVertex);
        const auto* bytes = reinterpret_cast<const std::byte*>(m_vertices.data() + m_uploaded_vertices);
        const std::size_t size = (m_vertices.size() - m_uploaded_vertices) * sizeof(TerrainVertex);
        device.updateBuffer(m_vertex_buffer.handle(), offset, std::span<const std::byte>(bytes, size));
        m_uploaded_vertices = m_vertices.size();
    }
    if (m_uploaded_indices < m_indices.size()) {
        const std::size_t offset = m_uploaded_indices * sizeof(std::uint32_t);
        const auto* bytes = reinterpret_cast<const std::byte*>(m_indices.data() + m_uploaded_indices);
        const std::size_t size = (m_indices.size() - m_uploaded_indices) * sizeof(std::uint32_t);
        device.updateBuffer(m_index_buffer.handle(), offset, std::span<const std::byte>(bytes, size));
        m_uploaded_indices = m_indices.size();
    }
}

void LodRenderer::addPackets(mc::RenderPass& pass, const glm::mat4& view_projection,
                             float animation_time_seconds) const {
    if (!m_ready || !m_vertex_buffer.valid() || !m_index_buffer.valid() || m_units.empty()) {
        return;
    }
    PushConstants push;
    push.view_projection = view_projection;
    push.time = glm::vec4(animation_time_seconds, 0.0F, 0.0F, 0.0F);

    for (const Unit& unit : m_units) {
        if (!unit.active) {
            continue;
        }
        mc::RenderPacket& packet = pass.append();
        packet.pipeline = m_pipeline.handle();
        packet.vertex_buffer = m_vertex_buffer.handle();
        packet.index_buffer = m_index_buffer.handle();
        packet.index_count = unit.index_count;
        packet.first_index = unit.first_index;
        packet.wide_indices = true;
        packet.texture_count = 1;
        packet.textures[0] = m_atlas;
        packet.push_size = static_cast<std::uint32_t>(sizeof(push));
        std::memcpy(packet.push_constants, &push, sizeof(push));
        packet.depth = 1.0e6F;  // 远景整体放最后；透明度排序不用到，留个合理值
        packet.has_bounds = true;
        packet.bounds_min[0] = unit.bounds_min.x;
        packet.bounds_min[1] = unit.bounds_min.y;
        packet.bounds_min[2] = unit.bounds_min.z;
        packet.bounds_max[0] = unit.bounds_max.x;
        packet.bounds_max[1] = unit.bounds_max.y;
        packet.bounds_max[2] = unit.bounds_max.z;
    }
}

void LodRenderer::buildUnitGeometry(const LodUnitKey& key, std::vector<TerrainVertex>& out_vertices,
                                    std::vector<std::uint32_t>& out_indices, glm::vec3& out_min,
                                    glm::vec3& out_max) const {
    out_vertices.clear();
    out_indices.clear();
    if (!m_generator || !m_layers) {
        return;
    }

    constexpr int N = kLodUnitCells;
    constexpr int NP = N + 1;
    const int sample_step = lodSampleStep(key.level);
    const int chunk_width = lodUnitChunkWidth(key.level);
    const int base_block_x = key.unit_x * chunk_width * 16;
    const int base_block_z = key.unit_z * chunk_width * 16;

    std::array<int, static_cast<std::size_t>(NP) * NP> heights{};
    std::array<bool, static_cast<std::size_t>(NP) * NP> water{};

    for (int j = 0; j < NP; ++j) {
        for (int i = 0; i < NP; ++i) {
            const int world_x = base_block_x + i * sample_step;
            const int world_z = base_block_z + j * sample_step;
            // 只看密度树给的地表高度：GetBiome 会再算一遍密度与 256 格扫描，远景里既慢
            // 又不一致——生成器会把高地形也标成 Ocean，按群系上色会在山上刷出悬空水面。
            const int height = m_generator->GetSurfaceY(world_x, world_z);
            const bool is_water = height < kLodSeaLevel;
            heights[j * NP + i] = is_water ? kLodSeaLevel : height;
            water[j * NP + i] = is_water;
        }
    }

    // 水面与否由采样高度决定（见上面的 water[]），不能只看群系：生成器的 Ocean 群系
    // 里也可能有高于海平面的岛礁，按群系上色会把它们画成悬空的蓝色水墙。
    // 距离这么远，群系信息已经不可靠（生成器会把高地形标成 Ocean），按高度分带
    // 更接近旧客户端的远景观感：水面 / 沙滩 / 草地 / 石山 / 雪顶。
    auto tile_for_cell = [&](const int height, const bool is_water_cell) -> const char* {
        if (is_water_cell) {
            return "water_still";
        }
        if (height <= kLodSeaLevel + 2) {
            return "sand";
        }
        if (height > 150) {
            return "snow";
        }
        if (height > 120) {
            return "stone";
        }
        return "grass_block_top";
    };

    auto cell_y = [&](int i, int j) -> float {
        return water[j * NP + i] ? static_cast<float>(kLodSeaLevel) + 0.9F
                                 : static_cast<float>(heights[j * NP + i]) + 1.0F;
    };
    auto cell_tile = [&](int i, int j, bool& is_water) -> int {
        is_water = water[j * NP + i];
        const int layer = m_layers->layer(tile_for_cell(heights[j * NP + i], is_water));
        return layer < 0 ? 0 : layer;
    };


    out_min = glm::vec3(1.0e30F);
    out_max = glm::vec3(-1.0e30F);
    auto push_vertex = [&](const glm::vec3& position, const glm::vec3& normal, const glm::vec2& uv, float ao,
                           float layer) {
        TerrainVertex vertex{};
        vertex.position = position;
        vertex.normal = normal;
        vertex.uv = uv;
        vertex.layer = layer;
        vertex.ao = ao;
        vertex.light = glm::vec4(1.0F, 0.0F, 0.0F, 0.0F);
        out_vertices.push_back(vertex);
        out_min = glm::min(out_min, position);
        out_max = glm::max(out_max, position);
    };

    for (int j = 0; j < N; ++j) {
        for (int i = 0; i < N; ++i) {
            const float y_self = cell_y(i, j);
            bool self_is_water = false;
            const int tile = cell_tile(i, j, self_is_water);
            const float layer = static_cast<float>(tile);

            const float x0 = static_cast<float>(base_block_x + i * sample_step);
            const float x1 = static_cast<float>(base_block_x + (i + 1) * sample_step);
            const float z0 = static_cast<float>(base_block_z + j * sample_step);
            const float z1 = static_cast<float>(base_block_z + (j + 1) * sample_step);

            // 顶面：每格都发（远景不判邻居更高，靠侧裙补下落差）。
            {
                float ao = 1.0F;
                if (j > 0 && heights[(j - 1) * NP + i] > heights[j * NP + i]) {
                    ao -= 0.15F;
                }
                if (j < N - 1 && heights[(j + 1) * NP + i] > heights[j * NP + i]) {
                    ao -= 0.15F;
                }
                if (i > 0 && heights[j * NP + (i - 1)] > heights[j * NP + i]) {
                    ao -= 0.15F;
                }
                if (i < N - 1 && heights[j * NP + (i + 1)] > heights[j * NP + i]) {
                    ao -= 0.15F;
                }
                ao = std::max(ao, 0.6F);

                const auto base = static_cast<std::uint32_t>(out_vertices.size());
                push_vertex({x0, y_self, z0}, {0.0F, 1.0F, 0.0F}, {0.0F, 1.0F}, ao, layer);
                push_vertex({x1, y_self, z0}, {0.0F, 1.0F, 0.0F}, {1.0F, 1.0F}, ao, layer);
                push_vertex({x1, y_self, z1}, {0.0F, 1.0F, 0.0F}, {1.0F, 0.0F}, ao, layer);
                push_vertex({x0, y_self, z1}, {0.0F, 1.0F, 0.0F}, {0.0F, 0.0F}, ao, layer);
                out_indices.push_back(base + 0U);
                out_indices.push_back(base + 3U);
                out_indices.push_back(base + 2U);
                out_indices.push_back(base + 0U);
                out_indices.push_back(base + 2U);
                out_indices.push_back(base + 1U);
            }

            const int neighbor_i[4] = {i + 1, i - 1, i, i};
            const int neighbor_j[4] = {j, j, j + 1, j - 1};
            const glm::vec3 normals[4] = {{1.0F, 0.0F, 0.0F},
                                          {-1.0F, 0.0F, 0.0F},
                                          {0.0F, 0.0F, 1.0F},
                                          {0.0F, 0.0F, -1.0F}};

            for (int face = 0; face < 4; ++face) {
                const int qi = std::clamp(neighbor_i[face], 0, NP - 1);
                const int qj = std::clamp(neighbor_j[face], 0, NP - 1);
                const float y_neighbor = cell_y(qi, qj);
                bool neighbor_is_water = false;
                const int neighbor_tile = cell_tile(qi, qj, neighbor_is_water);
                const bool is_edge = (i == 0 || i == N - 1 || j == 0 || j == N - 1);

                bool need_side = false;
                if (self_is_water) {
                    need_side = (!neighbor_is_water && y_self > y_neighbor + 0.01F);
                } else {
                    need_side = (y_self > y_neighbor + 0.01F) || (self_is_water != neighbor_is_water) || is_edge;
                }
                if (!need_side) {
                    continue;
                }

                float y_bottom = std::min(y_neighbor, y_self) - static_cast<float>(kSkirtDepth);
                y_bottom = std::max(y_bottom, static_cast<float>(kSkirtFloor));
                if (self_is_water && !neighbor_is_water && y_neighbor > static_cast<float>(kLodSeaLevel)) {
                    y_bottom = y_neighbor;
                }
                if (y_bottom > y_self) {
                    y_bottom = y_self - 1.0F;
                }

                const float side_ao = (y_neighbor > y_self) ? 0.5F : 0.8F;
                const float neighbor_layer = static_cast<float>(neighbor_tile);
                const glm::vec3 normal = normals[face];
                glm::vec3 p0{};
                glm::vec3 p1{};
                glm::vec3 p2{};
                glm::vec3 p3{};
                if (face == 0) {
                    p0 = {x1, y_bottom, z0};
                    p1 = {x1, y_self, z0};
                    p2 = {x1, y_self, z1};
                    p3 = {x1, y_bottom, z1};
                } else if (face == 1) {
                    p0 = {x0, y_bottom, z1};
                    p1 = {x0, y_self, z1};
                    p2 = {x0, y_self, z0};
                    p3 = {x0, y_bottom, z0};
                } else if (face == 2) {
                    p0 = {x0, y_bottom, z1};
                    p1 = {x0, y_self, z1};
                    p2 = {x1, y_self, z1};
                    p3 = {x1, y_bottom, z1};
                } else {
                    p0 = {x1, y_bottom, z0};
                    p1 = {x1, y_self, z0};
                    p2 = {x0, y_self, z0};
                    p3 = {x0, y_bottom, z0};
                }

                const auto base = static_cast<std::uint32_t>(out_vertices.size());
                push_vertex(p0, normal, {0.0F, 1.0F}, side_ao, neighbor_layer);
                push_vertex(p1, normal, {0.0F, 0.0F}, side_ao, neighbor_layer);
                push_vertex(p2, normal, {1.0F, 0.0F}, side_ao, neighbor_layer);
                push_vertex(p3, normal, {1.0F, 1.0F}, side_ao, neighbor_layer);
                out_indices.push_back(base + 0U);
                out_indices.push_back(base + 1U);
                out_indices.push_back(base + 2U);
                out_indices.push_back(base + 0U);
                out_indices.push_back(base + 2U);
                out_indices.push_back(base + 3U);
            }
        }
    }
}

}  // namespace game::world
