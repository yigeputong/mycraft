#pragma once

#include <MyCraft/data.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>
#include <cstdint>
#include <glm/glm.hpp>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "game/server/WorldGenerator.h"
#include "game/world/ChunkMesher.h"
#include "game/world/LodMath.h"
#include "game/world/TerrainVertex.h"

namespace mg::world {

/**
 * 远景 LOD 渲染器：把原生视距之外的地形用粗网格补上。
 *
 * 设计照搬旧客户端 `LodManager`（见 game/client/LODManager.cpp 与 LodMath.h），
 * 只有一个刻意的改动：不用后台线程池，改成主线程按帧预算生成。旧实现每线程
 * 一个 TerrainGenerator、结果暂存到队列；新引擎没有线程工具，而 LOD 生成是纯
 * 函数（只依赖种子与 GameData），放主线程按帧摊开既安全又不需要同步。
 *
 * 顶点复用 TerrainVertex + 地形图集，所以片元只是"固定方向光 + 顶点 ao"的
 * 简化版；世界里的方块光不参与远景。
 */
class LodRenderer {
public:
    LodRenderer() = default;
    ~LodRenderer();
    LodRenderer(const LodRenderer&) = delete;
    LodRenderer& operator=(const LodRenderer&) = delete;

    /** 建管线与自有 LayerTable；atlas 由 TerrainView 提供，必须保持有效。 */
    bool initialize(mc::IDevice& device, const mc::GameData& data, std::uint32_t seed, mc::TextureHandle atlas);

    /** 释放 GPU 资源；之后再 initialize 才能用。 */
    void shutdown();

    /**
     * 换世界时调用：丢掉全部单元与 CPU 网格，保留管线/图集。
     *
     * 单元键只由坐标构成，新世界的 H 值完全不同，不能沿用旧缓存。
     */
    void clear();

    /**
     * 每帧调用：按相机位置刷新"需要的单元"，然后按预算生成缺失的单元并上传。
     *
     * \param render_distance 原生区块半径（LOD 从这个半径外一圈开始）。
     * \param lod_distance    LOD 最远区块半径；<=render_distance 时不生成。
     */
    void update(mc::IDevice& device, const glm::vec3& camera_position, int render_distance, int lod_distance);

    /** 把全部单元追加进 pass；包围盒交给场景做视锥剔除。 */
    void addPackets(mc::RenderPass& pass, const glm::mat4& view_projection, const glm::vec3& camera_position,
                    float daylight) const;

    [[nodiscard]] std::size_t unitCount() const { return m_units.size(); }
    [[nodiscard]] std::size_t pendingCount() const { return m_queue.size(); }
    [[nodiscard]] bool ready() const { return m_ready; }

private:
    struct UnitKeyHash {
        std::size_t operator()(const LodUnitKey& key) const noexcept {
            const auto level = static_cast<std::uint64_t>(static_cast<std::uint32_t>(key.level));
            const auto x = static_cast<std::uint64_t>(static_cast<std::uint32_t>(key.unit_x));
            const auto z = static_cast<std::uint64_t>(static_cast<std::uint32_t>(key.unit_z));
            std::uint64_t hash = level * 0x9E3779B97F4A7C15ULL;
            hash ^= x + 0x9E3779B97F4A7C15ULL + (hash << 6U) + (hash >> 2U);
            hash ^= z + 0x9E3779B97F4A7C15ULL + (hash << 6U) + (hash >> 2U);
            return static_cast<std::size_t>(hash);
        }
    };

    struct Unit {
        LodUnitKey key;
        std::uint32_t first_index = 0;
        std::uint32_t index_count = 0;
        glm::vec3 bounds_min{0.0F};
        glm::vec3 bounds_max{0.0F};
        bool active = true;
    };

    /** 供测试与调试：生成一个单元的 CPU 网格（不入队、不动 GPU）。 */
    void buildUnitGeometry(const LodUnitKey& key, std::vector<TerrainVertex>& out_vertices,
                           std::vector<std::uint32_t>& out_indices, glm::vec3& out_min, glm::vec3& out_max) const;

    void refreshWanted(int player_chunk_x, int player_chunk_z, int render_distance, int lod_distance);
    void buildPending(mc::IDevice& device);
    void uploadGeometry(mc::IDevice& device);
    void resetCpuGeometry();

    mc::IDevice* m_device = nullptr;
    std::unique_ptr<mg::server::TerrainGenerator> m_generator;
    std::unique_ptr<LayerTable> m_layers;
    mc::TextureHandle m_atlas{};

    mc::BufferRef m_vertex_buffer;
    mc::BufferRef m_index_buffer;
    mc::ShaderRef m_vertex_shader;
    mc::ShaderRef m_fragment_shader;
    mc::PipelineRef m_pipeline;

    std::size_t m_vertex_capacity_bytes = 0;
    std::size_t m_index_capacity_bytes = 0;
    std::size_t m_uploaded_vertices = 0;
    std::size_t m_uploaded_indices = 0;
    std::size_t m_garbage_units = 0;

    std::vector<TerrainVertex> m_vertices;
    std::vector<std::uint32_t> m_indices;
    std::vector<Unit> m_units;
    std::unordered_map<LodUnitKey, std::size_t, UnitKeyHash> m_unit_lookup;
    std::unordered_set<LodUnitKey, UnitKeyHash> m_wanted;
    std::unordered_set<LodUnitKey, UnitKeyHash> m_pending;
    std::vector<std::pair<LodUnitKey, int>> m_queue;  // (单元, 到相机的区块距离平方)，远→近排序

    int m_last_player_chunk_x = 0;
    int m_last_player_chunk_z = 0;
    int m_last_render_distance = -1;
    int m_last_lod_distance = -1;
    bool m_has_camera = false;
    bool m_ready = false;
};

}  // namespace mg::world
