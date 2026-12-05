// MyCraft Engine
// Copyright (c) 2026 yigeputong <https://github.com/yigeputong/mycraft>
// SPDX-License-Identifier: MIT

/**
 * # CategoryCore
 *
 * 内核三件套：错误类型、日志、进程生命周期。
 *
 * 引擎没有单例、没有 IGame 钩子：只提供能力，主循环归调用方。
 *
 * 错误处理约定：可恢复的失败用 Expected<T> / Status 返回，不抛异常；
 * 不可恢复的编程错误用 assert；Error 只带一句人能读的话，不带错误码。
 *
 * 日志约定：每个模块自己持有一个 Logger；引擎层只写 Debug，业务错误通过
 * 返回值交给业务层，业务层决定怎么呈现。init() 不挂任何 sink。
 *
 * 线程安全：init() / shutdown() / config() / features() 只在主线程用；Logger 与
 * addSink() / flushSinks() 可以从任意线程调用（sink 内部自带锁）；Error 与
 * Expected 是值类型，随调用线程走。
 */

#pragma once

#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#if !defined(MYCRAFT_ENGINE_VERSION)
#error "MyCraft: MYCRAFT_ENGINE_VERSION 未定义。版本号由 CMake 提供（mycraft/CMakeLists.txt），不要在代码里硬编码。"
#endif

/**
 * # CategoryError
 */

namespace mc {

/** 引擎版本串，唯一真相在 CMake 的 MYCRAFT_ENGINE_VERSION。 */
inline constexpr std::string_view kEngineVersion = MYCRAFT_ENGINE_VERSION;

/** 主版本号。 */
inline constexpr std::uint32_t kEngineVersionMajor = MYCRAFT_ENGINE_VERSION_MAJOR;

/** 次版本号。 */
inline constexpr std::uint32_t kEngineVersionMinor = MYCRAFT_ENGINE_VERSION_MINOR;

/** 修订号。 */
inline constexpr std::uint32_t kEngineVersionPatch = MYCRAFT_ENGINE_VERSION_PATCH;

/**
 * 失败原因。
 *
 * 只有一句给人看的话，故意不设错误码：等真有调用方需要按类型分支时再加。
 */
struct Error {
    std::string message; /**< 人能读的一句话。 */

    Error() = default;

    /**
     * 只收 string_view，避免 const char* 与 std::string 两个重载造成歧义。
     *
     * \param text 失败描述。
     */
    explicit Error(std::string_view text) : message(text) {}
};

/**
 * 可恢复失败的结果类型。
 *
 * \param T 成功时的值类型。
 */
template <typename T>
using Expected = std::expected<T, Error>;

/** 没有返回值的 Status。 */
using Status = Expected<void>;

/**
 * 构造成功结果。
 *
 * \returns 空的 Status，表示成功。
 */
[[nodiscard]] inline Status ok() noexcept {
    return {};
}

/**
 * 构造失败结果。
 *
 * \param message 失败描述。
 * \returns 带错误的 Status。
 *
 * \sa failAs
 */
[[nodiscard]] inline Status fail(std::string_view message) {
    return std::unexpected(Error{message});
}

/**
 * 构造失败结果，用于返回类型是 Expected<T> 的场合。
 *
 * fail() 的返回类型是 Status，不会自动变成 Expected<T>，所以需要这个。
 *
 * \param message 失败描述。
 * \returns 带错误的 Expected<T>。
 *
 * \sa fail
 */
template <typename T>
[[nodiscard]] Expected<T> failAs(std::string_view message) {
    return std::unexpected(Error{message});
}

/**
 * 取错误的 C 字符串。
 *
 * \param error 错误对象。
 * \returns 指向内部字符串的指针，生命周期同 error。
 */
[[nodiscard]] inline const char* errorText(const Error& error) noexcept {
    return error.message.c_str();
}

}  // namespace mc

/**
 * # CategoryLog
 *
 * 每个模块自己持有一个 Logger，构造时给模块名：
 *
 * ```
 * mc::Logger log{"render"};
 * log.info("chunk {} meshed in {:.1f} ms", key, milliseconds);
 * ```
 *
 * 日志行格式：
 *
 * ```
 * [2026-11-28 21:06:22.789 #1a3f INFO ] [render]: chunk 12 meshed in 3.4 ms
 * ```
 *
 * 级别语义（由重到轻）：
 *
 * - `Fatal` 程序要崩了，写这条之前就该准备退出
 * - `Error` 某个部分不能用了，其余功能继续
 * - `Warn` 可能出问题，但当前这次调用是能用的
 * - `Info` 正常行为
 * - `Debug` 细节，只在 Debug / RelWithDebInfo 下参与编译
 *
 * 没有全局 Logger 实例，也没有日志宏。
 */

/** 文件 sink 的底座。前置声明即可，public 头不把 SDL 拖进业务层。 */
struct SDL_IOStream;

namespace mc {

/** 引擎内部诊断日志是否参与编译。CMake 只在 Debug / RelWithDebInfo 下定义。 */
#if defined(MC_DETAIL_LOGS)
inline constexpr bool kDetailLogs = true;
#else
inline constexpr bool kDetailLogs = false;
#endif

/** 日志级别，由重到轻。 */
enum class LogLevel : std::uint8_t {
    Debug = 0,
    Info,
    Warn,
    Error,
    Fatal,
};

/**
 * 取级别名。
 *
 * \param level 级别。
 * \returns 静态字符串，例如 "INFO"。
 */
[[nodiscard]] const char* logLevelName(LogLevel level) noexcept;

/**
 * 日志输出端。
 *
 * 实现方只需实现 write()；注册与分发由 addSink / removeAllSinks 负责。
 */
class LogSink {
public:
    LogSink() = default;
    virtual ~LogSink() = default;

    LogSink(const LogSink&) = delete;
    LogSink& operator=(const LogSink&) = delete;

    /**
     * 写一行。
     *
     * \param level 这一行的级别，可用于分流转发与着色。
     * \param line 已带结尾换行的整行文本。
     */
    virtual void write(LogLevel level, std::string_view line) = 0;

    /** 冲刷缓冲。默认什么也不做。 */
    virtual void flush() {}
};

/**
 * 控制台输出端。
 *
 * Info 及以下写 stdout，Warn 与 Error 写 stderr。
 */
class ConsoleSink final : public LogSink {
public:
    /**
     * \param use_color 是否用 ANSI 颜色。
     */
    explicit ConsoleSink(bool use_color = true) noexcept : m_use_color(use_color) {}

    void write(LogLevel level, std::string_view line) override;
    void flush() override;

private:
    bool m_use_color = true;
};

/**
 * 文件输出端。
 *
 * 追加写、每行 flush：崩溃前的最后一条日志一定在盘上。底座是 SDL_IOStream，
 * 与 mc::file 一致，不引入 fstream。
 */
class FileSink final : public LogSink {
public:
    /**
     * \param path 日志文件路径，相对路径按可执行文件目录解析。
     */
    explicit FileSink(const std::string& path);
    ~FileSink() override;

    void write(LogLevel level, std::string_view line) override;
    void flush() override;

    /**
     * \returns 文件是否成功打开。失败时 write() 是空操作。
     */
    [[nodiscard]] bool valid() const noexcept { return m_stream != nullptr; }

private:
    SDL_IOStream* m_stream = nullptr;
};

/**
 * 按模块记日志。
 *
 * 级别过滤在内部完成：被过滤掉的调用不会付出格式化的代价。
 */
class Logger {
public:
    /**
     * \param module 模块名，写进每一行。必须是长生命周期字符串（字面量或静态数据），
     *               引擎只存指针不复制——这样才能保证 `constexpr Logger` 零启动开销。
     * \param level 最低输出级别。
     */
    constexpr explicit Logger(std::string_view module, LogLevel level = LogLevel::Info) noexcept
        : m_module(module), m_level(level) {}

    /** \param level 新的最低输出级别。 */
    void setLevel(LogLevel level) noexcept { m_level = level; }

    /** \returns 当前最低输出级别。 */
    [[nodiscard]] constexpr LogLevel level() const noexcept { return m_level; }

    /** \returns 模块名。 */
    [[nodiscard]] constexpr std::string_view module() const noexcept { return m_module; }

    /**
     * \param level 查询的级别。
     * \returns 该级别的日志是否会被写出。
     */
    [[nodiscard]] constexpr bool enabled(LogLevel level) const noexcept {
        return static_cast<std::uint8_t>(level) >= static_cast<std::uint8_t>(m_level);
    }

    /**
     * 引擎层的诊断入口。
     *
     * Release 下整段被编译器丢掉，参数也不会被求值。
     *
     * \param fmt std::format 格式串。
     * \param args 格式参数。
     */
    template <typename... Args>
    void debug(std::format_string<Args...> fmt, Args&&... args) const {
        if constexpr (!kDetailLogs) {
            return;
        } else {
            emit(LogLevel::Debug, fmt, std::forward<Args>(args)...);
        }
    }

    /** \param fmt 格式串。 \param args 格式参数。 */
    template <typename... Args>
    void info(std::format_string<Args...> fmt, Args&&... args) const {
        emit(LogLevel::Info, fmt, std::forward<Args>(args)...);
    }

    /** \param fmt 格式串。 \param args 格式参数。 */
    template <typename... Args>
    void warn(std::format_string<Args...> fmt, Args&&... args) const {
        emit(LogLevel::Warn, fmt, std::forward<Args>(args)...);
    }

    /** \param fmt 格式串。 \param args 格式参数。 */
    template <typename... Args>
    void error(std::format_string<Args...> fmt, Args&&... args) const {
        emit(LogLevel::Error, fmt, std::forward<Args>(args)...);
    }

    /** \param fmt 格式串。 \param args 格式参数。 */
    template <typename... Args>
    void fatal(std::format_string<Args...> fmt, Args&&... args) const {
        emit(LogLevel::Fatal, fmt, std::forward<Args>(args)...);
    }

    /**
     * 写一条已经拼好的消息。
     *
     * \param level 级别。
     * \param message 整条消息文本。
     */
    void write(LogLevel level, std::string_view message) const;

    /** 冲刷所有 sink。 */
    static void flush();

private:
    template <typename... Args>
    void emit(LogLevel level, std::format_string<Args...> fmt, Args&&... args) const {
        if (!enabled(level)) {
            return;
        }
        write(level, std::format(fmt, std::forward<Args>(args)...));
    }

    std::string_view m_module;
    LogLevel m_level = LogLevel::Info;
};

/**
 * 注册一个输出端。
 *
 * 线程安全；先注册的先写。同一个 sink 只能注册一次。
 *
 * \param sink 输出端，由注册表共享持有。
 *
 * \sa removeAllSinks
 */
void addSink(std::shared_ptr<LogSink> sink);

/** 清空全部输出端。 */
void removeAllSinks();

/** 冲刷全部输出端。 */
void flushSinks();

}  // namespace mc

/**
 * # CategoryInit
 *
 * 引擎入口：
 *
 * ```
 * mc::Config config;
 * config.app_name = "Mycraft";
 * config.features = mc::Feature::Video | mc::Feature::Network;
 * if (auto status = mc::init(config); !status) {
 *     return 1;
 * }
 * ...
 * mc::shutdown();
 * ```
 *
 * 约定：
 *
 * - init 之前 log / file / platform / clock 全部可用（没有 sink 时日志静默丢弃）；
 * - init 不自动挂 sink，谁要输出谁 addSink；
 * - shutdown 幂等：flush sink → 清空 sink → SDL_Quit。
 */

namespace mc {

/** 要初始化的子系统，位标志。 */
enum class Feature : std::uint8_t {
    None = 0,
    Video = 1u << 0,   /**< 窗口、输入、图形上下文。 */
    Audio = 1u << 1,   /**< 音频设备。 */
    Network = 1u << 2, /**< 网络。 */
};

/**
 * \param lhs 标志集合。
 * \param rhs 要并入的标志。
 * \returns 并集。
 */
[[nodiscard]] constexpr Feature operator|(Feature lhs, Feature rhs) noexcept {
    return static_cast<Feature>(static_cast<std::uint8_t>(lhs) | static_cast<std::uint8_t>(rhs));
}

/**
 * \param lhs 标志集合。
 * \param rhs 要检查的标志。
 * \returns 交集。
 */
[[nodiscard]] constexpr Feature operator&(Feature lhs, Feature rhs) noexcept {
    return static_cast<Feature>(static_cast<std::uint8_t>(lhs) & static_cast<std::uint8_t>(rhs));
}

/**
 * \param set 标志集合。
 * \param flag 要查询的标志。
 * \returns set 是否包含 flag。
 */
[[nodiscard]] constexpr bool hasFeature(Feature set, Feature flag) noexcept {
    return (set & flag) != Feature::None;
}

/** 启动配置。 */
struct Config {
    std::string app_name = "Mycraft";                          /**< 应用名。 */
    std::string org_name = "org.mycraft";                      /**< 组织名，用于用户数据目录。 */
    std::string version = std::string(MYCRAFT_ENGINE_VERSION); /**< 版本号，默认取引擎版本。 */
    std::string assets_root = "assets";                        /**< 资产根目录，相对可执行文件目录。 */

    /** 默认全开。 */
    Feature features = Feature::Video | Feature::Audio | Feature::Network;

    /** 只作用于引擎内部自己的 Logger，不影响业务模块。 */
    LogLevel log_level = LogLevel::Info;
};

/**
 * 初始化 SDL 并记录配置。
 *
 * 已初始化时直接返回 ok()。会不会挂 sink：不会，见 CategoryInit 的约定。
 *
 * \param config 启动配置，被拷贝保存。
 * \returns 成功返回空 Status，失败时带 SDL 的错误描述。
 *
 * \sa shutdown
 */
[[nodiscard]] Status init(const Config& config);

/** 关闭引擎。幂等。 */
void shutdown();

/**
 * \returns 是否已经成功初始化。
 */
[[nodiscard]] bool initialized() noexcept;

/**
 * \returns 当前启用的子系统集合。
 */
[[nodiscard]] Feature features() noexcept;

/**
 * \returns 当前配置。init 之前返回默认构造的 Config，因此可安全早读。
 */
[[nodiscard]] const Config& config() noexcept;

}  // namespace mc
