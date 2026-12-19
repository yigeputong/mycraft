// WorldStore 的目录枚举：scanWorlds 列表与 deleteWorld 递归删除共用 listDirectory。
// 这条回归针对"目录存在但被当普通文件探测，导致世界列表永远为空"。

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <MyCraft/core.hpp>
#include <MyCraft/platform.hpp>
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <doctest/doctest.h>
#include <nlohmann/json.hpp>
#include <string>

#include "game/app/WorldStore.h"

// AppSettings.cpp 会同时定义 UI 日志等重依赖，不适合拖进单测；这里只补 WorldStore
// 用到的可写目录解析，行为与 AppSettings.cpp 的实现一致。
namespace game::app {
[[nodiscard]] std::string resolveWritable(std::string_view relative) {
    return mc::pathJoin(mc::executableDirectory(), relative);
}
}  // namespace game::app

TEST_CASE("world store 列出并递归删除 saves 下的世界目录") {
    const std::string id = "mc_test_world_" + std::to_string(SDL_GetPerformanceCounter());
    const std::string directory = mc::pathJoin(mc::pathJoin(mc::executableDirectory(), "saves"), id);
    const std::string nested = mc::pathJoin(directory, "blocks");

    REQUIRE(mc::ensureDirectory(nested));
    nlohmann::json meta;
    meta["name"] = "directory list regression";
    meta["seed"] = 42U;
    meta["lastPlayed"] = 0;
    REQUIRE(mc::writeFileText(mc::pathJoin(directory, "level.json"), meta.dump(2)));

    const std::vector<game::ui::WorldEntry> worlds = game::app::scanWorlds();
    const auto found = std::find_if(worlds.begin(), worlds.end(), [&](const auto& entry) { return entry.id == id; });
    REQUIRE(found != worlds.end());
    CHECK(found->name == "directory list regression");
    CHECK(found->seed == 42U);

    CHECK(game::app::deleteWorld(id));
    CHECK_FALSE(mc::directoryExists(directory));
    const std::vector<game::ui::WorldEntry> after = game::app::scanWorlds();
    CHECK(std::none_of(after.begin(), after.end(), [&](const auto& entry) { return entry.id == id; }));
}
