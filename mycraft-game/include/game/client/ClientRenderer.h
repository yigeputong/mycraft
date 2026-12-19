// 客户端渲染器：独占全部 GPU 渲染资源与每帧 3D 场景组装；不接触 UI、网络、存档与游戏规则。
#pragma once

#include <MyCraft/data.hpp>
#include <MyCraft/gltf.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>
#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include "game/world/ItemDropRenderer.h"
#include "game/world/LodRenderer.h"
#include "game/world/ModelRenderer.h"
#include "game/world/PlayerRenderer.h"
#include "game/world/SkyRenderer.h"
#include "game/world/TerrainView.h"

namespace mg::player {
struct State;
}  // namespace mg::player

namespace mg::world {
class TerrainWorld;
}  // namespace mg::world

namespace mg::entity {
class EntityWorld;
class PigWorld;
}  // namespace mg::entity

namespace mg::client {

// 远端玩家插值：网络 20Hz，直接画会抖。每次收到新状态把 from 推到"此刻正在
// 显示的点"，再用 0.1 秒线性追 target。
struct RemotePlayerView {
    bool has_position = false;
    glm::vec3 from{0.0F};
    glm::vec3 to{0.0F};
    float from_yaw = 0.0F;
    float to_yaw = 0.0F;
    float t = 1.0F;
};

// 联机猪：host 分配 net_id 并广播，客户端只镜像位置/朝向；AI 只在 host 上跑。
struct RemotePigView {
    glm::vec3 position{0.0F};
    float yaw_degrees = 0.0F;
    float animation_seconds = 0.0F;
};

// 一帧只读渲染输入。只借用本帧仍然有效的状态；ClientRenderer 不缓存任何引用。
struct WorldRenderView {
    const mc::GameData& data;
    const mg::world::TerrainWorld& terrain_world;
    const mg::entity::EntityWorld& entity_world;
    const mg::entity::PigWorld& pig_world;
    const mg::player::State& player;
    const std::unordered_map<std::uint16_t, RemotePlayerView>& remote_player_views;
    const std::unordered_map<std::uint16_t, RemotePigView>& remote_pigs;
    std::span<const mc::ItemStack> inventory;
    std::uint32_t width = 0U;
    std::uint32_t height = 0U;
    float fov_degrees = 70.0F;
    float time_of_day = 8.0F;
    float animation_seconds = 0.0F;
    float hand_swing = 0.0F;
    std::size_t hotbar_index = 0U;
    std::uint16_t local_player_id = 0U;
    bool network_connected = false;
    bool no_depth = false;
    int player_chunk_x = 0;
    int player_chunk_z = 0;
    int view_radius = -1;
};

// 渲染器资源按世界存活；设备只在调用期间借用，初始化、同步、绘制与释放都由这里负责。
class ClientRenderer {
public:
    ClientRenderer() = default;
    ~ClientRenderer() = default;

    ClientRenderer(const ClientRenderer&) = delete;
    ClientRenderer& operator=(const ClientRenderer&) = delete;

    [[nodiscard]] bool initializeTerrain(mc::IDevice& device, const mc::GameData& data,
                                         const mg::world::TerrainViewSettings& settings);
    // 若天空/掉落物/猪模型/皮肤初始化失败，对应的可选项关闭；地形失败仍由调用方判为致命。
    void initializeWorldRenderers(mc::IDevice& device, const mc::GameData& data, std::uint32_t world_seed,
                                  int render_distance);

    void clearTerrainChunks();
    [[nodiscard]] bool terrainReady() const noexcept { return m_terrain.ready(); }
    void syncTerrain(mc::IDevice& device, const mg::world::TerrainWorld& terrain_world);
    // 调用前 terrainReady() 必须为真：LOD 复用 TerrainView 的图集，换世界时按新种子重建。
    [[nodiscard]] bool rebuildLod(mc::IDevice& device, const mc::GameData& data, std::uint32_t world_seed);
    [[nodiscard]] bool lodReady() const noexcept { return m_lod_renderer.ready(); }
    void updateLod(mc::IDevice& device, const glm::vec3& camera_position, int render_distance, int lod_distance);
    [[nodiscard]] std::size_t lodUnitCount() const noexcept { return m_lod_renderer.unitCount(); }

    void applyTerrainAoStrength(float strength) noexcept;
    [[nodiscard]] bool applyTerrainAtlasSampling(mc::IDevice& device, std::uint32_t mipmap_levels, float anisotropy);

    // 在 scene 内追加天空、世界与全部场景物体；调用方负责 begin/setTargetExtent 和后续 UI pass。
    void addWorldPasses(mc::SceneFrame& scene, mc::IDevice& device, const WorldRenderView& view);
    // 可重复调用；顺序固定为天空→LOD→玩家→猪→地形→物品，全部在设备销毁前完成。
    void shutdown();

private:
    mg::world::TerrainView m_terrain;
    mg::world::SkyRenderer m_sky;
    mg::world::LodRenderer m_lod_renderer;
    mg::world::ModelRenderer m_pig_renderer;
    mg::world::PlayerRenderer m_player_renderer;
    mg::world::ItemDropRenderer m_item_renderer;
    std::shared_ptr<mc::GltfModel> m_pig_model;
    mc::GltfAnimation m_pig_animation;
    std::vector<mg::world::TerrainView::ItemBox> m_item_boxes;
    std::vector<glm::vec3> m_pure_drop_positions;
    std::vector<glm::vec4> m_pure_drop_tints;
    bool m_shutdown = false;
};

}  // namespace mg::client
