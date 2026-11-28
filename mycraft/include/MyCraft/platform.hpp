#pragma once

// =============================================================================
// 平台信息
//
// 只暴露"值"，不暴露平台宏。除了本文件与 file.cpp，全引擎不应再出现
// #if defined(_WIN32) / __ANDROID__ 这类判断。
// =============================================================================

#include <cstdint>
#include <string>
#include <string_view>
#include <thread>

namespace mc {

enum class Platform : std::uint8_t {
    Unknown = 0,
    Windows,
    Linux,
    MacOS,
    Android,
    IOS,
};

[[nodiscard]] Platform currentPlatform() noexcept;
[[nodiscard]] const char* platformName(Platform platform) noexcept;

[[nodiscard]] constexpr bool isDesktop(Platform platform) noexcept {
    return platform == Platform::Windows || platform == Platform::Linux ||
           platform == Platform::MacOS;
}

[[nodiscard]] constexpr bool isMobile(Platform platform) noexcept {
    return platform == Platform::Android || platform == Platform::IOS;
}

[[nodiscard]] inline bool isDesktop() noexcept { return isDesktop(currentPlatform()); }
[[nodiscard]] inline bool isMobile() noexcept { return isMobile(currentPlatform()); }

// 可执行文件所在目录，无末尾分隔符，统一 '/' 分隔。
// Android 返回空串：APK 内资源没有可用的文件系统目录，只能通过 SDL_IOStream 读，
// 那时 file 模块会切到 SDL_IOFromFile("assets/...") 的分支。
[[nodiscard]] std::string executableDirectory();

void sleepMilliseconds(std::uint32_t milliseconds) noexcept;

[[nodiscard]] std::thread::id currentThreadId() noexcept;

}  // namespace mc
