#pragma once
#include <array>
#include <cstdint>
#include <glm/glm.hpp>
#include <string>
#include <vector>

#include "game/core/Blocks.h"

namespace game {
namespace data {
class GameData;
}
}  // namespace game

namespace game::server {

struct BlockChange {
    int32_t x, y, z;
    uint16_t block;
};

struct WorldMetadata {
    std::string worldId;      // 文件夹名，如 "world_1712345"
    std::string displayName;  // 玩家可见的名字
    uint32_t seed = 0;
    int64_t lastPlayedTime = 0;  // Unix 时间戳（毫秒）
};

class WorldSave {
public:
    // 世界存档格式版本。
    //   2: v0.4.0，方块与物品都用数字 id
    //   3: v0.5.0，方块用 resource location，背包用物品 resource location
    static constexpr int kWorldSaveVersion = 3;

    // 传入纯 ID（如 "world_123"），内部自动补全为 "saves/world_123"
    explicit WorldSave(std::string worldId);

    bool HasLevel() const;
    bool HasChanges() const;

    // --- 硬锁机制（防止多开破坏存档） ---
    bool Lock();
    void Unlock();
    bool IsLocked() const;

    // --- 核心数据读写 ---
    // level.json (包含版本、元数据、出生点)
    bool LoadLevel(WorldMetadata& outMeta, glm::vec3& outSpawn);
    void SaveLevel(const WorldMetadata& meta, const glm::vec3& spawn);

    // changes.json：方块以 resource location 存储，读回时按当前 id 表解析
    std::vector<BlockChange> LoadChanges(const game::data::GameData& data);
    void SaveChanges(const std::vector<BlockChange>& changes, const game::data::GameData& data);

    // players/<name>.json：背包以物品 resource location 存储，
    // 读回时按当前物品表解析并重灌堆叠上限组件。
    bool LoadPlayer(const std::string& name, glm::vec3& pos, float& yaw, float& pitch,
                    std::array<ItemStack, 36>& inventory, const game::data::GameData& data);
    void SavePlayer(const std::string& name, const glm::vec3& pos, float yaw, float pitch,
                    const std::array<ItemStack, 36>& inventory, const game::data::GameData& data);

    // 心跳刷新锁（内部节流，1 秒最多写一次）
    void RefreshLock();

    // 启动时扫描所有世界目录，清理因异常退出遗留的过期锁
    static void CleanupStaleLocks();

    // --- 静态工具方法（供 UI 层调用） ---

    // 扫描 saves/ 目录下所有合法的存档，按最后游玩时间降序排列
    static std::vector<WorldMetadata> ListAllWorlds();

    // 创建一个新世界，并生成对应的 level.json，返回 worldId
    static std::string CreateNewWorld(const std::string& displayName, const std::string& seedInput = "");

    // 删除整个世界文件夹（包含内部所有文件和玩家数据）
    static bool DeleteWorld(const std::string& worldId);

    const std::string& GetWorldId() const { return m_worldId; }

private:
    std::string m_worldId;  // 纯 ID
    std::string m_dir;      // 完整相对路径 "saves/world_xxx"

    // 心跳节流时间戳
    int64_t m_lastLockWriteMs = 0;

    static constexpr const char* LEVEL_FILE = "level.json";
    static constexpr const char* LEVEL_TMP = "level.json.tmp";
    static constexpr const char* CHANGES_FILE = "changes.json";
    static constexpr const char* LOCK_FILE = "session.lock";
    static constexpr const char* PLAYERS_DIR = "players";

    std::string LevelPath() const { return m_dir + "/" + LEVEL_FILE; }
    std::string LevelTmpPath() const { return m_dir + "/" + LEVEL_TMP; }
    std::string ChangesPath() const { return m_dir + "/" + CHANGES_FILE; }
    std::string LockPath() const { return m_dir + "/" + LOCK_FILE; }
    std::string PlayerPath(const std::string& name) const { return m_dir + "/" + PLAYERS_DIR + "/" + name + ".json"; }
    static std::string SanitizeName(const std::string& in);
};

}  // namespace game::server