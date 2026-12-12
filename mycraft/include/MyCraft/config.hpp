/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

/**
 * # CategoryConfig
 *
 * 平台与构建期开关的唯一集中点。
 *
 * 约定：**除本文件外，引擎与游戏代码不再用 `#ifdef` 判断平台或模块开关。**
 * 这里把编译器/CMake 提供的宏收成 `inline constexpr bool`，业务侧用
 * `if constexpr (mc::kPlatformWindows)` / `static_assert(mc::kEnableNet)`，
 * 让这类分支在 IDE、clang-tidy 与普通 `if` 一样可见。
 *
 * 仍允许保留 `#if` 的两类位置（无法用 C++ 表达）：
 * 1. 平台相关的**头文件**包含（`#include <windows.h>` 之类）；
 * 2. 第三方头自带的配置宏（glm、nlohmann、vk 等）。
 *
 * \since This header is available since MyCraft 0.5.0.
 */

#pragma once

namespace mc {

// ---------------------------------------------------------------------------
// 平台
// ---------------------------------------------------------------------------

#if defined(_WIN32)
inline constexpr bool kPlatformWindows = true;
#else
inline constexpr bool kPlatformWindows = false;
#endif

#if defined(__ANDROID__)
inline constexpr bool kPlatformAndroid = true;
#else
inline constexpr bool kPlatformAndroid = false;
#endif

#if defined(__APPLE__) && defined(TARGET_OS_IPHONE)
inline constexpr bool kPlatformIOS = true;
#else
inline constexpr bool kPlatformIOS = false;
#endif

#if defined(__APPLE__) && !defined(TARGET_OS_IPHONE)
inline constexpr bool kPlatformMacOS = true;
#else
inline constexpr bool kPlatformMacOS = false;
#endif

#if defined(__linux__) && !defined(__ANDROID__)
inline constexpr bool kPlatformLinux = true;
#else
inline constexpr bool kPlatformLinux = false;
#endif

// ---------------------------------------------------------------------------
// 模块开关（由 CMake 以 PUBLIC 定义下发，只有启用时才定义成 1）
// ---------------------------------------------------------------------------

#if defined(MC_ENABLE_WINDOW)
inline constexpr bool kEnableWindow = true;
#else
inline constexpr bool kEnableWindow = false;
#endif

#if defined(MC_ENABLE_IMGUI)
inline constexpr bool kEnableImGui = true;
#else
inline constexpr bool kEnableImGui = false;
#endif

#if defined(MC_ENABLE_RHI)
inline constexpr bool kEnableRhi = true;
#else
inline constexpr bool kEnableRhi = false;
#endif

#if defined(MC_ENABLE_RHI_GL)
inline constexpr bool kEnableOpenGL = true;
#else
inline constexpr bool kEnableOpenGL = false;
#endif

#if defined(MC_ENABLE_RHI_VK)
inline constexpr bool kEnableVulkan = true;
#else
inline constexpr bool kEnableVulkan = false;
#endif

#if defined(MC_ENABLE_NET)
inline constexpr bool kEnableNet = true;
#else
inline constexpr bool kEnableNet = false;
#endif

#if defined(MC_ENABLE_DATA)
inline constexpr bool kEnableData = true;
#else
inline constexpr bool kEnableData = false;
#endif

// ---------------------------------------------------------------------------
// 构建配置
// ---------------------------------------------------------------------------

/** 引擎内部诊断日志是否参与编译。CMake 只在 Debug / RelWithDebInfo 下定义。 */
#if defined(MC_DETAIL_LOGS)
inline constexpr bool kDetailLogs = true;
#else
inline constexpr bool kDetailLogs = false;
#endif

#if defined(NDEBUG)
inline constexpr bool kDebugBuild = false;
#else
inline constexpr bool kDebugBuild = true;
#endif

}  // namespace mc
