#include "MyCraft/platform.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "SDL3/SDL_filesystem.h"

#if defined(SDL_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace mc {

void useUtf8Console() noexcept {
#if defined(SDL_PLATFORM_WINDOWS)
    // 控制台默认代码页跟随系统区域（简中常为 936），日志是 UTF-8 字节流；
    // 不切成 65001，中文会显示成乱码。失败也不影响非控制台输出。
    (void)SetConsoleCP(CP_UTF8);
    (void)SetConsoleOutputCP(CP_UTF8);
#endif
}

Platform currentPlatform() noexcept {
#ifdef SDL_PLATFORM_ANDROID
    return Platform::Android;
#elif defined(SDL_PLATFORM_IOS)
    return Platform::IOS;
#elif defined(SDL_PLATFORM_WINDOWS)
    return Platform::Windows;
#elif defined(SDL_PLATFORM_MACOS)
    return Platform::MacOS;
#elif defined(SDL_PLATFORM_LINUX)
    return Platform::Linux;
#else
    return Platform::Unknown;
#endif
}

const char* platformName(Platform platform) noexcept {
    switch (platform) {
        case Platform::Windows: return "Windows";
        case Platform::Linux: return "Linux";
        case Platform::MacOS: return "macOS";
        case Platform::Android: return "Android";
        case Platform::IOS: return "iOS";
        case Platform::Unknown: break;
    }
    return "Unknown";
}

std::string executableDirectory() {
#ifdef SDL_PLATFORM_ANDROID
    // APK 内的资源没有可读目录，交回空串让调用方走 SDL_IOStream 的 assets 分支。
    return {};
#else
    // SDL3 的 SDL_GetBasePath 返回的指针归 SDL 所有，调用方不负责释放。
    const char* base = SDL_GetBasePath();
    if (base == nullptr) {
        return {};
    }

    std::string directory{base};

    std::ranges::replace(directory, '\\', '/');
    while (directory.size() > 1 && directory.back() == '/') {
        directory.pop_back();
    }
    return directory;
#endif
}

void sleepMilliseconds(std::uint32_t milliseconds) noexcept {
    std::this_thread::sleep_for(std::chrono::milliseconds{milliseconds});
}

std::thread::id currentThreadId() noexcept { return std::this_thread::get_id(); }

}  // namespace mc
