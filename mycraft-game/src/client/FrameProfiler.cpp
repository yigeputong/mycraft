#include "game/client/FrameProfiler.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <string_view>

namespace mg::client {
namespace {

constexpr std::array<std::string_view, 17> kStageNames = {
    "update", "world_switch", "debug",       "player",        "terrain",  "stream",
    "lod",    "sync_terrain", "autosave",    "interaction",   "entities", "network",
    "render", "begin_frame",  "build_scene", "submit_render", "poll",
};

constexpr std::array<std::string_view, 4> kInitStageNames = {
    "window_device",
    "data_network",
    "world_player",
    "renderers_ui",
};

[[nodiscard]] bool validMilliseconds(double milliseconds) noexcept {
    return std::isfinite(milliseconds) && milliseconds >= 0.0;
}

}  // namespace

static_assert(kStageNames.size() == static_cast<std::size_t>(FrameProfiler::Stage::Count));
static_assert(kInitStageNames.size() == static_cast<std::size_t>(FrameProfiler::InitStage::Count));

void FrameProfiler::setEnabled(bool enabled) noexcept {
    if (m_enabled == enabled) {
        return;
    }
    m_enabled = enabled;
    reset();
}

void FrameProfiler::reset() noexcept {
    clearWindow();
    clearInit();
    m_init_reported = false;
}

void FrameProfiler::clearWindow() noexcept {
    m_sum.fill(0.0);
    m_max.fill(0.0);
    m_frame_sum = 0.0;
    m_frame_max = 0.0;
    m_frames = 0U;
}

void FrameProfiler::clearInit() noexcept {
    m_init.fill(0.0);
}

bool FrameProfiler::add(Stage stage, double milliseconds) noexcept {
    if (!m_enabled || !validMilliseconds(milliseconds)) {
        return false;
    }
    const auto index = static_cast<std::size_t>(stage);
    if (index >= kStageCount) {
        return false;
    }
    m_sum[index] += milliseconds;
    m_max[index] = std::max(m_max[index], milliseconds);
    return true;
}

bool FrameProfiler::addInit(InitStage stage, double milliseconds) noexcept {
    if (!m_enabled || !validMilliseconds(milliseconds)) {
        return false;
    }
    const auto index = static_cast<std::size_t>(stage);
    if (index >= kInitStageCount) {
        return false;
    }
    m_init[index] += milliseconds;
    return true;
}

std::optional<std::string> FrameProfiler::endFrame(double frame_milliseconds) {
    if (!m_enabled) {
        return std::nullopt;
    }
    if (validMilliseconds(frame_milliseconds)) {
        m_frame_sum += frame_milliseconds;
        m_frame_max = std::max(m_frame_max, frame_milliseconds);
    }
    ++m_frames;
    if (m_frames < kFramesPerReport) {
        return std::nullopt;
    }
    std::string report = formatFrame();
    clearWindow();
    return report;
}

std::optional<std::string> FrameProfiler::flush() {
    if (!m_enabled || m_frames == 0U) {
        return std::nullopt;
    }
    std::string report = formatFrame();
    clearWindow();
    return report;
}

std::optional<std::string> FrameProfiler::reportInit() {
    if (!m_enabled || m_init_reported) {
        return std::nullopt;
    }
    std::string report = formatInit();
    clearInit();
    m_init_reported = true;
    return report;
}

std::string FrameProfiler::formatFrame() const {
    const double frames = static_cast<double>(m_frames);
    std::string report = std::format("profile: frame frames={} frame_avg_ms={:.3f} frame_max_ms={:.3f}", m_frames,
                                     m_frame_sum / frames, m_frame_max);
    for (std::size_t i = 0U; i < kStageCount; ++i) {
        std::format_to(std::back_inserter(report), " {}_avg_ms={:.3f} {}_max_ms={:.3f}", kStageNames[i],
                       m_sum[i] / frames, kStageNames[i], m_max[i]);
    }
    return report;
}

std::string FrameProfiler::formatInit() const {
    double total = 0.0;
    for (const double milliseconds : m_init) {
        total += milliseconds;
    }
    std::string report = std::format("profile: init total_ms={:.3f}", total);
    for (std::size_t i = 0U; i < kInitStageCount; ++i) {
        std::format_to(std::back_inserter(report), " {}_ms={:.3f}", kInitStageNames[i], m_init[i]);
    }
    return report;
}

FrameProfiler::StageScope::StageScope(FrameProfiler& profiler, Stage stage) noexcept
    : m_profiler(profiler.enabled() ? &profiler : nullptr), m_stage(stage) {
    if (m_profiler != nullptr) {
        m_start = std::chrono::steady_clock::now();
    }
}

FrameProfiler::StageScope::~StageScope() {
    if (m_profiler == nullptr) {
        return;
    }
    const auto elapsed = std::chrono::steady_clock::now() - m_start;
    (void)m_profiler->add(m_stage, std::chrono::duration<double, std::milli>(elapsed).count());
}

FrameProfiler::InitScope::InitScope(FrameProfiler& profiler, InitStage stage) noexcept
    : m_profiler(profiler.enabled() ? &profiler : nullptr), m_stage(stage) {
    if (m_profiler != nullptr) {
        m_start = std::chrono::steady_clock::now();
    }
}

FrameProfiler::InitScope::~InitScope() {
    if (m_profiler == nullptr) {
        return;
    }
    const auto elapsed = std::chrono::steady_clock::now() - m_start;
    (void)m_profiler->addInit(m_stage, std::chrono::duration<double, std::milli>(elapsed).count());
}

}  // namespace mg::client
