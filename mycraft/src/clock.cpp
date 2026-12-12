#include <chrono>
#include <cstdint>

#include "MyCraft/platform.hpp"

namespace mc {
namespace {

[[nodiscard]] std::uint64_t steadyNowNanoseconds() noexcept {
    const auto elapsed =
        std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
}

constexpr double kNanosecondsPerSecond = 1'000'000'000.0;

}  // namespace

std::uint64_t nowNanoseconds() noexcept { return steadyNowNanoseconds(); }

double nowSeconds() noexcept {
    return static_cast<double>(steadyNowNanoseconds()) / kNanosecondsPerSecond;
}

Clock::Clock() noexcept : m_last(steadyNowNanoseconds()), m_start(m_last) {}

void Clock::reset() noexcept {
    m_last = steadyNowNanoseconds();
    m_start = m_last;
}

double Clock::tick() noexcept {
    const std::uint64_t now = steadyNowNanoseconds();
    const std::uint64_t delta = now - m_last;
    m_last = now;
    return static_cast<double>(delta) / kNanosecondsPerSecond;
}

std::uint64_t Clock::tickNanoseconds() noexcept {
    const std::uint64_t now = steadyNowNanoseconds();
    const std::uint64_t delta = now - m_last;
    m_last = now;
    return delta;
}

std::uint64_t Clock::elapsedNanoseconds() const noexcept {
    return steadyNowNanoseconds() - m_start;
}

double Clock::elapsedSeconds() const noexcept {
    return static_cast<double>(elapsedNanoseconds()) / kNanosecondsPerSecond;
}

}  // namespace mc
