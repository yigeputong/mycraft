#include "MyCraft/rhi.hpp"

#include <algorithm>
#include <unordered_set>

#include "backend.hpp"

namespace mc {

bool VertexLayout::valid() const noexcept {
    // 空布局 = 不读顶点输入（全屏三角形）。
    if (attributes.empty()) {
        return stride == 0;
    }
    if (stride == 0 || stride > (1u << 20)) {
        return false;
    }

    std::unordered_set<std::uint32_t> used_locations;
    for (const VertexAttribute& attribute : attributes) {
        const std::uint32_t locations = locationCount(attribute.format);
        if (locations == 0) {
            return false;
        }
        if (attribute.location + locations > 64) {
            return false;
        }
        if (attribute.offset + formatSizeBytes(attribute.format) > stride) {
            return false;
        }
        for (std::uint32_t i = 0; i < locations; ++i) {
            if (!used_locations.insert(attribute.location + i).second) {
                return false;
            }
        }
    }
    return true;
}

// =============================================================================
// 后端分发：这里只做选择，不碰任何图形 API 细节。
// =============================================================================

bool IDevice::isAvailable(Backend backend) noexcept {
    switch (backend) {
        case Backend::OpenGL: return isOpenGlAvailable();
        case Backend::Vulkan: return isVulkanAvailable();
    }
    return false;
}

Expected<std::shared_ptr<IDevice>> createDevice(Backend backend, const DeviceDesc& desc) {
    switch (backend) {
        case Backend::OpenGL: return createOpenGlDevice(desc);
        case Backend::Vulkan: return createVulkanDevice(desc);
    }
    return failAs<std::shared_ptr<IDevice>>("unknown graphics backend");
}

}  // namespace mc
