// 命令行开关与半径推导。
#pragma once

#include <cstdint>
#include <glm/glm.hpp>
#include <optional>
#include <string>
#include <vector>

namespace mg::app {

struct Options {
    bool use_vulkan = false;
    // RHI 调试开关：Vulkan 开校验层 + debug messenger，OpenGL 开 glCheckErr。默认关。
    bool rhi_debug = false;
    // 纯场景截图：只隐藏 HUD/调试信息和手持方块，不改变世界与玩法输入。
    bool photo = false;
    // 纯场景取景：photo 模式下不落重力，用于可重复的远景机位；普通游玩忽略。
    bool photo_fly = false;
    // 帧耗时剖析：启动四段只报一次，之后每 120 帧及退出时的残窗各报一次。默认关。
    bool profile = false;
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
    // 世界种子。同一个种子下，新旧两个客户端生成的地形完全一致。
    std::uint32_t seed = 114514U;
    std::string assets_root = "assets";
    // 调试：渲染到第 screenshot_frame 帧时把窗口内容存成 PNG 然后退出。
    std::string screenshot;
    std::uint32_t screenshot_frame = 3;
    // 调试：覆盖 headless 的退出帧数（联机联调需要让进程活久一点）。
    std::uint32_t frames = 0;
    // 调试：打开 saves/<id> 这个已存在的世界（读 level.json 的种子与 player.json）。
    std::optional<std::string> world_id;
    // 调试：以设置菜单/开背包的状态启动，用来在 headless 下截图验证两个面板（无键可按）。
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

struct Radii {
    int view = 0;
    int stream = 0;
};

// 由开关与设置推出"看得多远 / 数据备多远"。
[[nodiscard]] Radii makeRadii(const Options& options, int render_distance);

[[nodiscard]] Options parseOptions(int argc, char* argv[]);
void printUsage();

// 把 RGBA（从下往上）写成 PNG。返回是否成功。
bool savePng(const std::string& path, const std::vector<std::byte>& rgba, std::uint32_t width, std::uint32_t height);

}  // namespace mg::app
