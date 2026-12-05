// Mycraft 客户端（新引擎）—— R7-1
//
// 这一版只做"骨架换血"：窗口、设备、帧循环、ImGui 全部走新引擎 mc，
// 画面只有清屏色 + 一个状态面板。地形、实体、背包等都还没搬过来，
// 老客户端 mycraft.exe 仍然按旧引擎跑，两者并存直到 R7-4。
//
// 为什么单独一个可执行文件而不是直接改 main.cpp：
// 移植是渐进的，中途每一步都要能跑。双可执行文件让"能玩的版本"始终在，
// 新版本按 Pass 逐步接上，最后一步再把老入口删掉。

#include <imgui.h>

#include <MyCraft/core.hpp>
#include <MyCraft/imgui.hpp>
#include <MyCraft/imgui_renderer.hpp>
#include <MyCraft/main.hpp>
#include <MyCraft/platform.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>
#include <MyCraft/window.hpp>

#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <string>

namespace {

struct Options {
    bool use_vulkan = false;
    bool headless = false;
    std::string assets_root = "assets";
};

Options parseOptions(int argc, char* argv[]) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--vulkan") == 0) {
            options.use_vulkan = true;
        } else if (std::strcmp(argv[i], "--headless") == 0) {
            options.headless = true;
        } else if (std::strcmp(argv[i], "--assets") == 0 && (i + 1) < argc) {
            options.assets_root = argv[++i];
        }
    }
    return options;
}

// R7-1 的全部内容：把"一帧"该有的顺序走通。
//
// 顺序是这套引擎最容易出错的地方，所以写在这里当参考实现：
//   pollEvents -> beginFrame -> 填 SceneFrame -> record -> end -> endFrame
class App {
public:
    explicit App(Options options) : m_options(std::move(options)) {}

    [[nodiscard]] int run() const;

private:
    // 清屏色：先给一个"天空"的颜色，纯粹为了能一眼看出帧循环在跑。
    static constexpr float kClearColor[3] = {0.42F, 0.66F, 0.92F};

    Options m_options;
};

int App::run() const {
    mc::Config config;
    config.app_name = "Mycraft";
    config.assets_root = m_options.assets_root;
    config.features = mc::Feature::Video;  // 这一版只用窗口，音频/网络等接上时再加

    if (mc::Status status = mc::init(config); !status) {
        const mc::Logger log{"app"};
        log.error("init failed: {}", status.error().message);
        return 1;
    }

    // 作用域包住 window 与 device：析构顺序必须是
    //   资源先销毁（要在设备还活着的时候还句柄）-> 设备 -> 窗口 -> shutdown。
    {
        mc::Window window{mc::WindowDesc{
            .title = "Mycraft",
            .width = 1280,
            .height = 720,
            .graphics_api = m_options.use_vulkan ? mc::WindowDesc::GraphicsApi::Auto
                                                 : mc::WindowDesc::GraphicsApi::OpenGL,
        }};
        if (!window.valid()) {
            const mc::Logger log{"app"};
            log.error("window creation failed");
            mc::shutdown();
            return 1;
        }

        const mc::Backend backend = m_options.use_vulkan ? mc::Backend::Vulkan : mc::Backend::OpenGL;
        auto device_result = mc::createDevice(backend, mc::DeviceDesc{.window = &window});
        if (!device_result) {
            const mc::Logger log{"app"};
            log.error("createDevice failed: {}", device_result.error().message);
            mc::shutdown();
            return 1;
        }
        const std::shared_ptr<mc::IDevice> device = std::move(*device_result);
        const mc::Logger log{"app"};
        log.info("backend  : {}", backend == mc::Backend::Vulkan ? "Vulkan" : "OpenGL");
        log.info("frame    : {}x{}", device->frameWidth(), device->frameHeight());

        // ImGui 分两层：平台层负责事件与 NewFrame，渲染后端负责把 draw data 变成 packet。
        (void)mc::imgui::init(window, mc::imgui::Config{.font_size = 16.0F});
        mc::ImGuiRenderer ui;
        const bool ui_ready = ui.initialize(*device, backend);

        bool running = true;
        window.setEventHandler([&running](const mc::Event& event) {
            if (event.type == mc::Event::Type::Quit || event.type == mc::Event::Type::WindowClosed) {
                running = false;
            } else if (event.type == mc::Event::Type::KeyPressed && event.key == mc::Key::Escape) {
                running = false;
            }
            return true;
        });

        mc::Clock clock;
        std::uint64_t frame_index = 0;
        while (running) {
            // headless 只用于冒烟：跑够帧数自己退出，不需要人关窗口。
            if (m_options.headless && frame_index >= 8) {
                running = false;
            }
            mc::pollEvents();

            // 窗口最小化或交换链重建时跳过这一帧，别把它当错误。
            if (!device->beginFrame()) {
                continue;
            }

            // 每帧只读一次时钟：tick() 返回"距上次调用"的秒数，读两次就丢了一帧。
            const auto frame_ms = static_cast<float>(clock.tick() * 1000.0);

            // 每帧重建场景描述。它是个临时对象：只活到 record() 结束，
            // 里面不持有任何资源所有权，所以每帧清空重填是对的。
            mc::SceneFrame frame;
            frame.begin();
            frame.setTargetExtent(device->frameWidth(), device->frameHeight());

            // 底层 pass：清屏。R7-3 会把地形 packet 加进这个 pass。
            mc::RenderPass& world = frame.addPass("world");
            world.setClearColor(kClearColor[0], kClearColor[1], kClearColor[2], 1.0F);

            // 顶层 pass：UI 必须最后追加，它要盖在所有 3D 内容之上。
            if (ui_ready) {
                // 统一用 TextUnformatted + std::format，不用 ImGui::Text("%d")：
                // 变参在 clang-tidy 里会被 cppcoreguidelines-pro-type-vararg 点名，
                // 而且格式化一次比每次拼格式串更省。
                const std::string backend_text =
                    backend == mc::Backend::Vulkan ? "backend: Vulkan" : "backend: OpenGL";
                const std::string frame_text = std::format("frame  : {}", frame_index);
                const std::string size_text =
                    std::format("size   : {}x{}", device->frameWidth(), device->frameHeight());
                const std::string ms_text = std::format("delta  : {:.2f} ms", frame_ms);

                mc::imgui::newFrame();
                ImGui::SetNextWindowPos(ImVec2(16.0F, 16.0F), ImGuiCond_Once);
                ImGui::SetNextWindowSize(ImVec2(300.0F, 0.0F), ImGuiCond_Once);
                ImGui::Begin("Mycraft");
                ImGui::TextUnformatted(backend_text.c_str());
                ImGui::TextUnformatted(frame_text.c_str());
                ImGui::TextUnformatted(size_text.c_str());
                ImGui::TextUnformatted(ms_text.c_str());
                ImGui::Separator();
                ImGui::TextUnformatted("R7-1: skeleton on the new engine");
                ImGui::TextUnformatted("terrain / entities / inventory: not yet");
                ImGui::End();

                ui.addPass(frame, device->frameWidth(), device->frameHeight());
            }

            frame.record(device->frameCommandBuffer());

            // 隐式约定：beginFrame() 已经开过命令缓冲，这里必须显式 end()。
            device->frameCommandBuffer().end();
            device->endFrame();
            ++frame_index;
        }

        // 显式等 GPU 收尾，避免设备析构时还有在飞的绘制。
        device->waitIdle();
        log.info("frames   : {}", frame_index);
    }

    mc::shutdown();
    return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));

    Options options = parseOptions(argc, argv);
    const App app{std::move(options)};
    return app.run();
}
