#pragma once

// =============================================================================
// 文件与路径
//
// 全引擎唯一直接接触文件系统的地方，底座是 SDL_IOStream / SDL_EnumerateDirectory，
// 因此桌面与 Android 走同一条代码路径（将来接 AAsset 只改这个文件）。
//
// 路径约定：
//   - 一律以 '/' 分隔的 UTF-8 字符串，反斜杠由本模块负责归一化；
//   - 相对路径相对**可执行文件目录**解析（resolvePath），不是当前工作目录；
//   - 绝对路径（盘符或前导 '/'）原样使用。
//
// 失败一律返回 Expected / Status，不抛异常。
// =============================================================================

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "MyCraft/error.hpp"

namespace mc {

// ---- 纯字符串路径操作（不触盘） ------------------------------------------

[[nodiscard]] std::string pathJoin(std::string_view directory, std::string_view name);
[[nodiscard]] std::string pathFileName(std::string_view path);
[[nodiscard]] std::string pathParent(std::string_view path);

// 含点，原样大小写，例如 ".json"；没有扩展名返回空串。
[[nodiscard]] std::string pathExtension(std::string_view path);

[[nodiscard]] bool pathIsAbsolute(std::string_view path);

// ---- 路径解析 ------------------------------------------------------------

// 相对路径 → 可执行文件目录下（目录由 platform.hpp 的 executableDirectory() 提供）；
// 绝对路径原样归一化返回。Android 上 executableDirectory() 为空串，
// 此时相对路径保持原样，交给 SDL_IOStream 按 APK 内资源解析。
[[nodiscard]] std::string resolvePath(std::string_view path);

// 资产根目录：init 时由 Config.assets_root 落定（默认 "assets"）。
// 所有运行时资产（贴图、着色器、数据文件）都走 assetPath()，只在这里拼一次根。
void setAssetsRoot(std::string root);
[[nodiscard]] std::string assetPath(std::string_view relative);

// ---- 查询 ----------------------------------------------------------------

[[nodiscard]] bool fileExists(std::string_view path);
[[nodiscard]] bool directoryExists(std::string_view path);

// ---- 读 ------------------------------------------------------------------

[[nodiscard]] Expected<std::vector<std::byte>> readFileBytes(std::string_view path);
[[nodiscard]] Expected<std::string> readFileText(std::string_view path);

// ---- 写（自动创建父目录） ------------------------------------------------

[[nodiscard]] Status writeFileBytes(std::string_view path, std::span<const std::byte> bytes);
[[nodiscard]] Status writeFileText(std::string_view path, std::string_view text);

// 先写 path + ".tmp" 再改名覆盖，避免中途崩溃留下半个文件。
[[nodiscard]] Status writeFileAtomic(std::string_view path, std::string_view text);

[[nodiscard]] Status removeFile(std::string_view path);

// 递归创建，已存在视为成功。
[[nodiscard]] Status ensureDirectory(std::string_view path);

// ---- 枚举 ----------------------------------------------------------------

// 只列直接子项，返回完整路径，已按路径排序。
// extension 为空表示不过滤；比较时忽略大小写，需带点（".json"）。
[[nodiscard]] Expected<std::vector<std::string>> listFiles(std::string_view directory,
                                                           std::string_view extension = {});
[[nodiscard]] Expected<std::vector<std::string>> listDirectories(std::string_view directory);

}  // namespace mc
