// GameApp 的生命周期：创建（初始化各子系统）与收尾（存档、释放 GPU 资源）。
#include "game/app/GameApp.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include <MyCraft/platform.hpp>
#include <SDL3/SDL_video.h>
#include <imgui.h>

#include "game/app/IconSheet.h"
#include "game/app/Pigs.h"
#include "game/app/WorldSession.h"
#include "game/app/WorldStore.h"

namespace game::app {

const mc::Logger g_log{"app"};

std::unique_ptr<GameApp> GameApp::Create(const Options& options) {
    std::unique_ptr<GameApp> app(new GameApp());
    if (!app->initialize(options)) {
        return nullptr;
    }
    return app;
}

GameApp::~GameApp() = default;

bool GameApp::initialize(const Options& options) {
    m_options = options;
    m_assets_root = resolveAssetsRoot(options.assets_root);
    // 设置要先于窗口/设备读出来：vsync 是建交换链时决定的，启动全屏也是建窗后立刻要用的。
    m_settings = loadSettings();
    if (!initializeWindowAndDevice()) {
        return false;
    }
    if (!initializeDataAndNetwork()) {
        return false;
    }
    if (!initializeWorldAndPlayer()) {
        return false;
    }
    if (!initializeRenderersAndUi()) {
        return false;
    }
    return true;
}

bool GameApp::initializeWindowAndDevice() {
    // 窗口没有默认构造，直接在这里建：headless 时是隐藏窗口，只跑帧循环与截图。
    m_window = std::make_unique<mc::Window>(mc::WindowDesc{
        .title = "Mycraft",
        .width = 1280,
        .height = 720,
        // 用物理像素渲染：否则 1280x720 的帧缓冲会被系统整体放大到 1920x1080，
        // 画面和字体都发虚，UI 也拿不到真实的像素密度。
        .high_pixel_density = true,
        // headless 只为渲染/截图跑帧循环，不该往用户桌面上弹一个一闪而过的窗口。
        .hidden = m_options.headless,
        .graphics_api =
            m_options.use_vulkan ? mc::WindowDesc::GraphicsApi::Auto : mc::WindowDesc::GraphicsApi::OpenGL,
    });
    if (!m_window->valid()) {
        g_log.error("window creation failed");
        return false;
    }
    // 启动全屏：headless 下跳过，否则截图的窗口会占满桌面。
    if (m_settings.fullscreen && !m_options.headless) {
        SDL_SetWindowFullscreen(m_window->nativeHandle(), true);
    }

    const mc::Backend backend = m_options.use_vulkan ? mc::Backend::Vulkan : mc::Backend::OpenGL;
    auto device_result = mc::createDevice(backend, mc::DeviceDesc{.window = m_window.get(), .vsync = m_settings.vsync});
    if (!device_result) {
        g_log.error("createDevice failed: {}", device_result.error().message);
        return false;
    }
    m_device = std::shared_ptr<mc::IDevice>(std::move(*device_result));
    const mc::DeviceInfo& info = m_device->info();
    g_log.info("device  : {}", info.name);
    g_log.info("api     : {}.{} ({})", info.api_major, info.api_minor, info.shading_language);
    g_log.info("vsync   : {}", m_settings.vsync ? "on" : "off");

    m_state.device_info.backend = (backend == mc::Backend::Vulkan) ? "Vulkan" : "OpenGL";
    m_state.device_info.device_name = info.name;
    m_state.device_info.api_version = std::to_string(info.api_major) + "." + std::to_string(info.api_minor);
    m_state.device_info.driver_version = info.driver;
    m_state.device_info.shading_language = info.shading_language;
    m_applied_vsync = m_settings.vsync;
    m_applied_fullscreen = m_settings.fullscreen && !m_options.headless;
    return true;
}

bool GameApp::initializeDataAndNetwork() {
    const std::vector<mc::Diagnostic> diagnostics = mc::DataLoader::Load(m_assets_root, m_data);
    for (const mc::Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.severity == mc::Severity::Error) {
            g_log.warn("data: {}", diagnostic.message);
        }
    }
    g_log.info("data    : {} blocks, {} items", m_data.Count(), m_data.ItemCount());

    // 连接必须发生在世界初始化之前：客户端要按服务器下发的种子生成地形，
    // 否则两个人站在同一个坐标上看到的却是两张地图。
    m_connected_seed = m_options.seed;
    m_connected_spawn = glm::vec3(8.5F, 0.0F, 8.5F);
    if (m_options.connect) {
        auto welcome = m_net_client.connect(m_options.connect_host, m_options.net_port, m_options.player_name);
        if (!welcome) {
            g_log.error("net     : {}", mc::errorText(welcome.error()));
            return false;
        }
        m_local_player_id = welcome->player_id;
        m_connected_seed = welcome->seed;
        m_connected_spawn = glm::vec3(welcome->spawn_x, welcome->spawn_y, welcome->spawn_z);
        g_log.info("net     : 已连接 {}:{}（id {}，种子 {}）", m_options.connect_host, m_options.net_port,
                   m_local_player_id, m_connected_seed);
    }

    // ---- UI 状态 ----
    m_state.registry = &m_data;
    m_state.state = m_options.play ? game::ui::GameState::Playing : game::ui::GameState::MainMenu;
    m_state.render_distance = m_settings.render_distance;
    m_state.lod_render_distance = m_settings.lod_render_distance;
    m_state.enable_lod = m_settings.enable_lod;
    m_state.saved_worlds = scanWorlds();
    m_state.languages = m_data.AvailableLanguages();
    m_state.language = m_data.Language();

    // 键位：默认表被 settings.json 的 bindings 覆盖，UI 列表按同一顺序展开。
    for (const auto& [action, default_key] : defaultBindingList()) {
        m_keys[action] = keyFromName(default_key);
    }
    for (const auto& [action, default_key] : defaultBindingList()) {
        const auto it = m_settings.bindings.find(action);
        const std::string name = it != m_settings.bindings.end() ? it->second : default_key;
        m_state.key_bindings.emplace_back(action, name);
        const mc::Key key = keyFromName(name);
        if (key != mc::Key::Unknown) {
            m_keys[action] = key;
        }
    }
    if (m_options.log_frames) {
        g_log.info("keys    : MoveForward={} Jump={} Sprint={} OpenBackpack={} Drop={}", keyName(m_keys["MoveForward"]),
                   keyName(m_keys["Jump"]), keyName(m_keys["Sprint"]), keyName(m_keys["OpenBackpack"]),
                   keyName(m_keys["Drop"]));
    }
    if (!m_state.saved_worlds.empty()) {
        m_state.selected_world_id = m_state.saved_worlds.front().id;
    }
    // 调试开关：headless 下按不了键，用启动状态让两个面板出现在截图里。
    m_state.paused = m_options.start_paused;
    m_state.inventory_open = m_options.start_inventory;
    return true;
}

bool GameApp::initializeWorldAndPlayer() {
    m_world_seed = m_options.connect ? m_connected_seed : m_options.seed;

    // 首帧按设置里的可见距离先把地形备好，进循环后每帧跟着滑块重算。
    const Radii initial_radii = makeRadii(m_options, m_settings.render_distance);

    // 挖/放用的方块调色板与能及距离。数字键 1..9 选择要放的方块。
    const std::array<const char*, 9> kPaletteNames{"mycraft:stone",      "mycraft:dirt",    "mycraft:grass_block",
                                                    "mycraft:sand",       "mycraft:oak_log", "mycraft:oak_planks",
                                                    "mycraft:oak_leaves", "mycraft:glass",   "mycraft:snow"};
    m_palette.reserve(kPaletteNames.size());
    for (const char* name : kPaletteNames) {
        m_palette.push_back(m_data.Get(name).id);
    }

    if (m_options.world_id.has_value()) {
        if (!enterWorld(*m_options.world_id, initial_radii)) {
            g_log.warn("--world {}: 打开失败，按临时世界启动", *m_options.world_id);
        }
    }
    if (!m_terrain_world.ready()) {
        // 临时世界：不读也不写档案，出生点固定在地图中心那一列的地表上方一格。
        if (!m_terrain_world.initialize(m_data, m_world_seed)) {
            g_log.error("terrain  : 世界初始化失败，这一帧只有清屏色");
            return false;
        }
        const int spawn_x = m_options.connect ? static_cast<int>(std::floor(m_connected_spawn.x)) : 8;
        const int spawn_z = m_options.connect ? static_cast<int>(std::floor(m_connected_spawn.z)) : 8;
        const int chunk_x = game::world::worldToChunk(spawn_x, game::CHUNK_SIZE_X);
        const int chunk_z = game::world::worldToChunk(spawn_z, game::CHUNK_SIZE_Z);
        m_terrain_world.ensureAround(chunk_x, chunk_z, 0);
        m_player.position = glm::vec3(static_cast<float>(spawn_x) + 0.5F,
                                      static_cast<float>(m_terrain_world.surfaceY(spawn_x, spawn_z) + 1),
                                      static_cast<float>(spawn_z) + 0.5F);
        m_terrain_world.ensureAround(chunk_x, chunk_z, initial_radii.stream);
        m_terrain.sync(*m_device, m_terrain_world);
        m_terrain_world.setAsyncGeneration(true);
        m_state.world_seed = m_world_seed;
        // 临时世界同样发一套创造模式快捷栏（不落盘，只影响本次运行）。
        for (std::size_t i = 0; i < m_palette.size(); ++i) {
            const mc::ItemId item = m_data.GetItemForBlock(m_palette[i]);
            if (item == mc::NO_ITEM) {
                continue;
            }
            m_state.inventory[i] = mc::MakeItemStack(m_data, item, m_data.GetItem(item).maxStackSize);
        }
        game::app::spawnPigs(m_pig_world, m_terrain_world, m_net_client.connected(), m_world_seed,
                             m_options.model_animation, m_player.position);
    }
    // --host：世界就绪之后才开监听，Welcome 里要带真实的出生点。
    if (m_options.host) {
        m_net_server = std::make_unique<game::net::NetServer>();
        const mc::Status started =
            m_net_server->start("0.0.0.0", m_options.net_port, m_world_seed, m_options.player_name,
                                m_player.position.x, m_player.position.y, m_player.position.z);
        if (!started) {
            g_log.error("net     : {}", mc::errorText(started.error()));
            return false;
        }
        g_log.info("net     : 监听 0.0.0.0:{}（种子 {}，出生点 {:.1f},{:.1f},{:.1f}）", m_options.net_port, m_world_seed,
                   m_player.position.x, m_player.position.y, m_player.position.z);
    }
    // 只是把世界"选进菜单"（没带 --play）不算玩过，退出时不要凭空写档案。
    if (m_state.state != game::ui::GameState::Playing) {
        m_world_active = false;
    }

    game::world::TerrainViewSettings terrain_settings;
    // mipmap_levels 存的是"额外级数"（0..4），图集是 16px，所以总级数 = +1；各向异性关闭时按 1 倍。
    terrain_settings.mipmap_levels =
        static_cast<std::uint32_t>(std::clamp(m_settings.mipmap_levels, 0, 4)) + 1U;
    terrain_settings.anisotropy = m_settings.anisotropic ? std::max(m_settings.max_anisotropy, 1.0F) : 1.0F;
    terrain_settings.ao_strength = m_settings.ao_strength;
    if (!m_terrain.initialize(*m_device, m_data, terrain_settings)) {
        g_log.error("terrain  : 渲染初始化失败");
        return false;
    }
    g_log.info("terrain  : 出生点 ({:.1f}, {:.1f}, {:.1f})，区块 {} 个", m_player.position.x, m_player.position.y,
               m_player.position.z, m_terrain_world.chunks().size());
    return true;
}

bool GameApp::initializeRenderersAndUi() {
    // 天空只是背景层：初始化失败就退回纯色清屏，不影响地形/交互。
    if (!m_sky.initialize(*m_device)) {
        g_log.warn("sky     : 天空初始化失败，退回纯色背景");
    }
    // 纯物品掉落物（猪排/木棍）用白贴图小立方体画，初始化失败只是看不见掉落物。
    if (!m_item_renderer.initialize(*m_device)) {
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
        if (!m_pig_renderer.initialize(*m_device, *m_pig_model, mc::assetPath("textures/entity/pig_temperature.png"))) {
            g_log.warn("pig     : 模型渲染器初始化失败");
        } else {
            g_log.info("pig     : {} 条动画通道（{} 秒循环），AI 在 PigWorld", m_pig_animation.channels.size(),
                       m_pig_animation.duration);
        }
    }
    // 远景 LOD：图集在 TerrainView 里，初始化顺序必须排在其后。
    if (!m_lod_renderer.initialize(*m_device, m_data, m_world_seed, m_terrain.atlasTexture())) {
        g_log.warn("lod     : 初始化失败，远景 LOD 关闭");
    } else {
        g_log.info("lod     : 远景 LOD 就绪（单元 {} 区块，采样 {} 级）", game::world::kLodUnitCells,
                   game::world::lodLevelCount(std::max(m_state.render_distance, 1), 64));
    }
    // 远端玩家：盒子皮肤 + 模型管线，与猪共用 model 着色器。
    if (!m_player_renderer.initialize(*m_device, mc::assetPath("textures/entity/player.png"))) {
        g_log.warn("player  : 玩家皮肤渲染初始化失败，远端玩家不显示");
    }

    // 设置里存过语言就沿用；没存过就用数据层挑的默认（通常是系统语言）。
    if (!m_settings.language.empty() && !m_data.SetLanguage(m_settings.language)) {
        g_log.warn("settings: unknown language '{}', using '{}'", m_settings.language, m_data.Language());
    }
    // ---- ImGui ----
    // 用资产里的轮廓字体，别用 ImGui 自带的 13px 点阵字体——后者放大成标题会发虚。
    (void)mc::imgui::init(*m_window, mc::imgui::Config{
                                         .font_size = 16.0F,
                                         .font_path = mc::assetPath("fonts/unifont-18.0.01.otf"),
                                     });
    (void)m_ui.initialize(*m_device, m_device->info().backend == mc::Backend::Vulkan ? mc::Backend::Vulkan
                                                                                     : mc::Backend::OpenGL);

    // 进游戏内就把光标锁进窗口：第一人称视角靠相对位移，光标不锁的话
    // 会贴着屏幕边缘、而且一点击就点到别的窗口上。退回菜单时再放开。
    if (m_state.state == game::ui::GameState::Playing) {
        m_window->setRelativeMouse(true);
    }

    // Frame 必须跨帧存活：设置面板直接改 frame.render / frame.window。
    m_frame.width = m_device->frameWidth();
    m_frame.height = m_device->frameHeight();
    m_frame.render.fov = m_settings.fov;
    m_frame.render.m_aoStrength = m_settings.ao_strength;
    m_frame.render.mipmapLevels = m_settings.mipmap_levels;
    m_frame.render.enableAnisotropic = m_settings.anisotropic;
    m_frame.render.maxAnisotropy = m_settings.max_anisotropy;
    m_frame.window.vsync = m_settings.vsync;
    m_frame.window.fullscreen = m_settings.fullscreen;
    m_frame.window.apitype = static_cast<game::ui::RenderApi>(m_settings.api);
    m_frame.icon_sheet = buildBlockIconSheet(m_data, m_frame.icon_columns, m_frame.icon_rows);
    g_log.info("ui      : 物品图标 {}×{} 格", m_frame.icon_columns * 16, m_frame.icon_rows * 16);

    // ---- 动作 ----
    m_actions.refresh_worlds = [this]() { m_state.saved_worlds = scanWorlds(); };
    m_actions.set_language = [this](std::string_view code) -> bool {
        if (!m_data.SetLanguage(code)) {
            return false;
        }
        m_state.language = m_data.Language();
        // 立刻落盘：语言是"下次启动要沿用"的设置，不该等玩家点保存。
        if (m_actions.save_settings) {
            m_actions.save_settings();
        }
        return true;
    };
    m_actions.create_world = [](std::string_view name, std::string_view seed) -> std::string {
        return createWorld(name, seed);
    };
    m_actions.delete_world = [](std::string_view id) -> bool { return deleteWorld(id); };
    m_actions.play_world = [this](std::string_view id) -> bool {
        // 真正切换要清区块、重建网格，只能在帧边界做；这里只校验并登记。
        if (!loadWorldMeta(id).has_value()) {
            m_state.status_text = "world not found: " + std::string(id);
            return false;
        }
        m_pending_world_id = std::string(id);
        return true;
    };
    m_actions.connect = [this](std::string_view host, std::uint16_t port) -> bool {
        auto welcome = m_net_client.connect(host, port, m_options.player_name);
        if (!welcome) {
            m_state.status_text = mc::errorText(welcome.error());
            g_log.warn("net     : {}", m_state.status_text);
            return false;
        }
        const std::string id = createNetworkWorld(welcome->seed, welcome->spawn_x, welcome->spawn_z);
        if (id.empty()) {
            m_state.status_text = "failed to stage network world";
            m_net_client.close();
            return false;
        }
        m_local_player_id = welcome->player_id;
        m_remote_players.clear();
        m_remote_pigs.clear();
        m_announced_pigs.clear();
        m_pending_world_id = id;
        g_log.info("net     : 已连接 {}:{}（id {}，种子 {}），准备进入 {}", host, port, m_local_player_id, welcome->seed,
                   id);
        return true;
    };
    m_actions.enter_game = [this]() { m_state.state = game::ui::GameState::Playing; };
    m_actions.back_to_menu = [this]() {
        // 联机时回菜单等同断开：服务器那边会收到 PlayerLeft。
        m_net_client.close();
        if (m_net_server != nullptr) {
            m_net_server->close();
            m_net_server.reset();
        }
        m_remote_players.clear();
        m_remote_pigs.clear();
        m_announced_pigs.clear();
        // 先落盘再回菜单：返回菜单后 UI 里的玩家状态会被清掉，晚了就没得存。
        if (m_world_active && !m_current_world_dir.empty()) {
            saveBlocks(m_current_world_dir, m_terrain_world);
            savePlayer(m_current_world_dir, m_player, m_state);
            touchWorld(m_current_world_dir);
            m_world_active = false;
        }
        m_entity_world.clear();
        m_state.ray_hit = decltype(m_state.ray_hit){};
        m_state.has_local_player = false;
        m_state.inventory.fill(mc::ItemStack{});
        m_state.held_item_stack = mc::ItemStack{};
        m_state.hotbar_index = 0;
        // 回菜单时把游戏内面板全部收掉，免得下次进世界带着暂停/背包状态。
        m_state.inventory_open = false;
        m_state.paused = false;
        m_state.return_to_menu_pending = false;
        m_state.state = game::ui::GameState::MainMenu;
        m_state.menu_open = false;
    };
    m_actions.save_settings = [this]() {
        Settings next;
        next.render_distance = m_state.render_distance;
        next.lod_render_distance = m_state.lod_render_distance;
        next.enable_lod = m_state.enable_lod;
        next.fov = m_frame.render.fov;
        next.ao_strength = m_frame.render.m_aoStrength;
        next.mipmap_levels = m_frame.render.mipmapLevels;
        next.anisotropic = m_frame.render.enableAnisotropic;
        next.max_anisotropy = m_frame.render.maxAnisotropy;
        next.vsync = m_frame.window.vsync;
        next.fullscreen = m_frame.window.fullscreen;
        next.api = static_cast<int>(m_frame.window.apitype);
        next.language = m_state.language;
        // 键位以 UI 列表为准（它已经包含默认值与用户改动）。
        for (const auto& [action, name] : m_state.key_bindings) {
            next.bindings[action] = name;
        }
        saveSettings(next);
    };
    m_actions.set_fullscreen = [this](bool fullscreen) {
        SDL_SetWindowFullscreen(m_window->nativeHandle(), fullscreen);
        m_applied_fullscreen = fullscreen;
    };
    m_actions.set_player_fly_mode = [this](bool enabled) { m_state.player_fly_mode = enabled; };
    return true;
}

bool GameApp::enterWorld(std::string_view id, const Radii& radii) {
    game::app::WorldSession session{*m_device,            m_data,
                                    m_state,              m_terrain,
                                    m_terrain_world,      m_lod_renderer,
                                    m_entity_world,       m_pig_world,
                                    m_palette,            m_net_client.connected(),
                                    m_options.model_animation, m_world_seed,
                                    m_current_world_id,   m_current_world_dir,
                                    m_world_active,       m_last_saved_revision,
                                    m_player};
    return game::app::enterWorld(session, id, radii);
}

void GameApp::saveAndShutdown() {
    if (m_world_active && !m_current_world_dir.empty()) {
        saveBlocks(m_current_world_dir, m_terrain_world);
        savePlayer(m_current_world_dir, m_player, m_state);
        touchWorld(m_current_world_dir);
        m_world_active = false;
    }
    m_net_client.close();
    if (m_net_server != nullptr) {
        m_net_server->close();
        m_net_server.reset();
    }
    if (m_device) {
        m_device->waitIdle();
    }
    m_sky.shutdown();
    m_lod_renderer.shutdown();
    m_player_renderer.shutdown();
    m_pig_renderer.shutdown();
    m_terrain.shutdown();
    m_item_renderer.shutdown();
    m_ui.shutdown();
    if (m_frame.icon_sheet != nullptr) {
        // 先注销再从 ImGui 的纹理表里摘掉，否则 imgui::shutdown 会访问已释放的表项。
        mc::imgui::unregisterUserTexture(m_frame.icon_sheet);
        IM_DELETE(m_frame.icon_sheet);
        m_frame.icon_sheet = nullptr;
    }
    mc::imgui::shutdown();
    mc::shutdown();
    m_running = false;
}

void GameApp::onEvent(const mc::Event& event) {
    switch (event.type) {
        case mc::Event::Type::Quit:
        case mc::Event::Type::WindowClosed:
            m_running = false;
            break;
        case mc::Event::Type::KeyPressed:
            handleKeyPressed(event.key, true, event.shift, event.ctrl, event.alt);
            break;
        case mc::Event::Type::KeyReleased:
            handleKeyPressed(event.key, false, event.shift, event.ctrl, event.alt);
            break;
        case mc::Event::Type::MouseMoved:
            handleMouseMoved(event.mouse_dx, event.mouse_dy);
            break;
        case mc::Event::Type::MouseWheel:
            if (m_window->relativeMouse() && event.wheel_y != 0.0F) {
                const int delta = event.wheel_y > 0.0F ? -1 : 1;
                m_state.hotbar_index = static_cast<std::uint8_t>(
                    (static_cast<int>(m_state.hotbar_index) + delta + game::ui::kHotbarSize) %
                    game::ui::kHotbarSize);
            }
            break;
        case mc::Event::Type::MouseButtonPressed:
            if (m_window->relativeMouse()) {
                handleMouseButton(event.button, true);
            }
            break;
        default:
            break;
    }
}

void GameApp::handleKeyPressed(mc::Key key, bool down, bool shift, bool ctrl, bool) {
    // 设置页正在等新键：吞掉这次按键，写进绑定列表并标记待保存。
    if (down && !m_state.rebinding_action.empty()) {
        if (key != mc::Key::Escape) {
            for (auto& [action, name] : m_state.key_bindings) {
                if (action == m_state.rebinding_action) {
                    name = keyName(key);
                    m_state.bindings_dirty = true;
                    m_state.apply_pending = true;
                    break;
                }
            }
        }
        m_state.rebinding_action.clear();
        return;
    }

    if (key == m_keys["MoveForward"]) { m_key_forward = down; return; }
    if (key == m_keys["MoveBack"]) { m_key_back = down; return; }
    if (key == m_keys["MoveLeft"]) { m_key_left = down; return; }
    if (key == m_keys["MoveRight"]) { m_key_right = down; return; }
    if (key == m_keys["Jump"]) { m_key_jump = down; return; }
    if (key == m_keys["Sneak"]) { m_key_crouch = down; return; }
    if (key == m_keys["Sprint"]) { m_key_sprint = down; return; }
    if (key == m_keys["ToggleFly"]) {
        if (down) {
            m_player.flying = !m_player.flying;
            m_player.velocity = glm::vec3(0.0F);
        }
        return;
    }
    if (key == m_keys["OpenBackpack"]) {
        if (down) {
            m_state.inventory_open = !m_state.inventory_open;
            m_state.paused = false;
        }
        return;
    }
    if (key == m_keys["Drop"]) {
        if (down) {
            m_request_drop = true;
            m_request_drop_all = shift || ctrl;
        }
        return;
    }

    switch (key) {
        case mc::Key::Num1:
        case mc::Key::Num2:
        case mc::Key::Num3:
        case mc::Key::Num4:
        case mc::Key::Num5:
        case mc::Key::Num6:
        case mc::Key::Num7:
        case mc::Key::Num8:
        case mc::Key::Num9:
            if (down) {
                m_state.hotbar_index =
                    static_cast<std::uint8_t>(static_cast<std::size_t>(key) - static_cast<std::size_t>(mc::Key::Num1));
                const mc::ItemStack& stack = m_state.inventory[static_cast<std::size_t>(m_state.hotbar_index)];
                g_log.info("选中快捷栏 {}：{}", static_cast<int>(m_state.hotbar_index) + 1,
                           stack.isEmpty() ? "（空）" : m_data.DisplayNameForItem(stack.type));
            }
            return;
        case mc::Key::Escape:
            if (down) {
                if (m_state.inventory_open) {
                    m_state.inventory_open = false;
                } else {
                    m_state.paused = !m_state.paused;
                }
            }
            return;
        case mc::Key::Tab:
            // Tab 开关在线玩家列表（联机时看名单，单机只有自己）。
            if (down) {
                m_show_player_list = !m_show_player_list;
            }
            return;
        case mc::Key::F3:
            if (down) {
                m_state.show_debug = !m_state.show_debug;
            }
            return;
        case mc::Key::F11:
            if (down) {
                const bool fullscreen = (SDL_GetWindowFlags(m_window->nativeHandle()) & SDL_WINDOW_FULLSCREEN) != 0;
                SDL_SetWindowFullscreen(m_window->nativeHandle(), !fullscreen);
                m_frame.window.fullscreen = !fullscreen;
                m_applied_fullscreen = !fullscreen;
            }
            return;
        default:
            return;
    }
}

void GameApp::handleMouseMoved(float dx, float dy) {
    if (m_state.paused || m_state.inventory_open) {
        return;
    }
    m_player_input.look_dx += dx;
    m_player_input.look_dy += dy;
}

void GameApp::handleMouseButton(mc::MouseButton button, bool pressed) {
    if (!pressed) {
        return;
    }
    if (button == mc::MouseButton::Left) {
        m_request_break = true;
    } else if (button == mc::MouseButton::Right) {
        m_request_place = true;
    }
}

void GameApp::updateWorldSwitching() {
    // 游戏内"保存并退出"按钮只置了标志（Ui 不直接回调），在这里统一收口：
    // 先写盘再切状态，避免菜单页把玩家数据清掉之后才去存。
    if (m_state.return_to_menu_pending) {
        m_state.return_to_menu_pending = false;
        m_actions.back_to_menu();
    }
    // 菜单里点了"进入世界"：在帧边界一次换完。清区块 + 重建网格要等上一帧
    // 提交完（waitIdle），否则被释放的顶点缓冲可能还挂在 in-flight 命令里。
    if (!m_pending_world_id.empty()) {
        if (m_world_active && !m_current_world_dir.empty()) {
            saveBlocks(m_current_world_dir, m_terrain_world);
            savePlayer(m_current_world_dir, m_player, m_state);
            touchWorld(m_current_world_dir);
        }
        const std::string next = m_pending_world_id;
        m_pending_world_id.clear();
        m_device->waitIdle();
        if (!enterWorld(next, makeRadii(m_options, m_state.render_distance))) {
            // 打开失败就退回菜单，别让玩家停在"点了没反应"。
            m_state.state = game::ui::GameState::MainMenu;
            m_state.status_text = "failed to open world: " + next;
        }
    }
}

void GameApp::applyPendingSettings() {
    if (m_pending_quality) {
        m_pending_quality = false;
        // AO 只改 push constant；mipmap/各向异性要重建图集纹理（16px 图集最多 5 级）。
        m_terrain.setAoStrength(m_frame.render.m_aoStrength);
        const auto quality_mips =
            static_cast<std::uint32_t>(std::clamp(m_frame.render.mipmapLevels, 0, 4)) + 1U;
        const float quality_aniso =
            m_frame.render.enableAnisotropic ? std::max(m_frame.render.maxAnisotropy, 1.0F) : 1.0F;
        if (!m_terrain.setAtlasSampling(*m_device, quality_mips, quality_aniso)) {
            g_log.warn("terrain  : 图集采样重建失败（mip {}，各向异性 {}×）", quality_mips, quality_aniso);
        }
    }
    if (m_pending_vsync) {
        const bool want = *m_pending_vsync;
        m_pending_vsync.reset();
        if (m_device->setVsync(want)) {
            m_applied_vsync = want;
            g_log.info("vsync   : 运行时切换为 {}", want ? "on" : "off");
        } else {
            g_log.warn("vsync   : 运行时切换失败，保持 {}", m_applied_vsync ? "on" : "off");
            m_frame.window.vsync = m_applied_vsync;
        }
    }
}

void GameApp::applyDebugOptions() {
    // 读帧号而不是按键：headless 下没有人能按键，调试链路必须能被脚本驱动。
    if (m_options.dig && m_options.headless && m_frame_index == 2U) {
        // 低头 83°，一定打脚下方块。
        m_player.pitch = -1.45F;
        m_request_break = true;
    }
    if (m_options.place_test && m_options.headless && m_frame_index == 3U) {
        // 挖完那一格正好是玩家脚下的空间，直接放回去会被"不能塞进自己"挡住；
        // 先把玩家抬高一格，再照脚下放，才能验到放置链路本身。
        m_player.position.y += 1.0F;
        m_player.velocity.y = 0.0F;
        m_player.pitch = -1.45F;
        m_request_place = true;
    }
    if (m_options.drop_test && m_options.headless && m_frame_index == 2U) {
        // 模拟按 Q 丢出整组物品。稍微低头，让飞行中的方块落在视野中段，
        // 截图能同时看到轨迹与落地后的样子。
        m_player.pitch = -0.35F;
        m_request_drop = true;
        m_request_drop_all = true;
    }
}

}  // namespace game::app
