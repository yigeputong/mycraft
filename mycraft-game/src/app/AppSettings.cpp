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

namespace game::app {

const mc::Logger g_log{"app"};

constexpr const char* kSavesDirectory = "saves";
constexpr const char* kSettingsFile = "settings.json";
constexpr int kSettingsVersion = 1;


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


}  // namespace game::app