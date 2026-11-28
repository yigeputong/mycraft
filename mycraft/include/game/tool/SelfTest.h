#pragma once
#include <cstdint>
#include <string>

namespace game::tool {

// 无窗口、无 GPU、无网络的回归自检。
//
// 用途：重构前后各跑一次，比较打印出的状态摘要哈希。
// 哈希（FNV-1a 64）按固定顺序覆盖四层可观察行为：
//   1. 数据层：DataHash、方块数、物品数
//   2. 地形层：以原点为中心 (2r+1)^2 个区块的全部方块 id + 非空气方块数
//   3. 物理层：一个自由落体实体的最终位置与 onGround
//   4. 存档层：level/changes/player 写盘再读回的语义值
//
// 刻意不做的事：
//   - 不启动网络、不启动渲染、不读 settings.json（环境无关才能跨机器比哈希）
//   - 不哈希时间戳与文件字节（level.json 里有 lastPlayedTime，字节哈希必然抖）
struct SelfTestOptions {
    std::string assets_root = "assets";
    std::uint32_t seed = 0x5EED1234u;
    int chunk_radius = 4;             // 生成 (2*4+1)^2 = 81 个区块
    int physics_ticks = 400;          // 20 TPS 下 20 秒，足够落地并静止
    std::uint64_t expect_digest = 0;  // 非 0 时与结果比对，不一致返回 1
    bool keep_world = false;          // 保留自检世界目录（排查用）
};

// 返回 0：自检通过；1：自检失败或摘要不匹配。
int RunSelfTest(const SelfTestOptions& options);

}  // namespace game::tool