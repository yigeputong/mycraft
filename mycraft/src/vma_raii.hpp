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
 * # CategoryVmaRaii
 *
 * VMA 分配的 buffer / image 的 RAII 包装，仅供引擎内部使用。
 *
 * Vulkan-Hpp 的 `vk::raii::Buffer` 只用 Vulkan 分配器；VMA 的对象必须自己包
 * 一层，否则要么手写 destroy，要么泄漏。这里只保留"移动独占 + 析构销毁"，
 * 不复制 raii 的其余接口。
 */

#pragma once

#include "vulkan_common.hpp"

#include <expected>
#include <utility>

namespace mc::detail {

/**
 * VmaBuffer / VmaImage 的析构都是 noexcept，且空句柄安全——移动后源的句柄
 * 会被清空，不会双重销毁。
 */

class VmaBuffer {
public:
    VmaBuffer() noexcept = default;
    VmaBuffer(VmaAllocator allocator, VkBuffer buffer, VmaAllocation allocation) noexcept
        : m_allocator(allocator), m_buffer(buffer), m_allocation(allocation) {}
    VmaBuffer(const VmaBuffer&) = delete;
    VmaBuffer& operator=(const VmaBuffer&) = delete;
    VmaBuffer(VmaBuffer&& other) noexcept
        : m_allocator(std::exchange(other.m_allocator, nullptr)),
          m_buffer(std::exchange(other.m_buffer, VK_NULL_HANDLE)),
          m_allocation(std::exchange(other.m_allocation, nullptr)) {}
    VmaBuffer& operator=(VmaBuffer&& other) noexcept {
        if (this != &other) {
            destroy();
            m_allocator = std::exchange(other.m_allocator, nullptr);
            m_buffer = std::exchange(other.m_buffer, VK_NULL_HANDLE);
            m_allocation = std::exchange(other.m_allocation, nullptr);
        }
        return *this;
    }
    ~VmaBuffer() { destroy(); }

    [[nodiscard]] bool valid() const noexcept { return m_buffer != VK_NULL_HANDLE; }
    [[nodiscard]] VkBuffer get() const noexcept { return m_buffer; }
    [[nodiscard]] VmaAllocation allocation() const noexcept { return m_allocation; }
    [[nodiscard]] operator VkBuffer() const noexcept { return m_buffer; }

    [[nodiscard]] static std::expected<VmaBuffer, vk::Result> create(
        VmaAllocator allocator, const VkBufferCreateInfo& info,
        const VmaAllocationCreateInfo& allocation_info) noexcept {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = nullptr;
        const VkResult result =
            vmaCreateBuffer(allocator, &info, &allocation_info, &buffer, &allocation, nullptr);
        if (result != VK_SUCCESS) {
            return std::unexpected(vk::Result(result));
        }
        return VmaBuffer(allocator, buffer, allocation);
    }

private:
    void destroy() noexcept {
        if (m_buffer != VK_NULL_HANDLE) {
            vmaDestroyBuffer(m_allocator, m_buffer, m_allocation);
        }
        m_buffer = VK_NULL_HANDLE;
        m_allocation = nullptr;
    }

    VmaAllocator m_allocator = nullptr;
    VkBuffer m_buffer = VK_NULL_HANDLE;
    VmaAllocation m_allocation = nullptr;
};

class VmaImage {
public:
    VmaImage() noexcept = default;
    VmaImage(VmaAllocator allocator, VkImage image, VmaAllocation allocation) noexcept
        : m_allocator(allocator), m_image(image), m_allocation(allocation) {}
    VmaImage(const VmaImage&) = delete;
    VmaImage& operator=(const VmaImage&) = delete;
    VmaImage(VmaImage&& other) noexcept
        : m_allocator(std::exchange(other.m_allocator, nullptr)),
          m_image(std::exchange(other.m_image, VK_NULL_HANDLE)),
          m_allocation(std::exchange(other.m_allocation, nullptr)) {}
    VmaImage& operator=(VmaImage&& other) noexcept {
        if (this != &other) {
            destroy();
            m_allocator = std::exchange(other.m_allocator, nullptr);
            m_image = std::exchange(other.m_image, VK_NULL_HANDLE);
            m_allocation = std::exchange(other.m_allocation, nullptr);
        }
        return *this;
    }
    ~VmaImage() { destroy(); }

    [[nodiscard]] bool valid() const noexcept { return m_image != VK_NULL_HANDLE; }
    [[nodiscard]] VkImage get() const noexcept { return m_image; }
    [[nodiscard]] VmaAllocation allocation() const noexcept { return m_allocation; }
    [[nodiscard]] operator VkImage() const noexcept { return m_image; }

    [[nodiscard]] static std::expected<VmaImage, vk::Result> create(
        VmaAllocator allocator, const VkImageCreateInfo& info,
        const VmaAllocationCreateInfo& allocation_info) noexcept {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = nullptr;
        const VkResult result =
            vmaCreateImage(allocator, &info, &allocation_info, &image, &allocation, nullptr);
        if (result != VK_SUCCESS) {
            return std::unexpected(vk::Result(result));
        }
        return VmaImage(allocator, image, allocation);
    }

private:
    void destroy() noexcept {
        if (m_image != VK_NULL_HANDLE) {
            vmaDestroyImage(m_allocator, m_image, m_allocation);
        }
        m_image = VK_NULL_HANDLE;
        m_allocation = nullptr;
    }

    VmaAllocator m_allocator = nullptr;
    VkImage m_image = VK_NULL_HANDLE;
    VmaAllocation m_allocation = nullptr;
};

}  // namespace mc::detail
