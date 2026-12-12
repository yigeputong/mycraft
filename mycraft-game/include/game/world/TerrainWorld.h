/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

/**
 * # CategoryTerrainWorld
 *
 * 区块数据的持有者：按玩家位置补齐/丢弃区块，并按世界坐标查询方块。
 *
 * 与 `TerrainView` 的分工：**这个类只管数据**（哪些区块在、每块里是什么方块），
 * `TerrainView` 只管把这些区块变成 GPU 网格。碰撞、地形高度这类查询都在这里，
 * 所以玩家控制器不需要知道渲染的任何细节。
 */

#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "MyCraft/data.hpp"

#include "game/core/World.h"

namespace game::server {
class TerrainGenerator;
}

namespace game::world {

/**
 * 区块坐标折成的键。
 *
 * 世界坐标可能为负，先转成无符号再移位，避免依赖右移负数的实现定义行为。
 */
[[nodiscard]] constexpr std::uint64_t chunkKey(int chunk_x, int chunk_z) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(chunk_x)) << 32U) |
           static_cast<std::uint32_t>(chunk_z);
}

/** 从 `chunkKey` 的键里取回区块 x。渲染侧按距离裁剪时要拿键反查坐标。 */
[[nodiscard]] constexpr int chunkKeyX(std::uint64_t key) noexcept {
    // 先落到无符号 32 位再转有符号：直接转 int 在负坐标上是实现定义行为。
    return static_cast<int>(static_cast<std::int32_t>(static_cast<std::uint32_t>(key >> 32U)));
}

/** 从 `chunkKey` 的键里取回区块 z。 */
[[nodiscard]] constexpr int chunkKeyZ(std::uint64_t key) noexcept {
    return static_cast<int>(static_cast<std::int32_t>(static_cast<std::uint32_t>(key & 0xFFFFFFFFU)));
}

/** 世界坐标 → 区块坐标（向下取整）。 */
[[nodiscard]] constexpr int worldToChunk(int world_coord, int chunk_size) noexcept {
    return (world_coord >= 0) ? (world_coord / chunk_size)
                              : (((world_coord - (chunk_size - 1)) / chunk_size));
}

/** 一块区块在内存里的样子。 */
struct ChunkEntry {
    Chunk data;
};

/**
 * 一世界区块。
 *
 * 生命周期：`initialize()` 之后才能用；析构前不需要额外清理（都是值类型）。
 */
class TerrainWorld {
public:
    TerrainWorld() = default;
    ~TerrainWorld();

    TerrainWorld(const TerrainWorld&) = delete;
    TerrainWorld& operator=(const TerrainWorld&) = delete;

    /**
     * 准备生成器。
     *
     * \param data 方块数据，必须比 TerrainWorld 活得久。
     * \param seed 世界种子。
     * \returns 是否成功（方块数据不完整时失败）。
     */
    bool initialize(const mc::GameData& data, std::uint32_t seed);

    /**
     * 丢弃全部区块并清空生成器。
     *
     * 换世界时必须调用：区块键只由区块坐标决定，不换生成器的话新种子会往旧键里
     * 塞新地形；渲染侧也还按旧键缓存着旧网格。调用之后要重新 `initialize()`。
     */
    void reset();

    /**
     * 保证以 (center_x, center_z) 为中心、半径 radius 的方形区块区域存在。
     *
     * 只补缺的，已存在的区块不会被重新生成。半径之外的不动——丢区块是
     * `trim()` 的事，两件事分开做才能"先补好新的、再扔掉旧的"，避免相邻区块
     * 在重建网格的瞬间读到空洞。
     *
     * \param center_x 中心区块 x。
     * \param center_z 中心区块 z。
     * \param radius 半径（0 = 只保证中心那一块）。
     */
    void ensureAround(int center_x, int center_z, int radius);

    /**
     * 开关后台生成。
     *
     * 打开之后 `ensureAround()` 只排队、不阻塞，生成的区块进 `pumpGeneration()`
     * 才并入世界（套用覆盖层、算光照、接边界光）。生成器全是 const 查询，没有
     * 可变缓存，所以可以在工作线程上跑；区块表和光照仍然只在主线程改。
     *
     * 测试与启动阶段保持同步模式（默认关闭），这样 `ensureAround()` 返回时区块
     * 一定在——自测、截图、`--verify-light` 都依赖这个语义。
     */
    void setAsyncGeneration(bool enabled);

    [[nodiscard]] bool asyncGeneration() const noexcept { return m_async; }

    /**
     * 主线程调用：把后台生成完的区块并入世界。
     *
     * 玩家已经走远、不再需要的区块会被丢弃。返回本次并入了多少块。
     */
    std::size_t pumpGeneration(std::size_t max_chunks = 2);

    /** \returns 还在排队或正在生成的区块数（调试/测试用）。 */
    [[nodiscard]] std::size_t pendingGeneration() const;

    /**
     * 丢掉超出半径的区块。
     *
     * \param center_x 中心区块 x。
     * \param center_z 中心区块 z。
     * \param keep_radius 保留半径；超出这个方形区域的区块会被删除。
     * \returns 被删除区块的键，调用方据此释放 GPU 资源。
     */
    std::vector<std::uint64_t> trim(int center_x, int center_z, int keep_radius);

    /**
     * 按世界坐标读方块。
     *
     * \param world_x 世界 x。
     * \param world_y 世界 y（0..CHUNK_SIZE_Y-1）。
     * \param world_z 世界 z。
     * \returns 方块 id；区块未加载或 y 越界时返回 `mc::AIR_ID`。
     */
    [[nodiscard]] mc::BlockId blockAt(int world_x, int world_y, int world_z) const;

    /**
     * 这个位置能不能站人。
     *
     * 未加载的区块算空气——玩家走到已加载范围外会掉下去，所以流式半径
     * 必须留得比可视半径大。
     *
     * \returns true = 实心。
     */
    [[nodiscard]] bool isSolid(int world_x, int world_y, int world_z) const;

    /**
     * 这一列最高实心方块的 y；整列都空时返回 -1。
     *
     * \param world_x 世界 x。
     * \param world_z 世界 z。
     */
    [[nodiscard]] int surfaceY(int world_x, int world_z) const;

    /**
     * 写入一个方块，并把受影响的区块标记为需要重建网格。
     *
     * 改动落在区块边界上时，相邻区块的网格也要重建——边界面是否剔除取决于邻居，
     * 只重建自己那一块会留下一条"看得见的缝"。
     *
     * \param world_x 世界 x。
     * \param world_y 世界 y（0..CHUNK_SIZE_Y-1）。
     * \param world_z 世界 z。
     * \param id 新方块；`mc::AIR_ID` 表示挖掉。
     * \returns 是否真的改动了（区块未加载、y 越界或值没变都返回 false）。
     */
    bool setBlock(int world_x, int world_y, int world_z, mc::BlockId id);

    /**
     * 一个被玩家改过的方块，是生成器之上的"覆盖层"。
     *
     * 区块数据本身不落盘：重新打开世界时按种子重生成，再把这些覆盖按坐标写回去。
     * 这样世界文件只随玩家的真实改动增长，而不是随走过的区块增长。
     */
    struct BlockEdit {
        int x = 0;
        int y = 0;
        int z = 0;
        mc::BlockId id = mc::AIR_ID;
    };

    /**
     * 用存档里的覆盖层替换当前的改动表。
     *
     * 换世界时应当先 `reset()`（它会把改动表一起清空），再调用这里。条目只会在
     * 区块生成时生效，所以必须在 `ensureAround()` 之前调用。
     *
     * \param edits 覆盖表；y 越界或方块 id 不在数据里的条目会被丢掉。
     */
    void setEdits(const std::vector<BlockEdit>& edits);

    /** 清空改动表（`reset()` 也会调用它）。 */
    void clearEdits() noexcept;

    /** \returns 当前覆盖层，按记录顺序排列。 */
    [[nodiscard]] const std::vector<BlockEdit>& edits() const noexcept { return m_edits; }

    /**
     * 改动计数：每次成功的 `setBlock` 都加一（同一格重复改只增加计数，不增加条目）。
     * 存档层靠它判断"自上次落盘以来有没有变化"。
     */
    [[nodiscard]] std::uint64_t revision() const noexcept { return m_edit_revision; }

    /**
     * 自上次 `clearDirty()` 以来被改动过的区块键。
     *
     * 渲染层按这个列表重建网格；列表可能包含未加载的区块键（边界相邻块刚被
     * trim 掉），调用方自己判断在不在。
     */
    [[nodiscard]] const std::vector<std::uint64_t>& dirtyChunks() const noexcept { return m_dirty; }

    /** 清空脏列表，渲染层重建完网格之后调。 */
    void clearDirty() noexcept { m_dirty.clear(); }

    /** \returns 已加载的区块表（键见 `chunkKey`）。 */
    /**
     * 按世界坐标取天光等级（0..15）。
     *
     * 区块未加载时返回 15：未加载的地方在视野外，但网格化时相邻区块的边界会读到
     * 这里，返回 0 会在接缝处拉出一条黑影。
     */
    [[nodiscard]] int skyAt(int world_x, int world_y, int world_z) const;

    /** 按世界坐标取方块光等级（0..15）。未加载区块返回 0。 */
    [[nodiscard]] int blockLightAt(int world_x, int world_y, int world_z) const;

    /**
     * 重算一块区块的天光。
     *
     * 先列扫描定下"上方 15、下方 0"，再从 15/0 的交界向内做一次衰减传播。新区块
     * 生成之后调用一次——之后挖放方块都走增量路径，不再整块重算。
     *
     * \param chunk 目标区块，就地修改 `sky` 数组。
     */
    void rebuildSkyLight(Chunk& chunk) const;

    /**
     * 重算一块区块的方块光。
     *
     * 从数据里 luminance > 0 的方块出发做 BFS，每跨一格减 1。结果写进 chunk.block
     * 的 r 通道（三通道暂时只用一档）。新区块生成之后调用一次。
     *
     * \param chunk 目标区块。
     */
    void rebuildBlockLight(Chunk& chunk) const;

    [[nodiscard]] const std::unordered_map<std::uint64_t, Chunk>& chunks() const noexcept {
        return m_chunks;
    }

    /** \returns 方块数据（网格化时要用）。 */
    [[nodiscard]] const mc::GameData& data() const noexcept { return *m_data; }

    /** \returns 是否准备好。 */
    [[nodiscard]] bool ready() const noexcept { return m_generator != nullptr; }

    /**
     * 调试用：把当前光照和"从方块数据全量重算"的结果比一遍。
     *
     * 重算按 MC 的语义做全局 BFS（跨区块），不动方块数据，比较完把光照恢复原样。
     * \param mismatches 非空时收集不一致格子的坐标与两侧光照值（最多 32 个）。
     * \returns 不一致的格子数（0 = 增量结果和重算一致）。
     */
    struct LightMismatch {
        int x = 0;
        int y = 0;
        int z = 0;
        // 快照 = 运行中的增量光照；参考 = 从方块数据全量重算的结果。
        int snapshot_sky = 0;
        int reference_sky = 0;
        int snapshot_block = 0;
        int reference_block = 0;
    };
    std::size_t verifyLight(std::vector<LightMismatch>* mismatches = nullptr);

    /** 调试用：最近一次 setBlock 的光照增量统计（仅供 --light-stress 打印）。 */
    [[nodiscard]] const std::string& lastLightChange() const noexcept { return m_last_light_change; }

private:
    /** 一次查找同时拿到区块指针、块内下标和区块键，BFS 里省掉重复查表。 */
    struct CellRef {
        Chunk* chunk = nullptr;
        int index = 0;
        std::uint64_t key = 0;
    };

    /** 传播队列里的一格；`level == 0` 是"拉取"标记，表示取最亮邻居减一。 */
    struct LightCell {
        int x = 0;
        int y = 0;
        int z = 0;
        int level = 0;
    };

    [[nodiscard]] CellRef cellRef(int world_x, int world_y, int world_z);
    [[nodiscard]] bool isLightBlocking(mc::BlockId id) const;
    [[nodiscard]] int luminanceOf(mc::BlockId id) const;

    /**
     * 这一列最上面那个遮光方块之上的第一格；整列透光返回 0。
     *
     * 这一格及以上的单元格都直通天顶，天光恒为 15（MC 的 lowestSourceY）。
     */
    [[nodiscard]] int skyLowestSourceY(int world_x, int world_z) const;

    void propagateSkyAdd(std::deque<LightCell>& add, std::unordered_set<std::uint64_t>& touched);
    void propagateSkyRemove(std::deque<LightCell>& remove, std::deque<LightCell>& add,
                            std::unordered_set<std::uint64_t>& touched);
    void propagateBlockAdd(std::deque<LightCell>& add, std::unordered_set<std::uint64_t>& touched);
    void propagateBlockRemove(std::deque<LightCell>& remove, std::deque<LightCell>& add,
                              std::unordered_set<std::uint64_t>& touched);

    /**
     * 新区块生成后，把光从四周边界推进已加载的邻居，也把邻居的光接进来。
     *
     * 块内已经有本地 BFS 的结果，这里只处理跨块那一层，避免每次生成区块都全局重算。
     */
    void propagateChunkBorders(Chunk& chunk);

    /**
     * 挖/放方块后的增量光照更新。
     *
     * \param old_low 改动前这一列的天光光源起点（`skyLowestSourceY`）。
     * \param new_low 改动后的光源起点。
     */
    void updateLightOnBlockChange(int world_x, int world_y, int world_z, mc::BlockId old_id,
                                  mc::BlockId new_id, int old_low, int new_low);

    void markDirty(int chunk_x, int chunk_z);

    /** 把一格改动记进覆盖层；同一坐标覆盖旧值，覆盖层不会因为反复挖放无限膨胀。 */
    void recordEdit(int world_x, int world_y, int world_z, mc::BlockId id);

    /** 生成区块之后、算光照之前，把这个区块的覆盖层写回去。 */
    void applyEdits(Chunk& chunk, int chunk_x, int chunk_z) const;

    /** 覆盖层的去重键：x/z 各 21 位、y 16 位；世界坐标远超这个范围才会撞。 */
    [[nodiscard]] static std::uint64_t editSlotKey(int world_x, int world_y, int world_z) noexcept;

    /** 后台生成请求（只有坐标，生成器是 const 的）。 */
    struct GenRequest {
        int chunk_x = 0;
        int chunk_z = 0;
    };

    void startWorker();
    void stopWorker();
    void workerLoop();
    /** 主线程：把一块生成好的区块补齐覆盖层/光照/边界光后并入。 */
    void mergeGeneratedChunk(Chunk chunk);

    std::string m_last_light_change;

    // ===== 后台生成 =====
    std::thread m_worker;
    mutable std::mutex m_worker_mutex;
    std::condition_variable m_worker_cv;
    std::deque<GenRequest> m_gen_queue;
    std::deque<Chunk> m_gen_ready;
    // 已排队/在生成的区块键（保证同一块只生成一次）。
    std::unordered_set<std::uint64_t> m_requested;
    // 最近一次 ensureAround 想要的区块键；pump 时据此丢弃走远的结果。
    std::unordered_set<std::uint64_t> m_wanted;
    bool m_worker_stop = false;
    bool m_async = false;
    bool m_worker_running = false;

    const mc::GameData* m_data = nullptr;
    std::unique_ptr<server::TerrainGenerator> m_generator;
    std::unordered_map<std::uint64_t, Chunk> m_chunks;
    std::vector<std::uint64_t> m_dirty;
    std::vector<BlockEdit> m_edits;
    // 位置 → m_edits 下标；重复改同一格时原地覆盖。
    std::unordered_map<std::uint64_t, std::size_t> m_edit_slots;
    // 区块键 → 该区块的覆盖下标；生成区块时只取自己那几条。
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> m_edits_by_chunk;
    std::uint64_t m_edit_revision = 0;
};

}  // namespace game::world
