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
// 后端分发
//
// 这里引用工厂函数就等于把那个后端的 .obj 拖进链接，所以每个 case 都按模块开关
// 编译。没链进来的后端在这里直接"不存在"：isAvailable 返回 false，
// createDevice 返回一条能看懂的错误，而不是 undefined symbol。
// =============================================================================

bool IDevice::isAvailable(Backend backend) noexcept {
    switch (backend) {
#if defined(MC_ENABLE_RHI_GL)
        case Backend::OpenGL: return isOpenGlAvailable();
#endif
#if defined(MC_ENABLE_RHI_VK)
        case Backend::Vulkan: return isVulkanAvailable();
#endif
        default: break;
    }
    return false;
}

Expected<std::shared_ptr<IDevice>> createDevice(Backend backend, const DeviceDesc& desc) {
    switch (backend) {
#if defined(MC_ENABLE_RHI_GL)
        case Backend::OpenGL: return createOpenGlDevice(desc);
#endif
#if defined(MC_ENABLE_RHI_VK)
        case Backend::Vulkan: return createVulkanDevice(desc);
#endif
        default: break;
    }
    return failAs<std::shared_ptr<IDevice>>(
        "this graphics backend was not compiled into the engine "
        "(enable MC_ENABLE_RHI_GL or MC_ENABLE_RHI_VK)");
}

}  // namespace mc
