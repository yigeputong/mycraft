#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <MyCraft/core.hpp>
#include <MyCraft/platform.hpp>

#include <filesystem>
#include <memory>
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

class LineSink final : public mc::LogSink {
public:
    void write(mc::LogLevel, std::string_view line) override { lines.emplace_back(line); }

    std::vector<std::string> lines;
};

}  // namespace

TEST_CASE("Error：构造与 errorText") {
    const mc::Error error{"boom"};
    CHECK(error.message == "boom");
    CHECK(std::string_view{mc::errorText(error)} == "boom");

    // 默认构造也要能安全地取文本指针（空串而不是 nullptr）。
    const mc::Error empty;
    CHECK(mc::errorText(empty) != nullptr);
    CHECK(std::string_view{mc::errorText(empty)}.empty());
}

TEST_CASE("Expected：成功值与失败值") {
    const mc::Expected<int> value = 42;
    REQUIRE(value.has_value());
    CHECK(*value == 42);

    const mc::Expected<int> failed = mc::failAs<int>("bad input");
    REQUIRE_FALSE(failed.has_value());
    CHECK(std::string_view{mc::errorText(failed.error())} == "bad input");
}

TEST_CASE("Expected：and_then / or_else 传播") {
    const auto doubled = mc::Expected<int>{21}.and_then(
        [](int value) { return mc::Expected<int>{value * 2}; });
    REQUIRE(doubled.has_value());
    CHECK(*doubled == 42);

    bool or_else_called = false;
    const auto failed = mc::failAs<int>("nope")
                            .and_then([](int value) { return mc::Expected<int>{value}; })
                            .or_else([&or_else_called](const mc::Error&) {
                                or_else_called = true;
                                return mc::Expected<int>{0};
                            });
    REQUIRE(failed.has_value());
    CHECK(*failed == 0);
    CHECK(or_else_called);
}

TEST_CASE("Logger：级别过滤（Trace 不输出，Fatal 输出）") {
    mc::Logger logger{"unittest", mc::LogLevel::Warn};
    CHECK(logger.module() == "unittest");
    CHECK(logger.level() == mc::LogLevel::Warn);
    CHECK_FALSE(logger.enabled(mc::LogLevel::Debug));
    CHECK_FALSE(logger.enabled(mc::LogLevel::Info));
    CHECK(logger.enabled(mc::LogLevel::Warn));
    CHECK(logger.enabled(mc::LogLevel::Fatal));

    logger.setLevel(mc::LogLevel::Debug);
    CHECK(logger.enabled(mc::LogLevel::Debug));

    auto sink = std::make_shared<LineSink>();
    mc::addSink(sink);

    logger.setLevel(mc::LogLevel::Info);
    logger.debug("filtered {}", 1);
    logger.info("kept {}", 7);
    logger.fatal("fatal {}", 9);
    mc::flushSinks();
    mc::removeAllSinks();

    REQUIRE(sink->lines.size() == 2);
    CHECK(sink->lines[0].find("kept 7") != std::string::npos);
    CHECK(sink->lines[0].find("[unittest]") != std::string::npos);
    CHECK(sink->lines[0].find("INFO") != std::string::npos);
    CHECK(sink->lines[1].find("fatal 9") != std::string::npos);
    CHECK(sink->lines[1].find("FATAL") != std::string::npos);
}

TEST_CASE("Logger：FileSink 写临时文件") {
    const auto dir = freshTempDir("mc-test-core-log");
    const auto file = (dir / "engine.log").string();

    {
        auto sink = std::make_shared<mc::FileSink>(file);
        REQUIRE(sink->valid());
        mc::addSink(sink);

        mc::Logger logger{"sink", mc::LogLevel::Info};
        logger.info("hello {}", 42);
        logger.warn("careful");
        mc::flushSinks();
        mc::removeAllSinks();
    }

    const auto text = mc::readFileText(file);
    REQUIRE(text.has_value());
    CHECK(text->find("hello 42") != std::string::npos);
    CHECK(text->find("careful") != std::string::npos);
    CHECK(text->find("WARN") != std::string::npos);

    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
}

TEST_CASE("init / shutdown：配置记录与幂等") {
    mc::Config config;
    config.app_name = "mc-test-core";
    config.org_name = "org.mycraft.tests";
    config.assets_root = "test-assets";
    config.features = mc::Feature::None;
    config.log_level = mc::LogLevel::Error;

    const auto status = mc::init(config);
    REQUIRE(status.has_value());
    CHECK(mc::initialized());
    CHECK(mc::features() == mc::Feature::None);
    CHECK(mc::config().app_name == "mc-test-core");
    CHECK(mc::config().assets_root == "test-assets");

    mc::shutdown();
    CHECK_FALSE(mc::initialized());

    // 幂等：再关一次不该崩。
    mc::shutdown();
    CHECK_FALSE(mc::initialized());
}
