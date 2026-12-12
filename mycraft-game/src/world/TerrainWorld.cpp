/*
  Mycraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include "game/world/TerrainWorld.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <queue>
#include <unordered_set>
#include <vector>

#include <MyCraft/core.hpp>

#include "game/server/WorldGenerator.h"

namespace game::world {

namespace {

const Logger log{"terrain"};

constexpr std::array<std::array<int, 3>, 6> kNeighbours{{
    {{1, 0, 0}}, {{-1, 0, 0}}, {{0, 1, 0}}, {{0, -1, 0}}, {{0, 0, 1}}, {{0, 0, -1}},
}};

}  // namespace

TerrainWorld::~TerrainWorld() {
    stopWorker();
}

bool TerrainWorld::initialize(const mc::GameData& data, std::uint32_t seed) {
    m_data = &data;
    m_generator = std::make_unique<server::TerrainGenerator>(seed, data);
    if (!m_generator->IsDataValid()) {
        log.error("地形生成器报告方块数据不完整");
        return false;
    }
    return true;
}

void TerrainWorld::reset() {
    // 后台线程可能在用生成器/数据，先停掉再清。
    stopWorker();
    m_async = false;
    // 换世界：区块键只由坐标决定，旧数据不清掉就会和新种子混在一起。
    m_chunks.clear();
    m_dirty.clear();
    // 覆盖层也属于旧世界，不清掉会把旧世界的挖放带到新世界里。
    clearEdits();
    m_edit_revision = 0;
    m_generator.reset();
    m_data = nullptr;
}

void TerrainWorld::ensureAround(int center_x, int center_z, int radius) {
    if (m_generator == nullptr) {
        return;
    }
    if (m_async) {
        std::lock_guard lock(m_worker_mutex);
        m_wanted.clear();
        for (int chunk_z = center_z - radius; chunk_z <= center_z + radius; ++chunk_z) {
            for (int chunk_x = center_x - radius; chunk_x <= center_x + radius; ++chunk_x) {
                const std::uint64_t key = chunkKey(chunk_x, chunk_z);
                if (m_chunks.contains(key)) {
                    continue;
                }
                m_wanted.insert(key);
                if (!m_requested.insert(key).second) {
                    continue;  // 已经在排队或在生成。
                }
                m_gen_queue.push_back(GenRequest{chunk_x, chunk_z});
            }
        }
        m_worker_cv.notify_one();
        return;
    }
    for (int chunk_z = center_z - radius; chunk_z <= center_z + radius; ++chunk_z) {
        for (int chunk_x = center_x - radius; chunk_x <= center_x + radius; ++chunk_x) {
            const std::uint64_t key = chunkKey(chunk_x, chunk_z);
            if (m_chunks.contains(key)) {
                continue;
            }
            Chunk generated = m_generator->GenerateChunk(chunk_x, chunk_z);
            // 先生成、再盖覆盖层、最后算光：被挖开的洞穴要按挖开后的形状算天光，
            // 被填上的洞也不会再从上面漏光。
            applyEdits(generated, chunk_x, chunk_z);
            rebuildSkyLight(generated);
            rebuildBlockLight(generated);
            const auto [it, inserted] = m_chunks.emplace(key, std::move(generated));
            if (inserted) {
                // 邻居可能已经加载了：跨块那几格的光要接上，否则区块边界会有一条硬边。
                propagateChunkBorders(it->second);
            }
        }
    }
}

void TerrainWorld::setAsyncGeneration(bool enabled) {
    if (m_async == enabled) {
        return;
    }
    m_async = enabled;
    if (enabled) {
        if (m_generator != nullptr) {
            startWorker();
        }
    } else {
        stopWorker();
    }
}

void TerrainWorld::startWorker() {
    if (m_worker_running) {
        return;
    }
    {
        std::lock_guard lock(m_worker_mutex);
        m_worker_stop = false;
    }
    m_worker = std::thread([this] { workerLoop(); });
    m_worker_running = true;
}

void TerrainWorld::stopWorker() {
    if (!m_worker_running) {
        return;
    }
    {
        std::lock_guard lock(m_worker_mutex);
        m_worker_stop = true;
    }
    m_worker_cv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
    m_worker_running = false;
    std::lock_guard lock(m_worker_mutex);
    m_gen_queue.clear();
    m_gen_ready.clear();
    m_requested.clear();
    m_wanted.clear();
}

void TerrainWorld::workerLoop() {
    for (;;) {
        GenRequest request;
        {
            std::unique_lock lock(m_worker_mutex);
            m_worker_cv.wait(lock, [this] { return m_worker_stop || !m_gen_queue.empty(); });
            if (m_worker_stop) {
                return;
            }
            request = m_gen_queue.front();
            m_gen_queue.pop_front();
        }
        // 生成器全是 const 查询、没有可变缓存：工作线程只读它，主线程只改区块表。
        Chunk chunk = m_generator->GenerateChunk(request.chunk_x, request.chunk_z);
        {
            std::lock_guard lock(m_worker_mutex);
            m_gen_ready.push_back(std::move(chunk));
        }
    }
}

std::size_t TerrainWorld::pumpGeneration(std::size_t max_chunks) {
    if (!m_async) {
        return 0;
    }
    // 每帧最多并入 max_chunks 块：一次并入要算光照、接边界光、标记脏区块，
    // 一口气合几十块会在跑图时掉一帧。剩下的留在队里，下一帧继续。
    std::vector<Chunk> ready;
    {
        std::lock_guard lock(m_worker_mutex);
        while (!m_gen_ready.empty() && ready.size() < max_chunks) {
            ready.push_back(std::move(m_gen_ready.front()));
            m_gen_ready.pop_front();
        }
    }
    std::size_t merged = 0;
    for (Chunk& chunk : ready) {
        const std::uint64_t key = chunkKey(chunk.chunk_x, chunk.chunk_z);
        {
            std::lock_guard lock(m_worker_mutex);
            m_requested.erase(key);
        }
        if (!m_wanted.contains(key) || m_chunks.contains(key)) {
            continue;  // 玩家走远了，或已经被同步路径补上。
        }
        mergeGeneratedChunk(std::move(chunk));
        ++merged;
    }
    return merged;
}

void TerrainWorld::mergeGeneratedChunk(Chunk&& chunk) {
    const int chunk_x = chunk.chunk_x;
    const int chunk_z = chunk.chunk_z;
    const std::uint64_t key = chunkKey(chunk_x, chunk_z);
    applyEdits(chunk, chunk_x, chunk_z);
    rebuildSkyLight(chunk);
    rebuildBlockLight(chunk);
    const auto [it, inserted] = m_chunks.emplace(key, std::move(chunk));
    if (inserted) {
        propagateChunkBorders(it->second);
    }
}

std::size_t TerrainWorld::pendingGeneration() const {
    if (!m_async) {
        return 0;
    }
    std::lock_guard lock(m_worker_mutex);
    return m_gen_queue.size() + m_gen_ready.size();
}

void TerrainWorld::rebuildSkyLight(Chunk& chunk) const {
    if (m_data == nullptr) {
        return;
    }
    chunk.sky.fill(0);

    const auto opaque_at = [&](int lx, int ly, int lz) {
        const mc::BlockId id = chunk.blocks[ChunkIndex(lx, ly, lz)];
        return id != mc::AIR_ID && m_data->Get(id).render.isOpaque;
    };

    // 第一遍：列扫描。从顶往下，遇到第一个不透明方块之前全是 15（直通天顶），
    // 之后留 0 等第二遍扩散。
    std::queue<int> frontier;
    for (int lz = 0; lz < CHUNK_SIZE_Z; ++lz) {
        for (int lx = 0; lx < CHUNK_SIZE_X; ++lx) {
            for (int ly = CHUNK_SIZE_Y - 1; ly >= 0; --ly) {
                if (opaque_at(lx, ly, lz)) {
                    break;
                }
                const int index = ChunkIndex(lx, ly, lz);
                chunk.sky[index] = 15;
                frontier.push(index);
            }
        }
    }

    // 第二遍：从这些 15 出发向内衰减。竖直方向满 15 是"直射"，横向每走一步减 1，
    // 所以洞口会有一段渐暗的过渡，而不是一刀切成黑。
    while (!frontier.empty()) {
        const int index = frontier.front();
        frontier.pop();
        const int level = chunk.sky[index];
        if (level <= 1) {
            continue;
        }
        const int ly = index / (CHUNK_SIZE_X * CHUNK_SIZE_Z);
        const int rest = index % (CHUNK_SIZE_X * CHUNK_SIZE_Z);
        const int lz = rest / CHUNK_SIZE_X;
        const int lx = rest % CHUNK_SIZE_X;

        for (const std::array<int, 3>& offset : kNeighbours) {
            const int nx = lx + offset[0];
            const int ny = ly + offset[1];
            const int nz = lz + offset[2];
            if (nx < 0 || nx >= CHUNK_SIZE_X || ny < 0 || ny >= CHUNK_SIZE_Y || nz < 0 ||
                nz >= CHUNK_SIZE_Z) {
                continue;
            }
            const int next = ChunkIndex(nx, ny, nz);
            const int spread = level - 1;
            if (spread > chunk.sky[next]) {
                chunk.sky[next] = static_cast<std::uint8_t>(spread);
                frontier.push(next);
            }
        }
    }
}

void TerrainWorld::rebuildBlockLight(Chunk& chunk) const {
    if (m_data == nullptr) {
        return;
    }
    for (LightRGB& cell : chunk.block) {
        cell = LightRGB{};
    }

    std::queue<int> frontier;
    for (int ly = 0; ly < CHUNK_SIZE_Y; ++ly) {
        for (int lz = 0; lz < CHUNK_SIZE_Z; ++lz) {
            for (int lx = 0; lx < CHUNK_SIZE_X; ++lx) {
                const mc::BlockId id = chunk.blocks[ChunkIndex(lx, ly, lz)];
                if (id == mc::AIR_ID) {
                    continue;
                }
                const int emission = m_data->Get(id).render.luminance;
                if (emission <= 0) {
                    continue;
                }
                const int index = ChunkIndex(lx, ly, lz);
                chunk.block[index].r = static_cast<std::uint8_t>(emission);
                frontier.push(index);
            }
        }
    }

    while (!frontier.empty()) {
        const int index = frontier.front();
        frontier.pop();
        const int level = chunk.block[index].r;
        if (level <= 1) {
            continue;
        }
        const int ly = index / (CHUNK_SIZE_X * CHUNK_SIZE_Z);
        const int rest = index % (CHUNK_SIZE_X * CHUNK_SIZE_Z);
        const int lz = rest / CHUNK_SIZE_X;
        const int lx = rest % CHUNK_SIZE_X;

        for (const std::array<int, 3>& offset : kNeighbours) {
            const int nx = lx + offset[0];
            const int ny = ly + offset[1];
            const int nz = lz + offset[2];
            if (nx < 0 || nx >= CHUNK_SIZE_X || ny < 0 || ny >= CHUNK_SIZE_Y || nz < 0 ||
                nz >= CHUNK_SIZE_Z) {
                continue;
            }
            const int next = ChunkIndex(nx, ny, nz);
            const mc::BlockId neighbour = chunk.blocks[next];
            if (neighbour != mc::AIR_ID && m_data->Get(neighbour).render.isOpaque) {
                continue;
            }
            const int spread = level - 1;
            if (spread > chunk.block[next].r) {
                chunk.block[next].r = static_cast<std::uint8_t>(spread);
                frontier.push(next);
            }
        }
    }
}

TerrainWorld::CellRef TerrainWorld::cellRef(int world_x, int world_y, int world_z) {
    if (world_y < 0 || world_y >= CHUNK_SIZE_Y) {
        return {};
    }
    const int chunk_x = worldToChunk(world_x, CHUNK_SIZE_X);
    const int chunk_z = worldToChunk(world_z, CHUNK_SIZE_Z);
    const auto it = m_chunks.find(chunkKey(chunk_x, chunk_z));
    if (it == m_chunks.end()) {
        return {};
    }
    const int local_x = world_x - chunk_x * CHUNK_SIZE_X;
    const int local_z = world_z - chunk_z * CHUNK_SIZE_Z;
    return CellRef{&it->second, ChunkIndex(local_x, world_y, local_z), it->first};
}

bool TerrainWorld::isLightBlocking(mc::BlockId id) const {
    return id != mc::AIR_ID && m_data->Get(id).render.isOpaque;
}

int TerrainWorld::luminanceOf(mc::BlockId id) const {
    if (id == mc::AIR_ID) {
        return 0;
    }
    return m_data->Get(id).render.luminance;
}

int TerrainWorld::skyLowestSourceY(int world_x, int world_z) const {
    for (int y = CHUNK_SIZE_Y - 1; y >= 0; --y) {
        if (isLightBlocking(blockAt(world_x, y, world_z))) {
            return y + 1;
        }
    }
    return 0;
}

void TerrainWorld::propagateSkyAdd(std::deque<LightCell>& add,
                                   std::unordered_set<std::uint64_t>& touched) {
    while (!add.empty()) {
        const LightCell cell = add.front();
        add.pop_front();
        const CellRef self = cellRef(cell.x, cell.y, cell.z);
        if (self.chunk == nullptr) {
            continue;
        }

        if (cell.level == 0) {
            // 拉取模式：这一格本身没有光源，取最亮邻居减一。
            int best = 0;
            for (const std::array<int, 3>& offset : kNeighbours) {
                const CellRef nb = cellRef(cell.x + offset[0], cell.y + offset[1], cell.z + offset[2]);
                if (nb.chunk == nullptr) {
                    continue;
                }
                best = std::max(best, static_cast<int>(nb.chunk->sky[nb.index]));
            }
            const int current = static_cast<int>(self.chunk->sky[self.index]);
            if (best >= 2 && best - 1 > current) {
                const int next = best - 1;
                self.chunk->sky[self.index] = static_cast<std::uint8_t>(next);
                touched.insert(self.key);
                add.push_back(LightCell{cell.x, cell.y, cell.z, next});
            }
            continue;
        }

        if (static_cast<int>(self.chunk->sky[self.index]) > cell.level) {
            continue;
        }
        for (const std::array<int, 3>& offset : kNeighbours) {
            const CellRef nb = cellRef(cell.x + offset[0], cell.y + offset[1], cell.z + offset[2]);
            if (nb.chunk == nullptr) {
                continue;
            }
            const int next = cell.level - 1;
            if (next <= static_cast<int>(nb.chunk->sky[nb.index])) {
                continue;
            }
            nb.chunk->sky[nb.index] = static_cast<std::uint8_t>(next);
            touched.insert(nb.key);
            add.push_back(LightCell{cell.x + offset[0], cell.y + offset[1], cell.z + offset[2], next});
        }
    }
}

void TerrainWorld::propagateSkyRemove(std::deque<LightCell>& remove, std::deque<LightCell>& add,
                                      std::unordered_set<std::uint64_t>& touched) {
    while (!remove.empty()) {
        const LightCell cell = remove.front();
        remove.pop_front();
        if (cell.level <= 0) {
            continue;
        }
        for (const std::array<int, 3>& offset : kNeighbours) {
            const CellRef nb = cellRef(cell.x + offset[0], cell.y + offset[1], cell.z + offset[2]);
            if (nb.chunk == nullptr) {
                continue;
            }
            const int level = static_cast<int>(nb.chunk->sky[nb.index]);
            if (level == 0) {
                continue;
            }
            if (level <= cell.level - 1) {
                // 邻居只可能由被移除的这一格照亮，跟着撤。
                nb.chunk->sky[nb.index] = 0;
                touched.insert(nb.key);
                remove.push_back(LightCell{cell.x + offset[0], cell.y + offset[1], cell.z + offset[2], level});
            } else {
                // 邻居另有光源，重新从它往下扩散。
                add.push_back(LightCell{cell.x + offset[0], cell.y + offset[1], cell.z + offset[2], level});
            }
        }
    }
}

void TerrainWorld::propagateBlockAdd(std::deque<LightCell>& add,
                                     std::unordered_set<std::uint64_t>& touched) {
    while (!add.empty()) {
        const LightCell cell = add.front();
        add.pop_front();
        const CellRef self = cellRef(cell.x, cell.y, cell.z);
        if (self.chunk == nullptr) {
            continue;
        }

        if (cell.level == 0) {
            int best = 0;
            for (const std::array<int, 3>& offset : kNeighbours) {
                const CellRef nb = cellRef(cell.x + offset[0], cell.y + offset[1], cell.z + offset[2]);
                if (nb.chunk == nullptr) {
                    continue;
                }
                best = std::max(best, static_cast<int>(nb.chunk->block[nb.index].r));
            }
            const int current = static_cast<int>(self.chunk->block[self.index].r);
            if (best >= 2 && best - 1 > current && !isLightBlocking(self.chunk->blocks[self.index])) {
                const int next = best - 1;
                self.chunk->block[self.index].r = static_cast<std::uint8_t>(next);
                touched.insert(self.key);
                add.push_back(LightCell{cell.x, cell.y, cell.z, next});
            }
            continue;
        }

        if (static_cast<int>(self.chunk->block[self.index].r) > cell.level) {
            continue;
        }
        for (const std::array<int, 3>& offset : kNeighbours) {
            const CellRef nb = cellRef(cell.x + offset[0], cell.y + offset[1], cell.z + offset[2]);
            if (nb.chunk == nullptr) {
                continue;
            }
            // 不透明方块不接收方块光（光源自己那格是直接写进去的）。
            if (isLightBlocking(nb.chunk->blocks[nb.index])) {
                continue;
            }
            const int next = cell.level - 1;
            if (next <= static_cast<int>(nb.chunk->block[nb.index].r)) {
                continue;
            }
            nb.chunk->block[nb.index].r = static_cast<std::uint8_t>(next);
            touched.insert(nb.key);
            add.push_back(LightCell{cell.x + offset[0], cell.y + offset[1], cell.z + offset[2], next});
        }
    }
}

void TerrainWorld::propagateBlockRemove(std::deque<LightCell>& remove, std::deque<LightCell>& add,
                                        std::unordered_set<std::uint64_t>& touched) {
    while (!remove.empty()) {
        const LightCell cell = remove.front();
        remove.pop_front();
        if (cell.level <= 0) {
            continue;
        }
        for (const std::array<int, 3>& offset : kNeighbours) {
            const CellRef nb = cellRef(cell.x + offset[0], cell.y + offset[1], cell.z + offset[2]);
            if (nb.chunk == nullptr) {
                continue;
            }
            const int level = static_cast<int>(nb.chunk->block[nb.index].r);
            if (level == 0) {
                continue;
            }
            if (level <= cell.level - 1) {
                nb.chunk->block[nb.index] = LightRGB{};
                touched.insert(nb.key);
                remove.push_back(LightCell{cell.x + offset[0], cell.y + offset[1], cell.z + offset[2], level});
            } else {
                add.push_back(LightCell{cell.x + offset[0], cell.y + offset[1], cell.z + offset[2], level});
            }
        }
    }
}

void TerrainWorld::propagateChunkBorders(Chunk& chunk) {
    const int chunk_x = chunk.chunk_x;
    const int chunk_z = chunk.chunk_z;
    std::deque<LightCell> sky_add;
    std::deque<LightCell> block_add;
    std::unordered_set<std::uint64_t> touched;

    const auto seed_plane = [&](Chunk& source, int lx0, int lx1, int lz0, int lz1) {
        for (int ly = 0; ly < CHUNK_SIZE_Y; ++ly) {
            for (int lz = lz0; lz <= lz1; ++lz) {
                for (int lx = lx0; lx <= lx1; ++lx) {
                    const int index = ChunkIndex(lx, ly, lz);
                    const int world_x = source.chunk_x * CHUNK_SIZE_X + lx;
                    const int world_z = source.chunk_z * CHUNK_SIZE_Z + lz;
                    const int sky = static_cast<int>(source.sky[index]);
                    if (sky > 1) {
                        sky_add.push_back(LightCell{world_x, ly, world_z, sky});
                    }
                    const int block = static_cast<int>(source.block[index].r);
                    if (block > 1) {
                        block_add.push_back(LightCell{world_x, ly, world_z, block});
                    }
                }
            }
        }
    };

    // 本块的四面。四条边把角也覆盖到，所以只种 x/z 两个方向各两条。
    seed_plane(chunk, 0, CHUNK_SIZE_X - 1, 0, 0);
    seed_plane(chunk, 0, CHUNK_SIZE_X - 1, CHUNK_SIZE_Z - 1, CHUNK_SIZE_Z - 1);
    seed_plane(chunk, 0, 0, 1, CHUNK_SIZE_Z - 2);
    seed_plane(chunk, CHUNK_SIZE_X - 1, CHUNK_SIZE_X - 1, 1, CHUNK_SIZE_Z - 2);

    // 已加载邻居朝向我们这一侧的边：邻居的光也要能流进新块。
    const auto seed_neighbour = [&](int dx, int dz, int lx0, int lx1, int lz0, int lz1) {
        const auto it = m_chunks.find(chunkKey(chunk_x + dx, chunk_z + dz));
        if (it != m_chunks.end()) {
            seed_plane(it->second, lx0, lx1, lz0, lz1);
        }
    };
    seed_neighbour(1, 0, 0, 0, 0, CHUNK_SIZE_Z - 1);                                  // 东邻的 x=0 边
    seed_neighbour(-1, 0, CHUNK_SIZE_X - 1, CHUNK_SIZE_X - 1, 0, CHUNK_SIZE_Z - 1);  // 西邻的 x=15 边
    seed_neighbour(0, 1, 0, CHUNK_SIZE_X - 1, 0, 0);                                  // 北邻的 z=0 边
    seed_neighbour(0, -1, 0, CHUNK_SIZE_X - 1, CHUNK_SIZE_Z - 1, CHUNK_SIZE_Z - 1);  // 南邻的 z=15 边

    propagateSkyAdd(sky_add, touched);
    propagateBlockAdd(block_add, touched);
    for (const std::uint64_t key : touched) {
        markDirty(chunkKeyX(key), chunkKeyZ(key));
    }
}

void TerrainWorld::updateLightOnBlockChange(int world_x, int world_y, int world_z, mc::BlockId old_id,
                                            mc::BlockId new_id, int old_low, int new_low) {
    std::deque<LightCell> sky_remove;
    std::deque<LightCell> sky_add;
    std::deque<LightCell> block_remove;
    std::deque<LightCell> block_add;
    std::unordered_set<std::uint64_t> touched;

    const bool was_blocking = isLightBlocking(old_id);
    const bool is_blocking = isLightBlocking(new_id);
    const bool became_opaque = is_blocking && !was_blocking;
    const bool became_transparent = !is_blocking && was_blocking;

    // 天光：光源列变短/变长时，整段区间的 15 要一起撤掉或补上。
    if (new_low > old_low) {
        for (int y = old_low; y < new_low; ++y) {
            const CellRef cell = cellRef(world_x, y, world_z);
            if (cell.chunk == nullptr) {
                continue;
            }
            const int level = static_cast<int>(cell.chunk->sky[cell.index]);
            if (level == 0) {
                continue;
            }
            cell.chunk->sky[cell.index] = 0;
            touched.insert(cell.key);
            sky_remove.push_back(LightCell{world_x, y, world_z, level});
        }
    } else if (new_low < old_low) {
        for (int y = new_low; y < old_low; ++y) {
            const CellRef cell = cellRef(world_x, y, world_z);
            if (cell.chunk == nullptr) {
                continue;
            }
            cell.chunk->sky[cell.index] = 15;
            touched.insert(cell.key);
            sky_add.push_back(LightCell{world_x, y, world_z, 15});
        }
    }

    const bool in_column_range =
        (new_low > old_low && world_y >= old_low && world_y < new_low) ||
        (new_low < old_low && world_y >= new_low && world_y < old_low);

    // 被改的那一格：opaque 化要撤掉它身上残留的光；挖开要靠邻居把光拉进来。
    // 透明度没变（空气换水、石头换土之类）时这一格的光不用动。
    {
        const CellRef cell = cellRef(world_x, world_y, world_z);
        if (cell.chunk != nullptr && !in_column_range) {
            const int level = static_cast<int>(cell.chunk->sky[cell.index]);
            if (became_opaque) {
                if (level > 0) {
                    cell.chunk->sky[cell.index] = 0;
                    touched.insert(cell.key);
                    sky_remove.push_back(LightCell{world_x, world_y, world_z, level});
                }
            } else if (became_transparent) {
                if (level > 0) {
                    cell.chunk->sky[cell.index] = 0;
                    touched.insert(cell.key);
                    sky_remove.push_back(LightCell{world_x, world_y, world_z, level});
                }
                sky_add.push_back(LightCell{world_x, world_y, world_z, 0});
            }
        }
    }

    // 方块光：先撤旧光（旧光源或从邻居漏进来的），再按新方块重新种/拉取。
    {
        const CellRef cell = cellRef(world_x, world_y, world_z);
        if (cell.chunk != nullptr) {
            const int old_level = static_cast<int>(cell.chunk->block[cell.index].r);
            if (old_level > 0) {
                cell.chunk->block[cell.index] = LightRGB{};
                touched.insert(cell.key);
                block_remove.push_back(LightCell{world_x, world_y, world_z, old_level});
            }
            const int emission = luminanceOf(new_id);
            if (emission > 0) {
                cell.chunk->block[cell.index].r = static_cast<std::uint8_t>(emission);
                touched.insert(cell.key);
                block_add.push_back(LightCell{world_x, world_y, world_z, emission});
            } else if (!is_blocking) {
                block_add.push_back(LightCell{world_x, world_y, world_z, 0});
            }
        }
    }

    const std::size_t seed_sky_remove = sky_remove.size();
    const std::size_t seed_sky_add = sky_add.size();
    const std::size_t seed_block_remove = block_remove.size();
    const std::size_t seed_block_add = block_add.size();
    propagateSkyRemove(sky_remove, sky_add, touched);
    propagateSkyAdd(sky_add, touched);
    propagateBlockRemove(block_remove, block_add, touched);
    propagateBlockAdd(block_add, touched);
    m_last_light_change = "(" + std::to_string(world_x) + "," + std::to_string(world_y) + "," +
                          std::to_string(world_z) + ") old_low " + std::to_string(old_low) +
                          " new_low " + std::to_string(new_low) + " seed sky- " +
                          std::to_string(seed_sky_remove) + " sky+ " + std::to_string(seed_sky_add) +
                          " block- " + std::to_string(seed_block_remove) + " block+ " +
                          std::to_string(seed_block_add) + " touched " + std::to_string(touched.size());

    for (const std::uint64_t key : touched) {
        markDirty(chunkKeyX(key), chunkKeyZ(key));
    }
}

std::size_t TerrainWorld::verifyLight(std::vector<LightMismatch>* mismatches) {
    if (m_data == nullptr) {
        return 0;
    }

    struct Snapshot {
        std::uint64_t key = 0;
        std::vector<std::uint8_t> sky;
        std::vector<LightRGB> block;
    };
    std::vector<Snapshot> snapshots;
    snapshots.reserve(m_chunks.size());

    for (auto& [key, chunk] : m_chunks) {
        Snapshot snapshot;
        snapshot.key = key;
        snapshot.sky.assign(chunk.sky.begin(), chunk.sky.end());
        snapshot.block.assign(chunk.block.begin(), chunk.block.end());
        snapshots.push_back(snapshot);
        chunk.sky.fill(0);
        for (LightRGB& cell : chunk.block) {
            cell = LightRGB{};
        }
    }

    // 参考值：列扫描定下每列的 15 段，光源入队，再让整个世界一起 BFS。
    std::deque<LightCell> sky_add;
    std::deque<LightCell> block_add;
    for (auto& [key, chunk] : m_chunks) {
        static_cast<void>(key);
        for (int lz = 0; lz < CHUNK_SIZE_Z; ++lz) {
            for (int lx = 0; lx < CHUNK_SIZE_X; ++lx) {
                const int world_x = chunk.chunk_x * CHUNK_SIZE_X + lx;
                const int world_z = chunk.chunk_z * CHUNK_SIZE_Z + lz;
                for (int ly = CHUNK_SIZE_Y - 1; ly >= 0; --ly) {
                    if (isLightBlocking(chunk.blocks[ChunkIndex(lx, ly, lz)])) {
                        break;
                    }
                    chunk.sky[ChunkIndex(lx, ly, lz)] = 15;
                    sky_add.push_back(LightCell{world_x, ly, world_z, 15});
                }
                for (int ly = 0; ly < CHUNK_SIZE_Y; ++ly) {
                    const int emission = luminanceOf(chunk.blocks[ChunkIndex(lx, ly, lz)]);
                    if (emission <= 0) {
                        continue;
                    }
                    chunk.block[ChunkIndex(lx, ly, lz)].r = static_cast<std::uint8_t>(emission);
                    block_add.push_back(LightCell{world_x, ly, world_z, emission});
                }
            }
        }
    }
    std::unordered_set<std::uint64_t> touched;
    propagateSkyAdd(sky_add, touched);
    propagateBlockAdd(block_add, touched);

    std::size_t mismatches_count = 0;
    for (const Snapshot& snapshot : snapshots) {
        const auto it = m_chunks.find(snapshot.key);
        if (it == m_chunks.end()) {
            continue;
        }
        Chunk& chunk = it->second;
        for (std::size_t index = 0; index < static_cast<std::size_t>(CHUNK_VOLUME); ++index) {
            const bool sky_differs = chunk.sky[index] != snapshot.sky[index];
            const bool block_differs = chunk.block[index].r != snapshot.block[index].r;
            if (sky_differs) {
                ++mismatches_count;
            }
            if (block_differs) {
                ++mismatches_count;
            }
            if ((sky_differs || block_differs) && mismatches != nullptr && mismatches->size() < 32) {
                const int local_y = static_cast<int>(index) / (CHUNK_SIZE_X * CHUNK_SIZE_Z);
                const int rest = static_cast<int>(index) % (CHUNK_SIZE_X * CHUNK_SIZE_Z);
                LightMismatch mismatch;
                mismatch.x = chunk.chunk_x * CHUNK_SIZE_X + rest % CHUNK_SIZE_X;
                mismatch.y = local_y;
                mismatch.z = chunk.chunk_z * CHUNK_SIZE_Z + rest / CHUNK_SIZE_X;
                mismatch.snapshot_sky = snapshot.sky[index];
                mismatch.reference_sky = chunk.sky[index];
                mismatch.snapshot_block = snapshot.block[index].r;
                mismatch.reference_block = chunk.block[index].r;
                mismatches->push_back(mismatch);
            }
            // 比较完把运行中的光照放回去。
            chunk.sky[index] = snapshot.sky[index];
            chunk.block[index] = snapshot.block[index];
        }
    }
    return mismatches_count;
}

int TerrainWorld::skyAt(int world_x, int world_y, int world_z) const {
    if (world_y < 0 || world_y >= CHUNK_SIZE_Y) {
        return 15;
    }
    const auto it = m_chunks.find(chunkKey(worldToChunk(world_x, CHUNK_SIZE_X), worldToChunk(world_z, CHUNK_SIZE_Z)));
    if (it == m_chunks.end()) {
        // 未加载的区块当作"头顶无遮挡"，否则网格化时接缝处会拉出黑边。
        return 15;
    }
    const int lx = world_x - it->second.chunk_x * CHUNK_SIZE_X;
    const int lz = world_z - it->second.chunk_z * CHUNK_SIZE_Z;
    return it->second.sky[ChunkIndex(lx, world_y, lz)];
}

int TerrainWorld::blockLightAt(int world_x, int world_y, int world_z) const {
    if (world_y < 0 || world_y >= CHUNK_SIZE_Y) {
        return 0;
    }
    const auto it = m_chunks.find(chunkKey(worldToChunk(world_x, CHUNK_SIZE_X), worldToChunk(world_z, CHUNK_SIZE_Z)));
    if (it == m_chunks.end()) {
        return 0;
    }
    const int lx = world_x - it->second.chunk_x * CHUNK_SIZE_X;
    const int lz = world_z - it->second.chunk_z * CHUNK_SIZE_Z;
    return it->second.block[ChunkIndex(lx, world_y, lz)].r;
}

std::vector<std::uint64_t> TerrainWorld::trim(int center_x, int center_z, int keep_radius) {
    std::vector<std::uint64_t> removed;
    for (auto it = m_chunks.begin(); it != m_chunks.end();) {
        const int chunk_x = static_cast<int>(it->first >> 32U);
        const int chunk_z = static_cast<int>(static_cast<std::uint32_t>(it->first));
        if (std::abs(chunk_x - center_x) > keep_radius || std::abs(chunk_z - center_z) > keep_radius) {
            removed.push_back(it->first);
            it = m_chunks.erase(it);
        } else {
            ++it;
        }
    }
    return removed;
}

mc::BlockId TerrainWorld::blockAt(int world_x, int world_y, int world_z) const {
    if (world_y < 0 || world_y >= CHUNK_SIZE_Y) {
        return mc::AIR_ID;
    }
    const int chunk_x = worldToChunk(world_x, CHUNK_SIZE_X);
    const int chunk_z = worldToChunk(world_z, CHUNK_SIZE_Z);
    const auto it = m_chunks.find(chunkKey(chunk_x, chunk_z));
    if (it == m_chunks.end()) {
        return mc::AIR_ID;
    }
    const int local_x = world_x - (chunk_x * CHUNK_SIZE_X);
    const int local_z = world_z - (chunk_z * CHUNK_SIZE_Z);
    return ChunkGet(it->second, local_x, world_y, local_z);
}

bool TerrainWorld::isSolid(int world_x, int world_y, int world_z) const {
    const mc::BlockId id = blockAt(world_x, world_y, world_z);
    if (id == mc::AIR_ID) {
        return false;
    }
    // 空气之外一律按实心处理：这一版还没有半砖/水之类的形状语义，
    // 拿 BlockProperties::isSolid 会在数据缺字段时把地板变成空气。
    return true;
}

int TerrainWorld::surfaceY(int world_x, int world_z) const {
    for (int y = CHUNK_SIZE_Y - 1; y >= 0; --y) {
        if (isSolid(world_x, y, world_z)) {
            return y;
        }
    }
    return -1;
}

void TerrainWorld::markDirty(int chunk_x, int chunk_z) {
    const std::uint64_t key = chunkKey(chunk_x, chunk_z);
    if (std::find(m_dirty.begin(), m_dirty.end(), key) == m_dirty.end()) {
        m_dirty.push_back(key);
    }
}

bool TerrainWorld::setBlock(int world_x, int world_y, int world_z, mc::BlockId id) {
    if (world_y < 0 || world_y >= CHUNK_SIZE_Y) {
        return false;
    }
    const int chunk_x = worldToChunk(world_x, CHUNK_SIZE_X);
    const int chunk_z = worldToChunk(world_z, CHUNK_SIZE_Z);
    const auto it = m_chunks.find(chunkKey(chunk_x, chunk_z));
    if (it == m_chunks.end()) {
        return false;
    }

    // worldToChunk 是向下取整，乘回块宽就得到该区块的原点，负坐标同样成立。
    const int local_x = world_x - chunk_x * CHUNK_SIZE_X;
    const int local_z = world_z - chunk_z * CHUNK_SIZE_Z;
    const mc::BlockId old_id = ChunkGet(it->second, local_x, world_y, local_z);
    if (old_id == id) {
        return false;
    }
    // 列光源起点要在改动前后各取一次：它决定这一列 15 的那一段有多长。
    const int old_low = skyLowestSourceY(world_x, world_z);
    ChunkSet(it->second, local_x, world_y, local_z, id);
    const int new_low = skyLowestSourceY(world_x, world_z);

    // 方块变了，光要跟着增量更新：填上会挡住下面的光，挖开会让光漏下去，
    // 只有局部那几格变化，不再整块 65536 格重算。
    updateLightOnBlockChange(world_x, world_y, world_z, old_id, id, old_low, new_low);
    // 改动同时进覆盖层：这个区块被 trim 掉再生成时要能还原。
    recordEdit(world_x, world_y, world_z, id);

    markDirty(chunk_x, chunk_z);
    // 边界面剔不剔除取决于邻居，所以边界改动要连邻居一起重建。
    if (local_x == 0) {
        markDirty(chunk_x - 1, chunk_z);
    }
    if (local_x == CHUNK_SIZE_X - 1) {
        markDirty(chunk_x + 1, chunk_z);
    }
    if (local_z == 0) {
        markDirty(chunk_x, chunk_z - 1);
    }
    if (local_z == CHUNK_SIZE_Z - 1) {
        markDirty(chunk_x, chunk_z + 1);
    }
    return true;
}

std::uint64_t TerrainWorld::editSlotKey(int world_x, int world_y, int world_z) noexcept {
    // 先转无符号再截位：负坐标不会触发右移实现定义行为，够用的位数也能避开
    // 巨大的哈希键。8192 公里外才会撞键，远超这个世界能走到的范围。
    const std::uint64_t unsigned_x = static_cast<std::uint32_t>(world_x) & 0x1FFFFFU;
    const std::uint64_t unsigned_z = static_cast<std::uint32_t>(world_z) & 0x1FFFFFU;
    return (unsigned_x << 37U) | (unsigned_z << 16U) | (static_cast<std::uint64_t>(world_y) & 0xFFFFU);
}

void TerrainWorld::setEdits(std::vector<BlockEdit> edits) {
    clearEdits();
    m_edits.reserve(edits.size());
    for (const BlockEdit& edit : edits) {
        if (edit.y < 0 || edit.y >= CHUNK_SIZE_Y) {
            continue;
        }
        // 方块 id 来自文件，必须落在数据表范围内：越界 id 会让网格化读到空定义。
        if (m_data != nullptr && edit.id != mc::AIR_ID && edit.id >= m_data->Count()) {
            continue;
        }
        const std::uint64_t slot = editSlotKey(edit.x, edit.y, edit.z);
        if (const auto it = m_edit_slots.find(slot); it != m_edit_slots.end()) {
            m_edits[it->second].id = edit.id;
            continue;
        }
        const std::size_t index = m_edits.size();
        m_edits.push_back(edit);
        m_edit_slots.emplace(slot, index);
        m_edits_by_chunk[chunkKey(worldToChunk(edit.x, CHUNK_SIZE_X), worldToChunk(edit.z, CHUNK_SIZE_Z))].push_back(
            index);
    }
}

void TerrainWorld::clearEdits() noexcept {
    m_edits.clear();
    m_edit_slots.clear();
    m_edits_by_chunk.clear();
}

void TerrainWorld::recordEdit(int world_x, int world_y, int world_z, mc::BlockId id) {
    const std::uint64_t slot = editSlotKey(world_x, world_y, world_z);
    if (const auto it = m_edit_slots.find(slot); it != m_edit_slots.end()) {
        m_edits[it->second].id = id;
        ++m_edit_revision;
        return;
    }
    const std::size_t index = m_edits.size();
    m_edits.push_back(BlockEdit{world_x, world_y, world_z, id});
    m_edit_slots.emplace(slot, index);
    m_edits_by_chunk[chunkKey(worldToChunk(world_x, CHUNK_SIZE_X), worldToChunk(world_z, CHUNK_SIZE_Z))].push_back(
        index);
    ++m_edit_revision;
}

void TerrainWorld::applyEdits(Chunk& chunk, int chunk_x, int chunk_z) const {
    const auto it = m_edits_by_chunk.find(chunkKey(chunk_x, chunk_z));
    if (it == m_edits_by_chunk.end()) {
        return;
    }
    for (const std::size_t index : it->second) {
        const BlockEdit& edit = m_edits[index];
        const int local_x = edit.x - chunk_x * CHUNK_SIZE_X;
        const int local_z = edit.z - chunk_z * CHUNK_SIZE_Z;
        ChunkSet(chunk, local_x, edit.y, local_z, edit.id);
    }
}

}  // namespace game::world
