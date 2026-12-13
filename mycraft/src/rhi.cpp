#include "MyCraft/rhi.hpp"

#include <cstdint>
#include <memory>
#include <unordered_set>

#include "MyCraft/core.hpp"
#include "backend.hpp"

namespace mc {

bool VertexLayout::valid() const noexcept {
    // 空布局 = 不读顶点输入（全屏三角形）。
    if (attributes.empty()) {
        return stride == 0;
    }
    if (stride == 0 || stride > (1U << 20U)) {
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
// 只查注册表，不直接引用任何后端符号：链接行上有哪个后端，表里就有哪一条。
// 没链进来的后端查表为 nullptr，isAvailable 返回 false，createDevice 返回一条
// 能看懂的错误，而不是 undefined symbol。
// =============================================================================

bool IDevice::isAvailable(Backend backend) noexcept {
    const detail::BackendEntry* entry = detail::findBackend(backend);
    return entry != nullptr && entry->available != nullptr && entry->available();
}

Expected<std::shared_ptr<IDevice>> createDevice(Backend backend, const DeviceDesc& desc) {
    const detail::BackendEntry* entry = detail::findBackend(backend);
    if (entry == nullptr || entry->create == nullptr) {
        return failAs<std::shared_ptr<IDevice>>(
            "this graphics backend was not linked into the engine "
            "(link mc, or mc-rhi which brings every enabled backend)");
    }
    return entry->create(desc);
}

}  // namespace mc
