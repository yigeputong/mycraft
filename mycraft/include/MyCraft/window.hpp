// MyCraft Engine
// Copyright (c) 2026 yigeputong <https://github.com/yigeputong/mycraft>
// SPDX-License-Identifier: MIT

/**
 * # CategoryWindow
 *
 * 窗口与输入：窗口创建、事件轮询、键盘与鼠标事件。
 *
 * 事件本来就来自窗口轮询，所以和窗口放在一个头里。
 *
 * 坐标系：窗口尺寸、鼠标位置、裁剪框一律**物理像素**；用户坐标到物理像素的
 * 换算由调用方自己决定要不要处理（见 WindowDesc::high_pixel_density）。
 *
 * 引擎不持有输入状态，只把 SDL 的事件翻译成 mc::Event 后推给回调：
 *
 * ```
 * window.setEventHandler([&](const mc::Event& e) {
 *     if (e.type == mc::Event::Type::KeyPressed && e.key == mc::Key::Escape) {
 *         running = false;
 *     }
 *     return true;   // true = 已消费，后续处理者收不到
 * });
 * ```
 *
 * ## 线程安全
 *
 * 主线程独占：窗口的创建与销毁、pollEvents()、以及事件回调都在主线程发生。
 * EventHandler 是同步调用的，回调里不要阻塞——阻塞多久，帧就卡多久。
 */

#pragma once

#include <MyCraft/config.hpp>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace mc {

/** 键盘键。 */
enum class Key : std::uint16_t {
    Unknown = 0,

    A,
    B,
    C,
    D,
    E,
    F,
    G,
    H,
    I,
    J,
    K,
    L,
    M,
    N,
    O,
    P,
    Q,
    R,
    S,
    T,
    U,
    V,
    W,
    X,
    Y,
    Z,

    Num0,
    Num1,
    Num2,
    Num3,
    Num4,
    Num5,
    Num6,
    Num7,
    Num8,
    Num9,

    F1,
    F2,
    F3,
    F4,
    F5,
    F6,
    F7,
    F8,
    F9,
    F10,
    F11,
    F12,

    Escape,
    Enter,
    Tab,
    Backspace,
    Space,
    Insert,
    Delete,
    Home,
    End,
    PageUp,
    PageDown,
    Left,
    Right,
    Up,
    Down,

    Minus,
    Equal,
    LeftBracket,
    RightBracket,
    Backslash,
    Semicolon,
    Apostrophe,
    Grave,
    Comma,
    Period,
    Slash,
    CapsLock,

    LeftShift,
    RightShift,
    LeftCtrl,
    RightCtrl,
    LeftAlt,
    RightAlt,
};

/** 鼠标键。数值与 SDL 的 button 编号一致。 */
enum class MouseButton : std::uint8_t {
    Left = 1,
    Middle = 2,
    Right = 3,
    X1 = 4,
    X2 = 5,
};

/**
 * 一个输入事件。
 *
 * 只有部分字段对特定类型有意义：例如 key 只在键盘事件里有效，mouse_x/y 只在
 * 鼠标与触屏事件里有效。未使用字段保持默认值。
 */
struct Event {
    /** 事件类型。 */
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

    Type type = Type::Quit; /**< 事件类型。 */

    std::uint32_t window_id = 0; /**< 事件所属窗口（SDL_WindowID）。 */

    Key key = Key::Unknown; /**< 键盘事件里的键。 */
    bool repeat = false;    /**< 是否按键重复。 */

    bool shift = false; /**< 修饰键状态，所有事件类型都有效。 */
    bool ctrl = false;
    bool alt = false;

    MouseButton button = MouseButton::Left; /**< 鼠标事件里的键。 */
    float mouse_x = 0.0f;                   /**< 物理像素，窗口左上角为原点。 */
    float mouse_y = 0.0f;
    /** 相对上一次的位移，物理像素。相对鼠标模式下只有这两个字段有意义。 */
    float mouse_dx = 0.0f;
    float mouse_dy = 0.0f;
    float wheel_x = 0.0f; /**< 滚轮增量。 */
    float wheel_y = 0.0f;

    std::string_view text; /**< 文本输入（UTF-8），只在回调期间有效。 */

    int width = 0; /**< WindowResized 有效，物理像素。 */
    int height = 0;

    std::uint64_t touch_id = 0; /**< 触屏事件里的手指 id。 */
    float touch_x = 0.0f;       /**< 物理像素。 */
    float touch_y = 0.0f;
};

/**
 * 事件处理器。
 *
 * \param event 事件。
 * \returns true 表示已消费，不再传给下一个处理者（例如 ImGui）。
 */
using EventHandler = std::function<bool(const Event&)>;

}  // namespace mc

static_assert(mc::kEnableWindow,
              "MyCraft: 窗口模块未启用。请在 add_subdirectory(mycraft) 之前设置 set(MC_ENABLE_WINDOW ON)，并链接 mc。");

struct SDL_Window;
union SDL_Event;

namespace mc {

/**
 * 建窗参数。
 *
 * 除了 graphics_api，其余都可以在窗口创建后修改；graphics_api 必须在建窗前
 * 决定，因为它决定 SDL 创建窗口时带哪个图形后端 flag。
 */
struct WindowDesc {
    std::string title = "Mycraft";   /**< 窗口标题。 */
    int width = 1280;                /**< 物理像素宽。 */
    int height = 720;                /**< 物理像素高。 */
    bool resizable = true;           /**< 是否可调整大小。 */
    bool high_pixel_density = false; /**< true = 用物理像素渲染，高 DPI 更清晰。 */
    bool hidden = false;             /**< true = 建窗后不显示。 */

    /** 建窗时就得决定的图形后端。 */
    enum class GraphicsApi : std::uint8_t {
        Auto,   /**< 带 Vulkan，GL 作为兼容层。 */
        Vulkan, /**< 只带 Vulkan。 */
        OpenGL, /**< 带 OpenGL，并按 4.6 core profile 预设上下文属性。 */
    };
    GraphicsApi graphics_api = GraphicsApi::Auto;
};

/**
 * 一个窗口。
 *
 * 可多开，每个 Window 持有独立的 SDL_Window；事件按 window id 分发。
 */
class Window {
public:
    /**
     * 创建窗口。
     *
     * \param desc 建窗参数。
     */
    explicit Window(const WindowDesc& desc);
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    Window(Window&& other) noexcept;
    Window& operator=(Window&& other) noexcept;

    /**
     * \returns 窗口是否创建成功。
     */
    [[nodiscard]] bool valid() const noexcept { return m_window != nullptr; }

    /**
     * \returns SDL 的窗口 id，事件与后端都用它识别窗口。
     */
    [[nodiscard]] std::uint32_t id() const noexcept { return m_id; }

    /** \returns 物理像素宽。 */
    [[nodiscard]] int width() const noexcept { return m_width; }

    /** \returns 物理像素高。 */
    [[nodiscard]] int height() const noexcept { return m_height; }

    /** \returns 宽高比；高度为 0 时返回 1.0f。 */
    [[nodiscard]] float aspect() const noexcept;

    /** \param title 新标题。 */
    void setTitle(std::string_view title);

    /**
     * \param width 物理像素宽。
     * \param height 物理像素高。
     */
    void setSize(int width, int height);

    /** 显示窗口。 */
    void show();

    /** 隐藏窗口。 */
    void hide();

    /**
     * 开关相对鼠标模式。
     *
     * 打开后光标隐藏并被锁在窗口内，MouseMoved 事件只有 mouse_dx/mouse_dy
     * 有意义（表示这一帧移动了多少），适合第一人称视角。按 Esc 之类需要退出时
     * 记得自己关掉它。
     *
     * \param enabled true = 相对模式。
     *
     * \threadsafety 主线程。
     */
    void setRelativeMouse(bool enabled);

    /** \returns 是否处于相对鼠标模式。 */
    [[nodiscard]] bool relativeMouse() const noexcept { return m_relative_mouse; }

    /**
     * 设置事件处理器。
     *
     * \param handler 处理器；返回 true 表示已消费。
     *
     * \sa setRawEventHandler
     */
    void setEventHandler(EventHandler handler);

    /**
     * 直通原始 SDL_Event，给 ImGui 之类的后端用。
     *
     * 与 setEventHandler 互不干扰：先给本库的处理器，未消费再给原始处理器。
     *
     * \param handler 处理器；返回 true 表示已消费。
     */
    void setRawEventHandler(std::function<bool(const SDL_Event&)> handler);

    /**
     * \returns 原生窗口句柄，供渲染后端使用。业务层不要拿它做别的事。
     */
    [[nodiscard]] SDL_Window* nativeHandle() const noexcept { return m_window; }

    /**
     * 分发一个已翻译的事件。由 pollEvents 调用。
     *
     * \param event 事件。
     * \returns 是否被消费。
     */
    bool dispatch(const Event& event);

    /**
     * 分发一个原始 SDL 事件。由 pollEvents 调用。
     *
     * \param event 事件。
     * \returns 是否被消费。
     */
    bool dispatchRaw(const SDL_Event& event);

private:
    void release() noexcept;

    SDL_Window* m_window = nullptr;
    std::uint32_t m_id = 0;
    int m_width = 0;
    int m_height = 0;
    EventHandler m_handler;
    std::function<bool(const SDL_Event&)> m_raw_handler;
    bool m_relative_mouse = false;
};

/**
 * 轮询一次 SDL 事件队列，按 window id 分发给对应的 Window。
 *
 * 没有对应窗口的事件（例如全局设备事件）会被丢弃。
 *
 * \threadsafety 必须在创建窗口的线程调用。
 */
void pollEvents();

/**
 * 按窗口 id 找窗口。
 *
 * \param window_id SDL 的窗口 id。
 * \returns 窗口指针；找不到返回 nullptr。
 */
[[nodiscard]] Window* findWindow(std::uint32_t window_id);

}  // namespace mc
