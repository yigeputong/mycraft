#pragma once

// 兼容头。类型定义已拆到 BlockTypes.h，加载与查询实现搬到 game/data/GameData.h。
// 保留这个别名是为了让全项目 40 余处 `game::BlockRegistry` 签名零改动；
// A2 会逐个改成 `game::data::GameData`，改完这个文件即可删除。
#include "game/core/BlockRegistryFwd.h"
#include "game/core/BlockTypes.h"
#include "game/data/GameData.h"