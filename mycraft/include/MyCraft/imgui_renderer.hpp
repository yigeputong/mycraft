#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "MyCraft/rhi.hpp"
#include "MyCraft/scene.hpp"

namespace mc {

// ImGui 的绘制数据 -> 场景层 packet。
//
// 设计边界（与 RHI 的分工）：
//   * 这里只做"翻译"：ImGui 的 draw list 变成一串 packet，不做任何裁剪/排序决策。
//   * UI 的绘制顺序是语义，所以 packet 按 draw cmd 顺序追加，调用方应当把 UI 放进
//     一个独立的 pass，并且不要对这个 pass 打开 depth 排序。
//   * 每个 draw cmd 的裁剪框写进 packet.scissor_*，由场景层在录制时下发 setScissor。
//   * 顶点在 CPU 侧就转成裁剪空间（NDC），因此 UI 管线不需要任何 uniform/push constant。
class ImGuiRenderer {
public:
    ImGuiRenderer() = default;
    ~ImGuiRenderer();

    ImGuiRenderer(const ImGuiRenderer&) = delete;
    ImGuiRenderer& operator=(const ImGuiRenderer&) = delete;

    // 建管线与字体图集。device 必须比本对象活得久。
    bool initialize(IDevice& device, Backend backend);

    // 把当前 ImGui::GetDrawData() 变成一个 pass 追加到 frame。
    // width/height 是目标尺寸（物理像素），用于 NDC 换算与裁剪框的 y 翻转。
    // 返回 false 表示这一帧没有可画的内容（或尚未初始化）。
    bool addPass(SceneFrame& frame, std::uint32_t width, std::uint32_t height);

    void shutdown();

    [[nodiscard]] bool ready() const noexcept { return m_pipeline.valid(); }

private:
    // 字体图集：ImGui 在第一次取纹理时才真正生成像素，所以这里延迟上传。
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
