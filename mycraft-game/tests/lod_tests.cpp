// 远景 LOD 的规划数学（不碰 GPU / 生成器）。
//
// 这些函数是旧 LodManager::Update 裁剪逻辑的纯函数版，重点是负坐标与环带边界：
// 旧实现按向零截断在负方向漏格，这里用向下取整并锁死行为。

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <tuple>
#include <set>

#include "game/world/LodMath.h"

using game::world::lodFloorDiv;
using game::world::lodLevelCount;
using game::world::lodSampleStep;
using game::world::lodUnitChunkWidth;
using game::world::lodWantedUnits;
using game::world::LodUnitKey;

TEST_CASE("LOD 单元宽度随级数翻倍") {
    CHECK(lodSampleStep(1) == 2);
    CHECK(lodSampleStep(2) == 4);
    CHECK(lodSampleStep(3) == 8);
    CHECK(lodUnitChunkWidth(1) == 1);
    CHECK(lodUnitChunkWidth(2) == 2);
    CHECK(lodUnitChunkWidth(3) == 4);
    CHECK(lodUnitChunkWidth(4) == 8);
}

TEST_CASE("LOD 级数覆盖到目标半径") {
    CHECK(lodLevelCount(0, 8) == 0);
    CHECK(lodLevelCount(2, 0) == 0);
    CHECK(lodLevelCount(2, 2) == 1);
    CHECK(lodLevelCount(2, 8) == 2);
    CHECK(lodLevelCount(2, 16) == 3);
    CHECK(lodLevelCount(2, 32) == 4);
}

TEST_CASE("向下取整除法处理负坐标") {
    CHECK(lodFloorDiv(5, 2) == 2);
    CHECK(lodFloorDiv(-1, 2) == -1);
    CHECK(lodFloorDiv(-3, 2) == -2);
    CHECK(lodFloorDiv(-4, 2) == -2);
    CHECK(lodFloorDiv(-16, 16) == -1);
    CHECK(lodFloorDiv(15, 16) == 0);
}

TEST_CASE("需要的 LOD 单元不与原生区重叠且不重复") {
    const int render_distance = 2;
    const int lod_distance = 8;
    const auto wanted = lodWantedUnits(render_distance, lod_distance, 0, 0);
    CHECK_FALSE(wanted.empty());

    const int native_min = -render_distance;
    const int native_max = render_distance;
    std::set<std::tuple<int, int, int>> unique;

    for (const LodUnitKey& key : wanted) {
        const int width = lodUnitChunkWidth(key.level);
        const int min_cx = key.unit_x * width;
        const int max_cx = min_cx + width;
        const int min_cz = key.unit_z * width;
        const int max_cz = min_cz + width;
        const bool intersect_x = (min_cx <= native_max) && (max_cx > native_min);
        const bool intersect_z = (min_cz <= native_max) && (max_cz > native_min);
        const bool intersects = intersect_x && intersect_z;
        CHECK_FALSE(intersects);
        unique.insert({key.level, key.unit_x, key.unit_z});
    }
    CHECK(unique.size() == wanted.size());
}

TEST_CASE("外层 LOD 单元不会被内层环带重复覆盖") {
    const int render_distance = 1;
    const int lod_distance = 4;
    const auto wanted = lodWantedUnits(render_distance, lod_distance, 0, 0);
    for (const LodUnitKey& key : wanted) {
        if (key.level <= 1) {
            continue;
        }
        const int width = lodUnitChunkWidth(key.level);
        const int center = key.unit_x * width + width / 2;
        const int center_z = key.unit_z * width + width / 2;
        const int distance = std::max(std::abs(center), std::abs(center_z));
        // 旧实现：level>1 时 dist + width/2 <= 内层半径（rd*2^(level-1)）就跳过。
        const int inner = render_distance * (1 << (key.level - 1));
        CHECK_FALSE(distance + width / 2 <= inner);
    }
}

TEST_CASE("负坐标方向的 LOD 单元被正确枚举") {
    // 玩家在区块 (-41,-41)，原生区 [-42,-40]。第 2 级单元 (-22,-22) 覆盖区块
    // [-44,-42)，紧贴原生区外侧，必须出现在 wanted 里。
    const auto wanted = lodWantedUnits(1, 8, -41, -41);
    bool has_corner_unit = false;
    for (const LodUnitKey& key : wanted) {
        if (key.level == 2 && key.unit_x == -22 && key.unit_z == -22) {
            has_corner_unit = true;
        }
    }
    CHECK(has_corner_unit);

    // 且没有单元跨进原生区。
    for (const LodUnitKey& key : wanted) {
        const int width = lodUnitChunkWidth(key.level);
        const int min_cx = key.unit_x * width;
        const int max_cx = min_cx + width;
        const int min_cz = key.unit_z * width;
        const int max_cz = min_cz + width;
        const bool intersect_x = (min_cx <= -40) && (max_cx > -42);
        const bool intersect_z = (min_cz <= -40) && (max_cz > -42);
        const bool intersects = intersect_x && intersect_z;
        CHECK_FALSE(intersects);
    }
}
