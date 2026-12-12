/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

// 非 Windows 平台实现：同名函数都是空操作，保持调用方无分支。

#include "platform_internal.hpp"

namespace mc::detail {

void enableUtf8ConsolePlatform() noexcept {}

void enableDpiAwarenessPlatform() noexcept {}

void localtimeSafe(std::tm* out, std::time_t seconds) noexcept {
    (void)localtime_r(&seconds, out);  // NOLINT(clang-diagnostic-error): 该文件只在 Linux/macOS 构建里用
}

}  // namespace mc::detail
