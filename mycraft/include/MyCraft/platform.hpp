// MyCraft Engine
// Copyright (c) 2026 yigeputong <https://github.com/yigeputong/mycraft>
// SPDX-License-Identifier: MIT

/**
 * # CategoryPlatform
 *
 * 平台层：运行环境信息、单调时钟、文件系统。
 *
 * 这三件事都是「和操作系统打交道」，调用方通常一起用（启动时拿 exe 目录、
 * 算资产根、每帧量 delta），所以放在一个头里。
 *
 * 只暴露「值」，不暴露平台宏：除了本文件的实现，全引擎不应再出现
 * `#if defined(_WIN32)` / `__ANDROID__` 这类判断。
 *
 * ## 线程安全
 *
 * 查询类函数（executableDirectory / pathJoin / assetPath / fileExists / listFiles /
 * readFile* / writeFile*）无共享可变状态，可从任意线程调用。
 *
 * 例外是 setAssetsRoot()：它写全局根目录，必须在启动时、其它线程开始读之前调用
 * 一次；运行期再改会让 assetPath() 在不同线程看到不同的根。
 *
 * Clock 不是线程安全的（它只持有一个时间点），每个线程各用一个。
 */

#pragma once

#include <MyCraft/core.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace mc {

/**
 * 平台标识。
 *
 * \since 0.5.0
 */
enum class Platform : std::uint8_t {
    Unknown = 0,
    Windows,
    Linux,
    MacOS,
    Android,
    IOS,
};

/**
 * \returns 当前进程所在的平台。
 *
 * \threadsafety 可在任意线程调用。
 */
[[nodiscard]] Platform currentPlatform() noexcept;

/**
 * \param platform 平台标识。
 * \returns 静态字符串，例如 "Windows"。
 */
[[nodiscard]] const char* platformName(Platform platform) noexcept;

/**
 * \param platform 平台标识。
 * \returns 是否为桌面平台。
 */
[[nodiscard]] constexpr bool isDesktop(Platform platform) noexcept {
    return platform != Platform::Unknown && platform != Platform::Android &&
           platform != Platform::IOS;
}

/**
 * \param platform 平台标识。
 * \returns 是否为移动平台。
 */
[[nodiscard]] constexpr bool isMobile(Platform platform) noexcept {
    return platform == Platform::Android || platform == Platform::IOS;
}

/** \returns 当前平台是否为桌面平台。 */
[[nodiscard]] inline bool isDesktop() noexcept {
    return isDesktop(currentPlatform());
}

/** \returns 当前平台是否为移动平台。 */
[[nodiscard]] inline bool isMobile() noexcept {
    return isMobile(currentPlatform());
}

/**
 * 取可执行文件所在目录。
 *
 * \returns 无末尾分隔符、统一 '/' 分隔的目录。Android 返回空串：APK 内资源
 *          没有可用的文件系统目录，只能通过 SDL_IOStream 读。
 *
 * \threadsafety 可在任意线程调用。
 */
[[nodiscard]] std::string executableDirectory();

/**
 * 把控制台输入/输出代码页切到 UTF-8。
 *
 * Windows 控制台的默认代码页跟随系统区域（简体中文常是 936/GBK），而引擎日志
 * 固定写 UTF-8 字节流；不切换就会把中文显示成乱码。非 Windows 终端默认就是
 * UTF-8，此函数为空操作。
 *
 * 改的是进程级控制台状态，只在启动时（`mc::init` 里）调用一次即可。
 */
void useUtf8Console() noexcept;

/**
 * 让当前线程休眠。
 *
 * \param milliseconds 休眠毫秒数。
 */
void sleepMilliseconds(std::uint32_t milliseconds) noexcept;

/**
 * \returns 当前线程标识，可用于日志或断言。
 */
[[nodiscard]] std::thread::id currentThreadId() noexcept;

/**
 * # CategoryClock
 *
 * 单调时钟。底层是 std::chrono::steady_clock，与 SDL 的 timer 子系统无关，
 * 因此 mc::init 之前也能安全使用。
 *
 * ```
 * mc::Clock clock;
 * while (running) {
 *     const double dt = clock.tick();
 *     update(dt);
 * }
 * ```
 */

/**
 * \returns 单调时钟的纳秒计数，只用于求差。
 *
 * \threadsafety 可在任意线程调用。
 */
[[nodiscard]] std::uint64_t nowNanoseconds() noexcept;

/**
 * \returns 单调时钟的秒数，只用于求差。
 */
[[nodiscard]] double nowSeconds() noexcept;

/**
 * 帧间隔计时器。
 *
 * 每个循环只能用一种 tick（tick 或 tickNanoseconds），因为两者都会推进计时。
 */
class Clock {
public:
    Clock() noexcept;

    /** 把计时起点重置到现在。 */
    void reset() noexcept;

    /**
     * 推进计时并返回距上次调用的秒数。
     *
     * \returns 秒数，不做限幅。
     *
     * \sa tickNanoseconds
     */
    double tick() noexcept;

    /**
     * 同 tick()，但返回纳秒，避免浮点误差累积。
     *
     * \returns 纳秒数。
     *
     * \sa tick
     */
    std::uint64_t tickNanoseconds() noexcept;

    /**
     * \returns 自构造（或上次 reset）以来的纳秒数，不推进计时。
     */
    [[nodiscard]] std::uint64_t elapsedNanoseconds() const noexcept;

    /**
     * \returns 自构造（或上次 reset）以来的秒数，不推进计时。
     */
    [[nodiscard]] double elapsedSeconds() const noexcept;

private:
    std::uint64_t m_last = 0;
    std::uint64_t m_start = 0;
};

/**
 * # CategoryIO
 *
 * 文件与路径。全引擎唯一直接接触文件系统的地方，底座是 SDL_IOStream /
 * SDL_EnumerateDirectory，因此桌面与 Android 走同一条代码路径。
 *
 * 路径约定：
 *
 * - 一律以 '/' 分隔的 UTF-8 字符串，反斜杠由本模块归一化；
 * - 相对路径相对**可执行文件目录**解析（resolvePath），不是当前工作目录；
 * - 绝对路径（盘符或前导 '/'）原样使用。
 *
 * 失败一律返回 Expected / Status，不抛异常。
 */

/**
 * 拼接目录与名字，中间补一个 '/'。
 *
 * \param directory 目录，可为空。
 * \param name 名字。
 * \returns 拼接结果。
 */
[[nodiscard]] std::string pathJoin(std::string_view directory, std::string_view name);

/**
 * \param path 路径。
 * \returns 文件名部分（含扩展名）。
 */
[[nodiscard]] std::string pathFileName(std::string_view path);

/**
 * \param path 路径。
 * \returns 父目录部分；没有父目录时返回空串。
 */
[[nodiscard]] std::string pathParent(std::string_view path);

/**
 * \param path 路径。
 * \returns 扩展名，含点、原样大小写；没有扩展名返回空串。
 */
[[nodiscard]] std::string pathExtension(std::string_view path);

/**
 * \param path 路径。
 * \returns 是否为绝对路径。
 */
[[nodiscard]] bool pathIsAbsolute(std::string_view path);

/**
 * 把相对路径解析成绝对路径。
 *
 * 相对路径锚在可执行文件目录上；绝对路径原样归一化返回。Android 上
 * executableDirectory() 为空串，此时相对路径保持原样，交给 SDL_IOStream
 * 按 APK 内资源解析。
 *
 * \param path 待解析路径。
 * \returns 解析后的路径。
 *
 * \sa assetPath
 */
[[nodiscard]] std::string resolvePath(std::string_view path);

/**
 * 设置资产根目录。
 *
 * 由 mc::init 用 Config::assets_root 调用；所有运行时资产（贴图、着色器、
 * 数据文件）都走 assetPath()，根只在这里拼一次。
 *
 * \param root 资产根，相对可执行文件目录。
 */
void setAssetsRoot(std::string root);

/**
 * 把资产相对路径拼成绝对路径。
 *
 * \param relative 资产内相对路径，例如 "textures/block/stone.png"。
 * \returns 绝对路径。
 *
 * \sa setAssetsRoot
 */
[[nodiscard]] std::string assetPath(std::string_view relative);

/**
 * \param path 路径。
 * \returns 文件是否存在。
 */
[[nodiscard]] bool fileExists(std::string_view path);

/**
 * \param path 路径。
 * \returns 目录是否存在。
 */
[[nodiscard]] bool directoryExists(std::string_view path);

/**
 * 读取整个文件。
 *
 * \param path 路径，相对路径按可执行文件目录解析。
 * \returns 文件内容；失败时带错误描述。
 */
[[nodiscard]] Expected<std::vector<std::byte>> readFileBytes(std::string_view path);

/**
 * 读取整个文本文件。
 *
 * \param path 路径。
 * \returns 文本内容；失败时带错误描述。
 */
[[nodiscard]] Expected<std::string> readFileText(std::string_view path);

/**
 * 写整个文件，自动创建父目录。
 *
 * \param path 路径。
 * \param bytes 内容。
 * \returns 成功返回空 Status。
 */
[[nodiscard]] Status writeFileBytes(std::string_view path, std::span<const std::byte> bytes);

/**
 * 写整个文本文件，自动创建父目录。
 *
 * \param path 路径。
 * \param text 内容。
 * \returns 成功返回空 Status。
 */
[[nodiscard]] Status writeFileText(std::string_view path, std::string_view text);

/**
 * 原子写文本：先写 path + ".tmp"，改名覆盖。
 *
 * 中途崩溃不会留下半个文件。
 *
 * \param path 路径。
 * \param text 内容。
 * \returns 成功返回空 Status。
 */
[[nodiscard]] Status writeFileAtomic(std::string_view path, std::string_view text);

/**
 * 删除文件。
 *
 * \param path 路径。
 * \returns 成功返回空 Status；不存在也算成功。
 */
[[nodiscard]] Status removeFile(std::string_view path);

/**
 * 递归创建目录。
 *
 * \param path 目录。
 * \returns 成功返回空 Status；已存在也算成功。
 */
[[nodiscard]] Status ensureDirectory(std::string_view path);

/**
 * 列出目录下的文件。
 *
 * 只列直接子项，返回完整路径，已按路径排序。
 *
 * \param directory 目录，必须已解析成绝对路径（assetPath / resolvePath）。
 * \param extension 扩展名过滤，需带点且忽略大小写；空表示不过滤。
 * \returns 路径列表；目录打不开时带错误描述。
 */
[[nodiscard]] Expected<std::vector<std::string>> listFiles(std::string_view directory,
                                                           std::string_view extension = {});

/**
 * 列出目录下的子目录。
 *
 * \param directory 目录。
 * \returns 完整路径列表，已按路径排序。
 */
[[nodiscard]] Expected<std::vector<std::string>> listDirectories(std::string_view directory);

}  // namespace mc
