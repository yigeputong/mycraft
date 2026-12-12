#include <SDL3/SDL_filesystem.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "MyCraft/core.hpp"
#include "MyCraft/data.hpp"
#include "MyCraft/platform.hpp"

using nlohmann::json;

namespace mc {
namespace {

constexpr std::uint64_t kFnvOffset = 1469598103934665603ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

std::string StripJsonExtension(const std::string& fileName) {
    return fileName.substr(0, fileName.size() - 5);
}

TintMode ParseTint(std::string_view s, const std::string& source, std::vector<Diagnostic>& diags) {
    if (s.empty() || s == "none") {
        return TintMode::None;
    }
    if (s == "grass") {
        return TintMode::Grass;
    }
    if (s == "foliage") {
        return TintMode::Foliage;
    }
    if (s == "water") {
        return TintMode::Water;
    }
    diags.push_back({
        .severity = Severity::Warning,
        .source = source,
        .message = "unknown tint \"" + std::string(s) + "\", fallback to none",
    });
    return TintMode::None;
}

ToolType ParseTool(std::string_view s, const std::string& source, std::vector<Diagnostic>& diags) {
    if (s.empty() || s == "none") {
        return ToolType::None;
    }
    if (s == "pickaxe") {
        return ToolType::Pickaxe;
    }
    if (s == "axe") {
        return ToolType::Axe;
    }
    if (s == "shovel") {
        return ToolType::Shovel;
    }
    if (s == "hoe") {
        return ToolType::Hoe;
    }
    if (s == "sword") {
        return ToolType::Sword;
    }
    diags.push_back({
        .severity = Severity::Warning,
        .source = source,
        .message = "unknown tool \"" + std::string(s) + "\", fallback to none",
    });
    return ToolType::None;
}

// 面片纹理支持两种写法： "stone"  或  { "tile": "grass_block_top", "tint": "grass" }
BlockFaceTex ReadFaceTex(const json& v, const std::string& source, std::vector<Diagnostic>& diags) {
    BlockFaceTex out;
    if (v.is_string()) {
        out.tile = v.get<std::string>();
    } else if (v.is_object()) {
        out.tile = v.value("tile", std::string{});
        out.tint = ParseTint(v.value("tint", std::string{"none"}), source, diags);
    } else {
        diags.push_back({
            .severity = Severity::Warning,
            .source = source,
            .message = "face texture must be a string or an object, ignored",
        });
    }
    return out;
}

// 收集目录下全部 .json，返回裸文件名（已排序）。目录不存在时返回空并给出诊断。
std::vector<std::string> CollectJsonFiles(const std::string& dir, const std::string& label,
                                          std::vector<Diagnostic>& diags) {
    std::vector<std::string> files;
    SDL_EnumerateDirectory(
        dir.c_str(),
        [](void* userdata, const char* /*dirname*/, const char* fname) -> SDL_EnumerationResult {
            auto* list = static_cast<std::vector<std::string>*>(userdata);
            std::string name(fname);
            if (name.size() > 5 && name.ends_with(".json")) {
                list->push_back(std::move(name));
            }
            return SDL_ENUM_CONTINUE;
        },
        &files);

    std::ranges::sort(files);
    if (files.empty()) {
        diags.push_back(
            {.severity = Severity::Warning, .source = label, .message = "no definition files found in " + dir});
    }
    return files;
}

bool ReadJsonFile(const std::string& fullPath, const std::string& fileName, json& out, std::vector<Diagnostic>& diags) {
    Expected<std::vector<std::byte>> raw = readFileBytes(fullPath);
    if (!raw) {
        diags.push_back(
            {.severity = Severity::Error, .source = fileName, .message = "cannot read file: " + raw.error().message});
        return false;
    }
    const std::string text(reinterpret_cast<const char*>(raw->data()), raw->size());
    // 引擎关闭异常：先用 accept() 预校验，parse(..., false) 再返回 discarded，
    // 坏 JSON 走诊断而不是抛异常。
    if (!json::accept(text)) {
        diags.push_back({.severity = Severity::Error, .source = fileName, .message = "JSON parse error: 不是合法 JSON"});
        return false;
    }
    out = json::parse(text, nullptr, false);
    if (out.is_discarded()) {
        diags.push_back({.severity = Severity::Error, .source = fileName, .message = "JSON parse error: 解析失败"});
        return false;
    }
    return true;
}

bool ParseOneBlock(const std::string& fullPath, const std::string& fileName, BlockDefinition& def,
                   std::vector<Diagnostic>& diags) {
    json j;
    if (!ReadJsonFile(fullPath, fileName, j, diags)) {
        return false;
    }

    if (j.contains("id") || j.contains("name")) {
        diags.push_back({
            .severity = Severity::Info,
            .source = fileName,
            .message = "legacy field 'id'/'name' ignored; identity comes from the file path",
        });
    }

    def.displayName = j.value("display_name", def.location.path);
    def.providesItem = j.value("item", true);

    if (!j.contains("render") || !j["render"].is_object()) {
        diags.push_back({.severity = Severity::Error, .source = fileName, .message = "missing \"render\" object"});
        return false;
    }
    const json& r = j["render"];
    if (r.contains("tiles") && r["tiles"].is_object()) {
        const json& t = r["tiles"];
        if (t.contains("all")) {
            def.render.all = ReadFaceTex(t["all"], fileName, diags);
        }
        if (t.contains("top")) {
            def.render.top = ReadFaceTex(t["top"], fileName, diags);
        }
        if (t.contains("bottom")) {
            def.render.bottom = ReadFaceTex(t["bottom"], fileName, diags);
        }
        if (t.contains("side")) {
            def.render.side = ReadFaceTex(t["side"], fileName, diags);
        }
    }
    def.render.isOpaque = r.value("opaque", true);
    def.render.isCross = r.value("cross", false);
    def.render.isLiquid = r.value("liquid", false);
    def.render.isLeaves = r.value("leaves", false);
    def.render.luminance = r.value("luminance", 0);

    if (!j.contains("properties") || !j["properties"].is_object()) {
        diags.push_back({.severity = Severity::Error, .source = fileName, .message = "missing \"properties\" object"});
        return false;
    }
    const json& p = j["properties"];
    def.props.isSolid = p.value("solid", true);
    def.props.hardness = p.value("hardness", 0.0F);
    def.props.bestTool = ParseTool(p.value("tool", std::string{"none"}), fileName, diags);
    def.props.harvestTier = p.value("harvest_tier", 0);

    if (def.render.luminance < 0 || def.render.luminance > 15) {
        diags.push_back(
            {.severity = Severity::Warning, .source = fileName, .message = "luminance outside [0,15], clamped"});
        def.render.luminance = std::clamp(def.render.luminance, 0, 15);
    }

    const bool hasAnyTile = !def.render.all.tile.empty() || !def.render.top.tile.empty() ||
                            !def.render.bottom.tile.empty() || !def.render.side.tile.empty();
    if (!hasAnyTile && def.location.path != "air") {
        diags.push_back({.severity = Severity::Warning, .source = fileName, .message = "no face texture declared"});
    }

    return true;
}

bool ParseOneItem(const std::string& fullPath, const std::string& fileName, ItemDefinition& def,
                  std::string& placeBlockName, std::vector<Diagnostic>& diags) {
    json j;
    if (!ReadJsonFile(fullPath, fileName, j, diags)) {
        return false;
    }

    if (j.contains("id") || j.contains("name")) {
        diags.push_back({
            .severity = Severity::Info,
            .source = fileName,
            .message = "legacy field 'id'/'name' ignored; identity comes from the file path",
        });
    }

    def.displayName = j.value("display_name", std::string{});
    def.maxStackSize = j.value("max_stack_size", 64);
    placeBlockName = j.value("place_block", std::string{});

    if (def.maxStackSize < 1 || def.maxStackSize > 65535) {
        diags.push_back({
            .severity = Severity::Warning,
            .source = fileName,
            .message = "max_stack_size outside [1,65535], clamped",
        });
        def.maxStackSize = std::clamp(def.maxStackSize, 1, 65535);
    }

    return true;
}

BlockDefinition MakeDefaultAir() {
    BlockDefinition air;
    air.location = ResourceLocation{"mycraft", "air"};
    air.displayName = "Air";
    air.render.isOpaque = false;
    air.render.isCross = false;
    air.render.isLiquid = false;
    air.props.isSolid = false;
    air.props.hardness = 0.0F;
    air.providesItem = false;
    return air;
}

void HashMix(std::uint64_t& hash, std::string_view text) {
    for (unsigned char const ch : text) {
        hash ^= ch;
        hash *= kFnvPrime;
    }
    hash ^= 0xFFU;
    hash *= kFnvPrime;
}

std::string JoinParts(std::initializer_list<std::string_view> parts) {
    std::size_t total = 0;
    for (std::string_view const part : parts) {
        total += part.size();
    }

    std::string out;
    out.reserve(total);
    for (std::string_view const part : parts) {
        out.append(part);
    }
    return out;
}

}  // namespace

std::vector<Diagnostic> DataLoader::Load(const std::string& assetsRoot, GameData& out) {
    std::vector<Diagnostic> diags;
    out.Reset();

    std::string root = assetsRoot;
    if (!root.empty() && root.back() == '/') {
        root.pop_back();
    }

    // 移动端资源在 APK 里没有 "assets/" 前缀
    auto const resolveDir = [&](const std::string& rel) {
        std::string dir = root + "/" + rel;
        if (isMobile() && dir.starts_with("assets/")) {
            dir.erase(0, 7);
        }
        return dir;
    };

    // ==================== 方块 ====================
    const std::string blocksDir = resolveDir("data/blocks");
    std::vector<std::string> const blockFiles = CollectJsonFiles(blocksDir, "blocks", diags);

    std::vector<BlockDefinition> parsedBlocks;
    parsedBlocks.reserve(blockFiles.size());
    for (const auto& file : blockFiles) {
        BlockDefinition def;
        def.location = ResourceLocation{"mycraft", StripJsonExtension(file)};
        // 第二个参数只用于诊断定位：传相对路径，否则 "stick.json: missing render"
        // 会让人以为是方块解析器出了问题，而不是这个文件放错了目录。
        if (ParseOneBlock(JoinParts({blocksDir, "/", file}), JoinParts({"data/blocks/", file}), def, diags)) {
            parsedBlocks.push_back(std::move(def));
        }
    }

    if (parsedBlocks.empty()) {
        diags.push_back({
            .severity = Severity::Error,
            .source = blocksDir,
            .message = "no usable block definitions; refusing to continue",
        });
        return diags;
    }

    // air 必须占 0
    auto const airIt =
        std::ranges::find_if(parsedBlocks, [](const BlockDefinition& d) { return d.location.path == "air"; });

    BlockDefinition air = MakeDefaultAir();
    if (airIt != parsedBlocks.end()) {
        air = std::move(*airIt);
        air.providesItem = false;
        parsedBlocks.erase(airIt);
    } else {
        diags.push_back(
            {.severity = Severity::Warning, .source = "blocks", .message = "air.json missing, synthesized a default"});
    }

    std::ranges::sort(parsedBlocks, [](const BlockDefinition& a, const BlockDefinition& b) {
        return a.location.toString() < b.location.toString();
    });

    std::vector<BlockDefinition> orderedBlocks;
    orderedBlocks.reserve(parsedBlocks.size() + 1);
    orderedBlocks.push_back(std::move(air));
    for (auto& def : parsedBlocks) {
        orderedBlocks.push_back(std::move(def));
    }

    out.m_blocks = std::move(orderedBlocks);
    out.m_sortedIds.reserve(out.m_blocks.size());
    out.m_byLocation.reserve(out.m_blocks.size());
    for (std::size_t i = 0; i < out.m_blocks.size(); ++i) {
        out.m_blocks[i].id = static_cast<BlockId>(i);
        out.m_byLocation.emplace(out.m_blocks[i].location, static_cast<BlockId>(i));
        out.m_sortedIds.push_back(static_cast<BlockId>(i));
    }

    if (out.m_blocks.size() > static_cast<std::size_t>(UNKNOWN_ID)) {
        diags.push_back({
            .severity = Severity::Error,
            .source = "blocks",
            .message = "block count exceeds BlockId capacity; ids truncated",
        });
    }

    // ==================== 物品 ====================
    out.m_items.clear();
    out.m_items.push_back(ItemDefinition{});  // [0] = NO_ITEM 占位，location 为空
    out.m_itemByLocation.clear();
    out.m_sortedItemIds.clear();
    out.m_blockToItem.assign(out.m_blocks.size(), NO_ITEM);

    ItemId nextItem = 1;

    // 1) 方块自动生成物品，按方块 id 顺序（air 与 providesItem=false 跳过）
    for (const auto& block : out.m_blocks) {
        if (block.id == AIR_ID || !block.providesItem) {
            continue;
        }

        ItemDefinition item;
        item.id = nextItem;
        item.location = block.location;
        item.displayName = block.displayName;
        item.placeBlock = block.id;
        item.maxStackSize = 64;

        out.m_items.push_back(std::move(item));
        out.m_itemByLocation.emplace(out.m_items.back().location.toString(), nextItem);
        out.m_blockToItem[block.id] = nextItem;
        ++nextItem;
    }

    // 2) data/items 下的独立物品，按 ResourceLocation 字典序
    const std::string itemsDir = resolveDir("data/items");
    std::vector<std::string> const itemFiles = CollectJsonFiles(itemsDir, "items", diags);

    struct PendingItem {
        ItemDefinition def;
        std::string placeBlockName;
    };
    std::vector<PendingItem> pendingItems;
    pendingItems.reserve(itemFiles.size());
    for (const auto& file : itemFiles) {
        PendingItem pending;
        pending.def.location = ResourceLocation{"mycraft", StripJsonExtension(file)};
        if (ParseOneItem(JoinParts({itemsDir, "/", file}), JoinParts({"data/items/", file}), pending.def,
                         pending.placeBlockName, diags)) {
            pendingItems.push_back(std::move(pending));
        }
    }

    std::ranges::sort(pendingItems, [](const PendingItem& a, const PendingItem& b) {
        return a.def.location.toString() < b.def.location.toString();
    });

    for (auto& pending : pendingItems) {
        const std::string locStr = pending.def.location.toString();
        if (pending.def.location.path == "air") {
            diags.push_back(
                {.severity = Severity::Warning, .source = locStr, .message = "items/air.json is meaningless; ignored"});
            continue;
        }
        if (out.m_itemByLocation.contains(locStr)) {
            diags.push_back({
                .severity = Severity::Error,
                .source = locStr,
                .message = "item id collides with an auto-generated block item; ignored",
            });
            continue;
        }

        if (!pending.placeBlockName.empty()) {
            const BlockDefinition& target = out.Get(pending.placeBlockName);
            if (target.id == UNKNOWN_ID) {
                diags.push_back({
                    .severity = Severity::Warning,
                    .source = locStr,
                    .message =
                        "place_block \"" + pending.placeBlockName + "\" does not exist; item becomes unplaceable",
                });
            } else {
                pending.def.placeBlock = target.id;
            }
        }

        pending.def.id = nextItem;
        out.m_items.push_back(std::move(pending.def));
        out.m_itemByLocation.emplace(locStr, nextItem);
        ++nextItem;
    }

    if (out.m_items.size() > static_cast<std::size_t>(0xFFFF)) {
        diags.push_back({
            .severity = Severity::Error,
            .source = "items",
            .message = "item count exceeds ItemId capacity; ids truncated",
        });
    }

    for (ItemId id = 1; id < static_cast<ItemId>(out.m_items.size()); ++id) {
        out.m_sortedItemIds.push_back(id);
    }

    // ==================== 语言表 ====================
    // 每个 <code>.json 是一张完整语言表，加载期全部读入内存；
    // 运行期切语言只是换一个 unordered_map 的入口，不需要重新读盘。
    const std::string langDir = resolveDir("lang");
    std::vector<std::string> const langFiles = CollectJsonFiles(langDir, "lang", diags);
    for (const auto& file : langFiles) {
        const std::string label = JoinParts({"lang/", file});
        json j;
        if (!ReadJsonFile(JoinParts({langDir, "/", file}), label, j, diags)) {
            continue;
        }
        if (!j.is_object()) {
            diags.push_back({
                .severity = Severity::Warning,
                .source = label,
                .message = "language file must be a JSON object of key -> text",
            });
            continue;
        }

        GameData::LangTable table;
        table.reserve(j.size());
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (it.value().is_string()) {
                table.emplace(it.key(), it.value().get<std::string>());
            }
        }
        out.m_languages[StripJsonExtension(file)] = std::move(table);
    }

    out.m_languageCodes.reserve(out.m_languages.size());
    for (const auto& [code, table] : out.m_languages) {
        out.m_languageCodes.push_back(code);
    }
    std::ranges::sort(out.m_languageCodes);

    // 默认语言：中文优先（开发语言），其次英文，再其次字典序第一个。
    for (const char* preferred : {"en_us"}) {
        if (out.m_languages.contains(preferred)) {
            out.m_languageCode = preferred;
            break;
        }
    }
    if (out.m_languageCode.empty() && !out.m_languageCodes.empty()) {
        out.m_languageCode = out.m_languageCodes.front();
    }

    // ==================== 哈希 ====================
    std::uint64_t hash = kFnvOffset;
    for (const auto& def : out.m_blocks) {
        HashMix(hash, def.location.toString());
    }
    for (std::size_t i = 1; i < out.m_items.size(); ++i) {
        HashMix(hash, out.m_items[i].location.toString());
        HashMix(hash, std::to_string(out.m_items[i].maxStackSize));
        HashMix(hash, std::to_string(static_cast<unsigned>(out.m_items[i].placeBlock)));
    }
    out.m_hash = hash;

    return diags;
}

void LogDiagnostics(const std::vector<Diagnostic>& diagnostics) {
    const Logger log{"data"};
    for (const auto& d : diagnostics) {
        switch (d.severity) {
            case Severity::Error:
                log.error("[Data] {}: {}", d.source, d.message);
                break;
            case Severity::Warning:
                log.warn("[Data] {}: {}", d.source, d.message);
                break;
            case Severity::Info:
                log.info("[Data] {}: {}", d.source, d.message);
                break;
        }
    }
}

}  // namespace mc