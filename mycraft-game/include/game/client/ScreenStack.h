// 客户端顶层画面状态：只表示当前显示哪个顶层画面，不承载界面控件、弹层或业务对象。
#pragma once

#include <cstdint>

namespace mg::client {

// 四个值来自旧顶层画面枚举；Connecting 暂无调用点，但仍保留为合法画面。
enum class Screen : std::uint8_t {
    MainMenu,
    WorldSelect,
    Connecting,
    Playing,
};

// 顶层导航的唯一真相。调用方只能查询或请求切换，不能直接写当前值。
class ScreenStack {
public:
    ScreenStack() noexcept = default;
    ~ScreenStack() = default;

    [[nodiscard]] Screen current() const noexcept;
    [[nodiscard]] bool is(Screen screen) const noexcept;
    void show(Screen screen) noexcept;

private:
    Screen m_current = Screen::MainMenu;
};

}  // namespace mg::client
