// =============================================================================
// RHI 冒烟测试（独立可执行文件，不参与游戏构建）
//
// 它同时是"新引擎长什么样"的活样本：init → 窗口 → 设备 → 帧循环 → 清理。
//
// 运行：
//   .\mc-smoke.exe
//   窗口内按 Esc 或点关闭按钮退出；控制台打印一次 DeviceInfo。
//
// 这段代码刻意把"顺序约束"写在注释里，因为它们是业务层看不见的隐式行为。
// =============================================================================

#include <MyCraft/clock.hpp>
#include <MyCraft/init.hpp>
#include <MyCraft/log.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/window.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

namespace {

// 饱和度固定的彩虹色，只用来让画面动起来。
void hueToColor(float hue, float color[4]) {
    const float h = hue * 6.0f;
    const int sector = static_cast<int>(h) % 6;
    const float f = h - static_cast<float>(sector);
    constexpr float kLow = 0.25f;
    const float rise = kLow + (1.0f - kLow) * f;
    const float fall = 1.0f - (1.0f - kLow) * f;

    switch (sector) {
        case 0: color[0] = 1.0f; color[1] = rise; color[2] = kLow; break;
        case 1: color[0] = fall; color[1] = 1.0f; color[2] = kLow; break;
        case 2: color[0] = kLow; color[1] = 1.0f; color[2] = rise; break;
        case 3: color[0] = kLow; color[1] = fall; color[2] = 1.0f; break;
        case 4: color[0] = rise; color[1] = kLow; color[2] = 1.0f; break;
        default: color[0] = 1.0f; color[1] = kLow; color[2] = fall; break;
    }
    color[3] = 1.0f;
}

}  // namespace

int main(int argc, char** argv) {
    // --vulkan 用 Vulkan 后端跑同一段业务代码；不带则用 OpenGL。
    const bool use_vulkan = (argc > 1 && std::strcmp(argv[1], "--vulkan") == 0);
    const mc::Backend backend = use_vulkan ? mc::Backend::Vulkan : mc::Backend::OpenGL;

    // ---- 1. 日志 → 引擎初始化 ------------------------------------------------
    // init 不会替你挂 sink（隐式行为一律不做），所以先挂一个控制台 sink。
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));

    mc::Config config;
    config.app_name = "mc-smoke";
    config.features = mc::Feature::Video;  // 这一版只用窗口，不要音频/网络

    if (mc::Status status = mc::init(config); !status) {
        std::fprintf(stderr, "mc::init failed: %s\n", status.error().message.c_str());
        return 1;
    }

    // ---- 2. 窗口 + 设备 ------------------------------------------------------
    // 作用域包住 window 与 device：析构顺序必须是
    //   设备先销毁（它持有 GL 上下文，上下文挂在窗口上）
    //   窗口后销毁
    //   mc::shutdown() 最后（它要 SDL_Quit，而 SDL_Quit 之后不能再碰窗口）
    {
        mc::Window window{mc::WindowDesc{
            .title = use_vulkan ? "mc rhi smoke (vulkan)" : "mc rhi smoke (opengl)",
            .width = 960,
            .height = 540,
            .graphics_api = use_vulkan ? mc::WindowDesc::GraphicsApi::Auto
                                       : mc::WindowDesc::GraphicsApi::OpenGL,
        }};
        if (!window.valid()) {
            std::fprintf(stderr, "window creation failed\n");
            mc::shutdown();
            return 1;
        }

        // 隐式行为：createDevice(OpenGL) 会在 window 上创建 GL 上下文并 MakeCurrent。
        // 之后所有设备调用、以及所有 Ref 的析构，都必须在这个线程里发生。
        // 前提是窗口用 GraphicsApi::OpenGL 创建——否则这里拿不到上下文。
        auto device_result = mc::createDevice(backend, mc::DeviceDesc{.window = &window});
        if (!device_result) {
            std::fprintf(stderr, "createDevice failed: %s\n", device_result.error().message.c_str());
            mc::shutdown();
            return 1;
        }
        std::shared_ptr<mc::IDevice> device = std::move(*device_result);

        const mc::DeviceInfo& info = device->info();
        std::printf("device : %s\n", info.name.c_str());
        std::printf("driver : %s\n", info.driver.c_str());
        std::printf("api    : %u.%u (%s)\n", info.api_major, info.api_minor, info.shading_language.c_str());

        bool running = true;
        window.setEventHandler([&running](const mc::Event& event) {
            if (event.type == mc::Event::Type::Quit || event.type == mc::Event::Type::WindowClosed) {
                running = false;
            } else if (event.type == mc::Event::Type::KeyPressed && event.key == mc::Key::Escape) {
                running = false;
            }
            return true;  // 消费掉：这个程序没有别的事件消费者
        });

        mc::Clock clock;
        float hue = 0.0f;

        while (running) {
            mc::pollEvents();  // 事件在回调里处理，这里不需要返回值

            // beginFrame 可能因为窗口最小化/交换链重建而返回 false，跳过这一帧即可。
            if (!device->beginFrame()) {
                continue;
            }

            float color[4];
            hueToColor(hue, color);

            // 隐式行为：beginFrame() 已经调过 frameCommandBuffer().begin()，
            // 并绑好默认 framebuffer、设好视口、关掉了 scissor。
            mc::ICommandBuffer& commands = device->frameCommandBuffer();
            commands.clearColorAndDepth(color);
            commands.end();

            device->endFrame();

            hue = std::fmod(hue + static_cast<float>(clock.tick()) * 0.15f, 1.0f);
        }

        // 显式等 GPU 收尾，避免设备析构时还有在飞的绘制。
        device->waitIdle();
        device.reset();  // 上下文在这里销毁，必须先于 window
    }

    mc::shutdown();
    return 0;
}
