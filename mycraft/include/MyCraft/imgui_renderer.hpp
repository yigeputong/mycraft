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

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "MyCraft/rhi.hpp"
#include "MyCraft/scene.hpp"

/** ImGui 的纹理句柄对象；这里只用指针做键，所以公开头不需要包含 imgui.h。 */
struct ImTextureData;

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
    /**
     * 同步 ImGui 1.93 的动态纹理（主要是字体图集）。
     *
     * ImGui 1.93 起字体按需光栅化：新字号出现时图集内容会变、尺寸也可能变大，
     * 通过 ImGuiBackendFlags_RendererHasTextures 通知后端重建或更新纹理。
     * 不处理这些请求的话，ImGui 只能拿已烘焙的那一档位图去拉伸——字就糊了。
     */
    bool syncTextures();
    bool ensureVertexCapacity(std::size_t bytes, bool index_buffer);

    /**
     * 一张 ImGui 侧的纹理（目前只会有字体图集）。
     *
     * ImGui 1.93 扩图的做法是"新建一个 ImTextureData、旧的下一次请求销毁"，
     * 所以销毁请求针对的是**旧**对象；如果只保存一张纹理，销毁旧的就会把新的
     * 一起丢掉（表现为第二帧起 UI 全部消失）。这里按对象登记，销毁只清对应槽。
     */
    struct AtlasSlot {
        const ImTextureData* key = nullptr;
        TextureRef texture{};
        std::uint32_t width = 0;
        std::uint32_t height = 0;
    };

    static constexpr std::size_t kMaxAtlasTextures = 4;

    /**
     * 销毁前要等多少帧（对齐官方语义）。
     *
     * 官方 OpenGL 后端条件是 `UnusedFrames > 0`，Vulkan 后端是
     * `UnusedFrames >= ImageCount`；我们两个后端共用一条路径，取 2 覆盖
     * Vulkan 的双缓冲在飞帧，对 GL 只是晚一帧释放，没有副作用。
     */
    static constexpr int kDestroyDelayFrames = 2;

    IDevice* m_device = nullptr;
    Backend m_backend = Backend::OpenGL;

    PipelineRef m_pipeline{};
    std::array<AtlasSlot, kMaxAtlasTextures> m_atlases{};
    BufferRef m_vertex_buffer{};
    BufferRef m_index_buffer{};

    std::uint64_t m_vertex_capacity = 0;
    std::uint64_t m_index_capacity = 0;

    std::vector<std::byte> m_vertex_bytes;
    std::vector<std::byte> m_index_bytes;
};

}  // namespace mc
