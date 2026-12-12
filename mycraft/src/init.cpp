#include <cstdint>
#include <string_view>

#include "MyCraft/core.hpp"
#include "MyCraft/platform.hpp"
#include "SDL3/SDL_error.h"
#if defined(_WIN32)
#include <windows.h>
#endif

#include "SDL3/SDL_init.h"
#define SDL_MAIN_HANDLED
#include "SDL3/SDL_main.h"
#undef SDL_MAIN_HANDLED

namespace mc {
namespace {

// 引擎自己的日志。级别来自 Config.log_level 的初始值，之后可由调用方再调 setLevel。
// 注意：init 不挂 sink，所以这条日志在调用方 addSink 之前是静默丢弃的。
Logger g_core_log{"core"};

Config g_config{};
std::uint8_t g_initialized = 0;

[[nodiscard]] SDL_InitFlags toSdlFlags(Feature features) noexcept {
    SDL_InitFlags flags = 0;
    if (hasFeature(features, Feature::Video)) {
        flags |= SDL_INIT_VIDEO;
    }
    if (hasFeature(features, Feature::Audio)) {
        flags |= SDL_INIT_AUDIO;
    }
    return flags;
}

}  // namespace

Status init(const Config& config) {
    if (g_initialized != 0) {
        return ok();
    }

    g_config = config;
    g_core_log.setLevel(config.log_level);
    // 日志固定写 UTF-8；Windows 控制台默认代码页可能是 936，先切到 65001，
    // 否则中文在控制台里是乱码（必须在任何输出之前）。
    useUtf8Console();
    // 资产根目录在这里落定：之后所有 assetPath() 都拼这一个根，
    // 不再有"shaders 相对 exe、textures 相对 assets"两套说法。
    setAssetsRoot(config.assets_root);

    SDL_SetAppMetadata(g_config.app_name.c_str(), g_config.version.c_str(),
                       g_config.org_name.c_str());

    // Windows：进程若以"DPI 不感知"启动，系统会把整个窗口内容按 150%/200% 拉伸，
    // 而帧缓冲仍是 1280x720——画面和字体都会发虚，UI 也拿不到真实像素密度。
    // 必须在创建任何窗口之前声明 per-monitor v2。
#if defined(_WIN32)
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#endif

    const SDL_InitFlags flags = toSdlFlags(g_config.features);
    // main.hpp 不再包装入口：窗口子系统由普通 main 直接启动，所以要先告诉 SDL
    // "入口已经准备好了"，否则 SDL_Init(VIDEO) 在部分平台上会拒绝工作。
    SDL_SetMainReady();
    if (flags != 0 && !SDL_Init(flags)) {
        return fail(SDL_GetError());
    }

    g_initialized = 1;

    g_core_log.debug("{} {} on {} (features={:#04x}, assets=\"{}\")",
                    g_config.app_name, g_config.version,
                    platformName(currentPlatform()),
                    static_cast<unsigned>(g_config.features),
                    g_config.assets_root);
    return ok();
}

void shutdown() {
    if (g_initialized == 0) {
        return;
    }

    g_core_log.debug("shutting down {} {}", g_config.app_name, g_config.version);

    flushSinks();
    removeAllSinks();
    SDL_Quit();

    g_initialized = 0;
    g_config = Config{};
}

bool initialized() noexcept { return g_initialized != 0; }

Feature features() noexcept { return g_config.features; }

const Config& config() noexcept { return g_config; }

}  // namespace mc
