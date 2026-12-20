#include "game/app/AppOptions.h"

#include <MyCraft/asset.hpp>
#include <MyCraft/core.hpp>
#include <MyCraft/data.hpp>
#include <MyCraft/imgui.hpp>
#include <MyCraft/imgui_renderer.hpp>
#include <MyCraft/platform.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>
#include <MyCraft/window.hpp>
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
#include <stb_image_write.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "game/app/AppSettings.h"
#include "game/entity/EntityWorld.h"
#include "game/entity/PigWorld.h"
#include "game/net/NetSession.h"
#include "game/net/Protocol.h"
#include "game/player/Player.h"
#include "game/server/WorldGenerator.h"
#include "game/ui/Ui.h"
#include "game/world/ItemDropRenderer.h"
#include "game/world/LodRenderer.h"
#include "game/world/ModelRenderer.h"
#include "game/world/PlayerRenderer.h"
#include "game/world/Raycast.h"
#include "game/world/Sky.h"
#include "game/world/SkyRenderer.h"
#include "game/world/TerrainView.h"
#include "game/world/TerrainWorld.h"

namespace mg::app {

const mc::Logger g_log{"app"};

[[nodiscard]] Options parseOptions(int argc, char* argv[]) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--vulkan") {
            options.use_vulkan = true;
        } else if (arg == "--rhi-debug") {
            options.rhi_debug = true;
        } else if (arg == "--photo") {
            options.photo = true;
        } else if (arg == "--fly") {
            options.photo_fly = true;
        } else if (arg == "--profile") {
            options.profile = true;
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
        "Mycraft 客户端\n"
        "\n"
        "用法：mycraft [选项]\n"
        "\n"
        "窗口与录制：\n"
        "  --play                 跳过菜单直接进入游戏\n"
        "  --headless             隐藏窗口；配合 --screenshot 自动退出\n"
        "  --vulkan               使用 Vulkan 后端\n"
        "  --rhi-debug            开 RHI 调试检查（VK 校验层+debug messenger / GL glCheckErr）\n"
        "  --screenshot <path>    把画面存成 PNG（默认第 3 帧）\n"
        "  --photo                截图时隐藏 HUD、调试信息和手持方块（纯地形展示）\n"
        "  --screenshot-frame N   指定截图帧号\n"
        "  --log-frames           每 30 帧打一次心率日志\n"
        "  --profile              每 120 帧输出一次分段耗时汇总（退出补报残窗）\n"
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
        "  --paused               以游戏内设置菜单打开的状态启动\n"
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
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 4U;
    // stb 按传入的行序原样写文件：先把上下翻转的结果落到临时缓冲，再整块编码，
    // 输出与旧的 SDL_Surface 路径逐字节一致（截图上下颠倒时先查这里）。
    std::vector<std::byte> flipped(static_cast<std::size_t>(width) * height * 4U);
    for (std::uint32_t row = 0; row < height; ++row) {
        std::memcpy(flipped.data() + static_cast<std::size_t>(height - 1U - row) * row_bytes,
                    rgba.data() + static_cast<std::size_t>(row_bytes) * row, row_bytes);
    }
    const int written = stbi_write_png(path.c_str(), static_cast<int>(width), static_cast<int>(height), 4,
                                       flipped.data(), static_cast<int>(row_bytes));
    if (written == 0) {
        g_log.error("stbi_write_png failed: {}", path);
        return false;
    }
    return true;
}

}  // namespace mg::app
