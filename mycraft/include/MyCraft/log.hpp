#pragma once

// =============================================================================
// 日志
//
// 每个模块自己持有一个 Logger，构造时给模块名：
//
//     mc::Logger log{"render"};
//     log.info("chunk {} meshed in {:.1f} ms", key, milliseconds);
//     log.warn("shader {} missing, using fallback", name);
//
// 日志行格式：
//     [2026-11-28 21:06:22.789 #1a3f INFO ] [render]: chunk 12 meshed in 3.4 ms
//
// 约定：
//   - 级别过滤在 Logger 内部完成：被过滤掉的调用不会付出 std::format 的代价；
//   - 输出目标由全局 sink 注册表决定（addSink / removeAllSinks）；
//     init() 不挂任何 sink，谁要输出谁自己 addSink；
//   - 没有全局 Logger 实例，也没有日志宏。
// =============================================================================

#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

// 文件 sink 的底座。前置声明即可，public 头不把 SDL 拖进业务层。
struct SDL_IOStream;

namespace mc {

enum class LogLevel : std::uint8_t {
    Trace = 0,
    Debug,
    Info,
    Warn,
    Error,
};

[[nodiscard]] const char* logLevelName(LogLevel level) noexcept;

// =============================================================================
// Sink
// =============================================================================

class LogSink {
public:
    LogSink() = default;
    virtual ~LogSink() = default;

    LogSink(const LogSink&) = delete;
    LogSink& operator=(const LogSink&) = delete;

    // line 已经带结尾换行，sink 直接写出即可。level 用于分流转发与着色。
    virtual void write(LogLevel level, std::string_view line) = 0;
    virtual void flush() {}
};

// Info 及以下写 stdout，Warn/Error 写 stderr。
class ConsoleSink final : public LogSink {
public:
    explicit ConsoleSink(bool use_color = true) noexcept : m_use_color(use_color) {}

    void write(LogLevel level, std::string_view line) override;
    void flush() override;

private:
    bool m_use_color = true;
};

// 追加写，每行 flush——崩溃前的最后一条日志一定在盘上。
// 底座是 SDL_IOStream（与 mc::file 一致），不用 C 的 FILE*，也不引入 fstream。
class FileSink final : public LogSink {
public:
    explicit FileSink(std::string path);
    ~FileSink() override;

    void write(LogLevel level, std::string_view line) override;
    void flush() override;

    [[nodiscard]] bool valid() const noexcept { return m_stream != nullptr; }

private:
    SDL_IOStream* m_stream = nullptr;
};

// =============================================================================
// Logger
// =============================================================================

class Logger {
public:
    explicit Logger(std::string_view module, LogLevel level = LogLevel::Info)
        : m_module(module), m_level(level) {}

    void setLevel(LogLevel level) noexcept { m_level = level; }
    [[nodiscard]] LogLevel level() const noexcept { return m_level; }
    [[nodiscard]] const std::string& module() const noexcept { return m_module; }

    [[nodiscard]] bool enabled(LogLevel level) const noexcept {
        return static_cast<std::uint8_t>(level) >= static_cast<std::uint8_t>(m_level);
    }

    template <typename... Args>
    void trace(std::format_string<Args...> fmt, Args&&... args) {
        emit(LogLevel::Trace, fmt, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void debug(std::format_string<Args...> fmt, Args&&... args) {
        emit(LogLevel::Debug, fmt, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void info(std::format_string<Args...> fmt, Args&&... args) {
        emit(LogLevel::Info, fmt, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void warn(std::format_string<Args...> fmt, Args&&... args) {
        emit(LogLevel::Warn, fmt, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void error(std::format_string<Args...> fmt, Args&&... args) {
        emit(LogLevel::Error, fmt, std::forward<Args>(args)...);
    }

    // 已经拼好的字符串走这里（例如把 std::exception::what() 直接转出去）。
    void write(LogLevel level, std::string_view message) const;

    void flush() const;

private:
    template <typename... Args>
    void emit(LogLevel level, std::format_string<Args...> fmt, Args&&... args) const {
        if (!enabled(level)) {
            return;
        }
        write(level, std::format(fmt, std::forward<Args>(args)...));
    }

    std::string m_module;
    LogLevel m_level = LogLevel::Info;
};

// =============================================================================
// 全局 sink 注册表（线程安全，先注册的顺序先写）
// =============================================================================

void addSink(std::shared_ptr<LogSink> sink);
void removeAllSinks();
void flushSinks();

}  // namespace mc
