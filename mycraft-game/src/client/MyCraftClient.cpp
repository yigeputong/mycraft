// 客户端生命周期与全部业务状态：单实例负责引擎初始化、帧循环、存档与资源回收。
#include "game/client/MyCraftClient.hpp"

#include <MyCraft/core.hpp>
#include <MyCraft/main.hpp>
#include <MyCraft/platform.hpp>
#include <SDL3/SDL_video.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <utility>

#include "game/app/AppOptions.h"
#include "game/app/IconSheet.h"
#include "game/app/Pigs.h"
#include "game/app/WorldSession.h"
#include "game/app/WorldStore.h"
#include "game/client/Renderer.h"
#include "game/server/WorldGenerator.h"
#include "game/world/Raycast.h"
#include "game/world/Sky.h"

namespace mg {

using namespace mg::app;

namespace {
const mc::Logger g_log{"app"};
}  // namespace

MyCraftClient::MyCraftClient()
    : m_session(mg::client::SessionSaveCallbacks{
          .save_blocks = [this]() { saveBlocks(m_session.currentWorldDir(), m_level.terrain()); },
          .save_player = [this]() { savePlayer(m_session.currentWorldDir(), m_local_player.state(), m_ui.state()); },
          .touch_world = [this]() { touchWorld(m_session.currentWorldDir()); },
      }) {}

MyCraftClient::~MyCraftClient() = default;

int MyCraftClient::run(int argc, char* argv[]) {
    // --help/参数错误也要走这里：控制台默认代码页可能是 936，帮助文字是 UTF-8。
    mc::useUtf8Console();
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));

    const Options options = parseOptions(argc, argv);
    if (options.help) {
        printUsage();
        // 不需要初始化引擎，也不需要进入帧循环。
        return 0;
    }

    // 资产根只解析一次：引擎与成员共享同一份最终路径。
    m_assets_root = resolveAssetsRoot(options.assets_root);

    mc::Config config;
    config.app_name = "Mycraft";
    config.assets_root = m_assets_root;
    config.features = mc::Feature::Video;
    config.log_level = mc::LogLevel::Info;
    if (const mc::Status status = mc::init(config); !status) {
        mc::shutdown();
        return 1;
    }

    m_running = true;
    if (!initialize(options)) {
        discardAndShutdown();
        return 1;
    }

    while (m_running) {
        pollEvents();
        // 传入的是本帧原始秒数；update 内部会截断到 100ms 再交给物理与网络。
        update(m_delta_seconds);
        // 退出信号可能来自 pollEvents/update，也可能来自 render 里的 UI 退出按钮；
        // 仍走完本帧 render，与旧外壳 while(m_running){update();render();} 一致。
        render();
    }
    saveAndShutdown();
    return 0;
}

bool MyCraftClient::initialize(const Options& options) {
    m_options = options;
    m_frame_profiler.setEnabled(options.profile);
    // 设置要先于窗口/设备读出来：vsync 是建交换链时决定的，启动全屏也是建窗后立刻要用的。
    m_settings = loadSettings();
    {
        mg::client::FrameProfiler::InitScope scope(m_frame_profiler,
                                                   mg::client::FrameProfiler::InitStage::WindowDevice);
        if (!initializeWindowAndDevice()) {
            return false;
        }
    }
    {
        mg::client::FrameProfiler::InitScope scope(m_frame_profiler, mg::client::FrameProfiler::InitStage::DataNetwork);
        if (!initializeDataAndNetwork()) {
            return false;
        }
    }
    {
        mg::client::FrameProfiler::InitScope scope(m_frame_profiler, mg::client::FrameProfiler::InitStage::WorldPlayer);
        if (!initializeWorldAndPlayer()) {
            return false;
        }
    }
    {
        mg::client::FrameProfiler::InitScope scope(m_frame_profiler, mg::client::FrameProfiler::InitStage::RenderersUi);
        if (!initializeRenderersAndUi()) {
            return false;
        }
    }
    if (const auto report = m_frame_profiler.reportInit()) {
        g_log.info("{}", *report);
    }
    return true;
}

void MyCraftClient::discardAndShutdown() noexcept {
    // 初始化失败时也要先于引擎归还自己持有的资源；旧外壳靠局部对象析构完成，
    // 合并后成员活得更久，因此主动按安全顺序释放，但不写存档也不输出收尾统计。
    m_net_client.close();
    if (m_net_server != nullptr) {
        m_net_server->close();
        m_net_server.reset();
    }
    if (m_device) {
        m_device->waitIdle();
    }
    m_renderer.shutdown();
    m_ui.shutdown();
    m_level.terrain().reset();
    if (m_device) {
        m_device->waitIdle();
        m_device.reset();
    }
    m_window.reset();
    mc::shutdown();
    m_running = false;
}

bool MyCraftClient::initializeWindowAndDevice() {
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

    m_ui.state().device_info.backend = (backend == mc::Backend::Vulkan) ? "Vulkan" : "OpenGL";
    m_ui.state().device_info.device_name = info.name;
    m_ui.state().device_info.api_version = std::to_string(info.api_major) + "." + std::to_string(info.api_minor);
    m_ui.state().device_info.driver_version = info.driver;
    m_ui.state().device_info.shading_language = info.shading_language;
    m_applied_vsync = m_settings.vsync;
    m_applied_fullscreen = m_settings.fullscreen && !m_options.headless;
    return true;
}

bool MyCraftClient::initializeDataAndNetwork() {
    const std::vector<mc::Diagnostic> diagnostics = mc::DataLoader::Load(m_assets_root, m_data);
    for (const mc::Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.severity == mc::Severity::Error) {
            g_log.warn("data: {}", diagnostic.message);
        }
    }
    g_log.info("data    : {} blocks, {} items", m_data.Count(), m_data.ItemCount());

    // 连接必须发生在世界初始化之前：客户端要按服务器下发的种子生成地形，
    // 否则两个人站在同一个坐标上看到的却是两张地图。
    m_replication.setConnectedSeed(m_options.seed);
    m_replication.setConnectedSpawn(glm::vec3(8.5F, 0.0F, 8.5F));
    if (m_options.connect) {
        auto welcome = m_net_client.connect(m_options.connect_host, m_options.net_port, m_options.player_name);
        if (!welcome) {
            g_log.error("net     : {}", mc::errorText(welcome.error()));
            return false;
        }
        m_replication.setLocalPlayerId(welcome->player_id);
        m_replication.setConnectedSeed(welcome->seed);
        m_replication.setConnectedSpawn(glm::vec3(welcome->spawn_x, welcome->spawn_y, welcome->spawn_z));
        g_log.info("net     : 已连接 {}:{}（id {}，种子 {}）", m_options.connect_host, m_options.net_port,
                   m_replication.localPlayerId(), m_replication.connectedSeed());
    }

    // ---- UI 状态 ----
    m_ui.state().registry = &m_data;
    m_screens.show(m_options.play ? mg::client::Screen::Playing : mg::client::Screen::MainMenu);
    m_ui.state().render_distance = m_settings.render_distance;
    m_ui.state().lod_render_distance = m_settings.lod_render_distance;
    m_ui.state().enable_lod = m_settings.enable_lod;
    m_ui.state().saved_worlds = scanWorlds();
    m_ui.state().languages = m_data.AvailableLanguages();
    m_ui.state().language = m_data.Language();

    // 键位：默认表被 settings.json 的 bindings 覆盖，UI 列表按同一顺序展开。
    for (const auto& [action, default_key] : defaultBindingList()) {
        const mc::Key key = keyFromName(default_key);
        if (key != mc::Key::Unknown) {
            m_input.setBinding(action, key);
        }
    }
    for (const auto& [action, default_key] : defaultBindingList()) {
        const auto it = m_settings.bindings.find(action);
        const std::string name = it != m_settings.bindings.end() ? it->second : default_key;
        m_ui.state().key_bindings.emplace_back(action, name);
        const mc::Key key = keyFromName(name);
        if (key != mc::Key::Unknown) {
            m_input.setBinding(action, key);
        }
    }
    if (m_options.log_frames) {
        g_log.info("keys    : MoveForward={} Jump={} Sprint={} OpenBackpack={} Drop={}",
                   keyName(m_input.keyFor("MoveForward")), keyName(m_input.keyFor("Jump")),
                   keyName(m_input.keyFor("Sprint")), keyName(m_input.keyFor("OpenBackpack")),
                   keyName(m_input.keyFor("Drop")));
    }
    if (!m_ui.state().saved_worlds.empty()) {
        m_ui.state().selected_world_id = m_ui.state().saved_worlds.front().id;
    }
    // 调试开关：headless 下按不了键，用启动状态让两个面板出现在截图里。
    m_ui.state().menu_open = m_options.start_paused;
    m_ui.state().inventory_open = m_options.start_inventory;
    return true;
}

bool MyCraftClient::initializeWorldAndPlayer() {
    m_session.setWorldSeed(m_options.connect ? m_replication.connectedSeed() : m_options.seed);

    // 首帧按设置里的可见距离先把地形备好，进循环后每帧跟着滑块重算。
    const Radii initial_radii = makeRadii(m_options, m_settings.render_distance);

    // 挖/放用的方块调色板与能及距离。数字键 1..9 选择要放的方块。
    const std::array<const char*, 9> kPaletteNames{"mycraft:stone",      "mycraft:dirt",    "mycraft:grass_block",
                                                   "mycraft:sand",       "mycraft:oak_log", "mycraft:oak_planks",
                                                   "mycraft:oak_leaves", "mycraft:glass",   "mycraft:snow"};
    m_local_player.palette().reserve(kPaletteNames.size());
    for (const char* name : kPaletteNames) {
        m_local_player.palette().push_back(m_data.Get(name).id);
    }

    if (m_options.world_id.has_value()) {
        if (!enterWorld(*m_options.world_id, initial_radii)) {
            g_log.warn("--world {}: 打开失败，按临时世界启动", *m_options.world_id);
        }
    }
    if (!m_level.terrain().ready()) {
        // 临时世界：不读也不写档案，出生点固定在地图中心那一列的地表上方一格。
        if (!m_level.terrain().initialize(m_data, m_session.worldSeed())) {
            g_log.error("terrain  : 世界初始化失败，这一帧只有清屏色");
            return false;
        }
        const int spawn_x = m_options.connect ? static_cast<int>(std::floor(m_replication.connectedSpawn().x)) : 8;
        const int spawn_z = m_options.connect ? static_cast<int>(std::floor(m_replication.connectedSpawn().z)) : 8;
        const int chunk_x = mg::world::worldToChunk(spawn_x, mg::CHUNK_SIZE_X);
        const int chunk_z = mg::world::worldToChunk(spawn_z, mg::CHUNK_SIZE_Z);
        m_level.terrain().ensureAround(chunk_x, chunk_z, 0);
        m_local_player.state().position = glm::vec3(
            static_cast<float>(spawn_x) + 0.5F, static_cast<float>(m_level.terrain().surfaceY(spawn_x, spawn_z) + 1),
            static_cast<float>(spawn_z) + 0.5F);
        m_level.terrain().ensureAround(chunk_x, chunk_z, initial_radii.stream);
        m_renderer.syncTerrain(*m_device, m_level.terrain());
        m_level.terrain().setAsyncGeneration(true);
        m_ui.state().world_seed = m_session.worldSeed();
        // 临时世界同样发一套创造模式快捷栏（不落盘，只影响本次运行）。
        for (std::size_t i = 0; i < m_local_player.palette().size(); ++i) {
            const mc::ItemId item = m_data.GetItemForBlock(m_local_player.palette()[i]);
            if (item == mc::NO_ITEM) {
                continue;
            }
            m_ui.state().inventory[i] = mc::MakeItemStack(m_data, item, m_data.GetItem(item).maxStackSize);
        }
        mg::app::spawnPigs(m_level.pigs(), m_level.terrain(), m_net_client.connected(), m_session.worldSeed(),
                           m_options.model_animation, m_local_player.state().position);
        // 纯场景取景参数只在 photo 下生效，普通游玩仍保持原出生点、朝向和昼夜推进。
        if (m_options.photo) {
            // 取景机位可能远离出生点；先停异步生成，让下面的 ensureAround 同步补齐新机位周边。
            m_level.terrain().setAsyncGeneration(false);
            m_time_of_day = m_options.start_time_of_day;
            m_animation_time_seconds = m_options.animation_time;
            if (m_options.find_water && !m_options.spawn_at.has_value()) {
                // 只在 photo 下用世界生成器找最近的天然水岸；取景不依赖已加载区块碰巧有水。
                const mg::server::TerrainGenerator generator(m_session.worldSeed(), m_data);
                int best_x = 0;
                int best_z = 0;
                int best_d2 = 1 << 30;
                for (int z = -4096; z <= 4096; z += 32) {
                    for (int x = -4096; x <= 4096; x += 32) {
                        if (generator.GetSurfaceY(x, z) >= mg::SEA_LEVEL) {
                            continue;
                        }
                        const int d2 = x * x + z * z;
                        if (d2 < best_d2) {
                            best_d2 = d2;
                            best_x = x;
                            best_z = z;
                        }
                    }
                }
                if (best_d2 < (1 << 30)) {
                    constexpr int kDx[4]{1, -1, 0, 0};
                    constexpr int kDz[4]{0, 0, 1, -1};
                    int sx = best_x;
                    int sz = best_z;
                    int cam_x = best_x;
                    int cam_z = best_z;
                    int cam_y = mg::SEA_LEVEL + 6;
                    bool shore_found = false;
                    int shore_d2 = 1 << 30;
                    for (int dz = -64; dz <= 64; ++dz) {
                        for (int dx = -64; dx <= 64; ++dx) {
                            const int wx = best_x + dx;
                            const int wz = best_z + dz;
                            if (generator.GetSurfaceY(wx, wz) >= mg::SEA_LEVEL) {
                                continue;
                            }
                            const int d2 = (wx - 8) * (wx - 8) + (wz - 8) * (wz - 8);
                            if (d2 >= shore_d2) {
                                continue;
                            }
                            for (int dir = 0; dir < 4; ++dir) {
                                for (int back = 1; back <= 4; ++back) {
                                    const int lx = wx + kDx[dir] * back;
                                    const int lz = wz + kDz[dir] * back;
                                    const int sy = generator.GetSurfaceY(lx, lz);
                                    if (sy < mg::SEA_LEVEL + 1) {
                                        continue;
                                    }
                                    shore_found = true;
                                    shore_d2 = d2;
                                    sx = wx;
                                    sz = wz;
                                    cam_x = lx;
                                    cam_z = lz;
                                    cam_y = sy + 1;
                                    break;
                                }
                                if (shore_found && shore_d2 == d2) {
                                    break;
                                }
                            }
                        }
                    }
                    const float feet_y = static_cast<float>(cam_y) + (shore_found ? 0.05F : 0.0F);
                    const float target_x = static_cast<float>(sx) + 0.5F;
                    const float target_z = static_cast<float>(sz) + 0.5F;
                    const float dx = target_x - (static_cast<float>(cam_x) + 0.5F);
                    const float dz = target_z - (static_cast<float>(cam_z) + 0.5F);
                    m_local_player.state().position =
                        glm::vec3(static_cast<float>(cam_x) + 0.5F, feet_y, static_cast<float>(cam_z) + 0.5F);
                    m_local_player.state().yaw = std::atan2(-dx, -dz);
                    m_local_player.state().pitch = std::atan2(
                        static_cast<float>(mg::SEA_LEVEL) + 0.8F - (feet_y + 1.62F), std::sqrt(dx * dx + dz * dz));
                    const int pcx = mg::world::worldToChunk(cam_x, mg::CHUNK_SIZE_X);
                    const int pcz = mg::world::worldToChunk(cam_z, mg::CHUNK_SIZE_Z);
                    m_level.terrain().ensureAround(pcx, pcz, initial_radii.stream);
                    m_player_chunk_x = pcx;
                    m_player_chunk_z = pcz;
                    g_log.info("photo   : 水块 ({}, {}) 机位 ({:.1f}, {:.1f}, {:.1f}) 朝向 {:.1f} / {:.1f} 度 岸边={}",
                               sx, sz, static_cast<float>(cam_x) + 0.5F, feet_y, static_cast<float>(cam_z) + 0.5F,
                               glm::degrees(m_local_player.state().yaw), glm::degrees(m_local_player.state().pitch),
                               shore_found);
                } else {
                    g_log.warn("photo   : 4096 格内没有找到水块");
                }
            }
            if (m_options.spawn_at.has_value()) {
                const glm::vec3 staged = *m_options.spawn_at;
                m_local_player.state().position = staged;
                const int px = static_cast<int>(std::floor(staged.x));
                const int pz = static_cast<int>(std::floor(staged.z));
                const int pcx = mg::world::worldToChunk(px, mg::CHUNK_SIZE_X);
                const int pcz = mg::world::worldToChunk(pz, mg::CHUNK_SIZE_Z);
                m_level.terrain().ensureAround(pcx, pcz, initial_radii.stream);
                m_player_chunk_x = pcx;
                m_player_chunk_z = pcz;
            }
            if (m_options.has_look) {
                m_local_player.state().yaw = glm::radians(m_options.look_yaw_deg);
                m_local_player.state().pitch = glm::radians(m_options.look_pitch_deg);
            }
            if (m_options.photo_fly) {
                m_local_player.state().flying = true;
            }
            if (m_options.dig_pool) {
                // --pool 只在纯场景取景时施工：世界生成没有天然水，这里在相机前方修一个可重复的沙岸水池。
                auto& terrain = m_level.terrain();
                const auto& player = m_local_player.state();
                const int cx = static_cast<int>(std::floor(player.position.x - std::sin(player.yaw) * 22.0F));
                const int cz = static_cast<int>(std::floor(player.position.z - std::cos(player.yaw) * 22.0F));
                const auto topAt = [&](int x, int z) {
                    for (int y = mg::CHUNK_SIZE_Y - 1; y >= 0; --y) {
                        if (terrain.blockAt(x, y, z) != mc::AIR_ID) {
                            return y;
                        }
                    }
                    return 0;
                };
                const int water_level = topAt(cx, cz) - 1;
                const mc::BlockId sand = m_data.Get("mycraft:sand").id;
                const mc::BlockId water = m_data.Get("mycraft:water").id;
                constexpr int kRx = 13;
                constexpr int kRz = 9;
                for (int dz = -kRz - 6; dz <= kRz + 6; ++dz) {
                    for (int dx = -kRx - 8; dx <= kRx + 8; ++dx) {
                        const float r = std::sqrt((static_cast<float>(dx) * dx) / (kRx * kRx) +
                                                  (static_cast<float>(dz) * dz) / (kRz * kRz));
                        if (r > 1.52F) {
                            continue;
                        }
                        const int x = cx + dx;
                        const int z = cz + dz;
                        const int top = topAt(x, z);
                        const auto fill = [&](int from, int to, mc::BlockId id) {
                            for (int y = from; y <= to; ++y) {
                                terrain.setBlock(x, y, z, id);
                            }
                        };
                        if (r <= 1.0F) {
                            const int depth = r < 0.45F ? 3 : (r < 0.80F ? 2 : 1);
                            const int bottom = water_level - depth;
                            fill(bottom + 1, std::max(top, water_level), mc::AIR_ID);
                            fill(bottom, bottom, sand);
                            if (top < bottom) {
                                fill(top + 1, bottom - 1, sand);
                            }
                            fill(bottom + 1, water_level, water);
                        } else {
                            const float t = std::clamp((r - 1.0F) / 0.52F, 0.0F, 1.0F);
                            const float smooth = t * t * (3.0F - 2.0F * t);
                            const int target =
                                static_cast<int>(std::lround(static_cast<float>(water_level + 1) * (1.0F - smooth) +
                                                             static_cast<float>(top) * smooth));
                            if (target > top) {
                                fill(top + 1, target, sand);
                            } else {
                                fill(target + 1, top, mc::AIR_ID);
                                terrain.setBlock(x, target, z, sand);
                            }
                        }
                    }
                }
                g_log.info("photo   : 沙岸水池中心 ({}, {})，水位 {}", cx, cz, water_level);
            }
            m_level.terrain().setAsyncGeneration(true);
        }
    }
    // --host：世界就绪之后才开监听，Welcome 里要带真实的出生点。
    if (m_options.host) {
        m_net_server = std::make_unique<mg::net::NetServer>();
        const mc::Status started = m_net_server->start(
            "0.0.0.0", m_options.net_port, m_session.worldSeed(), m_options.player_name,
            m_local_player.state().position.x, m_local_player.state().position.y, m_local_player.state().position.z);
        if (!started) {
            g_log.error("net     : {}", mc::errorText(started.error()));
            return false;
        }
        g_log.info("net     : 监听 0.0.0.0:{}（种子 {}，出生点 {:.1f},{:.1f},{:.1f}）", m_options.net_port,
                   m_session.worldSeed(), m_local_player.state().position.x, m_local_player.state().position.y,
                   m_local_player.state().position.z);
    }
    // 只是把世界"选进菜单"（没带 --play）不算玩过，退出时不要凭空写档案。
    if (!m_screens.is(mg::client::Screen::Playing)) {
        m_session.setActive(false);
    }

    mg::world::TerrainViewSettings terrain_settings;
    // mipmap_levels 存的是"额外级数"（0..4），图集是 16px，所以总级数 = +1；各向异性关闭时按 1 倍。
    terrain_settings.mipmap_levels = static_cast<std::uint32_t>(std::clamp(m_settings.mipmap_levels, 0, 4)) + 1U;
    terrain_settings.anisotropy = m_settings.anisotropic ? std::max(m_settings.max_anisotropy, 1.0F) : 1.0F;
    terrain_settings.ao_strength = m_settings.ao_strength;
    if (!m_renderer.initializeTerrain(*m_device, m_data, terrain_settings)) {
        g_log.error("terrain  : 渲染初始化失败");
        return false;
    }
    g_log.info("terrain  : 出生点 ({:.1f}, {:.1f}, {:.1f})，区块 {} 个", m_local_player.state().position.x,
               m_local_player.state().position.y, m_local_player.state().position.z, m_level.terrain().chunks().size());
    return true;
}

bool MyCraftClient::initializeRenderersAndUi() {
    m_renderer.initializeWorldRenderers(*m_device, m_data, m_session.worldSeed(), m_ui.state().render_distance);

    // 设置里存过语言就沿用；没存过就用数据层挑的默认（通常是系统语言）。
    if (!m_settings.language.empty() && !m_data.SetLanguage(m_settings.language)) {
        g_log.warn("settings: unknown language '{}', using '{}'", m_settings.language, m_data.Language());
    }
    m_ui.initialize(*m_window, *m_device);

    // 进游戏内就把光标锁进窗口：第一人称视角靠相对位移，光标不锁的话
    // 会贴着屏幕边缘、而且一点击就点到别的窗口上。退回菜单时再放开。
    if (m_screens.is(mg::client::Screen::Playing)) {
        m_window->setRelativeMouse(true);
    }

    // Frame 必须跨帧存活：设置面板直接改 frame.render / frame.window。
    m_ui.frame().width = static_cast<int>(m_device->frameWidth());
    m_ui.frame().height = static_cast<int>(m_device->frameHeight());
    m_ui.frame().render.fov = m_settings.fov;
    m_ui.frame().render.m_aoStrength = m_settings.ao_strength;
    m_ui.frame().render.mipmapLevels = m_settings.mipmap_levels;
    m_ui.frame().render.enableAnisotropic = m_settings.anisotropic;
    m_ui.frame().render.maxAnisotropy = m_settings.max_anisotropy;
    m_ui.frame().window.vsync = m_settings.vsync;
    m_ui.frame().window.fullscreen = m_settings.fullscreen;
    m_ui.frame().window.apitype = static_cast<mg::ui::RenderApi>(m_settings.api);
    m_ui.frame().icon_sheet = buildBlockIconSheet(m_data, m_ui.frame().icon_columns, m_ui.frame().icon_rows);
    g_log.info("ui      : 物品图标 {}×{} 格", m_ui.frame().icon_columns * 16, m_ui.frame().icon_rows * 16);

    // ---- 动作 ----
    m_ui.actions().refresh_worlds = [this]() { m_ui.state().saved_worlds = scanWorlds(); };
    m_ui.actions().set_language = [this](std::string_view code) -> bool {
        if (!m_data.SetLanguage(code)) {
            return false;
        }
        m_ui.state().language = m_data.Language();
        // 立刻落盘：语言是"下次启动要沿用"的设置，不该等玩家点保存。
        if (m_ui.actions().save_settings) {
            m_ui.actions().save_settings();
        }
        return true;
    };
    m_ui.actions().create_world = [](std::string_view name, std::string_view seed) -> std::string {
        return createWorld(name, seed);
    };
    m_ui.actions().delete_world = [](std::string_view id) -> bool { return deleteWorld(id); };
    m_ui.actions().play_world = [this](std::string_view id) -> bool {
        // 真正切换要清区块、重建网格，只能在帧边界做；这里只校验并登记。
        if (!loadWorldMeta(id).has_value()) {
            m_ui.state().status_text = "world not found: " + std::string(id);
            return false;
        }
        m_session.requestWorld(id);
        return true;
    };
    m_ui.actions().connect = [this](std::string_view host, std::uint16_t port) -> bool {
        auto welcome = m_net_client.connect(host, port, m_options.player_name);
        if (!welcome) {
            m_ui.state().status_text = mc::errorText(welcome.error());
            g_log.warn("net     : {}", m_ui.state().status_text);
            return false;
        }
        const std::string id = createNetworkWorld(welcome->seed, welcome->spawn_x, welcome->spawn_z);
        if (id.empty()) {
            m_ui.state().status_text = "failed to stage network world";
            return false;
        }
        m_replication.setLocalPlayerId(welcome->player_id);
        m_replication.remotePlayers().clear();
        m_replication.remotePigs().clear();
        m_replication.announcedPigs().clear();
        m_session.requestWorld(id);
        g_log.info("net     : 已连接 {}:{}（id {}，种子 {}），准备进入 {}", host, port, m_replication.localPlayerId(),
                   welcome->seed, id);
        return true;
    };
    m_ui.actions().enter_game = [this]() { m_screens.show(mg::client::Screen::Playing); };
    m_ui.actions().back_to_menu = [this]() {
        // 联机时回菜单等同断开：服务器那边会收到 PlayerLeft。
        if (m_net_server != nullptr) {
            m_net_server->close();
            m_net_server.reset();
        }
        m_replication.remotePlayers().clear();
        m_replication.remotePigs().clear();
        m_replication.announcedPigs().clear();
        // 先落盘再回菜单：返回菜单后 UI 里的玩家状态会被清掉，晚了就没得存。
        m_session.saveOnLeave();
        m_level.items().clear();
        m_ui.state().ray_hit = decltype(m_ui.state().ray_hit){};
        m_ui.state().has_local_player = false;
        m_ui.state().inventory.fill(mc::ItemStack{});
        m_ui.state().held_item_stack = mc::ItemStack{};
        m_ui.state().hotbar_index = 0;
        // 回菜单时把游戏内面板全部收掉，免得下次进世界带着暂停/背包状态。
        m_ui.state().inventory_open = false;
        m_ui.state().return_to_menu_pending = false;
        m_screens.show(mg::client::Screen::MainMenu);
        m_ui.state().menu_open = false;
    };
    m_ui.actions().save_settings = [this]() {
        Settings next;
        next.render_distance = m_ui.state().render_distance;
        next.lod_render_distance = m_ui.state().lod_render_distance;
        next.enable_lod = m_ui.state().enable_lod;
        next.fov = m_ui.frame().render.fov;
        next.ao_strength = m_ui.frame().render.m_aoStrength;
        next.mipmap_levels = m_ui.frame().render.mipmapLevels;
        next.anisotropic = m_ui.frame().render.enableAnisotropic;
        next.max_anisotropy = m_ui.frame().render.maxAnisotropy;
        next.vsync = m_ui.frame().window.vsync;
        next.fullscreen = m_ui.frame().window.fullscreen;
        next.api = static_cast<int>(m_ui.frame().window.apitype);
        next.language = m_ui.state().language;
        // 键位以 UI 列表为准（它已经包含默认值与用户改动）。
        for (const auto& [action, name] : m_ui.state().key_bindings) {
            next.bindings[action] = name;
        }
        saveSettings(next);
    };
    m_ui.actions().set_fullscreen = [this](bool fullscreen) {
        SDL_SetWindowFullscreen(m_window->nativeHandle(), fullscreen);
        m_applied_fullscreen = fullscreen;
    };
    m_ui.actions().set_player_fly_mode = [this](bool enabled) { m_ui.state().player_fly_mode = enabled; };
    return true;
}

bool MyCraftClient::enterWorld(std::string_view id, const Radii& radii) {
    mg::app::WorldSession session{*m_device,
                                  m_data,
                                  m_ui.state(),
                                  m_renderer,
                                  m_level,
                                  m_local_player.palette(),
                                  m_net_client.connected(),
                                  m_options.model_animation,
                                  m_session,
                                  m_local_player.state()};
    return mg::app::enterWorld(session, id, radii);
}

void MyCraftClient::saveAndShutdown() {
    if (const auto report = m_frame_profiler.flush()) {
        g_log.info("{}", *report);
    }
    m_session.saveOnLeave();
    if (m_net_server != nullptr) {
        m_net_server->close();
        m_net_server.reset();
    }
    // 顺序很重要：先让 GPU 空转、再逐个归还资源，最后才拆设备/窗口。
    // 之前把设备释放留到成员析构（main 返回之后），在 Linux/Mesa 上
    // 会和 SDL 关闭竞态，退出时段错误（Windows 上侥幸没炸）。
    if (m_device) {
        m_device->waitIdle();
    }
    m_renderer.shutdown();
    m_ui.shutdown();
    // 区块工作线程必须在设备/窗口之前停掉，避免它在退出过程中还在读世界。
    m_level.terrain().reset();
    if (m_device) {
        m_device->waitIdle();
        m_device.reset();
    }
    m_window.reset();
    mc::shutdown();
    m_running = false;
}

void MyCraftClient::pollEvents() {
    // 引擎会把翻译后的事件分发给注册的处理器（见 initializeWindowAndDevice）。
    mg::client::FrameProfiler::StageScope scope(m_frame_profiler, mg::client::FrameProfiler::Stage::Poll);
    mc::pollEvents();
}

void MyCraftClient::onEvent(const mc::Event& event) {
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
                if (const auto command = m_input.onWheel(event.wheel_y)) {
                    applyInputCommand(*command);
                }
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

void MyCraftClient::handleKeyPressed(mc::Key key, bool down, bool shift, bool ctrl, bool) {
    // 设置页正在等新键：吞掉这次按键，写进绑定列表并标记待保存。
    if (down && !m_ui.state().rebinding_action.empty()) {
        if (key != mc::Key::Escape) {
            for (auto& [action, name] : m_ui.state().key_bindings) {
                if (action == m_ui.state().rebinding_action) {
                    name = keyName(key);
                    m_ui.state().bindings_dirty = true;
                    m_ui.state().apply_pending = true;
                    break;
                }
            }
        }
        m_ui.state().rebinding_action.clear();
        return;
    }

    if (const auto command = m_input.onKey(key, down, shift, ctrl)) {
        applyInputCommand(*command);
    }
}

void MyCraftClient::applyInputCommand(const mg::client::InputCommand& command) {
    using Kind = mg::client::InputCommand::Kind;
    switch (command.kind) {
        case Kind::ToggleFly:
            m_local_player.state().flying = !m_local_player.state().flying;
            m_local_player.state().velocity = glm::vec3(0.0F);
            break;
        case Kind::ToggleInventory:
            m_ui.state().inventory_open = !m_ui.state().inventory_open;
            m_ui.state().menu_open = false;
            break;
        case Kind::Drop:
            m_local_player.requestDrop(command.drop_all);
            break;
        case Kind::SelectHotbar: {
            m_ui.state().hotbar_index = command.hotbar_index;
            const mc::ItemStack& stack = m_ui.state().inventory[static_cast<std::size_t>(m_ui.state().hotbar_index)];
            g_log.info("选中快捷栏 {}：{}", static_cast<int>(m_ui.state().hotbar_index) + 1,
                       stack.isEmpty() ? "（空）" : m_data.DisplayNameForItem(stack.type));
            break;
        }
        case Kind::HotbarStep:
            m_ui.state().hotbar_index = static_cast<std::uint8_t>(
                (static_cast<int>(m_ui.state().hotbar_index) + command.hotbar_step + mg::ui::kHotbarSize) %
                mg::ui::kHotbarSize);
            break;
        case Kind::Escape:
            if (m_ui.state().inventory_open) {
                m_ui.state().inventory_open = false;
            } else if (m_screens.is(mg::client::Screen::Playing)) {
                m_ui.state().menu_open = !m_ui.state().menu_open;
            }
            break;
        case Kind::TogglePlayerList:
            // Tab 开关在线玩家列表（联机时看名单，单机只有自己）。
            m_show_player_list = !m_show_player_list;
            break;
        case Kind::ToggleDebug:
            m_ui.state().show_debug = !m_ui.state().show_debug;
            break;
        case Kind::ToggleFullscreen: {
            const bool fullscreen = (SDL_GetWindowFlags(m_window->nativeHandle()) & SDL_WINDOW_FULLSCREEN) != 0;
            SDL_SetWindowFullscreen(m_window->nativeHandle(), !fullscreen);
            m_ui.frame().window.fullscreen = !fullscreen;
            m_applied_fullscreen = !fullscreen;
            break;
        }
        case Kind::Break:
            m_local_player.requestBreak();
            break;
        case Kind::Place:
            m_local_player.requestPlace();
            break;
    }
}

void MyCraftClient::handleMouseMoved(float dx, float dy) {
    if (m_ui.state().menu_open || m_ui.state().inventory_open) {
        return;
    }
    m_input.addLook(dx, dy);
}

void MyCraftClient::handleMouseButton(mc::MouseButton button, bool pressed) {
    if (const auto command = m_input.onMouseButton(button, pressed)) {
        applyInputCommand(*command);
    }
}

void MyCraftClient::updateWorldSwitching() {
    mg::client::FrameProfiler::StageScope scope(m_frame_profiler, mg::client::FrameProfiler::Stage::WorldSwitch);
    // 游戏内"保存并退出"按钮只置了标志（Ui 不直接回调），在这里统一收口：
    // 先写盘再切状态，避免菜单页把玩家数据清掉之后才去存。
    if (m_ui.state().return_to_menu_pending) {
        m_ui.state().return_to_menu_pending = false;
        m_ui.actions().back_to_menu();
    }
    // 菜单里点了"进入世界"：在帧边界一次换完。清区块 + 重建网格要等上一帧
    // 提交完（waitIdle），否则被释放的顶点缓冲可能还挂在 in-flight 命令里。
    if (const auto next = m_session.takePendingWorld()) {
        m_session.saveBeforeSwitch();
        m_device->waitIdle();
        if (!enterWorld(*next, makeRadii(m_options, m_ui.state().render_distance))) {
            // 打开失败就退回菜单，别让玩家停在"点了没反应"。
            m_screens.show(mg::client::Screen::MainMenu);
            m_ui.state().status_text = "failed to open world: " + *next;
        }
    }
}

void MyCraftClient::applyPendingSettings() {
    if (m_pending_quality) {
        m_pending_quality = false;
        // AO 只改 push constant；mipmap/各向异性要重建图集纹理（16px 图集最多 5 级）。
        m_renderer.applyTerrainAoStrength(m_ui.frame().render.m_aoStrength);
        const auto quality_mips = static_cast<std::uint32_t>(std::clamp(m_ui.frame().render.mipmapLevels, 0, 4)) + 1U;
        const float quality_aniso =
            m_ui.frame().render.enableAnisotropic ? std::max(m_ui.frame().render.maxAnisotropy, 1.0F) : 1.0F;
        if (!m_renderer.applyTerrainAtlasSampling(*m_device, quality_mips, quality_aniso)) {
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
            m_ui.frame().window.vsync = m_applied_vsync;
        }
    }
}

void MyCraftClient::applyDebugOptions() {
    mg::client::FrameProfiler::StageScope scope(m_frame_profiler, mg::client::FrameProfiler::Stage::Debug);
    // 读帧号而不是按键：headless 下没有人能按键，调试链路必须能被脚本驱动。
    if (m_options.dig && m_options.headless && m_frame_index == 2U) {
        // 低头 83°，一定打脚下方块。
        m_local_player.state().pitch = -1.45F;
        m_local_player.requestBreak();
    }
    if (m_options.place_test && m_options.headless && m_frame_index == 3U) {
        // 挖完那一格正好是玩家脚下的空间，直接放回去会被"不能塞进自己"挡住；
        // 先把玩家抬高一格，再照脚下放，才能验到放置链路本身。
        m_local_player.state().position.y += 1.0F;
        m_local_player.state().velocity.y = 0.0F;
        m_local_player.state().pitch = -1.45F;
        m_local_player.requestPlace();
    }
    if (m_options.drop_test && m_options.headless && m_frame_index == 2U) {
        // 模拟按 Q 丢出整组物品。稍微低头，让飞行中的方块落在视野中段，
        // 截图能同时看到轨迹与落地后的样子。
        m_local_player.state().pitch = -0.35F;
        m_local_player.requestDrop(true);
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

void MyCraftClient::update(float seconds) {
    mg::client::FrameProfiler::StageScope scope(m_frame_profiler, mg::client::FrameProfiler::Stage::Update);
    (void)seconds;
    // 以时钟实测值为准：main 传进来的 deltaTime() 是上一帧结果，第一帧会是 0。
    const float measured = static_cast<float>(m_clock.tick());
    m_profiled_frame_ms = static_cast<double>(measured) * 1000.0;
    m_ui.frame().width = static_cast<int>(m_device->frameWidth());
    m_ui.frame().height = static_cast<int>(m_device->frameHeight());
    m_ui.state().fps = measured > 0.0F ? static_cast<float>(1.0 / measured) : 0.0F;
    m_ui.state().frame_ms = measured * 1000.0F;
    // 卡顿一帧就把人埋进地里：dt 截断到 100ms，和物理步长无关，但足够稳。
    const float dt = static_cast<float>(std::min(measured, 0.1F));
    m_delta_seconds = dt;
    m_animation_time_seconds += dt;
    // 昼夜循环推进：与水面秒表分开走，--time 和 --tod 互不影响。
    m_time_of_day = mg::world::advanceTimeOfDay(m_time_of_day, dt);
    m_ui.state().time_of_day = m_time_of_day;

    // 设置面板的视距滑块随时可能变：可见半径与流式半径每帧重算一次。
    m_radii = makeRadii(m_options, m_ui.state().render_distance);
    updateWorldSwitching();
    applyDebugOptions();

    m_playing = m_screens.is(mg::client::Screen::Playing);
    // 暂停或开背包时把鼠标还给系统：点按钮、拖物品都要真的光标。
    m_accepts_input = m_playing && !m_ui.state().menu_open && !m_ui.state().inventory_open;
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

void MyCraftClient::updatePlayer(float dt) {
    mg::client::FrameProfiler::StageScope scope(m_frame_profiler, mg::client::FrameProfiler::Stage::Player);
    if (m_options.spin_degrees != 0.0F) {
        m_local_player.state().yaw += glm::radians(m_options.spin_degrees) * dt * 60.0F;
    }
    m_input.updatePlayerInput(m_options.walk && m_options.headless, m_local_player.state().flying);

    if (!m_level.terrain().ready()) {
        return;
    }
    // 暂停或开背包时冻结玩家（否则暂停着还会被重力往下拽），但流式加载照旧，
    // 这样恢复时脚下方块已经就位。点击请求也要丢，不能在恢复后补放。
    if (m_accepts_input) {
        mg::player::update(m_local_player.state(), m_input.playerInput(), dt, m_level.terrain());
    }
    m_input.clearLook();

    m_player_chunk_x =
        mg::world::worldToChunk(static_cast<int>(std::floor(m_local_player.state().position.x)), mg::CHUNK_SIZE_X);
    m_player_chunk_z =
        mg::world::worldToChunk(static_cast<int>(std::floor(m_local_player.state().position.z)), mg::CHUNK_SIZE_Z);

    m_ui.state().player_position = m_local_player.state().position;
    m_ui.state().player_yaw = m_local_player.state().yaw;
    m_ui.state().player_pitch = m_local_player.state().pitch;
    m_ui.state().has_local_player = true;
}

void MyCraftClient::updateTerrain(float dt) {
    mg::client::FrameProfiler::StageScope scope(m_frame_profiler, mg::client::FrameProfiler::Stage::Terrain);
    if (!m_level.terrain().ready()) {
        return;
    }
    m_level.terrain().ensureAround(m_player_chunk_x, m_player_chunk_z, m_radii.stream);
    // 先补新的、再扔旧的：反过来的话，重建网格的那一帧相邻区块会读到空气。
    m_level.terrain().trim(m_player_chunk_x, m_player_chunk_z, m_radii.stream + 1);
    // 后台生成的结果在这里并入：套覆盖层、算光照、接边界光，然后交给 sync 建网格。
    const std::uint64_t stream_begin = mc::nowNanoseconds();
    {
        mg::client::FrameProfiler::StageScope stream_scope(m_frame_profiler, mg::client::FrameProfiler::Stage::Stream);
        m_level.terrain().pumpGeneration();
    }
    const double stream_ms = static_cast<double>(mc::nowNanoseconds() - stream_begin) / 1.0e6;
    m_stream_stats.ms_sum += stream_ms;
    m_stream_stats.ms_max = std::max(m_stream_stats.ms_max, static_cast<float>(stream_ms));
    ++m_stream_stats.frames;
    // 远景 LOD 在主线程按帧预算补单元；关掉开关时传 0（已建好的保留，不主动删）。
    if (m_renderer.lodReady()) {
        const int lod_distance =
            m_ui.state().enable_lod ? std::clamp(m_ui.state().lod_render_distance, std::max(m_radii.view, 1), 64) : 0;
        {
            mg::client::FrameProfiler::StageScope lod_scope(m_frame_profiler, mg::client::FrameProfiler::Stage::Lod);
            m_renderer.updateLod(*m_device, m_local_player.state().position, m_radii.view, lod_distance);
        }
    }
    // 流式半径与可视半径分开之后，这两个数字不再相等，值得在启动日志里留痕。
    if (m_radii.view != m_last_view_radius || m_radii.stream != m_last_stream_radius) {
        m_last_view_radius = m_radii.view;
        m_last_stream_radius = m_radii.stream;
        g_log.info("view    : 可见 {} 区块 / 流式 {} 区块（内存 {} 块；设置请求 {}）", m_radii.view, m_radii.stream,
                   m_level.terrain().chunks().size(), m_ui.state().render_distance);
    }
    {
        mg::client::FrameProfiler::StageScope sync_scope(m_frame_profiler,
                                                         mg::client::FrameProfiler::Stage::SyncTerrain);
        m_renderer.syncTerrain(*m_device, m_level.terrain());
        m_level.terrain().clearDirty();
    }
    m_ui.state().world_chunk_count = static_cast<int>(m_level.terrain().chunks().size());

    // 自动落盘：挖/放很密集，每帧写盘会拖慢；只在有改动且满 10 秒时写一次。
    {
        mg::client::FrameProfiler::StageScope autosave_scope(m_frame_profiler,
                                                             mg::client::FrameProfiler::Stage::Autosave);
        m_session.updateAutosave(dt, m_level.terrain().revision());
    }
}

void MyCraftClient::updateInteraction() {
    mg::client::FrameProfiler::StageScope scope(m_frame_profiler, mg::client::FrameProfiler::Stage::Interaction);
    if (!m_level.terrain().ready()) {
        return;
    }
    if (!m_accepts_input) {
        m_local_player.clearRequests();
    }
    if (m_local_player.breakRequested() || m_local_player.placeRequested()) {
        const glm::vec3 origin = mg::player::eye(m_local_player.state());
        const glm::vec3 direction = mg::player::forward(m_local_player.state());

        // 左键优先打猪：沿视线对每只猪做 AABB（0.9 高、0.45 半宽）slab 测试。
        // 命中就消耗这次左键，不再往下走挖方块。
        if (m_local_player.breakRequested()) {
            std::optional<std::size_t> pig_target;
            float best_t = kReachDistance;
            const auto& pigs = m_level.pigs().pigs();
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
                m_local_player.setHandSwing(1.0F);
                const glm::vec3 pig_center = m_level.pigs().pigs()[*pig_target].position + glm::vec3(0.0F, 0.45F, 0.0F);
                damagePig(*pig_target, pig_center - origin);
                m_local_player.clearBreak();
            }
        }
        const mg::world::RayHit hit = mg::world::raycastBlocks(m_level.terrain(), origin, direction, kReachDistance);
        if (!hit.hit) {
            g_log.info("射线未命中（eye {:.2f},{:.2f},{:.2f} dir {:.2f},{:.2f},{:.2f}）", origin.x, origin.y, origin.z,
                       direction.x, direction.y, direction.z);
        }
        // 有目标就挥一下手（旧客户端也是点左/右键才有动作）。
        if (m_local_player.breakRequested() || m_local_player.placeRequested()) {
            m_local_player.setHandSwing(1.0F);
        }
        if (hit.hit) {
            if (m_local_player.breakRequested()) {
                const mc::BlockId broken = m_level.terrain().blockAt(hit.block.x, hit.block.y, hit.block.z);
                if (m_net_client.connected()) {
                    // 客户端不直接改世界：等 host 的 BlockEdit 回显后再写。
                    m_net_client.requestEdit(mg::net::EditAction::Break, hit.block.x, hit.block.y, hit.block.z,
                                             mc::AIR_ID);
                    g_log.info("挖掉请求 ({}, {}, {})", hit.block.x, hit.block.y, hit.block.z);
                } else if (broken != mc::AIR_ID) {
                    g_log.info("挖掉 ({}, {}, {})", hit.block.x, hit.block.y, hit.block.z);
                    m_level.terrain().setBlock(hit.block.x, hit.block.y, hit.block.z, mc::AIR_ID);
                    recordBlockEdit(hit.block.x, hit.block.y, hit.block.z, mc::AIR_ID, false);
                    // 掉落物：方块对应的物品掉在原地。底心放在方块上表面，
                    // 物品自己会先弹一下再落定。联机时只有 host 生成掉落物
                    // （客户端没有权威状态，生成出来也无法同步）。
                    const mc::ItemId dropped = m_data.GetItemForBlock(broken);
                    if (dropped != mc::NO_ITEM) {
                        const mc::ItemStack stack = mc::MakeItemStack(m_data, dropped, 1);
                        const glm::vec3 at = glm::vec3(hit.block) + glm::vec3(0.5F, 0.0F, 0.5F);
                        const std::uint16_t item_id = m_level.items().spawnItem(at, stack);
                        // host 生成掉落物后广播：客户端只镜像，不自己生成。
                        if (item_id != 0U) {
                            const auto payload = mg::net::encodeItemSpawn(item_id, at.x, at.y, at.z, stack.type,
                                                                            static_cast<std::uint16_t>(stack.count));
                            broadcast(payload);
                        }
                        g_log.info("dropped : {}（场上 {} 件掉落物）", m_data.DisplayNameForItem(dropped),
                                   m_level.items().items().size());
                    }
                }
            } else {
                const glm::ivec3 target = hit.block + hit.normal;
                // 放置的内容来自快捷栏那一格：物品的 placeBlock 才是方块 id。
                // 这样数字键/滚轮/点快捷栏/背包拖拽最终都走同一个来源。
                const mc::ItemStack& stack = m_ui.state().inventory[static_cast<std::size_t>(m_ui.state().hotbar_index)];
                const mc::BlockId place_id = stack.isEmpty() ? mc::AIR_ID : m_data.GetItem(stack.type).placeBlock;
                // 不能把方块放进自己身体里。
                const bool blocked = mg::player::overlapsBlock(m_local_player.state(), target);
                if (place_id != mc::AIR_ID && !blocked &&
                    m_level.terrain().blockAt(target.x, target.y, target.z) == mc::AIR_ID) {
                    g_log.info("放置 ({}, {}, {})，方块 {}", target.x, target.y, target.z,
                               m_data.DisplayNameForItem(stack.type));
                    if (m_net_client.connected()) {
                        m_net_client.requestEdit(mg::net::EditAction::Place, target.x, target.y, target.z, place_id);
                    } else {
                        m_level.terrain().setBlock(target.x, target.y, target.z, place_id);
                        recordBlockEdit(target.x, target.y, target.z, place_id, false);
                    }
                } else if (place_id == mc::AIR_ID) {
                    g_log.info("放置失败：快捷栏 {} 不是可放置的方块", static_cast<int>(m_ui.state().hotbar_index) + 1);
                } else {
                    g_log.info("放置失败：{}", blocked ? "会和玩家重叠" : "目标格不是空气");
                }
            }
        }
        m_local_player.clearBreak();
        m_local_player.clearPlace();
    }

    // Q 丢出物品：从眼睛位置沿视线方向抛出，带一点上抛初速，
    // 这样物品不会贴着脚边卡住。数量按 Shift/Ctrl 决定。
    if (m_local_player.dropRequested()) {
        const bool drop_all = m_local_player.dropAllRequested();
        m_local_player.clearDrop();
        mc::ItemStack& held = m_ui.state().inventory[static_cast<std::size_t>(m_ui.state().hotbar_index)];
        if (!held.isEmpty()) {
            const int drop_count = drop_all ? held.count : 1;
            mc::ItemStack dropped = held;
            dropped.count = std::min(drop_count, held.count);
            held.count -= dropped.count;
            if (held.count <= 0) {
                held = mc::ItemStack{};
            }
            const glm::vec3 spawn =
                mg::player::eye(m_local_player.state()) + mg::player::forward(m_local_player.state()) * 0.4F;
            const glm::vec3 forward_speed = mg::player::forward(m_local_player.state()) * 4.0F;
            if (m_net_client.connected()) {
                // 客户端不持权威实体：请求 host 生成，等 ItemSpawn 回来再镜像。
                m_net_client.requestDrop(spawn.x, spawn.y, spawn.z, forward_speed.x, forward_speed.y + 1.5F,
                                         forward_speed.z, dropped.type, static_cast<std::uint16_t>(dropped.count));
                g_log.info("丢掉请求 : {} ×{}", m_data.DisplayNameForItem(dropped.type), dropped.count);
            } else {
                const std::uint16_t item_id =
                    m_level.items().spawnItem(spawn, dropped, forward_speed + glm::vec3(0.0F, 1.5F, 0.0F));
                if (item_id != 0U) {
                    const auto payload = mg::net::encodeItemSpawn(item_id, spawn.x, spawn.y, spawn.z, dropped.type,
                                                                    static_cast<std::uint16_t>(dropped.count));
                    broadcast(payload);
                }
                g_log.info("丢掉 : {} ×{}（快捷栏 {}，剩 {} 件掉落物）", m_data.DisplayNameForItem(dropped.type),
                           dropped.count, static_cast<int>(m_ui.state().hotbar_index) + 1,
                           m_level.items().items().size());
            }
        }
    }
}

void MyCraftClient::broadcast(std::span<const std::byte> payload) {
    if (m_net_server != nullptr && m_net_server->running()) {
        m_net_server->broadcast(payload);
    }
}

void MyCraftClient::recordBlockEdit(int x, int y, int z, mc::BlockId id, bool local_only) {
    if (local_only) {
        return;
    }
    const auto payload = mg::net::encodeBlockEdit(x, y, z, id);
    broadcast(payload);
}

bool MyCraftClient::damagePig(std::size_t index, glm::vec3 direction) {
    if (index >= m_level.pigs().pigs().size()) {
        return false;
    }
    const std::uint16_t net_id = m_level.pigs().pigs()[index].net_id;
    const bool died = m_level.pigs().hit(index, direction);
    if (!died) {
        g_log.info("猪受击：剩 {} 血，闪红 {:.2f}s", m_level.pigs().pigs()[index].health,
                   m_level.pigs().pigs()[index].flash_seconds);
        return false;
    }
    const glm::vec3 center = m_level.pigs().pigs()[index].position + glm::vec3(0.0F, 0.45F, 0.0F);
    if (net_id != 0U) {
        const auto payload = mg::net::encodePigDespawn(net_id);
        broadcast(payload);
        m_replication.announcedPigs().erase(net_id);
    }
    const mc::ItemDefinition* pork_def = m_data.FindItem("mycraft:porkchop");
    if (pork_def != nullptr) {
        const mc::ItemId pork = pork_def->id;
        const std::uint16_t item_id = m_level.items().spawnItem(center, mc::MakeItemStack(m_data, pork, 1));
        if (item_id != 0U) {
            const auto payload = mg::net::encodeItemSpawn(item_id, center.x, center.y, center.z, pork, 1);
            broadcast(payload);
        }
    }
    m_level.pigs().erase(index);
    g_log.info("猪被击杀：掉落 Porkchop（场上 {} 件掉落物）", m_level.items().items().size());
    return true;
}

void MyCraftClient::updateEntities(float dt) {
    mg::client::FrameProfiler::StageScope scope(m_frame_profiler, mg::client::FrameProfiler::Stage::Entities);
    if (!m_level.terrain().ready()) {
        return;
    }
    // 掉落物：先推进物理，再从眼睛位置拾取。放在 sync 之后，
    // 这样本帧刚挖出来的掉落物第一帧就会往下落。
    m_level.items().update(dt, m_level.terrain());
    // 猪也一样：物理与 AI 都依赖已就绪的区块，放在 clearDirty 之后。
    m_level.pigs().update(dt, m_level.terrain());

    // host 的猪要先广播"出现"，之后才轮得到状态；客户端不发。
    if (m_net_server != nullptr && m_net_server->running()) {
        for (mg::entity::PigWorld::Pig& pig : m_level.pigs().pigsMutable()) {
            if (pig.net_id == 0U) {
                pig.net_id = m_replication.allocatePigId();
            }
            if (m_replication.announcedPigs().insert(pig.net_id).second) {
                const auto payload = mg::net::encodePigSpawn(pig.net_id, pig.position.x, pig.position.y,
                                                               pig.position.z, pig.yaw_degrees);
                m_net_server->broadcast(payload);
                g_log.info("猪      : 同步 id {}（场上 {} 只）", pig.net_id, m_level.pigs().pigs().size());
            }
        }
    }

    // --hit-pig：等 AI 跑两帧（位置稳定）后一次性结算 N 下，方便截图看闪红与掉落。
    if (m_options.hit_pig > 0 && m_frame_index == 2U) {
        for (int i = 0; i < m_options.hit_pig && !m_level.pigs().pigs().empty(); ++i) {
            damagePig(0, glm::vec3(0.0F, 0.0F, 1.0F));
        }
    }

    // --spawn-item：在玩家侧边生成一件物品并广播（仅 host/单机，客户端没有实体权威）。
    if (!m_options.spawn_item.empty() && !m_net_client.connected() && m_frame_index == 2U) {
        if (const mc::ItemDefinition* def = m_data.FindItem(m_options.spawn_item)) {
            const glm::vec3 at = m_local_player.state().position + glm::vec3(3.0F, 1.0F, 0.0F);
            const mc::ItemStack stack = mc::MakeItemStack(m_data, def->id, 1);
            const std::uint16_t id = m_level.items().spawnItem(at, stack);
            if (id != 0U) {
                const auto payload = mg::net::encodeItemSpawn(id, at.x, at.y, at.z, stack.type,
                                                                static_cast<std::uint16_t>(stack.count));
                broadcast(payload);
            }
            g_log.info("spawn   : {} ×1（id {}，场上 {} 件）", m_data.DisplayNameForItem(def->id), id,
                       m_level.items().items().size());
        } else {
            g_log.warn("spawn   : 找不到物品 {}", m_options.spawn_item);
        }
    }

    const glm::vec3 eye = mg::player::eye(m_local_player.state());
    if (m_net_client.connected()) {
        // 客户端不自己拾取：发请求，等 host 判定后回 ItemTaken 再入包。
        for (const mg::entity::DroppedItem& item : m_level.items().items()) {
            if (item.age < mg::entity::EntityWorld::kPickupDelay) {
                continue;
            }
            if (glm::length(item.position - eye) > mg::entity::EntityWorld::kPickupRadius) {
                continue;
            }
            if (!m_replication.pendingPickups().insert(item.id).second) {
                continue;  // 这件已经请求过，别每帧刷屏。
            }
            m_net_client.requestPickup(item.id);
            g_log.info("掉落物  : 请求拾取 id {}（距离 {:.2f}）", item.id, glm::length(item.position - eye));
            break;
        }
    } else {
        // 单机或 host：本地拾取，host 把被拾走的 id 广播给客户端删镜像。
        std::vector<std::uint16_t> before;
        before.reserve(m_level.items().items().size());
        for (const mg::entity::DroppedItem& item : m_level.items().items()) {
            before.push_back(item.id);
        }
        const std::size_t picked =
            m_level.items().pickupInto(eye, m_ui.state().inventory.data(), m_ui.state().inventory.size(), m_data);
        if (picked > 0U) {
            for (const std::uint16_t id : before) {
                if (m_level.items().findItem(id) == nullptr) {
                    const auto payload = mg::net::encodeItemDespawn(id);
                    broadcast(payload);
                }
            }
            g_log.info("pickup  : {} 件物品入包（剩 {} 件掉落物）", picked, m_level.items().items().size());
        }
    }

    // 远端猪的动画相位本地推进：位置/朝向跟 host，但走路动画不必等网络。
    if (m_net_client.connected()) {
        for (auto& [id, view] : m_replication.remotePigs()) {
            view.animation_seconds += dt;
        }
    }

    if (m_options.headless && m_frame_index < 2U) {
        g_log.info("player  : ({:.2f}, {:.2f}, {:.2f}) ground={} 区块 {}", m_local_player.state().position.x,
                   m_local_player.state().position.y, m_local_player.state().position.z,
                   m_local_player.state().on_ground, m_level.terrain().chunks().size());
    }

    // HUD 与准星高亮都从这里的数据源读：has_local_player 不置 true 时 UI 会
    // 一律按 0 画（HUD 的 XYZ/Yaw 就是这么一直显示 0 的）。射线每帧重打一次，
    // 开销最多 6 格体素，比让 UI 自己持有世界引用干净。
    m_ui.state().has_local_player = true;
    m_ui.state().world_chunk_count = static_cast<int>(m_level.terrain().chunks().size());
    m_ui.state().lod_unit_count = m_renderer.lodUnitCount();
    const mg::world::RayHit hud_hit =
        mg::world::raycastBlocks(m_level.terrain(), eye, mg::player::forward(m_local_player.state()), kReachDistance);
    m_ui.state().ray_hit.hit = hud_hit.hit;
    if (hud_hit.hit) {
        m_ui.state().ray_hit.bx = hud_hit.block.x;
        m_ui.state().ray_hit.by = hud_hit.block.y;
        m_ui.state().ray_hit.bz = hud_hit.block.z;
        m_ui.state().ray_hit.nx = hud_hit.normal.x;
        m_ui.state().ray_hit.ny = hud_hit.normal.y;
        m_ui.state().ray_hit.nz = hud_hit.normal.z;
        m_ui.state().ray_hit.dist = glm::length(glm::vec3(hud_hit.block) - eye);
        m_ui.state().ray_target_block = m_level.terrain().blockAt(hud_hit.block.x, hud_hit.block.y, hud_hit.block.z);
    } else {
        m_ui.state().ray_hit = decltype(m_ui.state().ray_hit){};
        m_ui.state().ray_target_block = mc::AIR_ID;
    }
}

void MyCraftClient::syncNetwork(float dt) {
    mg::client::FrameProfiler::StageScope scope(m_frame_profiler, mg::client::FrameProfiler::Stage::Network);
    if (m_net_server != nullptr && m_net_server->running()) {
        mg::net::ServerEvents events;
        m_net_server->pump(dt, events);
        for (const mg::net::RemotePlayerState& remote : events.states) {
            m_replication.remotePlayers()[remote.id] = remote;
            // 新状态到达时把插值起点推到"当前显示点"，避免远端玩家瞬移。
            RemotePlayerView& view = m_replication.remotePlayerViews()[remote.id];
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
            m_replication.remotePlayers().erase(left);
            m_replication.remotePlayerViews().erase(left);
            m_replication.playerNames().erase(left);
        }
        for (const mg::net::PlayerJoined& joined : events.joined) {
            m_replication.remotePlayers()[joined.id] = mg::net::RemotePlayerState{};
            m_replication.remotePlayers()[joined.id].id = joined.id;
            m_replication.playerNames()[joined.id] = joined.name;
            g_log.info("net     : {} 加入（在线 {}）", joined.name, m_net_server->peerCount());
            // 晚加入的客户端没有历史改动：把 host 世界里的覆盖层补发一遍，
            // 否则它看到的挖/放与其他人不一致。
            std::size_t sent = 0;
            for (const mg::world::TerrainWorld::BlockEdit& edit : m_level.terrain().edits()) {
                if (m_net_server->sendTo(joined.id, mg::net::encodeBlockEdit(edit.x, edit.y, edit.z, edit.id))) {
                    ++sent;
                }
            }
            if (sent > 0U) {
                g_log.info("net     : 向 {} 补发 {} 处方块改动", joined.name, sent);
            }
            // 掉落物也要补：晚加入的人否则看不到地上已有的东西。
            std::size_t items_sent = 0;
            for (const mg::entity::DroppedItem& item : m_level.items().items()) {
                const auto payload =
                    mg::net::encodeItemSpawn(item.id, item.position.x, item.position.y, item.position.z,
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
            for (mg::entity::PigWorld::Pig& pig : m_level.pigs().pigsMutable()) {
                if (pig.net_id == 0U) {
                    pig.net_id = m_replication.allocatePigId();
                    const auto payload = mg::net::encodePigSpawn(pig.net_id, pig.position.x, pig.position.y,
                                                                   pig.position.z, pig.yaw_degrees);
                    m_net_server->broadcast(payload);
                }
                const auto payload = mg::net::encodePigSpawn(pig.net_id, pig.position.x, pig.position.y,
                                                               pig.position.z, pig.yaw_degrees);
                if (m_net_server->sendTo(joined.id, payload)) {
                    ++pigs_sent;
                }
            }
            if (pigs_sent > 0U) {
                g_log.info("net     : 向 {} 补发 {} 只猪", joined.name, pigs_sent);
            }
        }
        for (const mg::net::BlockEditRequest& request : events.edits) {
            // 只接受离该玩家上报位置 8 格内的改动，挡住越权/手滑。
            const auto peer = m_replication.remotePlayers().find(request.player_id);
            const glm::vec3 reference = peer != m_replication.remotePlayers().end()
                                            ? glm::vec3(peer->second.x, peer->second.y, peer->second.z)
                                            : m_local_player.state().position;
            const glm::vec3 target(static_cast<float>(request.x), static_cast<float>(request.y),
                                   static_cast<float>(request.z));
            if (glm::length(target - reference) > 8.0F) {
                continue;
            }
            const mc::BlockId block = request.action == mg::net::EditAction::Break ? mc::AIR_ID : request.block;
            if (!m_level.terrain().setBlock(request.x, request.y, request.z, block)) {
                continue;
            }
            // 权威结果广播给所有人（包括请求者：它要等回显才写本地世界）。
            const auto payload = mg::net::encodeBlockEdit(request.x, request.y, request.z, block);
            m_net_server->broadcast(payload);
        }
        // 掉落物拾取请求：host 判定距离后删实体，请求者收 ItemTaken 入包，其余人收 ItemDespawn。
        for (const mg::net::ItemPickupRequest& request : events.item_requests) {
            const mg::entity::DroppedItem* item = m_level.items().findItem(request.id);
            if (item == nullptr) {
                continue;
            }
            const auto peer = m_replication.remotePlayers().find(request.player_id);
            const glm::vec3 reference = peer != m_replication.remotePlayers().end()
                                            ? glm::vec3(peer->second.x, peer->second.y + 1.0F, peer->second.z)
                                            : m_local_player.state().position;
            if (glm::length(item->position - reference) > mg::entity::EntityWorld::kPickupRadius + 2.0F) {
                continue;
            }
            const std::uint16_t type = item->stack.type;
            const std::uint16_t count = static_cast<std::uint16_t>(item->stack.count);
            if (!m_level.items().removeItem(request.id)) {
                continue;
            }
            m_net_server->sendTo(request.player_id, mg::net::encodeItemTaken(request.id, type, count));
            m_net_server->broadcastExcept(mg::net::encodeItemDespawn(request.id), request.player_id);
            g_log.info("net     : 玩家 {} 拾取 id {}（{} ×{}）", request.player_id, request.id,
                       m_data.DisplayNameForItem(type), count);
        }
        // 客户端丢物品请求：同样按距离校验，由 host 生成实体并广播新 id。
        for (const mg::net::ItemDropRequest& request : events.item_drops) {
            const auto peer = m_replication.remotePlayers().find(request.player_id);
            const glm::vec3 reference = peer != m_replication.remotePlayers().end()
                                            ? glm::vec3(peer->second.x, peer->second.y, peer->second.z)
                                            : m_local_player.state().position;
            const glm::vec3 at(request.x, request.y, request.z);
            if (glm::length(at - reference) > 4.0F) {
                continue;
            }
            const mc::ItemStack stack = mc::MakeItemStack(m_data, request.type, static_cast<int>(request.count));
            const std::uint16_t item_id =
                m_level.items().spawnItem(at, stack, glm::vec3(request.vx, request.vy, request.vz));
            if (item_id != 0U) {
                const auto payload = mg::net::encodeItemSpawn(item_id, at.x, at.y, at.z, stack.type,
                                                                static_cast<std::uint16_t>(stack.count));
                m_net_server->broadcast(payload);
            }
        }
        // 猪的状态按 10Hz 广播；客户端不跑 AI，只把镜像相位往前推。
        m_replication.setPigStateTimer(m_replication.pigStateTimer() + dt);
        if (m_replication.pigStateTimer() >= kPigStateIntervalSeconds) {
            m_replication.setPigStateTimer(0.0F);
            for (const mg::entity::PigWorld::Pig& pig : m_level.pigs().pigs()) {
                if (pig.net_id == 0U) {
                    continue;
                }
                const auto payload = mg::net::encodePigState(pig.net_id, pig.position.x, pig.position.y,
                                                               pig.position.z, pig.yaw_degrees);
                m_net_server->broadcast(payload);
            }
        }
    }

    if (m_net_client.connected()) {
        mg::net::ClientEvents events;
        m_net_client.pump(events);
        for (const mg::net::RemotePlayerState& remote : events.states) {
            m_replication.remotePlayers()[remote.id] = remote;
            RemotePlayerView& view = m_replication.remotePlayerViews()[remote.id];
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
            m_replication.remotePlayers().erase(left);
            m_replication.remotePlayerViews().erase(left);
            m_replication.playerNames().erase(left);
        }
        for (const mg::net::PlayerJoined& joined : events.joined) {
            m_replication.remotePlayers()[joined.id] = mg::net::RemotePlayerState{};
            m_replication.remotePlayers()[joined.id].id = joined.id;
            m_replication.playerNames()[joined.id] = joined.name;
        }
        for (const mg::net::BlockEdit& edit : events.edits) {
            // 远处还没加载的区块先记下来，等区块流式加载后再重试；
            // 直接丢弃会让晚加入的客户端永久缺少历史改动。
            if (!m_level.terrain().setBlock(edit.x, edit.y, edit.z, edit.block) &&
                m_replication.pendingEdits().size() < 4096U) {
                m_replication.pendingEdits().push_back(edit);
            }
        }
        for (auto it = m_replication.pendingEdits().begin(); it != m_replication.pendingEdits().end();) {
            if (m_level.terrain().setBlock(it->x, it->y, it->z, it->block)) {
                it = m_replication.pendingEdits().erase(it);
            } else {
                ++it;
            }
        }
        // 掉落物镜像：spawn 用服务端 id，despawn/taken 时删本地镜像。
        for (const mg::net::ItemSpawn& spawn : events.item_spawns) {
            const mc::ItemStack stack = mc::MakeItemStack(m_data, spawn.type, static_cast<int>(spawn.count));
            if (m_level.items().spawnItemWithId(spawn.id, glm::vec3(spawn.x, spawn.y, spawn.z), stack) != 0U) {
                g_log.info("掉落物  : 镜像 id {} {} ×{}（场上 {}）", spawn.id, m_data.DisplayNameForItem(spawn.type),
                           spawn.count, m_level.items().items().size());
            }
        }
        for (const std::uint16_t id : events.item_despawns) {
            m_level.items().removeItem(id);
            m_replication.pendingPickups().erase(id);
        }
        for (const mg::net::ItemTaken& taken : events.item_taken) {
            m_replication.pendingPickups().erase(taken.id);
            if (m_level.items().giveItem(taken.id, m_ui.state().inventory.data(), m_ui.state().inventory.size(),
                                         m_data)) {
                g_log.info("pickup  : 收到 {} ×{} 入包（剩 {} 件掉落物）", m_data.DisplayNameForItem(taken.type),
                           taken.count, m_level.items().items().size());
            } else {
                // 本地没有这件镜像（或背包满）：兜底补进背包，避免物品凭空消失。
                const mc::ItemStack stack = mc::MakeItemStack(m_data, taken.type, taken.count);
                std::size_t slot = m_ui.state().inventory.size();
                for (std::size_t i = 0; i < m_ui.state().inventory.size(); ++i) {
                    if (m_ui.state().inventory[i].isEmpty()) {
                        slot = i;
                        break;
                    }
                }
                if (slot < m_ui.state().inventory.size()) {
                    m_ui.state().inventory[slot] = stack;
                    g_log.info("pickup  : 兜底入包 {} ×{}", m_data.DisplayNameForItem(taken.type), taken.count);
                }
            }
        }
        for (const mg::net::PigSpawn& spawn : events.pig_spawns) {
            m_replication.remotePigs()[spawn.id] =
                RemotePigView{glm::vec3(spawn.x, spawn.y, spawn.z), spawn.yaw_degrees, 0.0F};
            g_log.info("猪      : 镜像 id {}（场上 {} 只）", spawn.id, m_replication.remotePigs().size());
        }
        for (const mg::net::PigState& state_msg : events.pig_states) {
            const auto it = m_replication.remotePigs().find(state_msg.id);
            if (it == m_replication.remotePigs().end()) {
                continue;
            }
            // 位置直接跟：10Hz + 0.1 秒的视觉滞后在猪身上不明显，先不做插值。
            it->second.position = glm::vec3(state_msg.x, state_msg.y, state_msg.z);
            it->second.yaw_degrees = state_msg.yaw_degrees;
        }
        for (const std::uint16_t id : events.pig_despawns) {
            m_replication.remotePigs().erase(id);
        }
        if (events.closed) {
            g_log.warn("net     : 与服务器断开");
            m_replication.remotePlayers().clear();
            m_replication.remotePlayerViews().clear();
            m_replication.playerNames().clear();
            m_replication.pendingEdits().clear();
            m_replication.pendingPickups().clear();
            m_replication.remotePigs().clear();
            m_replication.announcedPigs().clear();
        }
    }

    // 插值推进：0.1 秒内从 from 走到 to。
    const float interp_step = dt / kRemoteInterpSeconds;
    for (auto& [id, view] : m_replication.remotePlayerViews()) {
        if (view.t < 1.0F) {
            view.t = std::min(1.0F, view.t + interp_step);
        }
    }
    // Tab 名单：自己 + 服务器上的其他人。
    m_ui.state().show_player_list = m_show_player_list;
    if (m_show_player_list) {
        m_ui.state().online_players.clear();
        m_ui.state().online_players.push_back(m_options.player_name);
        for (const auto& [id, name] : m_replication.playerNames()) {
            if (id != m_replication.localPlayerId()) {
                m_ui.state().online_players.push_back(name);
            }
        }
    }

    // 20Hz 上报：服务端与客户端都按同一个节奏发，避免插值端忽快忽慢。
    m_replication.setNetStateTimer(m_replication.netStateTimer() + dt);
    if (m_replication.netStateTimer() >= mg::net::kStateSendInterval) {
        m_replication.setNetStateTimer(0.0F);
        if ((m_net_server != nullptr && m_net_server->running()) || m_net_client.connected()) {
            mg::net::RemotePlayerState local_state;
            local_state.id = m_replication.localPlayerId();
            local_state.x = m_local_player.state().position.x;
            local_state.y = m_local_player.state().position.y;
            local_state.z = m_local_player.state().position.z;
            local_state.yaw_degrees = glm::degrees(m_local_player.state().yaw);
            local_state.pitch_degrees = glm::degrees(m_local_player.state().pitch);
            local_state.flags =
                static_cast<std::uint8_t>((m_local_player.state().flying ? mg::net::kStateFlagFlying : 0U) |
                                          (m_input.playerInput().forward || m_input.playerInput().back ||
                                                   m_input.playerInput().left || m_input.playerInput().right
                                               ? mg::net::kStateFlagWalking
                                               : 0U));
            if (m_net_server != nullptr && m_net_server->running()) {
                m_net_server->broadcast(mg::net::encodePlayerState(local_state));
            } else {
                m_net_client.sendState(local_state);
            }
        }
    }
}

void MyCraftClient::render() {
    {
        mg::client::FrameProfiler::StageScope render_scope(m_frame_profiler, mg::client::FrameProfiler::Stage::Render);
        bool begun = false;
        {
            mg::client::FrameProfiler::StageScope begin_scope(m_frame_profiler,
                                                              mg::client::FrameProfiler::Stage::BeginFrame);
            begun = m_device->beginFrame();
        }
        if (begun) {
            buildScene();
            submitRender();
        }
    }
    // 外层 Render 已落账，再提交本帧；beginFrame 失败时也要结束这一帧。
    if (const auto report = m_frame_profiler.endFrame(m_profiled_frame_ms)) {
        g_log.info("{}", *report);
    }
}
void MyCraftClient::buildScene() {
    mg::client::FrameProfiler::StageScope scope(m_frame_profiler, mg::client::FrameProfiler::Stage::BuildScene);
    m_scene.begin();
    const std::uint32_t width = m_device->frameWidth();
    const std::uint32_t height = m_device->frameHeight();
    m_scene.setTargetExtent(width, height);

    const mg::client::WorldRenderView view{
        .data = m_data,
        .terrain_world = m_level.terrain(),
        .entity_world = m_level.items(),
        .pig_world = m_level.pigs(),
        .player = m_local_player.state(),
        .remote_player_views = m_replication.remotePlayerViews(),
        .remote_pigs = m_replication.remotePigs(),
        .inventory = std::span<const mc::ItemStack>(m_ui.state().inventory),
        .width = width,
        .height = height,
        .fov_degrees = m_ui.frame().render.fov,
        .time_of_day = m_ui.state().time_of_day,
        .animation_seconds = m_animation_time_seconds,
        .hand_swing = m_local_player.handSwing(),
        .hotbar_index = m_ui.state().hotbar_index,
        .local_player_id = m_replication.localPlayerId(),
        .network_connected = m_net_client.connected(),
        .no_depth = m_options.no_depth,
        .player_chunk_x = m_player_chunk_x,
        .player_chunk_z = m_player_chunk_z,
        .view_radius = m_radii.view,
        .photo = m_options.photo,
    };
    m_renderer.addWorldPasses(m_scene, *m_device, view);
}

void MyCraftClient::submitRender() {
    mg::client::FrameProfiler::StageScope scope(m_frame_profiler, mg::client::FrameProfiler::Stage::SubmitRender);
    // 纯场景截图不跑 UI，也不追加 UI pass；世界与命令缓冲的提交顺序照旧。
    if (!m_options.photo) {
        m_ui.beginFrame();
        m_ui.draw(m_screens);
        if (m_ui.state().should_quit) {
            m_running = false;
        }
        if (m_ui.state().apply_pending) {
            m_ui.state().apply_pending = false;
            if (m_ui.state().bindings_dirty) {
                m_ui.state().bindings_dirty = false;
                for (const auto& [action, name] : m_ui.state().key_bindings) {
                    const mc::Key key = keyFromName(name);
                    if (key != mc::Key::Unknown) {
                        m_input.setBinding(action, key);
                    }
                }
            }
            m_pending_quality = true;
            if (m_ui.frame().window.vsync != m_applied_vsync) {
                m_pending_vsync = m_ui.frame().window.vsync;
            }
            if (!m_options.headless && m_ui.frame().window.fullscreen != m_applied_fullscreen) {
                SDL_SetWindowFullscreen(m_window->nativeHandle(), m_ui.frame().window.fullscreen);
                m_applied_fullscreen = m_ui.frame().window.fullscreen;
            }
            if (m_ui.actions().save_settings) {
                m_ui.actions().save_settings();
            }
        }

        const bool ui_added = m_ui.addPass(m_scene, m_device->frameWidth(), m_device->frameHeight());
        (void)ui_added;
    }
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
}  // namespace mg
