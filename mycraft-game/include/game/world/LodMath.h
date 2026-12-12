#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace game::world {

/**
 * 远景 LOD 的纯几何规划。
 *
 * 移植自旧客户端 `LodManager`（game/client/LODManager.cpp），只保留"哪些单元要
 * 画、每级单元多大"这部分，不碰生成与渲染，方便单测。
 *
 * 术语：
 *  - 单元（unit）是 LOD 网格的最小块，固定 8×8 个采样格；
 *  - 第 L 级的采样步长是 2^L 格（方块），所以单元宽度 = 8*2^L/16 个区块；
 *  - 原生区（地形全精度网格）半径 = render_distance 个区块，LOD 从外圈开始补，
 *    第 L 级的环带是 [render_distance*2^(L-1), render_distance*2^L)，上限
 *    lod_distance。
 */

/** 每个 LOD 单元覆盖的格子数（旧实现 kLodUnitSize = 8）。 */
inline constexpr int kLodUnitCells = 8;

/** 旧实现的水平面高度：预测为海洋时单元顶面固定在这个高度 +0.9。 */
inline constexpr int kLodSeaLevel = 64;

/** 第 level 级的采样步长（格）；level 从 1 开始。 */
[[nodiscard]] inline constexpr int lodSampleStep(int level) { return 1 << std::max(level, 1); }

/** 第 level 级的单元宽度（区块）。level=1 时是 1 个区块，之后每级翻倍。 */
[[nodiscard]] inline constexpr int lodUnitChunkWidth(int level) {
    return (kLodUnitCells * lodSampleStep(level)) / 16;
}

/**
 * 覆盖到 lod_distance 需要的 LOD 级数。
 *
 * 旧实现这里假设 render_distance > 0，0 会死循环；这里显式返回 0。
 */
[[nodiscard]] inline int lodLevelCount(int render_distance, int lod_distance) {
    if (render_distance <= 0 || lod_distance <= 0) {
        return 0;
    }
    int levels = 1;
    while ((render_distance * (1 << levels)) < lod_distance) {
        ++levels;
    }
    return levels;
}

/**
 * 向下取整的整数除法。
 *
 * 旧实现对负坐标用 `/`（向零截断），环带在负方向会漏格；这里统一向下取整。
 */
[[nodiscard]] inline int lodFloorDiv(int value, int divisor) {
    const int quotient = value / divisor;
    const int remainder = value % divisor;
    return (remainder != 0 && ((remainder < 0) != (divisor < 0))) ? quotient - 1 : quotient;
}

/** 一个 LOD 单元的键。 */
struct LodUnitKey {
    int level = 0;
    int unit_x = 0;
    int unit_z = 0;

    friend bool operator==(const LodUnitKey& a, const LodUnitKey& b) noexcept {
        return a.level == b.level && a.unit_x == b.unit_x && a.unit_z == b.unit_z;
    }
};

/**
 * 第 level 级环带的区块半径：outer 是该级的外边界（最多 lod_distance），
 * inner 是上一级的外边界，用于判断"这个单元已经被内层覆盖"。
 */
inline void lodRingChunks(int render_distance, int lod_distance, int level, int& inner, int& outer) {
    inner = std::min(render_distance * (1 << std::max(level - 1, 0)), lod_distance);
    outer = std::min(render_distance * (1 << std::max(level, 1)), lod_distance);
}

/**
 * 列出当前相机下所有需要的 LOD 单元。
 *
 * 与旧 `LodManager::Update` 的裁剪规则一致：
 *  1. 与原生区有交集的单元不要（否则两层网格重叠、z-fighting）；
 *  2. 第 2 级及以上，完全落在内层环带里的单元不要；
 *  3. 其余按级遍历，直到某级外边界到达 lod_distance。
 */
[[nodiscard]] inline std::vector<LodUnitKey> lodWantedUnits(int render_distance, int lod_distance,
                                                           int player_chunk_x, int player_chunk_z) {
    std::vector<LodUnitKey> wanted;
    const int levels = lodLevelCount(render_distance, lod_distance);
    if (levels == 0) {
        return wanted;
    }

    const int native_min_x = player_chunk_x - render_distance;
    const int native_max_x = player_chunk_x + render_distance;
    const int native_min_z = player_chunk_z - render_distance;
    const int native_max_z = player_chunk_z + render_distance;

    for (int level = 1; level <= levels; ++level) {
        const int width = lodUnitChunkWidth(level);
        int inner = 0;
        int outer = 0;
        lodRingChunks(render_distance, lod_distance, level, inner, outer);

        const int min_unit_x = lodFloorDiv(player_chunk_x - outer, width) - 1;
        const int max_unit_x = lodFloorDiv(player_chunk_x + outer, width) + 1;
        const int min_unit_z = lodFloorDiv(player_chunk_z - outer, width) - 1;
        const int max_unit_z = lodFloorDiv(player_chunk_z + outer, width) + 1;

        for (int unit_x = min_unit_x; unit_x <= max_unit_x; ++unit_x) {
            for (int unit_z = min_unit_z; unit_z <= max_unit_z; ++unit_z) {
                const int min_cx = unit_x * width;
                const int max_cx = min_cx + width;
                const int min_cz = unit_z * width;
                const int max_cz = min_cz + width;

                const bool intersect_x = (min_cx <= native_max_x) && (max_cx > native_min_x);
                const bool intersect_z = (min_cz <= native_max_z) && (max_cz > native_min_z);
                if (intersect_x && intersect_z) {
                    continue;  // 规则 1：原生区已经画了
                }

                const int center_cx = unit_x * width + width / 2;
                const int center_cz = unit_z * width + width / 2;
                const int distance = std::max(std::abs(center_cx - player_chunk_x),
                                              std::abs(center_cz - player_chunk_z));

                if (level > 1 && distance + width / 2 <= inner) {
                    continue;  // 规则 2：被内层环带盖住
                }

                wanted.push_back(LodUnitKey{level, unit_x, unit_z});
            }
        }

        if (outer >= lod_distance) {
            break;
        }
    }
    return wanted;
}

}  // namespace game::world
