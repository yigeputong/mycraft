#pragma once

// =============================================================================
// ImGui 平台层
//
// R2 只负责"让 UI 上下文活起来"：创建上下文、按 DPI 建字体、转发事件、每帧 NewFrame。
// 绘制要等 R3 的 RHI（这里没有渲染后端，所以 ImGui::Render() 的结果暂时没人消费）。
//
//     mc::imgui::init(window);
//     while (running) {
//         mc::pollEvents();
//         mc::imgui::newFrame();
//         ImGui::Begin("hello");
//         ImGui::Text("frame %.1f ms", dt * 1000.0f);
//         ImGui::End();
//         mc::imgui::render();   // R3 之后才有
//     }
//     mc::imgui::shutdown();
//
// 注意：init 会占用 window 的原始事件处理器（ImGui 要第一个看事件）。
// 如果之后又调用 setRawEventHandler，ImGui 就收不到输入了。
// =============================================================================

#include <string>

#if !defined(MC_ENABLE_IMGUI)
#error "MyCraft: ImGui 模块未启用。请在 add_subdirectory(mycraft) 之前设置 set(MC_ENABLE_IMGUI ON)，并链接 mc。"
#endif

#include "MyCraft/window.hpp"

namespace mc::imgui {

struct Config {
    // 逻辑字号（point）。实际图集按 font_size * 像素密度构建，所以高分屏不糊。
    float font_size = 13.0f;
    // 是否写 imgui.ini（工具集默认不写，免得在用户机器上留垃圾）。
    bool save_layout = false;
    std::string layout_path = "imgui.ini";
    // 键盘导航（Tab 切控件）与手柄导航。
    bool enable_keyboard_nav = true;
};

// 需要窗口所属的 SDL 已初始化（即 mc::init 已带 Feature::Video 跑过）。
// 成功返回 true；失败时已经回收了内部状态，可以直接重试。
[[nodiscard]] bool init(Window& window, const Config& config = {});

void shutdown();

// 每帧调用一次：ImGui_ImplSDL3_NewFrame + 覆盖 DisplaySize 为物理像素 + ImGui::NewFrame。
void newFrame();

// 窗口在不同 DPI 的屏幕间移动后调用，重建字体图集（会丢弃旧纹理，R3 之后需要重建 GPU 纹理）。
void setPixelDensity(float density);

[[nodiscard]] bool initialized() noexcept;

}  // namespace mc::imgui
