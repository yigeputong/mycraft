// GameApp 的生命周期：创建（初始化各子系统）与收尾（存档、释放 GPU 资源）。
#include <MyCraft/platform.hpp>
#include <SDL3/SDL_video.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <imgui.h>
#include <utility>

#include "game/app/GameApp.hpp"
#include "game/app/IconSheet.h"
#include "game/app/Pigs.h"
#include "game/app/WorldSession.h"
#include "game/app/WorldStore.h"
#include "game/world/Raycast.h"
#include "game/world/Sky.h"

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
        .graphics_api = m_options.use_vulkan ? mc::WindowDesc::GraphicsApi::Auto : mc::WindowDesc::GraphicsApi::OpenGL,
    });
    if (!m_window->valid()) {
        g_log.error("window creation failed");
        return false;
    }
    // 帧循环靠 onEvent 收到 WindowClosed/Quit 才退出；不注册的话点窗口 X 没人接，
    // 游戏内的键盘、鼠标输入也同样到不了 onEvent。
    m_window->setEventHandler([this](const mc::Event& event) {
        onEvent(event);
        return true;
    });
    // 启动全屏：headless 下跳过，否则截图的窗口会占满桌面。
    if (m_settings.fullscreen && !m_options.headless) {
        SDL_SetWindowFullscreen(m_window->nativeHandle(), true);
    }

    const mc::Backend backend = m_options.use_vulkan ? mc::Backend::Vulkan : mc::Backend::OpenGL;
    auto device_result = mc::createDevice(
        backend, mc::DeviceDesc{.window = m_window.get(), .debug = m_options.rhi_debug, .vsync = m_settings.vsync});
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
    m_state.menu_open = m_options.start_paused;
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
            m_net_server->start("0.0.0.0", m_options.net_port, m_world_seed, m_options.player_name, m_player.position.x,
                                m_player.position.y, m_player.position.z);
        if (!started) {
            g_log.error("net     : {}", mc::errorText(started.error()));
            return false;
        }
        g_log.info("net     : 监听 0.0.0.0:{}（种子 {}，出生点 {:.1f},{:.1f},{:.1f}）", m_options.net_port,
                   m_world_seed, m_player.position.x, m_player.position.y, m_player.position.z);
    }
    // 只是把世界"选进菜单"（没带 --play）不算玩过，退出时不要凭空写档案。
    if (m_state.state != game::ui::GameState::Playing) {
        m_world_active = false;
    }

    game::world::TerrainViewSettings terrain_settings;
    // mipmap_levels 存的是"额外级数"（0..4），图集是 16px，所以总级数 = +1；各向异性关闭时按 1 倍。
    terrain_settings.mipmap_levels = static_cast<std::uint32_t>(std::clamp(m_settings.mipmap_levels, 0, 4)) + 1U;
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
    (void)m_ui.initialize(*m_device,
                          m_device->info().backend == mc::Backend::Vulkan ? mc::Backend::Vulkan : mc::Backend::OpenGL);

    // 进游戏内就把光标锁进窗口：第一人称视角靠相对位移，光标不锁的话
    // 会贴着屏幕边缘、而且一点击就点到别的窗口上。退回菜单时再放开。
    if (m_state.state == game::ui::GameState::Playing) {
        m_window->setRelativeMouse(true);
    }

    // Frame 必须跨帧存活：设置面板直接改 frame.render / frame.window。
    m_frame.width = static_cast<int>(m_device->frameWidth());
    m_frame.height = static_cast<int>(m_device->frameHeight());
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
            return false;
        }
        m_local_player_id = welcome->player_id;
        m_remote_players.clear();
        m_remote_pigs.clear();
        m_announced_pigs.clear();
        m_pending_world_id = id;
        g_log.info("net     : 已连接 {}:{}（id {}，种子 {}），准备进入 {}", host, port, m_local_player_id,
                   welcome->seed, id);
        return true;
    };
    m_actions.enter_game = [this]() { m_state.state = game::ui::GameState::Playing; };
    m_actions.back_to_menu = [this]() {
        // 联机时回菜单等同断开：服务器那边会收到 PlayerLeft。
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
    game::app::WorldSession session{*m_device,
                                    m_data,
                                    m_state,
                                    m_terrain,
                                    m_terrain_world,
                                    m_lod_renderer,
                                    m_entity_world,
                                    m_pig_world,
                                    m_palette,
                                    m_net_client.connected(),
                                    m_options.model_animation,
                                    m_world_seed,
                                    m_current_world_id,
                                    m_current_world_dir,
                                    m_world_active,
                                    m_last_saved_revision,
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
    if (m_net_server != nullptr) {
        m_net_server->close();
        m_net_server.reset();
    }
    // 顺序很重要：先让 GPU 空转、再逐个归还资源，最后才拆设备/窗口。
    // 之前把设备释放留到 GameApp 析构（main 返回之后），在 Linux/Mesa 上
    // 会和 SDL 关闭竞态，退出时段错误（Windows 上侥幸没炸）。
    if (m_device) {
        m_device->waitIdle();
    }
    m_sky.shutdown();
    m_lod_renderer.shutdown();
    m_player_renderer.shutdown();
    m_pig_renderer.shutdown();
    m_terrain.shutdown();
    m_item_renderer.shutdown();
    // ImGui 渲染器持有字体图集等 GPU 资源，必须在设备还活着时先释放。
    m_ui.shutdown();
    if (m_frame.icon_sheet != nullptr) {
        // 先注销再从 ImGui 的纹理表里摘掉，否则 imgui::shutdown 会访问已释放的表项。
        mc::imgui::unregisterUserTexture(m_frame.icon_sheet);
        IM_DELETE(m_frame.icon_sheet);
        m_frame.icon_sheet = nullptr;
    }
    mc::imgui::shutdown();
    // 区块工作线程必须在设备/窗口之前停掉，避免它在退出过程中还在读世界。
    m_terrain_world.reset();
    if (m_device) {
        m_device->waitIdle();
        m_device.reset();
    }
    m_window.reset();
    mc::shutdown();
    m_running = false;
}

void GameApp::pollEvents() {
    // 引擎会把翻译后的事件分发给注册的处理器（见 initializeWindowAndDevice）。
    mc::pollEvents();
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
                    (static_cast<int>(m_state.hotbar_index) + delta + game::ui::kHotbarSize) % game::ui::kHotbarSize);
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

    if (key == m_keys["MoveForward"]) {
        m_key_forward = down;
        return;
    }
    if (key == m_keys["MoveBack"]) {
        m_key_back = down;
        return;
    }
    if (key == m_keys["MoveLeft"]) {
        m_key_left = down;
        return;
    }
    if (key == m_keys["MoveRight"]) {
        m_key_right = down;
        return;
    }
    if (key == m_keys["Jump"]) {
        m_key_jump = down;
        return;
    }
    if (key == m_keys["Sneak"]) {
        m_key_crouch = down;
        return;
    }
    if (key == m_keys["Sprint"]) {
        m_key_sprint = down;
        return;
    }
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
            m_state.menu_open = false;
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
                } else if (m_state.state == game::ui::GameState::Playing) {
                    m_state.menu_open = !m_state.menu_open;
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
    if (m_state.menu_open || m_state.inventory_open) {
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
        const auto quality_mips = static_cast<std::uint32_t>(std::clamp(m_frame.render.mipmapLevels, 0, 4)) + 1U;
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

namespace {
// 交互距离：手能摸到多远。比旧客户端略短，避免"隔着两格点掉方块"。
constexpr float kReachDistance = 6.0F;
// 远端玩家插值的固定时长：网络 20Hz，用 0.1 秒追平。
constexpr float kRemoteInterpSeconds = 0.1F;
// 猪的状态按 10Hz 广播：位置变化缓慢，20Hz 会白占带宽。
constexpr float kPigStateIntervalSeconds = 0.1F;
}  // namespace

void GameApp::update(float seconds) {
    (void)seconds;
    // 以时钟实测值为准：main 传进来的 deltaTime() 是上一帧结果，第一帧会是 0。
    const float measured = static_cast<float>(m_clock.tick());
    m_frame.width = static_cast<int>(m_device->frameWidth());
    m_frame.height = static_cast<int>(m_device->frameHeight());
    m_state.fps = measured > 0.0F ? static_cast<float>(1.0 / measured) : 0.0F;
    m_state.frame_ms = measured * 1000.0F;
    // 卡顿一帧就把人埋进地里：dt 截断到 100ms，和物理步长无关，但足够稳。
    const float dt = static_cast<float>(std::min(measured, 0.1F));
    m_delta_seconds = dt;
    m_animation_time_seconds += dt;
    // 昼夜循环推进：与水面秒表分开走，--time 和 --tod 互不影响。
    m_time_of_day = game::world::advanceTimeOfDay(m_time_of_day, dt);
    m_state.time_of_day = m_time_of_day;

    // 设置面板的视距滑块随时可能变：可见半径与流式半径每帧重算一次。
    m_radii = makeRadii(m_options, m_state.render_distance);
    updateWorldSwitching();
    applyDebugOptions();

    m_playing = m_state.state == game::ui::GameState::Playing;
    // 暂停或开背包时把鼠标还给系统：点按钮、拖物品都要真的光标。
    m_accepts_input = m_playing && !m_state.menu_open && !m_state.inventory_open;
    if (m_accepts_input != m_window->relativeMouse()) {
        m_window->setRelativeMouse(m_accepts_input);
    }

    updatePlayer(dt);
    updateTerrain(dt);
    updateInteraction();
    updateEntities(dt);
    syncNetwork(dt);
    ++m_frame_index;

    // 帧数上限：--frames 优先，否则 headless 默认 8 帧（截图帧更晚就等到它）。
    if (m_options.headless) {
        const std::uint32_t limit =
            m_options.frames != 0U
                ? m_options.frames
                : (m_options.screenshot.empty() ? 8U : std::max<std::uint32_t>(8U, m_options.screenshot_frame + 1U));
        if (m_frame_index >= limit) {
            m_running = false;
        }
    }
}

void GameApp::updatePlayer(float dt) {
    if (m_options.spin_degrees != 0.0F) {
        m_player.yaw += glm::radians(m_options.spin_degrees) * dt * 60.0F;
    }
    m_player_input.forward = m_key_forward || (m_options.walk && m_options.headless);
    m_player_input.back = m_key_back;
    m_player_input.left = m_key_left;
    m_player_input.right = m_key_right;
    m_player_input.jump = m_key_jump;
    // 飞行时 Shift 就是"下降"（MC 创造模式的习惯），步行时它是疾跑。
    m_player_input.crouch = m_key_crouch || (m_player.flying && m_key_sprint);
    m_player_input.sprint = m_key_sprint && !m_player.flying;

    if (!m_terrain_world.ready()) {
        return;
    }
    // 暂停或开背包时冻结玩家（否则暂停着还会被重力往下拽），但流式加载照旧，
    // 这样恢复时脚下方块已经就位。点击请求也要丢，不能在恢复后补放。
    if (m_accepts_input) {
        game::player::update(m_player, m_player_input, dt, m_terrain_world);
    }
    m_player_input.look_dx = 0.0F;
    m_player_input.look_dy = 0.0F;

    m_player_chunk_x = game::world::worldToChunk(static_cast<int>(std::floor(m_player.position.x)), game::CHUNK_SIZE_X);
    m_player_chunk_z = game::world::worldToChunk(static_cast<int>(std::floor(m_player.position.z)), game::CHUNK_SIZE_Z);

    m_state.player_position = m_player.position;
    m_state.player_yaw = m_player.yaw;
    m_state.player_pitch = m_player.pitch;
    m_state.has_local_player = true;
}

void GameApp::updateTerrain(float dt) {
    if (!m_terrain_world.ready()) {
        return;
    }
    m_terrain_world.ensureAround(m_player_chunk_x, m_player_chunk_z, m_radii.stream);
    // 先补新的、再扔旧的：反过来的话，重建网格的那一帧相邻区块会读到空气。
    m_terrain_world.trim(m_player_chunk_x, m_player_chunk_z, m_radii.stream + 1);
    // 后台生成的结果在这里并入：套覆盖层、算光照、接边界光，然后交给 sync 建网格。
    const std::uint64_t stream_begin = mc::nowNanoseconds();
    m_terrain_world.pumpGeneration();
    const double stream_ms = static_cast<double>(mc::nowNanoseconds() - stream_begin) / 1.0e6;
    m_stream_stats.ms_sum += stream_ms;
    m_stream_stats.ms_max = std::max(m_stream_stats.ms_max, static_cast<float>(stream_ms));
    ++m_stream_stats.frames;
    // 远景 LOD 在主线程按帧预算补单元；关掉开关时传 0（已建好的保留，不主动删）。
    if (m_lod_renderer.ready()) {
        const int lod_distance =
            m_state.enable_lod ? std::clamp(m_state.lod_render_distance, std::max(m_radii.view, 1), 64) : 0;
        m_lod_renderer.update(*m_device, m_player.position, m_radii.view, lod_distance);
    }
    // 流式半径与可视半径分开之后，这两个数字不再相等，值得在启动日志里留痕。
    if (m_radii.view != m_last_view_radius || m_radii.stream != m_last_stream_radius) {
        m_last_view_radius = m_radii.view;
        m_last_stream_radius = m_radii.stream;
        g_log.info("view    : 可见 {} 区块 / 流式 {} 区块（内存 {} 块；设置请求 {}）", m_radii.view, m_radii.stream,
                   m_terrain_world.chunks().size(), m_state.render_distance);
    }
    m_terrain.sync(*m_device, m_terrain_world);
    m_terrain_world.clearDirty();
    m_state.world_chunk_count = static_cast<int>(m_terrain_world.chunks().size());

    // 自动落盘：挖/放很密集，每帧写盘会拖慢；只在有改动且满 10 秒时写一次。
    m_autosave_timer += dt;
    if (m_autosave_timer >= 10.0F && m_world_active && !m_current_world_dir.empty() &&
        m_terrain_world.revision() != m_last_saved_revision) {
        m_autosave_timer = 0.0F;
        saveBlocks(m_current_world_dir, m_terrain_world);
        m_last_saved_revision = m_terrain_world.revision();
    }
}

void GameApp::updateInteraction() {
    if (!m_terrain_world.ready()) {
        return;
    }
    if (!m_accepts_input) {
        m_request_break = false;
        m_request_place = false;
        m_request_drop = false;
        m_request_drop_all = false;
    }
    if (m_request_break || m_request_place) {
        const glm::vec3 origin = game::player::eye(m_player);
        const glm::vec3 direction = game::player::forward(m_player);

        // 左键优先打猪：沿视线对每只猪做 AABB（0.9 高、0.45 半宽）slab 测试。
        // 命中就消耗这次左键，不再往下走挖方块。
        if (m_request_break) {
            std::optional<std::size_t> pig_target;
            float best_t = kReachDistance;
            const auto& pigs = m_pig_world.pigs();
            for (std::size_t i = 0; i < pigs.size(); ++i) {
                const glm::vec3 box_min = pigs[i].position + glm::vec3(-0.45F, 0.0F, -0.45F);
                const glm::vec3 box_max = pigs[i].position + glm::vec3(0.45F, 0.9F, 0.45F);
                float t_near = 0.0F;
                float t_far = kReachDistance;
                bool ok = true;
                for (int axis = 0; axis < 3 && ok; ++axis) {
                    if (std::abs(direction[axis]) < 1.0e-6F) {
                        ok = origin[axis] >= box_min[axis] && origin[axis] <= box_max[axis];
                        continue;
                    }
                    const float inv = 1.0F / direction[axis];
                    float t1 = (box_min[axis] - origin[axis]) * inv;
                    float t2 = (box_max[axis] - origin[axis]) * inv;
                    if (t1 > t2) {
                        const float tmp = t1;
                        t1 = t2;
                        t2 = tmp;
                    }
                    t_near = std::max(t_near, t1);
                    t_far = std::min(t_far, t2);
                    ok = t_near <= t_far;
                }
                if (ok && t_near < best_t) {
                    best_t = t_near;
                    pig_target = i;
                }
            }
            if (pig_target.has_value()) {
                m_hand_swing = 1.0F;
                const glm::vec3 pig_center = m_pig_world.pigs()[*pig_target].position + glm::vec3(0.0F, 0.45F, 0.0F);
                damagePig(*pig_target, pig_center - origin);
                m_request_break = false;
            }
        }
        const game::world::RayHit hit = game::world::raycastBlocks(m_terrain_world, origin, direction, kReachDistance);
        if (!hit.hit) {
            g_log.info("射线未命中（eye {:.2f},{:.2f},{:.2f} dir {:.2f},{:.2f},{:.2f}）", origin.x, origin.y, origin.z,
                       direction.x, direction.y, direction.z);
        }
        // 有目标就挥一下手（旧客户端也是点左/右键才有动作）。
        if (m_request_break || m_request_place) {
            m_hand_swing = 1.0F;
        }
        if (hit.hit) {
            if (m_request_break) {
                const mc::BlockId broken = m_terrain_world.blockAt(hit.block.x, hit.block.y, hit.block.z);
                if (m_net_client.connected()) {
                    // 客户端不直接改世界：等 host 的 BlockEdit 回显后再写。
                    m_net_client.requestEdit(game::net::EditAction::Break, hit.block.x, hit.block.y, hit.block.z,
                                             mc::AIR_ID);
                    g_log.info("挖掉请求 ({}, {}, {})", hit.block.x, hit.block.y, hit.block.z);
                } else if (broken != mc::AIR_ID) {
                    g_log.info("挖掉 ({}, {}, {})", hit.block.x, hit.block.y, hit.block.z);
                    m_terrain_world.setBlock(hit.block.x, hit.block.y, hit.block.z, mc::AIR_ID);
                    recordBlockEdit(hit.block.x, hit.block.y, hit.block.z, mc::AIR_ID, false);
                    // 掉落物：方块对应的物品掉在原地。底心放在方块上表面，
                    // 物品自己会先弹一下再落定。联机时只有 host 生成掉落物
                    // （客户端没有权威状态，生成出来也无法同步）。
                    const mc::ItemId dropped = m_data.GetItemForBlock(broken);
                    if (dropped != mc::NO_ITEM) {
                        const mc::ItemStack stack = mc::MakeItemStack(m_data, dropped, 1);
                        const glm::vec3 at = glm::vec3(hit.block) + glm::vec3(0.5F, 0.0F, 0.5F);
                        const std::uint16_t item_id = m_entity_world.spawnItem(at, stack);
                        // host 生成掉落物后广播：客户端只镜像，不自己生成。
                        if (item_id != 0U) {
                            const auto payload = game::net::encodeItemSpawn(item_id, at.x, at.y, at.z, stack.type,
                                                                            static_cast<std::uint16_t>(stack.count));
                            broadcast(payload);
                        }
                        g_log.info("dropped : {}（场上 {} 件掉落物）", m_data.DisplayNameForItem(dropped),
                                   m_entity_world.items().size());
                    }
                }
            } else {
                const glm::ivec3 target = hit.block + hit.normal;
                // 放置的内容来自快捷栏那一格：物品的 placeBlock 才是方块 id。
                // 这样数字键/滚轮/点快捷栏/背包拖拽最终都走同一个来源。
                const mc::ItemStack& stack = m_state.inventory[static_cast<std::size_t>(m_state.hotbar_index)];
                const mc::BlockId place_id = stack.isEmpty() ? mc::AIR_ID : m_data.GetItem(stack.type).placeBlock;
                // 不能把方块放进自己身体里。
                const bool blocked = game::player::overlapsBlock(m_player, target);
                if (place_id != mc::AIR_ID && !blocked &&
                    m_terrain_world.blockAt(target.x, target.y, target.z) == mc::AIR_ID) {
                    g_log.info("放置 ({}, {}, {})，方块 {}", target.x, target.y, target.z,
                               m_data.DisplayNameForItem(stack.type));
                    if (m_net_client.connected()) {
                        m_net_client.requestEdit(game::net::EditAction::Place, target.x, target.y, target.z, place_id);
                    } else {
                        m_terrain_world.setBlock(target.x, target.y, target.z, place_id);
                        recordBlockEdit(target.x, target.y, target.z, place_id, false);
                    }
                } else if (place_id == mc::AIR_ID) {
                    g_log.info("放置失败：快捷栏 {} 不是可放置的方块", static_cast<int>(m_state.hotbar_index) + 1);
                } else {
                    g_log.info("放置失败：{}", blocked ? "会和玩家重叠" : "目标格不是空气");
                }
            }
        }
        m_request_break = false;
        m_request_place = false;
    }

    // Q 丢出物品：从眼睛位置沿视线方向抛出，带一点上抛初速，
    // 这样物品不会贴着脚边卡住。数量按 Shift/Ctrl 决定。
    if (m_request_drop) {
        m_request_drop = false;
        mc::ItemStack& held = m_state.inventory[static_cast<std::size_t>(m_state.hotbar_index)];
        if (!held.isEmpty()) {
            const int drop_count = m_request_drop_all ? held.count : 1;
            mc::ItemStack dropped = held;
            dropped.count = std::min(drop_count, held.count);
            held.count -= dropped.count;
            if (held.count <= 0) {
                held = mc::ItemStack{};
            }
            const glm::vec3 spawn = game::player::eye(m_player) + game::player::forward(m_player) * 0.4F;
            const glm::vec3 forward_speed = game::player::forward(m_player) * 4.0F;
            if (m_net_client.connected()) {
                // 客户端不持权威实体：请求 host 生成，等 ItemSpawn 回来再镜像。
                m_net_client.requestDrop(spawn.x, spawn.y, spawn.z, forward_speed.x, forward_speed.y + 1.5F,
                                         forward_speed.z, dropped.type, static_cast<std::uint16_t>(dropped.count));
                g_log.info("丢掉请求 : {} ×{}", m_data.DisplayNameForItem(dropped.type), dropped.count);
            } else {
                const std::uint16_t item_id =
                    m_entity_world.spawnItem(spawn, dropped, forward_speed + glm::vec3(0.0F, 1.5F, 0.0F));
                if (item_id != 0U) {
                    const auto payload = game::net::encodeItemSpawn(item_id, spawn.x, spawn.y, spawn.z, dropped.type,
                                                                    static_cast<std::uint16_t>(dropped.count));
                    broadcast(payload);
                }
                g_log.info("丢掉 : {} ×{}（快捷栏 {}，剩 {} 件掉落物）", m_data.DisplayNameForItem(dropped.type),
                           dropped.count, static_cast<int>(m_state.hotbar_index) + 1, m_entity_world.items().size());
            }
        }
        m_request_drop_all = false;
    }
}

void GameApp::broadcast(std::span<const std::byte> payload) {
    if (m_net_server != nullptr && m_net_server->running()) {
        m_net_server->broadcast(payload);
    }
}

void GameApp::recordBlockEdit(int x, int y, int z, mc::BlockId id, bool local_only) {
    if (local_only) {
        return;
    }
    const auto payload = game::net::encodeBlockEdit(x, y, z, id);
    broadcast(payload);
}

bool GameApp::damagePig(std::size_t index, glm::vec3 direction) {
    if (index >= m_pig_world.pigs().size()) {
        return false;
    }
    const std::uint16_t net_id = m_pig_world.pigs()[index].net_id;
    const bool died = m_pig_world.hit(index, direction);
    if (!died) {
        g_log.info("猪受击：剩 {} 血，闪红 {:.2f}s", m_pig_world.pigs()[index].health,
                   m_pig_world.pigs()[index].flash_seconds);
        return false;
    }
    const glm::vec3 center = m_pig_world.pigs()[index].position + glm::vec3(0.0F, 0.45F, 0.0F);
    if (net_id != 0U) {
        const auto payload = game::net::encodePigDespawn(net_id);
        broadcast(payload);
        m_announced_pigs.erase(net_id);
    }
    const mc::ItemDefinition* pork_def = m_data.FindItem("mycraft:porkchop");
    if (pork_def != nullptr) {
        const mc::ItemId pork = pork_def->id;
        const std::uint16_t item_id = m_entity_world.spawnItem(center, mc::MakeItemStack(m_data, pork, 1));
        if (item_id != 0U) {
            const auto payload = game::net::encodeItemSpawn(item_id, center.x, center.y, center.z, pork, 1);
            broadcast(payload);
        }
    }
    m_pig_world.erase(index);
    g_log.info("猪被击杀：掉落 Porkchop（场上 {} 件掉落物）", m_entity_world.items().size());
    return true;
}

void GameApp::updateEntities(float dt) {
    if (!m_terrain_world.ready()) {
        return;
    }
    // 掉落物：先推进物理，再从眼睛位置拾取。放在 sync 之后，
    // 这样本帧刚挖出来的掉落物第一帧就会往下落。
    m_entity_world.update(dt, m_terrain_world);
    // 猪也一样：物理与 AI 都依赖已就绪的区块，放在 clearDirty 之后。
    m_pig_world.update(dt, m_terrain_world);

    // host 的猪要先广播"出现"，之后才轮得到状态；客户端不发。
    if (m_net_server != nullptr && m_net_server->running()) {
        for (game::entity::PigWorld::Pig& pig : m_pig_world.pigsMutable()) {
            if (pig.net_id == 0U) {
                pig.net_id = m_next_pig_id++;
            }
            if (m_announced_pigs.insert(pig.net_id).second) {
                const auto payload = game::net::encodePigSpawn(pig.net_id, pig.position.x, pig.position.y,
                                                               pig.position.z, pig.yaw_degrees);
                m_net_server->broadcast(payload);
                g_log.info("猪      : 同步 id {}（场上 {} 只）", pig.net_id, m_pig_world.pigs().size());
            }
        }
    }

    // --hit-pig：等 AI 跑两帧（位置稳定）后一次性结算 N 下，方便截图看闪红与掉落。
    if (m_options.hit_pig > 0 && m_frame_index == 2U) {
        for (int i = 0; i < m_options.hit_pig && !m_pig_world.pigs().empty(); ++i) {
            damagePig(0, glm::vec3(0.0F, 0.0F, 1.0F));
        }
    }

    // --spawn-item：在玩家侧边生成一件物品并广播（仅 host/单机，客户端没有实体权威）。
    if (!m_options.spawn_item.empty() && !m_net_client.connected() && m_frame_index == 2U) {
        if (const mc::ItemDefinition* def = m_data.FindItem(m_options.spawn_item)) {
            const glm::vec3 at = m_player.position + glm::vec3(3.0F, 1.0F, 0.0F);
            const mc::ItemStack stack = mc::MakeItemStack(m_data, def->id, 1);
            const std::uint16_t id = m_entity_world.spawnItem(at, stack);
            if (id != 0U) {
                const auto payload = game::net::encodeItemSpawn(id, at.x, at.y, at.z, stack.type,
                                                                static_cast<std::uint16_t>(stack.count));
                broadcast(payload);
            }
            g_log.info("spawn   : {} ×1（id {}，场上 {} 件）", m_data.DisplayNameForItem(def->id), id,
                       m_entity_world.items().size());
        } else {
            g_log.warn("spawn   : 找不到物品 {}", m_options.spawn_item);
        }
    }

    const glm::vec3 eye = game::player::eye(m_player);
    if (m_net_client.connected()) {
        // 客户端不自己拾取：发请求，等 host 判定后回 ItemTaken 再入包。
        for (const game::entity::DroppedItem& item : m_entity_world.items()) {
            if (item.age < game::entity::EntityWorld::kPickupDelay) {
                continue;
            }
            if (glm::length(item.position - eye) > game::entity::EntityWorld::kPickupRadius) {
                continue;
            }
            if (!m_pending_pickups.insert(item.id).second) {
                continue;  // 这件已经请求过，别每帧刷屏。
            }
            m_net_client.requestPickup(item.id);
            g_log.info("掉落物  : 请求拾取 id {}（距离 {:.2f}）", item.id, glm::length(item.position - eye));
            break;
        }
    } else {
        // 单机或 host：本地拾取，host 把被拾走的 id 广播给客户端删镜像。
        std::vector<std::uint16_t> before;
        before.reserve(m_entity_world.items().size());
        for (const game::entity::DroppedItem& item : m_entity_world.items()) {
            before.push_back(item.id);
        }
        const std::size_t picked =
            m_entity_world.pickupInto(eye, m_state.inventory.data(), m_state.inventory.size(), m_data);
        if (picked > 0U) {
            for (const std::uint16_t id : before) {
                if (m_entity_world.findItem(id) == nullptr) {
                    const auto payload = game::net::encodeItemDespawn(id);
                    broadcast(payload);
                }
            }
            g_log.info("pickup  : {} 件物品入包（剩 {} 件掉落物）", picked, m_entity_world.items().size());
        }
    }

    // 远端猪的动画相位本地推进：位置/朝向跟 host，但走路动画不必等网络。
    if (m_net_client.connected()) {
        for (auto& [id, view] : m_remote_pigs) {
            view.animation_seconds += dt;
        }
    }

    if (m_options.headless && m_frame_index < 2U) {
        g_log.info("player  : ({:.2f}, {:.2f}, {:.2f}) ground={} 区块 {}", m_player.position.x, m_player.position.y,
                   m_player.position.z, m_player.on_ground, m_terrain_world.chunks().size());
    }

    // HUD 与准星高亮都从这里的数据源读：has_local_player 不置 true 时 UI 会
    // 一律按 0 画（HUD 的 XYZ/Yaw 就是这么一直显示 0 的）。射线每帧重打一次，
    // 开销最多 6 格体素，比让 UI 自己持有世界引用干净。
    m_state.has_local_player = true;
    m_state.world_chunk_count = static_cast<int>(m_terrain_world.chunks().size());
    m_state.lod_unit_count = m_lod_renderer.unitCount();
    const game::world::RayHit hud_hit =
        game::world::raycastBlocks(m_terrain_world, eye, game::player::forward(m_player), kReachDistance);
    m_state.ray_hit.hit = hud_hit.hit;
    if (hud_hit.hit) {
        m_state.ray_hit.bx = hud_hit.block.x;
        m_state.ray_hit.by = hud_hit.block.y;
        m_state.ray_hit.bz = hud_hit.block.z;
        m_state.ray_hit.nx = hud_hit.normal.x;
        m_state.ray_hit.ny = hud_hit.normal.y;
        m_state.ray_hit.nz = hud_hit.normal.z;
        m_state.ray_hit.dist = glm::length(glm::vec3(hud_hit.block) - eye);
        m_state.ray_target_block = m_terrain_world.blockAt(hud_hit.block.x, hud_hit.block.y, hud_hit.block.z);
    } else {
        m_state.ray_hit = decltype(m_state.ray_hit){};
        m_state.ray_target_block = mc::AIR_ID;
    }
}

void GameApp::syncNetwork(float dt) {
    if (m_net_server != nullptr && m_net_server->running()) {
        game::net::ServerEvents events;
        m_net_server->pump(dt, events);
        for (const game::net::RemotePlayerState& remote : events.states) {
            m_remote_players[remote.id] = remote;
            // 新状态到达时把插值起点推到"当前显示点"，避免远端玩家瞬移。
            RemotePlayerView& view = m_remote_views[remote.id];
            if (!view.has_position) {
                view.from = glm::vec3(remote.x, remote.y, remote.z);
                view.has_position = true;
            } else {
                view.from = view.to;
            }
            view.to = glm::vec3(remote.x, remote.y, remote.z);
            view.from_yaw = view.to_yaw;
            view.to_yaw = remote.yaw_degrees;
            view.t = 0.0F;
        }
        for (const std::uint16_t left : events.left) {
            m_remote_players.erase(left);
            m_remote_views.erase(left);
            m_player_names.erase(left);
        }
        for (const game::net::PlayerJoined& joined : events.joined) {
            m_remote_players[joined.id] = game::net::RemotePlayerState{};
            m_remote_players[joined.id].id = joined.id;
            m_player_names[joined.id] = joined.name;
            g_log.info("net     : {} 加入（在线 {}）", joined.name, m_net_server->peerCount());
            // 晚加入的客户端没有历史改动：把 host 世界里的覆盖层补发一遍，
            // 否则它看到的挖/放与其他人不一致。
            std::size_t sent = 0;
            for (const game::world::TerrainWorld::BlockEdit& edit : m_terrain_world.edits()) {
                if (m_net_server->sendTo(joined.id, game::net::encodeBlockEdit(edit.x, edit.y, edit.z, edit.id))) {
                    ++sent;
                }
            }
            if (sent > 0U) {
                g_log.info("net     : 向 {} 补发 {} 处方块改动", joined.name, sent);
            }
            // 掉落物也要补：晚加入的人否则看不到地上已有的东西。
            std::size_t items_sent = 0;
            for (const game::entity::DroppedItem& item : m_entity_world.items()) {
                const auto payload =
                    game::net::encodeItemSpawn(item.id, item.position.x, item.position.y, item.position.z,
                                               item.stack.type, static_cast<std::uint16_t>(item.stack.count));
                if (m_net_server->sendTo(joined.id, payload)) {
                    ++items_sent;
                }
            }
            if (items_sent > 0U) {
                g_log.info("net     : 向 {} 补发 {} 件掉落物", joined.name, items_sent);
            }
            // 猪也要补：客户端不生成本地猪，晚加入者得先拿到 host 的猪列表。
            std::size_t pigs_sent = 0;
            for (game::entity::PigWorld::Pig& pig : m_pig_world.pigsMutable()) {
                if (pig.net_id == 0U) {
                    pig.net_id = m_next_pig_id++;
                    const auto payload = game::net::encodePigSpawn(pig.net_id, pig.position.x, pig.position.y,
                                                                   pig.position.z, pig.yaw_degrees);
                    m_net_server->broadcast(payload);
                }
                const auto payload = game::net::encodePigSpawn(pig.net_id, pig.position.x, pig.position.y,
                                                               pig.position.z, pig.yaw_degrees);
                if (m_net_server->sendTo(joined.id, payload)) {
                    ++pigs_sent;
                }
            }
            if (pigs_sent > 0U) {
                g_log.info("net     : 向 {} 补发 {} 只猪", joined.name, pigs_sent);
            }
        }
        for (const game::net::BlockEditRequest& request : events.edits) {
            // 只接受离该玩家上报位置 8 格内的改动，挡住越权/手滑。
            const auto peer = m_remote_players.find(request.player_id);
            const glm::vec3 reference = peer != m_remote_players.end()
                                            ? glm::vec3(peer->second.x, peer->second.y, peer->second.z)
                                            : m_player.position;
            const glm::vec3 target(static_cast<float>(request.x), static_cast<float>(request.y),
                                   static_cast<float>(request.z));
            if (glm::length(target - reference) > 8.0F) {
                continue;
            }
            const mc::BlockId block = request.action == game::net::EditAction::Break ? mc::AIR_ID : request.block;
            if (!m_terrain_world.setBlock(request.x, request.y, request.z, block)) {
                continue;
            }
            // 权威结果广播给所有人（包括请求者：它要等回显才写本地世界）。
            const auto payload = game::net::encodeBlockEdit(request.x, request.y, request.z, block);
            m_net_server->broadcast(payload);
        }
        // 掉落物拾取请求：host 判定距离后删实体，请求者收 ItemTaken 入包，其余人收 ItemDespawn。
        for (const game::net::ItemPickupRequest& request : events.item_requests) {
            const game::entity::DroppedItem* item = m_entity_world.findItem(request.id);
            if (item == nullptr) {
                continue;
            }
            const auto peer = m_remote_players.find(request.player_id);
            const glm::vec3 reference = peer != m_remote_players.end()
                                            ? glm::vec3(peer->second.x, peer->second.y + 1.0F, peer->second.z)
                                            : m_player.position;
            if (glm::length(item->position - reference) > game::entity::EntityWorld::kPickupRadius + 2.0F) {
                continue;
            }
            const std::uint16_t type = item->stack.type;
            const std::uint16_t count = static_cast<std::uint16_t>(item->stack.count);
            if (!m_entity_world.removeItem(request.id)) {
                continue;
            }
            m_net_server->sendTo(request.player_id, game::net::encodeItemTaken(request.id, type, count));
            m_net_server->broadcastExcept(game::net::encodeItemDespawn(request.id), request.player_id);
            g_log.info("net     : 玩家 {} 拾取 id {}（{} ×{}）", request.player_id, request.id,
                       m_data.DisplayNameForItem(type), count);
        }
        // 客户端丢物品请求：同样按距离校验，由 host 生成实体并广播新 id。
        for (const game::net::ItemDropRequest& request : events.item_drops) {
            const auto peer = m_remote_players.find(request.player_id);
            const glm::vec3 reference = peer != m_remote_players.end()
                                            ? glm::vec3(peer->second.x, peer->second.y, peer->second.z)
                                            : m_player.position;
            const glm::vec3 at(request.x, request.y, request.z);
            if (glm::length(at - reference) > 4.0F) {
                continue;
            }
            const mc::ItemStack stack = mc::MakeItemStack(m_data, request.type, static_cast<int>(request.count));
            const std::uint16_t item_id =
                m_entity_world.spawnItem(at, stack, glm::vec3(request.vx, request.vy, request.vz));
            if (item_id != 0U) {
                const auto payload = game::net::encodeItemSpawn(item_id, at.x, at.y, at.z, stack.type,
                                                                static_cast<std::uint16_t>(stack.count));
                m_net_server->broadcast(payload);
            }
        }
        // 猪的状态按 10Hz 广播；客户端不跑 AI，只把镜像相位往前推。
        m_pig_state_timer += dt;
        if (m_pig_state_timer >= kPigStateIntervalSeconds) {
            m_pig_state_timer = 0.0F;
            for (const game::entity::PigWorld::Pig& pig : m_pig_world.pigs()) {
                if (pig.net_id == 0U) {
                    continue;
                }
                const auto payload = game::net::encodePigState(pig.net_id, pig.position.x, pig.position.y,
                                                               pig.position.z, pig.yaw_degrees);
                m_net_server->broadcast(payload);
            }
        }
    }

    if (m_net_client.connected()) {
        game::net::ClientEvents events;
        m_net_client.pump(events);
        for (const game::net::RemotePlayerState& remote : events.states) {
            m_remote_players[remote.id] = remote;
            RemotePlayerView& view = m_remote_views[remote.id];
            if (!view.has_position) {
                view.from = glm::vec3(remote.x, remote.y, remote.z);
                view.has_position = true;
            } else {
                view.from = view.to;
            }
            view.to = glm::vec3(remote.x, remote.y, remote.z);
            view.from_yaw = view.to_yaw;
            view.to_yaw = remote.yaw_degrees;
            view.t = 0.0F;
        }
        for (const std::uint16_t left : events.left) {
            m_remote_players.erase(left);
            m_remote_views.erase(left);
            m_player_names.erase(left);
        }
        for (const game::net::PlayerJoined& joined : events.joined) {
            m_remote_players[joined.id] = game::net::RemotePlayerState{};
            m_remote_players[joined.id].id = joined.id;
            m_player_names[joined.id] = joined.name;
        }
        for (const game::net::BlockEdit& edit : events.edits) {
            // 远处还没加载的区块先记下来，等区块流式加载后再重试；
            // 直接丢弃会让晚加入的客户端永久缺少历史改动。
            if (!m_terrain_world.setBlock(edit.x, edit.y, edit.z, edit.block) && m_pending_edits.size() < 4096U) {
                m_pending_edits.push_back(edit);
            }
        }
        for (auto it = m_pending_edits.begin(); it != m_pending_edits.end();) {
            if (m_terrain_world.setBlock(it->x, it->y, it->z, it->block)) {
                it = m_pending_edits.erase(it);
            } else {
                ++it;
            }
        }
        // 掉落物镜像：spawn 用服务端 id，despawn/taken 时删本地镜像。
        for (const game::net::ItemSpawn& spawn : events.item_spawns) {
            const mc::ItemStack stack = mc::MakeItemStack(m_data, spawn.type, static_cast<int>(spawn.count));
            if (m_entity_world.spawnItemWithId(spawn.id, glm::vec3(spawn.x, spawn.y, spawn.z), stack) != 0U) {
                g_log.info("掉落物  : 镜像 id {} {} ×{}（场上 {}）", spawn.id, m_data.DisplayNameForItem(spawn.type),
                           spawn.count, m_entity_world.items().size());
            }
        }
        for (const std::uint16_t id : events.item_despawns) {
            m_entity_world.removeItem(id);
            m_pending_pickups.erase(id);
        }
        for (const game::net::ItemTaken& taken : events.item_taken) {
            m_pending_pickups.erase(taken.id);
            if (m_entity_world.giveItem(taken.id, m_state.inventory.data(), m_state.inventory.size(), m_data)) {
                g_log.info("pickup  : 收到 {} ×{} 入包（剩 {} 件掉落物）", m_data.DisplayNameForItem(taken.type),
                           taken.count, m_entity_world.items().size());
            } else {
                // 本地没有这件镜像（或背包满）：兜底补进背包，避免物品凭空消失。
                const mc::ItemStack stack = mc::MakeItemStack(m_data, taken.type, taken.count);
                std::size_t slot = m_state.inventory.size();
                for (std::size_t i = 0; i < m_state.inventory.size(); ++i) {
                    if (m_state.inventory[i].isEmpty()) {
                        slot = i;
                        break;
                    }
                }
                if (slot < m_state.inventory.size()) {
                    m_state.inventory[slot] = stack;
                    g_log.info("pickup  : 兜底入包 {} ×{}", m_data.DisplayNameForItem(taken.type), taken.count);
                }
            }
        }
        for (const game::net::PigSpawn& spawn : events.pig_spawns) {
            m_remote_pigs[spawn.id] = RemotePigView{glm::vec3(spawn.x, spawn.y, spawn.z), spawn.yaw_degrees, 0.0F};
            g_log.info("猪      : 镜像 id {}（场上 {} 只）", spawn.id, m_remote_pigs.size());
        }
        for (const game::net::PigState& state_msg : events.pig_states) {
            const auto it = m_remote_pigs.find(state_msg.id);
            if (it == m_remote_pigs.end()) {
                continue;
            }
            // 位置直接跟：10Hz + 0.1 秒的视觉滞后在猪身上不明显，先不做插值。
            it->second.position = glm::vec3(state_msg.x, state_msg.y, state_msg.z);
            it->second.yaw_degrees = state_msg.yaw_degrees;
        }
        for (const std::uint16_t id : events.pig_despawns) {
            m_remote_pigs.erase(id);
        }
        if (events.closed) {
            g_log.warn("net     : 与服务器断开");
            m_remote_players.clear();
            m_remote_views.clear();
            m_player_names.clear();
            m_pending_edits.clear();
            m_pending_pickups.clear();
            m_remote_pigs.clear();
            m_announced_pigs.clear();
        }
    }

    // 插值推进：0.1 秒内从 from 走到 to。
    const float interp_step = dt / kRemoteInterpSeconds;
    for (auto& [id, view] : m_remote_views) {
        if (view.t < 1.0F) {
            view.t = std::min(1.0F, view.t + interp_step);
        }
    }
    // Tab 名单：自己 + 服务器上的其他人。
    m_state.show_player_list = m_show_player_list;
    if (m_show_player_list) {
        m_state.online_players.clear();
        m_state.online_players.push_back(m_options.player_name);
        for (const auto& [id, name] : m_player_names) {
            if (id != m_local_player_id) {
                m_state.online_players.push_back(name);
            }
        }
    }

    // 20Hz 上报：服务端与客户端都按同一个节奏发，避免插值端忽快忽慢。
    m_net_state_timer += dt;
    if (m_net_state_timer >= game::net::kStateSendInterval) {
        m_net_state_timer = 0.0F;
        if ((m_net_server != nullptr && m_net_server->running()) || m_net_client.connected()) {
            game::net::RemotePlayerState local_state;
            local_state.id = m_local_player_id;
            local_state.x = m_player.position.x;
            local_state.y = m_player.position.y;
            local_state.z = m_player.position.z;
            local_state.yaw_degrees = glm::degrees(m_player.yaw);
            local_state.pitch_degrees = glm::degrees(m_player.pitch);
            local_state.flags = static_cast<std::uint8_t>(
                (m_player.flying ? game::net::kStateFlagFlying : 0U) |
                (m_player_input.forward || m_player_input.back || m_player_input.left || m_player_input.right
                     ? game::net::kStateFlagWalking
                     : 0U));
            if (m_net_server != nullptr && m_net_server->running()) {
                m_net_server->broadcast(game::net::encodePlayerState(local_state));
            } else {
                m_net_client.sendState(local_state);
            }
        }
    }
}

void GameApp::render() {
    if (!m_device->beginFrame()) {
        return;
    }
    buildScene();
    submitRender();
}
void GameApp::buildScene() {
    m_scene.begin();
    const auto width = static_cast<float>(m_device->frameWidth());
    const auto height = static_cast<float>(m_device->frameHeight());
    m_scene.setTargetExtent(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));

    const float aspect = height > 0.0F ? width / height : 1.0F;
    const glm::mat4 projection = mc::makePerspective(glm::radians(m_frame.render.fov), aspect, 0.1F, 600.0F);
    const glm::vec3 eye = game::player::eye(m_player);
    const glm::vec3 forward = game::player::forward(m_player);
    const glm::mat4 view = glm::lookAt(eye, eye + forward, glm::vec3(0.0F, 1.0F, 0.0F));

    const mc::TextureHandle depth_target =
        m_options.no_depth
            ? mc::TextureHandle{}
            : m_terrain.depthTarget(*m_device, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
    m_sky.addPass(m_scene, view, projection, m_state.time_of_day, eye, depth_target);

    mc::RenderPass& world = m_scene.addPass("world", {}, depth_target);
    if (!m_sky.ready()) {
        world.setClearColor(0.42F, 0.66F, 0.92F, 1.0F);
    }

    // 远景在近景之前提交，近景后画会盖住接缝。
    if (m_lod_renderer.ready()) {
        m_lod_renderer.addPackets(world, projection * view, m_state.time_of_day);
    }
    const game::world::ViewCull cull{m_player_chunk_x, m_player_chunk_z, m_radii.view};
    m_terrain.addPackets(world, projection * view, m_animation_time_seconds, cull);

    // 掉落物：方块类走图集小立方体，纯物品（猪排/木棍）走染色立方体。
    m_item_boxes.clear();
    m_pure_drop_positions.clear();
    m_pure_drop_tints.clear();
    for (const game::entity::DroppedItem& item : m_entity_world.items()) {
        const mc::ItemDefinition& def = m_data.GetItem(item.stack.type);
        if (def.placeBlock != mc::AIR_ID) {
            const mc::BlockDefinition& block = m_data.Get(def.placeBlock);
            const int layer = m_terrain.tileLayer(block.render.ForTop().tile);
            if (layer < 0) {
                continue;
            }
            const int bx = static_cast<int>(std::floor(item.position.x));
            const int by = static_cast<int>(std::floor(item.position.y));
            const int bz = static_cast<int>(std::floor(item.position.z));
            const int block_light = static_cast<int>(m_terrain_world.blockLightAt(bx, by, bz));
            game::world::TerrainView::ItemBox box;
            box.transform = glm::translate(glm::mat4(1.0F), item.position + glm::vec3(0.0F, 0.125F, 0.0F)) *
                            glm::scale(glm::mat4(1.0F), glm::vec3(0.25F));
            box.layer = layer;
            box.light = glm::vec4(static_cast<float>(m_terrain_world.skyAt(bx, by, bz)),
                                  static_cast<float>(block_light), 0.0F, 0.0F);
            m_item_boxes.push_back(box);
            continue;
        }
        glm::vec3 tint(0.80F, 0.80F, 0.85F);
        if (m_data.DisplayNameForItem(item.stack.type) == "Porkchop") {
            tint = glm::vec3(0.88F, 0.42F, 0.38F);
        } else if (m_data.DisplayNameForItem(item.stack.type) == "Stick") {
            tint = glm::vec3(0.55F, 0.40F, 0.20F);
        }
        m_pure_drop_positions.push_back(item.position + glm::vec3(0.0F, 0.125F, 0.0F));
        m_pure_drop_tints.push_back(glm::vec4(tint, 1.0F));
    }
    if (!m_item_boxes.empty()) {
        m_terrain.addItemBoxes(world, projection * view, m_animation_time_seconds, m_item_boxes);
    }
    if (!m_pure_drop_positions.empty() && m_item_renderer.ready()) {
        m_item_renderer.addDrops(world, projection * view, m_pure_drop_positions, m_pure_drop_tints, 0.16F);
    }

    // 猪：每只相位不同，逐只采样、逐只提交；联机时渲染镜像，单机渲染本地。
    if (m_pig_renderer.ready() && m_pig_model) {
        const auto render_pig = [&](glm::vec3 position, float yaw_degrees, float animation_seconds, glm::vec4 tint) {
            glm::mat4 model(1.0F);
            model = glm::translate(model, position);
            model = glm::rotate(model, glm::radians(yaw_degrees), glm::vec3(0.0F, 1.0F, 0.0F));
            const std::span<const glm::mat4> transform(&model, 1);
            if (m_pig_animation.channels.empty() || m_pig_animation.duration <= 0.0F) {
                m_pig_renderer.addInstances(world, projection * view, transform, tint);
                return;
            }
            const float loop_time = std::fmod(animation_seconds, m_pig_animation.duration);
            const std::vector<glm::mat4> node_locals = mc::sampleAnimation(*m_pig_model, m_pig_animation, loop_time);
            m_pig_renderer.addAnimatedInstances(world, projection * view, transform, node_locals, tint);
        };
        if (m_net_client.connected()) {
            for (const auto& [id, view] : m_remote_pigs) {
                (void)id;
                render_pig(view.position, view.yaw_degrees, view.animation_seconds, glm::vec4(1.0F));
            }
        } else {
            for (const game::entity::PigWorld::Pig& pig : m_pig_world.pigs()) {
                const glm::vec4 tint = pig.flash_seconds > 0.0F ? glm::vec4(1.9F, 0.45F, 0.45F, 1.0F) : glm::vec4(1.0F);
                render_pig(pig.position, pig.yaw_degrees, pig.animation_seconds, tint);
            }
        }
    }

    // 远端玩家：插值后的位置/朝向；本地 id 不画。
    if (m_player_renderer.ready() && !m_remote_views.empty()) {
        std::vector<game::net::RemotePlayerState> remotes;
        remotes.reserve(m_remote_views.size());
        for (const auto& [id, view] : m_remote_views) {
            if (id == m_local_player_id || !view.has_position) {
                continue;
            }
            const glm::vec3 position = glm::mix(view.from, view.to, view.t);
            game::net::RemotePlayerState remote;
            remote.id = id;
            remote.x = position.x;
            remote.y = position.y;
            remote.z = position.z;
            remote.yaw_degrees = view.from_yaw + (view.to_yaw - view.from_yaw) * view.t;
            remotes.push_back(remote);
        }
        if (!remotes.empty()) {
            m_player_renderer.addPlayers(world, projection * view, remotes, m_local_player_id);
        }
    }

    // 手持方块：模型矩阵先乘投影、push 用单位矩阵，等于钉在相机空间里。
    {
        const mc::ItemStack& held = m_state.inventory[static_cast<std::size_t>(m_state.hotbar_index)];
        const mc::BlockId hand_block = held.isEmpty() ? mc::AIR_ID : m_data.GetItem(held.type).placeBlock;
        if (hand_block != mc::AIR_ID && hand_block != mc::UNKNOWN_ID) {
            const int layer = m_terrain.tileLayer(m_data.Get(hand_block).render.ForTop().tile);
            if (layer >= 0) {
                const float swing = std::sin((1.0F - m_hand_swing) * 3.14159265F) * m_hand_swing * 0.12F;
                glm::mat4 hand(1.0F);
                hand = glm::translate(hand, glm::vec3(0.45F, -0.30F - swing, -0.85F - swing * 0.5F));
                hand = glm::rotate(hand, glm::radians(35.0F), glm::vec3(0.0F, 1.0F, 0.0F));
                hand = glm::rotate(hand, glm::radians(20.0F), glm::vec3(1.0F, 0.0F, 0.0F));
                hand = glm::scale(hand, glm::vec3(0.3F));
                const std::array<game::world::TerrainView::ItemBox, 1> hand_boxes{
                    game::world::TerrainView::ItemBox{
                        .transform = projection * hand,
                        .layer = layer,
                        .light = glm::vec4(15.0F, 0.0F, 0.0F, 0.0F),
                    },
                };
                m_terrain.addItemBoxes(world, glm::mat4(1.0F), m_animation_time_seconds, hand_boxes);
            }
        }
    }
}

void GameApp::submitRender() {
    mc::imgui::newFrame();
    game::ui::draw(m_state, m_actions, m_frame);
    if (m_state.should_quit) {
        m_running = false;
    }
    if (m_state.apply_pending) {
        m_state.apply_pending = false;
        if (m_state.bindings_dirty) {
            m_state.bindings_dirty = false;
            for (const auto& [action, name] : m_state.key_bindings) {
                const mc::Key key = keyFromName(name);
                if (key != mc::Key::Unknown) {
                    m_keys[action] = key;
                }
            }
        }
        m_pending_quality = true;
        if (m_frame.window.vsync != m_applied_vsync) {
            m_pending_vsync = m_frame.window.vsync;
        }
        if (!m_options.headless && m_frame.window.fullscreen != m_applied_fullscreen) {
            SDL_SetWindowFullscreen(m_window->nativeHandle(), m_frame.window.fullscreen);
            m_applied_fullscreen = m_frame.window.fullscreen;
        }
        if (m_actions.save_settings) {
            m_actions.save_settings();
        }
    }

    const bool ui_added = m_ui.addPass(m_scene, m_device->frameWidth(), m_device->frameHeight());
    (void)ui_added;
    mc::ICommandBuffer& commands = m_device->frameCommandBuffer();
    m_scene.record(commands);
    commands.end();

    if (!m_options.screenshot.empty() && !m_screenshot_taken && m_frame_index >= m_options.screenshot_frame) {
        std::vector<std::byte> pixels;
        std::uint32_t shot_width = 0;
        std::uint32_t shot_height = 0;
        if (m_device->captureFrame(pixels, shot_width, shot_height) &&
            savePng(m_options.screenshot, pixels, shot_width, shot_height)) {
            g_log.info("screenshot: {} ({}x{})", m_options.screenshot, shot_width, shot_height);
        } else {
            g_log.error("screenshot failed");
        }
        m_screenshot_taken = true;
    }

    m_device->endFrame();
}
}  // namespace game::app
