// 世界目录、玩家档案与方块覆盖层的读写。
#pragma once

#include <MyCraft/data.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "game/player/Player.h"
#include "game/ui/Ui.h"
#include "game/world/TerrainWorld.h"

namespace game::app {

[[nodiscard]] std::vector<game::ui::WorldEntry> scanWorlds();
[[nodiscard]] std::string createWorld(std::string_view display_name, std::string_view seed_text);
[[nodiscard]] std::string worldDirectory(std::string_view world_id);
// 联机：用服务端下发的种子建/复用 saves/net_seed<seed> 世界。
[[nodiscard]] std::string createNetworkWorld(std::uint32_t seed, float spawn_x, float spawn_z);
[[nodiscard]] bool deleteWorld(std::string_view world_id);

struct WorldMeta {
    std::string id;
    std::string directory;
    std::uint32_t seed = 114514U;
    glm::vec3 spawn{8.5F, 128.0F, 8.5F};
};

[[nodiscard]] std::optional<WorldMeta> loadWorldMeta(std::string_view world_id);
void touchWorld(std::string_view directory);

struct SavedPlayer {
    game::player::State player;
    std::uint8_t hotbar = 0;
    std::array<mc::ItemStack, game::ui::kInventorySize> inventory{};
};

[[nodiscard]] std::optional<SavedPlayer> loadPlayer(std::string_view directory, const mc::GameData& data);
void savePlayer(std::string_view directory, const game::player::State& player, const game::ui::State& ui_state);

// 方块覆盖层：只存玩家改过的格子（世界本身按种子重生成）。
struct BlockEditsLoad {
    std::vector<game::world::TerrainWorld::BlockEdit> edits;
    bool migrated_from_legacy = false;
};

[[nodiscard]] BlockEditsLoad loadBlocks(std::string_view directory);
void saveBlocks(std::string_view directory, const game::world::TerrainWorld& terrain);

}  // namespace game::app
