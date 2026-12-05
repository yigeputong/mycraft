// Mycraft 客户端 —— 新引擎入口（R7-1 / R7-2）
//
// 为什么有两个可执行文件：
//   mycraft.exe      旧的游戏主体，仍跑在旧引擎上（Eng:: 命名空间），R7-4 才删。
//   mycraft-next.exe 只链接新引擎的 mc，用来逐步接管窗口、设备、帧循环与 UI。
// 这样每一步都能单独跑起来对照，不必等全部搬完才能看到画面。
//
// 这一版包含：
//   - 新引擎窗口 / 设备 / 帧循环（beginFrame → SceneFrame → record → endFrame）
//   - 数据层（mc::GameData：方块、物品、语言表）
//   - UI（game::ui::draw：主菜单、世界选择、设置页）
// 还不包含：地形渲染、实体、手部、背包的实际逻辑。菜单里的"进入世界"会给出说明。

#include <SDL3_image/SDL_image.h>

#include <MyCraft/main.hpp>

#include <cstdint>
#include <cstring>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_video.h>

#include <MyCraft/core.hpp>
#include <MyCraft/data.hpp>
#include <MyCraft/imgui.hpp>
#include <MyCraft/imgui_renderer.hpp>
#include <MyCraft/platform.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>
#include <MyCraft/window.hpp>

#include "game/ui/Ui.h"

namespace {

const mc::Logger g_log{"app"};

// 设置文件与世界目录都放在可写根目录（exe 旁边），与旧客户端同一位置，
// 这样两个可执行文件看到的是同一份世界列表与设置。
constexpr const char* kSavesDirectory = "saves";
constexpr const char* kSettingsFile = "settings.json";
constexpr int kSettingsVersion = 1;

// 设置面板里能改、并且值得存档的那几项。字段名与旧 settings.json 保持兼容。
struct Settings {
    int render_distance = 2;
    int lod_render_distance = 8;
    bool enable_lod = false;
    float fov = 75.0F;
    bool vsync = false;
    bool fullscreen = false;
    int api = 0;  // 0 = default, 1 = OpenGL, 2 = Vulkan
    std::string language;  // 空表示用数据层挑的默认语言
};

[[nodiscard]] bool isAbsolutePath(std::string_view path) noexcept {
    // 只在 Windows 上跑，判 "X:" 与 UNC 前缀即可；POSIX 绝对路径顺带支持。
    if (path.size() >= 2 && path[1] == ':') {
        return true;
    }
    if (!path.empty() && (path[0] == '/' || path[0] == '\\')) {
        return true;
    }
    return false;
}

[[nodiscard]] std::string resolveWritable(std::string_view relative) {
    return mc::pathJoin(mc::executableDirectory(), relative);
}

// 资产根：允许相对（相对 exe 目录）或绝对。
[[nodiscard]] std::string resolveAssetsRoot(std::string_view configured) {
    return isAbsolutePath(configured) ? std::string(configured)
                                      : mc::pathJoin(mc::executableDirectory(), configured);
}

[[nodiscard]] Settings loadSettings() {
    Settings settings;
    const std::string path = resolveWritable(kSettingsFile);
    auto text = mc::readFileText(path);
    if (!text) {
        return settings;
    }
    try {
        const auto json = nlohmann::json::parse(*text);
        settings.render_distance = json.value("render_distance", settings.render_distance);
        settings.lod_render_distance = json.value("lod_render_distance", settings.lod_render_distance);
        settings.enable_lod = json.value("enable_lod", settings.enable_lod);
        settings.fov = json.value("fov", settings.fov);
        settings.vsync = json.value("vsync", settings.vsync);
        settings.fullscreen = json.value("fullscreen", settings.fullscreen);
        settings.api = json.value("api", settings.api);
        settings.language = json.value("language", settings.language);
    } catch (const std::exception& e) {
        g_log.warn("settings parse failed: {}", e.what());
    }
    return settings;
}

void saveSettings(const Settings& settings) {
    nlohmann::json json;
    json["version"] = kSettingsVersion;
    json["render_distance"] = settings.render_distance;
    json["lod_render_distance"] = settings.lod_render_distance;
    json["enable_lod"] = settings.enable_lod;
    json["fov"] = settings.fov;
    json["vsync"] = settings.vsync;
    json["fullscreen"] = settings.fullscreen;
    json["api"] = settings.api;
    json["language"] = settings.language;

    const std::string path = resolveWritable(kSettingsFile);
    if (mc::Status status = mc::writeFileAtomic(path, json.dump(2)); !status) {
        g_log.error("settings write failed: {}", status.error().message);
    }
}

// 把目录里的每一项收集成名字。SDL 的回调里不适合做删除，先收再处理。
[[nodiscard]] std::vector<std::string> listDirectory(std::string_view directory) {
    std::vector<std::string> names;
    const std::string dir{directory};
    if (!mc::fileExists(dir)) {
        return names;
    }
    const auto collect = [](void* userdata, const char* dirname, const char* name) -> SDL_EnumerationResult {
        auto* out = static_cast<std::vector<std::string>*>(userdata);
        if (name != nullptr && std::strcmp(name, ".") != 0 && std::strcmp(name, "..") != 0) {
            out->emplace_back(mc::pathJoin(dirname, name));
        }
        return SDL_ENUM_CONTINUE;
    };
    SDL_EnumerateDirectory(dir.c_str(), collect, &names);
    return names;
}

[[nodiscard]] bool isDirectory(std::string_view path) {
    SDL_PathInfo info{};
    if (!SDL_GetPathInfo(std::string(path).c_str(), &info)) {
        return false;
    }
    return info.type == SDL_PATHTYPE_DIRECTORY;
}

// 递归删除。SDL_RemovePath 只能删空目录，所以先清子项。
[[nodiscard]] bool removeTree(std::string_view path) {
    if (isDirectory(path)) {
        for (const std::string& child : listDirectory(path)) {
            if (!removeTree(child)) {
                return false;
            }
        }
    }
    if (!SDL_RemovePath(std::string(path).c_str())) {
        g_log.error("remove failed: {} ({})", path, SDL_GetError());
        return false;
    }
    return true;
}

[[nodiscard]] std::uint32_t parseSeed(std::string_view text) {
    if (text.empty()) {
        return static_cast<std::uint32_t>(std::time(nullptr));
    }
    std::uint64_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return static_cast<std::uint32_t>(std::time(nullptr));
        }
        value = value * 10U + static_cast<std::uint64_t>(c - '0');
    }
    return static_cast<std::uint32_t>(value);
}

// 扫 saves/ 下的世界。只认带 level.json 的目录——旧客户端建的目录没有元数据时
// 名字退化成目录名，仍然列出来，不静默丢掉玩家的世界。
[[nodiscard]] std::vector<game::ui::WorldEntry> scanWorlds() {
    std::vector<game::ui::WorldEntry> worlds;
    const std::string root = resolveWritable(kSavesDirectory);
    for (const std::string& path : listDirectory(root)) {
        if (!isDirectory(path)) {
            continue;
        }
        const std::string name = path.substr(path.find_last_of("\\/") + 1);
        game::ui::WorldEntry entry{.id = name, .name = name};

        if (auto text = mc::readFileText(mc::pathJoin(path, "level.json")); text) {
            try {
                const auto json = nlohmann::json::parse(*text);
                entry.name = json.value("name", name);
                entry.seed = json.value("seed", 0U);
                entry.last_played = json.value("lastPlayed", static_cast<std::int64_t>(0));
            } catch (const std::exception& e) {
                g_log.warn("world {}: level.json parse failed: {}", name, e.what());
            }
        }
        worlds.push_back(std::move(entry));
    }
    return worlds;
}

[[nodiscard]] std::string createWorld(std::string_view display_name, std::string_view seed_text) {
    const std::string world_id = "world_" + std::to_string(std::time(nullptr));
    const std::string directory = mc::pathJoin(resolveWritable(kSavesDirectory), world_id);
    if (mc::Status status = mc::ensureDirectory(directory); !status) {
        g_log.error("create world failed: {}", status.error().message);
        return {};
    }

    nlohmann::json json;
    json["version"] = 3;
    json["name"] = display_name.empty() ? world_id : std::string(display_name);
    json["seed"] = parseSeed(seed_text);
    json["lastPlayed"] = static_cast<std::int64_t>(std::time(nullptr));
    json["spawnX"] = 8.5F;
    json["spawnY"] = 128.0F;
    json["spawnZ"] = 8.5F;

    if (mc::Status status = mc::writeFileAtomic(mc::pathJoin(directory, "level.json"), json.dump(2)); !status) {
        g_log.error("create world failed: {}", status.error().message);
        (void)removeTree(directory);
        return {};
    }
    g_log.info("world created: {} ({})", world_id, json["name"].get<std::string>());
    return world_id;
}

[[nodiscard]] bool deleteWorld(std::string_view world_id) {
    if (world_id.empty()) {
        return false;
    }
    const std::string directory = mc::pathJoin(resolveWritable(kSavesDirectory), world_id);
    if (!isDirectory(directory)) {
        return false;
    }
    const bool removed = removeTree(directory);
    if (removed) {
        g_log.info("world deleted: {}", world_id);
    }
    return removed;
}

struct Options {
    bool use_vulkan = false;
    bool headless = false;
    std::string assets_root = "assets";
    // 调试：渲染到第 screenshot_frame 帧时把窗口内容存成 PNG 然后退出。
    std::string screenshot;
    std::uint32_t screenshot_frame = 3;
};

[[nodiscard]] Options parseOptions(int argc, char* argv[]) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--vulkan") {
            options.use_vulkan = true;
        } else if (arg == "--headless") {
            options.headless = true;
        } else if (arg == "--assets" && (i + 1) < argc) {
            options.assets_root = argv[++i];
        } else if (arg == "--screenshot" && (i + 1) < argc) {
            options.screenshot = argv[++i];
        } else if (arg == "--screenshot-frame" && (i + 1) < argc) {
            options.screenshot_frame = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        }
    }
    return options;
}

/**
 * 把 RGBA8 像素写成 PNG。行序约定是"从下往上"（两个后端一致），这里翻一次。
 *
 * \param path 输出路径。
 * \param rgba 像素数据。
 * \param width 宽。
 * \param height 高。
 * \returns 是否写成功。
 */
bool savePng(const std::string& path, const std::vector<std::byte>& rgba, std::uint32_t width,
             std::uint32_t height) {
    SDL_Surface* surface =
        SDL_CreateSurface(static_cast<int>(width), static_cast<int>(height), SDL_PIXELFORMAT_ABGR8888);
    if (surface == nullptr) {
        g_log.error("SDL_CreateSurface failed: {}", SDL_GetError());
        return false;
    }
    if (!SDL_LockSurface(surface)) {
        g_log.error("SDL_LockSurface failed: {}", SDL_GetError());
        SDL_DestroySurface(surface);
        return false;
    }
    const auto* source = rgba.data();
    auto* destination = static_cast<std::byte*>(surface->pixels);
    const std::size_t source_row = static_cast<std::size_t>(width) * 4U;
    for (std::uint32_t row = 0; row < height; ++row) {
        std::memcpy(destination + static_cast<std::size_t>(surface->pitch) * (height - 1U - row),
                    source + source_row * row, source_row);
    }
    SDL_UnlockSurface(surface);
    const bool saved = IMG_SavePNG(surface, path.c_str());
    SDL_DestroySurface(surface);
    if (!saved) {
        g_log.error("IMG_SavePNG failed: {}", SDL_GetError());
    }
    return saved;
}
class App {
public:
    explicit App(Options options) noexcept : m_options(std::move(options)) {}

    [[nodiscard]] int run() const;

private:
    Options m_options;
};

int App::run() const {
    const std::string assets_root = resolveAssetsRoot(m_options.assets_root);

    mc::Config config;
    config.app_name = "Mycraft";
    config.assets_root = assets_root;
    config.features = mc::Feature::Video;
    config.log_level = mc::LogLevel::Info;

    if (mc::Status status = mc::init(config); !status) {
        g_log.error("init failed: {}", status.error().message);
        return 1;
    }

    int exit_code = 0;
    {
        // 作用域包住 window 与 device：析构顺序必须是
        //   资源（ImGui 后端）→ 设备 → 窗口
        // 设备持有 GL 上下文 / Vulkan 实例，窗口没了它们就没有依附对象。
        mc::Window window{mc::WindowDesc{
            .title = "Mycraft",
            .width = 1280,
            .height = 720,
            // 用物理像素渲染：否则 1280x720 的帧缓冲会被系统整体放大到 1920x1080，
            // 画面和字体都发虚，UI 也拿不到真实的像素密度。
            .high_pixel_density = true,
            .graphics_api = m_options.use_vulkan ? mc::WindowDesc::GraphicsApi::Auto
                                                 : mc::WindowDesc::GraphicsApi::OpenGL,
        }};
        if (!window.valid()) {
            g_log.error("window creation failed");
            mc::shutdown();
            return 1;
        }

        const mc::Backend backend = m_options.use_vulkan ? mc::Backend::Vulkan : mc::Backend::OpenGL;
        auto device_result = mc::createDevice(backend, mc::DeviceDesc{.window = &window});
        if (!device_result) {
            g_log.error("createDevice failed: {}", device_result.error().message);
            mc::shutdown();
            return 1;
        }
        const std::shared_ptr<mc::IDevice> device = std::move(*device_result);
        const mc::DeviceInfo& info = device->info();
        g_log.info("device  : {}", info.name);
        g_log.info("api     : {}.{} ({})", info.api_major, info.api_minor, info.shading_language);

        // ---- 数据层 ----
        const Settings settings = loadSettings();

        mc::GameData data;
        const std::vector<mc::Diagnostic> diagnostics = mc::DataLoader::Load(assets_root, data);
        for (const mc::Diagnostic& diagnostic : diagnostics) {
            if (diagnostic.severity == mc::Severity::Error) {
                g_log.warn("data: {}", diagnostic.message);
            }
        }
        g_log.info("data    : {} blocks, {} items", data.Count(), data.ItemCount());

        // 设置里存过语言就沿用；没存过就用数据层挑的默认（通常是系统语言）。
        if (!settings.language.empty() && !data.SetLanguage(settings.language)) {
            g_log.warn("settings: unknown language '{}', using '{}'", settings.language, data.Language());
        }

        // ---- ImGui ----
        // 用资产里的轮廓字体，别用 ImGui 自带的 13px 点阵字体——后者放大成标题会发虚。
    (void)mc::imgui::init(window, mc::imgui::Config{
                                     .font_size = 16.0F,
                                     .font_path = mc::assetPath("fonts/unifont-18.0.01.otf"),
                                 });
        mc::ImGuiRenderer ui;
        (void)ui.initialize(*device, backend);

        // ---- UI 状态 ----
        game::ui::State state;
        state.registry = &data;
        state.state = game::ui::GameState::MainMenu;
        state.render_distance = settings.render_distance;
        state.lod_render_distance = settings.lod_render_distance;
        state.enable_lod = settings.enable_lod;
        state.saved_worlds = scanWorlds();
        state.languages = data.AvailableLanguages();
        state.language = data.Language();
        if (!state.saved_worlds.empty()) {
            state.selected_world_id = state.saved_worlds.front().id;
        }
        state.device_info.backend = (backend == mc::Backend::Vulkan) ? "Vulkan" : "OpenGL";
        state.device_info.device_name = info.name;
        state.device_info.api_version = std::to_string(info.api_major) + "." + std::to_string(info.api_minor);
        state.device_info.driver_version = info.driver;
        state.device_info.shading_language = info.shading_language;

        // Frame 必须跨帧存活：设置面板直接改 frame.render / frame.window。
        game::ui::Frame frame;
        frame.width = device->frameWidth();
        frame.height = device->frameHeight();
        frame.render.fov = settings.fov;
        frame.window.vsync = settings.vsync;
        frame.window.fullscreen = settings.fullscreen;
        frame.window.apitype = static_cast<game::ui::RenderApi>(settings.api);

        // ---- 动作 ----
        game::ui::Actions actions;
        actions.refresh_worlds = [&state]() {
            state.saved_worlds = scanWorlds();
        };
        actions.set_language = [&state, &data, &actions](std::string_view code) -> bool {
            if (!data.SetLanguage(code)) {
                return false;
            }
            state.language = data.Language();
            // 立刻落盘：语言是"下次启动要沿用"的设置，不该等玩家点保存。
            if (actions.save_settings) {
                actions.save_settings();
            }
            return true;
        };
        actions.create_world = [](std::string_view name, std::string_view seed) -> std::string {
            return createWorld(name, seed);
        };
        actions.delete_world = [](std::string_view id) -> bool { return deleteWorld(id); };
        actions.play_world = [&state](std::string_view id) -> bool {
            // R7-3 才把地形接上；现在明确告诉玩家"还没接"，而不是假装进得去。
            state.selected_world_id = std::string(id);
            state.status_text = "terrain is not wired yet (R7-3)";
            return false;
        };
        actions.connect = [&state](std::string_view host, std::uint16_t port) -> bool {
            state.status_text = "multiplayer is not wired yet (R7-4): " + std::string(host) + ":" +
                                std::to_string(port);
            return false;
        };
        actions.enter_game = [&state]() { state.state = game::ui::GameState::Playing; };
        actions.back_to_menu = [&state]() {
            state.state = game::ui::GameState::MainMenu;
            state.menu_open = false;
        };
        actions.save_settings = [&state, &frame]() {
            Settings next;
            next.render_distance = state.render_distance;
            next.lod_render_distance = state.lod_render_distance;
            next.enable_lod = state.enable_lod;
            next.fov = frame.render.fov;
            next.vsync = frame.window.vsync;
            next.fullscreen = frame.window.fullscreen;
            next.api = static_cast<int>(frame.window.apitype);
            next.language = state.language;
            saveSettings(next);
        };
        actions.set_fullscreen = [&window](bool fullscreen) {
            SDL_SetWindowFullscreen(window.nativeHandle(), fullscreen);
        };
        actions.set_player_fly_mode = [&state](bool enabled) { state.player_fly_mode = enabled; };

        bool running = true;
        window.setEventHandler([&running](const mc::Event& event) {
            if (event.type == mc::Event::Type::Quit || event.type == mc::Event::Type::WindowClosed) {
                running = false;
                return true;
            }
            return false;
        });

        mc::Clock clock;
        std::uint32_t frame_index = 0;
        while (running) {
            if (m_options.headless && frame_index >= 8) {
                break;
            }
            mc::pollEvents();
            if (!device->beginFrame()) {
                // 交换链刚重建，这一帧没有可用的绘制目标。
                continue;
            }

            const double delta = clock.tick();
            frame.width = static_cast<int>(device->frameWidth());
            frame.height = static_cast<int>(device->frameHeight());
            state.fps = delta > 0.0 ? static_cast<float>(1.0 / delta) : 0.0F;
            state.frame_ms = static_cast<float>(delta * 1000.0);

            mc::SceneFrame scene;
            scene.begin();
            scene.setTargetExtent(device->frameWidth(), device->frameHeight());
            mc::RenderPass& world = scene.addPass("world");
            world.setClearColor(0.42F, 0.66F, 0.92F, 1.0F);

            mc::imgui::newFrame();
            if (frame_index == 0) {
                g_log.info("imgui   : font {:.2f}px, base {:.2f}px", ImGui::GetFontSize(),
                           ImGui::GetStyle().FontSizeBase);
            }
            game::ui::draw(state, actions, frame);

            // UI 的动作可能要求退出，必须在 record 之前处理完：
            // record 之后这一帧的命令流就封口了，不能再补画东西。
            if (state.should_quit) {
                running = false;
            }
            if (state.apply_pending) {
                state.apply_pending = false;
                if (actions.save_settings) {
                    actions.save_settings();
                }
            }

            const bool ui_added = ui.addPass(scene, device->frameWidth(), device->frameHeight());
            if (frame_index == 0) {
                g_log.info("ui pass : added={} passes={} draws={}", ui_added, scene.passCount(),
                           scene.lastDrawCount());
            }

            // headless 下没有窗口可看，"UI 到底画没画"只能靠顶点数自证。
            if (frame_index == 0) {
                const ImDrawData* draw_data = ImGui::GetDrawData();
                g_log.info("ui      : {} vertices in {} lists, font {:.2f}px",
                           draw_data != nullptr ? draw_data->TotalVtxCount : 0,
                           draw_data != nullptr ? draw_data->CmdListsCount : 0,
                           ImGui::GetFontSize());
            }

            mc::ICommandBuffer& commands = device->frameCommandBuffer();
            scene.record(commands);
            commands.end();
            if (frame_index == 0) {
                g_log.info("draws   : {}", scene.lastDrawCount());
            }

            // 截图必须在 endFrame() 之前：交换缓冲之后后台缓冲的内容不再有定义。
            if (!m_options.screenshot.empty() && frame_index >= m_options.screenshot_frame) {
                std::vector<std::byte> pixels;
                std::uint32_t shot_width = 0;
                std::uint32_t shot_height = 0;
                if (device->captureFrame(pixels, shot_width, shot_height) &&
                    savePng(m_options.screenshot, pixels, shot_width, shot_height)) {
                    g_log.info("screenshot: {} ({}x{})", m_options.screenshot, shot_width, shot_height);
                } else {
                    g_log.error("screenshot failed");
                }
                running = false;
            }

            device->endFrame();
            ++frame_index;
        }

        g_log.info("frames  : {}", frame_index);
        device->waitIdle();
        ui.shutdown();
        mc::imgui::shutdown();
        exit_code = 0;
    }

    mc::shutdown();
    return exit_code;
}

}  // namespace

int main(int argc, char* argv[]) {
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));

    const Options options = parseOptions(argc, argv);
    const App app{options};
    return app.run();
}
