/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

// Windows 平台实现。只有这个翻译单元包含 <windows.h>，业务代码通过
// config.hpp 的 kPlatformWindows + 这里声明的函数来使用平台能力。

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "platform_internal.hpp"

namespace mc::detail {

void enableUtf8ConsolePlatform() noexcept {
    // 控制台默认代码页跟随系统区域（简中常为 936），日志是 UTF-8 字节流；
    // 不切成 65001，中文会显示成乱码。失败也不影响非控制台输出。
    (void)SetConsoleCP(CP_UTF8);
    (void)SetConsoleOutputCP(CP_UTF8);
}

void enableDpiAwarenessPlatform() noexcept {
    // 进程若以"DPI 不感知"启动，系统会把窗口内容按 150%/200% 拉伸，
    // 帧缓冲仍是 1280x720——画面和字体都会发虚。必须在创建窗口前声明。
    (void)SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

void localtimeSafe(std::tm* out, std::time_t seconds) noexcept {
    (void)localtime_s(out, &seconds);
}

}  // namespace mc::detail

#endif  // _WIN32
