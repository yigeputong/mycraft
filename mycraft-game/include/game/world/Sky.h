// 昼夜循环的纯数据层：天空颜色由着色器算，这里只提供"太阳在哪、白天多少"。
//
// 单独抽出来是为了能在单元测试里锁住公式——着色器里的时间公式一旦和 HUD 的时间
// 对不上（比如 12 点太阳不在头顶），光看截图很难发现。

#pragma once

#include <glm/glm.hpp>

namespace game::world {

/**
 * 一个游戏日对应的现实秒数。
 *
 * 与旧客户端的 kDayLengthSec 保持一致：5 分钟一昼夜，方便调试时观察日出日落。
 */
inline constexpr float kDayLengthSeconds = 300.0F;

/**
 * \param time_of_day 一天中的小时数（0..24），8 是清晨。
 * \returns 太阳方向（单位向量，Y 向上）。
 */
[[nodiscard]] glm::vec3 sunDirection(float time_of_day);

/**
 * \returns 白天程度：0 夜、1 昼；对应片元里的 `clamp(sun.y * 2, 0, 1)`。
 */
[[nodiscard]] float dayFactor(float time_of_day);

/**
 * \returns 暮光程度：太阳贴近地平线时最大（0..1）。
 */
[[nodiscard]] float twilightFactor(float time_of_day);

/**
 * \param time_of_day 当前小时数（0..24）。
 * \param delta_seconds 经过的现实秒数。
 * \returns 推进后的小时数，跨过 24 回绕到 0。
 */
[[nodiscard]] float advanceTimeOfDay(float time_of_day, float delta_seconds) noexcept;

}  // namespace game::world
