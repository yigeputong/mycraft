#pragma once

// =============================================================================
// 输入事件
//
// 引擎不持有输入状态，只把 SDL 的事件翻译成 mc::Event 后推给你的回调：
//
//     window.setEventHandler([&](const mc::Event& e) {
//         if (e.type == mc::Event::Type::KeyPressed && e.key == mc::Key::Escape)
//             running = false;
//         return false;  // 返回 true 表示"已消费"，后续处理者收不到
//     });
//
// 事件按窗口分发：只有属于该窗口的事件才会进入它的回调。
// ImGui 之类的后端不走这里，它们拿原始 SDL_Event（见 Window::setRawEventHandler）。
// =============================================================================

#include <cstdint>
#include <functional>
#include <string_view>

namespace mc {

enum class Key : std::uint16_t {
    Unknown = 0,

    A, B, C, D, E, F, G, H, I, J, K, L, M,
    N, O, P, Q, R, S, T, U, V, W, X, Y, Z,

    Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,

    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,

    Escape, Enter, Tab, Backspace, Space, Insert, Delete, Home, End,
    PageUp, PageDown, Left, Right, Up, Down,

    Minus, Equal, LeftBracket, RightBracket, Backslash,
    Semicolon, Apostrophe, Grave, Comma, Period, Slash, CapsLock,

    LeftShift, RightShift, LeftCtrl, RightCtrl, LeftAlt, RightAlt,
};

enum class MouseButton : std::uint8_t {
    Left = 1,
    Middle = 2,
    Right = 3,
    X1 = 4,
    X2 = 5,
};

struct Event {
    enum class Type : std::uint8_t {
        Quit,
        WindowClosed,
        WindowResized,
        WindowMinimized,
        WindowRestored,
        WindowFocusGained,
        WindowFocusLost,

        KeyPressed,
        KeyReleased,
        TextInput,

        MouseMoved,
        MouseButtonPressed,
        MouseButtonReleased,
        MouseWheel,

        TouchDown,
        TouchUp,
        TouchMotion,
        TouchCancelled,
    };

    Type type = Type::Quit;

    // 事件所属窗口（SDL_WindowID）。ImGui 等后端的标识也是它。
    std::uint32_t window_id = 0;

    // 键盘
    Key key = Key::Unknown;
    bool repeat = false;

    // 修饰键状态，所有事件类型都有效
    bool shift = false;
    bool ctrl = false;
    bool alt = false;

    // 鼠标
    MouseButton button = MouseButton::Left;
    float mouse_x = 0.0f;
    float mouse_y = 0.0f;
    float wheel_x = 0.0f;
    float wheel_y = 0.0f;

    // 文本输入（UTF-8）。只在回调期间有效，需要保存请自行拷贝。
    std::string_view text;

    // 窗口尺寸（WindowResized 有效），物理像素
    int width = 0;
    int height = 0;

    // 触屏
    std::uint64_t touch_id = 0;
    float touch_x = 0.0f;
    float touch_y = 0.0f;
};

// 返回 true 表示事件已消费，不再传给下一个处理者（如 ImGui）。
using EventHandler = std::function<bool(const Event&)>;

}  // namespace mc
