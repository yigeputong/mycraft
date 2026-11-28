#pragma once

// =============================================================================
// 引擎入口
//
//   mc::Config config;
//   config.app_name = "Mycraft";
//   config.features = mc::Feature::Video | mc::Feature::Network;
//   if (auto status = mc::init(config); !status) {
//       // 注意：init 不挂任何日志 sink，失败原因只能靠返回值带出去
//       return 1;
//   }
//   ...
//   mc::shutdown();
//
// 没有单例、没有 IGame 钩子。引擎只提供能力，循环归调用方。
//
// 约定：
//   - init 之前 log / file / platform / clock 全部可用（没有 sink 时日志静默丢弃）；
//   - init 不自动挂 sink，谁要输出谁 addSink；
//   - shutdown 幂等：flush sink → 清空 sink → SDL_Quit。
// =============================================================================

#include <cstdint>
#include <string>

#include "MyCraft/error.hpp"
#include "MyCraft/log.hpp"

namespace mc {

enum class Feature : std::uint8_t {
    None = 0,
    Video = 1u << 0,
    Audio = 1u << 1,
    Network = 1u << 2,
};

[[nodiscard]] constexpr Feature operator|(Feature lhs, Feature rhs) noexcept {
    return static_cast<Feature>(static_cast<std::uint8_t>(lhs) |
                                static_cast<std::uint8_t>(rhs));
}

[[nodiscard]] constexpr Feature operator&(Feature lhs, Feature rhs) noexcept {
    return static_cast<Feature>(static_cast<std::uint8_t>(lhs) &
                                static_cast<std::uint8_t>(rhs));
}

[[nodiscard]] constexpr bool hasFeature(Feature set, Feature flag) noexcept {
    return (set & flag) != Feature::None;
}

struct Config {
    std::string app_name = "Mycraft";
    std::string org_name = "org.mycraft";
    std::string version = "0.5.0";
    std::string assets_root = "assets";

    // 默认全开；专用服务端只要 Feature::Network。
    Feature features = Feature::Video | Feature::Audio | Feature::Network;

    // 只作用于引擎内部自己的 Logger，不影响业务模块。
    LogLevel log_level = LogLevel::Info;
};

// 初始化 SDL 并记录配置。已初始化时直接返回 ok()。
[[nodiscard]] Status init(const Config& config);

void shutdown();

[[nodiscard]] bool initialized() noexcept;
[[nodiscard]] Feature features() noexcept;

// init 之前返回默认构造的 Config，因此可安全早读。
[[nodiscard]] const Config& config() noexcept;

}  // namespace mc
