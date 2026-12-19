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
 * 存在的理由只有一个：**包含着顺序**——vulkan.h 必须在 vk_mem_alloc.h 之前，
 * 后者依赖 vulkan.h 的类型定义；反过来会有一堆 "unknown type VkBuffer"。
 *
 * 把两个头收进一个文件之后，任何自动排序 include 的工具都只能动这一行，
 * 没法再把两者拆开——这比在每个 .cpp 里写注释靠谱。
 */

#pragma once

// volk 提供全部 Vulkan 入口的函数指针；提前关掉头文件里的原型声明。
// 这样 <vk_mem_alloc.h>（会先带进 vulkan.h）和 <volk.h> 的先后顺序就不影响编译，
// clang-format 的 IncludeCategories/SortIncludes 可以照常排。
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES 1
#endif

#include <vk_mem_alloc.h>
#include <volk.h>

// C 入口由 volk 提供；Hpp 用动态 dispatcher。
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