// Ui 的生命周期：只包装 ImGui 后端、图标纹理与跨帧 UI 数据，不承载业务回调。
#include "game/client/Ui.h"

#include <MyCraft/imgui.hpp>
#include <MyCraft/platform.hpp>
#include <imgui.h>

#include "game/client/ScreenStack.h"

namespace mg::client {

void Ui::initialize(mc::Window& window, mc::IDevice& device) {
    // 用资产里的轮廓字体，别用 ImGui 自带的 13px 点阵字体——放大成标题会发虚。
    (void)mc::imgui::init(window, mc::imgui::Config{
                                      .font_size = 16.0F,
                                      .font_path = mc::assetPath("fonts/unifont-18.0.01.otf"),
                                  });
    (void)m_renderer.initialize(
        device, device.info().backend == mc::Backend::Vulkan ? mc::Backend::Vulkan : mc::Backend::OpenGL);
    m_shutdown = false;
}

void Ui::shutdown() {
    if (m_shutdown) {
        return;
    }
    m_shutdown = true;
    // ImGui 渲染器持有字体图集等 GPU 资源，必须在设备还活着时先释放。
    m_renderer.shutdown();
    if (m_frame.icon_sheet != nullptr) {
        // 先注销再从 ImGui 的纹理表里摘掉，否则 imgui::shutdown 会访问已释放的表项。
        mc::imgui::unregisterUserTexture(m_frame.icon_sheet);
        IM_DELETE(m_frame.icon_sheet);
        m_frame.icon_sheet = nullptr;
    }
    mc::imgui::shutdown();
}

void Ui::beginFrame() {
    mc::imgui::newFrame();
}

void Ui::draw(ScreenStack& screens) {
    mg::ui::draw(m_state, m_actions, m_frame, screens);
}

bool Ui::addPass(mc::SceneFrame& frame, std::uint32_t width, std::uint32_t height) {
    return m_renderer.addPass(frame, width, height);
}

}  // namespace mg::client
