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
#include <cstdlib>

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

void TerrainWorld::ensureAround(int center_x, int center_z, int radius) {
    if (m_generator == nullptr) {
        return;
    }
    for (int chunk_z = center_z - radius; chunk_z <= center_z + radius; ++chunk_z) {
        for (int chunk_x = center_x - radius; chunk_x <= center_x + radius; ++chunk_x) {
            const std::uint64_t key = chunkKey(chunk_x, chunk_z);
            if (m_chunks.contains(key)) {
                continue;
            }
            m_chunks.emplace(key, m_generator->GenerateChunk(chunk_x, chunk_z));
        }
    }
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
