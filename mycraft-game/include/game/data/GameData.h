#pragma once
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "MyCraft/tool/Log.hpp"

#include "game/core/BlockTypes.h"
#include "game/data/ItemTypes.h"

namespace game::data {

class DataLoader;

// 只读快照：加载完成后没有任何公有修改接口，可被多个线程同时读。
// 数字 id 由加载顺序决定，只在内存和网络里存在，绝不进存档。
class GameData {
public:
    GameData();

    // ==================== 方块 ====================
    const BlockDefinition& Get(BlockId id) const;
    const BlockDefinition& Get(const ResourceLocation& loc) const;
    const BlockDefinition& Get(const std::string& idStr) const;

    bool IsSolid(BlockId id) const;
    bool IsPhysicsSolid(BlockId id) const;
    bool IsOpaque(BlockId id) const;

    std::unordered_map<std::string, std::string> CollectTileTints() const;

    std::size_t Count() const { return m_blocks.size(); }  // 方块数
    const std::vector<BlockId>& AllIds() const { return m_sortedIds; }

    // ==================== 物品 ====================
    const ItemDefinition& GetItem(ItemId id) const;
    const ItemDefinition* FindItem(const ResourceLocation& loc) const;
    const ItemDefinition* FindItem(const std::string& idStr) const;

    // 方块对应的物品；没有（air / "item": false）返回 NO_ITEM。
    ItemId GetItemForBlock(BlockId block) const;

    std::size_t ItemCount() const { return m_items.empty() ? 0 : m_items.size() - 1; }  // 扣掉 NO_ITEM 占位
    const std::vector<ItemId>& AllItemIds() const { return m_sortedItemIds; }

    // ==================== 显示名与语言 ====================
    // 名字优先级：语言表 key → 定义里的 display_name → path。
    // 与 Minecraft 的 en_us.json 同构：数据文件只描述"长什么样"，翻译层负责"叫什么"。
    std::string DisplayNameForBlock(BlockId id) const;
    std::string DisplayNameForItem(ItemId id) const;
    const std::string* FindLang(const std::string& key) const;

    // 所有语言表在加载期一次性读进内存，切语言只是换一张表，不需要重新读盘。
    using LangTable = std::unordered_map<std::string, std::string>;

    const std::vector<std::string>& AvailableLanguages() const { return m_languageCodes; }
    const std::string& Language() const { return m_languageCode; }
    bool SetLanguage(std::string_view code);

    // 取当前语言下的文本；key 不存在时原样返回 key。
    std::string_view Lang(std::string_view key) const;

    // 同上，但保证空终止，可以直接交给 ImGui / printf 的 "%s"。
    // 前提：key 必须是字面量（所有调用点都是），否则返回的指针会吊在临时对象上。
    const char* LangCStr(std::string_view key) const;

    // 带参数的文本，占位符用 {0} {1}（std::format 语法）。
    // 翻译里花括号写错不会崩，退化成原样返回。
    template <typename... Args>
    std::string LangF(std::string_view key, Args&&... args) const {
        const std::string_view raw = Lang(key);
        try {
            return std::vformat(std::string(raw), std::make_format_args(args...));
        } catch (const std::format_error&) {
            return std::string(raw);
        }
    }

    std::uint64_t Hash() const { return m_hash; }
    bool IsLoaded() const { return !m_blocks.empty(); }

private:
    friend class DataLoader;

    void Reset();

    std::vector<BlockDefinition> m_blocks;  // 稠密：下标 == BlockId
    std::unordered_map<ResourceLocation, BlockId> m_byLocation;
    std::vector<BlockId> m_sortedIds;
    BlockDefinition m_fallback;

    std::vector<ItemDefinition> m_items;  // 稠密：下标 == ItemId，[0] 是 NO_ITEM 占位
    std::unordered_map<std::string, ItemId> m_itemByLocation;
    std::vector<ItemId> m_sortedItemIds;
    std::vector<ItemId> m_blockToItem;  // 下标 == BlockId，无物品为 NO_ITEM
    ItemDefinition m_itemFallback;

    std::unordered_map<std::string, LangTable> m_languages;  // key = 语言代码（语言文件名去扩展名）
    std::vector<std::string> m_languageCodes;                // 已排序，供 UI 下拉
    std::string m_languageCode;                              // 当前语言

    std::uint64_t m_hash = 0;
};

inline GameData::GameData() {
    m_fallback.id = UNKNOWN_ID;
    m_fallback.location = ResourceLocation{"mycraft", "unknown"};
    m_fallback.displayName = "Unknown";
    m_fallback.render.isOpaque = false;
    m_fallback.props.isSolid = false;

    m_itemFallback.id = NO_ITEM;
    m_itemFallback.location = ResourceLocation{"mycraft", "unknown"};
    m_itemFallback.displayName = "Unknown";
}

inline void GameData::Reset() {
    m_blocks.clear();
    m_byLocation.clear();
    m_sortedIds.clear();

    m_items.clear();
    m_itemByLocation.clear();
    m_sortedItemIds.clear();
    m_blockToItem.clear();

    m_languages.clear();
    m_languageCodes.clear();
    m_languageCode.clear();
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

inline const ItemDefinition& GameData::GetItem(ItemId id) const {
    if (id == NO_ITEM || id >= m_items.size())
        return m_itemFallback;
    return m_items[id];
}

inline const ItemDefinition* GameData::FindItem(const ResourceLocation& loc) const {
    auto it = m_itemByLocation.find(loc.toString());
    if (it == m_itemByLocation.end())
        return nullptr;
    return &m_items[it->second];
}

inline const ItemDefinition* GameData::FindItem(const std::string& idStr) const {
    auto colon = idStr.find(':');
    if (colon == std::string::npos)
        return FindItem(ResourceLocation{"mycraft", idStr});
    return FindItem(ResourceLocation{idStr.substr(0, colon), idStr.substr(colon + 1)});
}

inline ItemId GameData::GetItemForBlock(BlockId block) const {
    if (block >= m_blockToItem.size())
        return NO_ITEM;
    return m_blockToItem[block];
}

inline std::string GameData::DisplayNameForBlock(BlockId id) const {
    const BlockDefinition& def = Get(id);
    const std::string key = "block." + def.location.ns + "." + def.location.path;
    if (const std::string* text = FindLang(key))
        return *text;
    if (!def.displayName.empty())
        return def.displayName;
    return def.location.path;
}

inline std::string GameData::DisplayNameForItem(ItemId id) const {
    const ItemDefinition& def = GetItem(id);
    // 方块物品直接借用方块名，避免 block.x 与 item.x 两份翻译各写各的
    if (def.IsBlockItem())
        return DisplayNameForBlock(def.placeBlock);

    const std::string key = "item." + def.location.ns + "." + def.location.path;
    if (const std::string* text = FindLang(key))
        return *text;
    if (!def.displayName.empty())
        return def.displayName;
    return def.location.path;
}

inline const std::string* GameData::FindLang(const std::string& key) const {
    auto langIt = m_languages.find(m_languageCode);
    if (langIt == m_languages.end())
        return nullptr;
    auto it = langIt->second.find(key);
    return it == langIt->second.end() ? nullptr : &it->second;
}

inline bool GameData::SetLanguage(std::string_view code) {
    const std::string wanted(code);
    if (!m_languages.contains(wanted))
        return false;
    m_languageCode = wanted;
    return true;
}

inline std::string_view GameData::Lang(std::string_view key) const {
    auto langIt = m_languages.find(m_languageCode);
    if (langIt == m_languages.end())
        return key;
    auto it = langIt->second.find(std::string(key));
    return it == langIt->second.end() ? key : std::string_view(it->second);
}

inline const char* GameData::LangCStr(std::string_view key) const {
    auto langIt = m_languages.find(m_languageCode);
    if (langIt != m_languages.end()) {
        auto it = langIt->second.find(std::string(key));
        if (it != langIt->second.end())
            return it->second.c_str();
    }
    return key.data();  // key 是字面量，空终止（见声明处的约定）
}

}  // namespace game::data