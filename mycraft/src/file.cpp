#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "MyCraft/config.hpp"
#include "MyCraft/core.hpp"
#include "MyCraft/platform.hpp"
#include "SDL3/SDL_error.h"
#include "SDL3/SDL_filesystem.h"
#include "SDL3/SDL_iostream.h"
#include "SDL3/SDL_stdinc.h"

namespace mc {
namespace {

constexpr std::size_t kReadChunkBytes = static_cast<std::size_t>(64) * 1024;

[[nodiscard]] std::string normalizeSlashes(std::string text) {
    std::ranges::replace(text, '\\', '/');
    return text;
}

[[nodiscard]] std::string stripTrailingSlash(std::string text) {
    while (text.size() > 1 && text.back() == '/') {
        text.pop_back();
    }
    return text;
}

[[nodiscard]] std::string lowercase(std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

[[nodiscard]] Error lastSdlError() {
    const char* reason = SDL_GetError();
    return Error{(reason != nullptr) ? std::string_view{reason} : std::string_view{"unknown SDL error"}};
}

struct EnumerationState {
    std::string directory;
    std::string extension;
    bool want_directories = false;
    std::vector<std::string> entries;
};

SDL_EnumerationResult SDLCALL onDirectoryEntry(void* userdata, const char* /*directory*/,
                                               const char* name) {
    auto* state = static_cast<EnumerationState*>(userdata);
    if (name == nullptr) {
        return SDL_ENUM_CONTINUE;
    }

    const std::string full = pathJoin(state->directory, name);

    SDL_PathInfo info{};
    if (!SDL_GetPathInfo(full.c_str(), &info)) {
        return SDL_ENUM_CONTINUE;
    }

    if (state->want_directories) {
        if (info.type == SDL_PATHTYPE_DIRECTORY) {
            state->entries.push_back(full);
        }
        return SDL_ENUM_CONTINUE;
    }

    if (info.type != SDL_PATHTYPE_FILE) {
        return SDL_ENUM_CONTINUE;
    }
    if (!state->extension.empty() &&
        lowercase(pathExtension(name)) != lowercase(state->extension)) {
        return SDL_ENUM_CONTINUE;
    }

    state->entries.push_back(full);
    return SDL_ENUM_CONTINUE;
}

[[nodiscard]] Expected<std::vector<std::string>> enumerate(std::string_view directory,
                                                          std::string_view extension,
                                                          bool want_directories) {
    EnumerationState state;
    state.directory = resolvePath(directory);
    state.extension = std::string{extension};
    state.want_directories = want_directories;

    if (!SDL_EnumerateDirectory(state.directory.c_str(), onDirectoryEntry, &state)) {
        return std::unexpected(lastSdlError());
    }

    std::ranges::sort(state.entries);
    return state.entries;
}

}  // namespace

// =============================================================================
// 纯字符串路径操作
// =============================================================================

std::string pathJoin(std::string_view directory, std::string_view name) {
    if (directory.empty()) {
        return std::string{name};
    }
    std::string result{directory};
    if (result.back() != '/') {
        result.push_back('/');
    }
    result.append(name);
    return result;
}

std::string pathFileName(std::string_view path) {
    const std::size_t slash = path.find_last_of('/');
    if (slash == std::string_view::npos) {
        return std::string{path};
    }
    return std::string{path.substr(slash + 1)};
}

std::string pathParent(std::string_view path) {
    const std::size_t slash = path.find_last_of('/');
    if (slash == std::string_view::npos) {
        return {};
    }
    if (slash == 0) {
        return "/";
    }
    return std::string{path.substr(0, slash)};
}

std::string pathExtension(std::string_view path) {
    const std::string name = pathFileName(path);
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string::npos || dot == 0) {
        return {};
    }
    return name.substr(dot);
}

bool pathIsAbsolute(std::string_view path) {
    if (path.empty()) {
        return false;
    }
if constexpr (kPlatformWindows) {
    // "C:\..." 或 "C:/..."
    if (path.size() >= 3 && (std::isalpha(static_cast<unsigned char>(path[0])) != 0) && path[1] == ':' &&
        (path[2] == '\\' || path[2] == '/')) {
        return true;
    }
    // UNC：\\server\share
    if (path.size() >= 2 && (path[0] == '\\' || path[0] == '/') &&
        (path[1] == '\\' || path[1] == '/')) {
        return true;
    }
}
    return path[0] == '/';
}

// =============================================================================
// 路径解析
// =============================================================================

std::string resolvePath(std::string_view path) {
    // 故意不加 const：后面两个 return 都是按值返回，const 会挡住自动移动，白拷一次
    std::string normalized = normalizeSlashes(std::string{path});
    if (normalized.empty() || pathIsAbsolute(normalized)) {
        return normalized;
    }

    const std::string base = executableDirectory();
    if (base.empty()) {
        return normalized;
    }
    return stripTrailingSlash(pathJoin(base, normalized));
}

// =============================================================================
// 查询
// =============================================================================

bool fileExists(std::string_view path) {
    const std::string resolved = resolvePath(path);
    SDL_PathInfo info{};
    return SDL_GetPathInfo(resolved.c_str(), &info) && info.type == SDL_PATHTYPE_FILE;
}

bool directoryExists(std::string_view path) {
    const std::string resolved = resolvePath(path);
    SDL_PathInfo info{};
    return SDL_GetPathInfo(resolved.c_str(), &info) && info.type == SDL_PATHTYPE_DIRECTORY;
}

// =============================================================================
// 读
// =============================================================================

Expected<std::vector<std::byte>> readFileBytes(std::string_view path) {
    const std::string resolved = resolvePath(path);

    SDL_IOStream* io = SDL_IOFromFile(resolved.c_str(), "rb");
    if (io == nullptr) {
        // 失败信息里带上实际解析后的路径——业务层只给了相对路径，
        // 看不到这个绝对路径的话，排查"文件到底被找去了哪"会很费劲。
        const char* reason = SDL_GetError();
        std::string message = "failed to open \"";
        message += resolved;
        message += '"';
        if (reason != nullptr && reason[0] != '\0') {
            message += ": ";
            message += reason;
        }
        return std::unexpected(Error{std::string_view{message}});
    }

    std::vector<std::byte> buffer;
    buffer.reserve(kReadChunkBytes);

    std::byte chunk[kReadChunkBytes];
    for (;;) {
        const std::size_t read = SDL_ReadIO(io, chunk, sizeof(chunk));

        // 注意：SDL_ReadIO 返回小于请求长度**不代表**到文件尾——
        // 只有返回 0 且 SDL_GetIOStatus() == EOF 才是正常结束。
        // 之前按"短读即 EOF"写，会把任何小于 64KB 的普通文件判成读失败。
        if (read == 0) {
            if (SDL_GetIOStatus(io) == SDL_IO_STATUS_EOF) {
                break;
            }
            const Error error = lastSdlError();
            SDL_CloseIO(io);
            return std::unexpected(error);
        }

        buffer.insert(buffer.end(), chunk, chunk + read);
    }

    SDL_CloseIO(io);
    return buffer;
}

Expected<std::string> readFileText(std::string_view path) {
    auto bytes = readFileBytes(path);
    if (!bytes) {
        return std::unexpected(bytes.error());
    }
    return std::string{reinterpret_cast<const char*>(bytes->data()), bytes->size()};
}

// =============================================================================
// 写
// =============================================================================

Status writeFileBytes(std::string_view path, std::span<const std::byte> bytes) {
    const std::string resolved = resolvePath(path);

    const std::string parent = pathParent(resolved);
    if (!parent.empty()) {
        if (Status status = ensureDirectory(parent); !status) {
            return status;
        }
    }

    SDL_IOStream* io = SDL_IOFromFile(resolved.c_str(), "wb");
    if (io == nullptr) {
        return std::unexpected(lastSdlError());
    }

    if (!bytes.empty()) {
        const std::size_t written = SDL_WriteIO(io, bytes.data(), bytes.size());
        if (written != bytes.size()) {
            const Error error = lastSdlError();
            SDL_CloseIO(io);
            return std::unexpected(error);
        }
    }

    SDL_CloseIO(io);
    return ok();
}

Status writeFileText(std::string_view path, std::string_view text) {
    return writeFileBytes(path, std::span<const std::byte>{
                                    reinterpret_cast<const std::byte*>(text.data()), text.size()});
}

Status writeFileAtomic(std::string_view path, std::string_view text) {
    const std::string resolved = resolvePath(path);
    const std::string temporary = resolved + ".tmp";

    if (Status status = writeFileText(temporary, text); !status) {
        return status;
    }

    if (!SDL_RenamePath(temporary.c_str(), resolved.c_str())) {
        const Error error = lastSdlError();
        SDL_RemovePath(temporary.c_str());
        return std::unexpected(error);
    }
    return ok();
}

Status removeFile(std::string_view path) {
    const std::string resolved = resolvePath(path);
    if (!fileExists(resolved)) {
        return ok();
    }
    if (!SDL_RemovePath(resolved.c_str())) {
        return std::unexpected(lastSdlError());
    }
    return ok();
}

Status ensureDirectory(std::string_view path) {
    const std::string resolved = resolvePath(path);
    if (resolved.empty() || directoryExists(resolved)) {
        return ok();
    }
    if (!SDL_CreateDirectory(resolved.c_str())) {
        return std::unexpected(lastSdlError());
    }
    return ok();
}

// =============================================================================
// 枚举
// =============================================================================

Expected<std::vector<std::string>> listFiles(std::string_view directory,
                                             std::string_view extension) {
    return enumerate(directory, extension, false);
}

Expected<std::vector<std::string>> listDirectories(std::string_view directory) {
    return enumerate(directory, {}, true);
}

}  // namespace mc

namespace mc {
namespace {
// 资产根目录。init 之前是默认值，所以 init 之前也能读资产（设计上允许）。
std::string g_assets_root{"assets"};
}  // namespace

void setAssetsRoot(std::string root) {
    if (root.empty()) {
        g_assets_root = "assets";
        return;
    }
    g_assets_root = std::move(root);
}

std::string assetPath(std::string_view relative) {
    if (relative.empty()) {
        return resolvePath(g_assets_root);
    }
    return resolvePath(pathJoin(g_assets_root, relative));
}

}  // namespace mc
