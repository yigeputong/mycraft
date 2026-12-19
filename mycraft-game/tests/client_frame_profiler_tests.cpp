#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#include "game/client/FrameProfiler.h"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

namespace {

using mg::client::FrameProfiler;
using Stage = FrameProfiler::Stage;
using InitStage = FrameProfiler::InitStage;

constexpr std::array<std::string_view, 17> kStageNames = {
    "update", "world_switch", "debug",       "player",        "terrain",  "stream",
    "lod",    "sync_terrain", "autosave",    "interaction",   "entities", "network",
    "render", "begin_frame",  "build_scene", "submit_render", "poll",
};

[[nodiscard]] double field(const std::string& text, std::string_view name) {
    const std::string needle = std::string(name) + "=";
    const std::size_t position = text.find(needle);
    REQUIRE(position != std::string::npos);
    return std::stod(text.substr(position + needle.size()));
}

[[nodiscard]] bool finite(const std::string& text) {
    return text.find("nan") == std::string::npos && text.find("inf") == std::string::npos;
}

}  // namespace

TEST_CASE("FrameProfiler：默认关闭时 add/report 全部拒绝且不会累计") {
    FrameProfiler profiler;
    CHECK_FALSE(profiler.enabled());
    CHECK_FALSE(profiler.add(Stage::Update, 10.0));
    CHECK_FALSE(profiler.addInit(InitStage::WindowDevice, 3.0));
    for (int frame = 0; frame < 130; ++frame) {
        CHECK_FALSE(profiler.endFrame(16.0));
    }
    {
        FrameProfiler::StageScope scope(profiler, Stage::Player);
        FrameProfiler::InitScope init_scope(profiler, InitStage::RenderersUi);
    }
    CHECK_FALSE(profiler.flush());
    CHECK_FALSE(profiler.reportInit());
    CHECK_FALSE(profiler.enabled());
}

TEST_CASE("FrameProfiler：满 120 帧才报告，均值和最大值按阶段各自统计") {
    FrameProfiler profiler;
    profiler.setEnabled(true);
    for (int frame = 0; frame < 120; ++frame) {
        const double update = frame < 60 ? 1.0 : 3.0;
        REQUIRE(profiler.add(Stage::Update, update));
        REQUIRE(profiler.add(Stage::Player, static_cast<double>(frame) * 0.5));
        REQUIRE(profiler.add(Stage::Terrain, 0.0));
        REQUIRE(profiler.add(Stage::Poll, 0.25));
        const auto report = profiler.endFrame(frame == 0 ? 25.0 : 15.0);
        if (frame < 119) {
            CHECK_FALSE(report.has_value());
        } else {
            REQUIRE(report.has_value());
            const std::string& text = *report;
            CHECK(text.starts_with("profile: frame "));
            CHECK(finite(text));
            CHECK(field(text, "frames") == 120.0);
            CHECK(field(text, "frame_avg_ms") == doctest::Approx(15.083));
            CHECK(field(text, "frame_max_ms") == 25.0);
            CHECK(field(text, "update_avg_ms") == doctest::Approx(2.0));
            CHECK(field(text, "update_max_ms") == 3.0);
            CHECK(field(text, "player_avg_ms") == doctest::Approx(29.75));
            CHECK(field(text, "player_max_ms") == doctest::Approx(59.5));
            CHECK(field(text, "terrain_avg_ms") == 0.0);
            CHECK(field(text, "terrain_max_ms") == 0.0);
            CHECK(field(text, "poll_avg_ms") == 0.25);
            CHECK(field(text, "poll_max_ms") == 0.25);
            CHECK(field(text, "render_avg_ms") == 0.0);
            CHECK(field(text, "poll_max_ms") == 0.25);
            CHECK(field(text, "lod_avg_ms") == 0.0);
            CHECK(field(text, "lod_max_ms") == 0.0);
            CHECK(field(text, "network_avg_ms") == 0.0);
            CHECK(field(text, "network_max_ms") == 0.0);
            for (const std::string_view name : kStageNames) {
                CHECK(text.find(std::string(name) + "_avg_ms=") != std::string::npos);
                CHECK(text.find(std::string(name) + "_max_ms=") != std::string::npos);
            }
        }
    }
    // 报告之后窗口已清零：下一帧只属于下一个窗口。
    CHECK_FALSE(profiler.flush().has_value());
    for (int frame = 0; frame < 120; ++frame) {
        REQUIRE(profiler.add(Stage::Lod, 2.0));
        const auto report = profiler.endFrame(4.0);
        if (frame < 119) {
            CHECK_FALSE(report.has_value());
        } else {
            REQUIRE(report.has_value());
            CHECK(field(*report, "frames") == 120.0);
            CHECK(field(*report, "lod_avg_ms") == 2.0);
            CHECK(field(*report, "lod_max_ms") == 2.0);
            CHECK(field(*report, "update_avg_ms") == 0.0);
            CHECK(field(*report, "player_avg_ms") == 0.0);
            CHECK(field(*report, "poll_avg_ms") == 0.0);
        }
    }
}

TEST_CASE("FrameProfiler：残窗 flush 只含本窗未报告的样本") {
    FrameProfiler profiler;
    profiler.setEnabled(true);
    for (int frame = 0; frame < 125; ++frame) {
        REQUIRE(profiler.add(Stage::Update, frame < 120 ? 2.0 : 10.0));
        const auto report = profiler.endFrame(frame < 120 ? 4.0 : 8.0);
        if (frame == 119) {
            REQUIRE(report.has_value());
            CHECK(field(*report, "frames") == 120.0);
            CHECK(field(*report, "update_avg_ms") == 2.0);
        } else {
            CHECK_FALSE(report.has_value());
        }
    }
    const auto tail = profiler.flush();
    REQUIRE(tail.has_value());
    CHECK(tail->starts_with("profile: frame "));
    CHECK(field(*tail, "frames") == 5.0);
    CHECK(field(*tail, "frame_avg_ms") == 8.0);
    CHECK(field(*tail, "frame_max_ms") == 8.0);
    CHECK(field(*tail, "update_avg_ms") == 10.0);
    CHECK(field(*tail, "update_max_ms") == 10.0);
    CHECK(field(*tail, "player_avg_ms") == 0.0);
    CHECK(field(*tail, "player_max_ms") == 0.0);
    CHECK_FALSE(profiler.flush().has_value());
    REQUIRE(profiler.add(Stage::Network, 3.0));
    CHECK_FALSE(profiler.endFrame(1.0).has_value());
    const auto next = profiler.flush();
    REQUIRE(next.has_value());
    CHECK(field(*next, "frames") == 1.0);
    CHECK(field(*next, "network_avg_ms") == 3.0);
    CHECK(field(*next, "update_avg_ms") == 0.0);
}

TEST_CASE("FrameProfiler：重复关开清掉半窗，不同实例互不污染") {
    FrameProfiler profiler;
    FrameProfiler other;
    profiler.setEnabled(true);
    REQUIRE(profiler.add(Stage::Update, 10.0));
    CHECK_FALSE(profiler.endFrame(5.0).has_value());
    profiler.setEnabled(false);
    CHECK_FALSE(profiler.add(Stage::Player, 9.0));
    CHECK_FALSE(profiler.endFrame(5.0).has_value());
    CHECK_FALSE(profiler.flush().has_value());
    profiler.setEnabled(true);
    // 已经开启时再次开启不清掉本窗数据。
    REQUIRE(profiler.add(Stage::Player, 2.0));
    profiler.setEnabled(true);
    REQUIRE(profiler.add(Stage::Player, 2.0));
    CHECK_FALSE(profiler.endFrame(4.0).has_value());
    const auto first = profiler.flush();
    REQUIRE(first.has_value());
    CHECK(field(*first, "frames") == 1.0);
    CHECK(field(*first, "update_avg_ms") == 0.0);
    CHECK(field(*first, "player_avg_ms") == 4.0);
    CHECK(field(*first, "network_avg_ms") == 0.0);

    CHECK_FALSE(other.add(Stage::Network, 7.0));
    other.setEnabled(true);
    REQUIRE(other.add(Stage::Network, 7.0));
    CHECK_FALSE(other.endFrame(2.0).has_value());
    const auto other_report = other.flush();
    REQUIRE(other_report.has_value());
    CHECK(field(*other_report, "network_avg_ms") == 7.0);
    CHECK(field(*other_report, "player_avg_ms") == 0.0);
}

TEST_CASE("FrameProfiler：非法样本明确拒绝，不把 NaN/Inf 带进统计") {
    FrameProfiler profiler;
    profiler.setEnabled(true);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    CHECK_FALSE(profiler.add(Stage::Update, -1.0));
    CHECK_FALSE(profiler.add(Stage::Update, nan));
    CHECK_FALSE(profiler.add(Stage::Update, inf));
    CHECK_FALSE(profiler.add(static_cast<Stage>(255), 1.0));
    CHECK_FALSE(profiler.addInit(InitStage::WindowDevice, -1.0));
    CHECK_FALSE(profiler.addInit(InitStage::WindowDevice, nan));
    CHECK_FALSE(profiler.addInit(static_cast<InitStage>(255), 1.0));
    CHECK(profiler.add(Stage::Update, 4.0));
    CHECK(profiler.add(Stage::Terrain, 0.0));
    CHECK_FALSE(profiler.endFrame(-1.0).has_value());
    CHECK_FALSE(profiler.endFrame(nan).has_value());
    CHECK_FALSE(profiler.endFrame(inf).has_value());
    CHECK_FALSE(profiler.endFrame(2.0).has_value());
    CHECK(profiler.addInit(InitStage::WorldPlayer, 1.25));
    CHECK(profiler.addInit(InitStage::WorldPlayer, 0.0));
    const auto report = profiler.flush();
    REQUIRE(report.has_value());
    CHECK(finite(*report));
    CHECK(field(*report, "frames") == 4.0);
    CHECK(field(*report, "frame_avg_ms") == 0.5);
    CHECK(field(*report, "frame_max_ms") == 2.0);
    CHECK(field(*report, "update_avg_ms") == 1.0);
    CHECK(field(*report, "update_max_ms") == 4.0);
    CHECK(field(*report, "terrain_avg_ms") == 0.0);
    const auto init = profiler.reportInit();
    REQUIRE(init.has_value());
    CHECK(finite(*init));
    CHECK(*init ==
          "profile: init total_ms=1.250 window_device_ms=0.000 data_network_ms=0.000 world_player_ms=1.250 "
          "renderers_ui_ms=0.000");
}

TEST_CASE("FrameProfiler：初始化四段合计只报告一次，reset 后可重新统计") {
    FrameProfiler profiler;
    CHECK_FALSE(profiler.reportInit().has_value());
    CHECK_FALSE(profiler.addInit(InitStage::RenderersUi, 1.0));
    profiler.setEnabled(true);
    REQUIRE(profiler.addInit(InitStage::WindowDevice, 1.5));
    REQUIRE(profiler.addInit(InitStage::DataNetwork, 2.5));
    REQUIRE(profiler.addInit(InitStage::WorldPlayer, 3.5));
    REQUIRE(profiler.addInit(InitStage::RenderersUi, 4.5));
    const auto report = profiler.reportInit();
    REQUIRE(report.has_value());
    CHECK(*report ==
          "profile: init total_ms=12.000 window_device_ms=1.500 data_network_ms=2.500 world_player_ms=3.500 "
          "renderers_ui_ms=4.500");
    CHECK(field(*report, "total_ms") == 12.0);
    CHECK_FALSE(profiler.reportInit().has_value());
    REQUIRE(profiler.addInit(InitStage::WindowDevice, 9.0));
    CHECK_FALSE(profiler.reportInit().has_value());
    profiler.reset();
    const auto after_reset = profiler.reportInit();
    REQUIRE(after_reset.has_value());
    CHECK(field(*after_reset, "total_ms") == 0.0);
    CHECK(field(*after_reset, "window_device_ms") == 0.0);
    profiler.setEnabled(false);
    CHECK_FALSE(profiler.reportInit().has_value());
}

TEST_CASE("FrameProfiler：启用的作用域计时器写回有限耗时") {
    FrameProfiler profiler;
    profiler.setEnabled(true);
    {
        FrameProfiler::StageScope stage(profiler, Stage::Entities);
        FrameProfiler::InitScope init(profiler, InitStage::RenderersUi);
    }
    CHECK_FALSE(profiler.endFrame(1.0).has_value());
    const auto report = profiler.flush();
    REQUIRE(report.has_value());
    CHECK(finite(*report));
    CHECK(field(*report, "entities_avg_ms") >= 0.0);
    CHECK(field(*report, "entities_max_ms") >= field(*report, "entities_avg_ms"));
    const auto init = profiler.reportInit();
    REQUIRE(init.has_value());
    CHECK(finite(*init));
    CHECK(field(*init, "total_ms") == doctest::Approx(field(*init, "renderers_ui_ms")));
}
