#include "MyCraft/platform.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "MyCraft/config.hpp"
#include "SDL3/SDL_filesystem.h"
#include "platform_internal.hpp"

namespace mc {

void useUtf8Console() noexcept {
    // 平台实现放在 platform_win.cpp / platform_other.cpp：业务侧不再出现
    // `#ifdef _WIN32`，非 Windows 平台是空实现。
    detail::enableUtf8ConsolePlatform();
}

Platform currentPlatform() noexcept {
    if constexpr (kPlatformAndroid) {
        return Platform::Android;
    } else if constexpr (kPlatformIOS) {
        return Platform::IOS;
    } else if constexpr (kPlatformWindows) {
        return Platform::Windows;
    } else if constexpr (kPlatformMacOS) {
        return Platform::MacOS;
    } else if constexpr (kPlatformLinux) {
        return Platform::Linux;
    } else {
        return Platform::Unknown;
    }
}

const char* platformName(Platform platform) noexcept {
    switch (platform) {
        case Platform::Windows:
            return "Windows";
        case Platform::Linux:
            return "Linux";
        case Platform::MacOS:
            return "macOS";
        case Platform::Android:
            return "Android";
        case Platform::IOS:
            return "iOS";
        case Platform::Unknown:
            break;
    }
    return "Unknown";
}

std::string executableDirectory() {
    if constexpr (kPlatformAndroid) {
        // APK 内的资源没有可读目录，交回空串让调用方走 SDL_IOStream 的 assets 分支。
        return {};
    }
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
}

void sleepMilliseconds(std::uint32_t milliseconds) noexcept {
    std::this_thread::sleep_for(std::chrono::milliseconds{milliseconds});
}

std::thread::id currentThreadId() noexcept {
    return std::this_thread::get_id();
}

}  // namespace mc
