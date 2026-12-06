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
#include <cstdlib>
#include <queue>

#include <MyCraft/core.hpp>

#include "game/server/WorldGenerator.h"

namespace game::world {

namespace {

const Logger log{"terrain"};

}  // namespace

TerrainWorld::~TerrainWorld() = default;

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
    // 换世界：区块键只由坐标决定，旧数据不清掉就会和新种子混在一起。
    m_chunks.clear();
    m_dirty.clear();
    m_generator.reset();
    m_data = nullptr;
}

void TerrainWorld::ensureAround(int center_x, int center_z, int radius) {
    if (m_generator == nullptr) {
        return;
    }
    bool added = false;
    for (int chunk_z = center_z - radius; chunk_z <= center_z + radius; ++chunk_z) {
        for (int chunk_x = center_x - radius; chunk_x <= center_x + radius; ++chunk_x) {
            const std::uint64_t key = chunkKey(chunk_x, chunk_z);
            if (m_chunks.contains(key)) {
                continue;
            }
            Chunk generated = m_generator->GenerateChunk(chunk_x, chunk_z);
            rebuildSkyLight(generated);
            rebuildBlockLight(generated);
            m_chunks.emplace(key, std::move(generated));
            added = true;
        }
    }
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

        constexpr std::array<std::array<int, 3>, 6> kNeighbours{{
            {{1, 0, 0}}, {{-1, 0, 0}}, {{0, 1, 0}}, {{0, -1, 0}}, {{0, 0, 1}}, {{0, 0, -1}},
        }};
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

        constexpr std::array<std::array<int, 3>, 6> kNeighbours{{
            {{1, 0, 0}}, {{-1, 0, 0}}, {{0, 1, 0}}, {{0, -1, 0}}, {{0, 0, 1}}, {{0, 0, -1}},
        }};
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
void TerrainWorld::propagateSkyAcrossChunks() {
    struct Cell {
        int x = 0;
        int y = 0;
        int z = 0;
    };
    std::queue<Cell> frontier;
    for (auto& [key, chunk] : m_chunks) {
        static_cast<void>(key);
        for (int ly = 0; ly < CHUNK_SIZE_Y; ++ly) {
            for (int lz = 0; lz < CHUNK_SIZE_Z; ++lz) {
                for (int lx = 0; lx < CHUNK_SIZE_X; ++lx) {
                    if (chunk.sky[ChunkIndex(lx, ly, lz)] > 1) {
                        frontier.push(Cell{chunk.chunk_x * CHUNK_SIZE_X + lx, ly,
                                           chunk.chunk_z * CHUNK_SIZE_Z + lz});
                    }
                }
            }
        }
    }

    constexpr std::array<std::array<int, 3>, 6> kNeighbours{{
        {{1, 0, 0}}, {{-1, 0, 0}}, {{0, 1, 0}}, {{0, -1, 0}}, {{0, 0, 1}}, {{0, 0, -1}},
    }};
    while (!frontier.empty()) {
        const Cell cell = frontier.front();
        frontier.pop();
        const int level = skyAt(cell.x, cell.y, cell.z);
        if (level <= 1) {
            continue;
        }
        for (const std::array<int, 3>& offset : kNeighbours) {
            const int nx = cell.x + offset[0];
            const int ny = cell.y + offset[1];
            const int nz = cell.z + offset[2];
            if (ny < 0 || ny >= CHUNK_SIZE_Y) {
                continue;
            }
            auto it = m_chunks.find(chunkKey(worldToChunk(nx, CHUNK_SIZE_X), worldToChunk(nz, CHUNK_SIZE_Z)));
            if (it == m_chunks.end()) {
                continue;
            }
            const int lx = nx - it->second.chunk_x * CHUNK_SIZE_X;
            const int lz = nz - it->second.chunk_z * CHUNK_SIZE_Z;
            const int index = ChunkIndex(lx, ny, lz);
            const int spread = level - 1;
            if (spread > it->second.sky[index]) {
                it->second.sky[index] = static_cast<std::uint8_t>(spread);
                frontier.push(Cell{nx, ny, nz});
            }
        }
    }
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
    if (ChunkGet(it->second, local_x, world_y, local_z) == id) {
        return false;
    }
    ChunkSet(it->second, local_x, world_y, local_z, id);
    // 方块变了，天光要跟着变：填上会挡住下面的光，挖开会让光漏下去。
    rebuildSkyLight(it->second);
    rebuildBlockLight(it->second);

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

}  // namespace game::world
