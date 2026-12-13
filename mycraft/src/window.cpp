#include "MyCraft/window.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "MyCraft/core.hpp"
#include "SDL3/SDL_error.h"
#include "SDL3/SDL_events.h"
#include "SDL3/SDL_keycode.h"
#include "SDL3/SDL_mouse.h"
#include "SDL3/SDL_scancode.h"
#include "SDL3/SDL_video.h"

namespace mc {
namespace {

const Logger g_window_log{"window"};

std::vector<Window*> g_windows;

void registerWindow(Window* window) {
    g_windows.push_back(window);
}

void unregisterWindow(Window* window) {
    const auto it = std::ranges::find(g_windows, window);
    if (it != g_windows.end()) {
        g_windows.erase(it);
    }
}

// SDL_SCANCODE → mc::Key。只覆盖桌面与触屏实际会用到的键，其余归 Unknown。
[[nodiscard]] Key keyFromScancode(SDL_Scancode scancode) noexcept {
    switch (scancode) {
        case SDL_SCANCODE_A:
            return Key::A;
        case SDL_SCANCODE_B:
            return Key::B;
        case SDL_SCANCODE_C:
            return Key::C;
        case SDL_SCANCODE_D:
            return Key::D;
        case SDL_SCANCODE_E:
            return Key::E;
        case SDL_SCANCODE_F:
            return Key::F;
        case SDL_SCANCODE_G:
            return Key::G;
        case SDL_SCANCODE_H:
            return Key::H;
        case SDL_SCANCODE_I:
            return Key::I;
        case SDL_SCANCODE_J:
            return Key::J;
        case SDL_SCANCODE_K:
            return Key::K;
        case SDL_SCANCODE_L:
            return Key::L;
        case SDL_SCANCODE_M:
            return Key::M;
        case SDL_SCANCODE_N:
            return Key::N;
        case SDL_SCANCODE_O:
            return Key::O;
        case SDL_SCANCODE_P:
            return Key::P;
        case SDL_SCANCODE_Q:
            return Key::Q;
        case SDL_SCANCODE_R:
            return Key::R;
        case SDL_SCANCODE_S:
            return Key::S;
        case SDL_SCANCODE_T:
            return Key::T;
        case SDL_SCANCODE_U:
            return Key::U;
        case SDL_SCANCODE_V:
            return Key::V;
        case SDL_SCANCODE_W:
            return Key::W;
        case SDL_SCANCODE_X:
            return Key::X;
        case SDL_SCANCODE_Y:
            return Key::Y;
        case SDL_SCANCODE_Z:
            return Key::Z;

        case SDL_SCANCODE_0:
            return Key::Num0;
        case SDL_SCANCODE_1:
            return Key::Num1;
        case SDL_SCANCODE_2:
            return Key::Num2;
        case SDL_SCANCODE_3:
            return Key::Num3;
        case SDL_SCANCODE_4:
            return Key::Num4;
        case SDL_SCANCODE_5:
            return Key::Num5;
        case SDL_SCANCODE_6:
            return Key::Num6;
        case SDL_SCANCODE_7:
            return Key::Num7;
        case SDL_SCANCODE_8:
            return Key::Num8;
        case SDL_SCANCODE_9:
            return Key::Num9;

        case SDL_SCANCODE_F1:
            return Key::F1;
        case SDL_SCANCODE_F2:
            return Key::F2;
        case SDL_SCANCODE_F3:
            return Key::F3;
        case SDL_SCANCODE_F4:
            return Key::F4;
        case SDL_SCANCODE_F5:
            return Key::F5;
        case SDL_SCANCODE_F6:
            return Key::F6;
        case SDL_SCANCODE_F7:
            return Key::F7;
        case SDL_SCANCODE_F8:
            return Key::F8;
        case SDL_SCANCODE_F9:
            return Key::F9;
        case SDL_SCANCODE_F10:
            return Key::F10;
        case SDL_SCANCODE_F11:
            return Key::F11;
        case SDL_SCANCODE_F12:
            return Key::F12;

        case SDL_SCANCODE_ESCAPE:
            return Key::Escape;
        // 主键盘回车与小键盘回车在语义上是同一个键，合并成一组标签，
        // 避免重复分支体（重复体会被 bugprone-branch-clone 判成缺陷）。
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
            return Key::Enter;
        case SDL_SCANCODE_TAB:
            return Key::Tab;
        case SDL_SCANCODE_BACKSPACE:
            return Key::Backspace;
        case SDL_SCANCODE_SPACE:
            return Key::Space;
        case SDL_SCANCODE_INSERT:
            return Key::Insert;
        case SDL_SCANCODE_DELETE:
            return Key::Delete;
        case SDL_SCANCODE_HOME:
            return Key::Home;
        case SDL_SCANCODE_END:
            return Key::End;
        case SDL_SCANCODE_PAGEUP:
            return Key::PageUp;
        case SDL_SCANCODE_PAGEDOWN:
            return Key::PageDown;
        case SDL_SCANCODE_LEFT:
            return Key::Left;
        case SDL_SCANCODE_RIGHT:
            return Key::Right;
        case SDL_SCANCODE_UP:
            return Key::Up;
        case SDL_SCANCODE_DOWN:
            return Key::Down;

        case SDL_SCANCODE_MINUS:
            return Key::Minus;
        case SDL_SCANCODE_EQUALS:
            return Key::Equal;
        case SDL_SCANCODE_LEFTBRACKET:
            return Key::LeftBracket;
        case SDL_SCANCODE_RIGHTBRACKET:
            return Key::RightBracket;
        case SDL_SCANCODE_BACKSLASH:
            return Key::Backslash;
        case SDL_SCANCODE_SEMICOLON:
            return Key::Semicolon;
        case SDL_SCANCODE_APOSTROPHE:
            return Key::Apostrophe;
        case SDL_SCANCODE_GRAVE:
            return Key::Grave;
        case SDL_SCANCODE_COMMA:
            return Key::Comma;
        case SDL_SCANCODE_PERIOD:
            return Key::Period;
        case SDL_SCANCODE_SLASH:
            return Key::Slash;
        case SDL_SCANCODE_CAPSLOCK:
            return Key::CapsLock;

        case SDL_SCANCODE_LSHIFT:
            return Key::LeftShift;
        case SDL_SCANCODE_RSHIFT:
            return Key::RightShift;
        case SDL_SCANCODE_LCTRL:
            return Key::LeftCtrl;
        case SDL_SCANCODE_RCTRL:
            return Key::RightCtrl;
        case SDL_SCANCODE_LALT:
            return Key::LeftAlt;
        case SDL_SCANCODE_RALT:
            return Key::RightAlt;

        default:
            return Key::Unknown;
    }
}

[[nodiscard]] MouseButton buttonFromSdl(std::uint8_t button) noexcept {
    switch (button) {
        case SDL_BUTTON_LEFT:
            return MouseButton::Left;
        case SDL_BUTTON_MIDDLE:
            return MouseButton::Middle;
        case SDL_BUTTON_RIGHT:
            return MouseButton::Right;
        case SDL_BUTTON_X1:
            return MouseButton::X1;
        default:
            return MouseButton::X2;
    }
}

void fillModifiers(const SDL_KeyboardEvent& key, Event& out) noexcept {
    const SDL_Keymod mod = key.mod;
    out.shift = (mod & SDL_KMOD_SHIFT) != 0;
    out.ctrl = (mod & SDL_KMOD_CTRL) != 0;
    out.alt = (mod & SDL_KMOD_ALT) != 0;
}

// 鼠标坐标是窗口坐标（逻辑点），统一换算到物理像素。
[[nodiscard]] float toPixel(const Window& window, float value) noexcept {
    return value * SDL_GetWindowPixelDensity(window.nativeHandle());
}

// SDL3 只给 SDL_Window*，要回到我们自己的 Window 就得反查一次。
[[nodiscard]] Window* findWindowByHandle(SDL_Window const* handle) noexcept {
    for (Window* window : g_windows) {
        if (window != nullptr && window->nativeHandle() == handle) {
            return window;
        }
    }
    return nullptr;
}

}  // namespace

Window* findWindow(std::uint32_t window_id) {
    for (Window* window : g_windows) {
        if (window != nullptr && window->id() == window_id) {
            return window;
        }
    }
    return nullptr;
}

Window::Window(const WindowDesc& desc) {
    SDL_WindowFlags flags = 0;

    const bool want_opengl = desc.graphics_api == WindowDesc::GraphicsApi::OpenGL;
    if (want_opengl) {
        // GL 上下文的属性必须在建窗前设置，否则 SDL 会按默认值建。
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 6);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        flags |= SDL_WINDOW_OPENGL;
    } else {
        flags |= SDL_WINDOW_VULKAN;
    }

    if (desc.resizable) {
        flags |= SDL_WINDOW_RESIZABLE;
    }
    if (desc.high_pixel_density) {
        flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
    }
    if (desc.hidden) {
        flags |= SDL_WINDOW_HIDDEN;
    }

    m_window = SDL_CreateWindow(desc.title.c_str(), desc.width, desc.height, flags);
    if (m_window == nullptr) {
        return;
    }

    m_id = SDL_GetWindowID(m_window);
    SDL_GetWindowSizeInPixels(m_window, &m_width, &m_height);
    registerWindow(this);
}

Window::~Window() {
    release();
}

Window::Window(Window&& other) noexcept
    : m_window(other.m_window),
      m_id(other.m_id),
      m_width(other.m_width),
      m_height(other.m_height),
      m_handler(std::move(other.m_handler)),
      m_raw_handler(std::move(other.m_raw_handler)) {
    other.m_window = nullptr;
    other.m_id = 0;
    other.m_width = 0;
    other.m_height = 0;

    // 注册表里存的是对象地址，搬家后要重新登记。
    for (Window*& entry : g_windows) {
        if (entry == &other) {
            entry = this;
        }
    }
}

Window& Window::operator=(Window&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    release();

    m_window = other.m_window;
    m_id = other.m_id;
    m_width = other.m_width;
    m_height = other.m_height;
    m_handler = std::move(other.m_handler);
    m_raw_handler = std::move(other.m_raw_handler);

    other.m_window = nullptr;
    other.m_id = 0;
    other.m_width = 0;
    other.m_height = 0;

    for (Window*& entry : g_windows) {
        if (entry == &other) {
            entry = this;
        }
    }
    return *this;
}

void Window::release() noexcept {
    if (m_window != nullptr) {
        unregisterWindow(this);
        SDL_DestroyWindow(m_window);
    }
    m_window = nullptr;
    m_id = 0;
    m_width = 0;
    m_height = 0;
}

float Window::aspect() const noexcept {
    return m_height > 0 ? static_cast<float>(m_width) / static_cast<float>(m_height) : 1.0F;
}

void Window::setTitle(std::string_view title) {
    if (m_window != nullptr) {
        SDL_SetWindowTitle(m_window, std::string{title}.c_str());
    }
}

void Window::setSize(int width, int height) {
    if (m_window == nullptr) {
        return;
    }
    SDL_SetWindowSize(m_window, width, height);
    SDL_GetWindowSizeInPixels(m_window, &m_width, &m_height);
}

void Window::show() {
    if (m_window != nullptr) {
        SDL_ShowWindow(m_window);
    }
}

void Window::hide() {
    if (m_window != nullptr) {
        SDL_HideWindow(m_window);
    }
}

void Window::setRelativeMouse(bool enabled) {
    if (m_window == nullptr) {
        return;
    }
    if (!SDL_SetWindowRelativeMouseMode(m_window, enabled)) {
        g_window_log.warn("设置相对鼠标模式失败：{}", SDL_GetError());
        return;
    }
    m_relative_mouse = enabled;
}

void Window::setEventHandler(EventHandler handler) {
    m_handler = std::move(handler);
}

void Window::setRawEventHandler(std::function<bool(const SDL_Event&)> handler) {
    m_raw_handler = std::move(handler);
}

bool Window::dispatch(const Event& event) {
    // 尺寸事件先更新缓存，回调里读到的一定是最新值。
    if (event.type == Event::Type::WindowResized) {
        m_width = event.width;
        m_height = event.height;
    }

    if (!m_handler) {
        return false;
    }
    return m_handler(event);
}

bool Window::dispatchRaw(const SDL_Event& event) {
    if (!m_raw_handler) {
        return false;
    }
    return m_raw_handler(event);
}

void pollEvents() {
    SDL_Event sdl_event{};
    while (SDL_PollEvent(&sdl_event)) {
        if (sdl_event.type == SDL_EVENT_QUIT) {
            Event quit;
            quit.type = Event::Type::Quit;
            for (Window* window : g_windows) {
                if (window != nullptr) {
                    window->dispatch(quit);
                }
            }
            continue;
        }

        // SDL_CommonEvent 在 SDL3 里没有 windowID，只能反查事件属于哪个窗口。
        // 拿不到窗口的事件（例如全局剪贴板事件）直接丢弃：这个引擎只分发窗口事件。
        SDL_Window const* sdl_window = SDL_GetWindowFromEvent(&sdl_event);
        if (sdl_window == nullptr) {
            continue;
        }
        Window* window = findWindowByHandle(sdl_window);
        if (window == nullptr) {
            continue;
        }
        const std::uint32_t window_id = window->id();

        // 后端（ImGui 等）先拿原始事件，消费掉就不再翻译。
        if (window->dispatchRaw(sdl_event)) {
            continue;
        }

        Event event;
        event.window_id = window_id;

        switch (sdl_event.type) {
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                event.type = Event::Type::WindowClosed;
                break;

            case SDL_EVENT_WINDOW_RESIZED: {
                event.type = Event::Type::WindowResized;
                SDL_GetWindowSizeInPixels(window->nativeHandle(), &event.width, &event.height);
                break;
            }

            case SDL_EVENT_WINDOW_MINIMIZED:
                event.type = Event::Type::WindowMinimized;
                break;

            case SDL_EVENT_WINDOW_RESTORED:
                event.type = Event::Type::WindowRestored;
                break;

            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                event.type = Event::Type::WindowFocusGained;
                break;

            case SDL_EVENT_WINDOW_FOCUS_LOST:
                event.type = Event::Type::WindowFocusLost;
                break;

            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
                event.type = sdl_event.type == SDL_EVENT_KEY_DOWN ? Event::Type::KeyPressed : Event::Type::KeyReleased;
                event.key = keyFromScancode(sdl_event.key.scancode);
                event.repeat = sdl_event.key.repeat;
                fillModifiers(sdl_event.key, event);
                break;

            case SDL_EVENT_TEXT_INPUT:
                event.type = Event::Type::TextInput;
                event.text = sdl_event.text.text;
                break;

            case SDL_EVENT_MOUSE_MOTION:
                event.type = Event::Type::MouseMoved;
                event.mouse_x = toPixel(*window, sdl_event.motion.x);
                event.mouse_y = toPixel(*window, sdl_event.motion.y);
                // 相对鼠标模式下窗口坐标没有意义（光标被锁住），只有位移有效。
                event.mouse_dx = toPixel(*window, sdl_event.motion.xrel);
                event.mouse_dy = toPixel(*window, sdl_event.motion.yrel);
                break;

            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                event.type = sdl_event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? Event::Type::MouseButtonPressed
                                                                           : Event::Type::MouseButtonReleased;
                event.button = buttonFromSdl(sdl_event.button.button);
                event.mouse_x = toPixel(*window, sdl_event.button.x);
                event.mouse_y = toPixel(*window, sdl_event.button.y);
                break;

            case SDL_EVENT_MOUSE_WHEEL:
                event.type = Event::Type::MouseWheel;
                event.wheel_x = sdl_event.wheel.x;
                event.wheel_y = sdl_event.wheel.y;
                event.mouse_x = toPixel(*window, sdl_event.wheel.mouse_x);
                event.mouse_y = toPixel(*window, sdl_event.wheel.mouse_y);
                break;

            case SDL_EVENT_FINGER_DOWN:
            case SDL_EVENT_FINGER_UP:
            case SDL_EVENT_FINGER_MOTION:
            case SDL_EVENT_FINGER_CANCELED:
                if (sdl_event.type == SDL_EVENT_FINGER_DOWN) {
                    event.type = Event::Type::TouchDown;
                } else if (sdl_event.type == SDL_EVENT_FINGER_UP) {
                    event.type = Event::Type::TouchUp;
                } else if (sdl_event.type == SDL_EVENT_FINGER_MOTION) {
                    event.type = Event::Type::TouchMotion;
                } else {
                    event.type = Event::Type::TouchCancelled;
                }
                event.touch_id = sdl_event.tfinger.fingerID;
                // 归一化坐标 → 物理像素
                event.touch_x = sdl_event.tfinger.x * static_cast<float>(window->width());
                event.touch_y = sdl_event.tfinger.y * static_cast<float>(window->height());
                break;

            default:
                continue;
        }

        window->dispatch(event);
    }
}

}  // namespace mc
