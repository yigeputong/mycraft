#include <MyCraft/core.hpp>
#include <MyCraft/asset.hpp>
#include <MyCraft/data.hpp>
#include <MyCraft/imgui.hpp>
#include <MyCraft/imgui_renderer.hpp>
#include <MyCraft/platform.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>
#include <MyCraft/window.hpp>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_video.h>
#include <SDL3_image/SDL_image.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "game/entity/EntityWorld.h"
#include "game/entity/PigWorld.h"
#include "game/net/NetSession.h"
#include "game/net/Protocol.h"
#include "game/player/Player.h"
#include "game/server/WorldGenerator.h"
#include "game/ui/Ui.h"
#include "game/world/ModelRenderer.h"
#include "game/world/PlayerRenderer.h"
#include "game/world/Raycast.h"
#include "game/world/TerrainView.h"
#include "game/world/Sky.h"
#include "game/world/SkyRenderer.h"
#include "game/world/LodRenderer.h"
#include "game/world/ItemDropRenderer.h"
#include "game/world/TerrainView.h"
#include "game/world/TerrainWorld.h"


#include "game/app/AppSettings.h"
#include "game/app/WorldStore.h"

namespace game::app {

const mc::Logger g_log{"app"};
constexpr const char* kSavesDirectory = "saves";

[[nodiscard]] std::vector<std::string> listDirectory(std::string_view directory) {
    std::vector<std::string> names;
    const std::string dir{directory};
    if (!mc::fileExists(dir)) {
        return names;
    }
    const auto collect = [](void* userdata, const char* dirname, const char* name) -> SDL_EnumerationResult {
        auto* out = static_cast<std::vector<std::string>*>(userdata);
        if (name != nullptr && std::strcmp(name, ".") != 0 && std::strcmp(name, "..") != 0) {
            out->emplace_back(mc::pathJoin(dirname, name));
        }
        return SDL_ENUM_CONTINUE;
    };
    SDL_EnumerateDirectory(dir.c_str(), collect, &names);
    return names;
}

[[nodiscard]] bool isDirectory(std::string_view path) {
    SDL_PathInfo info{};
    if (!SDL_GetPathInfo(std::string(path).c_str(), &info)) {
        return false;
    }
    return info.type == SDL_PATHTYPE_DIRECTORY;
}

// 递归删除。SDL_RemovePath 只能删空目录，所以先清子项。
[[nodiscard]] bool removeTree(std::string_view path) {
    if (isDirectory(path)) {
        for (const std::string& child : listDirectory(path)) {
            if (!removeTree(child)) {
                return false;
            }
        }
    }
    if (!SDL_RemovePath(std::string(path).c_str())) {
        g_log.error("remove failed: {} ({})", path, SDL_GetError());
        return false;
    }
    return true;
}

[[nodiscard]] std::uint32_t parseSeed(std::string_view text) {
    if (text.empty()) {
        return static_cast<std::uint32_t>(std::time(nullptr));
    }
    std::uint64_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return static_cast<std::uint32_t>(std::time(nullptr));
        }
        value = value * 10U + static_cast<std::uint64_t>(c - '0');
    }
    return static_cast<std::uint32_t>(value);
}

// 扫 saves/ 下的世界。只认带 level.json 的目录——旧客户端建的目录没有元数据时
// 名字退化成目录名，仍然列出来，不静默丢掉玩家的世界。
[[nodiscard]] std::vector<game::ui::WorldEntry> scanWorlds() {
    std::vector<game::ui::WorldEntry> worlds;
    const std::string root = resolveWritable(kSavesDirectory);
    for (const std::string& path : listDirectory(root)) {
        if (!isDirectory(path)) {
            continue;
        }
        const std::string name = path.substr(path.find_last_of("\\/") + 1);
        game::ui::WorldEntry entry{.id = name, .name = name};

        if (auto text = mc::readFileText(mc::pathJoin(path, "level.json")); text) {
            try {
                const auto json = nlohmann::json::parse(*text);
                entry.name = json.value("name", name);
                entry.seed = json.value("seed", 0U);
                entry.last_played = json.value("lastPlayed", static_cast<std::int64_t>(0));
            } catch (const std::exception& e) {
                g_log.warn("world {}: level.json parse failed: {}", name, e.what());
            }
        }
        worlds.push_back(std::move(entry));
    }
    return worlds;
}

[[nodiscard]] std::string createWorld(std::string_view display_name, std::string_view seed_text) {
    const std::string world_id = "world_" + std::to_string(std::time(nullptr));
    const std::string directory = mc::pathJoin(resolveWritable(kSavesDirectory), world_id);
    if (mc::Status status = mc::ensureDirectory(directory); !status) {
        g_log.error("create world failed: {}", status.error().message);
        return {};
    }

    nlohmann::json json;
    json["version"] = 3;
    json["name"] = display_name.empty() ? world_id : std::string(display_name);
    json["seed"] = parseSeed(seed_text);
    json["lastPlayed"] = static_cast<std::int64_t>(std::time(nullptr));
    json["spawnX"] = 8.5F;
    json["spawnY"] = 128.0F;
    json["spawnZ"] = 8.5F;

    if (mc::Status status = mc::writeFileAtomic(mc::pathJoin(directory, "level.json"), json.dump(2)); !status) {
        g_log.error("create world failed: {}", status.error().message);
        (void)removeTree(directory);
        return {};
    }
    g_log.info("world created: {} ({})", world_id, json["name"].get<std::string>());
    return world_id;
}

// 联机：把服务器下发的种子落成一个本地"同步世界"目录，复用现成的进世界流程
// （enter_world 读 level.json、按种子生成、按 spawn 选出生列）。目录名带种子，
// 重复连接同一台服务器会落到同一个世界，方块覆盖层因此能延续。
[[nodiscard]] std::string worldDirectory(std::string_view world_id);

[[nodiscard]] std::string createNetworkWorld(std::uint32_t seed, float spawn_x, float spawn_z) {
    const std::string world_id = "net_seed" + std::to_string(seed);
    const std::string directory = worldDirectory(world_id);
    if (isDirectory(directory)) {
        return world_id;
    }

    nlohmann::json json;
    json["version"] = 3;
    json["name"] = "Network " + std::to_string(seed);
    json["seed"] = seed;
    json["lastPlayed"] = static_cast<std::uint64_t>(std::time(nullptr));
    json["spawnX"] = spawn_x;
    json["spawnY"] = 128.0F;
    json["spawnZ"] = spawn_z;

    const mc::Status created = mc::ensureDirectory(directory);
    if (!created) {
        g_log.error("net world failed: {}", created.error().message);
        return {};
    }
    if (mc::Status written =
            mc::writeFileText(mc::pathJoin(directory, "level.json"), json.dump(2));
        !written) {
        g_log.error("net world failed: {}", written.error().message);
        (void)removeTree(directory);
        return {};
    }
    g_log.info("net     : 同步世界 {}（种子 {}）", world_id, seed);
    return world_id;
}

[[nodiscard]] bool deleteWorld(std::string_view world_id) {
    if (world_id.empty()) {
        return false;
    }
    const std::string directory = mc::pathJoin(resolveWritable(kSavesDirectory), world_id);
    if (!isDirectory(directory)) {
        return false;
    }
    const bool removed = removeTree(directory);
    if (removed) {
        g_log.info("world deleted: {}", world_id);
    }
    return removed;
}

// ---- 世界档案 ----
// level.json 与旧客户端共用（version 3，只记名字/种子/出生点）；player.json 是
// 新客户端加的，旧客户端不认识也不会写它。两者都在 saves/<world_id>/ 下。


[[nodiscard]] std::string worldDirectory(std::string_view world_id) {
    return mc::pathJoin(resolveWritable(kSavesDirectory), world_id);
}

[[nodiscard]] std::optional<WorldMeta> loadWorldMeta(std::string_view world_id) {
    if (world_id.empty()) {
        return std::nullopt;
    }
    WorldMeta meta{.id = std::string(world_id), .directory = worldDirectory(world_id)};
    auto text = mc::readFileText(mc::pathJoin(meta.directory, "level.json"));
    if (!text) {
        return std::nullopt;
    }
    try {
        const auto json = nlohmann::json::parse(*text);
        meta.seed = json.value("seed", meta.seed);
        meta.spawn.x = json.value("spawnX", meta.spawn.x);
        meta.spawn.y = json.value("spawnY", meta.spawn.y);
        meta.spawn.z = json.value("spawnZ", meta.spawn.z);
    } catch (const std::exception& e) {
        g_log.warn("world {}: level.json parse failed: {}", world_id, e.what());
        return std::nullopt;
    }
    return meta;
}

// 刷新"最近游玩"时间。写失败只警告：丢一个时间戳比丢整份存档轻。
void touchWorld(std::string_view directory) {
    auto text = mc::readFileText(mc::pathJoin(directory, "level.json"));
    if (!text) {
        return;
    }
    try {
        auto json = nlohmann::json::parse(*text);
        json["lastPlayed"] = static_cast<std::int64_t>(std::time(nullptr));
        if (mc::Status status = mc::writeFileAtomic(mc::pathJoin(directory, "level.json"), json.dump(2)); !status) {
            g_log.warn("level.json write failed: {}", status.error().message);
        }
    } catch (const std::exception& e) {
        g_log.warn("level.json update failed: {}", e.what());
    }
}

constexpr int kPlayerSaveVersion = 1;

// 玩家档案：位置/朝向/飞行/快捷栏/背包。背包只存 type+count，读档时按当前数据层
// 重灌组件表——和网络、旧 WorldSave 的约定一致，加新组件不会破坏旧档。

[[nodiscard]] std::optional<SavedPlayer> loadPlayer(std::string_view directory, const mc::GameData& data) {
    auto text = mc::readFileText(mc::pathJoin(directory, "player.json"));
    if (!text) {
        return std::nullopt;
    }
    try {
        const auto json = nlohmann::json::parse(*text);
        SavedPlayer saved;
        if (const auto position = json.find("position");
            position != json.end() && position->is_array() && position->size() == 3) {
            saved.player.position =
                glm::vec3((*position)[0].get<float>(), (*position)[1].get<float>(), (*position)[2].get<float>());
        }
        saved.player.yaw = json.value("yaw", saved.player.yaw);
        saved.player.pitch = json.value("pitch", saved.player.pitch);
        saved.player.flying = json.value("flying", saved.player.flying);
        saved.hotbar = static_cast<std::uint8_t>(json.value("hotbar", 0));
        if (const auto inventory = json.find("inventory"); inventory != json.end() && inventory->is_array()) {
            const std::size_t slots = std::min(inventory->size(), saved.inventory.size());
            for (std::size_t i = 0; i < slots; ++i) {
                const auto& slot = (*inventory)[i];
                if (!slot.is_object()) {
                    continue;
                }
                mc::ItemStack stack;
                stack.type = static_cast<mc::ItemId>(slot.value("type", 0));
                stack.count = slot.value("count", 0);
                mc::RefreshItemStackComponents(data, stack);
                saved.inventory[i] = stack;
            }
        }
        return saved;
    } catch (const std::exception& e) {
        g_log.warn("player.json parse failed: {}", e.what());
        return std::nullopt;
    }
}

void savePlayer(std::string_view directory, const game::player::State& player, const game::ui::State& ui_state) {
    nlohmann::json json;
    json["version"] = kPlayerSaveVersion;
    json["position"] = nlohmann::json::array({player.position.x, player.position.y, player.position.z});
    json["yaw"] = player.yaw;
    json["pitch"] = player.pitch;
    json["flying"] = player.flying;
    json["hotbar"] = ui_state.hotbar_index;

    nlohmann::json inventory = nlohmann::json::array();
    for (const mc::ItemStack& stack : ui_state.inventory) {
        nlohmann::json slot = nlohmann::json::object();
        if (!stack.isEmpty()) {
            // 只写 type+count：组件表是数据层快照，不落盘。
            slot["type"] = static_cast<int>(stack.type);
            slot["count"] = stack.count;
        }
        inventory.push_back(std::move(slot));
    }
    json["inventory"] = std::move(inventory);

    if (mc::Status status = mc::writeFileAtomic(mc::pathJoin(directory, "player.json"), json.dump(2)); !status) {
        g_log.error("player save failed: {}", status.error().message);
    }
}

// ---- 方块覆盖层 ----
// 世界本身不落盘：重进世界时按种子重新生成，再把这些"玩家改过的格子"写回去。
// 格式刻意做成定长二进制——几十万格改动塞进 JSON 又大又慢，而且没必要可读。

constexpr const char* kBlocksFile = "blocks.bin";
constexpr std::uint16_t kBlocksVersion = 1;
// "MCBE" + version(u16) + reserved(u16) + count(u32)
constexpr std::size_t kBlocksHeaderBytes = 12;
// x(i32) + y(i32) + z(i32) + id(u16) + reserved(u16)
constexpr std::size_t kBlocksEntryBytes = 16;
// 14 B/条封顶约 560 MiB：挡住损坏文件里一个荒唐的 count，避免 reserve 炸内存。
constexpr std::uint32_t kMaxBlockEdits = 40'000'000U;

template <typename T>
void appendNative(std::vector<std::byte>& out, T value) {
    const auto* bytes = reinterpret_cast<const std::byte*>(&value);
    out.insert(out.end(), bytes, bytes + sizeof(T));
}

template <typename T>
[[nodiscard]] T readNative(const std::byte* source) noexcept {
    T value{};
    std::memcpy(&value, source, sizeof(T));
    return value;
}


// 没有 blocks.bin 是正常情况（这个世界的方块还没被改过），读失败只返回空表。
// 旧客户端（0.3.3 / 0.4.x）把改动存在 changes.json（{x,y,z,b} 的数组），
// 第一次用新客户端打开时顺手导入，随后由调用方转存成 blocks.bin。
[[nodiscard]] BlockEditsLoad loadBlocks(std::string_view directory) {
    BlockEditsLoad result;
    auto bytes = mc::readFileBytes(mc::pathJoin(directory, kBlocksFile));
    if (!bytes) {
        auto legacy = mc::readFileText(mc::pathJoin(directory, "changes.json"));
        if (legacy) {
            try {
                const auto json = nlohmann::json::parse(*legacy);
                if (json.is_array()) {
                    for (const auto& entry : json) {
                        const int raw = entry.value("b", 0);
                        if (raw <= 0 || raw > 0xFFFF) {
                            continue;
                        }
                        game::world::TerrainWorld::BlockEdit edit;
                        edit.x = entry.value("x", 0);
                        edit.y = entry.value("y", 0);
                        edit.z = entry.value("z", 0);
                        edit.id = static_cast<mc::BlockId>(raw);
                        result.edits.push_back(edit);
                    }
                }
                result.migrated_from_legacy = !result.edits.empty();
                if (result.migrated_from_legacy) {
                    g_log.info("blocks  : 旧 changes.json 导入 {} 格（转存 blocks.bin）", result.edits.size());
                }
            } catch (const std::exception& e) {
                g_log.warn("blocks  : changes.json 解析失败（{}），忽略", e.what());
            }
        }
        return result;
    }
    if (bytes->size() < kBlocksHeaderBytes) {
        g_log.warn("blocks  : {} 太短（{} 字节），忽略", kBlocksFile, bytes->size());
        return result;
    }
    const std::byte* data = bytes->data();
    if (data[0] != static_cast<std::byte>('M') || data[1] != static_cast<std::byte>('C') ||
        data[2] != static_cast<std::byte>('B') || data[3] != static_cast<std::byte>('E')) {
        g_log.warn("blocks  : {} 魔数不对，忽略", kBlocksFile);
        return result;
    }
    const std::uint16_t version = readNative<std::uint16_t>(data + 4);
    if (version != kBlocksVersion) {
        g_log.warn("blocks  : {} 版本 {} 不支持，忽略", kBlocksFile, version);
        return result;
    }
    const std::uint32_t count = readNative<std::uint32_t>(data + 8);
    const std::size_t expected = kBlocksHeaderBytes + static_cast<std::size_t>(count) * kBlocksEntryBytes;
    if (count > kMaxBlockEdits || bytes->size() != expected) {
        g_log.warn("blocks  : {} 大小不符（count {}，{} 字节），忽略", kBlocksFile, count, bytes->size());
        return result;
    }
    result.edits.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::byte* entry = data + kBlocksHeaderBytes + static_cast<std::size_t>(i) * kBlocksEntryBytes;
        game::world::TerrainWorld::BlockEdit edit;
        edit.x = static_cast<int>(readNative<std::int32_t>(entry));
        edit.y = static_cast<int>(readNative<std::int32_t>(entry + 4));
        edit.z = static_cast<int>(readNative<std::int32_t>(entry + 8));
        edit.id = readNative<std::uint16_t>(entry + 12);
        result.edits.push_back(edit);
    }
    return result;
}

// 先写 .tmp 再改名：写到一半崩溃时旧文件仍然完整，不会让世界变成半截。
void saveBlocks(std::string_view directory, const game::world::TerrainWorld& terrain) {
    const std::vector<game::world::TerrainWorld::BlockEdit>& edits = terrain.edits();
    std::vector<std::byte> bytes;
    bytes.reserve(kBlocksHeaderBytes + edits.size() * kBlocksEntryBytes);
    bytes.push_back(static_cast<std::byte>('M'));
    bytes.push_back(static_cast<std::byte>('C'));
    bytes.push_back(static_cast<std::byte>('B'));
    bytes.push_back(static_cast<std::byte>('E'));
    appendNative(bytes, kBlocksVersion);
    appendNative(bytes, static_cast<std::uint16_t>(0));
    appendNative(bytes, static_cast<std::uint32_t>(edits.size()));
    for (const game::world::TerrainWorld::BlockEdit& edit : edits) {
        appendNative(bytes, static_cast<std::int32_t>(edit.x));
        appendNative(bytes, static_cast<std::int32_t>(edit.y));
        appendNative(bytes, static_cast<std::int32_t>(edit.z));
        appendNative(bytes, static_cast<std::uint16_t>(edit.id));
        appendNative(bytes, static_cast<std::uint16_t>(0));
    }

    const std::string path = mc::pathJoin(directory, kBlocksFile);
    const std::string temporary = path + ".tmp";
    if (mc::Status status = mc::writeFileBytes(temporary, bytes); !status) {
        g_log.error("blocks save failed: {}", status.error().message);
        return;
    }
    if (!SDL_RenamePath(temporary.c_str(), path.c_str())) {
        g_log.error("blocks rename failed: {} ({})", SDL_GetError(), path);
        (void)SDL_RemovePath(temporary.c_str());
    }
}


}  // namespace game::app