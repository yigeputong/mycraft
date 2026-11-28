// =============================================================================
// Vulkan Memory Allocator 的实现体
//
// VMA 是"头文件库 + 一个实现单元"的结构：所有 vma* 函数的定义必须恰好出现在
// 一个编译单元里。放在头文件里会被每个包含它的 TU 重复定义（链接期重复符号），
// 所以这里单独开一个 TU，只为把实现体编进 mc.lib。
//
// 配置：volk 负责加载 Vulkan 函数指针，所以 VMA 走动态函数模式。
// backend_vulkan.cpp 在 VmaVulkanFunctions 里填入 vkGetInstanceProcAddr 与
// vkGetDeviceProcAddr，VMA 再用它们去取后面所有 vk* 函数。
// 这两个宏必须在包含 vk_mem_alloc.h *之前* 定义，否则实现体会按静态链接的
// vk* 符号编译，和 volk 的函数指针表对不上。
// =============================================================================

#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1

#include <volk.h>
#include <vk_mem_alloc.h>
