#pragma once

// 过渡期前向声明：让只依赖引用的头文件（GameContext、ClientWorld）不必拖进整个数据层。
// 数据层已经搬进引擎（namespace mc），所以这里前向声明的也是 mc::GameData——
// 不能在 game::data 里再重新声明一个同名类，否则会遮蔽 mc::GameData 变成一个永远不完整的类型。

#include <MyCraft/data.hpp>

namespace mc {
class GameData;
}  // namespace mc

namespace game {

namespace data {
using mc::GameData;
}  // namespace data

using BlockRegistry = mc::GameData;

}  // namespace game
