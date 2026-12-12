// Mycraft 客户端 —— 新引擎入口（R7-1 / R7-2）
//
// 为什么有两个可执行文件：
//   mycraft.exe      旧的游戏主体，仍跑在旧引擎上（Eng:: 命名空间），R7-4 才删。
//   mycraft-next.exe 只链接新引擎的 mc，用来逐步接管窗口、设备、帧循环与 UI。
// 这样每一步都能单独跑起来对照，不必等全部搬完才能看到画面。
//
// 这一版包含：
//   - 新引擎窗口 / 设备 / 帧循环（beginFrame → SceneFrame → record → endFrame）
//   - 数据层（mc::GameData：方块、物品、语言表）
//   - UI（game::ui::draw：主菜单、世界选择、设置页）
// 还不包含：地形渲染、实体、手部、背包的实际逻辑。菜单里的"进入世界"会给出说明。

#include <MyCraft/core.hpp>
#include <MyCraft/asset.hpp>
#include <MyCraft/data.hpp>
#include <MyCraft/imgui.hpp>
#include <MyCraft/imgui_renderer.hpp>
#include <MyCraft/main.hpp>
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


namespace {

const mc::Logger g_log{"app"};

// 设置文件与世界目录都放在可写根目录（exe 旁边），与旧客户端同一位置，
// 这样两个可执行文件看到的是同一份世界列表与设置。
constexpr const char* kSavesDirectory = "saves";
constexpr const char* kSettingsFile = "settings.json";
constexpr int kSettingsVersion = 1;

// 设置面板里能改、并且值得存档的那几项。字段名与旧 settings.json 保持兼容。
struct Settings {
    int render_distance = 2;
    int lod_render_distance = 8;
    bool enable_lod = false;
    float fov = 75.0F;
    // 画质项：AO 强度走 push constant；mipmap_levels 是「额外降采样次数」
    // （0 = 不生成），anisotropic 打开时用 max_anisotropy（1..16）。
    float ao_strength = 1.0F;
    int mipmap_levels = 0;
    bool anisotropic = false;
    float max_anisotropy = 1.0F;
    bool vsync = false;
    bool fullscreen = false;
    int api = 0;           // 0 = default, 1 = OpenGL, 2 = Vulkan
    std::string language;  // 空表示用数据层挑的默认语言
    // 键位绑定：动作名 → 键名（与旧 settings.json 的 input.bindings 同风格）。
    std::map<std::string, std::string> bindings;
};

// 流式半径比可见半径多留两圈：跨区块网格化要看邻居的方块，玩家走到可视
// 边缘时脚下也必须还有地面（未加载区块按空气算，人会掉下去）。
constexpr int kStreamMargin = 2;

// 没有 LOD 时每个区块都是全精度数据（`game::Chunk` 约 384 KiB）和全精度网格，
// 半径不能无限开：流式 10 圈算上 trim 多留的一圈是 23x23 块，约 200 MiB 数据。
constexpr int kMaxStreamRadius = 10;

// 默认键位：动作名与旧客户端 kGameActions 对齐，方便读旧 settings.json。
// Drop 是新客户端才有的动作（旧客户端没有丢物品）。
[[nodiscard]] const std::vector<std::pair<std::string, std::string>>& defaultBindingList() {
    static const std::vector<std::pair<std::string, std::string>> kDefaults = {
        {"MoveForward", "W"},    {"MoveBack", "S"},      {"MoveLeft", "A"},     {"MoveRight", "D"},
        {"Jump", "Space"},       {"Sneak", "LeftShift"}, {"Sprint", "LeftCtrl"}, {"ToggleFly", "F"},
        {"OpenBackpack", "E"},   {"Drop", "Q"},
    };
    return kDefaults;
}

// 引擎的 Key 枚举 → settings.json 里的字符串。字母/数字/F 键按连续性批量处理。
[[nodiscard]] std::string keyName(mc::Key key) {
    if (key >= mc::Key::A && key <= mc::Key::Z) {
        return std::string(1, static_cast<char>('A' + static_cast<int>(key) - static_cast<int>(mc::Key::A)));
    }
    if (key >= mc::Key::Num0 && key <= mc::Key::Num9) {
        return std::string(1, static_cast<char>('0' + static_cast<int>(key) - static_cast<int>(mc::Key::Num0)));
    }
    if (key >= mc::Key::F1 && key <= mc::Key::F12) {
        return "F" + std::to_string(static_cast<int>(key) - static_cast<int>(mc::Key::F1) + 1);
    }
    switch (key) {
        case mc::Key::Space: return "Space";
        case mc::Key::LeftShift: return "LeftShift";
        case mc::Key::RightShift: return "RightShift";
        case mc::Key::LeftCtrl: return "LeftCtrl";
        case mc::Key::RightCtrl: return "RightCtrl";
        case mc::Key::LeftAlt: return "LeftAlt";
        case mc::Key::RightAlt: return "RightAlt";
        case mc::Key::Escape: return "Escape";
        case mc::Key::Enter: return "Enter";
        case mc::Key::Tab: return "Tab";
        case mc::Key::Backspace: return "Backspace";
        case mc::Key::Up: return "Up";
        case mc::Key::Down: return "Down";
        case mc::Key::Left: return "Left";
        case mc::Key::Right: return "Right";
        default: return {};
    }
}

[[nodiscard]] mc::Key keyFromName(std::string_view name) {
    for (int k = static_cast<int>(mc::Key::A); k <= static_cast<int>(mc::Key::Z); ++k) {
        if (keyName(static_cast<mc::Key>(k)) == name) {
            return static_cast<mc::Key>(k);
        }
    }
    for (int k = static_cast<int>(mc::Key::Num0); k <= static_cast<int>(mc::Key::Num9); ++k) {
        if (keyName(static_cast<mc::Key>(k)) == name) {
            return static_cast<mc::Key>(k);
        }
    }
    for (int k = static_cast<int>(mc::Key::F1); k <= static_cast<int>(mc::Key::F12); ++k) {
        if (keyName(static_cast<mc::Key>(k)) == name) {
            return static_cast<mc::Key>(k);
        }
    }
    static constexpr mc::Key kSpecials[] = {mc::Key::Space,   mc::Key::LeftShift, mc::Key::RightShift,
                                            mc::Key::LeftCtrl, mc::Key::RightCtrl, mc::Key::LeftAlt,
                                            mc::Key::RightAlt, mc::Key::Escape,    mc::Key::Enter,
                                            mc::Key::Tab,      mc::Key::Backspace, mc::Key::Up,
                                            mc::Key::Down,     mc::Key::Left,      mc::Key::Right};
    for (const mc::Key special : kSpecials) {
        if (keyName(special) == name) {
            return special;
        }
    }
    return mc::Key::Unknown;
}

// 可见半径的上限 = 流式半径上限 - 多留的两圈。
constexpr int kMaxViewDistance = kMaxStreamRadius - kStreamMargin;

[[nodiscard]] bool isAbsolutePath(std::string_view path) noexcept {
    // 只在 Windows 上跑，判 "X:" 与 UNC 前缀即可；POSIX 绝对路径顺带支持。
    if (path.size() >= 2 && path[1] == ':') {
        return true;
    }
    if (!path.empty() && (path[0] == '/' || path[0] == '\\')) {
        return true;
    }
    return false;
}

[[nodiscard]] std::string resolveWritable(std::string_view relative) {
    return mc::pathJoin(mc::executableDirectory(), relative);
}

// 资产根：允许相对（相对 exe 目录）或绝对。
[[nodiscard]] std::string resolveAssetsRoot(std::string_view configured) {
    return isAbsolutePath(configured) ? std::string(configured) : mc::pathJoin(mc::executableDirectory(), configured);
}

[[nodiscard]] Settings loadSettings() {
    Settings settings;
    // 先铺默认键位，json 里缺的项就保持默认。
    for (const auto& [action, key] : defaultBindingList()) {
        settings.bindings[action] = key;
    }
    const std::string path = resolveWritable(kSettingsFile);
    auto text = mc::readFileText(path);
    if (!text) {
        return settings;
    }
    try {
        const auto json = nlohmann::json::parse(*text);
        if (json.contains("bindings") && json["bindings"].is_object()) {
            for (auto it = json["bindings"].begin(); it != json["bindings"].end(); ++it) {
                if (it.value().is_string()) {
                    settings.bindings[it.key()] = it.value().get<std::string>();
                }
            }
        }
        settings.render_distance = json.value("render_distance", settings.render_distance);
        settings.lod_render_distance = json.value("lod_render_distance", settings.lod_render_distance);
        settings.enable_lod = json.value("enable_lod", settings.enable_lod);
        settings.fov = json.value("fov", settings.fov);
        settings.ao_strength = json.value("ao_strength", settings.ao_strength);
        settings.mipmap_levels = json.value("mipmap_levels", settings.mipmap_levels);
        settings.anisotropic = json.value("anisotropic", settings.anisotropic);
        settings.max_anisotropy = json.value("max_anisotropy", settings.max_anisotropy);
        settings.vsync = json.value("vsync", settings.vsync);
        settings.fullscreen = json.value("fullscreen", settings.fullscreen);
        settings.api = json.value("api", settings.api);
        settings.language = json.value("language", settings.language);
    } catch (const std::exception& e) {
        g_log.warn("settings parse failed: {}", e.what());
    }
    return settings;
}

void saveSettings(const Settings& settings) {
    nlohmann::json json;
    json["version"] = kSettingsVersion;
    json["render_distance"] = settings.render_distance;
    json["lod_render_distance"] = settings.lod_render_distance;
    json["enable_lod"] = settings.enable_lod;
    json["fov"] = settings.fov;
    json["ao_strength"] = settings.ao_strength;
    json["mipmap_levels"] = settings.mipmap_levels;
    json["anisotropic"] = settings.anisotropic;
    json["max_anisotropy"] = settings.max_anisotropy;
    json["vsync"] = settings.vsync;
    json["fullscreen"] = settings.fullscreen;
    json["api"] = settings.api;
    json["language"] = settings.language;
    json["bindings"] = settings.bindings;

    const std::string path = resolveWritable(kSettingsFile);
    if (mc::Status status = mc::writeFileAtomic(path, json.dump(2)); !status) {
        g_log.error("settings write failed: {}", status.error().message);
    }
}

// 把目录里的每一项收集成名字。SDL 的回调里不适合做删除，先收再处理。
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

struct WorldMeta {
    std::string id;
    std::string directory;
    std::uint32_t seed = 114514U;
    glm::vec3 spawn{8.5F, 128.0F, 8.5F};
};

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
struct SavedPlayer {
    game::player::State player;
    std::uint8_t hotbar = 0;
    std::array<mc::ItemStack, game::ui::kInventorySize> inventory{};
};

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

struct BlockEditsLoad {
    std::vector<game::world::TerrainWorld::BlockEdit> edits;
    bool migrated_from_legacy = false;
};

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

struct Options {
    bool use_vulkan = false;
    bool headless = false;
    // 调试：跳过主菜单直接进"游戏内"，用来单独看地形（菜单会盖一层不透明底）。
    bool play = false;
    // 调试：headless 下自动按住前进，用来验碰撞与流式加载（没有窗口就按不了键）。
    bool walk = false;
    // 调试：每 120 帧打一行心跳（帧号、fps、玩家位置），用来确认窗口在连续出帧。
    bool log_frames = false;
    // 调试：headless 下低头挖一格，用来验证射线与网格重建（没有鼠标就点不了）。
    bool dig = false;
    // 调试：headless 下再放一格回去，验证放置位置与"不能塞进自己身体"。
    bool place_test = false;
    // 调试：headless 下模拟按 Q 丢出快捷栏整组，验证掉落物生成与飞行/落地。
    bool drop_test = false;
    // 调试：进世界时直接打开在线玩家列表（等同按 Tab），供截图核对。
    bool player_list = false;
    // 调试：headless 下直接对第一只猪连打 N 下，验证受击闪红、击退、掉落与移除。
    int hit_pig = 0;
    // 调试：开局在玩家侧边 3 格处生成一件物品（联机验证掉落物广播/拾取请求）。
    std::string spawn_item;
    // 调试：每帧额外转多少度（用来复现"转视角就消失"这类视锥/深度问题）。
    float spin_degrees = 0.0F;
    // 调试：水面动画的起始秒数。同一个值重放得到同一相位，截图对比/复现用。
    float animation_time = 0.0F;
    // 调试：模型动画的起始秒数。headless 的 dt 很小，用它在截图里定相位。
    float model_animation = 0.0F;
    // 调试：昼夜循环的起始小时数（0..24）。同一个值重放，截图里的天色一致。
    float start_time_of_day = 8.0F;
    // 调试：流式半径（数据备多远，区块）。设 0 只看脚下那一块。
    // 历史语义是"可见与数据都用它"；现在可见半径默认跟设置走，--view 单独覆盖。
    std::optional<int> terrain_radius;
    // 调试：可见半径（画多远，区块）。只给这一项时数据半径仍按设置/--radius 备。
    std::optional<int> view_distance;
    // 调试：不挂深度目标，用来区分"深度坏了"还是"几何坏了"。
    bool no_depth = false;
    // 调试：把增量光照与"从方块数据全量重做"比一遍，输出不一致的格子数。
    bool verify_light = false;
    // 调试：随机挖/放 N 次并把方块改回原样，压测增量光照的加/减两个方向。
    int light_stress = 0;
    // 调试：把玩家传送到指定世界坐标（找水域、验地形层次时用）。
    std::optional<glm::vec3> spawn_at;
    // 调试：扫一片范围找到第一个水方块，把玩家送到它上面一格。
    bool find_water = false;
    // 调试：在出生点旁边挖一个坑注满水，用来验证水面渲染（这一带没有天然水域）。
    bool dig_pool = false;
    // 调试：挖一口 1x40x1 的竖井，用来观察天光随深度衰减。
    bool dig_shaft = false;
    // 调试：直接指定初始朝向（度），省得为了调机位写死帧号。
    float look_yaw_deg = 0.0F;
    float look_pitch_deg = 0.0F;
    bool has_look = false;
    // 世界种子。同一个种子下，新旧两个客户端生成的地形完全一致——它们编译的是
    // 同一份 `game::server::TerrainGenerator`。
    std::uint32_t seed = 114514U;
    std::string assets_root = "assets";
    // 调试：渲染到第 screenshot_frame 帧时把窗口内容存成 PNG 然后退出。
    std::string screenshot;
    std::uint32_t screenshot_frame = 3;
    // 调试：覆盖 headless 的退出帧数（联机联调需要让进程活久一点）。
    std::uint32_t frames = 0;
    // 调试：打开 saves/<id> 这个已存在的世界（读 level.json 的种子与 player.json
    // 的玩家档案）。不带 --play 时只把它选进菜单；带 --play 时直接从存档位置进入，
    // 用来验证"读档之后坐标、朝向、快捷栏与背包是否原样恢复"。
    std::optional<std::string> world_id;
    // 调试：以暂停/开背包的状态启动，用来在 headless 下截图验证两个面板（无键可按）。
    bool start_paused = false;
    bool start_inventory = false;
    // 联机：--host [port] 本进程开服；--connect host[:port] 加入别人的主机。
    bool host = false;
    bool connect = false;
    std::string connect_host = "127.0.0.1";
    std::uint16_t net_port = 47811;
    std::string player_name = "Player";
    // 打印开关说明后直接退出，不建窗口。
    bool help = false;
};

[[nodiscard]] Options parseOptions(int argc, char* argv[]) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--vulkan") {
            options.use_vulkan = true;
        } else if (arg == "--headless") {
            options.headless = true;
        } else if (arg == "--play") {
            options.play = true;
        } else if (arg == "--walk") {
            options.walk = true;
        } else if (arg == "--log-frames") {
            options.log_frames = true;
        } else if (arg == "--dig") {
            options.dig = true;
        } else if (arg == "--place") {
            options.place_test = true;
        } else if (arg == "--drop-test") {
            options.drop_test = true;
        } else if (arg == "--player-list") {
            options.player_list = true;
        } else if (arg == "--hit-pig" && (i + 1) < argc) {
            options.hit_pig = std::stoi(argv[++i]);
        } else if (arg == "--spawn-item" && (i + 1) < argc) {
            options.spawn_item = argv[++i];
        } else if (arg == "--no-depth") {
            options.no_depth = true;
        } else if (arg == "--verify-light") {
            options.verify_light = true;
        } else if (arg == "--light-stress" && (i + 1) < argc) {
            options.light_stress = std::stoi(argv[++i]);
        } else if (arg == "--radius" && (i + 1) < argc) {
            options.terrain_radius = std::stoi(argv[++i]);
        } else if (arg == "--view" && (i + 1) < argc) {
            options.view_distance = std::stoi(argv[++i]);
        } else if (arg == "--look" && (i + 2) < argc) {
            options.look_yaw_deg = std::stof(argv[++i]);
            options.look_pitch_deg = std::stof(argv[++i]);
            options.has_look = true;
        } else if (arg == "--shaft") {
            options.dig_shaft = true;
        } else if (arg == "--pool") {
            options.dig_pool = true;
        } else if (arg == "--seed" && (i + 1) < argc) {
            options.seed = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        } else if (arg == "--find-water") {
            options.find_water = true;
        } else if (arg == "--tp" && (i + 3) < argc) {
            // --tp x y z
            const float tp_x = std::stof(argv[++i]);
            const float tp_y = std::stof(argv[++i]);
            const float tp_z = std::stof(argv[++i]);
            options.spawn_at = glm::vec3(tp_x, tp_y, tp_z);
        } else if (arg == "--spin" && (i + 1) < argc) {
            options.spin_degrees = std::stof(argv[++i]);
        } else if (arg == "--time" && (i + 1) < argc) {
            options.animation_time = std::stof(argv[++i]);
        } else if (arg == "--anim" && (i + 1) < argc) {
            options.model_animation = std::stof(argv[++i]);
        } else if (arg == "--tod" && (i + 1) < argc) {
            options.start_time_of_day = std::stof(argv[++i]);
        } else if (arg == "--assets" && (i + 1) < argc) {
            options.assets_root = argv[++i];
        } else if (arg == "--world" && (i + 1) < argc) {
            options.world_id = argv[++i];
        } else if (arg == "--host") {
            options.host = true;
            if ((i + 1) < argc && argv[i + 1][0] != '-') {
                options.net_port = static_cast<std::uint16_t>(std::stoi(argv[++i]));
            }
        } else if (arg == "--connect" && (i + 1) < argc) {
            options.connect = true;
            std::string address = argv[++i];
            const std::size_t colon = address.rfind(':');
            if (colon != std::string::npos) {
                options.net_port = static_cast<std::uint16_t>(std::stoi(address.substr(colon + 1)));
                address.resize(colon);
            }
            options.connect_host = address;
        } else if (arg == "--port" && (i + 1) < argc) {
            options.net_port = static_cast<std::uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--name" && (i + 1) < argc) {
            options.player_name = argv[++i];
        } else if (arg == "--paused") {
            options.start_paused = true;
        } else if (arg == "--inventory") {
            options.start_inventory = true;
        } else if (arg == "--screenshot" && (i + 1) < argc) {
            options.screenshot = argv[++i];
        } else if (arg == "--screenshot-frame" && (i + 1) < argc) {
            options.screenshot_frame = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        } else if (arg == "--frames" && (i + 1) < argc) {
            options.frames = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        } else if (arg == "--help" || arg == "-h") {
            options.help = true;
        } else if (!arg.empty() && arg.front() == '-') {
            // 旧行为是静默忽略：参数拼错时命令看起来"没生效"，很难查。
            g_log.warn("未知参数：{}（--help 查看全部）", arg);
        }
    }
    return options;
}

// 把开关一次列全：--time/--light-stress 这类冷门项写在代码里没人找得到。
void printUsage() {
    std::printf(
        "Mycraft next 客户端\n"
        "\n"
        "用法：mycraft-next.exe [选项]\n"
        "\n"
        "窗口与录制：\n"
        "  --play                 跳过菜单直接进入游戏\n"
        "  --headless             隐藏窗口；配合 --screenshot 自动退出\n"
        "  --vulkan               使用 Vulkan 后端\n"
        "  --screenshot <path>    把画面存成 PNG（默认第 3 帧）\n"
        "  --screenshot-frame N   指定截图帧号\n"
        "  --log-frames           每 30 帧打一次心率日志\n"
        "  --frames N             headless 跑 N 帧后退出（联机联调用）\n"
        "\n"
        "世界与玩家：\n"
        "  --seed N               世界种子（默认 114514）\n"
        "  --world <id>           打开 saves/<id> 存档并读 player.json\n"
        "  --tp x y z             直接传送到世界坐标\n"
        "  --look yaw pitch       指定初始朝向（度）\n"
        "  --assets <dir>         资产目录（默认可执行文件旁的 assets）\n"
        "\n"
        "调试（会改世界或画面，只用于复现问题）：\n"
        "  --dig / --place        headless 下挖/放一格\n"
        "  --drop-test            headless 下模拟按 Q，丢出快捷栏整组\n"
        "  --player-list           进世界时打开在线玩家列表（截图用）\n"
        "  --hit-pig N             headless 下对第一只猪连打 N 次（受击/掉落）\n"
        "  --spawn-item NAME      开局在侧边 3 格生成一件物品（联机掉落物验证）\n"
        "  --shaft / --pool       挖竖井 / 在出生点旁挖水池\n"
        "  --radius N             可见与流式半径都设成 N（旧语义）\n"
        "  --view N               只设可见半径（上限 8，流式上限 10）\n"
        "  --spin DEG             每帧额外转多少度\n"
        "  --time S               水面动画起始相位\n"
        "  --anim S               模型动画起始相位\n"
        "  --tod H                昼夜循环起始小时（0..24，默认 8）\n"
        "  --no-depth             不挂深度目标\n"
        "  --verify-light         挖方块/退出时把增量光照与全量重算对比\n"
        "  --light-stress N       随机挖放 N 次压测光照加/减两个方向\n"
        "  --paused               以暂停菜单打开的状态启动\n"
        "  --inventory            以背包打开的状态启动\n"
        "  --find-water           传送到附近的水面上方\n"
        "  --fly                  不落重力（调试远景/俯瞰）\n"
        "\n"
        "联机：\n"
        "  --host [port]          本进程开服（默认 47811）\n"
        "  --connect host[:port]  加入主机，按服务器种子生成世界\n"
        "  --name NAME            玩家名（默认 Player）\n"
        "  --port N               开服/连接端口（默认 47811）\n"
        "  -h, --help             显示这份说明\n");
}

/** 某一帧实际生效的两个半径（单位都是区块）。 */
struct Radii {
    int view = 0;    // 画多远
    int stream = 0;  // 备多远
};

/**
 * 把设置里的可见距离折成"画多远 / 备多远"。
 *
 * `--radius` 沿用旧语义（两者都设成它，调试截图不用改命令）；`--view` 只覆盖
 * 可见半径；两者都没给时可见半径取设置里的 `render_distance`，数据半径再多留
 * `kStreamMargin` 圈，玩家走到可视边缘时脚下仍有地。
 */
[[nodiscard]] Radii makeRadii(const Options& options, int render_distance) {
    Radii radii;
    if (options.terrain_radius.has_value()) {
        radii.stream = std::max(0, *options.terrain_radius);
        radii.view = std::clamp(options.view_distance.value_or(radii.stream), 0, radii.stream);
        return radii;
    }
    radii.view = std::clamp(options.view_distance.value_or(render_distance), 0, kMaxViewDistance);
    radii.stream = std::min(radii.view + kStreamMargin, kMaxStreamRadius);
    return radii;
}

/**
 * 把 RGBA8 像素写成 PNG。行序约定是"从下往上"（两个后端一致），这里翻一次。
 *
 * \param path 输出路径。
 * \param rgba 像素数据。
 * \param width 宽。
 * \param height 高。
 * \returns 是否写成功。
 */
bool savePng(const std::string& path, const std::vector<std::byte>& rgba, std::uint32_t width, std::uint32_t height) {
    SDL_Surface* surface =
        SDL_CreateSurface(static_cast<int>(width), static_cast<int>(height), SDL_PIXELFORMAT_ABGR8888);
    if (surface == nullptr) {
        g_log.error("SDL_CreateSurface failed: {}", SDL_GetError());
        return false;
    }
    if (!SDL_LockSurface(surface)) {
        g_log.error("SDL_LockSurface failed: {}", SDL_GetError());
        SDL_DestroySurface(surface);
        return false;
    }
    const auto* source = rgba.data();
    auto* destination = static_cast<std::byte*>(surface->pixels);
    const std::size_t source_row = static_cast<std::size_t>(width) * 4U;
    for (std::uint32_t row = 0; row < height; ++row) {
        std::memcpy(destination + static_cast<std::size_t>(surface->pitch) * (height - 1U - row),
                    source + source_row * row, source_row);
    }
    SDL_UnlockSurface(surface);
    const bool saved = IMG_SavePNG(surface, path.c_str());
    SDL_DestroySurface(surface);
    if (!saved) {
        g_log.error("IMG_SavePNG failed: {}", SDL_GetError());
    }
    return saved;
}
class App {
public:
    explicit App(Options options) noexcept : m_options(std::move(options)) {}

    [[nodiscard]] int run() const;

private:
    Options m_options;
};

// 把每个方块的顶面纹理拼成一张 16px 网格的图标表，注册进 ImGui 纹理表给快捷栏/背包用。
// 走 ImGui 1.93 的动态纹理协议：设置 WantCreate 后由 ImGuiRenderer 负责上传与绑定。
ImTextureData* buildBlockIconSheet(const mc::GameData& data, int& columns_out, int& rows_out) {
    constexpr int kCell = 16;
    constexpr int kColumns = 16;
    const int block_count = static_cast<int>(data.Count());
    const int rows = std::max(1, (block_count + kColumns - 1) / kColumns);

    auto* texture = IM_NEW(ImTextureData);
    texture->Create(ImTextureFormat_RGBA32, kColumns * kCell, rows * kCell);
    auto* pixels = static_cast<std::byte*>(texture->GetPixels());
    std::memset(pixels, 0, static_cast<std::size_t>(kColumns * kCell * rows * kCell * 4));

    const std::size_t sheet_width = static_cast<std::size_t>(kColumns * kCell);
    // 与图集同源：草方块/树叶是灰阶贴图，靠 tint 系数上色，图标也必须乘一遍。
    const std::unordered_map<std::string, std::string> tints = data.CollectTileTints();
    for (int id = 1; id < block_count; ++id) {
        const auto block = static_cast<mc::BlockId>(id);
        const std::string tile = data.Get(block).render.ForTop().tile;
        auto image = mc::loadImage(mc::assetPath("textures/block/" + tile + ".png"));
        if (!image || image->width <= 0 || image->height <= 0) {
            continue;
        }
        const auto tint_it = tints.find(tile);
        const glm::vec3 tint = tint_it == tints.end() ? glm::vec3(255.0F)
                                                       : game::world::TerrainView::tintFactor(tint_it->second);
        const float tint_r = tint.r / 255.0F;
        const float tint_g = tint.g / 255.0F;
        const float tint_b = tint.b / 255.0F;
        const int column = id % kColumns;
        const int row = id / kColumns;
        const std::size_t copy_width = static_cast<std::size_t>(std::min(static_cast<int>(image->width), kCell));
        const std::size_t copy_height = static_cast<std::size_t>(std::min(static_cast<int>(image->height), kCell));
        for (std::size_t y = 0; y < copy_height; ++y) {
            for (std::size_t x = 0; x < copy_width; ++x) {
                const std::size_t src = (y * static_cast<std::size_t>(image->width) + x) * 4;
                const std::size_t dst_x = static_cast<std::size_t>(column * kCell) + x;
                const std::size_t dst_y = static_cast<std::size_t>(row * kCell) + y;
                const std::size_t dst = (dst_y * sheet_width + dst_x) * 4;
                const auto channel = [](std::byte value, float gain) {
                    return static_cast<std::byte>(
                        std::clamp(static_cast<float>(std::to_integer<unsigned int>(value)) * gain, 0.0F, 255.0F));
                };
                pixels[dst + 0] = channel(image->rgba[src + 0], tint_r);
                pixels[dst + 1] = channel(image->rgba[src + 1], tint_g);
                pixels[dst + 2] = channel(image->rgba[src + 2], tint_b);
                pixels[dst + 3] = static_cast<std::byte>(image->rgba[src + 3]);
            }
        }
    }

    texture->SetStatus(ImTextureStatus_WantCreate);
    // 必须走 user texture 注册：ImGui 每帧会清空 PlatformIO.Textures 再从注册表重建。
    mc::imgui::registerUserTexture(texture);
    columns_out = kColumns;
    rows_out = rows;
    return texture;
}

int App::run() const {
    const std::string assets_root = resolveAssetsRoot(m_options.assets_root);

    mc::Config config;
    config.app_name = "Mycraft";
    config.assets_root = assets_root;
    config.features = mc::Feature::Video;
    config.log_level = mc::LogLevel::Info;

    if (mc::Status status = mc::init(config); !status) {
        g_log.error("init failed: {}", status.error().message);
        return 1;
    }

    int exit_code = 0;
    // 设置要先于窗口/设备读出来：vsync 是建交换链时决定的，启动全屏也是建窗后立刻要用的。
    const Settings settings = loadSettings();
    {
        // 作用域包住 window 与 device：析构顺序必须是
        //   资源（ImGui 后端）→ 设备 → 窗口
        // 设备持有 GL 上下文 / Vulkan 实例，窗口没了它们就没有依附对象。
        mc::Window window{mc::WindowDesc{
            .title = "Mycraft",
            .width = 1280,
            .height = 720,
            // 用物理像素渲染：否则 1280x720 的帧缓冲会被系统整体放大到 1920x1080，
            // 画面和字体都发虚，UI 也拿不到真实的像素密度。
            .high_pixel_density = true,
            // headless 只为渲染/截图跑帧循环，不该往用户桌面上弹一个一闪而过的窗口。
            .hidden = m_options.headless,
            .graphics_api =
                m_options.use_vulkan ? mc::WindowDesc::GraphicsApi::Auto : mc::WindowDesc::GraphicsApi::OpenGL,
        }};
        if (!window.valid()) {
            g_log.error("window creation failed");
            mc::shutdown();
            return 1;
        }
        // 启动全屏：headless 下跳过，否则截图的窗口会占满桌面。
        if (settings.fullscreen && !m_options.headless) {
            SDL_SetWindowFullscreen(window.nativeHandle(), true);
        }

        const mc::Backend backend = m_options.use_vulkan ? mc::Backend::Vulkan : mc::Backend::OpenGL;
        auto device_result =
            mc::createDevice(backend, mc::DeviceDesc{.window = &window, .vsync = settings.vsync});
        if (!device_result) {
            g_log.error("createDevice failed: {}", device_result.error().message);
            mc::shutdown();
            return 1;
        }
        const std::shared_ptr<mc::IDevice> device = std::move(*device_result);
        const mc::DeviceInfo& info = device->info();
        g_log.info("device  : {}", info.name);
        g_log.info("api     : {}.{} ({})", info.api_major, info.api_minor, info.shading_language);
        g_log.info("vsync   : {}", settings.vsync ? "on" : "off");

        // ---- 数据层 ----
        mc::GameData data;
        const std::vector<mc::Diagnostic> diagnostics = mc::DataLoader::Load(assets_root, data);
        for (const mc::Diagnostic& diagnostic : diagnostics) {
            if (diagnostic.severity == mc::Severity::Error) {
                g_log.warn("data: {}", diagnostic.message);
            }
        }
        g_log.info("data    : {} blocks, {} items", data.Count(), data.ItemCount());

        // ---- 联机 ----
        // 连接必须发生在世界初始化之前：客户端要按服务器下发的种子生成地形，
        // 否则两个人站在同一个坐标上看到的却是两张地图。
        game::net::NetClient net_client;
        std::unique_ptr<game::net::NetServer> net_server;
        std::unordered_map<std::uint16_t, game::net::RemotePlayerState> remote_players;
        std::uint16_t local_player_id = 0U;
        std::uint32_t connected_seed = m_options.seed;
        glm::vec3 connected_spawn(8.5F, 0.0F, 8.5F);

        // 远端玩家渲染用插值：网络是 20Hz，直接画会一抖一抖。0.1 秒线性追一帧；
        // 每次收到新状态时先把 from 推到"此刻正在显示的点"，新目标才不会跳变。
        struct RemoteView {
            bool has_position = false;
            glm::vec3 from{0.0F};
            glm::vec3 to{0.0F};
            float from_yaw = 0.0F;
            float to_yaw = 0.0F;
            float t = 1.0F;
        };
        std::unordered_map<std::uint16_t, RemoteView> remote_views;
        std::unordered_map<std::uint16_t, std::string> player_names;
        std::vector<game::net::BlockEdit> pending_edits;
        // 已经向 host 发过拾取请求的掉落物 id：避免每帧重复请求同一件。
        std::unordered_set<std::uint16_t> pending_pickups;
        // 联机猪：host 分配 net_id 并广播；客户端只镜像位置/朝向，AI 只在 host 上跑。
        struct RemotePigView {
            glm::vec3 position{0.0F};
            float yaw_degrees = 0.0F;
            float animation_seconds = 0.0F;
        };
        std::unordered_map<std::uint16_t, RemotePigView> remote_pigs;
        std::unordered_set<std::uint16_t> announced_pigs;
        std::uint16_t next_pig_id = 1U;
        float pig_state_timer = 0.0F;
        bool show_player_list = m_options.player_list;
        constexpr float kRemoteInterpSeconds = 0.1F;
        // 猪的状态广播频率：10Hz 够用（客户端动画自己推进），带宽比 20Hz 玩家状态省一半。
        constexpr float kPigStateIntervalSeconds = 0.1F;
        auto record_remote_state = [&remote_views](const game::net::RemotePlayerState& remote) {
            RemoteView& view = remote_views[remote.id];
            const glm::vec3 position(remote.x, remote.y, remote.z);
            if (!view.has_position) {
                view.from = position;
                view.to = position;
                view.from_yaw = remote.yaw_degrees;
                view.to_yaw = remote.yaw_degrees;
                view.t = 1.0F;
                view.has_position = true;
                return;
            }
            view.from = glm::mix(view.from, view.to, view.t);
            view.from_yaw = view.from_yaw + (view.to_yaw - view.from_yaw) * view.t;
            float to_yaw = remote.yaw_degrees;
            // 取最短转向，避免 359° 到 1° 时整圈转。
            while (to_yaw - view.from_yaw > 180.0F) {
                to_yaw -= 360.0F;
            }
            while (to_yaw - view.from_yaw < -180.0F) {
                to_yaw += 360.0F;
            }
            view.to = position;
            view.to_yaw = to_yaw;
            view.t = 0.0F;
        };
        if (m_options.connect) {
            auto welcome =
                net_client.connect(m_options.connect_host, m_options.net_port, m_options.player_name);
            if (!welcome) {
                g_log.error("net     : {}", mc::errorText(welcome.error()));
                mc::shutdown();
                return 1;
            }
            local_player_id = welcome->player_id;
            connected_seed = welcome->seed;
            connected_spawn = glm::vec3(welcome->spawn_x, welcome->spawn_y, welcome->spawn_z);
            g_log.info("net     : 已连接 {}:{}（id {}，种子 {}）", m_options.connect_host,
                       m_options.net_port, local_player_id, connected_seed);
        }

        // ---- UI 状态 ----
        // 放在地形之前：进入世界时要把存档里的快捷栏/背包灌进 state，而世界初始化
        // 需要知道"这个存档属于哪个世界"。
        game::ui::State state;
        state.registry = &data;
        state.state = m_options.play ? game::ui::GameState::Playing : game::ui::GameState::MainMenu;
        state.render_distance = settings.render_distance;
        state.lod_render_distance = settings.lod_render_distance;
        state.enable_lod = settings.enable_lod;
        state.saved_worlds = scanWorlds();
        state.languages = data.AvailableLanguages();
        state.language = data.Language();

        // 键位：默认表被 settings.json 的 bindings 覆盖，UI 列表按同一顺序展开。
        std::unordered_map<std::string, mc::Key> keys;
        for (const auto& [action, default_key] : defaultBindingList()) {
            keys[action] = keyFromName(default_key);
        }
        for (const auto& [action, default_key] : defaultBindingList()) {
            const auto it = settings.bindings.find(action);
            const std::string name = it != settings.bindings.end() ? it->second : default_key;
            state.key_bindings.emplace_back(action, name);
            const mc::Key key = keyFromName(name);
            if (key != mc::Key::Unknown) {
                keys[action] = key;
            }
        }
        if (m_options.log_frames) {
            g_log.info("keys    : MoveForward={} Jump={} Sprint={} OpenBackpack={} Drop={}",
                       keyName(keys["MoveForward"]), keyName(keys["Jump"]), keyName(keys["Sprint"]),
                       keyName(keys["OpenBackpack"]), keyName(keys["Drop"]));
        }
        if (!state.saved_worlds.empty()) {
            state.selected_world_id = state.saved_worlds.front().id;
        }
        state.device_info.backend = (backend == mc::Backend::Vulkan) ? "Vulkan" : "OpenGL";
        state.device_info.device_name = info.name;
        state.device_info.api_version = std::to_string(info.api_major) + "." + std::to_string(info.api_minor);
        state.device_info.driver_version = info.driver;
        state.device_info.shading_language = info.shading_language;

        // 调试开关：headless 下按不了键，用启动状态让两个面板出现在截图里。
        state.paused = m_options.start_paused;
        state.inventory_open = m_options.start_inventory;

        // ---- 地形与玩家 ----
        game::world::TerrainView terrain;
        game::world::TerrainWorld terrain_world;
        game::world::SkyRenderer sky;
    game::world::LodRenderer lod_renderer;
        std::uint32_t world_seed = m_options.connect ? connected_seed : m_options.seed;

        // 当前打开的世界。空 = 临时世界（--play 不带 --world）：不读也不写档案，
        // 截图与自测因此永远从同一个出生点开始，不受玩家实际存档影响。
        std::string current_world_id;
        std::string current_world_dir;
        // 玩家已经进过这个世界：退到菜单或退出时要把 player.json 落盘。
        bool world_active = false;
        // 菜单里点"进入世界"之后，在帧边界真正换（理由见循环开头）。
        std::string pending_world_id;
        // 方块覆盖层落盘：每 10 秒看一眼改动计数，只有真改过才写。
        std::uint64_t last_saved_revision = 0;
        float autosave_timer = 0.0F;

        // 首帧按设置里的可见距离先把地形备好，进循环后每帧跟着滑块重算。
        const Radii initial_radii = makeRadii(m_options, settings.render_distance);

        game::player::State player;
        // 掉落物：物理、拾取都在这个容器里，渲染时翻译成小方块。
        game::entity::EntityWorld entity_world;
        // 猪：AI 与物理都在这里，渲染时翻译成实例矩阵 + 走路动画相位。
        game::entity::PigWorld pig_world;

        // 打猪：结算掉血、闪红/击退，死亡时生成猪排掉落并移除。攻击与 --hit-pig 共用。
        const auto damage_pig = [&data, &pig_world, &entity_world, &net_server, &announced_pigs](
                                    std::size_t index, glm::vec3 direction) -> bool {
            if (index >= pig_world.pigs().size()) {
                return false;
            }
            const glm::vec3 center = pig_world.pigs()[index].position + glm::vec3(0.0F, 0.45F, 0.0F);
            const std::uint16_t net_id = pig_world.pigs()[index].net_id;
            const bool died = pig_world.hit(index, direction);
            if (died) {
                const mc::ItemDefinition* pork = data.FindItem("mycraft:porkchop");
                if (pork != nullptr) {
                    const mc::ItemStack stack = mc::MakeItemStack(data, pork->id, 1);
                    const std::uint16_t id = entity_world.spawnItem(center, stack);
                    if (net_server && net_server->running() && id != 0U) {
                        net_server->broadcast(game::net::encodeItemSpawn(
                            id, center.x, center.y, center.z, stack.type,
                            static_cast<std::uint16_t>(stack.count)));
                    }
                    g_log.info("猪被击杀：掉落 {}（场上 {} 件掉落物）", data.DisplayNameForItem(pork->id),
                               entity_world.items().size());
                } else {
                    g_log.info("猪被击杀（物品表里没有 mycraft:porkchop）");
                }
                pig_world.erase(index);
                if (net_server && net_server->running() && net_id != 0U) {
                    announced_pigs.erase(net_id);
                    net_server->broadcast(game::net::encodePigDespawn(net_id));
                }
            } else {
                g_log.info("猪受击：剩 {} 血，闪红 {:.2f}s", pig_world.pigs()[index].health,
                           pig_world.pigs()[index].flash_seconds);
            }
            return died;
        };
        // 挖/放用的方块调色板与能及距离。数字键 1..9 选择要放的方块。
        const std::array<const char*, 9> kPaletteNames{"mycraft:stone",      "mycraft:dirt",    "mycraft:grass_block",
                                                       "mycraft:sand",       "mycraft:oak_log", "mycraft:oak_planks",
                                                       "mycraft:oak_leaves", "mycraft:glass",   "mycraft:snow"};
        std::vector<mc::BlockId> palette;
        palette.reserve(kPaletteNames.size());
        for (const char* name : kPaletteNames) {
            palette.push_back(data.Get(name).id);
        }
        constexpr float kReachDistance = 6.0F;

        // 旧客户端在出生点附近固定生成 3 只猪：spawn + (i*2-2, 0, -5)，高度取地表。
        // 这里把落点缩到 -3 格并用玩家脚底高度作参照：-5 格处是下一层台地（10 格高差），
        // 猪会掉到玩家看不见的悬崖下。spawn_on_ground 会在同层 ±1 格内找平地。
        const auto spawn_pigs = [&](const glm::vec3& spawn_center) {
            pig_world.clear();
            // 联机客户端不生成本地猪：AI 只在 host 上跑，客户端靠 PigSpawn 镜像。
            if (net_client.connected()) {
                return;
            }
            for (int i = 0; i < 3; ++i) {
                const glm::vec3 near(spawn_center.x + static_cast<float>(i * 2 - 2),
                                     spawn_center.y, spawn_center.z - 3.0F);
                pig_world.spawn_on_ground(
                    terrain_world, near, glm::vec2(spawn_center.x, spawn_center.z),
                    1.0F + static_cast<float>(i) * 0.5F,
                    world_seed + static_cast<std::uint32_t>(i + 1) * 1337U,
                    m_options.model_animation);
            }
            g_log.info("pig     : 生成 {}/3 只（出生点附近）", pig_world.pigs().size());
        };

        // 进入一个已存在的世界：读元数据与玩家档案，重置区块数据，备好出生区块。
        // 只动区块数据与 GPU 网格，不重建管线/图集；调用前必须没有帧在录制——
        // 启动时天然满足，循环里的调用点在 beginFrame 之前。
        const auto enter_world = [&](std::string_view id, const Radii& radii) -> bool {
            const auto meta = loadWorldMeta(id);
            if (!meta.has_value()) {
                g_log.warn("world   : {} 没有可用的 level.json", id);
                return false;
            }
            // 区块键只由坐标决定：先清数据、再清 GPU 网格，两个世界才不会拼在一起。
            terrain.clearChunks();
            terrain_world.reset();
            if (!terrain_world.initialize(data, meta->seed)) {
                g_log.error("world   : {} 地形初始化失败", id);
                return false;
            }
            current_world_id = meta->id;
            current_world_dir = meta->directory;
            world_seed = meta->seed;
            // 覆盖层要在任何 ensureAround() 之前装好：区块生成完就立刻算光照，
            // 晚一步的话挖开的洞穴会按原始地形算光，画面要等下一次重建才正确。
            BlockEditsLoad loaded_blocks = loadBlocks(current_world_dir);
            terrain_world.setEdits(std::move(loaded_blocks.edits));
            last_saved_revision = terrain_world.revision();
            // 旧存档（changes.json）导入成功后立刻落一份 blocks.bin，下次直接读新格式。
            if (loaded_blocks.migrated_from_legacy) {
                saveBlocks(current_world_dir, terrain_world);
                g_log.info("blocks  : 迁移完成（{} 格写入 blocks.bin）", terrain_world.edits().size());
            }
            world_active = false;
            // 上一个世界的掉落物不属于这里，进世界先清空。
            entity_world.clear();

            if (const auto saved = loadPlayer(current_world_dir, data)) {
                player = saved->player;
                state.hotbar_index = saved->hotbar;
                state.inventory = saved->inventory;
            } else {
                // 第一次进这个世界（或旧客户端建的目录）：脚底高度以地形为准，
                // level.json 里的 spawnY 只是记录用的参考值。背包/快捷栏也清空，
                // 免得把上一个世界的背包带进来再写进这个世界的 player.json。
                player = game::player::State{};
                state.inventory.fill(mc::ItemStack{});
                // 新世界发一套创造模式快捷栏：否则 HUD 是空的、E 打开的背包里
                // 也没东西可放。读到的存档永远优先，这里只在"第一次进"时灌。
                for (std::size_t i = 0; i < palette.size(); ++i) {
                    const mc::ItemId item = data.GetItemForBlock(palette[i]);
                    if (item == mc::NO_ITEM) {
                        continue;
                    }
                    state.inventory[i] = mc::MakeItemStack(data, item, data.GetItem(item).maxStackSize);
                }
                state.hotbar_index = 0;
                const int spawn_x = static_cast<int>(std::floor(meta->spawn.x));
                const int spawn_z = static_cast<int>(std::floor(meta->spawn.z));
                terrain_world.ensureAround(game::world::worldToChunk(spawn_x, game::CHUNK_SIZE_X),
                                           game::world::worldToChunk(spawn_z, game::CHUNK_SIZE_Z), 0);
                player.position = glm::vec3(static_cast<float>(spawn_x) + 0.5F,
                                            static_cast<float>(terrain_world.surfaceY(spawn_x, spawn_z) + 1),
                                            static_cast<float>(spawn_z) + 0.5F);
            }

            const int chunk_x =
                game::world::worldToChunk(static_cast<int>(std::floor(player.position.x)), game::CHUNK_SIZE_X);
            const int chunk_z =
                game::world::worldToChunk(static_cast<int>(std::floor(player.position.z)), game::CHUNK_SIZE_Z);
            terrain_world.ensureAround(chunk_x, chunk_z, radii.stream);
            terrain.sync(*device, terrain_world);
            // 初始半径同步补齐；跑图改为后台生成，主线程只负责并入与建网格。
            terrain_world.setAsyncGeneration(true);

            state.world_seed = world_seed;
            state.selected_world_id = current_world_id;
            world_active = !current_world_dir.empty();
            spawn_pigs(player.position);
            // LOD 的单元缓存与生成器都绑定种子：换世界整块重建（图集/管线复用）。
            // 启动时 TerrainView 还没初始化（没有图集），等下面初始化完再建一次。
            if (terrain.ready()) {
                lod_renderer.shutdown();
                if (!lod_renderer.initialize(*device, data, world_seed, terrain.atlasTexture())) {
                    g_log.warn("lod     : 初始化失败，远景 LOD 关闭");
                }
            }
            g_log.info("world   : {}（种子 {}；玩家 {:.1f}, {:.1f}, {:.1f}；方块改动 {} 处）", current_world_id,
                       world_seed, player.position.x, player.position.y, player.position.z,
                       terrain_world.edits().size());
            return true;
        };

        if (m_options.world_id.has_value()) {
            if (!enter_world(*m_options.world_id, initial_radii)) {
                g_log.warn("--world {}: 打开失败，按临时世界启动", *m_options.world_id);
            }
        }
        if (!terrain_world.ready()) {
            // 临时世界：不读也不写档案，出生点固定在地图中心那一列的地表上方一格。
            if (!terrain_world.initialize(data, world_seed)) {
                g_log.error("terrain  : 世界初始化失败，这一帧只有清屏色");
            } else {
                const int spawn_x = m_options.connect ? static_cast<int>(std::floor(connected_spawn.x)) : 8;
                const int spawn_z = m_options.connect ? static_cast<int>(std::floor(connected_spawn.z)) : 8;
                terrain_world.ensureAround(game::world::worldToChunk(spawn_x, game::CHUNK_SIZE_X),
                                           game::world::worldToChunk(spawn_z, game::CHUNK_SIZE_Z), 0);
                player.position = glm::vec3(static_cast<float>(spawn_x) + 0.5F,
                                            static_cast<float>(terrain_world.surfaceY(spawn_x, spawn_z) + 1),
                                            static_cast<float>(spawn_z) + 0.5F);
                const int chunk_x = game::world::worldToChunk(spawn_x, game::CHUNK_SIZE_X);
                const int chunk_z = game::world::worldToChunk(spawn_z, game::CHUNK_SIZE_Z);
                terrain_world.ensureAround(chunk_x, chunk_z, initial_radii.stream);
                terrain.sync(*device, terrain_world);
                terrain_world.setAsyncGeneration(true);
                state.world_seed = world_seed;
                // 临时世界同样发一套创造模式快捷栏（不落盘，只影响本次运行）。
                for (std::size_t i = 0; i < palette.size(); ++i) {
                    const mc::ItemId item = data.GetItemForBlock(palette[i]);
                    if (item == mc::NO_ITEM) {
                        continue;
                    }
                    state.inventory[i] = mc::MakeItemStack(data, item, data.GetItem(item).maxStackSize);
                }
                // 临时世界同样放猪：截图和自测能看到 AI 在跑，但不落盘。
                // 用玩家的实际脚底做参照，猪才会出现在同一层台地上。
                spawn_pigs(player.position);
            }
        }
        // --host：世界就绪之后才开监听，Welcome 里要带真实的出生点。
        if (m_options.host) {
            net_server = std::make_unique<game::net::NetServer>();
            const mc::Status started =
                net_server->start("0.0.0.0", m_options.net_port, world_seed, m_options.player_name,
                                  player.position.x, player.position.y, player.position.z);
            if (!started) {
                g_log.error("net     : {}", mc::errorText(started.error()));
                mc::shutdown();
                return 1;
            }
            g_log.info("net     : 监听 0.0.0.0:{}（种子 {}，出生点 {:.1f},{:.1f},{:.1f}）", m_options.net_port,
                       world_seed, player.position.x, player.position.y, player.position.z);
        }

        // 只是把世界"选进菜单"（没带 --play）不算玩过，退出时不要凭空写档案。
        if (state.state != game::ui::GameState::Playing) {
            world_active = false;
        }

        // 调试开关在"读档/临时世界"之后统一生效，行为与以前一致。
        if (m_options.has_look) {
            player.yaw = glm::radians(m_options.look_yaw_deg);
            player.pitch = glm::radians(m_options.look_pitch_deg);
        }
        if (m_options.dig_shaft) {
            // 从地面往下挖 40 格：够深，天光从 15 一路衰减到 5 以下，肉眼能看出
            // 明暗梯度；井口那一圈仍然是亮的，可以对照。
            const int sx = 20;
            const int sz = 24;
            const int top = terrain_world.surfaceY(sx, sz);
            int dug = 0;
            for (int dy = 0; dy < 40; ++dy) {
                dug += terrain_world.setBlock(sx, top - dy, sz, mc::AIR_ID) ? 1 : 0;
            }
            // 不在这里动玩家位置：用 --tp 自己站到想拍的地方。
            // 井底挖一间 9x5x9 的房间：1x1 的井里人贴着墙，什么都看不见。
            // 房间 + 角落的火把，才能一眼看到"天光一柱 + 橙色光晕 + 中间过渡"。
            for (int dz = -4; dz <= 4; ++dz) {
                for (int dx = -4; dx <= 4; ++dx) {
                    for (int dy = 0; dy < 5; ++dy) {
                        static_cast<void>(terrain_world.setBlock(sx + dx, top - 39 + dy, sz + dz, mc::AIR_ID));
                    }
                }
            }
            // 房间顶盖封死：井挖在斜坡上时，9x5x9 的房间会把坡体切穿，
            // 天光直接从侧面灌进来，就看不出方块光了。
            for (int dz = -4; dz <= 4; ++dz) {
                for (int dx = -4; dx <= 4; ++dx) {
                    static_cast<void>(terrain_world.setBlock(sx + dx, top - 34, sz + dz, data.Get("mycraft:stone").id));
                }
            }
            static_cast<void>(terrain_world.setBlock(sx + 3, top - 39, sz + 3, data.Get("mycraft:torch").id));
            g_log.info("竖井：({}, {}, {}) 深 40 格，实际改动 {} 格", sx, sz, top, dug);
        }
        if (m_options.dig_pool) {
            // 挖 8x4x8 的坑再注满水：这一带地表整体高于海平面，天然找不到水域。
            const mc::BlockId water_id = data.Get("mycraft:water").id;
            const int px = 16;
            const int pz = 16;
            const int py = terrain_world.surfaceY(px + 4, pz + 4);
            for (int dz = 0; dz < 8; ++dz) {
                for (int dx = 0; dx < 8; ++dx) {
                    for (int dy = 1; dy <= 4; ++dy) {
                        static_cast<void>(terrain_world.setBlock(px + dx, py - dy + 1, pz + dz, water_id));
                    }
                }
            }
            g_log.info("水池：({}, {}, {}) 起 8x4x8，水面 y={}", px, pz, py, py + 1);
        }
        if (m_options.find_water) {
            // 扫 ±96 格找第一个水方块。水面是 y 的一个薄层，先找列再抬头看，
            // 比逐格问快得多。
            const mc::BlockId water_id = data.Get("mycraft:water").id;
            bool found = false;
            for (int wz = -192; wz <= 192 && !found; wz += 2) {
                for (int wx = -192; wx <= 192 && !found; wx += 2) {
                    for (int wy = 30; wy <= 90; ++wy) {
                        if (terrain_world.blockAt(wx, wy, wz) != water_id) {
                            continue;
                        }
                        player.position = glm::vec3(static_cast<float>(wx) + 0.5F, static_cast<float>(wy) + 3.0F,
                                                    static_cast<float>(wz) + 0.5F);
                        player.velocity = glm::vec3(0.0F);
                        g_log.info("找水：({}, {}, {})", wx, wy, wz);
                        found = true;
                        break;
                    }
                }
            }
            if (!found) {
                g_log.warn("找水：±192 格内没有水");
            }
        }
        if (m_options.spawn_at.has_value()) {
            player.position = *m_options.spawn_at;
            player.velocity = glm::vec3(0.0F);
            g_log.info("传送：({:.1f}, {:.1f}, {:.1f})", player.position.x, player.position.y, player.position.z);
        }
        // 调试：随机挖一格再填回去（或反过来），专压增量光照的加/减两个方向。
        // 每次编辑最后都把方块还原，所以世界看起来和没跑过一样，-verify-light 才算得准。
        if (m_options.light_stress > 0) {
            const mc::BlockId stone = data.Get("mycraft:stone").id;
            const mc::BlockId torch = data.Get("mycraft:torch").id;
            std::uint32_t random_state = 0x9e3779b9U ^ static_cast<std::uint32_t>(m_options.seed);
            const auto next_random = [&random_state]() {
                random_state = random_state * 1664525U + 1013904223U;
                return random_state;
            };
            int edits = 0;
            for (int i = 0; i < m_options.light_stress; ++i) {
                const int world_x = static_cast<int>(next_random() % 48U) - 24;
                const int world_z = static_cast<int>(next_random() % 48U) - 24;
                const int top = terrain_world.surfaceY(world_x, world_z);
                if (top < 6) {
                    continue;
                }
                const int world_y = top - 6 + static_cast<int>(next_random() % 13U);
                if (world_y < 0) {
                    continue;
                }
                const mc::BlockId original = terrain_world.blockAt(world_x, world_y, world_z);
                // 四分之一概率放火把：方块光的加/减也一起压。
                const mc::BlockId fill = (next_random() % 4U == 0U) ? torch : stone;
                const auto log_edit = [&](const char* stage) {
                    if (!m_options.verify_light) {
                        return false;
                    }
                    std::vector<game::world::TerrainWorld::LightMismatch> mismatches;
                    const std::size_t count = terrain_world.verifyLight(&mismatches);
                    if (count == 0) {
                        return false;
                    }
                    g_log.warn("stress  : 第 {} 次 {}：({}, {}, {}) 原 {} → {} 出现 {} 格不一致", i + 1, stage, world_x,
                               world_y, world_z, original, fill, count);
                    g_log.warn("stress  :   光照增量 {}", terrain_world.lastLightChange());
                    for (const game::world::TerrainWorld::LightMismatch& mismatch : mismatches) {
                        g_log.warn("stress  :   ({}, {}, {}) 增量天光 {} 参考 {} 增量方块光 {} 参考 {} 方块 {}",
                                   mismatch.x, mismatch.y, mismatch.z, mismatch.snapshot_sky, mismatch.reference_sky,
                                   mismatch.snapshot_block, mismatch.reference_block,
                                   terrain_world.blockAt(mismatch.x, mismatch.y, mismatch.z));
                    }
                    return true;
                };
                if (original == mc::AIR_ID) {
                    (void)terrain_world.setBlock(world_x, world_y, world_z, fill);
                    if (log_edit("放下")) {
                        break;
                    }
                    (void)terrain_world.setBlock(world_x, world_y, world_z, mc::AIR_ID);
                    if (log_edit("挖掉")) {
                        break;
                    }
                } else {
                    (void)terrain_world.setBlock(world_x, world_y, world_z, mc::AIR_ID);
                    if (log_edit("挖掉")) {
                        break;
                    }
                    (void)terrain_world.setBlock(world_x, world_y, world_z, original);
                    if (log_edit("还原")) {
                        break;
                    }
                }
                ++edits;
            }
            g_log.info("stress  : 随机挖放 {} 次（方块已还原）", edits);
        }
        if (m_options.verify_light) {
            std::vector<game::world::TerrainWorld::LightMismatch> mismatches;
            const std::size_t count = terrain_world.verifyLight(&mismatches);
            if (count == 0) {
                g_log.info("verify  : 增量光照与全量重算一致");
            } else {
                g_log.warn("verify  : 增量光照与全量重算有 {} 格不一致", count);
                for (const game::world::TerrainWorld::LightMismatch& mismatch : mismatches) {
                    g_log.warn("verify  :   ({}, {}, {}) 增量天光 {} 参考 {} 增量方块光 {} 参考 {}", mismatch.x,
                               mismatch.y, mismatch.z, mismatch.snapshot_sky, mismatch.reference_sky,
                               mismatch.snapshot_block, mismatch.reference_block);
                }
            }
        }
        g_log.info("terrain  : 出生点 ({:.1f}, {:.1f}, {:.1f})，区块 {} 个", player.position.x, player.position.y,
                   player.position.z, terrain_world.chunks().size());
        game::world::TerrainViewSettings terrain_settings;
        // mipmap_levels 存的是"额外级数"（0..4），图集是 16px，所以总级数 = +1；各向异性关闭时按 1 倍。
        terrain_settings.mipmap_levels = static_cast<std::uint32_t>(std::clamp(settings.mipmap_levels, 0, 4)) + 1U;
        terrain_settings.anisotropy = settings.anisotropic ? std::max(settings.max_anisotropy, 1.0F) : 1.0F;
        terrain_settings.ao_strength = settings.ao_strength;
        if (!terrain.initialize(*device, data, terrain_settings)) {
            g_log.error("terrain  : 渲染初始化失败");
        }
        // 天空只是背景层：初始化失败就退回纯色清屏，不影响地形/交互。
        if (!sky.initialize(*device)) {
            g_log.warn("sky     : 天空初始化失败，退回纯色背景");
        }

        // 纯物品掉落物（猪排/木棍）用白贴图小立方体画，初始化失败只是看不见掉落物。
        game::world::ItemDropRenderer item_drop_renderer;
        if (!item_drop_renderer.initialize(*device)) {
            g_log.warn("items   : 掉落物渲染初始化失败，纯物品不显示");
        }

        // 猪模型：旧客户端用 glTF 加载，这里复用新的 glTF 解析器；模型留着
        // 给动画采样用，所以用 shared_ptr 放在块外。
        game::world::ModelRenderer pig_renderer;
        std::shared_ptr<mc::GltfModel> pig_model;
        mc::GltfAnimation pig_animation;
        {
            auto loaded = mc::loadGltf(mc::assetPath("models/pig.glb"));
            if (!loaded.has_value()) {
                g_log.warn("pig     : 模型加载失败：{}", loaded.error().message);
            } else {
                pig_model = std::make_shared<mc::GltfModel>(std::move(*loaded));
                pig_animation = mc::mergeAnimations(*pig_model);
                if (pig_animation.channels.empty()) {
                    g_log.warn("pig     : 动画通道为空，按静态摆放");
                }
                if (!pig_renderer.initialize(*device, *pig_model, mc::assetPath("textures/entity/pig_temperature.png"))) {
                    g_log.warn("pig     : 模型渲染器初始化失败");
                } else {
                    g_log.info("pig     : {} 条动画通道（{} 秒循环），AI 在 PigWorld", pig_animation.channels.size(),
                               pig_animation.duration);
                }
            }
        }

        // 远景 LOD：图集在 TerrainView 里，初始化顺序必须排在其后。
        if (!lod_renderer.initialize(*device, data, world_seed, terrain.atlasTexture())) {
            g_log.warn("lod     : 初始化失败，远景 LOD 关闭");
        } else {
            g_log.info("lod     : 远景 LOD 就绪（单元 {} 区块，采样 {} 级）", game::world::kLodUnitCells,
                       game::world::lodLevelCount(std::max(state.render_distance, 1), 64));
        }

        // 远端玩家：盒子皮肤 + 模型管线，与猪共用 model 着色器。
        game::world::PlayerRenderer player_renderer;
        if (!player_renderer.initialize(*device, mc::assetPath("textures/entity/player.png"))) {
            g_log.warn("player  : 玩家皮肤渲染初始化失败，远端玩家不显示");
        }

        // 设置里存过语言就沿用；没存过就用数据层挑的默认（通常是系统语言）。
        if (!settings.language.empty() && !data.SetLanguage(settings.language)) {
            g_log.warn("settings: unknown language '{}', using '{}'", settings.language, data.Language());
        }

        // ---- ImGui ----
        // 用资产里的轮廓字体，别用 ImGui 自带的 13px 点阵字体——后者放大成标题会发虚。
        (void)mc::imgui::init(window, mc::imgui::Config{
                                          .font_size = 16.0F,
                                          .font_path = mc::assetPath("fonts/unifont-18.0.01.otf"),
                                      });
        mc::ImGuiRenderer ui;
        (void)ui.initialize(*device, backend);

        // 进游戏内就把光标锁进窗口：第一人称视角靠相对位移，光标不锁的话
        // 会贴着屏幕边缘、而且一点击就点到别的窗口上。退回菜单时再放开。
        if (state.state == game::ui::GameState::Playing) {
            window.setRelativeMouse(true);
        }

        // Frame 必须跨帧存活：设置面板直接改 frame.render / frame.window。
        game::ui::Frame frame;
        frame.width = device->frameWidth();
        frame.height = device->frameHeight();
        frame.render.fov = settings.fov;
        frame.render.m_aoStrength = settings.ao_strength;
        frame.render.mipmapLevels = settings.mipmap_levels;
        frame.render.enableAnisotropic = settings.anisotropic;
        frame.render.maxAnisotropy = settings.max_anisotropy;
        frame.window.vsync = settings.vsync;
        frame.window.fullscreen = settings.fullscreen;
        frame.window.apitype = static_cast<game::ui::RenderApi>(settings.api);
        frame.icon_sheet = buildBlockIconSheet(data, frame.icon_columns, frame.icon_rows);
        g_log.info("ui      : 物品图标 {}×{} 格", frame.icon_columns * 16, frame.icon_rows * 16);

        // ---- 动作 ----
        game::ui::Actions actions;
        actions.refresh_worlds = [&state]() { state.saved_worlds = scanWorlds(); };
        actions.set_language = [&state, &data, &actions](std::string_view code) -> bool {
            if (!data.SetLanguage(code)) {
                return false;
            }
            state.language = data.Language();
            // 立刻落盘：语言是"下次启动要沿用"的设置，不该等玩家点保存。
            if (actions.save_settings) {
                actions.save_settings();
            }
            return true;
        };
        actions.create_world = [](std::string_view name, std::string_view seed) -> std::string {
            return createWorld(name, seed);
        };
        actions.delete_world = [](std::string_view id) -> bool { return deleteWorld(id); };
        actions.play_world = [&state, &pending_world_id](std::string_view id) -> bool {
            // 真正切换要清区块、重建网格，只能在帧边界做（见循环开头）；
            // 这里只校验并登记，按钮立刻响应，enter_game() 随后把状态切到 Playing。
            if (!loadWorldMeta(id).has_value()) {
                state.status_text = "world not found: " + std::string(id);
                return false;
            }
            pending_world_id = std::string(id);
            return true;
        };
        // lambda 捕获不了成员变量，玩家名与默认端口在构造动作前存成局部值。
        const std::string local_player_name = m_options.player_name;
        actions.connect = [&local_player_name, &state, &pending_world_id, &net_client, &remote_players,
                           &local_player_id, &remote_pigs, &announced_pigs](std::string_view host,
                                                                             std::uint16_t port) -> bool {
            auto welcome = net_client.connect(host, port, local_player_name);
            if (!welcome) {
                state.status_text = mc::errorText(welcome.error());
                g_log.warn("net     : {}", state.status_text);
                return false;
            }
            const std::string id = createNetworkWorld(welcome->seed, welcome->spawn_x, welcome->spawn_z);
            if (id.empty()) {
                state.status_text = "failed to stage network world";
                net_client.close();
                return false;
            }
            local_player_id = welcome->player_id;
            remote_players.clear();
            remote_pigs.clear();
            announced_pigs.clear();
            pending_world_id = id;
            g_log.info("net     : 已连接 {}:{}（id {}，种子 {}），准备进入 {}", host, port,
                       local_player_id, welcome->seed, id);
            return true;
        };
        actions.enter_game = [&state]() { state.state = game::ui::GameState::Playing; };
        actions.back_to_menu = [&state, &world_active, &current_world_dir, &player, &terrain_world,
                                &entity_world, &net_client, &net_server, &remote_players, &remote_pigs,
                                &announced_pigs]() {
            // 联机时回菜单等同断开：服务器那边会收到 PlayerLeft。
            net_client.close();
            if (net_server) {
                net_server->close();
                net_server.reset();
            }
            remote_players.clear();
            remote_pigs.clear();
            announced_pigs.clear();
            // 先落盘再回菜单：返回菜单后 UI 里的玩家状态会被清掉，晚了就没得存。
            if (world_active && !current_world_dir.empty()) {
                saveBlocks(current_world_dir, terrain_world);
                savePlayer(current_world_dir, player, state);
                touchWorld(current_world_dir);
                world_active = false;
            }
            entity_world.clear();
            state.ray_hit = decltype(state.ray_hit){};
            state.has_local_player = false;
            state.inventory.fill(mc::ItemStack{});
            state.held_item_stack = mc::ItemStack{};
            state.hotbar_index = 0;
            // 回菜单时把游戏内面板全部收掉，免得下次进世界带着暂停/背包状态。
            state.inventory_open = false;
            state.paused = false;
            state.return_to_menu_pending = false;
            state.state = game::ui::GameState::MainMenu;
            state.menu_open = false;
        };
        actions.save_settings = [&state, &frame]() {
            Settings next;
            next.render_distance = state.render_distance;
            next.lod_render_distance = state.lod_render_distance;
            next.enable_lod = state.enable_lod;
            next.fov = frame.render.fov;
            next.ao_strength = frame.render.m_aoStrength;
            next.mipmap_levels = frame.render.mipmapLevels;
            next.anisotropic = frame.render.enableAnisotropic;
            next.max_anisotropy = frame.render.maxAnisotropy;
            next.vsync = frame.window.vsync;
            next.fullscreen = frame.window.fullscreen;
            next.api = static_cast<int>(frame.window.apitype);
            next.language = state.language;
            // 键位以 UI 列表为准（它已经包含默认值与用户改动）。
            for (const auto& [action, name] : state.key_bindings) {
                next.bindings[action] = name;
            }
            saveSettings(next);
        };
        // 画质/窗口状态是"设备侧已生效"的副本：UI 改的是 frame 里的目标值，
        // 只有应用成功才把目标值记到这里，失败时用它回滚复选框。
        bool applied_vsync = settings.vsync;
        bool applied_fullscreen = settings.fullscreen && !m_options.headless;
        // 交换链重建不能在帧中途做（beginFrame 之后交换链图像/命令缓冲都已被占用），
        // 所以设置页只登记目标值，真正切换放到下一帧 beginFrame 之前。
        std::optional<bool> pending_vsync;
        // 画质项等到下一帧开头再改纹理：本帧的 packet 还引用着旧图集句柄。
        bool pending_quality = false;
        actions.set_fullscreen = [&window, &applied_fullscreen](bool fullscreen) {
            SDL_SetWindowFullscreen(window.nativeHandle(), fullscreen);
            applied_fullscreen = fullscreen;
        };
        actions.set_player_fly_mode = [&state](bool enabled) { state.player_fly_mode = enabled; };

        bool running = true;
        // 调试截图只做一次：取完继续跑，不改变循环的退出条件。
        bool screenshot_taken = false;
        game::player::Input player_input;
        // 键盘状态按"按下/松开"维护，而不是每帧查键盘：事件是离散的，
        // 查 SDL 键盘状态会把 ImGui 抢走的按键也算进来。
        bool key_forward = false;
        bool key_back = false;
        bool key_left = false;
        bool key_right = false;
        bool key_jump = false;
        bool key_crouch = false;
        bool key_sprint = false;
        // 鼠标左右键与 Q 在事件里置位，等这一帧算完眼位再真正去改世界。
        bool request_break = false;
        bool request_place = false;
        bool request_drop = false;
        bool request_drop_all = false;
        // 联机状态包按 20Hz 发，而不是每帧发。
        float net_state_timer = 0.0F;
        // 挥手动画的剩余量：挖/放时置 1，按每秒 4 段衰减到 0。
        float hand_swing = 0.0F;

        window.setEventHandler([&running, &player, &player_input, &key_forward, &key_back, &key_left, &key_right,
                                &key_jump, &key_crouch, &key_sprint, &request_break, &request_place, &request_drop,
                                &request_drop_all, &state, &data, &window, &frame, &show_player_list, &keys,
                                &applied_fullscreen](const mc::Event& event) {
            if (event.type == mc::Event::Type::Quit || event.type == mc::Event::Type::WindowClosed) {
                running = false;
                return true;
            }
            if (event.type == mc::Event::Type::KeyPressed || event.type == mc::Event::Type::KeyReleased) {
                const bool down = event.type == mc::Event::Type::KeyPressed;
                // 设置页正在等新键：吞掉这次按键，写进绑定列表并标记待保存。
                if (down && !state.rebinding_action.empty()) {
                    if (event.key != mc::Key::Escape) {
                        for (auto& [action, name] : state.key_bindings) {
                            if (action == state.rebinding_action) {
                                name = keyName(event.key);
                                state.bindings_dirty = true;
                                state.apply_pending = true;
                                break;
                            }
                        }
                    }
                    state.rebinding_action.clear();
                    return true;
                }
                // 移动/跳跃等动作查设置里的键位表；数字键、Esc、Tab、F3、F11 仍是固定键。
                if (event.key == keys["MoveForward"]) { key_forward = down; return true; }
                if (event.key == keys["MoveBack"]) { key_back = down; return true; }
                if (event.key == keys["MoveLeft"]) { key_left = down; return true; }
                if (event.key == keys["MoveRight"]) { key_right = down; return true; }
                if (event.key == keys["Jump"]) { key_jump = down; return true; }
                if (event.key == keys["Sneak"]) { key_crouch = down; return true; }
                if (event.key == keys["Sprint"]) { key_sprint = down; return true; }
                if (event.key == keys["ToggleFly"]) {
                    if (down) {
                        player.flying = !player.flying;
                        player.velocity = glm::vec3(0.0F);
                    }
                    return true;
                }
                if (event.key == keys["OpenBackpack"]) {
                    if (down) {
                        state.inventory_open = !state.inventory_open;
                        state.paused = false;
                    }
                    return true;
                }
                if (event.key == keys["Drop"]) {
                    if (down) {
                        request_drop = true;
                        request_drop_all = event.shift || event.ctrl;
                    }
                    return true;
                }
                switch (event.key) {
                    case mc::Key::Num1:
                    case mc::Key::Num2:
                    case mc::Key::Num3:
                    case mc::Key::Num4:
                    case mc::Key::Num5:
                    case mc::Key::Num6:
                    case mc::Key::Num7:
                    case mc::Key::Num8:
                    case mc::Key::Num9:
                        if (down) {
                            state.hotbar_index =
                                static_cast<std::uint8_t>(static_cast<std::size_t>(event.key) -
                                                          static_cast<std::size_t>(mc::Key::Num1));
                            const mc::ItemStack& stack =
                                state.inventory[static_cast<std::size_t>(state.hotbar_index)];
                            g_log.info("选中快捷栏 {}：{}", static_cast<int>(state.hotbar_index) + 1,
                                       stack.isEmpty() ? "（空）" : data.DisplayNameForItem(stack.type));
                        }
                        return true;
                    case mc::Key::Escape:
                        if (down) {
                            if (state.inventory_open) {
                                state.inventory_open = false;
                            } else {
                                state.paused = !state.paused;
                            }
                        }
                        return true;
                    case mc::Key::Tab:
                        // Tab 开关在线玩家列表（联机时看名单，单机只有自己）。
                        if (down) {
                            show_player_list = !show_player_list;
                        }
                        return true;
                    case mc::Key::F3:
                        // F3 开关调试 HUD（旧客户端同键）。
                        if (down) {
                            state.show_debug = !state.show_debug;
                        }
                        return true;
                    case mc::Key::F11:
                        // F11 全屏切换：与设置里的启动全屏共用 SDL 窗口标志。
                        if (down) {
                            const bool fullscreen =
                                (SDL_GetWindowFlags(window.nativeHandle()) & SDL_WINDOW_FULLSCREEN) != 0;
                            SDL_SetWindowFullscreen(window.nativeHandle(), !fullscreen);
                            // 同步 UI 的目标值，设置页里的勾选框与真实窗口一致。
                            frame.window.fullscreen = !fullscreen;
                            applied_fullscreen = !fullscreen;
                        }
                        return true;
                    default:
                        break;
                }
            }
            if (event.type == mc::Event::Type::MouseMoved && !state.paused && !state.inventory_open) {
                player_input.look_dx += event.mouse_dx;
                player_input.look_dy += event.mouse_dy;
            }
            // 滚轮换快捷栏：创造模式里比按数字键顺手；暂停/开背包时不算。
            if (event.type == mc::Event::Type::MouseWheel && window.relativeMouse() && event.wheel_y != 0.0F) {
                const int delta = event.wheel_y > 0.0F ? -1 : 1;
                state.hotbar_index = static_cast<std::uint8_t>(
                    (static_cast<int>(state.hotbar_index) + delta + game::ui::kHotbarSize) % game::ui::kHotbarSize);
                return true;
            }
            // 鼠标按键只在"锁着鼠标"时算游戏输入——否则点 UI 面板会把脚下的方块挖了。
            if ((event.type == mc::Event::Type::MouseButtonPressed) && window.relativeMouse()) {
                if (event.button == mc::MouseButton::Left) {
                    request_break = true;
                    return true;
                }
                if (event.button == mc::MouseButton::Right) {
                    request_place = true;
                    return true;
                }
            }
            return false;
        });

        mc::Clock clock;
        std::uint32_t frame_index = 0;
        // 水面动画的秒表：从 --time 起算，每帧累加 dt（dt 已被截断，够稳）。
        float animation_time_seconds = m_options.animation_time;
        // 昼夜循环：从 --tod 起算，跟水面一样每帧推进。
        float time_of_day = m_options.start_time_of_day;
        // 半径变了才打一行日志：滑块拖动时每帧都会经过这里，不能每帧刷屏。
        int last_view_radius = -1;
    double stream_ms_sum = 0.0;
    double stream_ms_max = 0.0;
    std::uint64_t stream_frames = 0;
        int last_stream_radius = -1;
        while (running) {
            // headless 没有窗口可以关，靠帧数自退；要截图时得跑够目标帧。
            // `--frames N` 可以覆盖（联机联调要让进程多活一会儿）。
            const std::uint32_t headless_frames =
                m_options.frames != 0U
                    ? m_options.frames
                    : (m_options.screenshot.empty() ? 8U : std::max(8U, m_options.screenshot_frame + 1U));
            if (m_options.headless && frame_index >= headless_frames) {
                break;
            }
            mc::pollEvents();
            // 游戏内"保存并退出"按钮只置了标志（Ui 不直接回调），在这里统一收口：
            // 先写盘再切状态，避免菜单页把玩家数据清掉之后才去存。
            if (state.return_to_menu_pending) {
                state.return_to_menu_pending = false;
                actions.back_to_menu();
            }
            // 菜单里点了"进入世界"：在帧边界一次换完。清区块 + 重建网格要等上一帧
            // 提交完（waitIdle），否则被释放的顶点缓冲可能还挂在 in-flight 命令里。
            if (!pending_world_id.empty()) {
                if (world_active && !current_world_dir.empty()) {
                    saveBlocks(current_world_dir, terrain_world);
                    savePlayer(current_world_dir, player, state);
                    touchWorld(current_world_dir);
                }
                const std::string next = pending_world_id;
                pending_world_id.clear();
                device->waitIdle();
                if (!enter_world(next, makeRadii(m_options, state.render_distance))) {
                    // 打开失败就退回菜单，别让玩家停在"点了没反应"。
                    state.state = game::ui::GameState::MainMenu;
                    state.status_text = "failed to open world: " + next;
                }
            }
            if (pending_quality) {
                pending_quality = false;
                // AO 只改 push constant；mipmap/各向异性要重建图集纹理（16px 图集最多 5 级）。
                terrain.setAoStrength(frame.render.m_aoStrength);
                const auto quality_mips =
                    static_cast<std::uint32_t>(std::clamp(frame.render.mipmapLevels, 0, 4)) + 1U;
                const float quality_aniso =
                    frame.render.enableAnisotropic ? std::max(frame.render.maxAnisotropy, 1.0F) : 1.0F;
                if (!terrain.setAtlasSampling(*device, quality_mips, quality_aniso)) {
                    g_log.warn("terrain  : 图集采样重建失败（mip {}，各向异性 {}×）", quality_mips, quality_aniso);
                }
            }
            if (pending_vsync) {
                const bool want = *pending_vsync;
                pending_vsync.reset();
                if (device->setVsync(want)) {
                    applied_vsync = want;
                    g_log.info("vsync   : 运行时切换为 {}", want ? "on" : "off");
                } else {
                    g_log.warn("vsync   : 运行时切换失败，保持 {}", applied_vsync ? "on" : "off");
                    frame.window.vsync = applied_vsync;
                }
            }
            if (!device->beginFrame()) {
                // 交换链刚重建，这一帧没有可用的绘制目标。
                continue;
            }

            const double delta = clock.tick();
            frame.width = static_cast<int>(device->frameWidth());
            frame.height = static_cast<int>(device->frameHeight());
            state.fps = delta > 0.0 ? static_cast<float>(1.0 / delta) : 0.0F;
            state.frame_ms = static_cast<float>(delta * 1000.0);

            // 窗口失焦时 SDL 会自己解除相对鼠标模式，回到游戏内要再锁一次，
            // 否则视角只能转到光标撞上屏幕边缘为止。暂停或开背包时把鼠标还给系统：
            // 点按钮、拖物品都要真的光标。
            const bool playing = state.state == game::ui::GameState::Playing;
            const bool accept_mouse = playing && !state.paused && !state.inventory_open;
            if (accept_mouse != window.relativeMouse()) {
                window.setRelativeMouse(accept_mouse);
            }

            // 卡顿一帧就把人埋进地里：dt 截断到 100ms，和物理步长无关，但足够稳。
            const float dt = static_cast<float>(std::min(delta, 0.1));
            animation_time_seconds += dt;
            // 昼夜循环推进：与水面秒表分开走，--time 和 --tod 互不影响。
            time_of_day = game::world::advanceTimeOfDay(time_of_day, dt);
            state.time_of_day = time_of_day;

            // 设置面板的视距滑块随时可能变：可见半径与流式半径每帧重算一次。
            const Radii radii = makeRadii(m_options, state.render_distance);
            // 玩家所在区块：流式补/丢与视距裁剪共用同一个，避免两处 floor 不一致。
            int player_chunk_x = 0;
            int player_chunk_z = 0;

            // ---- 玩家与流式加载 ----
            if (m_options.spin_degrees != 0.0F) {
                player.yaw += glm::radians(m_options.spin_degrees) * dt * 60.0F;
            }
            player_input.forward = key_forward || (m_options.walk && m_options.headless);
            player_input.back = key_back;
            player_input.left = key_left;
            player_input.right = key_right;
            player_input.jump = key_jump;
            // 飞行时 Shift 就是"下降"（MC 创造模式的习惯），步行时它是疾跑。
            player_input.crouch = key_crouch || (player.flying && key_sprint);
            player_input.sprint = key_sprint && !player.flying;

            // 暂停或开背包时冻结玩家（否则暂停着还会被重力往下拽），但流式加载照旧，
            // 这样恢复时脚下方块已经就位。点击请求也要丢，不能在恢复后补放。
            const bool accepts_input = playing && !state.paused && !state.inventory_open;
            if (terrain_world.ready()) {
                if (accepts_input) {
                    game::player::update(player, player_input, dt, terrain_world);
                }
                player_input.look_dx = 0.0F;
                player_input.look_dy = 0.0F;
                // 挥手按固定 4 段/秒收回去，挖放频率再高也不会叠加快动作。
                hand_swing = std::max(0.0F, hand_swing - dt * 4.0F);

                player_chunk_x =
                    game::world::worldToChunk(static_cast<int>(std::floor(player.position.x)), game::CHUNK_SIZE_X);
                player_chunk_z =
                    game::world::worldToChunk(static_cast<int>(std::floor(player.position.z)), game::CHUNK_SIZE_Z);
                terrain_world.ensureAround(player_chunk_x, player_chunk_z, radii.stream);
                // 先补新的、再扔旧的：反过来的话，重建网格的那一帧相邻区块会读到空气。
                terrain_world.trim(player_chunk_x, player_chunk_z, radii.stream + 1);
                // 后台生成的结果在这里并入：套覆盖层、算光照、接边界光，然后交给 sync 建网格。
                const std::uint64_t stream_begin = mc::nowNanoseconds();
                terrain_world.pumpGeneration();
                const double stream_ms = static_cast<double>(mc::nowNanoseconds() - stream_begin) / 1.0e6;
                stream_ms_sum += stream_ms;
                stream_ms_max = std::max(stream_ms_max, stream_ms);
                ++stream_frames;
                // 远景 LOD 在主线程按帧预算补单元；关掉开关时传 0（已建好的保留，不主动删）。
                if (lod_renderer.ready()) {
                    const int lod_distance = state.enable_lod
                                                 ? std::clamp(state.lod_render_distance,
                                                              std::max(radii.view, 1), 64)
                                                 : 0;
                    lod_renderer.update(*device, player.position, radii.view, lod_distance);
                }
                // 流式半径与可视半径分开之后，这两个数字不再相等，值得在启动日志里留痕。
                if (radii.view != last_view_radius || radii.stream != last_stream_radius) {
                    last_view_radius = radii.view;
                    last_stream_radius = radii.stream;
                    g_log.info("view    : 可见 {} 区块 / 流式 {} 区块（内存 {} 块；设置请求 {}）", radii.view,
                               radii.stream, terrain_world.chunks().size(), state.render_distance);
                }

                // ---- 挖 / 放 ----
                if (m_options.dig && m_options.headless && frame_index == 2U) {
                    // 低头 83°，一定打脚下方块。
                    player.pitch = -1.45F;
                    request_break = true;
                }
                if (m_options.place_test && m_options.headless && frame_index == 3U) {
                    // 挖完那一格正好是玩家脚下的空间，直接放回去会被"不能塞进自己"挡住；
                    // 先把玩家抬高一格，再照脚下放，才能验到放置链路本身。
                    player.position.y += 1.0F;
                    player.velocity.y = 0.0F;
                    player.pitch = -1.45F;
                    request_place = true;
                }
                if (m_options.drop_test && m_options.headless && frame_index == 2U) {
                    // 模拟按 Q 丢出整组物品。稍微低头，让飞行中的方块落在视野中段，
                    // 截图能同时看到轨迹与落地后的样子。
                    player.pitch = -0.35F;
                    request_drop = true;
                    request_drop_all = true;
                }
                if (!accepts_input) {
                    request_break = false;
                    request_place = false;
                    request_drop = false;
                    request_drop_all = false;
                }
                if (request_break || request_place) {
                    const glm::vec3 origin = game::player::eye(player);
                    const glm::vec3 direction = game::player::forward(player);

                    // 左键优先打猪：沿视线对每只猪做 AABB（0.9 高、0.45 半宽）slab 测试。
                    // 命中就消耗这次左键，不再往下走挖方块。
                    if (request_break) {
                        std::optional<std::size_t> pig_target;
                        float best_t = kReachDistance;
                        const auto& pigs = pig_world.pigs();
                        for (std::size_t i = 0; i < pigs.size(); ++i) {
                            const glm::vec3 box_min = pigs[i].position + glm::vec3(-0.45F, 0.0F, -0.45F);
                            const glm::vec3 box_max = pigs[i].position + glm::vec3(0.45F, 0.9F, 0.45F);
                            float t_near = 0.0F;
                            float t_far = kReachDistance;
                            bool ok = true;
                            for (int axis = 0; axis < 3 && ok; ++axis) {
                                if (std::abs(direction[axis]) < 1.0e-6F) {
                                    ok = origin[axis] >= box_min[axis] && origin[axis] <= box_max[axis];
                                    continue;
                                }
                                const float inv = 1.0F / direction[axis];
                                float t1 = (box_min[axis] - origin[axis]) * inv;
                                float t2 = (box_max[axis] - origin[axis]) * inv;
                                if (t1 > t2) {
                                    const float tmp = t1;
                                    t1 = t2;
                                    t2 = tmp;
                                }
                                t_near = std::max(t_near, t1);
                                t_far = std::min(t_far, t2);
                                ok = t_near <= t_far;
                            }
                            if (ok && t_near < best_t) {
                                best_t = t_near;
                                pig_target = i;
                            }
                        }
                        if (pig_target.has_value()) {
                            hand_swing = 1.0F;
                            const glm::vec3 pig_center =
                                pig_world.pigs()[*pig_target].position + glm::vec3(0.0F, 0.45F, 0.0F);
                            damage_pig(*pig_target, pig_center - origin);
                            request_break = false;
                        }
                    }
                    const game::world::RayHit hit =
                        game::world::raycastBlocks(terrain_world, origin, direction, kReachDistance);
                    if (!hit.hit) {
                        g_log.info("射线未命中（eye {:.2f},{:.2f},{:.2f} dir {:.2f},{:.2f},{:.2f}）", origin.x,
                                   origin.y, origin.z, direction.x, direction.y, direction.z);
                    }
                    // 有目标就挥一下手（旧客户端也是点左/右键才有动作）。
                    if (request_break || request_place) {
                        hand_swing = 1.0F;
                    }
                    if (hit.hit) {
                        if (request_break) {
                            const mc::BlockId broken =
                                terrain_world.blockAt(hit.block.x, hit.block.y, hit.block.z);
                            if (net_client.connected()) {
                                // 客户端不直接改世界：等 host 的 BlockEdit 回显后再写。
                                net_client.requestEdit(game::net::EditAction::Break, hit.block.x, hit.block.y,
                                                       hit.block.z, mc::AIR_ID);
                                g_log.info("挖掉请求 ({}, {}, {})", hit.block.x, hit.block.y, hit.block.z);
                            } else if (broken != mc::AIR_ID) {
                                g_log.info("挖掉 ({}, {}, {})", hit.block.x, hit.block.y, hit.block.z);
                                terrain_world.setBlock(hit.block.x, hit.block.y, hit.block.z, mc::AIR_ID);
                                if (net_server && net_server->running()) {
                                    net_server->broadcast(game::net::encodeBlockEdit(
                                        hit.block.x, hit.block.y, hit.block.z, mc::AIR_ID));
                                }
                                // 掉落物：方块对应的物品掉在原地。底心放在方块上表面，
                                // 物品自己会先弹一下再落定。联机时只有 host 生成掉落物
                                // （客户端没有权威状态，生成出来也无法同步）。
                                const mc::ItemId dropped = data.GetItemForBlock(broken);
                                if (dropped != mc::NO_ITEM) {
                                    const mc::ItemStack stack = mc::MakeItemStack(data, dropped, 1);
                                    const glm::vec3 at = glm::vec3(hit.block) + glm::vec3(0.5F, 0.0F, 0.5F);
                                    const std::uint16_t item_id = entity_world.spawnItem(at, stack);
                                    // host 生成掉落物后广播：客户端只镜像，不自己生成。
                                    if (net_server && net_server->running() && item_id != 0U) {
                                        net_server->broadcast(game::net::encodeItemSpawn(
                                            item_id, at.x, at.y, at.z, stack.type,
                                            static_cast<std::uint16_t>(stack.count)));
                                    }
                                    g_log.info("dropped : {}（场上 {} 件掉落物）",
                                               data.DisplayNameForItem(dropped), entity_world.items().size());
                                }
                            }
                        } else {
                            const glm::ivec3 target = hit.block + hit.normal;
                            // 放置的内容来自快捷栏那一格：物品的 placeBlock 才是方块 id。
                            // 这样数字键/滚轮/点快捷栏/背包拖拽最终都走同一个来源。
                            const mc::ItemStack& stack =
                                state.inventory[static_cast<std::size_t>(state.hotbar_index)];
                            const mc::BlockId place_id =
                                stack.isEmpty() ? mc::AIR_ID : data.GetItem(stack.type).placeBlock;
                            // 不能把方块放进自己身体里。
                            const bool blocked = game::player::overlapsBlock(player, target);
                            if (place_id != mc::AIR_ID && !blocked &&
                                terrain_world.blockAt(target.x, target.y, target.z) == mc::AIR_ID) {
                                g_log.info("放置 ({}, {}, {})，方块 {}", target.x, target.y, target.z,
                                           data.DisplayNameForItem(stack.type));
                                if (net_client.connected()) {
                                    net_client.requestEdit(game::net::EditAction::Place, target.x, target.y,
                                                           target.z, place_id);
                                } else {
                                    terrain_world.setBlock(target.x, target.y, target.z, place_id);
                                    if (net_server && net_server->running()) {
                                        net_server->broadcast(game::net::encodeBlockEdit(
                                            target.x, target.y, target.z, place_id));
                                    }
                                }
                            } else if (place_id == mc::AIR_ID) {
                                g_log.info("放置失败：快捷栏 {} 不是可放置的方块",
                                           static_cast<int>(state.hotbar_index) + 1);
                            } else {
                                g_log.info("放置失败：{}", blocked ? "会和玩家重叠" : "目标格不是空气");
                            }
                        }
                    }
                    request_break = false;
                    request_place = false;
                }

                // Q 丢出物品：从眼睛位置沿视线方向抛出，带一点上抛初速，
                // 这样物品不会贴着脚边卡住。数量按 Shift/Ctrl 决定。
                if (request_drop) {
                    request_drop = false;
                    mc::ItemStack& held = state.inventory[static_cast<std::size_t>(state.hotbar_index)];
                    if (!held.isEmpty()) {
                        const int drop_count = request_drop_all ? held.count : 1;
                        mc::ItemStack dropped = held;
                        dropped.count = std::min(drop_count, held.count);
                        held.count -= dropped.count;
                        if (held.count <= 0) {
                            held = mc::ItemStack{};
                        }
                        const glm::vec3 spawn =
                            game::player::eye(player) + game::player::forward(player) * 0.4F;
                        const glm::vec3 forward_speed = game::player::forward(player) * 4.0F;
                        if (net_client.connected()) {
                            // 客户端不持权威实体：请求 host 生成，等 ItemSpawn 回来再镜像。
                            net_client.requestDrop(spawn.x, spawn.y, spawn.z, forward_speed.x,
                                                   forward_speed.y + 1.5F, forward_speed.z, dropped.type,
                                                   static_cast<std::uint16_t>(dropped.count));
                            g_log.info("丢掉请求 : {} ×{}", data.DisplayNameForItem(dropped.type), dropped.count);
                        } else {
                            const std::uint16_t item_id = entity_world.spawnItem(
                                spawn, dropped, forward_speed + glm::vec3(0.0F, 1.5F, 0.0F));
                            if (net_server && net_server->running() && item_id != 0U) {
                                net_server->broadcast(game::net::encodeItemSpawn(
                                    item_id, spawn.x, spawn.y, spawn.z, dropped.type,
                                    static_cast<std::uint16_t>(dropped.count)));
                            }
                            g_log.info("丢掉 : {} ×{}（快捷栏 {}，剩 {} 件掉落物）",
                                       data.DisplayNameForItem(dropped.type), dropped.count,
                                       static_cast<int>(state.hotbar_index) + 1,
                                       entity_world.items().size());
                        }
                    }
                    request_drop_all = false;
                }
                terrain.sync(*device, terrain_world);
                terrain_world.clearDirty();

                // 掉落物：先推进物理，再从眼睛位置拾取。放在 sync 之后，
                // 这样本帧刚挖出来的掉落物第一帧就会往下落。
                entity_world.update(dt, terrain_world);
                // 猪也一样：物理与 AI 都依赖已就绪的区块，放在 clearDirty 之后。
                pig_world.update(dt, terrain_world);

                // host 的猪要先广播"出现"，之后才轮得到状态；客户端不发。
                if (net_server && net_server->running()) {
                    for (game::entity::PigWorld::Pig& pig : pig_world.pigsMutable()) {
                        if (pig.net_id == 0U) {
                            pig.net_id = next_pig_id++;
                        }
                        if (announced_pigs.insert(pig.net_id).second) {
                            net_server->broadcast(game::net::encodePigSpawn(
                                pig.net_id, pig.position.x, pig.position.y, pig.position.z, pig.yaw_degrees));
                            g_log.info("猪      : 同步 id {}（场上 {} 只）", pig.net_id, pig_world.pigs().size());
                        }
                    }
                }

                // --hit-pig：等 AI 跑两帧（位置稳定）后一次性结算 N 下，方便截图看闪红与掉落。
                if (m_options.hit_pig > 0 && frame_index == 2) {
                    for (int i = 0; i < m_options.hit_pig && !pig_world.pigs().empty(); ++i) {
                        damage_pig(0, glm::vec3(0.0F, 0.0F, 1.0F));
                    }
                }

                // --spawn-item：在玩家侧边生成一件物品并广播（仅 host/单机，客户端没有实体权威）。
                if (!m_options.spawn_item.empty() && !net_client.connected() && frame_index == 2) {
                    if (const mc::ItemDefinition* def = data.FindItem(m_options.spawn_item)) {
                        const glm::vec3 at = player.position + glm::vec3(3.0F, 1.0F, 0.0F);
                        const mc::ItemStack stack = mc::MakeItemStack(data, def->id, 1);
                        const std::uint16_t id = entity_world.spawnItem(at, stack);
                        if (net_server && net_server->running() && id != 0U) {
                            net_server->broadcast(game::net::encodeItemSpawn(
                                id, at.x, at.y, at.z, stack.type,
                                static_cast<std::uint16_t>(stack.count)));
                        }
                        g_log.info("spawn   : {} ×1（id {}，场上 {} 件）", data.DisplayNameForItem(def->id), id,
                                   entity_world.items().size());
                    } else {
                        g_log.warn("spawn   : 找不到物品 {}", m_options.spawn_item);
                    }
                }

                // ---- 联机 ----
                // 主线程 0ms 轮询：每帧处理一批消息，网络不会拖慢渲染。
                if (net_server && net_server->running()) {
                    game::net::ServerEvents events;
                    net_server->pump(dt, events);
                    for (const game::net::RemotePlayerState& remote : events.states) {
                        remote_players[remote.id] = remote;
                        record_remote_state(remote);
                    }
                    for (const std::uint16_t left : events.left) {
                        remote_players.erase(left);
                        remote_views.erase(left);
                        player_names.erase(left);
                    }
                    for (const game::net::PlayerJoined& joined : events.joined) {
                        remote_players[joined.id] = game::net::RemotePlayerState{};
                        remote_players[joined.id].id = joined.id;
                        player_names[joined.id] = joined.name;
                        g_log.info("net     : {} 加入（在线 {}）", joined.name, net_server->peerCount());
                        // 晚加入的客户端没有历史改动：把 host 世界里的覆盖层补发一遍，
                        // 否则它看到的挖/放与其他人不一致。
                        std::size_t sent = 0;
                        for (const game::world::TerrainWorld::BlockEdit& edit : terrain_world.edits()) {
                            if (net_server->sendTo(joined.id,
                                                   game::net::encodeBlockEdit(edit.x, edit.y, edit.z, edit.id))) {
                                ++sent;
                            }
                        }
                        if (sent > 0U) {
                            g_log.info("net     : 向 {} 补发 {} 处方块改动", joined.name, sent);
                        }
                        // 掉落物也要补：晚加入的人否则看不到地上已有的东西。
                        std::size_t items_sent = 0;
                        for (const game::entity::DroppedItem& item : entity_world.items()) {
                            if (net_server->sendTo(joined.id,
                                                   game::net::encodeItemSpawn(
                                                       item.id, item.position.x, item.position.y,
                                                       item.position.z, item.stack.type,
                                                       static_cast<std::uint16_t>(item.stack.count)))) {
                                ++items_sent;
                            }
                        }
                        if (items_sent > 0U) {
                            g_log.info("net     : 向 {} 补发 {} 件掉落物", joined.name, items_sent);
                        }
                        // 猪也要补：客户端不生成本地猪，晚加入者得先拿到 host 的猪列表。
                        // 还没分配 id 的猪在这里补 id，并广播给所有人（其它客户端也没见过它）。
                        std::size_t pigs_sent = 0;
                        for (game::entity::PigWorld::Pig& pig : pig_world.pigsMutable()) {
                            if (pig.net_id == 0U) {
                                pig.net_id = next_pig_id++;
                                net_server->broadcast(game::net::encodePigSpawn(
                                    pig.net_id, pig.position.x, pig.position.y, pig.position.z,
                                    pig.yaw_degrees));
                            }
                            if (net_server->sendTo(joined.id,
                                                   game::net::encodePigSpawn(
                                                       pig.net_id, pig.position.x, pig.position.y,
                                                       pig.position.z, pig.yaw_degrees))) {
                                ++pigs_sent;
                            }
                        }
                        if (pigs_sent > 0U) {
                            g_log.info("net     : 向 {} 补发 {} 只猪", joined.name, pigs_sent);
                        }
                    }
                    for (const game::net::BlockEditRequest& request : events.edits) {
                        // 只接受离该玩家上报位置 8 格内的改动，挡住越权/手滑。
                        const auto peer = remote_players.find(request.player_id);
                        const glm::vec3 reference = peer != remote_players.end()
                                                        ? glm::vec3(peer->second.x, peer->second.y, peer->second.z)
                                                        : player.position;
                        const glm::vec3 target(static_cast<float>(request.x), static_cast<float>(request.y),
                                               static_cast<float>(request.z));
                        if (glm::length(target - reference) > 8.0F) {
                            continue;
                        }
                        const mc::BlockId block = request.action == game::net::EditAction::Break
                                                       ? mc::AIR_ID
                                                       : request.block;
                        if (!terrain_world.setBlock(request.x, request.y, request.z, block)) {
                            continue;
                        }
                        // 权威结果广播给所有人（包括请求者：它要等回显才写本地世界）。
                        net_server->broadcast(game::net::encodeBlockEdit(request.x, request.y, request.z, block));
                    }
                    // 掉落物拾取请求：host 判定距离后删实体，请求者收 ItemTaken 入包，其余人收 ItemDespawn。
                    for (const game::net::ItemPickupRequest& request : events.item_requests) {
                        const game::entity::DroppedItem* item = entity_world.findItem(request.id);
                        if (item == nullptr) {
                            continue;
                        }
                        const auto peer = remote_players.find(request.player_id);
                        const glm::vec3 reference = peer != remote_players.end()
                                                        ? glm::vec3(peer->second.x, peer->second.y + 1.0F,
                                                                    peer->second.z)
                                                        : player.position;
                        if (glm::length(item->position - reference) > game::entity::EntityWorld::kPickupRadius + 2.0F) {
                            continue;
                        }
                        const std::uint16_t type = item->stack.type;
                        const std::uint16_t count = static_cast<std::uint16_t>(item->stack.count);
                        if (!entity_world.removeItem(request.id)) {
                            continue;
                        }
                        net_server->sendTo(request.player_id,
                                           game::net::encodeItemTaken(request.id, type, count));
                        net_server->broadcastExcept(game::net::encodeItemDespawn(request.id),
                                                    request.player_id);
                        g_log.info("net     : 玩家 {} 拾取 id {}（{} ×{}）", request.player_id, request.id,
                                   data.DisplayNameForItem(type), count);
                    }
                    // 客户端丢物品请求：同样按距离校验，由 host 生成实体并广播新 id。
                    for (const game::net::ItemDropRequest& request : events.item_drops) {
                        const auto peer = remote_players.find(request.player_id);
                        const glm::vec3 reference = peer != remote_players.end()
                                                        ? glm::vec3(peer->second.x, peer->second.y, peer->second.z)
                                                        : player.position;
                        const glm::vec3 at(request.x, request.y, request.z);
                        if (glm::length(at - reference) > 4.0F) {
                            continue;
                        }
                        const mc::ItemStack stack =
                            mc::MakeItemStack(data, request.type, static_cast<int>(request.count));
                        const std::uint16_t item_id = entity_world.spawnItem(
                            at, stack, glm::vec3(request.vx, request.vy, request.vz));
                        if (item_id != 0U) {
                            net_server->broadcast(game::net::encodeItemSpawn(
                                item_id, at.x, at.y, at.z, stack.type,
                                static_cast<std::uint16_t>(stack.count)));
                        }
                    }
                }
                if (net_client.connected()) {
                    game::net::ClientEvents events;
                    net_client.pump(events);
                    for (const game::net::RemotePlayerState& remote : events.states) {
                        remote_players[remote.id] = remote;
                        record_remote_state(remote);
                    }
                    for (const std::uint16_t left : events.left) {
                        remote_players.erase(left);
                        remote_views.erase(left);
                        player_names.erase(left);
                    }
                    for (const game::net::PlayerJoined& joined : events.joined) {
                        remote_players[joined.id] = game::net::RemotePlayerState{};
                        remote_players[joined.id].id = joined.id;
                        player_names[joined.id] = joined.name;
                    }
                    for (const game::net::BlockEdit& edit : events.edits) {
                        // 远处还没加载的区块先记下来，等区块流式加载后再重试；
                        // 直接丢弃会让晚加入的客户端永久缺少历史改动。
                        if (!terrain_world.setBlock(edit.x, edit.y, edit.z, edit.block)) {
                            if (pending_edits.size() < 4096U) {
                                pending_edits.push_back(edit);
                            }
                        }
                    }
                    for (auto it = pending_edits.begin(); it != pending_edits.end();) {
                        if (terrain_world.setBlock(it->x, it->y, it->z, it->block)) {
                            it = pending_edits.erase(it);
                        } else {
                            ++it;
                        }
                    }
                    // 掉落物镜像：spawn 用服务端 id，despawn/taken 时删本地镜像。
                    for (const game::net::ItemSpawn& spawn : events.item_spawns) {
                        const mc::ItemStack stack =
                            mc::MakeItemStack(data, spawn.type, static_cast<int>(spawn.count));
                        if (entity_world.spawnItemWithId(spawn.id, glm::vec3(spawn.x, spawn.y, spawn.z),
                                                         stack) != 0U) {
                            g_log.info("掉落物  : 镜像 id {} {} ×{}（场上 {}）", spawn.id,
                                       data.DisplayNameForItem(spawn.type), spawn.count,
                                       entity_world.items().size());
                        }
                    }
                    for (const std::uint16_t id : events.item_despawns) {
                        entity_world.removeItem(id);
                        pending_pickups.erase(id);
                    }
                    for (const game::net::ItemTaken& taken : events.item_taken) {
                        pending_pickups.erase(taken.id);
                        if (entity_world.giveItem(taken.id, state.inventory.data(), state.inventory.size(),
                                                  data)) {
                            g_log.info("pickup  : 收到 {} ×{} 入包（剩 {} 件掉落物）",
                                       data.DisplayNameForItem(taken.type), taken.count,
                                       entity_world.items().size());
                        } else {
                            // 本地没有这件镜像（或背包满）：兜底补进背包，避免物品凭空消失。
                            const mc::ItemStack stack = mc::MakeItemStack(data, taken.type, taken.count);
                            std::size_t slot = state.inventory.size();
                            for (std::size_t i = 0; i < state.inventory.size(); ++i) {
                                if (state.inventory[i].isEmpty()) {
                                    slot = i;
                                    break;
                                }
                            }
                            if (slot < state.inventory.size()) {
                                state.inventory[slot] = stack;
                                g_log.info("pickup  : 兜底入包 {} ×{}", data.DisplayNameForItem(taken.type),
                                           taken.count);
                            }
                        }
                    }
                    for (const game::net::PigSpawn& spawn : events.pig_spawns) {
                        remote_pigs[spawn.id] =
                            RemotePigView{glm::vec3(spawn.x, spawn.y, spawn.z), spawn.yaw_degrees, 0.0F};
                        g_log.info("猪      : 镜像 id {}（场上 {} 只）", spawn.id, remote_pigs.size());
                    }
                    for (const game::net::PigState& state_msg : events.pig_states) {
                        const auto it = remote_pigs.find(state_msg.id);
                        if (it == remote_pigs.end()) {
                            continue;
                        }
                        // 位置直接跟：10Hz + 0.1 秒的视觉滞后在猪身上不明显，先不做插值。
                        it->second.position = glm::vec3(state_msg.x, state_msg.y, state_msg.z);
                        it->second.yaw_degrees = state_msg.yaw_degrees;
                    }
                    for (const std::uint16_t id : events.pig_despawns) {
                        remote_pigs.erase(id);
                    }
                    if (events.closed) {
                        g_log.warn("net     : 与服务器断开");
                        net_client.close();
                        remote_players.clear();
                        remote_views.clear();
                        player_names.clear();
                        pending_edits.clear();
                        pending_pickups.clear();
                        remote_pigs.clear();
                        announced_pigs.clear();
                    }
                }
                // 插值推进：0.1 秒内从 from 走到 to。
                const float interp_step = dt / kRemoteInterpSeconds;
                for (auto& [id, view] : remote_views) {
                    if (view.t < 1.0F) {
                        view.t = std::min(1.0F, view.t + interp_step);
                    }
                }
                // Tab 名单：自己 + 服务器上的其他人。
                state.show_player_list = show_player_list;
                if (show_player_list) {
                    state.online_players.clear();
                    state.online_players.push_back(m_options.player_name);
                    for (const auto& [id, name] : player_names) {
                        if (id != local_player_id) {
                            state.online_players.push_back(name);
                        }
                    }
                }
                // 猪的状态按 10Hz 广播；客户端不跑 AI，只把镜像相位往前推。
            if (net_server && net_server->running()) {
                pig_state_timer += dt;
                if (pig_state_timer >= kPigStateIntervalSeconds) {
                    pig_state_timer = 0.0F;
                    for (const game::entity::PigWorld::Pig& pig : pig_world.pigs()) {
                        if (pig.net_id == 0U) {
                            continue;
                        }
                        net_server->broadcast(game::net::encodePigState(
                            pig.net_id, pig.position.x, pig.position.y, pig.position.z, pig.yaw_degrees));
                    }
                }
            }
            if (net_client.connected()) {
                for (auto& [id, view] : remote_pigs) {
                    view.animation_seconds += dt;
                }
            }

            net_state_timer += dt;
                if (net_state_timer >= game::net::kStateSendInterval) {
                    net_state_timer = 0.0F;
                    if ((net_server && net_server->running()) || net_client.connected()) {
                        game::net::RemotePlayerState local_state;
                        local_state.id = local_player_id;
                        local_state.x = player.position.x;
                        local_state.y = player.position.y;
                        local_state.z = player.position.z;
                        local_state.yaw_degrees = glm::degrees(player.yaw);
                        local_state.pitch_degrees = glm::degrees(player.pitch);
                        local_state.flags = static_cast<std::uint8_t>(
                            (player.flying ? game::net::kStateFlagFlying : 0U) |
                            (player_input.forward || player_input.back || player_input.left ||
                                     player_input.right
                                 ? game::net::kStateFlagWalking
                                 : 0U));
                        if (net_server && net_server->running()) {
                            net_server->broadcast(game::net::encodePlayerState(local_state));
                        } else {
                            net_client.sendState(local_state);
                        }
                    }
                }
                const glm::vec3 eye = game::player::eye(player);
                if (net_client.connected()) {
                    // 客户端不自己拾取：发请求，等 host 判定后回 ItemTaken 再入包。
                    for (const game::entity::DroppedItem& item : entity_world.items()) {
                        if (item.age < game::entity::EntityWorld::kPickupDelay) {
                            continue;
                        }
                        if (glm::length(item.position - eye) > game::entity::EntityWorld::kPickupRadius) {
                            continue;
                        }
                        if (!pending_pickups.insert(item.id).second) {
                            continue;  // 这件已经请求过，别每帧刷屏。
                        }
                        net_client.requestPickup(item.id);
                        g_log.info("掉落物  : 请求拾取 id {}（距离 {:.2f}）", item.id,
                                   glm::length(item.position - eye));
                        break;
                    }
                } else {
                    // 单机或 host：本地拾取，host 把被拾走的 id 广播给客户端删镜像。
                    std::vector<std::uint16_t> before;
                    before.reserve(entity_world.items().size());
                    for (const game::entity::DroppedItem& item : entity_world.items()) {
                        before.push_back(item.id);
                    }
                    const std::size_t picked = entity_world.pickupInto(
                        eye, state.inventory.data(), state.inventory.size(), data);
                    if (picked > 0) {
                        if (net_server && net_server->running()) {
                            for (const std::uint16_t id : before) {
                                if (entity_world.findItem(id) == nullptr) {
                                    net_server->broadcast(game::net::encodeItemDespawn(id));
                                }
                            }
                        }
                        g_log.info("pickup  : {} 件物品入包（剩 {} 件掉落物）", picked,
                                   entity_world.items().size());
                    }
                }
            }

            // 自动落盘：只在有改动时写，崩溃最多丢 10 秒的挖放。写在 beginFrame 后、
            // 场景录制前，不会打断 in-flight 的命令。
            if (world_active && !current_world_dir.empty()) {
                autosave_timer += dt;
                if (autosave_timer >= 10.0F) {
                    autosave_timer = 0.0F;
                    if (terrain_world.revision() != last_saved_revision) {
                        saveBlocks(current_world_dir, terrain_world);
                        last_saved_revision = terrain_world.revision();
                    }
                }
            }

            // 同步给 HUD 的玩家信息
            if (m_options.headless && frame_index < 2U) {
                g_log.info("player  : ({:.2f}, {:.2f}, {:.2f}) ground={} 区块 {}", player.position.x, player.position.y,
                           player.position.z, player.on_ground, terrain_world.chunks().size());
            }
            state.player_position = player.position;
            state.player_yaw = player.yaw;
            state.player_pitch = player.pitch;

            // HUD 与准星高亮都从这里的数据源读：has_local_player 不置 true 时 UI 会
            // 一律按 0 画（HUD 的 XYZ/Yaw 就是这么一直显示 0 的）。射线每帧重打一次，
            // 开销最多 6 格体素，比让 UI 自己持有世界引用干净。
            state.has_local_player = true;
            state.world_chunk_count = terrain_world.chunks().size();
            state.lod_unit_count = lod_renderer.unitCount();
            const glm::vec3 hud_eye = game::player::eye(player);
            const game::world::RayHit hud_hit =
                game::world::raycastBlocks(terrain_world, hud_eye, game::player::forward(player), kReachDistance);
            state.ray_hit.hit = hud_hit.hit;
            if (hud_hit.hit) {
                state.ray_hit.bx = hud_hit.block.x;
                state.ray_hit.by = hud_hit.block.y;
                state.ray_hit.bz = hud_hit.block.z;
                state.ray_hit.nx = hud_hit.normal.x;
                state.ray_hit.ny = hud_hit.normal.y;
                state.ray_hit.nz = hud_hit.normal.z;
                state.ray_hit.dist = glm::length(glm::vec3(hud_hit.block) - hud_eye);
                state.ray_target_block = terrain_world.blockAt(hud_hit.block.x, hud_hit.block.y, hud_hit.block.z);
            } else {
                state.ray_hit = decltype(state.ray_hit){};
                state.ray_target_block = mc::AIR_ID;
            }

            const std::uint32_t frame_width = device->frameWidth();
            const std::uint32_t frame_height = device->frameHeight();

            mc::SceneFrame scene;
            scene.begin();
            scene.setTargetExtent(frame_width, frame_height);

            // 相机：第一人称，眼睛在脚底上方 1.62 米。
            const float aspect =
                (frame_height != 0U) ? static_cast<float>(frame_width) / static_cast<float>(frame_height) : 1.0F;
            const glm::mat4 projection = mc::makePerspective(glm::radians(frame.render.fov), aspect, 0.1F, 600.0F);
            const glm::vec3 eye_pos = game::player::eye(player);
            const glm::vec3 look_dir = game::player::forward(player);
            const glm::mat4 view = glm::lookAt(eye_pos, eye_pos + look_dir, glm::vec3(0.0F, 1.0F, 0.0F));

            // 天空先画：它由全屏三角形覆盖整屏，并负责清颜色与深度；world pass 直接复用
            // 朝同一深度目标，不再清屏。天空没就绪（管线失败）时退回旧行为：world 清屏。
            const mc::TextureHandle depth_target =
                m_options.no_depth ? mc::TextureHandle{} : terrain.depthTarget(*device, frame_width, frame_height);
            sky.addPass(scene, view, projection, time_of_day, eye_pos, depth_target);

            mc::RenderPass& world = scene.addPass("world", {}, depth_target);
            if (!sky.ready()) {
                world.setClearColor(0.42F, 0.66F, 0.92F, 1.0F);
            }
            // 远景先画（旧客户端也是 LOD 在前）：同深度测试下顺序不影响结果。
            lod_renderer.addPackets(world, projection * view, time_of_day);
            terrain.addPackets(world, projection * view, animation_time_seconds,
                               game::world::ViewCull{
                                   .center_chunk_x = player_chunk_x,
                                   .center_chunk_z = player_chunk_z,
                                   .radius_chunks = radii.view,
                               });

            // 掉落物：每个物品画成 0.25 的小方块，层号取方块顶面贴图；光照直接
            // 采样物品所在格，和周围的方块亮度一致。复用精灵管线（不剔除）。
            {
                std::vector<game::world::TerrainView::ItemBox> item_boxes;
                item_boxes.reserve(entity_world.items().size());
                std::vector<glm::vec3> pure_drop_positions;
                std::vector<glm::vec4> pure_drop_tints;
                for (const game::entity::DroppedItem& item : entity_world.items()) {
                    const mc::ItemDefinition& def = data.GetItem(item.stack.type);
                    const mc::BlockId block = def.placeBlock;
                    if (block == mc::AIR_ID || block == mc::UNKNOWN_ID) {
                        // 纯物品（猪排/木棍）在图集里没有 tile，走白贴图小立方体，
                        // 颜色按物品给一个近似色，保证掉落物一定看得见。
                        pure_drop_positions.push_back(item.position + glm::vec3(0.0F, 0.08F, 0.0F));
                        if (def.location.path == "porkchop") {
                            pure_drop_tints.emplace_back(0.88F, 0.42F, 0.38F, 1.0F);
                        } else if (def.location.path == "stick") {
                            pure_drop_tints.emplace_back(0.55F, 0.40F, 0.20F, 1.0F);
                        } else {
                            pure_drop_tints.emplace_back(0.80F, 0.80F, 0.85F, 1.0F);
                        }
                        continue;
                    }
                    const int layer = terrain.tileLayer(data.Get(block).render.ForTop().tile);
                    if (layer < 0) {
                        continue;
                    }
                    const int ix = static_cast<int>(std::floor(item.position.x));
                    const int iy = static_cast<int>(std::floor(item.position.y + 0.25F));
                    const int iz = static_cast<int>(std::floor(item.position.z));
                    item_boxes.push_back(game::world::TerrainView::ItemBox{
                        .transform = glm::translate(glm::mat4(1.0F), item.position + glm::vec3(0.0F, 0.125F, 0.0F)) *
                                     glm::scale(glm::mat4(1.0F), glm::vec3(0.25F)),
                        .layer = layer,
                        .light = glm::vec4(static_cast<float>(terrain_world.skyAt(ix, iy, iz)),
                                           static_cast<float>(terrain_world.blockLightAt(ix, iy, iz)), 0.0F, 0.0F),
                    });
                }
                if (!item_boxes.empty()) {
                    terrain.addItemBoxes(world, projection * view, animation_time_seconds, item_boxes);
                }
                if (!pure_drop_positions.empty() && item_drop_renderer.ready()) {
                    item_drop_renderer.addDrops(world, projection * view, pure_drop_positions,
                                                pure_drop_tints, 0.16F);
                }
            }

            // 模型实例在物品之后画：都写深度，谁挡谁由深度测试决定。
            // 每只猪的走路相位不同，所以逐只采样、逐只提交（3 只 × 7 个 primitive 的包量可以接受）。
            // 联机时渲染 host 镜像（客户端不跑 AI），单机/主机渲染本地 PigWorld。
            if (pig_renderer.ready() && pig_model) {
                const auto render_pig = [&](glm::vec3 position, float yaw_degrees, float animation_seconds,
                                            glm::vec4 tint) {
                    glm::mat4 model(1.0F);
                    model = glm::translate(model, position);
                    model = glm::rotate(model, glm::radians(yaw_degrees), glm::vec3(0.0F, 1.0F, 0.0F));
                    const std::span<const glm::mat4> transform(&model, 1);
                    if (pig_animation.channels.empty() || pig_animation.duration <= 0.0F) {
                        pig_renderer.addInstances(world, projection * view, transform, tint);
                        return;
                    }
                    const float loop_time = std::fmod(animation_seconds, pig_animation.duration);
                    const std::vector<glm::mat4> node_locals =
                        mc::sampleAnimation(*pig_model, pig_animation, loop_time);
                    pig_renderer.addAnimatedInstances(world, projection * view, transform, node_locals, tint);
                };
                if (net_client.connected()) {
                    for (const auto& [id, view] : remote_pigs) {
                        (void)id;
                        render_pig(view.position, view.yaw_degrees, view.animation_seconds, glm::vec4(1.0F));
                    }
                } else {
                    for (const game::entity::PigWorld::Pig& pig : pig_world.pigs()) {
                        // 受击闪红：乘一个偏红的 tint，0.35 秒内衰减由 PigWorld 管。
                        const glm::vec4 tint = pig.flash_seconds > 0.0F
                                                   ? glm::vec4(1.9F, 0.45F, 0.45F, 1.0F)
                                                   : glm::vec4(1.0F);
                        render_pig(pig.position, pig.yaw_degrees, pig.animation_seconds, tint);
                    }
                }
            }

            // 远端玩家：盒子皮肤，与猪共用模型管线。自己（本地 id）不画，
            // 位置/朝向用插值结果，避免 20Hz 网络更新带来的抖动。
            if (player_renderer.ready() && !remote_views.empty()) {
                std::vector<game::net::RemotePlayerState> remotes;
                remotes.reserve(remote_views.size());
                for (const auto& [id, view] : remote_views) {
                    if (id == local_player_id || !view.has_position) {
                        continue;
                    }
                    const glm::vec3 position = glm::mix(view.from, view.to, view.t);
                    game::net::RemotePlayerState remote;
                    remote.id = id;
                    remote.x = position.x;
                    remote.y = position.y;
                    remote.z = position.z;
                    remote.yaw_degrees = view.from_yaw + (view.to_yaw - view.from_yaw) * view.t;
                    remotes.push_back(remote);
                }
                if (!remotes.empty()) {
                    player_renderer.addPlayers(world, projection * view, remotes, local_player_id);
                }
            }

            // 第一人称手持方块：不画手臂，直接把选中的方块悬在视角右下前方。
            // 模型矩阵先乘视图投影、push constant 用单位矩阵——顶点着色器还会再乘
            // 一次，等于把方块钉在相机空间里，转头和走动都跟着走。
            {
                const mc::ItemStack& held = state.inventory[static_cast<std::size_t>(state.hotbar_index)];
                const mc::BlockId hand_block = held.isEmpty() ? mc::AIR_ID : data.GetItem(held.type).placeBlock;
                if (hand_block != mc::AIR_ID && hand_block != mc::UNKNOWN_ID) {
                    const int layer = terrain.tileLayer(data.Get(hand_block).render.ForTop().tile);
                    if (layer >= 0) {
                        glm::mat4 hand(1.0F);
                        // 0→1→0 的正弦下沉，模拟旧客户端每次点击的挥动。
                        const float swing =
                            std::sin((1.0F - hand_swing) * 3.14159265F) * hand_swing * 0.12F;
                        hand = glm::translate(hand, glm::vec3(0.45F, -0.30F - swing, -0.85F - swing * 0.5F));
                        hand = glm::rotate(hand, glm::radians(35.0F), glm::vec3(0.0F, 1.0F, 0.0F));
                        hand = glm::rotate(hand, glm::radians(20.0F), glm::vec3(1.0F, 0.0F, 0.0F));
                        hand = glm::scale(hand, glm::vec3(0.3F));
                        const std::array<game::world::TerrainView::ItemBox, 1> hand_boxes{
                            game::world::TerrainView::ItemBox{
                                // 顶点先在相机空间摆好（手是 T*R*S），所以只乘投影；
                                // 再乘 view 会把它当成世界坐标再变换一次，方块就飞了。
                                .transform = projection * hand,
                                .layer = layer,
                                // 手持物固定满亮度：矿洞里也要能看清手里拿的是什么。
                                .light = glm::vec4(15.0F, 0.0F, 0.0F, 0.0F),
                            },
                        };
                        terrain.addItemBoxes(world, glm::mat4(1.0F), animation_time_seconds, hand_boxes);
                    }
                }
            }

            mc::imgui::newFrame();
            if (frame_index == 0) {
                g_log.info("imgui   : font {:.2f}px, base {:.2f}px", ImGui::GetFontSize(),
                           ImGui::GetStyle().FontSizeBase);
            }
            game::ui::draw(state, actions, frame);

            // UI 的动作可能要求退出，必须在 record 之前处理完：
            // record 之后这一帧的命令流就封口了，不能再补画东西。
            if (state.should_quit) {
                running = false;
            }
            if (state.apply_pending) {
                state.apply_pending = false;
                // 键位改动：UI 已经写完 state.key_bindings，这里刷新运行时映射，
                // 落盘交给下面的 save_settings。
                if (state.bindings_dirty) {
                    state.bindings_dirty = false;
                    for (const auto& [action, name] : state.key_bindings) {
                        const mc::Key key = keyFromName(name);
                        if (key != mc::Key::Unknown) {
                            keys[action] = key;
                        }
                    }
                }
                // 画质/交换链都得等本帧命令流之外再改：AO 是 push 常数可以先记，
                // 但图集重建会替换纹理句柄，而本帧的 packet 已经引用旧句柄。
                pending_quality = true;
                if (frame.window.vsync != applied_vsync) {
                    pending_vsync = frame.window.vsync;
                }
                // 全屏：UI 的 set_fullscreen 已即时切过，这里只兜底状态漂移（F11 也会同步）。
                if (!m_options.headless && frame.window.fullscreen != applied_fullscreen) {
                    SDL_SetWindowFullscreen(window.nativeHandle(), frame.window.fullscreen);
                    applied_fullscreen = frame.window.fullscreen;
                }
                if (actions.save_settings) {
                    actions.save_settings();
                }
            }

            const bool ui_added = ui.addPass(scene, device->frameWidth(), device->frameHeight());
            if (frame_index == 0) {
                g_log.info("ui pass : added={} passes={} draws={}", ui_added, scene.passCount(), scene.lastDrawCount());
            }

            // headless 下没有窗口可看，"UI 到底画没画"只能靠顶点数自证。
            if (frame_index == 0) {
                const ImDrawData* draw_data = ImGui::GetDrawData();
                g_log.info("ui      : {} vertices in {} lists, font {:.2f}px",
                           draw_data != nullptr ? draw_data->TotalVtxCount : 0,
                           draw_data != nullptr ? draw_data->CmdListsCount : 0, ImGui::GetFontSize());
            }

            mc::ICommandBuffer& commands = device->frameCommandBuffer();
            scene.record(commands);
            commands.end();
            if (frame_index == 0) {
                g_log.info("draws   : {}", scene.lastDrawCount());
            }

            // 截图必须在 endFrame() 之前：交换缓冲之后后台缓冲的内容不再有定义。
            // 只截一帧就走，不打断后面的帧——有窗口时用户是来看连续画面的，不该
            // 因为开了调试截图就把窗口关掉。headless 有自己的帧数上限，会自己退。
            if (!m_options.screenshot.empty() && !screenshot_taken && frame_index >= m_options.screenshot_frame) {
                std::vector<std::byte> pixels;
                std::uint32_t shot_width = 0;
                std::uint32_t shot_height = 0;
                if (device->captureFrame(pixels, shot_width, shot_height) &&
                    savePng(m_options.screenshot, pixels, shot_width, shot_height)) {
                    g_log.info("screenshot: {} ({}x{})", m_options.screenshot, shot_width, shot_height);
                } else {
                    g_log.error("screenshot failed");
                }
                screenshot_taken = true;
            }

            device->endFrame();
            ++frame_index;
            // 心跳：确认窗口在连续出帧。默认关，--log-frames 打开。
            if (m_options.log_frames && (frame_index % 30U) == 0U) {
                g_log.info(
                    "frame {:6}  {:.1f} fps  玩家 ({:.1f}, {:.1f}, {:.1f})  yaw {:.1f}  "
                    "区块 {} 可见 {}  draws {}  流式 均{:.2f}/峰{:.2f} ms",
                    frame_index, 1.0F / std::max(dt, 1.0e-6F), player.position.x, player.position.y, player.position.z,
                    glm::degrees(player.yaw), terrain_world.chunks().size(), terrain.visibleChunkCount(),
                    scene.lastDrawCount(),
                    stream_frames > 0 ? stream_ms_sum / static_cast<double>(stream_frames) : 0.0, stream_ms_max);
            }
        }

        // 退出前把最后一次位置/背包/方块改动写回：窗口关闭、ESC、headless 自退都走这里。
        if (world_active && !current_world_dir.empty()) {
            saveBlocks(current_world_dir, terrain_world);
            savePlayer(current_world_dir, player, state);
            touchWorld(current_world_dir);
            world_active = false;
        }

        // 循环里 --dig / --place 也走过 setBlock，退出前再比一次。
        if (m_options.verify_light) {
            std::vector<game::world::TerrainWorld::LightMismatch> mismatches;
            const std::size_t count = terrain_world.verifyLight(&mismatches);
            if (count == 0) {
                g_log.info("verify  : 改动后的增量光照仍与全量重算一致");
            } else {
                g_log.warn("verify  : 改动后增量光照与全量重算有 {} 格不一致", count);
                for (const game::world::TerrainWorld::LightMismatch& mismatch : mismatches) {
                    g_log.warn("verify  :   ({}, {}, {}) 增量天光 {} 参考 {} 增量方块光 {} 参考 {}", mismatch.x,
                               mismatch.y, mismatch.z, mismatch.snapshot_sky, mismatch.reference_sky,
                               mismatch.snapshot_block, mismatch.reference_block);
                }
            }
        }

        g_log.info("frames  : {}", frame_index);
        net_client.close();
        if (net_server) {
            net_server->close();
        }
        device->waitIdle();
        sky.shutdown();
        lod_renderer.shutdown();
        player_renderer.shutdown();
        pig_renderer.shutdown();
        terrain.shutdown();
        item_drop_renderer.shutdown();
        ui.shutdown();
        if (frame.icon_sheet != nullptr) {
            // 先注销再从 ImGui 的纹理表里摘掉，否则 imgui::shutdown 会访问已释放的表项。
            mc::imgui::unregisterUserTexture(frame.icon_sheet);
            IM_DELETE(frame.icon_sheet);
            frame.icon_sheet = nullptr;
        }
        mc::imgui::shutdown();
        exit_code = 0;
    }

    mc::shutdown();
    return exit_code;
}

}  // namespace

int main(int argc, char* argv[]) {
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));

    const Options options = parseOptions(argc, argv);
    if (options.help) {
        printUsage();
        return 0;
    }
    const App app{options};
    return app.run();
}


