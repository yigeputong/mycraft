// 客户端主体：持有引擎生命周期、全部业务状态与帧循环。
#pragma once

#include <MyCraft/core.hpp>
#include <MyCraft/data.hpp>
#include <MyCraft/platform.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>
#include <MyCraft/window.hpp>
#include <cstdint>
#include <glm/glm.hpp>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "game/app/AppOptions.h"
#include "game/app/AppSettings.h"
#include "game/client/FrameProfiler.h"
#include "game/client/Input.h"
#include "game/client/Level.h"
#include "game/client/LocalPlayer.h"
#include "game/client/Renderer.h"
#include "game/client/Replication.h"
#include "game/client/ScreenStack.h"
#include "game/client/Session.h"
#include "game/client/Ui.h"
#include "game/net/NetSession.h"

namespace mg::app {

// 这两个值类型归渲染侧定义，联机状态仍由游戏侧维护。
using RemotePlayerView = mg::client::RemotePlayerView;
using RemotePigView = mg::client::RemotePigView;

// 流式区块耗时：均值和峰值写进心跳行，用来发现"跑图卡一下"。
struct StreamStats {
    double ms_sum = 0.0;
    float ms_max = 0.0F;
    std::uint64_t frames = 0;
};
}  // namespace mg::app

namespace mg {

using mg::app::Options;
using mg::app::Radii;
using mg::app::Settings;
using mg::app::StreamStats;

class MyCraftClient {
public:
    MyCraftClient();
    ~MyCraftClient();
    MyCraftClient(const MyCraftClient&) = delete;
    MyCraftClient& operator=(const MyCraftClient&) = delete;

    int run(int argc, char* argv[]);

private:
    // 帧循环各步由 run 驱动。
    void pollEvents();
    // 传入的是本帧原始秒数；内部会截断到 100ms 再交给物理与网络。
    void update(float seconds);
    void render();
    void saveAndShutdown();

    // 初始化阶段（run 里一次跑完）：窗口、设备、数据、世界、UI。
    bool initialize(const Options& options);
    // 初始化中途失败时的主动回收：只释放资源，不存档、不刷计时报告。
    void discardAndShutdown() noexcept;
    bool initializeWindowAndDevice();
    bool initializeDataAndNetwork();
    bool initializeWorldAndPlayer();
    bool initializeRenderersAndUi();

    // 输入。
    void onEvent(const mc::Event& event);
    void handleKeyPressed(mc::Key key, bool down, bool shift, bool ctrl, bool alt);
    void handleMouseMoved(float dx, float dy);
    void handleMouseButton(mc::MouseButton button, bool pressed);
    // 输入层只产命令；窗口、玩家、UI 与玩法请求的修改留在 MyCraftClient。
    void applyInputCommand(const mg::client::InputCommand& command);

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
    // 分段计时的开关跟随后端无关；关闭时作用域计时器不读时钟。
    mg::client::FrameProfiler m_frame_profiler;
    // update 实测的未截断帧毫秒，留给本帧 render 收尾时并入统计窗。
    double m_profiled_frame_ms = 0.0;
    mc::GameData m_data;

    mc::SceneFrame m_scene;
    // 顶层画面状态只此一份；UI 绘制时借用同一份，不另存副本。
    mg::client::ScreenStack m_screens;
    // UI 状态、帧数据、回调表及其 ImGui 资源统一由 Ui 持有。
    mg::client::Ui m_ui;
    // 键位表、按住状态、视角累计与玩家输入快照统一由 Input 持有。
    mg::client::Input m_input;

    // 当前世界的地形、掉落物和猪统一由 Level 持有，渲染器紧随其后。
    mg::client::Level m_level;
    mg::client::Renderer m_renderer;

    // ---- 当前世界 ----
    // 世界身份、种子、活动状态、存档进度与切换请求统一由 Session 持有。
    mg::client::Session m_session;
    int m_last_view_radius = -1;
    int m_last_stream_radius = -1;
    // 本帧重算的可见/流式半径：流式补/丢、视距裁剪、LOD 共用同一份。
    Radii m_radii{};
    int m_player_chunk_x = 0;
    int m_player_chunk_z = 0;
    bool m_playing = false;
    bool m_accepts_input = false;

    // ---- 玩家与输入 ----
    // 本地玩家状态、快捷栏调色板、挥手幅度与一次性交互意向统一由 LocalPlayer 持有。
    mg::client::LocalPlayer m_local_player;

    // ---- 联机 ----
    mg::net::NetClient m_net_client;
    std::unique_ptr<mg::net::NetServer> m_net_server;
    // 联机副本、待确认账本、连接身份与网络计时器统一由 Replication 持有。
    mg::client::Replication m_replication;
    bool m_show_player_list = false;

    // ---- 画质/窗口设置的运行时镜像 ----
    bool m_applied_vsync = false;
    bool m_applied_fullscreen = false;
    std::optional<bool> m_pending_vsync;
    bool m_pending_quality = false;

    // ---- 帧循环/调试状态 ----
    bool m_running = false;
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

}  // namespace mg
