// 帧耗时分段统计：只累计纳秒级计时结果，不依赖引擎、窗口或日志。
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace mg::client {

class FrameProfiler {
public:
    enum class Stage : std::uint8_t {
        Update,
        WorldSwitch,
        Debug,
        Player,
        Terrain,
        Stream,
        Lod,
        SyncTerrain,
        Autosave,
        Interaction,
        Entities,
        Network,
        Render,
        BeginFrame,
        BuildScene,
        SubmitRender,
        Poll,
        Count,
    };

    enum class InitStage : std::uint8_t {
        WindowDevice,
        DataNetwork,
        WorldPlayer,
        RenderersUi,
        Count,
    };

    static constexpr std::uint32_t kFramesPerReport = 120U;

    FrameProfiler() noexcept = default;

    // 关掉时清空半窗，避免残留的样本混进下一次开启。
    void setEnabled(bool enabled) noexcept;
    [[nodiscard]] bool enabled() const noexcept { return m_enabled; }

    // 负数与非有限值明确拒绝；启用时一次加法只更新本阶段，不分配、不输出日志。
    [[nodiscard]] bool add(Stage stage, double milliseconds) noexcept;
    [[nodiscard]] bool addInit(InitStage stage, double milliseconds) noexcept;

    // 每帧结束调用一次；满 120 帧返回要由调用方写出的报告并清空窗口。
    [[nodiscard]] std::optional<std::string> endFrame(double frame_milliseconds);
    // 退出时报告不满一窗的样本；没有样本（或未启用）返回空。
    [[nodiscard]] std::optional<std::string> flush();
    // 初始化成功收尾调用一次；返回四段及合计，之后同一次开启内不再返回。
    [[nodiscard]] std::optional<std::string> reportInit();
    void reset() noexcept;

    // 作用域计时器在构造时只看一次开关；关闭时不读时钟，析构只做空指针判断。
    class StageScope {
    public:
        StageScope(FrameProfiler& profiler, Stage stage) noexcept;
        ~StageScope();
        StageScope(const StageScope&) = delete;
        StageScope& operator=(const StageScope&) = delete;
        StageScope(StageScope&&) = delete;
        StageScope& operator=(StageScope&&) = delete;

    private:
        FrameProfiler* m_profiler;
        Stage m_stage;
        std::chrono::steady_clock::time_point m_start{};
    };

    class InitScope {
    public:
        InitScope(FrameProfiler& profiler, InitStage stage) noexcept;
        ~InitScope();
        InitScope(const InitScope&) = delete;
        InitScope& operator=(const InitScope&) = delete;
        InitScope(InitScope&&) = delete;
        InitScope& operator=(InitScope&&) = delete;

    private:
        FrameProfiler* m_profiler;
        InitStage m_stage;
        std::chrono::steady_clock::time_point m_start{};
    };

private:
    static constexpr std::size_t kStageCount = static_cast<std::size_t>(Stage::Count);
    static constexpr std::size_t kInitStageCount = static_cast<std::size_t>(InitStage::Count);

    [[nodiscard]] std::string formatFrame() const;
    [[nodiscard]] std::string formatInit() const;
    void clearWindow() noexcept;
    void clearInit() noexcept;

    std::array<double, kStageCount> m_sum{};
    std::array<double, kStageCount> m_max{};
    std::array<double, kInitStageCount> m_init{};
    double m_frame_sum = 0.0;
    double m_frame_max = 0.0;
    std::uint32_t m_frames = 0U;
    bool m_enabled = false;
    bool m_init_reported = false;
};

}  // namespace mg::client
