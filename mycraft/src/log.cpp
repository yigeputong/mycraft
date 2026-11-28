#include "MyCraft/log.hpp"

#include <SDL3/SDL_iostream.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mc {
namespace {

// 前缀颜色：Debug 青、Info 白、Warn 黄、Error 红、Fatal 亮红。
constexpr std::array<const char*, 5> kColors{"\x1b[36m", "\x1b[0m", "\x1b[33m", "\x1b[31m", "\x1b[1;31m"};

std::mutex g_sink_mutex;
std::vector<std::shared_ptr<LogSink>> g_sinks;

[[nodiscard]] std::string makeTimestamp() {
    using clock = std::chrono::system_clock;
    const auto now = clock::now();
    const auto milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t seconds = clock::to_time_t(now);

    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif

    std::array<char, 40> buffer{};
    std::snprintf(buffer.data(), buffer.size(), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
                  local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                  local.tm_hour, local.tm_min, local.tm_sec,
                  static_cast<int>(milliseconds.count()));
    return std::string{buffer.data()};
}

[[nodiscard]] std::size_t currentThreadToken() noexcept {
    return std::hash<std::thread::id>{}(std::this_thread::get_id());
}

}  // namespace

const char* logLevelName(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info: return "INFO";
        case LogLevel::Warn: return "WARN";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Fatal: return "FATAL";
    }
    return "?????";
}

// =============================================================================
// Sink 实现
// =============================================================================

void ConsoleSink::write(LogLevel level, std::string_view line) {
    std::FILE* stream = (level >= LogLevel::Warn) ? stderr : stdout;
    const auto index = static_cast<std::size_t>(level);
    const bool color = m_use_color && index < kColors.size();

    if (color) {
        std::fputs(kColors[index], stream);
    }
    std::fwrite(line.data(), 1, line.size(), stream);
    if (color) {
        std::fputs("\x1b[0m", stream);
    }
    std::fflush(stream);
}

void ConsoleSink::flush() {
    std::fflush(stdout);
    std::fflush(stderr);
}

FileSink::FileSink(std::string path) {
    // "ab" = 追加写、二进制；SDL 负责把路径交给平台层。
    m_stream = SDL_IOFromFile(path.c_str(), "ab");
}

FileSink::~FileSink() {
    if (m_stream != nullptr) {
        SDL_CloseIO(m_stream);
        m_stream = nullptr;
    }
}

void FileSink::write(LogLevel /*level*/, std::string_view line) {
    if (m_stream == nullptr) {
        return;
    }
    SDL_WriteIO(m_stream, line.data(), line.size());
    SDL_FlushIO(m_stream);
}

void FileSink::flush() {
    if (m_stream != nullptr) {
        SDL_FlushIO(m_stream);
    }
}

// =============================================================================
// Logger
// =============================================================================

void Logger::write(LogLevel level, std::string_view message) const {
    if (!enabled(level)) {
        return;
    }

    std::string line;
    line.reserve(message.size() + m_module.size() + 80);
    std::format_to(std::back_inserter(line), "[{} #{:04x} {:<5}] [{}]: {}\n",
                   makeTimestamp(), currentThreadToken(), logLevelName(level), m_module, message);

    const std::lock_guard lock(g_sink_mutex);
    for (const auto& sink : g_sinks) {
        sink->write(level, line);
    }
}

void Logger::flush() const {
    const std::lock_guard lock(g_sink_mutex);
    for (const auto& sink : g_sinks) {
        sink->flush();
    }
}

// =============================================================================
// 注册表
// =============================================================================

void addSink(std::shared_ptr<LogSink> sink) {
    if (!sink) {
        return;
    }
    const std::lock_guard lock(g_sink_mutex);
    g_sinks.push_back(std::move(sink));
}

void removeAllSinks() {
    std::vector<std::shared_ptr<LogSink>> removed;
    {
        const std::lock_guard lock(g_sink_mutex);
        removed.swap(g_sinks);
    }
    for (const auto& sink : removed) {
        sink->flush();
    }
}

void flushSinks() {
    const std::lock_guard lock(g_sink_mutex);
    for (const auto& sink : g_sinks) {
        sink->flush();
    }
}

}  // namespace mc
