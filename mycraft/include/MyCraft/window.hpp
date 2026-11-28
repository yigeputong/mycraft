#pragma once

// =============================================================================
// 窗口
//
//   mc::Window window{{.title = "Mycraft", .width = 1280, .height = 720}};
//   if (!window.valid()) { ... }
//
//   while (running) {
//       mc::pollEvents();                 // 所有窗口的事件各回各家
//       // ... 你的循环
//   }
//
// 约定：
//   - 尺寸与鼠标坐标一律物理像素，DPI 缩放由调用方自己决定要不要处理；
//   - 可多开，每个 Window 持有独立的 SDL_Window；
//   - pollEvents() 是自由函数：SDL 的事件队列是全局的，按 window id 分发。
// =============================================================================

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "MyCraft/input.hpp"

#if !defined(MC_ENABLE_WINDOW)
#error "MyCraft: 窗口模块未启用。请在 add_subdirectory(mycraft) 之前设置 set(MC_ENABLE_WINDOW ON)，并链接 mc。"
#endif

struct SDL_Window;
union SDL_Event;

namespace mc {

struct WindowDesc {
    std::string title = "Mycraft";
    int width = 1280;
    int height = 720;
    bool resizable = true;
    bool high_pixel_density = false;  // true = 用物理像素渲染（高 DPI 更清晰）
    bool hidden = false;

    // 建窗时就得决定带上哪个图形后端的 flag：
    //   Auto   → 带 Vulkan（RHI 缺省走 Vulkan，GL 作为兼容层）
    //   Vulkan → 带 Vulkan
    //   OpenGL → 带 OpenGL，并按 4.6 core profile 预先设置上下文属性
    enum class GraphicsApi : std::uint8_t { Auto, Vulkan, OpenGL };
    GraphicsApi graphics_api = GraphicsApi::Auto;
};

class Window {
public:
    explicit Window(const WindowDesc& desc);
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    Window(Window&& other) noexcept;
    Window& operator=(Window&& other) noexcept;

    [[nodiscard]] bool valid() const noexcept { return m_window != nullptr; }
    [[nodiscard]] std::uint32_t id() const noexcept { return m_id; }

    // 物理像素
    [[nodiscard]] int width() const noexcept { return m_width; }
    [[nodiscard]] int height() const noexcept { return m_height; }
    [[nodiscard]] float aspect() const noexcept;

    void setTitle(std::string_view title);
    void setSize(int width, int height);
    void show();
    void hide();

    // 事件回调：返回 true 表示已消费。
    void setEventHandler(EventHandler handler);
    // 原始 SDL_Event 直通，给 ImGui 等后端用；返回 true 表示已消费。
    void setRawEventHandler(std::function<bool(const SDL_Event&)> handler);

    // 引擎内部 / 渲染后端用，业务层不要拿它做别的事。
    [[nodiscard]] SDL_Window* nativeHandle() const noexcept { return m_window; }

    // 由 pollEvents 调用。
    bool dispatch(const Event& event);
    bool dispatchRaw(const SDL_Event& event);

private:
    void release() noexcept;

    SDL_Window* m_window = nullptr;
    std::uint32_t m_id = 0;
    int m_width = 0;
    int m_height = 0;
    EventHandler m_handler;
    std::function<bool(const SDL_Event&)> m_raw_handler;
};

// 轮询一次 SDL 事件队列，按 window id 分发给对应的 Window。
// 未注册窗口的事件（例如全局设备事件）会被丢弃。
void pollEvents();

// 按下窗口 id 找窗口，找不到返回 nullptr。
[[nodiscard]] Window* findWindow(std::uint32_t window_id);

}  // namespace mc
