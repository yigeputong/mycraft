#pragma once

// =============================================================================
// 错误与结果类型
//
// 约定：
//   - 可恢复的失败用 Expected<T> / Status 返回，不抛异常；
//   - 不可恢复的编程错误用 assert；
//   - Error 只带一句人能读的话，不带错误码——等真有调用方需要分支时再加。
// =============================================================================

#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace mc {

struct Error {
    std::string message;

    Error() = default;

    // 只收 string_view：string 与 const char* 都能隐式转换到它，
    // 避免同时存在 string / string_view 两个构造导致字面量调用歧义。
    explicit Error(std::string_view text) : message(text) {}
};

template <typename T>
using Expected = std::expected<T, Error>;

using Status = Expected<void>;

[[nodiscard]] inline Status ok() noexcept { return {}; }

[[nodiscard]] inline Status fail(std::string_view message) {
    return std::unexpected(Error{message});
}

// 返回值是 Expected<T> 时用这个：fail() 的返回类型是 Status，不能自动变成 Expected<T>。
template <typename T>
[[nodiscard]] Expected<T> failAs(std::string_view message) {
    return std::unexpected(Error{message});
}

[[nodiscard]] inline const char* errorText(const Error& error) noexcept {
    return error.message.c_str();
}

}  // namespace mc
