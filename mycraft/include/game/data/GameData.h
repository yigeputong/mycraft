#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "Engine/tool/Log.h"

#include "game/core/BlockTypes.h"

namespace game::data {

class DataLoader;

// 只读快照：加载完成后没有任何公有修改接口，可被多个线程同时读。
// 数字 id 由加载顺序决定，只在内存和网络里存在，绝不进存档。
class GameData {
public:
    GameData();

    const BlockDefinition& Get(BlockId id) const;
    const BlockDefinition& Get(const ResourceLocation& loc) const;
    const BlockDefinition& Get(const std::string& idStr) const;

    bool IsSolid(BlockId id) const;
    bool IsPhysicsSolid(BlockId id) const;
    bool IsOpaque(BlockId id) const;

    std::unordered_map<std::string, std::string> CollectTileTints() const;

    std::size_t Count() const { return m_blocks.size(); }
    const std::vector<BlockId>& AllIds() const { return m_sortedIds; }
    std::uint64_t Hash() const { return m_hash; }
    bool IsLoaded() const { return !m_blocks.empty(); }

private:
    friend class DataLoader;

    void Reset();

    std::vector<BlockDefinition> m_blocks;  // 稠密：下标 == BlockId
    std::unordered_map<ResourceLocation, BlockId> m_byLocation;
    std::vector<BlockId> m_sortedIds;
    BlockDefinition m_fallback;
    std::uint64_t m_hash = 0;
};

inline GameData::GameData() {
    m_fallback.id = UNKNOWN_ID;
    m_fallback.location = ResourceLocation{"mycraft", "unknown"};
    m_fallback.displayName = "Unknown";
    m_fallback.render.isOpaque = false;
    m_fallback.props.isSolid = false;
}

inline void GameData::Reset() {
    m_blocks.clear();
    m_byLocation.clear();
    m_sortedIds.clear();
    m_hash = 0;
}

inline const BlockDefinition& GameData::Get(BlockId id) const {
    if (id >= m_blocks.size())
        return m_fallback;
    return m_blocks[id];
}

inline const BlockDefinition& GameData::Get(const ResourceLocation& loc) const {
    auto it = m_byLocation.find(loc);
    if (it == m_byLocation.end())
        return m_fallback;
    return m_blocks[it->second];
}

inline const BlockDefinition& GameData::Get(const std::string& idStr) const {
    auto colon = idStr.find(':');
    if (colon == std::string::npos)
        return Get(ResourceLocation{"mycraft", idStr});
    return Get(ResourceLocation{idStr.substr(0, colon), idStr.substr(colon + 1)});
}

inline bool GameData::IsSolid(BlockId id) const {
    const auto& d = Get(id);
    return d.props.isSolid && !d.render.isLiquid;
}

inline bool GameData::IsPhysicsSolid(BlockId id) const {
    return IsSolid(id);
}

inline bool GameData::IsOpaque(BlockId id) const {
    return Get(id).render.isOpaque;
}

inline std::unordered_map<std::string, std::string> GameData::CollectTileTints() const {
    std::unordered_map<std::string, std::string> out;
    auto add = [&](const BlockFaceTex& ft) {
        if (ft.tile.empty())
            return;
        const char* tintStr = ft.tint == TintMode::Grass     ? "grass"
                              : ft.tint == TintMode::Foliage ? "foliage"
                              : ft.tint == TintMode::Water   ? "water"
                                                             : "none";
        auto it = out.find(ft.tile);
        if (it == out.end()) {
            out[ft.tile] = tintStr;
        } else if (it->second != tintStr) {
            stLogWarning("[GameData] tile '" << ft.tile << "' has conflicting tints '" << it->second << "' vs '"
                                             << tintStr << "', keeping first");
        }
    };
    for (const auto& d : m_blocks) {
        add(d.render.all);
        add(d.render.top);
        add(d.render.bottom);
        add(d.render.side);
    }
    return out;
}

}  // namespace game::data