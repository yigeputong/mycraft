// MyCraft Engine
// Copyright (c) 2026 yigeputong <https://github.com/yigeputong/mycraft>
// SPDX-License-Identifier: MIT

/**
 * # CategoryData
 *
 * 游戏数据层：资源位置、方块定义、物品定义、物品栈、诊断、只读数据快照、加载器。
 *
 * 这些类型是一个整体——没有 GameData 就没有 BlockId 的意义，加载器也必须认识全部，
 * 所以它们住在同一个头里。
 *
 * ## 三条硬约定
 *
 * 1. **数字 id 由加载顺序决定，只在内存与网络里存在，绝不进存档**。存档里写的是
 *    `"mycraft:stone"` 这种资源位置，读档时再按当前数据重新分配数字 id。
 * 2. **方块与物品是两套 id 空间**：`BlockId` 表达"世界里那一格是什么"，`ItemId` 表达
 *    "背包里那一堆是什么"。二者只在 `ItemDefinition::placeBlock` 上发生关联。
 * 3. **`mycraft:air` 恒为 0**，物品的 0 恒为 `NO_ITEM` 占位，真实物品从 1 开始。
 *
 * ## 名字与翻译
 *
 * 优先级：语言表 key → 定义里的 `display_name` → 资源位置的 path。数据文件只描述
 * "长什么样"，翻译层负责"叫什么"，与 Minecraft 的 `en_us.json` 同构。
 *
 * ## 线程安全
 *
 * GameData 一旦加载完成就是只读快照：所有 const 查询（Get / FindItem / Lang /
 * DisplayName* / CollectTileTints）可以从任意线程并发调用，不需要加锁。
 *
 * 不是线程安全的是三件事：DataLoader::Load()（改整个快照）、SetLanguage()（改当前
 * 语言）、RefreshItemStackComponents()（写调用方给的栈）。这三个都只在启动时或
 * 持有该栈的线程上用。
 *
 * 这条分工是刻意的：**读多写少，所以让读无锁**。要热重载，正确做法是加载出新快照
 * 再原子替换指针，而不是给 GameData 加锁。
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "MyCraft/core.hpp"

namespace mc {

/**
 * 资源位置，形如 `mycraft:stone`。
 *
 * 没写命名空间时默认 `global`。
 */
struct ResourceLocation {
    std::string ns;   /**< 命名空间，例如 `mycraft`。 */
    std::string path; /**< 路径，例如 `stone`。 */

    ResourceLocation() = default;

    /**
     * 从 `ns:path` 形式的字符串构造；没有冒号时命名空间取 `global`。
     *
     * \param full 完整字符串。
     */
    explicit ResourceLocation(const std::string& full) {
        size_t colon = full.find(':');
        if (colon != std::string::npos) {
            ns = full.substr(0, colon);
            path = full.substr(colon + 1);
        } else {
            ns = "global";
            path = full;
        }
    }

    /**
     * \param n 命名空间。
     * \param p 路径。
     */
    ResourceLocation(std::string n, std::string p)
        : ns(std::move(n)), path(std::move(p)) {}

    /**
     * \returns `ns:path`。
     */
    std::string toString() const { return ns + ":" + path; }

    /**
     * \returns 命名空间是否为 `global`。
     */
    bool isGlobal() const { return ns == "global"; }

    /**
     * \returns 命名空间是否为 `mycraft`。
     */
    bool isMycraft() const { return ns == "mycraft"; }

    bool operator==(const ResourceLocation& o) const { return ns == o.ns && path == o.path; }
};

}  // namespace mc

namespace std {

/**
 * `ResourceLocation` 的哈希：两个字符串各自哈希后异或（path 左移一位打散）。
 *
 * 必须在 GameData 之前给出：它内部用 `unordered_map<ResourceLocation, BlockId>`，
 * 一旦在那里实例化了 `std::hash`，之后再特化就是"after instantiation"。
 */
template <>
struct hash<mc::ResourceLocation> {
    /**
     * \param rl 资源位置。
     * \returns 哈希值。
     */
    size_t operator()(const mc::ResourceLocation& rl) const {
        return hash<string>()(rl.ns) ^ (hash<string>()(rl.path) << 1);
    }
};

}  // namespace std

namespace mc {

/** 方块 id。`uint16_t` 足够，且省内存——区块里一格一个。 */
using BlockId = uint16_t;

/** 空气的方块 id，恒为 0。 */
constexpr BlockId AIR_ID = 0;

/** 未知方块的哨兵值。查到它说明数据缺了某个方块，属于错误。 */
[[maybe_unused]] constexpr BlockId UNKNOWN_ID = 0xFFFF;

/** 最佳工具类型。 */
enum class ToolType : uint8_t { None, Pickaxe, Axe, Shovel, Hoe, Sword };

/** 贴图着色模式。 */
enum class TintMode : uint8_t {
    None = 0, /**< 不着色。 */
    Grass,    /**< 按生物群系草色乘算。 */
    Foliage,  /**< 按生物群系叶色乘算。 */
    Water,    /**< 按水体颜色乘算。 */
};

/**
 * 一个面的贴图与着色。
 */
struct BlockFaceTex {
    std::string tile;                    /**< 贴图名，对应 `textures/block/<tile>.png`。 */
    TintMode tint = TintMode::None;      /**< 着色模式。 */
};

/**
 * 方块的渲染描述。
 *
 * `all` 非空时忽略 top/bottom/side——"六面一样"是最常见的情况，单独留一条快路径。
 */
struct BlockRender {
    BlockFaceTex all;    /**< 六面通用。 */
    BlockFaceTex top;    /**< 顶面。 */
    BlockFaceTex bottom; /**< 底面。 */
    BlockFaceTex side;   /**< 侧面。 */

    bool isOpaque = true;  /**< 是否不透明（影响面剔除）。 */
    bool isCross = false;  /**< 是否十字草那种无厚度模型。 */
    bool isLiquid = false; /**< 是否液体（不阻挡、单独渲染）。 */
    bool isLeaves = false; /**< 是否树叶（透明但剔除规则不同）。 */
    int luminance = 0;     /**< 自发光等级。 */

    /**
     * \returns 顶面用的贴图与着色。
     */
    const BlockFaceTex& ForTop() const { return all.tile.empty() ? top : all; }

    /**
     * \returns 底面用的贴图与着色。
     */
    const BlockFaceTex& ForBottom() const { return all.tile.empty() ? bottom : all; }

    /**
     * \returns 侧面用的贴图与着色。
     */
    const BlockFaceTex& ForSide() const { return all.tile.empty() ? side : all; }
};

/**
 * 方块的物理属性。
 */
struct BlockProperties {
    bool isSolid = true;          /**< 是否有碰撞体。 */
    float hardness = 0.0f;        /**< 硬度，0 表示一碰就碎。 */
    ToolType bestTool = ToolType::None; /**< 挖掘最快的工具。 */
    int harvestTier = 0;          /**< 需要的工具等级，低于它挖了不掉落。 */
};

/**
 * 一个方块的完整定义。
 */
struct BlockDefinition {
    BlockId id = AIR_ID;                                /**< 数字 id，加载时分配。 */
    ResourceLocation location{"mycraft", "air"};       /**< 资源位置，存档里存这个。 */
    std::string displayName = "Air";                    /**< 语言表缺失时的兜底名。 */
    BlockRender render;                                 /**< 渲染描述。 */
    BlockProperties props;                              /**< 物理属性。 */

    /**
     * false 表示这个方块不进物品表（水、空气这类）。JSON 里写 `"item": false` 关闭。
     */
    bool providesItem = true;
};

/** 物品 id。与 BlockId 是两套独立的编号空间。 */
using ItemId = uint16_t;

/** "没有物品"的哨兵值，恒为 0。 */
constexpr ItemId NO_ITEM = 0;

/**
 * 一个物品的完整定义。
 */
struct ItemDefinition {
    ItemId id = NO_ITEM;                                 /**< 数字 id，加载时分配。 */
    ResourceLocation location{"mycraft", "unknown"};    /**< 资源位置。 */
    std::string displayName;                             /**< 空表示走 i18n 键派生。 */
    BlockId placeBlock = UNKNOWN_ID;                     /**< `UNKNOWN_ID` 表示纯物品，不能放置。 */
    int maxStackSize = 64;                               /**< 最大堆叠数。 */

    /**
     * \returns 这个物品放下时是否变成方块。
     */
    [[nodiscard]] bool IsBlockItem() const { return placeBlock != UNKNOWN_ID; }
};

/** 诊断级别。 */
enum class Severity : std::uint8_t { Info, Warning, Error };

/**
 * 一条加载期诊断。
 *
 * 加载器不抛异常、不打印，所有问题以这个结构返回给调用方，由调用方决定是记日志、
 * 弹窗还是拒绝开局。
 */
struct Diagnostic {
    Severity severity = Severity::Error; /**< 级别。 */
    std::string source;                  /**< 文件相对路径，或 `blocks/stone` 这类逻辑位置。 */
    std::string message;                 /**< 人类可读的问题描述。 */
};

/**
 * \param s 诊断级别。
 * \returns 小写的级别名，用于日志。
 */
inline const char* ToString(Severity s) {
    switch (s) {
        case Severity::Info:
            return "info";
        case Severity::Warning:
            return "warning";
        case Severity::Error:
            return "error";
    }
    return "unknown";
}

class DataLoader;

/**
 * 只读数据快照。
 *
 * 加载完成后没有任何公有修改接口，可以被多个线程同时读。数字 id 由加载顺序决定，
 * 只在内存和网络里存在，绝不进存档。
 */
class GameData {
public:
    GameData();

    /**
     * \param id 方块 id。
     * \returns 方块定义；越界时返回内置的 fallback（不透明、无碰撞的 unknown）。
     */
    const BlockDefinition& Get(BlockId id) const;

    /**
     * \param loc 资源位置。
     * \returns 方块定义；找不到时返回 fallback。
     */
    const BlockDefinition& Get(const ResourceLocation& loc) const;

    /**
     * \param idStr `ns:path` 或裸 `path`（裸的按 `mycraft` 补全）。
     * \returns 方块定义；找不到时返回 fallback。
     */
    const BlockDefinition& Get(const std::string& idStr) const;

    /**
     * \param id 方块 id。
     * \returns 是否有碰撞体（液体不算）。
     */
    bool IsSolid(BlockId id) const;

    /**
     * \param id 方块 id。
     * \returns 物理上是否实心；目前与 IsSolid 等价，分开留着是因为两者将来会分叉。
     */
    bool IsPhysicsSolid(BlockId id) const;

    /**
     * \param id 方块 id。
     * \returns 是否不透明。
     */
    bool IsOpaque(BlockId id) const;

    /**
     * 收集所有贴图名到着色模式的映射，供资产层给图集分层用。
     *
     * 同一张贴图被两个方块要求不同着色时会打 warning 并保留第一次见到的。
     *
     * \returns 贴图名 → 着色模式名（`none` / `grass` / `foliage` / `water`）。
     */
    std::unordered_map<std::string, std::string> CollectTileTints() const;

    /**
     * \returns 方块数。
     */
    std::size_t Count() const { return m_blocks.size(); }

    /**
     * \returns 按 id 升序排列的全部方块 id。
     */
    const std::vector<BlockId>& AllIds() const { return m_sortedIds; }

    /**
     * \param id 物品 id。
     * \returns 物品定义；`NO_ITEM` 或越界时返回 fallback。
     */
    const ItemDefinition& GetItem(ItemId id) const;

    /**
     * \param loc 资源位置。
     * \returns 物品定义指针；找不到时返回 nullptr。
     */
    const ItemDefinition* FindItem(const ResourceLocation& loc) const;

    /**
     * \param idStr `ns:path` 或裸 `path`。
     * \returns 物品定义指针；找不到时返回 nullptr。
     */
    const ItemDefinition* FindItem(const std::string& idStr) const;

    /**
     * \param block 方块 id。
     * \returns 该方块对应的物品；air 或 `"item": false` 的方块返回 `NO_ITEM`。
     */
    ItemId GetItemForBlock(BlockId block) const;

    /**
     * \returns 物品数，已扣掉 `NO_ITEM` 占位。
     */
    std::size_t ItemCount() const { return m_items.empty() ? 0 : m_items.size() - 1; }

    /**
     * \returns 按 id 升序排列的全部物品 id。
     */
    const std::vector<ItemId>& AllItemIds() const { return m_sortedItemIds; }

    /**
     * \param id 方块 id。
     * \returns 当前语言下的显示名；退化顺序见 CategoryData 的说明。
     */
    std::string DisplayNameForBlock(BlockId id) const;

    /**
     * \param id 物品 id。
     * \returns 当前语言下的显示名；方块物品直接借用方块名，避免两份翻译各写各的。
     */
    std::string DisplayNameForItem(ItemId id) const;

    /**
     * \param key 语言表 key，例如 `block.mycraft.stone`。
     * \returns 文本指针；当前语言表里没有这个 key 时返回 nullptr。
     */
    const std::string* FindLang(const std::string& key) const;

    /** 一张语言表：key → 文本。 */
    using LangTable = std::unordered_map<std::string, std::string>;

    /**
     * \returns 可用语言代码，已排序，供 UI 下拉。
     */
    const std::vector<std::string>& AvailableLanguages() const { return m_languageCodes; }

    /**
     * \returns 当前语言代码。
     */
    const std::string& Language() const { return m_languageCode; }

    /**
     * 切换当前语言。所有语言表在加载期已一次性读进内存，切换只是换一张表，不读盘。
     *
     * \param code 语言代码，例如 `zh_cn`。
     * \returns false 表示没有这个语言表，当前语言保持不变。
     */
    bool SetLanguage(std::string_view code);

    /**
     * \param key 语言表 key。
     * \returns 当前语言下的文本；key 不存在时原样返回 key，方便一眼看出漏翻。
     */
    std::string_view Lang(std::string_view key) const;

    /**
     * 与 Lang 相同，但保证空终止，可以直接交给 ImGui / `printf` 的 `%s`。
     *
     * 前提：key 必须是字面量（所有调用点都是），否则返回的指针会吊在临时对象上。
     *
     * \param key 语言表 key，必须是字面量。
     * \returns 空终止的文本。
     */
    const char* LangCStr(std::string_view key) const;

    /**
     * 带参数的文本，占位符用 `{0}` `{1}`（`std::format` 语法）。
     *
     * 翻译里花括号写错不会崩，退化成原样返回——翻译是外部数据，不能让它把程序弄崩。
     *
     * \param key 语言表 key。
     * \param args 参数。
     * \returns 格式化后的文本。
     */
    template <typename... Args>
    std::string LangF(std::string_view key, Args&&... args) const {
        const std::string_view raw = Lang(key);
        // 引擎关闭异常：不能走 std::vformat 的 format_error。这里只支持
        // {0}/{1}… 这类数字占位符（翻译文件里也只用到这种），其余原样输出。
        const std::array<std::string, sizeof...(Args)> parts{std::format("{}", args)...};
        std::string out;
        out.reserve(raw.size() + 8U);
        for (std::size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '{') {
                if (i + 1U < raw.size() && raw[i + 1U] == '{') {
                    out.push_back('{');
                    ++i;
                    continue;
                }
                std::size_t j = i + 1U;
                std::size_t index = 0;
                bool has_digits = false;
                while (j < raw.size() && raw[j] >= '0' && raw[j] <= '9') {
                    index = index * 10U + static_cast<std::size_t>(raw[j] - '0');
                    has_digits = true;
                    ++j;
                }
                if (has_digits && j < raw.size() && raw[j] == '}' && index < parts.size()) {
                    out.append(parts[index]);
                    i = j;
                    continue;
                }
            } else if (raw[i] == '}' && i + 1U < raw.size() && raw[i + 1U] == '}') {
                out.push_back('}');
                ++i;
                continue;
            }
            out.push_back(raw[i]);
        }
        return out;
    }

    /**
     * \returns 数据内容的 FNV-1a 64 摘要，用于握手时校验客户端与服务端数据一致。
     */
    std::uint64_t Hash() const { return m_hash; }

    /**
     * \returns 是否已经加载过数据。
     */
    bool IsLoaded() const { return !m_blocks.empty(); }

private:
    friend class DataLoader;

    void Reset();

    std::vector<BlockDefinition> m_blocks;  /**< 稠密：下标 == BlockId。 */
    std::unordered_map<ResourceLocation, BlockId> m_byLocation;
    std::vector<BlockId> m_sortedIds;
    BlockDefinition m_fallback;

    std::vector<ItemDefinition> m_items;  /**< 稠密：下标 == ItemId，[0] 是 NO_ITEM 占位。 */
    std::unordered_map<std::string, ItemId> m_itemByLocation;
    std::vector<ItemId> m_sortedItemIds;
    std::vector<ItemId> m_blockToItem;  /**< 下标 == BlockId，无物品为 NO_ITEM。 */
    ItemDefinition m_itemFallback;

    std::unordered_map<std::string, LangTable> m_languages; /**< key = 语言文件名去扩展名。 */
    std::vector<std::string> m_languageCodes;               /**< 已排序，供 UI 下拉。 */
    std::string m_languageCode;                             /**< 当前语言。 */

    std::uint64_t m_hash = 0;                               /**< 数据摘要。 */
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
            static Logger log{"data"};
            log.warn("[GameData] tile '{}' has conflicting tints '{}' vs '{}', keeping first", ft.tile,
                     it->second, tintStr);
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

/** 物品堆叠的组件类型。 */
enum class DataComponentType : std::uint8_t {
    MaxStackSize, /**< 最大堆叠数。 */
};

/**
 * 物品堆叠的组件值容器。
 *
 * 目前只有一种组件，但接口按"可以按类型查"设计——将来加附魔、耐久、自定义名时不用
 * 改 ItemStack 的布局。
 */
class DataComponentMap {
public:
    /**
     * \param type 组件类型。
     * \param value 整数值。
     */
    void set(DataComponentType type, int value) { m_ints[type] = value; }

    /**
     * \param type 组件类型。
     * \returns 值指针；没有该组件时返回 nullptr。
     */
    const int* get(DataComponentType type) const {
        auto it = m_ints.find(type);
        return it == m_ints.end() ? nullptr : &it->second;
    }

    /**
     * \param type 组件类型。
     * \returns 是否有该组件。
     */
    bool has(DataComponentType type) const { return m_ints.count(type) > 0; }

private:
    std::map<DataComponentType, int> m_ints;
};

/**
 * 一格物品堆叠。
 *
 * `type` 是 `ItemId`，不是 `BlockId`。想知道它能不能放成方块，查
 * `ItemDefinition::placeBlock`。
 */
struct ItemStack {
    ItemId type = NO_ITEM;      /**< 物品 id。 */
    int count = 0;              /**< 数量。 */
    DataComponentMap components;/**< 组件。 */

    /**
     * \returns 最大堆叠数；组件表里没有时按 64。
     */
    [[nodiscard]] int getMaxStackSize() const {
        if (auto* v = components.get(DataComponentType::MaxStackSize))
            return *v;
        return 64;
    }

    /**
     * \returns 这一格是否为空。
     */
    [[nodiscard]] bool isEmpty() const { return type == NO_ITEM || count <= 0; }
};

/**
 * 创建物品堆叠，并把 max_stack_size 快照进组件表。
 *
 * 网络与存档只传 type + count，读回时再用 GameData 重新灌一次组件表——这样组件表
 * 永远不进序列化，加新组件也不会破坏旧存档。
 *
 * \param gameData 数据快照。
 * \param type 物品 id。
 * \param count 数量。
 * \returns 构造好的堆叠。
 */
inline ItemStack MakeItemStack(const GameData& gameData, ItemId type, int count = 1) {
    ItemStack s;
    s.type = type;
    s.count = count;
    if (type != NO_ITEM) {
        const auto& def = gameData.GetItem(type);
        s.components.set(DataComponentType::MaxStackSize, def.maxStackSize);
    }
    return s;
}

/**
 * 序列化/反序列化后重新对齐组件表（count 也会夹到 max 以内）。
 *
 * \param gameData 数据快照。
 * \param stack 要刷新的堆叠。
 */
inline void RefreshItemStackComponents(const GameData& gameData, ItemStack& stack) {
    if (stack.type == NO_ITEM) {
        stack.count = 0;
        return;
    }
    const auto& def = gameData.GetItem(stack.type);
    stack.components.set(DataComponentType::MaxStackSize, def.maxStackSize);
    if (stack.count > def.maxStackSize)
        stack.count = def.maxStackSize;
}

/**
 * 客户端 → 服务端：点击格子请求。
 */
struct ClickContainerPacket {
    int32_t stateId;  /**< 同步状态号。 */
    int16_t slot;     /**< 0-8 快捷栏，9-35 主背包，-1 表示丢弃鼠标物品。 */
    uint8_t button;   /**< 0 = 左键，1 = 右键。 */
    uint8_t mode;     /**< 0 = 普通点击，4 = 丢弃（Q）。 */
};

/**
 * 数据加载器。
 */
class DataLoader {
public:
    /**
     * 扫描 `<assetsRoot>` 下的数据包并构建只读快照。
     *
     * ```
     * data/blocks/<file>.json  → 方块表（条目 id 由文件路径决定，air 恒为 0）
     * data/items/<file>.json   → 独立物品表
     * lang/<file>.json         → 显示名语言表（可选，缺失不算错误）
     * ```
     *
     * 物品 id 分配顺序：先给 `providesItem` 的方块（按方块 id 顺序，即字典序），再给
     * `items/` 下的独立物品（按 ResourceLocation 字典序），均从 1 开始，0 保留给
     * `NO_ITEM`。
     *
     * 不抛异常、不打印，所有问题以 Diagnostic 返回。
     *
     * \param assetsRoot 资产根目录。
     * \param out 输出快照；失败时它可能只加载了一部分。
     * \returns 诊断列表，空表示没有任何问题。
     */
    static std::vector<Diagnostic> Load(const std::string& assetsRoot, GameData& out);
};

/**
 * 把诊断按级别写进日志。
 *
 * \param diagnostics 诊断列表。
 */
void LogDiagnostics(const std::vector<Diagnostic>& diagnostics);

}  // namespace mc
