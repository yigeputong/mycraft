#include "game/world/Sky.h"

#include <algorithm>
#include <cmath>

namespace game::world {
namespace {

constexpr float kPi = 3.14159265358979323846F;
constexpr float kTwoPi = 6.28318530717958647692F;
constexpr float kHalfPi = 1.57079632679489661923F;

// 与 sky.frag 的 sun_direction 逐字对应：时间角度按"6 点日出、12 点正午、18 点
// 日落"摆放，Z 分量 0.3 让太阳略偏南，正午也有一点斜角，阴影和辉光不会太死板。
[[nodiscard]] glm::vec3 rawSunDirection(float time_of_day) {
    const float angle = (time_of_day / 24.0F) * kTwoPi - kHalfPi;
    return glm::normalize(glm::vec3(std::cos(angle), std::sin(angle), 0.3F));
}

}  // namespace

glm::vec3 sunDirection(float time_of_day) { return rawSunDirection(time_of_day); }

float dayFactor(float time_of_day) {
    const float sun_height = rawSunDirection(time_of_day).y;
    return std::clamp(sun_height * 2.0F, 0.0F, 1.0F);
}

float twilightFactor(float time_of_day) {
    const float sun_height = rawSunDirection(time_of_day).y;
    return std::clamp(1.0F - std::abs(sun_height) * 3.0F, 0.0F, 1.0F);
}

float advanceTimeOfDay(float time_of_day, float delta_seconds) noexcept {
    const float hours_per_second = 24.0F / kDayLengthSeconds;
    float next = std::fmod(time_of_day + hours_per_second * delta_seconds, 24.0F);
    if (next < 0.0F) {
        next += 24.0F;
    }
    return next;
}

}  // namespace game::world
