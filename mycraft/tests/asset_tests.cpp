#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <MyCraft/asset.hpp>
#include <MyCraft/platform.hpp>

#include <cstddef>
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

std::byte pixel(const mc::Image& image, std::uint32_t x, std::uint32_t y, std::uint32_t channel) {
    const auto index = (static_cast<std::size_t>(y) * image.width + x) * 4 + channel;
    return image.rgba[index];
}

int component(const mc::Image& image, std::uint32_t x, std::uint32_t y, std::uint32_t channel) {
    return static_cast<int>(pixel(image, x, y, channel));
}

}  // namespace

TEST_CASE("loadImage：读取真实 PNG 并校验字节序") {
    const std::string path = std::string{MC_TEST_ASSETS_DIR} + "/checker_4x4.png";
    const auto image = mc::loadImage(path);
    REQUIRE(image.has_value());

    CHECK(image->valid());
    CHECK(image->width == 4);
    CHECK(image->height == 4);
    CHECK(image->rgba.size() == 4 * 4 * 4);

    // 第 0 行来自图片顶部：asset 层约定自上而下、不做翻转。
    CHECK(component(*image, 0, 0, 0) == 255);  // r
    CHECK(component(*image, 0, 0, 1) == 0);    // g
    CHECK(component(*image, 0, 0, 2) == 0);    // b
    CHECK(component(*image, 0, 0, 3) == 255);  // a

    CHECK(component(*image, 1, 0, 0) == 0);
    CHECK(component(*image, 1, 0, 1) == 255);

    CHECK(component(*image, 0, 1, 0) == 0);
    CHECK(component(*image, 0, 1, 2) == 255);

    CHECK(component(*image, 1, 1, 0) == 255);
    CHECK(component(*image, 1, 1, 1) == 255);
    CHECK(component(*image, 1, 1, 2) == 255);
}

TEST_CASE("loadImage：文件不存在返回错误而不是崩溃") {
    const auto image = mc::loadImage(std::string{MC_TEST_ASSETS_DIR} + "/does_not_exist.png");
    REQUIRE_FALSE(image.has_value());
    CHECK_FALSE(image.error().message.empty());
}

TEST_CASE("loadImage：伪造的 PNG 解码失败返回错误") {
    const auto dir = freshTempDir("mc-test-asset-corrupt");
    const auto path = (dir / "not_really.png").generic_string();
    REQUIRE(mc::writeFileText(path, "this is not a png").has_value());

    const auto image = mc::loadImage(path);
    REQUIRE_FALSE(image.has_value());
    CHECK_FALSE(image.error().message.empty());

    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
}
