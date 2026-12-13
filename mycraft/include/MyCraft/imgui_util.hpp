// MyCraft Engine
// Copyright (c) 2026 yigeputong <https://github.com/yigeputong/mycraft>
// SPDX-License-Identifier: MIT

/**
 * # CategoryImGuiUtil
 *
 * ImGui 常用写法的无警告包装。
 *
 * ImGui 的颜色宏与标志位都用 `int` 参与位运算（IM_COL32 内部直接左移，
 * ImGuiXxxFlags 是 `typedef int`），在 clang-tidy 的 bugprone-signed-bitwise
 * 下每个站点都会报负号位运算。这里集中成两处：一处 NOLINT（宏内部无法改），
 * 一处显式转 unsigned 后折叠。
 */

#pragma once

#include <imgui.h>

namespace mc {

/** IM_COL32 的 constexpr 包装。参数与宏一致，取值范围 0..255。 */
constexpr ImU32 mcCol32(int r, int g, int b, int a) {
    // IM_COL32 把参数转 ImU32 后直接左移，移位量是 int 字面量，无法从外部消掉。
    return IM_COL32(r, g, b, a);  // NOLINT(bugprone-signed-bitwise)
}

/**
 * 把若干个 ImGui 标志位按位或起来。
 *
 * ImGui*Flags 都是 `typedef int`，直接 `|` 会被判成有符号位运算；这里逐个
 * 转 unsigned 再折叠，最后转回 int（标志位都在低 31 位内，窄化不丢信息）。
 */
template <class... Fs>
constexpr int mcOrFlags(Fs... flags) {
    return static_cast<int>((static_cast<unsigned>(flags) | ...));
}

}  // namespace mc
