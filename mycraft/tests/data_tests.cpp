#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <MyCraft/data.hpp>
#include <MyCraft/platform.hpp>
#include <algorithm>
#include <doctest/doctest.h>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::filesystem::path freshTempDir(std::string_view name) {
    const auto dir = std::filesystem::temp_directory_path() / std::string{name};
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    std::filesystem::create_directories(dir, ignored);
    return dir;
}

void writeJson(const std::filesystem::path& file, std::string_view content) {
    const auto status = mc::writeFileText(file.generic_string(), content);
    REQUIRE(status.has_value());
}

std::size_t errorCount(const std::vector<mc::Diagnostic>& diags) {
    return std::ranges::count_if(diags,
                                 [](const mc::Diagnostic& diag) { return diag.severity == mc::Severity::Error; });
}

}  // namespace

TEST_CASE("DataLoader：缺少 properties 的文件被安全拒绝") {
    const auto root = freshTempDir("mc-test-data-missing-properties");
    writeJson(root / "data/blocks/stone.json", R"({"render":{"tiles":{"all":"block/stone"}}})");

    mc::GameData data;
    const auto diags = mc::DataLoader::Load(root.generic_string(), data);
    CHECK(errorCount(diags) >= 1);
    CHECK_FALSE(data.IsLoaded());
    CHECK(data.Count() == 0);

    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
}

TEST_CASE("DataLoader：缺少 render 的文件被安全拒绝") {
    const auto root = freshTempDir("mc-test-data-missing-render");
    writeJson(root / "data/blocks/stone.json", R"({"properties":{"solid":true}})");

    mc::GameData data;
    const auto diags = mc::DataLoader::Load(root.generic_string(), data);
    CHECK(errorCount(diags) >= 1);
    CHECK_FALSE(data.IsLoaded());

    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
}

TEST_CASE("DataLoader：没有任何可解析方块时拒绝开局") {
    const auto root = freshTempDir("mc-test-data-empty-blocks");
    std::error_code ignored;
    std::filesystem::create_directories(root / "data/blocks", ignored);

    mc::GameData data;
    const auto diags = mc::DataLoader::Load(root.generic_string(), data);
    CHECK(errorCount(diags) >= 1);
    CHECK_FALSE(data.IsLoaded());
    CHECK(data.Count() == 0);

    std::filesystem::remove_all(root, ignored);
}

TEST_CASE("DataLoader：最小合法方块表加载成功") {
    const auto root = freshTempDir("mc-test-data-minimal-valid");
    writeJson(root / "data/blocks/stone.json",
              R"({"render":{"tiles":{"all":"block/stone"}},"properties":{"solid":true}})");

    mc::GameData data;
    const auto diags = mc::DataLoader::Load(root.generic_string(), data);

    for (const auto& diag : diags) {
        if (diag.severity == mc::Severity::Error) {
            FAIL("unexpected load error: " << diag.source << ": " << diag.message);
        }
    }

    CHECK(data.IsLoaded());
    // air 由加载器补成 id 0，stone 是 id 1。
    CHECK(data.Count() == 2);
    CHECK(data.IsSolid(1));
    CHECK_FALSE(data.IsSolid(mc::AIR_ID));

    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
}
