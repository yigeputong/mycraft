#pragma once
#include <cstdint>
#include <string>

#include "game/core/BlockTypes.h"

namespace game::data {

// 物品与方块是两套 id 空间：BlockId 表达"世界里那一格是什么"，
// ItemId 表达"背包里那一堆是什么"。二者只在 placeBlock 字段上发生关联。
using ItemId = uint16_t;
constexpr ItemId NO_ITEM = 0;

struct ItemDefinition {
    ItemId id = NO_ITEM;
    ResourceLocation location{"mycraft", "unknown"};
    std::string displayName;          // 空表示走 i18n 键派生
    BlockId placeBlock = UNKNOWN_ID;  // UNKNOWN_ID 表示纯物品，不能放置
    int maxStackSize = 64;

    [[nodiscard]] bool IsBlockItem() const { return placeBlock != UNKNOWN_ID; }
};

}  // namespace game::data