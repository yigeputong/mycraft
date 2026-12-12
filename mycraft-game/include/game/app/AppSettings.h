// 客户端设置与键位：settings.json 的读写、默认键位、可写/资源路径解析。
#pragma once

#include <MyCraft/window.hpp>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace game::app {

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

// 可见半径的上限 = 流式半径上限 - 多留的两圈。
constexpr int kMaxViewDistance = kMaxStreamRadius - kStreamMargin;

// 默认键位：动作名与旧客户端 kGameActions 对齐，方便读旧 settings.json。
[[nodiscard]] const std::vector<std::pair<std::string, std::string>>& defaultBindingList();

// 引擎的 Key 枚举 ↔ settings.json 里的字符串。
[[nodiscard]] std::string keyName(mc::Key key);
[[nodiscard]] mc::Key keyFromName(std::string_view name);

[[nodiscard]] Settings loadSettings();
void saveSettings(const Settings& settings);

// 可写根目录（exe 旁边）与资源根目录。
[[nodiscard]] std::string resolveWritable(std::string_view relative);
[[nodiscard]] std::string resolveAssetsRoot(std::string_view configured);

}  // namespace game::app
