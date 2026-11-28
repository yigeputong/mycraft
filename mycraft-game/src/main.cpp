#include <SDL3/SDL.h>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <string>

#include "MyCraft/Engine.hpp"
#include "MyCraft/tool/Log.hpp"
#include "MyCraft/tool/Platform.hpp"

#include "game/Game.h"
#include "game/tool/SelfTest.h"

namespace {

struct LaunchOptions {
    bool run_selftest = false;
    bool keep_world = false;
    std::string assets_root = "assets";
    std::uint32_t seed = 0x5EED1234u;
    int chunk_radius = 4;
    int physics_ticks = 400;
    std::uint64_t expect_digest = 0;
};

bool ParseU32(const char* text, std::uint32_t& out, int base = 10) {
    if (text == nullptr || *text == '\0')
        return false;
    std::uint32_t value = 0;
    const auto [ptr, ec] = std::from_chars(text, text + std::strlen(text), value, base);
    if (ec != std::errc{} || ptr != text + std::strlen(text))
        return false;
    out = value;
    return true;
}

bool ParseInt(const char* text, int& out) {
    if (text == nullptr || *text == '\0')
        return false;
    int value = 0;
    const auto [ptr, ec] = std::from_chars(text, text + std::strlen(text), value);
    if (ec != std::errc{} || ptr != text + std::strlen(text) || value <= 0)
        return false;
    out = value;
    return true;
}

// 只解析自检相关参数；其余参数留给引擎（未来会加 --validate-data 等）
LaunchOptions ParseLaunchOptions(int argc, char* argv[]) {
    LaunchOptions options;
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        const bool has_value = (i + 1) < argc;
        if (std::strcmp(arg, "--selftest") == 0) {
            options.run_selftest = true;
        } else if (std::strcmp(arg, "--keep-world") == 0) {
            options.keep_world = true;
        } else if (has_value && std::strcmp(arg, "--assets") == 0) {
            options.assets_root = argv[++i];
        } else if (has_value && std::strcmp(arg, "--expect") == 0) {
            std::uint32_t high_bits = 0;
            std::uint32_t low_bits = 0;
            std::string text = argv[++i];
            if (text.rfind("0x", 0) == 0)
                text.erase(0, 2);
            // 64 位十六进制分两段解析，from_chars 的 uint64 在部分 STL 上可用，这里避免依赖
            if (text.size() <= 8) {
                if (ParseU32(text.c_str(), low_bits, 16))
                    options.expect_digest = low_bits;
            } else if (text.size() <= 16) {
                const std::string high_text = text.substr(0, text.size() - 8);
                const std::string low_text = text.substr(text.size() - 8);
                if (ParseU32(high_text.c_str(), high_bits, 16) && ParseU32(low_text.c_str(), low_bits, 16))
                    options.expect_digest = (static_cast<std::uint64_t>(high_bits) << 32) | low_bits;
            }
        } else if (has_value && std::strcmp(arg, "--seed") == 0) {
            std::uint32_t value = 0;
            if (ParseU32(argv[++i], value))
                options.seed = value;
        } else if (has_value && std::strcmp(arg, "--radius") == 0) {
            int value = 0;
            if (ParseInt(argv[++i], value))
                options.chunk_radius = value;
        } else if (has_value && std::strcmp(arg, "--ticks") == 0) {
            int value = 0;
            if (ParseInt(argv[++i], value))
                options.physics_ticks = value;
        }
    }
    return options;
}

int RunSelfTestCommand(const LaunchOptions& launch) {
    game::tool::SelfTestOptions options;
    options.assets_root = launch.assets_root;
    options.seed = launch.seed;
    options.chunk_radius = launch.chunk_radius;
    options.physics_ticks = launch.physics_ticks;
    options.expect_digest = launch.expect_digest;
    options.keep_world = launch.keep_world;

    // 只为 SDL_EnumerateDirectory 提供环境；不初始化视频/音频子系统
    if (!SDL_Init(0)) {
        std::fprintf(stderr, "[selftest] SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    const int result = game::tool::RunSelfTest(options);
    SDL_Quit();
    return result;
}

}  // namespace

static int MycraftMain(int argc, char* argv[]) {
    try {
        Eng::tool::SetConsoleUTF8Output();

        const LaunchOptions launch = ParseLaunchOptions(argc, argv);
        if (launch.run_selftest)
            return RunSelfTestCommand(launch);

        Eng::EngineConfig engConfig = {.mode = Eng::Mode::SinglePlayer, .name = "Mycraft", .enableNetwork = true};

        Eng::Engine& eng = Eng::Engine::GetInstance();

        // 先用 unique_ptr 接管，Init 抛异常时自动释放，不会泄漏
        auto game = std::make_unique<game::MyGame>();

        if (!eng.Init(engConfig, game.release())) {
            std::fprintf(stderr, "[Engine] Failed to initialize!\n");
            std::fprintf(stderr, "[Engine] Error: %s\n", eng.GetLastError().c_str());
            return 1;
        }

        // ★ RAII 守卫：Run() 抛异常也能保证 Quit() 被调用
        struct EngineGuard {
            Eng::Engine& e;
            ~EngineGuard() { e.Quit(); }
        };
        EngineGuard guard{eng};

        eng.Run();
        return 0;

    } catch (const std::exception& e) {
        std::fprintf(stderr, "[main] Unhandled: %s\n", e.what());
        return 1;
    } catch (...) {
        std::fputs("[main] Unhandled unknown\n", stderr);
        return 1;
    }
}

// 根据平台决定入口函数
#if defined(__ANDROID__)
// Android 专属入口：纯 C 风格，强制可见，让 Java 层能通过 dlsym 找到
extern "C" __attribute__((visibility("default"))) int SDL_main(int argc, char* argv[]) {
    return MycraftMain(argc, argv);
}
#else
// 桌面端（Windows/Linux/macOS）标准入口
int main(int argc, char* argv[]) {
    return MycraftMain(argc, argv);
}
#endif