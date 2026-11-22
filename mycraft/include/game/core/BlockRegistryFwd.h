#pragma once

// 过渡期前向声明：让只依赖引用的头文件（GameContext、ClientWorld）不必拖进整个数据层。
// BlockRegistry 目前是 GameData 的兼容别名，A2 会把这些签名直接换成 game::data::GameData。
namespace game {
namespace data {
class GameData;
}
using BlockRegistry = data::GameData;
}  // namespace game