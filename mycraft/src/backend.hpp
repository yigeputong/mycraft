#pragma once

// =============================================================================
// 后端工厂声明（私有头，不属于公开 API）
//
// rhi.cpp 里的 mc::createDevice / IDevice::isAvailable 按 Backend 分发到这里。
// 每个后端只暴露一个工厂和一个可用性探测，其余细节留在各自的 .cpp 里。
// =============================================================================

#include "MyCraft/rhi.hpp"

namespace mc {

[[nodiscard]] Expected<std::shared_ptr<IDevice>> createOpenGlDevice(const DeviceDesc& desc);
[[nodiscard]] Expected<std::shared_ptr<IDevice>> createVulkanDevice(const DeviceDesc& desc);

[[nodiscard]] bool isOpenGlAvailable() noexcept;
[[nodiscard]] bool isVulkanAvailable() noexcept;

}  // namespace mc
