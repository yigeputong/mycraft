#include "game/client/Renderer.h"

#include <MyCraft/core.hpp>
#include <MyCraft/platform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "game/entity/EntityWorld.h"
#include "game/entity/PigWorld.h"
#include "game/net/Protocol.h"
#include "game/player/Player.h"
#include "game/world/TerrainWorld.h"

namespace mg::client {

namespace {
const mc::Logger g_log{"app"};
}  // namespace

bool Renderer::initializeTerrain(mc::IDevice& device, const mc::GameData& data,
                                 const mg::world::TerrainViewSettings& settings) {
    return m_terrain.initialize(device, data, settings);
}

void Renderer::initializeWorldRenderers(mc::IDevice& device, const mc::GameData& data, std::uint32_t world_seed,
                                        int render_distance) {
    // 天空只是背景层：初始化失败就退回纯色清屏，不影响地形/交互。
    if (!m_sky.initialize(device)) {
        g_log.warn("sky     : 天空初始化失败，退回纯色背景");
    }
    // 纯物品掉落物（猪排/木棍）用白贴图小立方体画，初始化失败只是看不见掉落物。
    if (!m_item_renderer.initialize(device)) {
        g_log.warn("items   : 掉落物渲染初始化失败，纯物品不显示");
    }
    // 猪模型：旧客户端用 glTF 加载，这里复用新的 glTF 解析器；模型留着给动画采样用。
    auto loaded = mc::loadGltf(mc::assetPath("models/pig.glb"));
    if (!loaded.has_value()) {
        g_log.warn("pig     : 模型加载失败：{}", loaded.error().message);
    } else {
        m_pig_model = std::make_shared<mc::GltfModel>(std::move(*loaded));
        m_pig_animation = mc::mergeAnimations(*m_pig_model);
        if (m_pig_animation.channels.empty()) {
            g_log.warn("pig     : 动画通道为空，按静态摆放");
        }
        if (!m_pig_renderer.initialize(device, *m_pig_model, mc::assetPath("textures/entity/pig_temperature.png"))) {
            g_log.warn("pig     : 模型渲染器初始化失败");
        } else {
            g_log.info("pig     : {} 条动画通道（{} 秒循环），AI 在 PigWorld", m_pig_animation.channels.size(),
                       m_pig_animation.duration);
        }
    }
    // 远景 LOD：图集在 TerrainView 里，初始化顺序必须排在其后。
    if (!m_lod_renderer.initialize(device, data, world_seed, m_terrain.atlasTexture())) {
        g_log.warn("lod     : 初始化失败，远景 LOD 关闭");
    } else {
        g_log.info("lod     : 远景 LOD 就绪（单元 {} 区块，采样 {} 级）", mg::world::kLodUnitCells,
                   mg::world::lodLevelCount(std::max(render_distance, 1), 64));
    }
    // 远端玩家：盒子皮肤 + 模型管线，与猪共用 model 着色器。
    if (!m_player_renderer.initialize(device, mc::assetPath("textures/entity/player.png"))) {
        g_log.warn("player  : 玩家皮肤渲染初始化失败，远端玩家不显示");
    }
}

void Renderer::clearTerrainChunks() {
    m_terrain.clearChunks();
}

void Renderer::syncTerrain(mc::IDevice& device, const mg::world::TerrainWorld& terrain_world) {
    m_terrain.sync(device, terrain_world);
}

bool Renderer::rebuildLod(mc::IDevice& device, const mc::GameData& data, std::uint32_t world_seed) {
    m_lod_renderer.shutdown();
    return m_lod_renderer.initialize(device, data, world_seed, m_terrain.atlasTexture());
}

void Renderer::updateLod(mc::IDevice& device, const glm::vec3& camera_position, int render_distance, int lod_distance) {
    m_lod_renderer.update(device, camera_position, render_distance, lod_distance);
}

void Renderer::applyTerrainAoStrength(float strength) noexcept {
    m_terrain.setAoStrength(strength);
}

bool Renderer::applyTerrainAtlasSampling(mc::IDevice& device, std::uint32_t mipmap_levels, float anisotropy) {
    return m_terrain.setAtlasSampling(device, mipmap_levels, anisotropy);
}

void Renderer::addWorldPasses(mc::SceneFrame& scene, mc::IDevice& device, const WorldRenderView& view) {
    const auto width = static_cast<float>(view.width);
    const auto height = static_cast<float>(view.height);
    const float aspect = height > 0.0F ? width / height : 1.0F;
    const glm::mat4 projection = mc::makePerspective(glm::radians(view.fov_degrees), aspect, 0.1F, 600.0F);
    const glm::vec3 eye = mg::player::eye(view.player);
    const glm::vec3 forward = mg::player::forward(view.player);
    const glm::mat4 view_matrix = glm::lookAt(eye, eye + forward, glm::vec3(0.0F, 1.0F, 0.0F));

    const mc::TextureHandle depth_target =
        view.no_depth ? mc::TextureHandle{} : m_terrain.depthTarget(device, view.width, view.height);
    m_sky.addPass(scene, view_matrix, projection, view.time_of_day, eye, depth_target);

    mc::RenderPass& world = scene.addPass("world", {}, depth_target);
    if (!m_sky.ready()) {
        world.setClearColor(0.42F, 0.66F, 0.92F, 1.0F);
    }

    // 远景在近景之前提交，近景后画会盖住接缝。
    // 与 sky.frag 的 sun.y 同式，给水面、雾和远景一个不随平台变化的日照量。
    const float sun_angle = (view.time_of_day / 24.0F) * 6.2831853F - 1.5707963F;
    const float sun_y = std::sin(sun_angle) / std::sqrt(std::cos(sun_angle) * std::cos(sun_angle) +
                                                        std::sin(sun_angle) * std::sin(sun_angle) + 0.09F);
    const float daylight = std::clamp(sun_y * 2.0F, 0.0F, 1.0F);
    if (m_lod_renderer.ready()) {
        m_lod_renderer.addPackets(world, projection * view_matrix, eye, daylight);
    }
    const mg::world::ViewCull cull{view.player_chunk_x, view.player_chunk_z, view.view_radius};
    m_terrain.addPackets(world, projection * view_matrix, view.animation_seconds, cull, eye, daylight);

    // 掉落物：方块类走图集小立方体，纯物品（猪排/木棍）走染色立方体。
    m_item_boxes.clear();
    m_pure_drop_positions.clear();
    m_pure_drop_tints.clear();
    for (const mg::entity::DroppedItem& item : view.entity_world.items()) {
        const mc::ItemDefinition& def = view.data.GetItem(item.stack.type);
        if (def.placeBlock != mc::AIR_ID) {
            const mc::BlockDefinition& block = view.data.Get(def.placeBlock);
            const int layer = m_terrain.tileLayer(block.render.ForTop().tile);
            if (layer < 0) {
                continue;
            }
            const int bx = static_cast<int>(std::floor(item.position.x));
            const int by = static_cast<int>(std::floor(item.position.y));
            const int bz = static_cast<int>(std::floor(item.position.z));
            const int block_light = static_cast<int>(view.terrain_world.blockLightAt(bx, by, bz));
            mg::world::TerrainView::ItemBox box;
            box.transform = glm::translate(glm::mat4(1.0F), item.position + glm::vec3(0.0F, 0.125F, 0.0F)) *
                            glm::scale(glm::mat4(1.0F), glm::vec3(0.25F));
            box.layer = layer;
            box.light = glm::vec4(static_cast<float>(view.terrain_world.skyAt(bx, by, bz)),
                                  static_cast<float>(block_light), 0.0F, 0.0F);
            m_item_boxes.push_back(box);
            continue;
        }
        glm::vec3 tint(0.80F, 0.80F, 0.85F);
        if (view.data.DisplayNameForItem(item.stack.type) == "Porkchop") {
            tint = glm::vec3(0.88F, 0.42F, 0.38F);
        } else if (view.data.DisplayNameForItem(item.stack.type) == "Stick") {
            tint = glm::vec3(0.55F, 0.40F, 0.20F);
        }
        m_pure_drop_positions.push_back(item.position + glm::vec3(0.0F, 0.125F, 0.0F));
        m_pure_drop_tints.push_back(glm::vec4(tint, 1.0F));
    }
    if (!m_item_boxes.empty()) {
        m_terrain.addItemBoxes(world, projection * view_matrix, view.animation_seconds, m_item_boxes);
    }
    if (!m_pure_drop_positions.empty() && m_item_renderer.ready()) {
        m_item_renderer.addDrops(world, projection * view_matrix, m_pure_drop_positions, m_pure_drop_tints, 0.16F);
    }

    // 猪：每只相位不同，逐只采样、逐只提交；联机时渲染镜像，单机渲染本地。
    if (m_pig_renderer.ready() && m_pig_model) {
        const auto render_pig = [&](glm::vec3 position, float yaw_degrees, float animation_seconds, glm::vec4 tint) {
            glm::mat4 model(1.0F);
            model = glm::translate(model, position);
            model = glm::rotate(model, glm::radians(yaw_degrees), glm::vec3(0.0F, 1.0F, 0.0F));
            const std::span<const glm::mat4> transform(&model, 1);
            if (m_pig_animation.channels.empty() || m_pig_animation.duration <= 0.0F) {
                m_pig_renderer.addInstances(world, projection * view_matrix, transform, tint);
                return;
            }
            const float loop_time = std::fmod(animation_seconds, m_pig_animation.duration);
            const std::vector<glm::mat4> node_locals = mc::sampleAnimation(*m_pig_model, m_pig_animation, loop_time);
            m_pig_renderer.addAnimatedInstances(world, projection * view_matrix, transform, node_locals, tint);
        };
        if (view.network_connected) {
            for (const auto& [id, remote] : view.remote_pigs) {
                (void)id;
                render_pig(remote.position, remote.yaw_degrees, remote.animation_seconds, glm::vec4(1.0F));
            }
        } else {
            for (const mg::entity::PigWorld::Pig& pig : view.pig_world.pigs()) {
                const glm::vec4 tint = pig.flash_seconds > 0.0F ? glm::vec4(1.9F, 0.45F, 0.45F, 1.0F) : glm::vec4(1.0F);
                render_pig(pig.position, pig.yaw_degrees, pig.animation_seconds, tint);
            }
        }
    }

    // 远端玩家：插值后的位置/朝向；本地 id 不画。
    if (m_player_renderer.ready() && !view.remote_player_views.empty()) {
        std::vector<mg::net::RemotePlayerState> remotes;
        remotes.reserve(view.remote_player_views.size());
        for (const auto& [id, remote_view] : view.remote_player_views) {
            if (id == view.local_player_id || !remote_view.has_position) {
                continue;
            }
            const glm::vec3 position = glm::mix(remote_view.from, remote_view.to, remote_view.t);
            mg::net::RemotePlayerState remote;
            remote.id = id;
            remote.x = position.x;
            remote.y = position.y;
            remote.z = position.z;
            remote.yaw_degrees = remote_view.from_yaw + (remote_view.to_yaw - remote_view.from_yaw) * remote_view.t;
            remotes.push_back(remote);
        }
        if (!remotes.empty()) {
            m_player_renderer.addPlayers(world, projection * view_matrix, remotes, view.local_player_id);
        }
    }

    // 手持方块：模型矩阵先乘投影、push 用单位矩阵，等于钉在相机空间里。
    if (!view.photo) {
        const mc::ItemStack& held = view.inventory[view.hotbar_index];
        const mc::BlockId hand_block = held.isEmpty() ? mc::AIR_ID : view.data.GetItem(held.type).placeBlock;
        if (hand_block != mc::AIR_ID && hand_block != mc::UNKNOWN_ID) {
            const int layer = m_terrain.tileLayer(view.data.Get(hand_block).render.ForTop().tile);
            if (layer >= 0) {
                const float swing = std::sin((1.0F - view.hand_swing) * 3.14159265F) * view.hand_swing * 0.12F;
                glm::mat4 hand(1.0F);
                hand = glm::translate(hand, glm::vec3(0.45F, -0.30F - swing, -0.85F - swing * 0.5F));
                hand = glm::rotate(hand, glm::radians(35.0F), glm::vec3(0.0F, 1.0F, 0.0F));
                hand = glm::rotate(hand, glm::radians(20.0F), glm::vec3(1.0F, 0.0F, 0.0F));
                hand = glm::scale(hand, glm::vec3(0.3F));
                const std::array<mg::world::TerrainView::ItemBox, 1> hand_boxes{
                    mg::world::TerrainView::ItemBox{
                        .transform = projection * hand,
                        .layer = layer,
                        .light = glm::vec4(15.0F, 0.0F, 0.0F, 0.0F),
                    },
                };
                m_terrain.addItemBoxes(world, glm::mat4(1.0F), view.animation_seconds, hand_boxes);
            }
        }
    }
}

void Renderer::shutdown() {
    if (m_shutdown) {
        return;
    }
    m_shutdown = true;
    m_sky.shutdown();
    m_lod_renderer.shutdown();
    m_player_renderer.shutdown();
    m_pig_renderer.shutdown();
    m_terrain.shutdown();
    m_item_renderer.shutdown();
    m_pig_model.reset();
    m_pig_animation = {};
    m_item_boxes.clear();
    m_pure_drop_positions.clear();
    m_pure_drop_tints.clear();
}

}  // namespace mg::client
