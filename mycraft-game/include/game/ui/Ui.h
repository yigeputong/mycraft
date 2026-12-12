// Mycraft 客户端（新引擎）—— UI 数据层
//
// 旧 ClientUI 直接持有 MyGame&，UI 与游戏对象、旧引擎服务全部缠在一起。
// 这里把"UI 读什么"（State）、"UI 想做什么"（Actions）、"这一帧的环境"（Frame）
// 拆成三份纯数据，让 UI 只依赖新引擎的公开类型，接游戏时由 app.cpp 负责填空。
//
// 为什么不用虚函数/继承：UI 只有一种实现，回调比接口类少一层间接，
// 也让"没接的动作"天然表现为空 std::function，不会拖进旧引擎符号。

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <glm/glm.hpp>
#include <string>
#include <string_view>
#include <vector>

// 只用到指针，避免把 imgui.h 拖进这个公开头。
struct ImTextureData;

// data.hpp 的文档注释里有 `data/blocks/*.json` 这类路径，clang 在 /W4 下会报
// -Wcomment；引擎头不归本模块改，所以只在包含它的这一小段把该警告关掉。
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wcomment"
#endif
#include <MyCraft/data.hpp>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace game::ui {

// 快捷栏与背包格数来自旧 MyGame 的常量；UI 布局按这两个数硬编码。
inline constexpr int kHotbarSize = 9;
inline constexpr int kInventorySize = 36;

// 旧 MyGame::GameState 的镜像。成员名保持旧代码用到的那几个。
enum class GameState : std::uint8_t {
    MainMenu,
    WorldSelect,
    Connecting,
    Playing,
};

// 旧 MyGame::InputMode 的镜像。
enum class InputMode : std::uint8_t {
    Auto = 0,
    KeyboardMouse = 1,
    Touch = 2,
};

// 旧引擎的渲染 API 枚举 的镜像。索引顺序与设置面板的下拉项一致。
enum class RenderApi : std::uint8_t {
    Default = 0,
    OpenGL = 1,
    Vulkan = 2,
};

// 旧 game::server::WorldMetadata 的纯数据版。
struct WorldEntry {
    std::string id;
    std::string name;
    std::uint32_t seed = 0;
    std::int64_t last_played = 0;
};

// 旧引擎的 DeviceInfo 里 UI 实际用到的字段。
struct DeviceInfo {
    std::string backend = "Unknown";
    std::string device_name = "Unknown";
    std::string vendor = "Unknown";
    std::string api_version = "Unknown";
    std::string driver_version = "Unknown";
    std::string shading_language = "Unknown";
};

// 旧引擎输入服务的 TouchPoint 的纯数据版。
struct TouchPoint {
    std::int64_t finger_id = -1;
    glm::vec2 pos{0.0f, 0.0f};
    glm::vec2 delta{0.0f, 0.0f};
    bool active = false;
    bool prev_active = false;
};

// 旧 MyGame::VirtualButtonConfig 的纯数据版。
struct VirtualButton {
    std::string action_name;
    glm::vec2 pos{0.5f, 0.5f};
    float radius = 0.05f;
    std::string label;
};

// 旧 game::RayHit 的纯数据版。UI 只读 hit 与方块坐标。
struct RayHit {
    bool hit = false;
    int bx = 0;
    int by = 0;
    int bz = 0;
    int nx = 0;
    int ny = 0;
    int nz = 0;
    float dist = 0.0f;
};

// 旧引擎的 RenderConfig 里设置面板用到的字段。
struct RenderSettings {
    float fov = 75.0f;
    float m_aoStrength = 1.0f;
    int mipmapLevels = 4;
    bool enableAnisotropic = true;
    float maxAnisotropy = 16.0f;
};

// 旧 WindowConfig / AppConfig 里设置面板用到的字段。
struct WindowSettings {
    bool fullscreen = false;
    bool vsync = false;
    RenderApi apitype = RenderApi::Default;
};

// 界面能画出来的全部状态。UI 不持有任何游戏对象。
struct State {
    // 方块/物品/语言表。nullptr 时 draw() 会退到一个空快照，UI 仍可画框架。
    const mc::GameData* registry = nullptr;

    GameState state = GameState::MainMenu;
    bool should_quit = false;
    bool menu_open = false;
    bool apply_pending = false;
    bool return_to_menu_pending = false;
    bool api_changed = false;
    int settings_tab = 0;
    std::string status_text;

    int render_distance = 2;
    int lod_render_distance = 8;
    bool enable_lod = false;

    // 语言：languages 是可用语言码（已排序），language 是当前生效的那个。
    // 切换由 actions.set_language 落地，UI 只负责画和点。
    std::vector<std::string> languages;
    std::string language;

    std::vector<WorldEntry> saved_worlds;
    std::string selected_world_id;
    std::string search_buffer;

    bool show_new_world_dialog = false;
    std::string new_world_name;
    std::string new_world_seed;
    bool show_delete_confirm_dialog = false;
    std::string world_to_delete;

    bool show_multiplayer_dialog = false;
    std::string ip_buffer = "localhost";
    int port_input = 25565;

    // 在线玩家列表（Tab 打开）：online_players 每帧由调用方填，首项是自己。
    bool show_player_list = false;
    std::vector<std::string> online_players;

    // 键位绑定：action -> key 名。UI 只改这份列表并置 bindings_dirty，
    // 落盘与运行时映射由调用方在 apply_pending 时完成。
    std::vector<std::pair<std::string, std::string>> key_bindings;
    std::string rebinding_action;
    bool bindings_dirty = false;

    bool show_debug = true;

    // 本地玩家快照。UI 只写 player_yaw / player_pitch / player_fly_mode，
    // 由调用方在 draw() 之后同步回 ECS。
    bool has_local_player = false;
    bool player_fly_mode = false;
    glm::vec3 player_position{0.0f, 0.0f, 0.0f};
    float player_yaw = 0.0f;
    float player_pitch = 0.0f;

    // 视线命中。ray_target_block 由调用方按 ray_hit 查好，UI 不再调 GetBlockAt。
    RayHit ray_hit;
    mc::BlockId ray_target_block = mc::AIR_ID;

    // 调试面板读数。世界/服务端/LOD 的计数由调用方每帧填。
    std::size_t world_chunk_count = 0;
    std::size_t world_requests_in_flight = 0;
    bool server_running = false;
    std::size_t server_chunk_count = 0;
    std::size_t lod_unit_count = 0;
    std::uint32_t client_id = 0;
    std::uint32_t world_seed = 0;
    float time_of_day = 8.0f;
    float fps = 0.0f;
    float frame_ms = 0.0f;
    float server_tick_ms = 0.0f;
    DeviceInfo device_info;

    InputMode input_mode = InputMode::Auto;
    InputMode active_input_mode = InputMode::KeyboardMouse;
    float touch_sensitivity = 0.15f;
    float touch_deadzone = 5.0f;

    int left_touch_id = -1;
    glm::vec2 joystick_base_pos{0.18f, 0.70f};
    glm::vec2 joystick_origin_px{0.0f, 0.0f};
    glm::vec2 joystick_current_px{0.0f, 0.0f};

    std::vector<VirtualButton> virtual_buttons;
    std::vector<TouchPoint> touches;
    bool is_editing_layout = false;

    std::uint8_t hotbar_index = 0;
    std::array<mc::ItemStack, kInventorySize> inventory{};
    mc::ItemStack held_item_stack{};
    bool inventory_open = false;
    // 游戏内暂停菜单：Esc 切换，UI 只负责画面板；设置页仍然只从主菜单进。
    bool paused = false;
};

// 界面能发出去的全部动作。没接的回调留空即可，调用点仍然保留。
//
// 返回 bool / std::string 的动作是旧代码里需要"结果"的那几个：
//   play_world   <- StartLocalServer
//   connect      <- ConnectToServer
//   create_world <- WorldSave::CreateNewWorld（返回新世界 id）
//   delete_world <- WorldSave::DeleteWorld
struct Actions {
    std::function<bool(std::string_view world_id)> play_world;
    std::function<std::string(std::string_view name, std::string_view seed)> create_world;
    std::function<bool(std::string_view world_id)> delete_world;
    std::function<bool(std::string_view host, std::uint16_t port)> connect;

    std::function<void()> enter_game;
    std::function<void()> refresh_worlds;
    std::function<void()> back_to_menu;
    std::function<void()> save_settings;

    // 切换界面语言。返回 false 表示这个语言码不存在（数据没加载全）。
    std::function<bool(std::string_view language_code)> set_language;

    // 触控注入。旧代码直接拿 InputService*，这里只描述意图，HashActionName 由调用方做。
    std::function<void()> reset_injected_states;
    std::function<void(std::string_view action_name, bool down)> inject_action;
    std::function<void(glm::vec2)> inject_move_dir;

    // 窗口/玩家状态的即时副作用。
    std::function<void(bool)> set_fullscreen;
    std::function<void(bool)> set_player_fly_mode;

    std::function<void(std::int16_t slot, std::uint8_t button, std::uint8_t mode)> send_click_container;
};

// 每帧的只读环境。
//
// render / window 标 mutable 是刻意的：设置面板本来就直接改这两份配置，
// 其余字段（尺寸、DPI、平台）仍然只读。调用方应保留一份 Frame 跨帧复用，
// 否则设置面板里的改动每帧都会被重置。
struct Frame {
    int width = 0;
    int height = 0;
    float dpi_scale = 1.0f;
    bool mobile = false;

    // 物品图标图集（app 启动时按方块 id 排成格子注册进 ImGui 纹理表）。
    // 为空时快捷栏/背包退回纯色块，保证缺纹理也能画。
    ImTextureData* icon_sheet = nullptr;
    int icon_columns = 0;
    int icon_rows = 0;

    mutable RenderSettings render;
    mutable WindowSettings window;
};

// 主绘制入口。app 必须在 mc::imgui::newFrame() 之后调用。
void draw(State& state, Actions& actions, const Frame& frame);

}  // namespace game::ui
