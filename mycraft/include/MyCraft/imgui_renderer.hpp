// MyCraft Engine
// Copyright (c) 2026 yigeputong <https://github.com/yigeputong/mycraft>
// SPDX-License-Identifier: MIT

/**
 * # CategoryImGuiRenderer
 *
 * 把 ImGui 的绘制数据翻译成场景层 packet。
 *
 * 设计边界：
 *
 * - 只做翻译，不做裁剪与排序决策；
 * - UI 的绘制顺序是语义，所以 packet 按 draw cmd 顺序追加，调用方应把它放进
 *   独立的 pass，并且不要对该 pass 打开距离排序；
 * - 每个 draw cmd 的裁剪框写进 packet 的 scissor 字段，由场景层下发；
 * - 顶点在 CPU 侧就转成裁剪空间，所以 UI 管线不需要 uniform 与 push constant。
 *
 * ## 线程安全
 *
 * 不是线程安全的，只能在主线程、且在 ImGui::Render() 之后调用 addPass()——
 * 它读的是 ImGui 那一帧的全局绘制数据。
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "MyCraft/rhi.hpp"
#include "MyCraft/scene.hpp"

namespace mc {

/**
 * ImGui 绘制后端。
 *
 * 生命周期：initialize() 之后每帧 addPass()，退出前 shutdown()。device 必须比
 * 本对象活得久。
 */
class ImGuiRenderer {
public:
    ImGuiRenderer() = default;
    ~ImGuiRenderer();

    ImGuiRenderer(const ImGuiRenderer&) = delete;
    ImGuiRenderer& operator=(const ImGuiRenderer&) = delete;

    /**
     * 建管线与字体图集。
     *
     * 字体图集延迟到第一次 addPass() 才上传：ImGui 在第一次取纹理时才真正生成像素。
     *
     * \param device 设备。
     * \param backend 目标后端，决定着色器变体与描述符写法。
     * \returns 成功返回 true。
     *
     * \sa shutdown
     */
    bool initialize(IDevice& device, Backend backend);

    /**
     * 把当前 ImGui 的 draw data 作为一个 pass 追加到 frame。
     *
     * 内部会先调用 ImGui::Render()。
     *
     * \param frame 目标帧。
     * \param width 目标宽（物理像素），用于 NDC 换算与裁剪框翻转。
     * \param height 目标高（物理像素）。
     * \returns false 表示这一帧没有可画的内容，或者尚未初始化。
     */
    bool addPass(SceneFrame& frame, std::uint32_t width, std::uint32_t height);

    /** 释放管线与 GPU 资源。可重复调用。 */
    void shutdown();

    /**
     * \returns 是否已成功初始化。
     */
    [[nodiscard]] bool ready() const noexcept { return m_pipeline.valid(); }

private:
    bool ensureFontTexture();
    bool ensureVertexCapacity(std::size_t bytes, bool index_buffer);

    IDevice* m_device = nullptr;
    Backend m_backend = Backend::OpenGL;

    PipelineRef m_pipeline{};
    TextureRef m_font_texture{};
    BufferRef m_vertex_buffer{};
    BufferRef m_index_buffer{};

    std::uint64_t m_vertex_capacity = 0;
    std::uint64_t m_index_capacity = 0;

    std::vector<std::byte> m_vertex_bytes;
    std::vector<std::byte> m_index_bytes;
};

}  // namespace mc
