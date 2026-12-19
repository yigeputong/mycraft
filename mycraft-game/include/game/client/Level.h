// 当前世界的运行时容器：只收拢地形、掉落物和猪的所有权，不承担进入、存档或更新策略。
#pragma once

#include "game/entity/EntityWorld.h"
#include "game/entity/PigWorld.h"
#include "game/world/TerrainWorld.h"

namespace mg::client {

// 三个容器同属一个世界、同生共灭；调用方只能借用它们，不能替换或另存副本。
class Level {
public:
    // 构造与析构在 .cpp 中定义：TerrainWorld 只前向声明 TerrainGenerator。
    Level();
    ~Level();

    Level(const Level&) = delete;
    Level& operator=(const Level&) = delete;
    Level(Level&&) = delete;
    Level& operator=(Level&&) = delete;

    [[nodiscard]] mg::world::TerrainWorld& terrain() noexcept;
    [[nodiscard]] const mg::world::TerrainWorld& terrain() const noexcept;
    [[nodiscard]] mg::entity::EntityWorld& items() noexcept;
    [[nodiscard]] const mg::entity::EntityWorld& items() const noexcept;
    [[nodiscard]] mg::entity::PigWorld& pigs() noexcept;
    [[nodiscard]] const mg::entity::PigWorld& pigs() const noexcept;

private:
    mg::world::TerrainWorld m_terrain;
    mg::entity::EntityWorld m_items;
    mg::entity::PigWorld m_pigs;
};

}  // namespace mg::client
