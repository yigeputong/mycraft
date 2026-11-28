#include "game/server/WorldSave.h"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_iostream.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <nlohmann/json.hpp>

#include "MyCraft/tool/FileTool.hpp"
#include "MyCraft/tool/Log.hpp"

#include "game/core/BlockTypes.h"
#include "game/data/GameData.h"
#include "game/data/ItemTypes.h"

using json = nlohmann::json;

namespace game::server {

namespace {
constexpr const char* SAVES_DIR = "saves";

// 锁过期阈值：超过此时间未刷新，视为持有者已死
// Android 冷启动到点击 Play 通常需要 2~3 秒，5 秒足以避免误判。
constexpr int64_t kLockStaleThresholdMs = 5000;

// 心跳刷新间隔（毫秒）
constexpr int64_t kLockRefreshIntervalMs = 1000;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// 通过尝试打开文件来判断是否存在，代替 fs::exists
bool FileExists(const std::string& path) {
    SDL_IOStream* io = SDL_IOFromFile(Eng::tool::GetWritablePath(path).c_str(), "r");
    if (io) {
        SDL_CloseIO(io);
        return true;
    }
    return false;
}

// 生成跨平台一致的 xorshift32 种子
uint32_t GenerateSeed() {
    static uint32_t state = static_cast<uint32_t>(std::chrono::system_clock::now().time_since_epoch().count());
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

uint32_t HashStringToSeed(const std::string& str) {
    uint32_t hash = 2166136261u;
    for (char c : str) {
        hash ^= static_cast<uint8_t>(c);
        hash *= 16777619u;
    }
    return hash;
}
}  // namespace

WorldSave::WorldSave(std::string worldId) : m_worldId(std::move(worldId)) {
    // 清理可能带入的 "./" 或 "saves/" 前缀，保证纯 ID
    if (m_worldId.starts_with("./")) {
        m_worldId = m_worldId.substr(2);
    }
    if (m_worldId.starts_with("saves/")) {
        m_worldId = m_worldId.substr(6);
    }

    m_dir = std::string(SAVES_DIR) + "/" + m_worldId;

    // 创建目录
    std::string fullDir = Eng::tool::GetWritablePath(m_dir);
    SDL_CreateDirectory(fullDir.c_str());

    std::string playersPath = m_dir + "/" + PLAYERS_DIR;
    std::string fullPlayersDir = Eng::tool::GetWritablePath(playersPath);
    SDL_CreateDirectory(fullPlayersDir.c_str());
}

std::string WorldSave::SanitizeName(const std::string& in) {
    std::string out;
    for (char c : in) {
        if (std::isalnum((unsigned char)c) || c == '_' || c == '-')
            out += c;
    }
    return out.empty() ? "player" : out;
}

bool WorldSave::HasLevel() const {
    return FileExists(LevelPath());
}
bool WorldSave::HasChanges() const {
    return FileExists(ChangesPath());
}

bool WorldSave::IsLocked() const {
    // 先用 SDL 静默判断文件是否存在，避免文件不存在时触发 ReadFileToMemory 的 ERROR 日志
    if (!FileExists(LockPath())) {
        return false;
    }

    std::string path = Eng::tool::GetWritablePath(LockPath());
    auto data = Eng::tool::ReadFileToMemory(path);
    if (data.empty())
        return false;

    int64_t timestamp = 0;
    try {
        auto j = json::parse(data.begin(), data.end());
        timestamp = j.value("timestamp", (int64_t)0);
    } catch (...) {
        // 旧格式纯文本 "locked" 或文件损坏 → 视为过期锁，自动清理
        SDL_RemovePath(path.c_str());
        return false;
    }

    if (timestamp <= 0) {
        SDL_RemovePath(path.c_str());
        return false;
    }

    int64_t now = NowMs();
    if (now - timestamp > kLockStaleThresholdMs) {
        // 时间戳过期（大退清后台 / 崩溃 / 僵死）→ 自动清理，允许接管
        SDL_RemovePath(path.c_str());
        return false;
    }

    return true;
}

bool WorldSave::Lock() {
    if (IsLocked())
        return false;

    int64_t now = NowMs();
    json j;
    j["timestamp"] = now;

    std::string path = Eng::tool::GetWritablePath(LockPath());
    if (!Eng::tool::WriteStringToFile(path, j.dump()))
        return false;

    m_lastLockWriteMs = now;
    return true;
}

void WorldSave::Unlock() {
    std::string path = Eng::tool::GetWritablePath(LockPath());
    SDL_RemovePath(path.c_str());
}

void WorldSave::RefreshLock() {
    int64_t now = NowMs();
    // 节流：距离上次写入不足 1 秒则跳过
    if (now - m_lastLockWriteMs < kLockRefreshIntervalMs)
        return;
    m_lastLockWriteMs = now;

    json j;
    j["timestamp"] = now;

    std::string path = Eng::tool::GetWritablePath(LockPath());
    Eng::tool::WriteStringToFile(path, j.dump());
}

void WorldSave::CleanupStaleLocks() {
    std::string savesDir = Eng::tool::GetWritablePath(SAVES_DIR);
    SDL_CreateDirectory(savesDir.c_str());

    SDL_EnumerateDirectory(
        savesDir.c_str(),
        [](void* /*userdata*/, const char* dirname, const char* fname) -> SDL_EnumerationResult {
            std::string fullPath = std::string(dirname) + "/" + fname;
            SDL_PathInfo info;
            if (!SDL_GetPathInfo(fullPath.c_str(), &info))
                return SDL_ENUM_CONTINUE;
            if (info.type != SDL_PATHTYPE_DIRECTORY)
                return SDL_ENUM_CONTINUE;

            // 构造 WorldSave 并触发 IsLocked() 的自动清理逻辑
            WorldSave ws(fname);
            ws.IsLocked();
            return SDL_ENUM_CONTINUE;
        },
        nullptr);
}

bool WorldSave::LoadLevel(WorldMetadata& outMeta, glm::vec3& outSpawn) {
    std::string path = Eng::tool::GetWritablePath(LevelPath());
    auto data = Eng::tool::ReadFileToMemory(path);
    if (data.empty())
        return false;

    try {
        auto j = json::parse(data.begin(), data.end());
        outMeta.worldId = m_worldId;
        outMeta.displayName = j.value("name", m_worldId);  // 兼容旧存档
        outMeta.seed = j.value("seed", 0u);
        outMeta.lastPlayedTime = j.value("lastPlayed", (int64_t)0);

        outSpawn = glm::vec3(j.value("spawnX", 0.0f), j.value("spawnY", 256.0f), j.value("spawnZ", 0.0f));
        return true;
    } catch (...) {
        return false;
    }
}

void WorldSave::SaveLevel(const WorldMetadata& meta, const glm::vec3& spawn) {
    json j;
    j["version"] = kWorldSaveVersion;
    j["name"] = meta.displayName;
    j["seed"] = meta.seed;
    j["lastPlayed"] = meta.lastPlayedTime;
    j["spawnX"] = spawn.x;
    j["spawnY"] = spawn.y;
    j["spawnZ"] = spawn.z;

    std::string tmpPath = Eng::tool::GetWritablePath(LevelTmpPath());
    std::string realPath = Eng::tool::GetWritablePath(LevelPath());

    // 原子写入：先写 .tmp，成功后直接覆盖
    if (Eng::tool::WriteStringToFile(tmpPath, j.dump(2))) {
        SDL_RenamePath(tmpPath.c_str(), realPath.c_str());
    }
}

namespace {

constexpr const char* kLegacyBlockNames[] = {
    "mycraft:air",          // 0
    "mycraft:stone",        // 1
    "mycraft:dirt",         // 2
    "mycraft:grass_block",  // 3
    "mycraft:sand",         // 4
    "mycraft:snow",         // 5
    "mycraft:ice",          // 6
    "mycraft:glass",        // 7
    "mycraft:oak_log",      // 8
    "mycraft:oak_planks",   // 9
    "mycraft:oak_leaves",   // 10
    "mycraft:water",        // 11
    "mycraft:short_grass",  // 12
    "mycraft:poppy",        // 13
    "mycraft:dandelion",    // 14
    "mycraft:torch",        // 15
};

// 把背包里的一条记录解析成物品 id。
// 新格式是 { "item": "mycraft:stone" }；旧格式是 { "id": 1 }（v0.4.0 的方块数字 id）。
// 解析不出来返回 NO_ITEM，由调用方计入 dropped。
data::ItemId ResolveItemIdFromJson(const json& value, const game::data::GameData& data, size_t& legacyCount) {
    if (value.is_string()) {
        const data::ItemDefinition* def = data.FindItem(value.get<std::string>());
        return def ? def->id : data::NO_ITEM;
    }

    if (value.is_number_integer() || value.is_number_unsigned()) {
        ++legacyCount;
        const auto legacyId = value.get<unsigned int>();
        if (legacyId >= std::size(kLegacyBlockNames))
            return data::NO_ITEM;
        // 旧数字是方块 id：先还原成方块名，再找同名物品（方块物品与方块同 resource location）
        const data::ItemDefinition* def = data.FindItem(std::string{kLegacyBlockNames[legacyId]});
        return def ? def->id : data::NO_ITEM;
    }

    return data::NO_ITEM;
}

}  // namespace

std::vector<BlockChange> WorldSave::LoadChanges(const game::data::GameData& data) {
    std::vector<BlockChange> out;
    std::string path = Eng::tool::GetWritablePath(ChangesPath());
    auto raw = Eng::tool::ReadFileToMemory(path);
    if (raw.empty())
        return out;

    size_t legacyCount = 0;
    size_t droppedCount = 0;

    try {
        auto j = json::parse(raw.begin(), raw.end());
        if (!j.is_array())
            return out;

        for (auto& e : j) {
            if (!e.contains("b")) {
                ++droppedCount;
                continue;
            }

            const json& b = e["b"];
            BlockId resolved = UNKNOWN_ID;

            if (b.is_string()) {
                resolved = data.Get(b.get<std::string>()).id;
            } else if (b.is_number_integer() || b.is_number_unsigned()) {
                const auto legacyId = b.get<unsigned int>();
                ++legacyCount;
                if (legacyId < std::size(kLegacyBlockNames)) {
                    resolved = data.Get(std::string{kLegacyBlockNames[legacyId]}).id;
                }
            }

            if (resolved == UNKNOWN_ID) {
                ++droppedCount;
                continue;
            }

            BlockChange c;
            c.x = e.value("x", 0);
            c.y = e.value("y", 0);
            c.z = e.value("z", 0);
            c.block = resolved;
            out.push_back(c);
        }
    } catch (const std::exception& e) {
        stLogWarning("[WorldSave] Failed to parse changes.json: " << e.what());
    }

    if (legacyCount > 0) {
        stLogWarning("[WorldSave] migrated " << legacyCount << " legacy numeric block changes via the v0.4.0 id table");
    }
    if (droppedCount > 0) {
        stLogWarning("[WorldSave] dropped " << droppedCount << " block changes whose block no longer exists");
    }
    return out;
}

void WorldSave::SaveChanges(const std::vector<BlockChange>& changes, const game::data::GameData& data) {
    json j = json::array();
    size_t skipped = 0;

    for (const auto& c : changes) {
        const auto& def = data.Get(c.block);
        if (def.id == UNKNOWN_ID) {
            ++skipped;
            continue;
        }
        j.push_back({{"x", c.x}, {"y", c.y}, {"z", c.z}, {"b", def.location.toString()}});
    }

    if (skipped > 0) {
        stLogWarning("[WorldSave] skipped " << skipped << " block changes referencing unknown blocks while saving");
    }

    std::string path = Eng::tool::GetWritablePath(ChangesPath());
    Eng::tool::WriteStringToFile(path, j.dump());
}

bool WorldSave::LoadPlayer(const std::string& name, glm::vec3& pos, float& yaw, float& pitch,
                           std::array<ItemStack, 36>& inventory, const game::data::GameData& data) {
    std::string path = Eng::tool::GetWritablePath(PlayerPath(SanitizeName(name)));
    // 首次进入一个世界时玩家档本来就不存在，这属于正常路径而不是错误，
    // 因此先静默判断存在性，避免 ReadFileToMemory 打出 ERROR。
    if (!FileExists(path))
        return false;

    auto raw = Eng::tool::ReadFileToMemory(path);
    if (raw.empty())
        return false;

    try {
        auto j = json::parse(raw.begin(), raw.end());
        pos = glm::vec3(j.value("x", 0.0f), j.value("y", 256.0f), j.value("z", 0.0f));
        yaw = j.value("yaw", 0.0f);
        pitch = j.value("pitch", 0.0f);

        const int version = j.value("version", 1);

        inventory.fill({});
        size_t legacyCount = 0;
        size_t droppedCount = 0;

        if (j.contains("inventory") && j["inventory"].is_array()) {
            const auto count = std::min<size_t>(36, j["inventory"].size());
            for (size_t i = 0; i < count; ++i) {
                const auto& entry = j["inventory"][i];
                if (!entry.is_object())
                    continue;

                const bool hasItem = entry.contains("item");
                const bool hasLegacyId = entry.contains("id");
                if (!hasItem && !hasLegacyId)
                    continue;

                const data::ItemId resolved =
                    ResolveItemIdFromJson(hasItem ? entry["item"] : entry["id"], data, legacyCount);
                if (resolved == data::NO_ITEM) {
                    ++droppedCount;
                    continue;
                }

                ItemStack stack;
                stack.type = resolved;
                stack.count = entry.value("count", 0);
                // 堆叠上限没进存档，读回时按当前物品表重灌，顺手把 count 夹到上限内
                RefreshItemStackComponents(data, stack);
                if (stack.isEmpty())
                    continue;

                inventory[i] = stack;
            }
        }

        if (version < kWorldSaveVersion) {
            stLogInfo("[WorldSave] player \"" << name << "\" loaded from save format v" << version << " (current v"
                                              << kWorldSaveVersion << ")");
        }
        if (legacyCount > 0) {
            stLogWarning("[WorldSave] migrated " << legacyCount << " legacy numeric item stacks for player \"" << name
                                                 << "\"");
        }
        if (droppedCount > 0) {
            stLogWarning("[WorldSave] dropped " << droppedCount << " item stacks for player \"" << name
                                                << "\" whose item no longer exists");
        }
        return true;
    } catch (...) {
        return false;
    }
}

void WorldSave::SavePlayer(const std::string& name, const glm::vec3& pos, float yaw, float pitch,
                           const std::array<ItemStack, 36>& inventory, const game::data::GameData& data) {
    std::string playersDir = Eng::tool::GetWritablePath(m_dir + "/" + PLAYERS_DIR);
    SDL_CreateDirectory(playersDir.c_str());

    json j;
    j["version"] = kWorldSaveVersion;
    j["x"] = pos.x;
    j["y"] = pos.y;
    j["z"] = pos.z;
    j["yaw"] = yaw;
    j["pitch"] = pitch;

    json jInv = json::array();
    for (const auto& item : inventory) {
        if (item.isEmpty()) {
            jInv.push_back(nullptr);
            continue;
        }
        const auto& def = data.GetItem(item.type);
        if (def.id == data::NO_ITEM) {
            jInv.push_back(nullptr);
            continue;
        }
        jInv.push_back({{"item", def.location.toString()}, {"count", item.count}});
    }
    j["inventory"] = jInv;

    std::string path = Eng::tool::GetWritablePath(PlayerPath(SanitizeName(name)));
    Eng::tool::WriteStringToFile(path, j.dump(2));
}

// ============================================================
// 静态方法
// ============================================================

std::vector<WorldMetadata> WorldSave::ListAllWorlds() {
    std::vector<WorldMetadata> out;
    std::string savesDir = Eng::tool::GetWritablePath(SAVES_DIR);
    SDL_CreateDirectory(savesDir.c_str());

    SDL_EnumerateDirectory(
        savesDir.c_str(),
        [](void* userdata, const char* /*dirname*/, const char* fname) -> SDL_EnumerationResult {
            auto* list = static_cast<std::vector<WorldMetadata>*>(userdata);
            std::string id(fname);

            WorldSave ws(id);
            WorldMetadata meta;
            glm::vec3 spawn;
            if (ws.LoadLevel(meta, spawn)) {
                list->push_back(meta);
            }
            return SDL_ENUM_CONTINUE;
        },
        &out);

    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.lastPlayedTime > b.lastPlayedTime; });
    return out;
}

std::string WorldSave::CreateNewWorld(const std::string& displayName, const std::string& seedInput) {
    int64_t now =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();

    std::string worldId = "world_" + std::to_string(now);
    WorldSave ws(worldId);

    WorldMetadata meta;
    meta.worldId = worldId;
    meta.displayName = displayName.empty() ? "New World" : displayName;
    meta.lastPlayedTime = now;

    // 处理种子逻辑
    if (seedInput.empty()) {
        meta.seed = GenerateSeed();  // 留空则随机
    } else {
        // 如果全数字，就尝试转成数字；否则用哈希
        try {
            size_t pos = 0;
            long long val = std::stoll(seedInput, &pos);
            if (pos == seedInput.length()) {
                meta.seed = static_cast<uint32_t>(val);
            } else {
                meta.seed = HashStringToSeed(seedInput);
            }
        } catch (...) {
            meta.seed = HashStringToSeed(seedInput);
        }
    }

    glm::vec3 spawn(0.0f, 256.0f, 0.0f);
    ws.SaveLevel(meta, spawn);
    return worldId;
}

bool WorldSave::DeleteWorld(const std::string& worldId) {
    std::string dir = Eng::tool::GetWritablePath(std::string(SAVES_DIR) + "/" + worldId);
    std::vector<std::string> pathsToDelete;

    // 1. 收集 players 文件夹下的文件
    std::string playersDir = dir + "/" + PLAYERS_DIR;
    SDL_EnumerateDirectory(
        playersDir.c_str(),
        [](void* userdata, const char* dirname, const char* fname) -> SDL_EnumerationResult {
            auto* list = static_cast<std::vector<std::string>*>(userdata);
            list->push_back(std::string(dirname) + "/" + fname);
            return SDL_ENUM_CONTINUE;
        },
        &pathsToDelete);
    pathsToDelete.push_back(playersDir);  // players 文件夹本身也要删

    // 2. 收集根目录下的文件
    SDL_EnumerateDirectory(
        dir.c_str(),
        [](void* userdata, const char* dirname, const char* fname) -> SDL_EnumerationResult {
            auto* list = static_cast<std::vector<std::string>*>(userdata);
            std::string filename(fname);
            if (filename != PLAYERS_DIR) {  // 避免重复添加 players 文件夹
                list->push_back(std::string(dirname) + "/" + fname);
            }
            return SDL_ENUM_CONTINUE;
        },
        &pathsToDelete);

    // 3. 统一删除（先删文件，再删空目录）
    for (const auto& path : pathsToDelete) {
        SDL_RemovePath(path.c_str());
    }

    // 4. 最后删除世界文件夹本身
    return SDL_RemovePath(dir.c_str());
}

}  // namespace game::server