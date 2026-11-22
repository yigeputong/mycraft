#pragma once
#include <cstdint>
#include <string>

#include "game/core/ResourceLocation.h"

namespace game {

using BlockId = uint16_t;
constexpr BlockId AIR_ID = 0;
[[maybe_unused]] constexpr BlockId UNKNOWN_ID = 0xFFFF;

enum class ToolType : uint8_t { None, Pickaxe, Axe, Shovel, Hoe, Sword };
enum class TintMode : uint8_t { None = 0, Grass, Foliage, Water };

struct BlockFaceTex {
    std::string tile;
    TintMode tint = TintMode::None;
};

struct BlockRender {
    BlockFaceTex all;
    BlockFaceTex top;
    BlockFaceTex bottom;
    BlockFaceTex side;

    bool isOpaque = true;
    bool isCross = false;
    bool isLiquid = false;
    bool isLeaves = false;
    int luminance = 0;

    const BlockFaceTex& ForTop() const { return all.tile.empty() ? top : all; }
    const BlockFaceTex& ForBottom() const { return all.tile.empty() ? bottom : all; }
    const BlockFaceTex& ForSide() const { return all.tile.empty() ? side : all; }
};

struct BlockProperties {
    bool isSolid = true;
    float hardness = 0.0f;
    ToolType bestTool = ToolType::None;
    int harvestTier = 0;
};

struct BlockDefinition {
    BlockId id = AIR_ID;
    ResourceLocation location{"mycraft", "air"};
    std::string displayName = "Air";
    BlockRender render;
    BlockProperties props;

    // false 表示这个方块不进物品表（水、空气这类）。
    // JSON 里写 "item": false 关闭。
    bool providesItem = true;
};

}  // namespace game