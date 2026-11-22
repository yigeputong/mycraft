#pragma once
#include "game/core/BlockRegistryFwd.h"

namespace game {

// Game 与 GameServer 各自持有一份数据快照，GameContext 绑定其引用。
// 生命周期：数据快照必须先于所有 GameContext 引用方构造，后于其析构。
struct GameContext {
    BlockRegistry& registry;
};

}  // namespace game