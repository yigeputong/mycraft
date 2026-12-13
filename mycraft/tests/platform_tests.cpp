#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <MyCraft/platform.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <doctest/doctest.h>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

std::filesystem::path freshTempDir(std::string_view name) {
    const auto dir = std::filesystem::temp_directory_path() / std::string{name};
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    std::filesystem::create_directories(dir, ignored);
    return dir;
}

}  // namespace

TEST_CASE("pathJoin：空目录 / 补分隔符") {
    CHECK(mc::pathJoin("", "a") == "a");
    CHECK(mc::pathJoin("dir", "a") == "dir/a");
    CHECK(mc::pathJoin("dir/", "a") == "dir/a");
}

TEST_CASE("pathFileName / pathParent") {
    CHECK(mc::pathFileName("a/b/c.txt") == "c.txt");
    CHECK(mc::pathFileName("c.txt") == "c.txt");
    CHECK(mc::pathFileName("/c.txt") == "c.txt");

    CHECK(mc::pathParent("a/b/c.txt") == "a/b");
    CHECK(mc::pathParent("c.txt").empty());
    CHECK(mc::pathParent("/c.txt") == "/");
}

TEST_CASE("pathExtension：只认文件名里的最后一个点") {
    CHECK(mc::pathExtension("c.txt") == ".txt");
    CHECK(mc::pathExtension("dir/c.TXT") == ".TXT");
    CHECK(mc::pathExtension("archive.tar.gz") == ".gz");
    CHECK(mc::pathExtension(".gitignore").empty());
    CHECK(mc::pathExtension("noext").empty());
    CHECK(mc::pathExtension("dir.v2/name").empty());
}

TEST_CASE("pathIsAbsolute：Windows 驱动器 / UNC / 根路径") {
    if constexpr (mc::kPlatformWindows) {
        // 注意：这些用例只在 Windows 上成立，测试文件里允许用平台宏。
        CHECK(mc::pathIsAbsolute("C:/x"));
        CHECK(mc::pathIsAbsolute("C:\\x"));
        CHECK(mc::pathIsAbsolute("C:/"));
        CHECK(mc::pathIsAbsolute("//server/share"));
        CHECK(mc::pathIsAbsolute("\\\\server\\share"));
        CHECK_FALSE(mc::pathIsAbsolute("C:x"));
        CHECK_FALSE(mc::pathIsAbsolute("x/y"));
        CHECK_FALSE(mc::pathIsAbsolute(""));
    }
    CHECK(mc::pathIsAbsolute("/x"));
}

TEST_CASE("resolvePath：相对路径落在可执行文件目录下") {
    const std::string executable = mc::executableDirectory();
    const std::string resolved = mc::resolvePath("rel/file.txt");
    CHECK(mc::pathIsAbsolute(resolved));
    CHECK(resolved == mc::pathJoin(executable, "rel/file.txt"));

    // 已经是绝对路径的输入原样返回（只做斜杠归一化）。
    // 盘符路径在 Linux 上不是绝对路径，按平台分别断言。
    if constexpr (mc::kPlatformWindows) {
        CHECK(mc::resolvePath("C:/abs/file.txt") == "C:/abs/file.txt");
    } else {
        CHECK(mc::resolvePath("/abs/file.txt") == "/abs/file.txt");
    }
}

TEST_CASE("Clock / nowNanoseconds：单调递增") {
    const std::uint64_t first = mc::nowNanoseconds();
    std::this_thread::sleep_for(std::chrono::milliseconds{2});
    const std::uint64_t second = mc::nowNanoseconds();
    CHECK(second >= first);

    mc::Clock clock;
    const std::uint64_t tick_a = clock.tickNanoseconds();
    const std::uint64_t elapsed_a = clock.elapsedNanoseconds();
    std::this_thread::sleep_for(std::chrono::milliseconds{2});
    const std::uint64_t tick_b = clock.tickNanoseconds();
    const std::uint64_t elapsed_b = clock.elapsedNanoseconds();
    CHECK(tick_b >= tick_a);
    CHECK(elapsed_b >= elapsed_a);

    clock.reset();
    const std::uint64_t reset_elapsed = clock.elapsedNanoseconds();
    CHECK(reset_elapsed < 1'000'000);  // reset 后几乎为 0（第一次 tick 前可能已有极小的设置开销）。
    CHECK(clock.elapsedSeconds() < 0.01);
}

TEST_CASE("文件读写：自动建目录、原子写、删除") {
    const auto dir = freshTempDir("mc-test-platform-files");
    const std::string root = dir.generic_string();

    const std::string text_path = mc::pathJoin(root, "a/b.txt");
    REQUIRE(mc::writeFileText(text_path, "hello").has_value());
    CHECK(mc::fileExists(text_path));
    CHECK_FALSE(mc::directoryExists(text_path));

    const auto text = mc::readFileText(text_path);
    REQUIRE(text.has_value());
    CHECK(*text == "hello");

    const std::string atomic_path = mc::pathJoin(root, "a/atomic.txt");
    REQUIRE(mc::writeFileAtomic(atomic_path, "v1").has_value());
    CHECK(*mc::readFileText(atomic_path) == "v1");

    const auto files = mc::listFiles(mc::pathJoin(root, "a"), ".txt");
    REQUIRE(files.has_value());
    CHECK(files->size() == 2);

    const auto bytes_path = mc::pathJoin(root, "a/bytes.bin");
    const std::vector<std::byte> bytes{std::byte{0x01}, std::byte{0x02}, std::byte{0x03}};
    REQUIRE(mc::writeFileBytes(bytes_path, bytes).has_value());
    const auto read_back = mc::readFileBytes(bytes_path);
    REQUIRE(read_back.has_value());
    CHECK(*read_back == bytes);

    REQUIRE(mc::removeFile(text_path).has_value());
    CHECK_FALSE(mc::fileExists(text_path));
    // 删除不存在的文件也返回成功：调用方常在"可能已经没了"的路径上清理。
    CHECK(mc::removeFile(text_path).has_value());

    CHECK(mc::directoryExists(mc::pathJoin(root, "a")));
    REQUIRE(mc::ensureDirectory(mc::pathJoin(root, "c/d/e")).has_value());
    CHECK(mc::directoryExists(mc::pathJoin(root, "c/d/e")));

    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
}
