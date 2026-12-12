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
 * # CategoryVulkanCommon
 *
 * Vulkan 与 VMA 头的唯一包含点，仅供引擎内部使用。
 *
 * 存在的理由只有一个：**包含着顺序**。volk.h 必须在 vk_mem_alloc.h 之前——
 * 后者会通过 vulkan.h 引入带原型的函数声明，而 volk 要求这些原型由它自己定义；
 * 顺序反了就会撞上 volk.h 里的 `#error`，以及几十条 "redefinition of 'vkCreateDevice'"。
 *
 * 把两个头收进一个文件之后，任何自动排序 include 的工具都只能动这一行，
 * 没法再把两者拆开——这比在每个 .cpp 里写注释靠谱。
 */

#pragma once

#if __has_include(<volk.h>)
#include <volk.h>
#elif __has_include(<volk/volk.h>)
// Debian/Ubuntu 的 libvolk-dev 把头文件放在 volk/ 子目录，vcpkg/Vulkan SDK 放根上。
#include <volk/volk.h>
#else
#error "找不到 volk.h：请安装 Vulkan SDK 或 libvolk-dev"
#endif
#include <vk_mem_alloc.h>

// Vulkan-Hpp（RAII）与 volk 共存：volk 负责 C 入口，Hpp 只用它的动态 dispatcher。
// 异常关闭（项目规范），失败走 VULKAN_HPP_ASSERT_ON_RESULT + 显式结果检查。
#ifndef VULKAN_HPP_NO_EXCEPTIONS
#define VULKAN_HPP_NO_EXCEPTIONS 1
#endif
#ifndef VULKAN_HPP_DISPATCH_LOADER_DYNAMIC
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#endif
#include <cassert>
#include <expected>

// 无异常模式下，创建函数返回 std::expected<对象, vk::Result>。
#define VULKAN_HPP_EXPECTED std::expected
#define VULKAN_HPP_UNEXPECTED std::unexpected
#define VULKAN_HPP_ASSERT_ON_RESULT(condition) assert(condition)
#include <vulkan/vulkan.hpp>
#include <vulkan/vulkan_raii.hpp>
