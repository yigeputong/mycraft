// MyCraft Engine
// Copyright (c) 2026 yigeputong <https://github.com/yigeputong/mycraft>
// SPDX-License-Identifier: MIT

/**
 * # CategoryImGui
 *
 * ImGui 平台层：创建上下文、按 DPI 建字体、转发事件、每帧 NewFrame。
 *
 * 绘制不在这里，见 MyCraft/imgui_renderer.hpp。所以本模块**不依赖 RHI**。
 *
 * ```
 * mc::imgui::init(window);
 * while (running) {
 *     mc::pollEvents();
 *     mc::imgui::newFrame();
 *     ImGui::Begin("hello");
 *     ImGui::End();
 * }
 * mc::imgui::shutdown();
 * ```
 *
 * 注意：init 会占用 window 的原始事件处理器（ImGui 要第一个看事件）。之后
 * 再调用 Window::setRawEventHandler，ImGui 就收不到输入了。
 *
 * ## 线程安全
 *
 * 主线程独占：ImGui 的上下文是全局单例，init / newFrame / shutdown 以及所有
 * ImGui::* 调用都必须在主线程、且在 init 之后 shutdown 之前。
 */

#pragma once

#include <MyCraft/config.hpp>
#include <string>

static_assert(
    mc::kEnableImGui,
    "MyCraft: ImGui 模块未启用。请在 add_subdirectory(mycraft) 之前设置 set(MC_ENABLE_IMGUI ON)，并链接 mc。");

#include "MyCraft/window.hpp"

// 公开头不拖 imgui.h：这里只按指针传递，由调用方持有 ImTextureData 的生命周期。
struct ImTextureData;

namespace mc::imgui {

/** 初始化参数。 */
struct Config {
    float font_size = 13.0f; /**< 逻辑字号；图集按 font_size * 像素密度构建。 */
    /**
     * 字体文件路径（绝对路径，或用 mc::assetPath() 算好的路径）。
     *
     * 留空则用 ImGui 自带的 13px 点阵字体——那个字体的设计尺寸就是 13px，
     * 放大到 32px 之类的标题会明显发虚。游戏应当传一个真正的轮廓字体。
     */
    std::string font_path;
    /** 是否按简体中文常用字集加载字形。只有 font_path 非空时生效。 */
    bool font_cjk_ranges = true;
    bool save_layout = false;              /**< 是否写布局文件；工具集默认不写。 */
    std::string layout_path = "imgui.ini"; /**< 布局文件路径。 */
    bool enable_keyboard_nav = true;       /**< 键盘导航（Tab 切控件）。 */
};

/**
 * 初始化 ImGui 并接管窗口的原始事件。
 *
 * 需要窗口所属的 SDL 已初始化（即 mc::init 带 Feature::Video 跑过）。
 *
 * \param window 输入来源窗口。
 * \param config 初始化参数。
 * \returns 成功返回 true；失败时已回收内部状态，可以直接重试。
 *
 * \sa shutdown
 */
[[nodiscard]] bool init(Window& window, const Config& config = {});

/** 关闭 ImGui 上下文并归还窗口的事件处理器。 */
void shutdown();

/**
 * 每帧调用一次。
 *
 * 内部完成 ImGui_ImplSDL3_NewFrame、把 DisplaySize 覆盖为物理像素、ImGui::NewFrame。
 */
void newFrame();

/**
 * 按新的像素密度重建字体图集。
 *
 * 窗口在不同 DPI 的屏幕间移动后调用；旧 GPU 纹理由 imgui_renderer 负责重建。
 *
 * \param density 像素密度，通常是 SDL_GetWindowDisplayScale 的返回值。
 */
void setPixelDensity(float density);

/**
 * 注册一块应用自备纹理（ImGui 1.93 的 user texture 协议）。
 *
 * 调用前必须把 texture 置成 `ImTextureStatus_WantCreate`；注册后由 ImGuiRenderer
 * 负责上传与绑定，之后可以 `texture->GetTexRef()` 传给 ImGui::Image。
 * 生命周期由调用方负责：先 unregister 再释放 ImTextureData。
 */
void registerUserTexture(ImTextureData* texture);

/** 注销 registerUserTexture 注册的纹理；不释放内存。 */
void unregisterUserTexture(ImTextureData* texture);

/**
 * \returns 是否已经初始化成功。
 */
[[nodiscard]] bool initialized() noexcept;

}  // namespace mc::imgui
