#pragma once

// =============================================================================
// 后端注册表（私有头，不属于公开 API）
//
// 每个后端在自己的 TU 里声明一组静态初始化代码，往注册表里塞一条记录；
// rhi.cpp 的 createDevice / isAvailable 只查表，不直接引用任何后端符号。
//
// 为什么要这样：以前 rhi.cpp 用 #ifdef + 直接调工厂，于是"rhi.cpp 引用了谁"
// 和"最终链接了谁"是两件事，不一致就变成 undefined symbol。改成注册表以后，
// 链接行上有哪个后端，表里就有哪一条；没有的查表返回 nullptr，给一条能看懂的
// 错误。代价是后端库必须 whole-archive 链接 —— 静态库里的 .obj 没人引用就
// 不会被拉进来，静态初始化也就不会跑。
// =============================================================================

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "MyCraft/rhi.hpp"

namespace mc {

// 后端内部符号：注册表要用，所以留在这里；不属于公开头。
[[nodiscard]] Expected<std::shared_ptr<IDevice>> createOpenGlDevice(const DeviceDesc& desc);
[[nodiscard]] Expected<std::shared_ptr<IDevice>> createVulkanDevice(const DeviceDesc& desc);

[[nodiscard]] bool isOpenGlAvailable() noexcept;
[[nodiscard]] bool isVulkanAvailable() noexcept;

namespace detail {

/** 一个后端在注册表里的全部信息。 */
struct BackendEntry {
    Backend backend;
    bool (*available)() noexcept;
    Expected<std::shared_ptr<IDevice>> (*create)(const DeviceDesc&);
};

inline constexpr std::size_t kMaxRegisteredBackends = 4;

/**
 * 注册表本体。
 *
 * 用函数内静态对象而不是全局对象：初始化顺序有保证（第一次调用时构造），
 * 而且不需要在头文件里写 extern 定义。
 */
inline std::array<BackendEntry, kMaxRegisteredBackends>& backendTable() noexcept {
    static std::array<BackendEntry, kMaxRegisteredBackends> table{};
    return table;
}

inline std::size_t& backendCount() noexcept {
    static std::size_t count = 0;
    return count;
}

/**
 * 登记一个后端。返回 false 表示表满或该后端已经登记过。
 *
 * 只在静态初始化期调用，之后注册表视为只读。
 */
inline bool registerBackend(const BackendEntry& entry) noexcept {
    std::array<BackendEntry, kMaxRegisteredBackends>& table = backendTable();
    std::size_t& count = backendCount();

    for (std::size_t i = 0; i < count; ++i) {
        if (table[i].backend == entry.backend) {
            return false;  // 重复注册，忽略后来者
        }
    }
    if (count >= table.size()) {
        return false;
    }
    table[count] = entry;
    ++count;
    return true;
}

/** 查表；没登记过返回 nullptr。 */
[[nodiscard]] inline const BackendEntry* findBackend(Backend backend) noexcept {
    std::array<BackendEntry, kMaxRegisteredBackends>& table = backendTable();
    const std::size_t count = backendCount();
    for (std::size_t i = 0; i < count; ++i) {
        if (table[i].backend == backend) {
            return &table[i];
        }
    }
    return nullptr;
}

}  // namespace detail
}  // namespace mc
