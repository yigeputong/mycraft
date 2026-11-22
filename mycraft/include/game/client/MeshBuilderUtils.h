#pragma once
#include <array>
#include <vector>

#include "game/client/RenderTypes.h"
#include "game/core/BlockTypes.h"
#include "game/data/GameData.h"

namespace game::client {

struct BlockFace {
    TerrainVertex verts[4];
    glm::ivec3 normal;
    int u_axis, v_axis;
    int du[4], dv[4];
};

struct RawMeshData {
    std::vector<TerrainVertex> vertices;
    std::vector<uint32_t> indices;
};

class MeshBuilderUtils {
public:
    static std::array<BlockFace, 6> GetBlockFaces(const data::GameData& reg, BlockId id, glm::vec3 center);

    static void AppendBlock(const data::GameData& reg, BlockId id, glm::vec3 center, std::vector<TerrainVertex>& outV,
                            std::vector<uint32_t>& outI);

    static void AppendSprite(const data::GameData& reg, BlockId id, glm::vec3 center, const glm::vec4& light,
                             std::vector<TerrainVertex>& outV, std::vector<uint32_t>& outI);

    static void AppendTorch(const data::GameData& reg, BlockId id, int x, int y, int z, glm::vec4 light,
                            std::vector<TerrainVertex>& outV, std::vector<uint32_t>& outI);

    static game::client::RawMeshData BuildItemMeshData(const data::GameData& reg, BlockId id);
};

}  // namespace game::client