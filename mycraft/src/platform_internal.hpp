/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

/** 平台实现层内部接口：只在引擎内部使用，不装进公开头。 */

#pragma once

#include <ctime>

namespace mc::detail {

/** 把控制台输入/输出代码页切到 UTF-8；非 Windows 平台为空实现。 */
void enableUtf8ConsolePlatform() noexcept;

/** 声明进程 DPI 感知；非 Windows 平台为空实现。 */
void enableDpiAwarenessPlatform() noexcept;

/** 线程安全地展开本地时间；Windows 用 localtime_s，其它用 localtime_r。 */
void localtimeSafe(std::tm* out, std::time_t seconds) noexcept;

}  // namespace mc::detail
