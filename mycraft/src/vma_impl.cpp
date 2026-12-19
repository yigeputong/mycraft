// =============================================================================
// Vulkan Memory Allocator 的实现体
//
// VMA 是"头文件库 + 一个实现单元"的结构：所有 vma* 函数的定义必须恰好出现在
// 一个编译单元里。放在头文件里会被每个包含它的 TU 重复定义（链接期重复符号），
// 所以这里单独开一个 TU，只为把实现体编进 mc.lib。
//
// 配置：VK_NO_PROTOTYPES 下没有可链接的 vk* 原型，VMA 改走动态函数表，
// 由 createAllocator() 把 volk 的 vkGetInstanceProcAddr / vkGetDeviceProcAddr 传进来。
// =============================================================================

#define VMA_IMPLEMENTATION
// VMA 的这两个开关必须是宏（它用 #if 读取），无法换成 constexpr。
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define VMA_STATIC_VULKAN_FUNCTIONS 0
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1

// 上面三个宏必须先定义，再包含 VMA 的实现体
// include-cleaner 会把这一行报成"多余"：VMA 的符号只在 VMA_IMPLEMENTATION 展开后
// 才出现，工具看不到宏里的使用。实测删掉后链接立刻报 vmaCreateAllocator /
// vmaCreateBuffer / vmaDestroyBuffer 等 11 个未定义符号，所以这一行必须留。
#include "vulkan_common.hpp"  // NOLINT(misc-include-cleaner)
