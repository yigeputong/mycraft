// Mycraft 客户端（新引擎）—— ImGui 资源与 UI 数据的所有者。
#pragma once

#include <MyCraft/imgui_renderer.hpp>
#include <cstdint>

#include "game/ui/Ui.h"

namespace mc {
class Window;
}

namespace mg::client {

// 把 ImGui 的 GPU 资源与跨帧 UI 数据放在一起，让 GameApp 只负责编排生命周期和接入业务回调。
class ClientUi {
public:
    ClientUi() = default;
    ~ClientUi() = default;
    ClientUi(const ClientUi&) = delete;
    ClientUi& operator=(const ClientUi&) = delete;

    // window/device 只在初始化时借用：ImGui 后端自己保存所需的引擎指针。
    void initialize(mc::Window& window, mc::IDevice& device);
    void shutdown();
    void beginFrame();
    void draw();
    bool addPass(mc::SceneFrame& frame, std::uint32_t width, std::uint32_t height);

    [[nodiscard]] mg::ui::State& state() noexcept { return m_state; }
    [[nodiscard]] const mg::ui::State& state() const noexcept { return m_state; }
    [[nodiscard]] mg::ui::Frame& frame() noexcept { return m_frame; }
    [[nodiscard]] const mg::ui::Frame& frame() const noexcept { return m_frame; }
    [[nodiscard]] mg::ui::Actions& actions() noexcept { return m_actions; }
    [[nodiscard]] const mg::ui::Actions& actions() const noexcept { return m_actions; }

private:
    mc::ImGuiRenderer m_renderer;
    mg::ui::State m_state;
    mg::ui::Frame m_frame;
    mg::ui::Actions m_actions;
    bool m_shutdown = false;
};

}  // namespace mg::client
