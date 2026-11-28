#pragma once

// =============================================================================
// 单调时钟
//
// 底层是 std::chrono::steady_clock，与 SDL 的 timer 子系统无关，
// 因此 mc::init 之前也能安全使用。
//
//   mc::Clock clock;
//   while (running) {
//       const double dt = clock.tick();   // 距上一帧的秒数，不做限幅
//       update(dt);
//   }
//
// 需要绝对精度（性能计时）时用 tickNanoseconds() / nowNanoseconds()。
// =============================================================================

#include <cstdint>

namespace mc {

[[nodiscard]] std::uint64_t nowNanoseconds() noexcept;
[[nodiscard]] double nowSeconds() noexcept;

class Clock {
public:
    Clock() noexcept;

    void reset() noexcept;

    // 返回距上次 tick 的秒数。调用即推进，因此每个循环只能用一种 tick。
    double tick() noexcept;

    // 同上，返回纳秒，避免浮点误差累积。
    std::uint64_t tickNanoseconds() noexcept;

    [[nodiscard]] std::uint64_t elapsedNanoseconds() const noexcept;
    [[nodiscard]] double elapsedSeconds() const noexcept;

private:
    std::uint64_t m_last = 0;
    std::uint64_t m_start = 0;
};

}  // namespace mc
