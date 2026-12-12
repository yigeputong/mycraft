// 进入一个已存在的世界：读元数据/玩家档案，重置区块，备好出生区块。
#pragma once

#include <MyCraft/data.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "game/app/AppOptions.h"
#include "game/entity/EntityWorld.h"
#include "game/entity/PigWorld.h"
#include "game/player/Player.h"
#include "game/ui/Ui.h"
#include "game/world/LodRenderer.h"
#include "game/world/TerrainView.h"
#include "game/world/TerrainWorld.h"

namespace game::app {

struct WorldSession {
    mc::IDevice& device;
    const mc::GameData& data;
    game::ui::State& state;
    game::world::TerrainView& terrain;
    game::world::TerrainWorld& terrain_world;
    game::world::LodRenderer& lod;
    game::entity::EntityWorld& items;
    game::entity::PigWorld& pigs;
    const std::vector<mc::BlockId>& palette;
    bool net_connected;
    float model_animation;
    std::uint32_t& world_seed;
    std::string& current_world_id;
    std::string& current_world_dir;
    bool& world_active;
    std::uint64_t& last_saved_revision;
    game::player::State& player;
};

// 调用前必须没有帧在录制（启动时天然满足；主循环里的调用在 beginFrame 之前）。
bool enterWorld(WorldSession& session, std::string_view id, const Radii& radii);

}  // namespace game::app
