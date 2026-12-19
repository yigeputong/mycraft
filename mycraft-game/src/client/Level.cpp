#include "game/client/Level.h"

#include "game/server/WorldGenerator.h"

namespace mg::client {

Level::Level() = default;

Level::~Level() = default;

mg::world::TerrainWorld& Level::terrain() noexcept {
    return m_terrain;
}

const mg::world::TerrainWorld& Level::terrain() const noexcept {
    return m_terrain;
}

mg::entity::EntityWorld& Level::items() noexcept {
    return m_items;
}

const mg::entity::EntityWorld& Level::items() const noexcept {
    return m_items;
}

mg::entity::PigWorld& Level::pigs() noexcept {
    return m_pigs;
}

const mg::entity::PigWorld& Level::pigs() const noexcept {
    return m_pigs;
}

}  // namespace mg::client
