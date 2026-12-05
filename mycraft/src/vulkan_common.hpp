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

#include <volk.h>
#include <vk_mem_alloc.h>
