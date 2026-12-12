// 客户端主体：所有业务状态 + 剧本式主干。runApp 只负责按顺序调用生命周期方法。
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "game/app/AppOptions.h"
#include "game/app/AppSettings.h"
#include "game/entity/EntityWorld.h"
#include "game/entity/PigWorld.h"
#include "game/net/NetSession.h"
#include "game/player/Player.h"
#include "game/ui/Ui.h"
#include "game/world/ItemDropRenderer.h"
#include "game/world/LodRenderer.h"
#include "game/world/ModelRenderer.h"
#include "game/world/PlayerRenderer.h"
#include "game/world/SkyRenderer.h"
#include "game/world/TerrainView.h"
#include "game/world/TerrainWorld.h"

#include <MyCraft/core.hpp>
#include <MyCraft/data.hpp>
#include <MyCraft/gltf.hpp>
#include <MyCraft/imgui.hpp>
#include <MyCraft/imgui_renderer.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/platform.hpp>
#include <MyCraft/scene.hpp>
#include <MyCraft/window.hpp>

namespace game::app {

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

// 流式区块耗时：均值和峰值写进心跳行，用来发现"跑图卡一下"。
struct StreamStats {
    double ms_sum = 0.0;
    float ms_max = 0.0F;
    std::uint64_t frames = 0;
};

class GameApp {
public:
    static std::unique_ptr<GameApp> Create(const Options& options);
    ~GameApp();

    GameApp(const GameApp&) = delete;
    GameApp& operator=(const GameApp&) = delete;

    [[nodiscard]] bool isRunning() const noexcept { return m_running; }
    [[nodiscard]] float deltaTime() const noexcept { return m_delta_seconds; }

    // 剧本主干的四步：输入 → 逻辑 → 渲染 → 收尾。
    void pollEvents();
    // 传入的是本帧原始秒数；内部会截断到 100ms 再交给物理与网络。
    void update(float seconds);
    void render();
    void saveAndShutdown();

private:
    GameApp() = default;

    // 初始化阶段（Create 里一次跑完）：窗口、设备、数据、世界、UI。
    bool initialize(const Options& options);
    bool initializeWindowAndDevice();
    bool initializeDataAndNetwork();
    bool initializeWorldAndPlayer();
    bool initializeRenderersAndUi();

    // 输入。
    void onEvent(const mc::Event& event);
    void handleKeyPressed(mc::Key key, bool down, bool shift, bool ctrl, bool alt);
    void handleMouseMoved(float dx, float dy);
    void handleMouseButton(mc::MouseButton button, bool pressed);

    // 更新：再按领域拆。
    void updatePlayer(float dt);
    void updateTerrain(float dt);
    void updateInteraction();
    void updateEntities(float dt);
    void syncNetwork(float dt);
    void updateWorldSwitching();
    void updateUiActions(float dt);
    void applyDebugOptions();
    void handleDebugHUD(float dt);
    void applyPendingSettings();

    // 渲染：组装与提交分开。
    void buildScene();
    void submitRender();

    // 世界/实体/存档助手。
    bool enterWorld(std::string_view id, const Radii& radii);
    void spawnPigs(const glm::vec3& spawn_center);
    bool damagePig(std::size_t index, glm::vec3 direction);
    void recordBlockEdit(int x, int y, int z, mc::BlockId id, bool local_only);
    void broadcast(std::span<const std::byte> payload);
    void sendLocalState();
    void savePlayerAndBlocks();
    void saveAndShutdownWorlds();

    // ---- 会话级（跨世界存活）----
    Options m_options;
    Settings m_settings;
    std::string m_assets_root;

    // 窗口没有默认构造/赋值，用 unique_ptr 持有；设备析构前先销毁资源（见 saveAndShutdown）。
    std::unique_ptr<mc::Window> m_window;
    std::shared_ptr<mc::IDevice> m_device;
    mc::Clock m_clock;
    mc::GameData m_data;

    game::ui::State m_state;
    game::ui::Frame m_frame;
    mc::SceneFrame m_scene;
    // 每帧重建的渲染中间数据：方块类掉落物的小立方体与纯物品的染色彩块。
    std::vector<game::world::TerrainView::ItemBox> m_item_boxes;
    std::vector<glm::vec3> m_pure_drop_positions;
    std::vector<glm::vec4> m_pure_drop_tints;
    mc::ImGuiRenderer m_ui;
    // 当前生效的键位表（动作名 → Key），由 settings.bindings 覆盖默认表得到。
    std::unordered_map<std::string, mc::Key> m_keys;

    game::world::TerrainView m_terrain;
    game::world::TerrainWorld m_terrain_world;
    game::world::SkyRenderer m_sky;
    game::world::LodRenderer m_lod_renderer;
    game::world::ModelRenderer m_pig_renderer;
    game::world::PlayerRenderer m_player_renderer;
    game::world::ItemDropRenderer m_item_renderer;

    std::shared_ptr<mc::GltfModel> m_pig_model;
    mc::GltfAnimation m_pig_animation;

    game::entity::EntityWorld m_entity_world;
    game::entity::PigWorld m_pig_world;

    // ---- 当前世界 ----
    std::string m_current_world_id;   // 空 = 临时世界（不读不写档案）
    std::string m_current_world_dir;
    std::string m_pending_world_id;   // 菜单请求，帧边界执行
    std::uint32_t m_world_seed = 0U;
    bool m_world_active = false;                 // 进过世界，退出时要存 player.json
    std::uint64_t m_last_saved_revision = 0U;
    float m_autosave_timer = 0.0F;
    int m_last_view_radius = -1;
    int m_last_stream_radius = -1;
    // 本帧重算的可见/流式半径：流式补/丢、视距裁剪、LOD 共用同一份。
    Radii m_radii{};
    int m_player_chunk_x = 0;
    int m_player_chunk_z = 0;
    bool m_playing = false;
    bool m_accepts_input = false;
    // 联机状态包按 20Hz 发，而不是每帧发。
    float m_net_state_timer = 0.0F;

    // ---- 玩家与输入 ----
    game::player::State m_player;
    game::player::Input m_player_input;
    std::vector<mc::BlockId> m_palette;
    float m_hand_swing = 0.0F;

    bool m_request_break = false;
    bool m_request_place = false;
    bool m_request_drop = false;
    bool m_request_drop_all = false;

    // 键盘按住状态：按事件维护，而不是每帧查 SDL 键盘（那样会把 ImGui 抢走的按键也算进来）。
    bool m_key_forward = false;
    bool m_key_back = false;
    bool m_key_left = false;
    bool m_key_right = false;
    bool m_key_jump = false;
    bool m_key_crouch = false;
    bool m_key_sprint = false;

    // ---- 联机 ----
    game::net::NetClient m_net_client;
    std::unique_ptr<game::net::NetServer> m_net_server;
    // 连接时拿到的种子与出生点：客户端必须用服务器的种子生成同一张地图。
    std::uint32_t m_connected_seed = 0U;
    glm::vec3 m_connected_spawn{8.5F, 0.0F, 8.5F};
    std::uint16_t m_local_player_id = 0U;
    std::unordered_map<std::uint16_t, game::net::RemotePlayerState> m_remote_players;
    std::unordered_map<std::uint16_t, RemotePlayerView> m_remote_views;
    std::unordered_map<std::uint16_t, std::string> m_player_names;
    std::vector<game::net::BlockEdit> m_pending_edits;
    std::unordered_set<std::uint16_t> m_pending_pickups;
    std::unordered_map<std::uint16_t, RemotePigView> m_remote_pigs;
    std::unordered_set<std::uint16_t> m_announced_pigs;
    std::uint16_t m_next_pig_id = 1U;
    float m_pig_state_timer = 0.0F;
    bool m_show_player_list = false;

    // ---- UI 动作（表单回调，主要捕获 this 的成员） ----
    game::ui::Actions m_actions;

    // ---- 画质/窗口设置的运行时镜像 ----
    bool m_applied_vsync = false;
    bool m_applied_fullscreen = false;
    std::optional<bool> m_pending_vsync;
    bool m_pending_quality = false;

    // ---- 帧循环/调试状态 ----
    bool m_running = true;
    bool m_frame_open = false;
    float m_delta_seconds = 0.0F;
    std::uint32_t m_frame_index = 0U;
    bool m_screenshot_taken = false;
    bool m_screenshot_failed = false;
    float m_animation_time_seconds = 0.0F;
    float m_time_of_day = 8.0F;
    StreamStats m_stream_stats;
    std::uint32_t m_random_state = 0U;
};

}  // namespace game::app
