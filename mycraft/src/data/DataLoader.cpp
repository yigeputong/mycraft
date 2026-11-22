#include "game/data/DataLoader.h"

#include <SDL3/SDL_filesystem.h>
#include <algorithm>
#include <exception>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>

#include "Engine/tool/FileTool.h"
#include "Engine/tool/Log.h"
#include "Engine/tool/Platform.h"

#include "game/core/BlockTypes.h"
#include "game/data/GameData.h"

using nlohmann::json;

namespace game::data {
namespace {

constexpr std::uint64_t kFnvOffset = 1469598103934665603ull;
constexpr std::uint64_t kFnvPrime = 1099511628211ull;

std::string StripJsonExtension(const std::string& fileName) {
    return fileName.substr(0, fileName.size() - 5);
}

TintMode ParseTint(std::string_view s, const std::string& source, std::vector<Diagnostic>& diags) {
    if (s.empty() || s == "none")
        return TintMode::None;
    if (s == "grass")
        return TintMode::Grass;
    if (s == "foliage")
        return TintMode::Foliage;
    if (s == "water")
        return TintMode::Water;
    diags.push_back({Severity::Warning, source, "unknown tint \"" + std::string(s) + "\", fallback to none"});
    return TintMode::None;
}

ToolType ParseTool(std::string_view s, const std::string& source, std::vector<Diagnostic>& diags) {
    if (s.empty() || s == "none")
        return ToolType::None;
    if (s == "pickaxe")
        return ToolType::Pickaxe;
    if (s == "axe")
        return ToolType::Axe;
    if (s == "shovel")
        return ToolType::Shovel;
    if (s == "hoe")
        return ToolType::Hoe;
    if (s == "sword")
        return ToolType::Sword;
    diags.push_back({Severity::Warning, source, "unknown tool \"" + std::string(s) + "\", fallback to none"});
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
        diags.push_back({Severity::Warning, source, "face texture must be a string or an object, ignored"});
    }
    return out;
}

bool ParseOneFile(const std::string& fullPath, const std::string& fileName, BlockDefinition& def,
                  std::vector<Diagnostic>& diags) {
    auto raw = Eng::tool::ReadFileToMemory(fullPath);
    if (raw.empty()) {
        diags.push_back({Severity::Error, fileName, "cannot read file"});
        return false;
    }

    json j;
    try {
        j = json::parse(raw.begin(), raw.end());
    } catch (const std::exception& e) {
        diags.push_back({Severity::Error, fileName, std::string("JSON parse error: ") + e.what()});
        return false;
    }

    if (j.contains("id") || j.contains("name")) {
        diags.push_back(
            {Severity::Info, fileName, "legacy field 'id'/'name' ignored; identity comes from the file path"});
    }

    def.displayName = j.value("display_name", def.location.path);

    if (!j.contains("render") || !j["render"].is_object()) {
        diags.push_back({Severity::Error, fileName, "missing \"render\" object"});
        return false;
    }
    const json& r = j["render"];
    if (r.contains("tiles") && r["tiles"].is_object()) {
        const json& t = r["tiles"];
        if (t.contains("all"))
            def.render.all = ReadFaceTex(t["all"], fileName, diags);
        if (t.contains("top"))
            def.render.top = ReadFaceTex(t["top"], fileName, diags);
        if (t.contains("bottom"))
            def.render.bottom = ReadFaceTex(t["bottom"], fileName, diags);
        if (t.contains("side"))
            def.render.side = ReadFaceTex(t["side"], fileName, diags);
    }
    def.render.isOpaque = r.value("opaque", true);
    def.render.isCross = r.value("cross", false);
    def.render.isLiquid = r.value("liquid", false);
    def.render.isLeaves = r.value("leaves", false);
    def.render.luminance = r.value("luminance", 0);

    if (!j.contains("properties") || !j["properties"].is_object()) {
        diags.push_back({Severity::Error, fileName, "missing \"properties\" object"});
        return false;
    }
    const json& p = j["properties"];
    def.props.isSolid = p.value("solid", true);
    def.props.hardness = p.value("hardness", 0.0f);
    def.props.bestTool = ParseTool(p.value("tool", std::string{"none"}), fileName, diags);
    def.props.harvestTier = p.value("harvest_tier", 0);

    if (def.render.luminance < 0 || def.render.luminance > 15) {
        diags.push_back({Severity::Warning, fileName, "luminance outside [0,15], clamped"});
        def.render.luminance = std::clamp(def.render.luminance, 0, 15);
    }

    const bool hasAnyTile = !def.render.all.tile.empty() || !def.render.top.tile.empty() ||
                            !def.render.bottom.tile.empty() || !def.render.side.tile.empty();
    if (!hasAnyTile && def.location.path != "air") {
        diags.push_back({Severity::Warning, fileName, "no face texture declared"});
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
    air.props.hardness = 0.0f;
    return air;
}

}  // namespace

std::vector<Diagnostic> DataLoader::Load(const std::string& assetsRoot, GameData& out) {
    std::vector<Diagnostic> diags;
    out.Reset();

    std::string dir = assetsRoot;
    if (!dir.empty() && dir.back() == '/')
        dir.pop_back();
    dir += "/data/blocks";

    std::string actualDir = dir;
    if (Eng::tool::IsMobilePlatform() && actualDir.rfind("assets/", 0) == 0) {
        actualDir.erase(0, 7);
    }

    std::vector<std::string> files;
    SDL_EnumerateDirectory(
        actualDir.c_str(),
        [](void* userdata, const char* /*dirname*/, const char* fname) -> SDL_EnumerationResult {
            auto* list = static_cast<std::vector<std::string>*>(userdata);
            std::string name(fname);
            if (name.size() > 5 && name.compare(name.size() - 5, 5, ".json") == 0) {
                list->push_back(std::move(name));
            }
            return SDL_ENUM_CONTINUE;
        },
        &files);

    if (files.empty()) {
        diags.push_back({Severity::Error, actualDir, "no block definition files found"});
        return diags;
    }

    std::sort(files.begin(), files.end());

    std::vector<BlockDefinition> parsed;
    parsed.reserve(files.size());
    for (const auto& file : files) {
        BlockDefinition def;
        def.location = ResourceLocation{"mycraft", StripJsonExtension(file)};
        const std::string fullPath = actualDir + "/" + file;
        if (ParseOneFile(fullPath, file, def, diags)) {
            parsed.push_back(std::move(def));
        }
    }

    if (parsed.empty()) {
        diags.push_back({Severity::Error, actualDir, "all block definitions failed to parse"});
        return diags;
    }

    // air 必须占 0
    auto airIt =
        std::find_if(parsed.begin(), parsed.end(), [](const BlockDefinition& d) { return d.location.path == "air"; });

    BlockDefinition air = MakeDefaultAir();
    if (airIt != parsed.end()) {
        air = std::move(*airIt);
        parsed.erase(airIt);
    } else {
        diags.push_back({Severity::Warning, "blocks", "air.json missing, synthesized a default"});
    }

    std::sort(parsed.begin(), parsed.end(), [](const BlockDefinition& a, const BlockDefinition& b) {
        return a.location.toString() < b.location.toString();
    });

    std::vector<BlockDefinition> ordered;
    ordered.reserve(parsed.size() + 1);
    air.id = AIR_ID;
    ordered.push_back(std::move(air));

    BlockId nextId = 1;
    for (auto& def : parsed) {
        def.id = nextId++;
        ordered.push_back(std::move(def));
    }

    // 构建快照
    out.m_blocks = std::move(ordered);
    out.m_sortedIds.reserve(out.m_blocks.size());
    for (std::size_t i = 0; i < out.m_blocks.size(); ++i) {
        out.m_blocks[i].id = static_cast<BlockId>(i);
        out.m_byLocation.emplace(out.m_blocks[i].location, static_cast<BlockId>(i));
        out.m_sortedIds.push_back(static_cast<BlockId>(i));
    }

    std::uint64_t hash = kFnvOffset;
    for (const auto& def : out.m_blocks) {
        for (unsigned char ch : def.location.toString()) {
            hash ^= ch;
            hash *= kFnvPrime;
        }
        hash ^= 0xFFu;
        hash *= kFnvPrime;
    }
    out.m_hash = hash;

    if (out.m_blocks.size() > static_cast<std::size_t>(UNKNOWN_ID)) {
        diags.push_back({Severity::Error, "blocks", "block count exceeds BlockId capacity; ids truncated"});
    }

    return diags;
}

void LogDiagnostics(const std::vector<Diagnostic>& diagnostics) {
    for (const auto& d : diagnostics) {
        switch (d.severity) {
            case Severity::Error:
                stLogError("[Data] " << d.source << ": " << d.message);
                break;
            case Severity::Warning:
                stLogWarning("[Data] " << d.source << ": " << d.message);
                break;
            case Severity::Info:
                stLogInfo("[Data] " << d.source << ": " << d.message);
                break;
        }
    }
}

}  // namespace game::data