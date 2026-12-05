#pragma once

// ---- 过渡转发头（R6-2）----
// 资源定位符（mycraft:stone 这一层命名）。
// 这些类型已经搬进引擎（namespace mc），本文件只做名字转出。
// R7 清扫时整个文件删除，游戏侧改为直接 include <MyCraft/data.hpp>。

#include <MyCraft/data.hpp>

namespace game {
using namespace mc;
}  // namespace game