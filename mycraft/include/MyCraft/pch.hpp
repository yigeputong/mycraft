// =============================================================================
// 预编译头：**只放标准库**（glm 例外）。
//
// 为什么不放第三方：PCH 里的内容会在挂载 target 的每一个 TU 里先行展开。
// 一旦放进 SDL3 / imgui / nlohmann / vulkan / stb，它们的宏（SDL 的 main 宏、
// imgui 的 IMGUI_DEFINE_MATH_OPERATORS、vulkan-hpp 的开关）就会全局生效，
// include 顺序也不再可控——这类问题是"换个 TU 编不过"级别的隐雷。
// 第三方依赖只能走各自 target 的 PRIVATE/PUBLIC 链接。
//
// 这里的头不是任何 TU 的依赖来源：每个 .cpp 仍然必须写全自己需要的 include。
// 验证方式见 result.md——把编译命令里的 PCH 参数摘掉后 clang-cl -fsyntax-only 必须照样过。
//
// 只收"绝大多数 TU 都要、而且本身解析成本高"的头。加头之前先想清楚：
// 这个头会被 13 个 target 各编译一次，摊销到 TU 上不划算就别加。
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

// glm 是引擎的公开数学依赖（公开头里合法出现），且几乎每个渲染相关 TU 都会带，
// 解析成本明显高于标准库头，放进来收益最大。
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
